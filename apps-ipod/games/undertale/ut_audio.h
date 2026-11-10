/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the game audio system and its platform output.
 * ut_audio.c is platform-neutral (it runs in the host harness too); the
 * four ut_audio_output_* hooks are supplied by ut_audio_rockbox.c on the
 * player and simulator, or by the host harness.
 ****************************************************************************/

#ifndef UT_AUDIO_H
#define UT_AUDIO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct AudioSystem AudioSystem;

AudioSystem *ut_audio_create(void);

struct ut_audio_stats
{
    uint64_t frames_mixed;
    uint64_t decoded_frames;
    uint64_t decode_us;
    uint64_t underruns;
    uint64_t dropped_frames;
    size_t mem_used;
    size_t mem_peak;
    int max_voices;
};

void ut_audio_get_stats(struct ut_audio_stats *stats);

#ifdef SIMULATOR
/* Host harness benchmark: mixes `seconds` of audio from the named files as
 * fast as possible, looping them, and logs the cost per second of audio
 * split into decode and mix. Bypasses the game and its output queue. */
void ut_audio_bench(const char *dir, const char *const *files,
                    const float *pitches, int count, int seconds);
#endif

/* Called with the mixed 44.1 kHz stereo S16 output, in block order. The
 * simulator harness uses this to write UNDERTALE_AUDIO; NULL removes it. */
typedef void (*ut_audio_capture_fn)(const int16_t *frames, int count,
                                    void *user);
void ut_audio_set_capture(ut_audio_capture_fn fn, void *user);

/* Platform output. ut_audio_output_next() is called from the PCM callback
 * and only hands out finished blocks or silence. */
bool ut_audio_output_open(void);
void ut_audio_output_start(const void *data, size_t size);
void ut_audio_output_stop(void);
void ut_audio_output_pause(bool paused);
void ut_audio_output_next(const void **data, size_t *size);

#endif /* UT_AUDIO_H */
