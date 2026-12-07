/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Rockbox backend for DOOM.  The engine still thinks it is talking to a
 * DOS machine: this file supplies the clock, the zone, files under /DOOM,
 * the 320x200 to 320x240 screen and the click wheel controls.
 *
 * Parts:
 *   - files and paths
 *   - memory
 *   - video
 *   - input
 *   - engine callbacks
 *   - the screen
 *   - the cover
 ****************************************************************************/

#include "games/game_quit.h"
#include "games/game_options.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <setjmp.h>
#include <ctype.h>
#include <stdint.h>

#include "config.h"
#include "system.h"
#include "kernel.h"
#include "lcd.h"
#include "font.h"
#include "button.h"
#include "backlight.h"
#include "file.h"
#include "dir.h"
#include "core_alloc.h"
#include "audio.h"
#include "pcm_mixer.h"
#include "audiohw.h"
#include "settings/settings.h"
#include "system/activity.h"
#include "draw/viewport.h"
#include "widgets/splash.h"
#include "root_menu.h"
#include "events.h"

/* Rockbox's font.h defines these as firmware identifiers.  DOOM has its
 * own VERSION and its own boolean constants. */
#undef VERSION
#undef true
#undef false

#include "doomdef.h"
#include "doomstat.h"
#include "d_event.h"
#include "d_main.h"
#include "d_net.h"
#include "g_game.h"
#include "i_system.h"
#include "i_video.h"
#include "i_sound.h"
#include "m_argv.h"
#include "m_misc.h"
#include "m_menu.h"
#include "w_wad.h"
#include "z_zone.h"

#include "games/doom/doom_podbox.h"

extern boolean menuactive;
extern int messageToPrint;

#define DOOM_DIR        "/DOOM"
#define DOOM_ZONE_MAX   (8 * 1024 * 1024)
#define DOOM_RESERVE    (512 * 1024)
#define DOOM_TURN_CLICK 682	/* one 96-position click, in <<16 angle units */

int mb_used = 8;

static int zone_handle;
static int zone_size;
static byte *zone_data;

static fb_data palette565[256];
static bool palette_ready;
static bool show_fps;           /* the game's Show FPS option */
static bool screen_taken;

static jmp_buf *abort_jmp;
static int abort_code;
static char abort_msg[256];

static long time_base;

#define DOOM_PCM_FRAMES MIX_FRAME_SAMPLES
#define DOOM_OUT_RATE 44100
static int16_t doom_pcm[DOOM_PCM_FRAMES * 2];
static bool doom_pcm_started;

#ifdef SIMULATOR
static FILE *doom_wav;
static uint32_t doom_wav_bytes;

static void doom_wav_open(void)
{
    const char *path = getenv("DOOM_AUDIO");
    unsigned char header[44] = { 0 };

    if (!path || !*path)
        return;
    doom_wav = fopen(path, "wb");
    if (!doom_wav)
        return;
    memcpy(header, "RIFF", 4);
    memcpy(header + 8, "WAVEfmt ", 8);
    header[16] = 16;
    header[20] = 1;
    header[22] = 2;
    header[24] = 44100 & 0xff;
    header[25] = (44100 >> 8) & 0xff;
    header[28] = 44100 * 4 & 0xff;
    header[29] = (44100 * 4 >> 8) & 0xff;
    header[32] = 4;
    header[34] = 16;
    memcpy(header + 36, "data", 4);
    fwrite(header, 1, sizeof(header), doom_wav);
    doom_wav_bytes = 0;
}

static void doom_wav_close(void)
{
    unsigned char size[4];

    if (!doom_wav)
        return;
    size[0] = (doom_wav_bytes + 36) & 0xff;
    size[1] = ((doom_wav_bytes + 36) >> 8) & 0xff;
    size[2] = ((doom_wav_bytes + 36) >> 16) & 0xff;
    size[3] = ((doom_wav_bytes + 36) >> 24) & 0xff;
    fseek(doom_wav, 4, SEEK_SET);
    fwrite(size, 1, 4, doom_wav);
    size[0] = doom_wav_bytes & 0xff;
    size[1] = (doom_wav_bytes >> 8) & 0xff;
    size[2] = (doom_wav_bytes >> 16) & 0xff;
    size[3] = (doom_wav_bytes >> 24) & 0xff;
    fseek(doom_wav, 40, SEEK_SET);
    fwrite(size, 1, 4, doom_wav);
    fclose(doom_wav);
    doom_wav = NULL;
}
#endif

static void doom_pcm_get_more(const void **start, size_t *size)
{
    I_SoundFill(doom_pcm, DOOM_PCM_FRAMES);
#ifdef SIMULATOR
    if (doom_wav)
    {
        fwrite(doom_pcm, sizeof(int16_t), DOOM_PCM_FRAMES * 2, doom_wav);
        doom_wav_bytes += DOOM_PCM_FRAMES * 4;
    }
#endif
    *start = doom_pcm;
    *size = sizeof(doom_pcm);
}

