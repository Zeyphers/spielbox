/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Doom MUS playback over the DOSBox DBOPL OPL2 core.  The voice allocator
 * and message handling follow the GPL Chocolate Doom OPL player: nine
 * operators, GENMIDI instruments, note-on/off, program and channel volume,
 * pitch bend, and Doom's fifteen-channel percussion mapping.
 ****************************************************************************/

#include <stdint.h>
#include <string.h>

#include "doomdef.h"
#include "doom_music.h"
#include "doom_opl.h"
#include "doom_music_freq.h"
#include "w_wad.h"
#include "z_zone.h"

#define MUS_RATE        22050
#define MUS_OUT_RATE    44100
#define MUS_TICKS       315     /* 44100 / 140 */
#define MUS_VOICES      9
#define GENMIDI_MELODIC 128
#define GENMIDI_TOTAL   175

#define GENMIDI_FIXED   0x0001
#define GENMIDI_2VOICE  0x0004

struct genmidi_op
{
    uint8_t tremolo;
    uint8_t attack;
    uint8_t sustain;
    uint8_t waveform;
    uint8_t scale;
    uint8_t level;
} __attribute__((packed));

struct genmidi_voice
{
    struct genmidi_op modulator;
    uint8_t feedback;
    struct genmidi_op carrier;
    uint8_t unused;
    int16_t base_note_offset;
} __attribute__((packed));

struct genmidi_instr
{
    uint16_t flags;
    uint8_t fine_tuning;
    uint8_t fixed_note;
    struct genmidi_voice voices[2];
} __attribute__((packed));

struct music_channel
{
    int program;
    int volume;
    int bend;
    int velocity;
    int last_velocity;
};

struct music_voice
{
    int active;
    int channel;
    int key;
    int velocity;
    int note;
    int instr_voice;
    int reg_volume;
    int freq;
    const struct genmidi_instr *instr;
};

static const uint8_t voice_op1[MUS_VOICES] =
{
    0x00, 0x01, 0x02, 0x08, 0x09, 0x0a, 0x10, 0x11, 0x12
};

static const uint8_t voice_op2[MUS_VOICES] =
{
    0x03, 0x04, 0x05, 0x0b, 0x0c, 0x0d, 0x13, 0x14, 0x15
};

static const uint8_t controller_map[10] =
{
    0x00, 0x20, 0x01, 0x07, 0x0a, 0x0b, 0x5b, 0x5d, 0x40, 0x43
};

static Chip opl;
static int music_ready;
static int music_playing;
static int music_paused;
static int music_looping;
static int music_volume = 100;
static int music_muted;
static int music_was_playing;
static int music_frame;
static int music_event_at;
static const uint8_t *music_data;
static int music_pos;
static int music_end;
static struct music_voice voices[MUS_VOICES];
static struct music_channel channels[16];
static const struct genmidi_instr *genmidi;

static int get16(const uint8_t *p)
{
    return p[0] | (p[1] << 8);
}

static void load_operator(int op, const struct genmidi_op *data, int max_level)
{
    int level = (data->scale & 0xc0) | (data->level & 0x3f);

    if (max_level)
        level |= 0x3f;

    Chip__WriteReg(&opl, 0x40 + op, level);
    Chip__WriteReg(&opl, 0x20 + op, data->tremolo);
    Chip__WriteReg(&opl, 0x60 + op, data->attack);
    Chip__WriteReg(&opl, 0x80 + op, data->sustain);
    Chip__WriteReg(&opl, 0xe0 + op, data->waveform);
}

static void voice_instrument(struct music_voice *v,
                             const struct genmidi_instr *instr,
                             int instr_voice)
{
    const struct genmidi_voice *data = &instr->voices[instr_voice];
    int op1 = voice_op1[v - voices];
    int op2 = voice_op2[v - voices];
    int modulating = (data->feedback & 0x01) == 0;

    v->instr = instr;
    v->instr_voice = instr_voice;

    load_operator(op2, &data->carrier, 1);
    load_operator(op1, &data->modulator, !modulating);
    Chip__WriteReg(&opl, 0xc0 + (v - voices),
                   (data->feedback & 0x0f) | 0x30);
    v->reg_volume = -1;
}

static int voice_frequency(const struct music_voice *v)
{
    int note = v->note;
    int bend, block, index, fnum;
    int offset;

    if (!(v->instr->flags & GENMIDI_FIXED))
    {
        offset = v->instr->voices[v->instr_voice].base_note_offset;
        note += offset;
    }
    if (note < 0)
        note = 0;
    if (note > 127)
        note = 127;

    bend = channels[v->channel].bend;
    block = note / 12;
    index = (note % 12) * 64 + bend;
    while (index < 0)
    {
        index += 768;
        block--;
    }
    while (index >= 768)
    {
        index -= 768;
        block++;
    }
    if (block < 0)
        block = 0;
    if (block > 7)
        block = 7;

    fnum = mus_fnum_table[index];
    return fnum | (block << 10);
}

