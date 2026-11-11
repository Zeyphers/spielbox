/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the audio allocator. A size header in front of each
 * block makes used and peak cheap to keep; the payload stays 16-byte
 * aligned because the header is.
 ****************************************************************************/

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "ut_audio_mem.h"
#include "ut_engine.h"

struct ut_audio_hdr
{
    size_t size;
    size_t pad;
};

static size_t s_used;
static size_t s_peak;

static void account(size_t size)
{
    s_used += size;
    if (s_used > s_peak)
        s_peak = s_used;
}

void *ut_audio_mem_alloc(size_t size)
{
    struct ut_audio_hdr *h;

    if (size == 0)
        size = 1;
    h = malloc(sizeof(*h) + size);
#ifdef SIMULATOR
    if (size >= 262144)
        ut_log("UNDERTALE: audio malloc %u at frame %d\n", (unsigned)size,
               ut_frames);
#endif
    if (!h)
        return NULL;
    h->size = size;
    h->pad = 0;
    account(size);
    return h + 1;
}

void *ut_audio_mem_calloc(size_t count, size_t size)
{
    void *p;
    size_t total;

    if (count && size > (size_t)-1 / count)
        return NULL;
    total = count * size;
    p = ut_audio_mem_alloc(total);
    if (p)
        memset(p, 0, total);
    return p;
}

void *ut_audio_mem_realloc(void *ptr, size_t size)
{
    struct ut_audio_hdr *h;
    struct ut_audio_hdr *n;
    size_t old;

    if (!ptr)
        return ut_audio_mem_alloc(size);
    if (size == 0)
    {
        ut_audio_mem_free(ptr);
        return NULL;
    }

    h = (struct ut_audio_hdr *)ptr - 1;
    old = h->size;
    n = realloc(h, sizeof(*n) + size);
    if (!n)
        return NULL;
    n->size = size;
    if (size >= old)
    {
        account(size - old);
    }
    else
    {
        if (old - size <= s_used)
            s_used -= old - size;
        else
            s_used = 0;
    }
    return n + 1;
}

void ut_audio_mem_free(void *ptr)
{
    struct ut_audio_hdr *h;

    if (!ptr)
        return;
    h = (struct ut_audio_hdr *)ptr - 1;
    if (h->size <= s_used)
        s_used -= h->size;
    else
        s_used = 0;
    free(h);
}

size_t ut_audio_mem_used(void)
{
    return s_used;
}

size_t ut_audio_mem_peak(void)
{
    return s_peak;
}

void ut_audio_mem_reset(void)
{
    s_used = 0;
    s_peak = 0;
}