static const struct mixer_play_cbs doom_pcm_cbs =
{
    doom_pcm_get_more,
    NULL,
};

static void doom_audio_start(void)
{
    if (doom_pcm_started)
        return;
#ifdef SIMULATOR
    doom_wav_open();
#endif
    mixer_set_frequency(DOOM_OUT_RATE);
    mixer_channel_play_data(PCM_MIXER_CHAN_PLAYBACK, &doom_pcm_cbs, NULL, 0);
#ifdef HAVE_CS42L55
    /* Music that stopped left the DAC powered down and muted; it powers up
     * only once the clock is running. */
    audiohw_idle_powerup();
#endif
    doom_pcm_started = true;
}

static void doom_audio_stop(void)
{
    if (!doom_pcm_started)
        return;
    mixer_channel_stop(PCM_MIXER_CHAN_PLAYBACK);
    doom_pcm_started = false;
#ifdef SIMULATOR
    doom_wav_close();
#endif
}

static int pending_turn;

static ticcmd_t basecmd;

static bool keys_down[5];
static int wheel_last = -1;
static bool use_down;
static int use_tick;
static int last_use_tick = -100;
static bool menu_cancelled;
static bool weapon_chord;
static bool strafe_chord;
static bool hold_seen;

enum
{
    P_MENU,
    P_PLAY,
    P_SELECT,
    P_LEFT,
    P_RIGHT,
    P_COUNT
};

static const long key_bits[P_COUNT] =
{
    BUTTON_MENU, BUTTON_PLAY, BUTTON_SELECT, BUTTON_LEFT, BUTTON_RIGHT,
};

#ifdef SIMULATOR
/* Scripted input for the simulator regression run.  DOOM_KEYS is a comma
 * separated list of t=<game tic>:BUTTON[+BUTTON][:duration] entries; the
 * default duration is two tics.  A wheel button held for n tics produces one
 * wheel click on each of those tics. */
#define TEST_MAX_KEYS   64
#define TEST_MAX_EVENTS 512

struct test_key
{
    int tic;
    int duration;
    long buttons;
    int wheel;
    bool started;
    bool released;
    bool hold;
    int wheel_sent;
};

struct test_event
{
    long button;
    bool release;
};

static struct test_key test_keys[TEST_MAX_KEYS];
static int test_key_count;
static struct test_event test_events[TEST_MAX_EVENTS];
static int test_event_count;
static int test_event_head;
static long test_status;
static bool test_hold;
static bool test_active;
static int test_run;
static const char *test_shots;
static int test_shot_every;
static int test_shot_number;
static int test_last_shot_tic = -1;

static void test_push(long button, bool release)
{
    if (test_event_count >= TEST_MAX_EVENTS)
        return;
    test_events[test_event_count].button = button;
    test_events[test_event_count].release = release;
    test_event_count++;
}

static void test_parse_keys(const char *spec)
{
    char buf[512];
    char *entry, *entry_save;

    if (!spec || !*spec)
        return;
    snprintf(buf, sizeof(buf), "%s", spec);

    for (entry = strtok_r(buf, ",", &entry_save); entry;
         entry = strtok_r(NULL, ",", &entry_save))
    {
        char *p = entry;
        char *name, *name_save;
        char *time, *duration;
        int tic;
        int ticks = 2;
        long buttons = 0;
        int wheel = 0;
        bool hold = false;

        while (*p && isspace((unsigned char)*p))
            p++;
        if (strncmp(p, "t=", 2) != 0)
            continue;
        tic = atoi(p + 2);
        time = strchr(p, ':');
        if (!time)
            continue;
        name = time + 1;
        duration = strchr(name, ':');
        if (duration)
        {
            *duration++ = 0;
            ticks = atoi(duration);
            if (ticks < 1)
                ticks = 1;
        }

        for (name = strtok_r(name, "+", &name_save); name;
             name = strtok_r(NULL, "+", &name_save))
        {
            while (*name && isspace((unsigned char)*name))
                name++;
            if (!strcmp(name, "SELECT"))
                buttons |= BUTTON_SELECT;
            else if (!strcmp(name, "MENU"))
                buttons |= BUTTON_MENU;
            else if (!strcmp(name, "PLAY"))
                buttons |= BUTTON_PLAY;
            else if (!strcmp(name, "LEFT"))
                buttons |= BUTTON_LEFT;
            else if (!strcmp(name, "RIGHT"))
                buttons |= BUTTON_RIGHT;
            else if (!strcmp(name, "WHEEL_FWD"))
                wheel = 1;
            else if (!strcmp(name, "WHEEL_BACK"))
                wheel = -1;
            else if (!strcmp(name, "HOLD"))
                hold = true;
        }

        if (test_key_count >= TEST_MAX_KEYS || (!buttons && !wheel && !hold))
            continue;
        test_keys[test_key_count].tic = tic;
        test_keys[test_key_count].duration = ticks;
        test_keys[test_key_count].buttons = buttons;
        test_keys[test_key_count].wheel = wheel;
        test_keys[test_key_count].started = false;
        test_keys[test_key_count].released = false;
        test_keys[test_key_count].hold = hold;
        test_keys[test_key_count].wheel_sent = 0;
        test_key_count++;
    }
}

