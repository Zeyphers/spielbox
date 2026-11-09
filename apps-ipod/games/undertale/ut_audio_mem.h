/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: every byte the audio subsystem owns comes through
 * here. It is ordinary malloc (the game heap when linked into the engine),
 * with a size header so usage and a high-water mark can be reported.
 ****************************************************************************/

#ifndef UT_AUDIO_MEM_H
#define UT_AUDIO_MEM_H

#include <stddef.h>

void *ut_audio_mem_alloc(size_t size);
void *ut_audio_mem_calloc(size_t count, size_t size);
void *ut_audio_mem_realloc(void *ptr, size_t size);
void ut_audio_mem_free(void *ptr);

size_t ut_audio_mem_used(void);
size_t ut_audio_mem_peak(void);
void ut_audio_mem_reset(void);

#endif /* UT_AUDIO_MEM_H */
