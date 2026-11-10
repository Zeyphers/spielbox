/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the simulator-only unattended harness. It scripts
 * buttons at frames, dumps RGB565 frames as PPM and quits after a set
 * number of frames, so a run can be checked without a person at the wheel.
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ut_audio.h"
#include "ut_engine.h"
#include "ut_harness.h"
#include "ut_input.h"

extern volatile uint32_t ut_sim_buttons;
extern volatile int ut_sim_owned;

#define UT_MAX_KEYS 64

struct ut_key
{
    int frame;
    int duration;
    uint32_t bits;
};

static struct ut_key s_keys[UT_MAX_KEYS];
static int s_key_count;
static int s_shot_every;
static int s_run_frames;
static const char *s_shots;
static bool s_active;
static uint32_t s_load_us;
static FILE *s_wav;
static uint32_t s_wav_bytes;

static void ut_wav_u16(FILE *f, uint16_t v)
{
    fputc(v & 0xff, f);
    fputc((v >> 8) & 0xff, f);
}

static void ut_wav_u32(FILE *f, uint32_t v)
{
    fputc(v & 0xff, f);
    fputc((v >> 8) & 0xff, f);
    fputc((v >> 16) & 0xff, f);
    fputc((v >> 24) & 0xff, f);
}

static void ut_audio_capture(const int16_t *frames, int count, void *user)
{
    int i;

    (void)user;
    if (!s_wav)
        return;
    for (i = 0; i < count * 2; i++)
        ut_wav_u16(s_wav, (uint16_t)frames[i]);
    s_wav_bytes += (uint32_t)count * 4;
}

static void ut_audio_capture_start(void)
{
    const char *path = getenv("UNDERTALE_AUDIO");

    if (!path || !path[0])
        return;
    s_wav = fopen(path, "wb");
    if (!s_wav)
    {
        fprintf(stderr, "UNDERTALE: cannot write %s\n", path);
        return;
    }
    fwrite("RIFF", 1, 4, s_wav);
    ut_wav_u32(s_wav, 0);
    fwrite("WAVEfmt ", 1, 8, s_wav);
    ut_wav_u32(s_wav, 16);
    ut_wav_u16(s_wav, 1);
    ut_wav_u16(s_wav, 2);
    ut_wav_u32(s_wav, 44100);
    ut_wav_u32(s_wav, 44100 * 4);
    ut_wav_u16(s_wav, 4);
    ut_wav_u16(s_wav, 16);
    fwrite("data", 1, 4, s_wav);
    ut_wav_u32(s_wav, 0);
    s_wav_bytes = 0;
    ut_audio_set_capture(ut_audio_capture, NULL);
    fprintf(stderr, "UNDERTALE: audio capture -> %s\n", path);
}

void ut_harness_stop(void)
{
    if (!s_wav)
        return;
    fseek(s_wav, 4, SEEK_SET);
    ut_wav_u32(s_wav, 36 + s_wav_bytes);
    fseek(s_wav, 40, SEEK_SET);
    ut_wav_u32(s_wav, s_wav_bytes);
    fclose(s_wav);
    s_wav = NULL;
    ut_audio_set_capture(NULL, NULL);
    fprintf(stderr, "UNDERTALE: audio capture %u bytes\n",
            (unsigned)s_wav_bytes);
}

static uint32_t ut_button_name(const char *name, size_t len)
{
    struct
    {
        const char *name;
        uint32_t bit;
    } table[] =
    {
        { "MENU", UT_BTN_MENU },
        { "PLAY", UT_BTN_PLAY },
        { "LEFT", UT_BTN_LEFT },
        { "RIGHT", UT_BTN_RIGHT },
        { "SELECT", UT_BTN_SELECT },
        { "SCROLL_FWD", UT_BTN_SCROLL_FWD },
        { "SCROLL_BACK", UT_BTN_SCROLL_BACK },
        { "HOLD", UT_BTN_HOLD },
    };
    size_t i;

    for (i = 0; i < sizeof(table) / sizeof(table[0]); i++)
    {
        if (strlen(table[i].name) == len &&
            !strncmp(table[i].name, name, len))
            return table[i].bit;
    }
    return 0;
}

static uint32_t ut_parse_buttons(const char *text)
{
    uint32_t bits = 0;

    while (*text)
    {
        const char *end = strchr(text, '+');
        size_t len = end ? (size_t)(end - text) : strlen(text);

        bits |= ut_button_name(text, len);
        if (!end)
            break;
        text = end + 1;
    }
    return bits;
}