static void test_start(void)
{
    const char *keys = getenv("DOOM_KEYS");
    const char *every = getenv("DOOM_SHOT_EVERY");
    const char *run = getenv("DOOM_RUN");

    test_key_count = 0;
    test_event_count = 0;
    test_event_head = 0;
    test_status = 0;
    test_hold = false;
    test_shot_number = 0;
    test_last_shot_tic = -1;
    test_shots = getenv("DOOM_SHOTS");
    test_shot_every = every ? atoi(every) : 0;
    test_run = run ? atoi(run) : 0;
    test_active = keys || run || test_shots;

    if (test_shots && *test_shots)
        mkdir(test_shots);
    test_parse_keys(keys);
}

static void test_update(void)
{
    int i, k, now;

    if (!test_active)
        return;
    now = gametic;
    for (i = 0; i < test_key_count; i++)
    {
        struct test_key *e = &test_keys[i];

        if (!e->started && now >= e->tic)
        {
            e->started = true;
            for (k = 0; k < P_COUNT; k++)
            {
                if (e->buttons & key_bits[k])
                {
                    test_push(key_bits[k], false);
                    test_status |= key_bits[k];
                }
            }
            if (e->hold)
                test_hold = true;
        }
        if (e->started && !e->released && now >= e->tic + e->duration)
        {
            e->released = true;
            for (k = 0; k < P_COUNT; k++)
            {
                if (e->buttons & key_bits[k])
                {
                    test_push(key_bits[k], true);
                    test_status &= ~key_bits[k];
                }
            }
            if (e->hold)
                test_hold = false;
        }
        while (e->wheel && e->wheel_sent < e->duration
               && now >= e->tic + e->wheel_sent)
        {
            test_push(e->wheel > 0 ? BUTTON_SCROLL_FWD : BUTTON_SCROLL_BACK,
                      false);
            e->wheel_sent++;
        }
    }
}

static long test_button_get(void)
{
    struct test_event *e;

    if (test_event_head >= test_event_count)
    {
        test_event_head = 0;
        test_event_count = 0;
        return BUTTON_NONE;
    }
    e = &test_events[test_event_head++];
    return e->release ? e->button | BUTTON_REL : e->button;
}

static void test_shot(void)
{
    unsigned char row[LCD_WIDTH * 3];
    char path[512];
    FILE *f;
    int x, y;

    if (!test_active || !test_shots || test_shot_every <= 0
        || gametic == test_last_shot_tic
        || gametic % test_shot_every != 0)
        return;
    test_last_shot_tic = gametic;
    snprintf(path, sizeof(path), "%s/shot-%05d.ppm", test_shots,
             test_shot_number++);
    f = fopen(path, "wb");
    if (!f)
        return;
    fprintf(f, "P6\n%d %d\n255\n", LCD_WIDTH, LCD_HEIGHT);
    for (y = 0; y < LCD_HEIGHT; y++)
    {
        for (x = 0; x < LCD_WIDTH; x++)
        {
            unsigned v = *FBADDR(x, y);

            row[x * 3] = ((v >> 11) & 0x1f) * 255 / 31;
            row[x * 3 + 1] = ((v >> 5) & 0x3f) * 255 / 63;
            row[x * 3 + 2] = (v & 0x1f) * 255 / 31;
        }
        fwrite(row, 1, sizeof(row), f);
    }
    fclose(f);
}

static void test_check_run(void)
{
    if (test_active && test_run > 0 && gametic >= test_run)
        I_Quit();
}
#endif /* SIMULATOR */

static long read_button(void)
{
#ifdef SIMULATOR
    if (test_active)
        return test_button_get();
#endif
    if (game_quit_requested())
        I_Quit();
    return button_get(false);
}

static int read_button_status(void)
{
#ifdef SIMULATOR
    if (test_active)
        return (int)test_status;
#endif
    return button_status();
}

static bool read_button_hold(void)
{
#ifdef SIMULATOR
    if (test_active)
        return test_hold;
#endif
    return button_hold();
}

/** files and paths **/

