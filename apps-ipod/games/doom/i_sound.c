/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * DOOM's sound interface: eight DMX 8-bit effects channels plus the MUS
 * music stream.  Effects are resampled by a 16.16 fixed-point step to the
 * 44.1 kHz output; music is synthesised at 22050 Hz and interpolated to the
 * same rate.  The callback fills one small buffer, so rendering is paced by
 * the PCM clock rather than by the render loop.
 ****************************************************************************/

#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "doomdef.h"
#include "i_sound.h"
#include "sounds.h"
#include "doom_music.h"
#include "w_wad.h"
#include "z_zone.h"

#ifdef SNDSERV
FILE *sndserver;
char *sndserver_filename = "sndserver";
#endif

#define SFX_CHANNELS    8
#define SFX_RATE        11025
#define OUT_RATE        44100

struct sfx_channel
{
    int active;
    int handle;
    int id;
    int priority;
    const uint8_t *data;
    uint32_t length;
    uint32_t pos;
    uint32_t step;
    int vol_l;
    int vol_r;
};

static struct sfx_channel sfx_channels[SFX_CHANNELS];
static unsigned int sfx_generation;
static int sfx_volume = 8;
static int32_t music_buf[1024];

static int clamp_int(int v, int lo, int hi)
{
    if (v < lo)
        return lo;
    if (v > hi)
        return hi;
    return v;
}

static void set_params(struct sfx_channel *c, int vol, int sep, int pitch)
{
    int l, r;

    vol = clamp_int(vol, 0, 15) * 8;
    sep = clamp_int(sep, 0, 255);
    l = vol * (255 - sep) / 255;
    r = vol * sep / 255;
    c->vol_l = l;
    c->vol_r = r;

    pitch = clamp_int(pitch, 0, 255);
    c->step = (uint32_t)(((uint64_t)SFX_RATE * (uint64_t)pitch * 65536U)
                         / (128U * OUT_RATE));
}

static struct sfx_channel *find_handle(int handle)
{
    int i;

    for (i = 0; i < SFX_CHANNELS; i++)
        if (sfx_channels[i].active && sfx_channels[i].handle == handle)
            return &sfx_channels[i];
    return NULL;
}

void I_InitSound(void)
{
    int i;

    for (i = 0; i < SFX_CHANNELS; i++)
        sfx_channels[i].active = 0;
    sfx_generation = 0;
    MUS_Init();
}

void I_UpdateSound(void)
{
}

void I_SubmitSound(void)
{
}

void I_ShutdownSound(void)
{
    int i;

    for (i = 0; i < SFX_CHANNELS; i++)
        sfx_channels[i].active = 0;
    MUS_Stop();
}

void I_SetChannels(void)
{
}

void I_SetSfxVolume(int volume)
{
    sfx_volume = clamp_int(volume, 0, 15);
}

void I_SetMusicVolume(int volume)
{
    MUS_SetVolume(clamp_int(volume, 0, 15) * 127 / 15);
}

int I_GetSfxLumpNum(sfxinfo_t *sfxinfo)
{
    char name[9];
    int lump;

    if (!sfxinfo || !sfxinfo->name)
        return -1;
    snprintf(name, sizeof(name), "ds%s", sfxinfo->name);
    lump = W_CheckNumForName(name);
    if (lump >= 0)
        sfxinfo->data = W_CacheLumpNum(lump, PU_STATIC);
    return lump;
}

int I_StartSound(int id, int vol, int sep, int pitch, int priority)
{
    sfxinfo_t *sfx;
    const uint8_t *raw;
    int format, rate, length;
    int slot = -1;
    int i;
    struct sfx_channel *c;

    if (id <= 0 || id >= NUMSFX)
        return 0;
    sfx = &S_sfx[id];
    if (!sfx->data)
        I_GetSfxLumpNum(sfx);
    if (!sfx->data)
        return 0;

    raw = (const uint8_t *)sfx->data;
    format = raw[0] | (raw[1] << 8);
    rate = raw[2] | (raw[3] << 8);
    length = raw[4] | (raw[5] << 8) | (raw[6] << 16) | (raw[7] << 24);
    if (format != 3 || rate <= 0 || length <= 8)
        return 0;
    length -= 8;

    for (i = 0; i < SFX_CHANNELS; i++)
    {
        if (!sfx_channels[i].active)
        {
            slot = i;
            break;
        }
        if (slot < 0 || sfx_channels[i].priority < sfx_channels[slot].priority)
            slot = i;
    }
    if (slot < 0)
        return 0;

    c = &sfx_channels[slot];
    if (c->active)
        c->active = 0;

    c->active = 1;
    c->id = id;
    c->priority = priority;
    c->data = raw + 8;
    c->length = (uint32_t)length;
    c->pos = 0;
    c->handle = (int)((sfx_generation++ * SFX_CHANNELS) + slot + 1);
    set_params(c, vol, sep, pitch);
    return c->handle;
}

void I_StopSound(int handle)
{
    struct sfx_channel *c = find_handle(handle);

    if (c)
        c->active = 0;
}

int I_SoundIsPlaying(int handle)
{
    return find_handle(handle) != NULL;
}

void I_UpdateSoundParams(int handle, int vol, int sep, int pitch)
{
    struct sfx_channel *c = find_handle(handle);

    if (c)
        set_params(c, vol, sep, pitch);
}

void I_InitMusic(void)
{
    MUS_Init();
}

void I_ShutdownMusic(void)
{
    MUS_Shutdown();
}

void I_PauseSong(int handle)
{
    (void)handle;
    MUS_Pause(1);
}

void I_ResumeSong(int handle)
{
    (void)handle;
    MUS_Pause(0);
}

int I_RegisterSong(void *data)
{
    return MUS_Register(data) ? 1 : 0;
}

void I_PlaySong(int handle, int looping)
{
    if (handle == 1)
        MUS_Play(looping);
}

void I_StopSong(int handle)
{
    if (handle == 1)
        MUS_Stop();
}

void I_UnRegisterSong(int handle)
{
    if (handle == 1)
        MUS_Unregister();
}

void I_SoundFill(int16_t *stereo, int frames)
{
    int i, ch;

    if (frames > (int)(sizeof(music_buf) / sizeof(music_buf[0])))
        frames = sizeof(music_buf) / sizeof(music_buf[0]);

    MUS_Render(music_buf, frames);

    for (i = 0; i < frames; i++)
    {
        int32_t left = 0, right = 0;

        for (ch = 0; ch < SFX_CHANNELS; ch++)
        {
            struct sfx_channel *c = &sfx_channels[ch];
            uint32_t index;
            int sample;

            if (!c->active)
                continue;
            index = c->pos >> 16;
            if (index >= c->length)
            {
                c->active = 0;
                continue;
            }
            sample = (int)c->data[index] - 128;
            left += sample * c->vol_l;
            right += sample * c->vol_r;
            c->pos += c->step;
        }

        left = left + music_buf[i];
        right = right + music_buf[i];
        left = clamp_int(left, -32768, 32767);
        right = clamp_int(right, -32768, 32767);
        stereo[i * 2] = (int16_t)left;
        stereo[i * 2 + 1] = (int16_t)right;
    }
}