static void voice_volume(struct music_voice *v)
{
    const struct genmidi_voice *gm = &v->instr->voices[v->instr_voice];
    int full, op_volume, reg;
    int chvol = channels[v->channel].volume;

    if (music_muted || music_volume <= 0 || chvol <= 0)
        full = 0;
    else
        full = (v->velocity * chvol * music_volume) / (127 * 127);

    if (full <= 0)
        reg = 0x3f | (gm->carrier.scale & 0xc0);
    else
    {
        op_volume = 0x3f - gm->carrier.level;
        reg = (op_volume * full) / 128;
        if (reg > 0x3f)
            reg = 0x3f;
        reg = (0x3f - reg) | (gm->carrier.scale & 0xc0);
    }

    if (reg == v->reg_volume)
        return;
    v->reg_volume = reg;
    Chip__WriteReg(&opl, 0x40 + voice_op2[v - voices], reg);
    if (gm->feedback & 0x01)
        Chip__WriteReg(&opl, 0x40 + voice_op1[v - voices], reg);
}

static void voice_key_off(struct music_voice *v)
{
    if (!v->active)
        return;
    Chip__WriteReg(&opl, 0xb0 + (v - voices), (v->freq >> 8) & 0x1f);
    v->active = 0;
}

static void voice_key_on(struct music_voice *v, int channel, int key,
                         const struct genmidi_instr *instr, int instr_voice,
                         int velocity)
{
    int index = v - voices;

    v->active = 1;
    v->channel = channel;
    v->key = key;
    v->velocity = velocity;
    v->note = (instr->flags & GENMIDI_FIXED) ? instr->fixed_note : key;
    voice_instrument(v, instr, instr_voice);
    voice_volume(v);
    v->freq = voice_frequency(v);
    Chip__WriteReg(&opl, 0xa0 + index, v->freq & 0xff);
    Chip__WriteReg(&opl, 0xb0 + index, ((v->freq >> 8) & 0x1f) | 0x20);
}

static struct music_voice *get_voice(void)
{
    int i;

    for (i = 0; i < MUS_VOICES; i++)
        if (!voices[i].active)
            return &voices[i];

    for (i = 0; i < MUS_VOICES; i++)
        if (voices[i].instr_voice != 0)
        {
            voice_key_off(&voices[i]);
            return &voices[i];
        }

    for (i = 0; i < MUS_VOICES; i++)
        if (voices[i].channel == 9)
        {
            voice_key_off(&voices[i]);
            return &voices[i];
        }

    voice_key_off(&voices[0]);
    return &voices[0];
}

static void note_off(int channel, int key)
{
    int i;

    for (i = 0; i < MUS_VOICES; i++)
        if (voices[i].active && voices[i].channel == channel
            && voices[i].key == key)
            voice_key_off(&voices[i]);
}

static void note_on(int channel, int key, int velocity)
{
    const struct genmidi_instr *instr;
    struct music_voice *v;

    if (channel == 15)
    {
        if (key < 35 || key > 81)
            return;
        instr = genmidi + GENMIDI_MELODIC + key - 35;
    }
    else
        instr = genmidi + channels[channel].program;
    if (!instr)
        return;

    note_off(channel, key);
    v = get_voice();
    voice_key_on(v, channel, key, instr, 0, velocity);
    if (instr->flags & GENMIDI_2VOICE)
    {
        v = get_voice();
        voice_key_on(v, channel, key, instr, 1, velocity);
    }
}

static int read_byte(void)
{
    if (music_pos >= music_end)
        return -1;
    return music_data[music_pos++];
}

static int read_varlen(void)
{
    int value = 0;
    int b;
    int i;

    for (i = 0; i < 4; i++)
    {
        b = read_byte();
        if (b < 0)
            return 0;
        value = (value << 7) | (b & 0x7f);
        if (!(b & 0x80))
            break;
    }
    return value;
}