static bool name_eq(const char *a, const char *b)
{
    while (*a && *b)
    {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
            return false;
        a++;
        b++;
    }
    return *a == 0 && *b == 0;
}

static bool resolve_path(const char *name, char *out, size_t cap,
                         bool must_exist)
{
    const char *base = name;
    struct dirent *ent;
    DIR *dir;
    bool found = false;

    if (!name || !*name)
        return false;

    if (base[0] == '.' && base[1] == '/')
        base += 2;

    if (base[0] == '/')
    {
        snprintf(out, cap, "%s", base);
        return !must_exist || file_exists(out);
    }

    if (strchr(base, '/'))
    {
        snprintf(out, cap, "%s", base);
        return !must_exist || file_exists(out);
    }

    snprintf(out, cap, DOOM_DIR "/%s", base);
    if (file_exists(out))
        return true;

    dir = opendir(DOOM_DIR);
    if (!dir)
        return !must_exist;

    while ((ent = readdir(dir)))
    {
        if (!name_eq(ent->d_name, base))
            continue;
        snprintf(out, cap, DOOM_DIR "/%.*s",
                 (int)(cap - sizeof(DOOM_DIR) - 1), ent->d_name);
        found = true;
        break;
    }
    closedir(dir);

    return found || !must_exist;
}

static bool wad_path(char *out, size_t cap)
{
    static const char *const names[] =
    {
        "doom.wad", "doomu.wad", "doom1.wad",
    };
    size_t i;

    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (resolve_path(names[i], out, cap, true))
            return true;

    return false;
}

int I_FileOpen(const char *name, int mode)
{
    char path[256];

    if (!resolve_path(name, path, sizeof(path), mode == I_MODE_READ))
        return -1;

    if (mode == I_MODE_WRITE)
        return open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);

    return open(path, O_RDONLY, 0666);
}

int I_FileRead(int handle, void *buf, int count)
{
    byte *p = buf;
    int total = 0;

    while (total < count)
    {
        int n = read(handle, p + total, count - total);

        if (n <= 0)
            break;
        total += n;
    }

    return total;
}

int I_FileWrite(int handle, const void *buf, int count)
{
    const byte *p = buf;
    int total = 0;

    while (total < count)
    {
        int n = write(handle, p + total, count - total);

        if (n <= 0)
            break;
        total += n;
    }

    return total;
}

int I_FileSeek(int handle, int offset)
{
    return (int)lseek(handle, offset, SEEK_SET);
}

int I_FileLength(int handle)
{
    int current = (int)lseek(handle, 0, SEEK_CUR);
    int end = (int)lseek(handle, 0, SEEK_END);

    if (current >= 0)
        lseek(handle, current, SEEK_SET);

    return end;
}

void I_FileClose(int handle)
{
    close(handle);
}

int I_FileExists(const char *name)
{
    char path[256];

    return resolve_path(name, path, sizeof(path), true)
           && file_exists(path);
}

int I_MakeDir(const char *name)
{
    return mkdir(name);
}

/** memory **/

#if defined(ROCKBOX) && !defined(SIMULATOR)
/* The engine's small allocations (WAD directory, config strings) go through
 * core_alloc as well. They are pinned because the engine keeps raw pointers
 * across calls that can yield. */
typedef struct
{
    int handle;
    size_t size;
} doom_alloc_t;

void *malloc(size_t size)
{
    doom_alloc_t *a;
    int handle;

    if (size == 0)
        size = 1;
    handle = core_alloc(sizeof(*a) + size);
    if (handle <= 0)
        return NULL;

    a = core_get_data_pinned(handle);
    a->handle = handle;
    a->size = size;
    return a + 1;
}

void *calloc(size_t count, size_t size)
{
    size_t total;
    void *p;

    if (count && size > (size_t)-1 / count)
        return NULL;
    total = count * size;
    p = malloc(total);
    if (p)
        memset(p, 0, total);
    return p;
}

void free(void *ptr)
{
    doom_alloc_t *a;
    int handle;

    if (!ptr)
        return;
    a = (doom_alloc_t *)ptr - 1;
    handle = a->handle;
    core_put_data_pinned(a);
    core_free(handle);
}

void *realloc(void *ptr, size_t size)
{
    doom_alloc_t *a;
    void *p;
    size_t copy;

    if (!ptr)
        return malloc(size);
    if (size == 0)
    {
        free(ptr);
        return NULL;
    }

    a = (doom_alloc_t *)ptr - 1;
    p = malloc(size);
    if (!p)
        return NULL;
    copy = a->size < size ? a->size : size;
    memcpy(p, ptr, copy);
    free(ptr);
    return p;
}
#endif /* ROCKBOX && !SIMULATOR */

