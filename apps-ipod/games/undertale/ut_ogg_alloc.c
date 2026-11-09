/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: libtremor's allocation hooks. The packed
 * oggmalloc.c is not built; this replaces it so decoder state comes from
 * the game heap and is included in the audio memory report.
 ****************************************************************************/

#include <stddef.h>

#include "ut_audio_mem.h"

void ogg_malloc_init(void)
{
}

void ogg_malloc_destroy(void)
{
}

void *ogg_malloc(size_t size)
{
    return ut_audio_mem_alloc(size);
}

void *ogg_calloc(size_t nmemb, size_t size)
{
    return ut_audio_mem_calloc(nmemb, size);
}

void *ogg_realloc(void *ptr, size_t size)
{
    return ut_audio_mem_realloc(ptr, size);
}

void ogg_free(void *ptr)
{
    ut_audio_mem_free(ptr);
}

void iram_malloc_init(void)
{
}

void *iram_malloc(size_t size)
{
    (void)size;
    return NULL;
}
