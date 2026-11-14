/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the game's allocator. libtlsf's explicit-pool form
 * (init_memory_pool/malloc_ex/free_ex/realloc_ex) over one pinned core_alloc()
 * block, with used/peak accounting and a sticky OOM flag. Every malloc/free in
 * the localised engine object lands here, so the game never touches the
 * firmware allocator and a peak can be reported.
 *
 * Trap: the pool is one block taken with core_alloc(); it is not the firmware
 * TLSF pool. The codecs use tlsf_malloc() through a global pool pointer, so
 * initialising TLSF here would leave playback allocating from a game heap
 * that has been freed. Only the _ex entry points, which take the pool, are
 * used.
 ****************************************************************************/

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "tlsf.h"
#include "ut_engine.h"

#define UT_ALIGN            8
#define UT_MIN_POOL         4096

/* Payload size in front of every block. 16 bytes keeps the returned pointer
 * 8-byte aligned because TLSF's blocks are. */
struct ut_hdr
{
    size_t size;
    size_t pad;
};

static void *s_pool;
static size_t s_limit;
static size_t s_used;
static size_t s_peak;
static bool s_oom;
static ut_heap_release_fn s_release;
static bool s_releasing;
static unsigned s_released;

static void ut_oom(const char *what, size_t size)
{
    if (!s_oom)
    {
        s_oom = true;
        ut_log("UNDERTALE: out of heap in %s(%u), %u of %u bytes in use\n",
               what, (unsigned)size, (unsigned)s_used, (unsigned)s_limit);
    }
}

static void ut_account_add(size_t bytes)
{
    s_used += bytes;
    if (s_used > s_peak)
        s_peak = s_used;
}

static void ut_account_sub(size_t bytes)
{
    if (bytes <= s_used)
        s_used -= bytes;
    else
        s_used = 0;
}

bool ut_heap_init(void *pool, size_t size)
{
    uintptr_t start;
    size_t adjust;

    s_pool = NULL;
    s_limit = 0;
    s_used = 0;
    s_peak = 0;
    s_oom = false;
    s_release = NULL;
    s_releasing = false;
    s_released = 0;

    if (!pool || size < UT_MIN_POOL)
        return false;

    start = ((uintptr_t)pool + (UT_ALIGN - 1)) & ~(uintptr_t)(UT_ALIGN - 1);
    adjust = (size_t)(start - (uintptr_t)pool);
    if (size <= adjust + UT_MIN_POOL)
        return false;

    s_pool = (void *)start;
    s_limit = size - adjust;
    /* TLSF takes a pool that still carries its signature as already set
     * up, and a game cut short by a reset leaves one at this address. */
    memset(s_pool, 0, sizeof(uint32_t));
    if (init_memory_pool(s_limit, s_pool) == (size_t)-1)
    {
        s_pool = NULL;
        s_limit = 0;
        return false;
    }

    ut_log("UNDERTALE: heap %u MB\n", (unsigned)(s_limit >> 20));
    return true;
}

void ut_heap_deinit(void)
{
    if (s_pool)
        destroy_memory_pool(s_pool);
    s_pool = NULL;
    s_limit = 0;
    s_used = 0;
    s_release = NULL;
    if (s_released)
        ut_log("UNDERTALE: heap reclaimed %u cached pages\n", s_released);
}

void ut_heap_stats(size_t *used, size_t *peak, size_t *limit)
{
    if (used)
        *used = s_used;
    if (peak)
        *peak = s_peak;
    if (limit)
        *limit = s_limit;
}

bool ut_heap_oom(void)
{
    return s_oom;
}

void ut_heap_clear_oom(void)
{
    s_oom = false;
}

void ut_heap_set_release_hook(ut_heap_release_fn hook)
{
    s_release = hook;
    s_releasing = false;
}

/* One page per call, so a request that needs only part of the cache stops as
 * soon as it fits. A hook that allocates would recurse through malloc(); the
 * flag makes that nested call fail instead. */
static bool ut_release_one(void)
{
    bool released;

    if (s_release == NULL || s_releasing)
        return false;
    s_releasing = true;
    released = s_release();
    s_releasing = false;
    if (released)
        s_released++;
    return released;
}

void *malloc(size_t size)
{
    struct ut_hdr *h;
    size_t need;

    if (!s_pool)
        return NULL;
    if (size == 0)
        size = 1;
    if (size > s_limit - sizeof(*h))
    {
        ut_oom("malloc", size);
        return NULL;
    }

    need = size + sizeof(*h);
#ifdef SIMULATOR
    if (size >= 262144)
        ut_log("UNDERTALE: malloc %u at frame %d, %u of %u KB in use\n",
               (unsigned)size, ut_frames, (unsigned)(s_used >> 10),
               (unsigned)(s_limit >> 10));
#endif
    h = malloc_ex(need, s_pool);
    while (!h && ut_release_one())
    {
        h = malloc_ex(need, s_pool);
        if (h)
            s_oom = false;
    }
    if (!h)
    {
        ut_oom("malloc", size);
        return NULL;
    }
    h->size = size;
    h->pad = 0;
    ut_account_add(need);
    return h + 1;
}

void *calloc(size_t count, size_t size)
{
    void *p;
    size_t total;

    if (count && size > (size_t)-1 / count)
    {
        ut_oom("calloc", size);
        return NULL;
    }
    total = count * size;
    p = malloc(total ? total : 1);
    if (p)
        memset(p, 0, total);
    return p;
}

void free(void *ptr)
{
    struct ut_hdr *h;
    size_t total;

    if (!ptr || !s_pool)
        return;
    h = (struct ut_hdr *)ptr - 1;
    total = h->size + sizeof(*h);
    free_ex(h, s_pool);
    ut_account_sub(total);
}

void *realloc(void *ptr, size_t size)
{
    struct ut_hdr *h;
    struct ut_hdr *n;
    size_t old;
    size_t need;

    if (!ptr)
        return malloc(size);
    if (size == 0)
    {
        free(ptr);
        return NULL;
    }
    if (!s_pool)
        return NULL;

    h = (struct ut_hdr *)ptr - 1;
    old = h->size;
    if (size > s_limit - sizeof(*n))
    {
        ut_oom("realloc", size);
        return NULL;
    }

    need = size + sizeof(*n);
#ifdef SIMULATOR
    if (size >= 262144)
        ut_log("UNDERTALE: realloc %u at frame %d, %u of %u KB in use\n",
               (unsigned)size, ut_frames, (unsigned)(s_used >> 10),
               (unsigned)(s_limit >> 10));
#endif
    n = realloc_ex(h, need, s_pool);
    while (!n && ut_release_one())
    {
        n = realloc_ex(h, need, s_pool);
        if (n)
            s_oom = false;
    }
    if (!n)
    {
        ut_oom("realloc", size);
        return NULL;
    }
    n->size = size;
    n->pad = 0;

    if (size > old)
        ut_account_add(need - old - sizeof(*n));
    else
        ut_account_sub(old - size);
    return n + 1;
}