static bool zone_take(void)
{
    static const int sizes[] =
    {
        8, 7, 6, 5, 4, 3,
    };
    size_t i;

    /* The playback buffer keeps nearly all of core until it is handed back,
     * playing or paused alike. */
    audio_hard_stop();

    for (i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++)
    {
        size_t need = (size_t)sizes[i] * 1024 * 1024;

        if (core_allocatable() < need + DOOM_RESERVE)
            continue;

        zone_handle = core_alloc(need);
        if (zone_handle > 0)
        {
            zone_data = core_get_data_pinned(zone_handle);
            zone_size = need;
            return true;
        }
    }

    return false;
}

static void zone_give_back(void)
{
    if (zone_handle > 0)
    {
        core_put_data_pinned(zone_data);
        core_free(zone_handle);
    }
    zone_handle = 0;
    zone_data = NULL;
    zone_size = 0;
}

int I_GetHeapSize(void)
{
    return zone_size;
}

byte *I_ZoneBase(int *size)
{
    if (!zone_data)
        I_Error("I_ZoneBase: no zone");

    *size = zone_size;
    return zone_data;
}

byte *I_AllocLow(int length)
{
    static byte lowmem[SCREENWIDTH * SCREENHEIGHT * 4];

    if (length > (int)sizeof(lowmem))
        I_Error("I_AllocLow: %i bytes is too much", length);

    memset(lowmem, 0, length);
    return lowmem;
}

/** video **/

static void palette_sink(const byte *pal)
{
    int i;

    for (i = 0; i < 256; i++)
        palette565[i] = LCD_RGBPACK(pal[i * 3], pal[i * 3 + 1],
                                    pal[i * 3 + 2]);
    palette_ready = true;
}

/* Frames drawn over the last second, bottom left. */
static void draw_fps(void)
{
    static long since;
    static int frames, shown;
    char text[16];

    frames++;
    if (TIME_AFTER(current_tick, since + HZ))
    {
        shown = frames;
        frames = 0;
        since = current_tick;
    }
    snprintf(text, sizeof(text), "%d fps", shown);
    lcd_setfont(FONT_SYSFIXED);
    lcd_set_drawmode(DRMODE_SOLID);
    lcd_set_foreground(LCD_WHITE);
    lcd_set_background(LCD_BLACK);
    lcd_putsxy(2, LCD_HEIGHT - 10, text);
}

static void frame_sink(const byte *fb, const byte *pal)
{
    int y;

    if (!palette_ready)
        palette_sink(pal);

    for (y = 0; y < LCD_HEIGHT; y++)
    {
        int sy = y - (y + 1) / 6;
        const byte *src = fb + sy * SCREENWIDTH;
        fb_data *dst = FBADDR(0, y);
        int x;

        for (x = 0; x < SCREENWIDTH; x++)
            dst[x] = palette565[src[x]];
    }

    if (show_fps)
        draw_fps();
    lcd_update();
#ifdef SIMULATOR
    test_shot();
#endif
}

/** input **/

static void post_key(int type, int key)
{
    event_t ev;

    ev.type = type;
    ev.data1 = key;
    ev.data2 = ev.data3 = 0;
    D_PostEvent(&ev);
}

static void release_game_keys(void)
{
    if (keys_down[P_MENU])
        post_key(ev_keyup, key_up);
    if (keys_down[P_PLAY])
        post_key(ev_keyup, key_down);
    if (keys_down[P_SELECT])
        post_key(ev_keyup, key_fire);
    if (keys_down[P_LEFT])
        post_key(ev_keyup, key_strafeleft);
    if (keys_down[P_RIGHT])
        post_key(ev_keyup, key_straferight);
    if (use_down)
    {
        post_key(ev_keyup, key_use);
        use_down = false;
    }
}

static bool game_active(void)
{
    return gamestate == GS_LEVEL && !menuactive && !messageToPrint;
}

static bool prompt_active(void)
{
    return messageToPrint != 0;
}

static void menu_key(int key)
{
    post_key(ev_keydown, key);
}

