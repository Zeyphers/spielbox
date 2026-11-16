/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the game's one PCM mixer channel. ut_audio.c owns
 * the block queue; this file only starts, stops and feeds it. The channel
 * callback runs in the PCM interrupt (or SDL thread in the simulator) and
 * never touches a decoder or the heap.
 ****************************************************************************/

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "config.h"
#include "pcm_mixer.h"
#include "audio.h"
#include "audiohw.h"

#include "ut_audio.h"
#include "ut_engine.h"

#define UT_PCM_CHANNEL PCM_MIXER_CHAN_PLAYBACK

static bool s_open;

static void ut_pcm_get_more(const void **start, size_t *size)
{
    ut_audio_output_next(start, size);
}

static void ut_pcm_sampr_changed(uint32_t sampr)
{
    (void)sampr;
}

static const struct mixer_play_cbs ut_pcm_cbs =
{
    .get_more = ut_pcm_get_more,
    .sampr_changed = ut_pcm_sampr_changed,
};

bool ut_audio_output_open(void)
{
    /* The playback engine owns this channel; the game must take it over. */
    audio_stop();
    mixer_channel_stop(UT_PCM_CHANNEL);
    if (mixer_get_frequency() != 44100)
        mixer_set_frequency(44100);
    mixer_channel_set_amplitude(UT_PCM_CHANNEL, MIX_AMP_UNITY);
    ut_apply_volume();
    s_open = true;
    return true;
}

void ut_audio_output_start(const void *data, size_t size)
{
    if (!s_open)
        return;
    mixer_channel_play_data(UT_PCM_CHANNEL, &ut_pcm_cbs, data, size);
#ifdef HAVE_CS42L55
    /* Music that stopped left the DAC powered down and muted; it powers up
     * only once the clock is running. */
    audiohw_idle_powerup();
#endif
}

void ut_audio_output_stop(void)
{
    if (s_open)
        mixer_channel_stop(UT_PCM_CHANNEL);
}

void ut_audio_output_pause(bool paused)
{
    if (s_open)
        mixer_channel_play_pause(UT_PCM_CHANNEL, !paused);
}
