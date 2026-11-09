/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the game's allocator, a first-fit heap with
 * boundary tags over one pinned core_alloc block. Every malloc/free in the
 * localised engine object lands here, so the game never touches the firmware
 * allocator and a peak can be reported.
 *
 * Trap: the pool is one block taken with core_alloc(); it is not the firmware
 * TLSF pool. The codecs use tlsf_malloc() through a global pool pointer, so
 * initialising TLSF here would leave playback allocating from a game heap
 * that has been freed.
 ****************************************************************************/

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ut_engine.h"

#define UT_ALIGN            8
#define UT_MIN_SPLIT        (sizeof(struct ut_block) + UT_ALIGN)

struct ut_block
{
    size_t size;                /* whole block, header included */
    struct ut_block *next;
    struct ut_block *prev;
    unsigned int free;
};

static struct ut_block *s_first;
static struct ut_block *s_last;
static void *s_base;
static size_t s_limit;
static size_t s_used;
static size_t s_peak;
static bool s_oom;

static size_t ut_align(size_t n)
{
    return (n + (UT_ALIGN - 1)) & ~(size_t)(UT_ALIGN - 1);
}

static void ut_oom(const char *what, size_t size)
{
    if (!s_oom)
    {
        s_oom = true;
        ut_log("UNDERTALE: out of heap in %s(%u), %u of %u bytes in use\n",
               what, (unsigned)size, (unsigned)s_used, (unsigned)s_limit);
    }
}

bool ut_heap_init(void *pool, size_t size)
{
    uintptr_t start;
    size_t adjust;

    s_first = NULL;
    s_last = NULL;
    s_base = NULL;
    s_limit = 0;
    s_used = 0;
    s_peak = 0;
    s_oom = false;

    if (!pool || size < 2 * sizeof(struct ut_block) + UT_ALIGN)
        return false;

    start = ((uintptr_t)pool + (UT_ALIGN - 1)) & ~(uintptr_t)(UT_ALIGN - 1);
    adjust = (size_t)(start - (uintptr_t)pool);
    if (size <= adjust + sizeof(struct ut_block) + UT_ALIGN)
        return false;

    s_base = (void *)start;
    s_limit = size - adjust;

    s_first = (struct ut_block *)s_base;
    s_first->size = s_limit;
    s_first->next = NULL;
    s_first->prev = NULL;
    s_first->free = 1;
    s_last = s_first;

    ut_log("UNDERTALE: heap %u MB\n", (unsigned)(s_limit >> 20));
    return true;
}

void ut_heap_deinit(void)
{
    s_first = NULL;
    s_last = NULL;
    s_base = NULL;
    s_limit = 0;
    s_used = 0;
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

static struct ut_block *ut_find(size_t need)
{
    struct ut_block *b;

    for (b = s_first; b; b = b->next)
    {
        if (b->free && b->size >= need)
            return b;
    }
    return NULL;
}

static void ut_split(struct ut_block *b, size_t need)
{
    struct ut_block *rest;

    if (b->size < need + UT_MIN_SPLIT)
        return;

    rest = (struct ut_block *)((char *)b + need);
    rest->size = b->size - need;
    rest->free = 1;
    rest->prev = b;
    rest->next = b->next;
    if (b->next)
        b->next->prev = rest;
    else
        s_last = rest;
    b->next = rest;
    b->size = need;
}

static void ut_merge_next(struct ut_block *b)
{
    struct ut_block *next = b->next;

    if (!next || !next->free)
        return;
    b->size += next->size;
    b->next = next->next;
    if (b->next)
        b->next->prev = b;
    else
        s_last = b;
}

void *malloc(size_t size)
{
    struct ut_block *b;
    size_t need;

    if (!s_first)
        return NULL;
    if (size == 0)
        size = 1;
    if (size > s_limit - sizeof(struct ut_block))
    {
        ut_oom("malloc", size);
        return NULL;
    }

    need = ut_align(size + sizeof(struct ut_block));
    b = ut_find(need);
    if (!b)
    {
        ut_oom("malloc", size);
        return NULL;
    }

    ut_split(b, need);
    b->free = 0;
    s_used += b->size;
    if (s_used > s_peak)
        s_peak = s_used;
    return (char *)b + sizeof(struct ut_block);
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
    struct ut_block *b;

    if (!ptr)
        return;
    b = (struct ut_block *)((char *)ptr - sizeof(struct ut_block));
    if (b->free)
        return;

    b->free = 1;
    if (b->size <= s_used)
        s_used -= b->size;
    else
        s_used = 0;

    ut_merge_next(b);
    if (b->prev && b->prev->free)
    {
        b = b->prev;
        ut_merge_next(b);
    }
}

void *realloc(void *ptr, size_t size)
{
    struct ut_block *b;
    size_t old_payload;
    size_t need;
    void *p;
    size_t copy;

    if (!ptr)
        return malloc(size);
    if (size == 0)
    {
        free(ptr);
        return NULL;
    }

    b = (struct ut_block *)((char *)ptr - sizeof(struct ut_block));
    old_payload = b->size - sizeof(struct ut_block);

    if (size <= old_payload)
    {
        need = ut_align(size + sizeof(struct ut_block));
        if (need + UT_MIN_SPLIT <= b->size)
        {
            size_t before = b->size;

            ut_split(b, need);
            if (before > b->size && before - b->size <= s_used)
                s_used -= before - b->size;
            else
                s_used = 0;
        }
        return ptr;
    }

    need = ut_align(size + sizeof(struct ut_block));
    if (b->next && b->next->free && b->size + b->next->size >= need)
    {
        size_t grown = b->next->size;

        ut_merge_next(b);
        s_used += grown;
        if (s_used > s_peak)
            s_peak = s_used;
        if (need + UT_MIN_SPLIT <= b->size)
        {
            size_t before = b->size;

            ut_split(b, need);
            if (before > b->size && before - b->size <= s_used)
                s_used -= before - b->size;
            else
                s_used = 0;
        }
        return ptr;
    }

    p = malloc(size);
    if (!p)
        return NULL;
    copy = old_payload < size ? old_payload : size;
    memcpy(p, ptr, copy);
    free(ptr);
    return p;
}