static void press_key(int k)
{
    if (prompt_active())
    {
        if (k == P_SELECT)
            menu_key('y');
        else if (k == P_MENU)
            menu_key('n');
        return;
    }

    if (menuactive)
    {
        switch (k)
        {
            case P_MENU:   menu_key(KEY_ESCAPE); break;
            case P_SELECT: menu_key(KEY_ENTER); break;
            case P_LEFT:   menu_key(KEY_LEFTARROW); break;
            case P_RIGHT:  menu_key(KEY_RIGHTARROW); break;
        }
        return;
    }

    switch (k)
    {
        case P_MENU:
            if (keys_down[P_SELECT] && game_active())
            {
                release_game_keys();
                menu_cancelled = true;
                menu_key(KEY_ESCAPE);
                break;
            }
            if (keys_down[P_PLAY] && game_active())
            {
                release_game_keys();
                weapon_chord = true;
                G_NextWeapon();
                break;
            }
            menu_cancelled = false;
            weapon_chord = false;
            post_key(ev_keydown, key_up);
            break;

        case P_PLAY:
            if (keys_down[P_MENU] && game_active())
            {
                release_game_keys();
                weapon_chord = true;
                G_NextWeapon();
                break;
            }
            if (!game_active())
                break;
            post_key(ev_keydown, key_down);
            break;

        case P_SELECT:
            if (keys_down[P_MENU] && game_active())
            {
                release_game_keys();
                menu_cancelled = true;
                menu_key(KEY_ESCAPE);
                break;
            }
            if (!game_active())
                break;
            post_key(ev_keydown, key_fire);
            break;

        case P_LEFT:
        case P_RIGHT:
            if (keys_down[k == P_LEFT ? P_RIGHT : P_LEFT] && game_active())
            {
                release_game_keys();
                strafe_chord = true;
                menu_key(KEY_TAB);
                break;
            }
            if (!game_active())
                break;
            post_key(ev_keydown, k == P_LEFT ? key_strafeleft
                                             : key_straferight);
            break;
    }
}

static void release_key(int k)
{
    switch (k)
    {
        case P_MENU:
            if (!menu_cancelled && !weapon_chord)
                post_key(ev_keyup, key_up);
            if (!keys_down[P_SELECT])
                menu_cancelled = false;
            if (!keys_down[P_PLAY])
                weapon_chord = false;
            break;
        case P_PLAY:
            if (!weapon_chord && !keys_down[P_MENU])
                post_key(ev_keyup, key_down);
            if (!keys_down[P_MENU])
                weapon_chord = false;
            break;
        case P_SELECT:
            if (!keys_down[P_MENU])
                post_key(ev_keyup, key_fire);
            break;
        case P_LEFT:
            if (!strafe_chord)
                post_key(ev_keyup, key_strafeleft);
            break;
        case P_RIGHT:
            if (!strafe_chord)
                post_key(ev_keyup, key_straferight);
            break;
    }

    if (!keys_down[P_LEFT] && !keys_down[P_RIGHT])
        strafe_chord = false;
}

static void input_reset(void)
{
    memset(keys_down, 0, sizeof(keys_down));
    wheel_last = -1;
    use_down = false;
    use_tick = 0;
    last_use_tick = -100;
    menu_cancelled = false;
    weapon_chord = false;
    strafe_chord = false;
    hold_seen = false;
    pending_turn = 0;
    memset(&basecmd, 0, sizeof(basecmd));
    button_clear_queue();
}

static void input_frame(int clicks)
{
    int k;

    if (read_button_hold())
    {
        if (!hold_seen)
        {
            hold_seen = true;
            if (!menuactive && !prompt_active())
            {
                release_game_keys();
                menu_key(KEY_ESCAPE);
            }
        }
    }
    else
        hold_seen = false;

    if (prompt_active())
        return;

    if (menuactive)
    {
        while (clicks > 0)
        {
            menu_key(KEY_UPARROW);
            clicks--;
        }
        while (clicks < 0)
        {
            menu_key(KEY_DOWNARROW);
            clicks++;
        }
        return;
    }

    if (game_active() && clicks)
    {
        int turn = clicks * DOOM_TURN_CLICK;

        if (clicks > 6 || clicks < -6)
            turn = turn * 3 / 2;
        pending_turn -= turn;
        if (pending_turn > 32767)
            pending_turn = 32767;
        else if (pending_turn < -32768)
            pending_turn = -32768;
    }

    if (use_down && gametic != use_tick)
    {
        post_key(ev_keyup, key_use);
        use_down = false;
    }

    if (game_active() && keys_down[P_MENU] && !menu_cancelled
        && !weapon_chord && gametic - last_use_tick >= 6)
    {
        post_key(ev_keydown, key_use);
        use_down = true;
        use_tick = gametic;
        last_use_tick = gametic;
    }

    {
        long status = read_button_status();

        for (k = 0; k < P_COUNT; k++)
        {
            if (keys_down[k] && !(status & key_bits[k]))
            {
                keys_down[k] = false;
                release_key(k);
            }
        }
    }
}

/** engine callbacks **/

void I_StartFrame(void)
{
    yield();
}