static void process_event(void)
{
    int desc, type, channel, key, value, delay;

    if (music_pos >= music_end)
    {
        music_playing = 0;
        return;
    }
    desc = read_byte();
    if (desc < 0)
    {
        music_playing = 0;
        return;
    }
    type = (desc >> 4) & 7;
    channel = desc & 15;

    switch (type)
    {
      case 0: /* release key */
        key = read_byte();
        if (key >= 0)
            note_off(channel, key & 0x7f);
        break;

      case 1: /* press key */
        key = read_byte();
        if (key < 0)
            break;
        if (key & 0x80)
        {
            value = read_byte();
            if (value < 0)
                break;
            channels[channel].last_velocity = value & 0x7f;
        }
        else
            value = channels[channel].last_velocity;
        channels[channel].velocity = value;
        note_on(channel, key & 0x7f, value);
        break;

      case 2: /* pitch wheel */
        value = read_byte();
        if (value >= 0)
            channels[channel].bend = (value - 128) >> 1;
        break;

      case 3: /* system event */
        (void)read_byte();
        break;

      case 4: /* controller */
        value = read_byte();
        key = read_byte();
        if (value < 0 || key < 0)
            break;
        if (value == 0)
            channels[channel].program = key & 0x7f;
        else if (value == 7)
        {
            channels[channel].volume = key & 0x7f;
            for (int i = 0; i < MUS_VOICES; i++)
                if (voices[i].active && voices[i].channel == channel)
                    voice_volume(&voices[i]);
        }
        else if (value >= 1 && value <= 9)
            (void)controller_map[value];
        break;

      case 6: /* score end */
        if (music_looping)
        {
            music_pos = get16(music_data + 6);
            music_event_at = music_frame + 1;
        }
        else
            music_playing = 0;
        return;

      default:
        music_playing = 0;
        return;
    }

    if (desc & 0x80)
    {
        delay = read_varlen();
        music_event_at = music_frame + delay * MUS_TICKS;
    }
    else
        music_event_at = music_frame;
}

void MUS_Init(void)
{
    int lump;

    if (music_ready)
        return;
    lump = W_CheckNumForName("GENMIDI");
    if (lump < 0)
        return;

    genmidi = (const struct genmidi_instr *)((const uint8_t *)
              W_CacheLumpNum(lump, PU_STATIC) + 8);
    if (memcmp((const uint8_t *)genmidi - 8, "#OPL_II#", 8) != 0)
    {
        genmidi = NULL;
        return;
    }

    DBOPL_InitTables();
    Chip__Chip(&opl);
    Chip__Setup(&opl, MUS_RATE);
    Chip__WriteReg(&opl, 0x105, 0x00);
    music_ready = 1;
}

void MUS_Shutdown(void)
{
    MUS_Stop();
    music_ready = 0;
    genmidi = NULL;
}

int MUS_Register(const void *data)
{
    const uint8_t *p = data;
    int start, length;

    if (!p || memcmp(p, "MUS\x1a", 4) != 0)
        return 0;
    start = get16(p + 6);
    length = get16(p + 4);
    if (start <= 0 || length <= 0 || start > 65535)
        return 0;

    MUS_Init();
    if (!music_ready)
        return 0;

    music_data = p;
    music_pos = start;
    music_end = start + length;
    return 1;
}

void MUS_Unregister(void)
{
    MUS_Stop();
    music_data = NULL;
}

void MUS_Stop(void)
{
    int i;

    for (i = 0; i < MUS_VOICES; i++)
        voice_key_off(&voices[i]);
    music_playing = 0;
    music_paused = 0;
}

void MUS_Play(int looping)
{
    int i;

    if (!music_ready || !music_data)
        return;
    MUS_Stop();
    music_looping = looping;
    music_pos = get16(music_data + 6);
    music_end = music_pos + get16(music_data + 4);
    music_event_at = 0;
    music_frame = 0;
    music_paused = 0;
    music_muted = 0;
    music_playing = 1;
    music_was_playing = 1;
    for (i = 0; i < 16; i++)
    {
        channels[i].program = 0;
        channels[i].volume = 127;
        channels[i].bend = 0;
        channels[i].velocity = 127;
        channels[i].last_velocity = 127;
    }
}

void MUS_Pause(int paused)
{
    music_paused = paused != 0;
}

void MUS_SetVolume(int volume)
{
    int i;

    if (volume < 0)
        volume = 0;
    if (volume > 127)
        volume = 127;

    if (volume == 0 && music_volume != 0)
    {
        music_was_playing = music_playing;
        music_muted = 1;
        MUS_Stop();
    }
    else if (volume > 0 && music_muted)
    {
        music_muted = 0;
        if (music_was_playing)
            MUS_Play(music_looping);
    }
    music_volume = volume;

    for (i = 0; i < MUS_VOICES; i++)
        if (voices[i].active)
            voice_volume(&voices[i]);
}

void MUS_Render(int32_t *out, int frames)
{
    int i;
    int32_t sample = 0;
    int32_t previous = 0;
    int32_t current = 0;

    if (!music_ready || !music_playing || music_paused || music_muted
        || music_volume <= 0)
    {
        memset(out, 0, frames * sizeof(*out));
        return;
    }

    for (i = 0; i < frames; i++)
    {
        while (music_playing && music_event_at <= music_frame)
            process_event();

        if ((music_frame & 1) == 0)
        {
            previous = current;
            Chip__GenerateBlock2(&opl, 1, &sample);
            current = sample;
        }
        out[i] = (previous + current) / 2;
        music_frame++;
    }
}

int MUS_IsPlaying(void)
{
    return music_playing;
}