static void ut_parse_keys(const char *text)
{
    char *copy = strdup(text);
    char *save = NULL;
    char *tok;

    if (!copy)
        return;
    for (tok = strtok_r(copy, ",", &save); tok && s_key_count < UT_MAX_KEYS;
         tok = strtok_r(NULL, ",", &save))
    {
        char *first = strchr(tok, ':');
        char *second;
        int frame;
        int duration = 2;
        uint32_t bits;

        if (!first)
            continue;
        *first++ = '\0';
        second = strchr(first, ':');
        if (second)
        {
            *second++ = '\0';
            duration = atoi(second);
        }
        frame = atoi(tok);
        bits = ut_parse_buttons(first);
        if (frame < 0 || duration <= 0 || bits == 0)
            continue;

        s_keys[s_key_count].frame = frame;
        s_keys[s_key_count].duration = duration;
        s_keys[s_key_count].bits = bits;
        s_key_count++;
    }
    free(copy);
}

void ut_harness_start(void)
{
    const char *keys = getenv("UNDERTALE_KEYS");
    const char *run = getenv("UNDERTALE_RUN");
    const char *every = getenv("UNDERTALE_SHOT_EVERY");

    s_key_count = 0;
    s_shot_every = every ? atoi(every) : 0;
    s_run_frames = run ? atoi(run) : 0;
    s_shots = getenv("UNDERTALE_SHOTS");
    s_load_us = getenv("UNDERTALE_LOAD_MS") ?
                (uint32_t)atoi(getenv("UNDERTALE_LOAD_MS")) * 1000u : 0;
    s_active = (keys && *keys) || s_shots || s_run_frames > 0;

    if (keys && *keys)
        ut_parse_keys(keys);

    ut_audio_capture_start();
    fprintf(stderr, "UNDERTALE: harness %d keys, run %d, shots %s every %d\n",
            s_key_count, s_run_frames, s_shots ? s_shots : "(none)",
            s_shot_every);
}

void ut_harness_frame_begin(void)
{
    uint32_t bits = 0;
    int i;

    if (!s_active)
        return;

    /* UNDERTALE_LOAD_MS: spin without yielding, so a frame costs what it
     * does on the player and the audio queue drains as it does there. */
    if (s_load_us)
    {
        uint32_t t0 = ut_usec();

        while (ut_usec() - t0 < s_load_us)
            ;
    }

    for (i = 0; i < s_key_count; i++)
    {
        if (ut_frames >= s_keys[i].frame &&
            ut_frames < s_keys[i].frame + s_keys[i].duration)
            bits |= s_keys[i].bits;
    }
    ut_sim_buttons = bits;
    ut_sim_owned = 1;
}

static void ut_write_ppm(const char *path, const uint16_t *fb, int w, int h)
{
    FILE *f = fopen(path, "wb");
    uint8_t *row;
    int x, y;

    if (!f)
        return;
    row = malloc((size_t)w * 3);
    if (!row)
    {
        fclose(f);
        return;
    }

    fprintf(f, "P6\n%d %d\n255\n", w, h);
    for (y = 0; y < h; y++)
    {
        for (x = 0; x < w; x++)
        {
            uint16_t c = fb[(size_t)y * w + x];

            row[x * 3 + 0] = (uint8_t)(((c >> 11) & 0x1f) * 255 / 31);
            row[x * 3 + 1] = (uint8_t)(((c >> 5) & 0x3f) * 255 / 63);
            row[x * 3 + 2] = (uint8_t)((c & 0x1f) * 255 / 31);
        }
        fwrite(row, 3, (size_t)w, f);
    }
    free(row);
    fclose(f);
    fprintf(stderr, "UNDERTALE: frame %d -> %s\n", ut_frames, path);
}

void ut_harness_frame_end(const uint16_t *fb, int w, int h)
{
    char path[512];
    bool last;

    if (!s_active || !s_shots || !fb)
        return;

    last = s_run_frames > 0 && ut_frames == s_run_frames - 1;
    if (ut_frames != 0 && !last &&
        (s_shot_every <= 0 || ut_frames % s_shot_every != 0))
        return;

    snprintf(path, sizeof(path), "%s-%05d.ppm", s_shots, ut_frames);
    ut_write_ppm(path, fb, w, h);
}

bool ut_harness_should_quit(void)
{
    return s_run_frames > 0 && ut_frames >= s_run_frames;
}