void I_StartTic(void)
{
    long b;
    int clicks = 0;
    int k;

#ifdef SIMULATOR
    test_update();
#endif

    while ((b = read_button()) != BUTTON_NONE)
    {
        if (IS_SYSEVENT(b))
            continue;
        if (b & BUTTON_REPEAT)
            continue;

        if (b & (BUTTON_SCROLL_FWD | BUTTON_SCROLL_BACK))

        {
#ifndef HAVE_WHEEL_POSITION
            clicks += (b & BUTTON_SCROLL_FWD) ? 1 : -1;
#endif
            continue;
        }

        for (k = 0; k < P_COUNT; k++)
        {
            if (!(b & key_bits[k]))
                continue;
            if (b & BUTTON_REL)
            {
                if (keys_down[k])
                {
                    keys_down[k] = false;
                    release_key(k);
                }
            }
            else if (!keys_down[k])
            {
                keys_down[k] = true;
                press_key(k);
            }
        }
    }

#ifdef HAVE_WHEEL_POSITION
    {
        int pos = wheel_status();

        if (pos >= 0)
        {
            if (wheel_last >= 0)
            {
                int d = pos - wheel_last;

                if (d > 48)
                    d -= 96;
                else if (d < -48)
                    d += 96;
                clicks += d;
            }
            wheel_last = pos;
        }
    }
#endif

    input_frame(clicks);

#ifdef SIMULATOR
    test_check_run();
#endif

    if (game_active())
        gamekeydown[key_speed] = true;
}

ticcmd_t *I_BaseTiccmd(void)
{
    basecmd.angleturn = pending_turn;
    pending_turn = 0;
    return &basecmd;
}

int I_GetTime(void)
{
    long elapsed = current_tick - time_base;

    return (int)((elapsed / HZ) * TICRATE
                 + (elapsed % HZ) * TICRATE / HZ);
}

void I_Tactile(int on, int off, int total)
{
    (void)on;
    (void)off;
    (void)total;
}

void I_Init(void)
{
    /* After M_LoadDefaults: the launch options win over doom.cfg. */
    autorun = game_option("autorun", true);
    show_fps = game_option("fps", false);
    I_InitSound();
    doom_audio_start();
}

void I_Quit(void)
{
    D_QuitNetGame();
    I_ShutdownSound();
    I_ShutdownMusic();
    doom_audio_stop();
    M_SaveDefaults();
    I_ShutdownGraphics();

    abort_code = 0;
    if (abort_jmp)
        longjmp(*abort_jmp, 1);
}

void I_Error(char *error, ...)
{
    va_list ap;

    va_start(ap, error);
    vsnprintf(abort_msg, sizeof(abort_msg), error, ap);
    va_end(ap);

    I_ShutdownSound();
    I_ShutdownMusic();
    doom_audio_stop();
    I_ShutdownGraphics();

    abort_code = 1;
    if (abort_jmp)
        longjmp(*abort_jmp, 1);
}

/** the screen **/

static void screen_take(void)
{
    struct viewport vp;

    viewportmanager_theme_enable(SCREEN_MAIN, false, &vp);
    lcd_set_viewport(NULL);
    lcd_set_backdrop(NULL);
    lcd_setfont(FONT_SYSFIXED);
    lcd_set_drawmode(DRMODE_SOLID);
    if (global_settings.backlight_timeout > 0)
        backlight_set_timeout(0);
    if (global_settings.backlight_timeout_plugged > 0)
        backlight_set_timeout_plugged(0);
    screen_taken = true;
}

static void screen_give_back(void)
{
    if (!screen_taken)
        return;

    backlight_set_timeout(global_settings.backlight_timeout);
    backlight_set_timeout_plugged(global_settings.backlight_timeout_plugged);
    lcd_set_drawmode(DRMODE_SOLID);
    lcd_setfont(FONT_UI);
    lcd_set_viewport(NULL);
    viewportmanager_theme_undo(SCREEN_MAIN, true);
    screen_taken = false;
}

int doom_screen(void)
{
    static char *args[] = { "doom", NULL };
    jmp_buf jb;
    char wad[256];
    volatile int reason = 0;

    if (!wad_path(wad, sizeof(wad)))
    {
        splash(HZ * 2, "Put doom.wad in /DOOM");
        return GO_TO_PREVIOUS;
    }

    mkdir(DOOM_DIR);
    screen_take();

    if (!zone_take())
    {
        screen_give_back();
        splash(HZ * 2, "Not enough memory for DOOM");
        return GO_TO_PREVIOUS;
    }

    I_SetFrameSink(frame_sink);
    I_SetPaletteSink(palette_sink);
    input_reset();
#ifdef SIMULATOR
    test_start();
#endif
    D_Reset();

    myargc = 1;
    myargv = args;
    time_base = current_tick;
    palette_ready = false;
    memset(&basecmd, 0, sizeof(basecmd));

    abort_jmp = &jb;
    abort_code = 0;
    abort_msg[0] = 0;

    if (setjmp(jb) == 0)
    {
        D_DoomMain();
    }
    else
        reason = abort_code;

    abort_jmp = NULL;
    D_Reset();
    zone_give_back();
    screen_give_back();

    if (reason)
        splashf(HZ * 2, "%s", abort_msg);

    return GO_TO_PREVIOUS;
}

/** the cover **/

static uint16_t get16(const byte *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t get32(const byte *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
           | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool lump_name_eq(const byte *name, const char *want)
{
    char text[9];
    int i;

    for (i = 0; i < 8 && name[i]; i++)
        text[i] = name[i];
    text[i] = 0;

    return name_eq(text, want);
}

bool doom_cover_draw(int x, int y, int size)
{
    char path[256];
    byte header[12];
    byte *dirents = NULL;
    byte *palette = NULL;
    byte *lump = NULL;
    byte *image = NULL;
    fb_data *cover = NULL;
    int fd = -1;
    int numlumps;
    int table;
    int title = -1;
    int playpal = -1;
    int width, height;
    int draw_w, draw_h;
    int i;
    bool ok = false;

    if (size <= 0 || !wad_path(path, sizeof(path)))
        return false;
    if ((fd = I_FileOpen(path, I_MODE_READ)) == -1)
        return false;
    if (I_FileRead(fd, header, sizeof(header)) != sizeof(header))
        goto out;
    if (memcmp(header, "IWAD", 4) && memcmp(header, "PWAD", 4))
        goto out;

    numlumps = (int)get32(header + 4);
    table = (int)get32(header + 8);
    if (numlumps <= 0 || numlumps > 8192 || table < 0)
        goto out;

    dirents = malloc((size_t)numlumps * 16);
    if (!dirents)
        goto out;
    if (I_FileSeek(fd, table) < 0
        || I_FileRead(fd, dirents, numlumps * 16) != numlumps * 16)
        goto out;

    for (i = 0; i < numlumps; i++)
    {
        byte *e = dirents + i * 16;

        if (lump_name_eq(e + 8, "PLAYPAL"))
            playpal = i;
        else if (lump_name_eq(e + 8, "TITLEPIC"))
            title = i;
    }
    if (title < 0 || playpal < 0)
        goto out;

    palette = malloc(768);
    if (!palette)
        goto out;
    if (I_FileSeek(fd, (int)get32(dirents + playpal * 16)) < 0
        || I_FileRead(fd, palette, 768) != 768)
        goto out;

    {
        int length = (int)get32(dirents + title * 16 + 4);

        if (length <= 8 || length > 512 * 1024)
            goto out;
        lump = malloc(length);
        if (!lump)
            goto out;
        if (I_FileSeek(fd, (int)get32(dirents + title * 16)) < 0
            || I_FileRead(fd, lump, length) != length)
            goto out;

        if (length < 8)
            goto out;
        width = get16(lump);
        height = get16(lump + 2);
        if (width <= 0 || height <= 0 || width > 1024 || height > 1024
            || length < 8 + width * 4)
            goto out;

        image = calloc((size_t)width * height, 1);
        if (!image)
            goto out;

        for (i = 0; i < width; i++)
        {
            int off = (int)get32(lump + 8 + i * 4);
            byte *col;

            if (off < 0 || off + 1 >= length)
                continue;
            col = lump + off;
            while (col + 3 <= lump + length && *col != 0xff)
            {
                int top = col[0];
                int len = col[1];

                col += 3;
                if (top + len > height || col + len > lump + length)
                    break;
                for (int j = 0; j < len; j++)
                    image[(top + j) * width + i] = col[j];
                col += len;
            }
        }
    }

    cover = malloc((size_t)size * size * sizeof(fb_data));
    if (!cover)
        goto out;
    for (i = 0; i < size * size; i++)
        cover[i] = LCD_BLACK;

    draw_w = size;
    draw_h = size * height / width;
    if (draw_h > size)
    {
        draw_h = size;
        draw_w = size * width / height;
    }
    if (draw_w <= 0 || draw_h <= 0)
        goto out;

    {
        int ox = (size - draw_w) / 2;
        int oy = (size - draw_h) / 2;
        int dy, dx;

        for (dy = 0; dy < draw_h; dy++)
        {
            int sy = dy * height / draw_h;
            for (dx = 0; dx < draw_w; dx++)
            {
                int sx = dx * width / draw_w;
                int c = image[sy * width + sx];

                cover[(oy + dy) * size + ox + dx] =
                    LCD_RGBPACK(palette[c * 3], palette[c * 3 + 1],
                                palette[c * 3 + 2]);
            }
        }
    }

    lcd_bitmap(cover, x, y, size, size);
    ok = true;

out:
    if (fd != -1)
        I_FileClose(fd);
    free(dirents);
    free(palette);
    free(lump);
    free(image);
    free(cover);
    return ok;
}
