/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the Rockbox side of the engine. The game runs on its
 * own thread because the UI stack cannot hold the loader or a 2048x2048
 * texture page, and because thread_wait() is how the Games list gets its
 * screen back. The heap is one pinned core_alloc block.
 ****************************************************************************/

#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>

#include "config.h"
#include "system.h"
#include "kernel.h"
#include "tick.h"
#include "lcd.h"
#include "font.h"
#include "button.h"
#include "backlight.h"
#include "file.h"
#include "dir.h"
#include "core_alloc.h"
#include "audio.h"
#include "settings/settings.h"
#include "system/volume.h"
#include "sound.h"
#include "usb.h"
#include "draw/viewport.h"
#include "widgets/splash.h"
#include "root_menu.h"

#include "games/undertale/undertale.h"
#include "games/undertale/ut_devtest.h"
#include "games/game_options.h"
#include "games/undertale/ut_engine.h"
#include "games/undertale/ut_input.h"
#ifdef SIMULATOR
#include "games/undertale/ut_harness.h"
#endif

#define UT_DIR          "/Undertale"
#define UT_SAVE_DIR     "/Undertale/save"
#define UT_LOG          "/Undertale/log.txt"
/* Lines a launch may log. A test build reports a dozen lines a second,
 * so this is about an hour of play there. */
#define UT_LOG_MAX_LINES 40000
#define UT_HEAP_MAX     (56 * 1024 * 1024)
#define UT_HEAP_MIN     (28 * 1024 * 1024)
#define UT_RESERVE      (2 * 1024 * 1024)

/* 2 MB survived the loader and a full texture page on the host; the UI
 * thread's 8 KB IRAM stack cannot. */
#define UT_STACK_BYTES  (2 * 1024 * 1024)
static long long s_stack[UT_STACK_BYTES / sizeof(long long)];

static int s_pool_handle = -1;
static void *s_pool_data;
static size_t s_pool_size;
static const char *s_dir;
static int s_result;
static int s_log_lines;
/* The game's Debug log option, read at launch; a test build always logs. */
static bool s_log_on = true;
#ifndef SIMULATOR
/* Log lines wait here and go to the card together: an open, append and
 * close per line costs about 6 ms on the player, so a stats block written
 * line by line stalled the game for some 70 ms. ut_log_flush writes them at
 * the points that are already pauses (end of loading, room loads, exit). A
 * hard reset loses what is still buffered. */
#ifdef UNDERTALE_DEVTEST
static char s_log_buf[32768];   /* a test build logs stats every second */
#else
static char s_log_buf[8192];
#endif
static size_t s_log_len;
#endif

#define UT_COVER_SIDE 160
bool ut_cover_render(const char *path, fb_data *cover, int size);
bool ut_cover_jpeg(int x, int y, int size);
static fb_data s_cover[UT_COVER_SIDE * UT_COVER_SIDE];
static int s_cover_size;        /* rendered side, 0 untried, -1 failed */
static const char *s_cover_path;

volatile int ut_frames;
volatile int ut_running;
#ifdef SIMULATOR
volatile uint32_t ut_sim_buttons;
volatile int ut_sim_owned;
#endif

/* The load path names one of these two files. */
static const char *data_path(char *path, size_t len)
{
    snprintf(path, len, "%s/game.ios", UT_DIR);
    if (file_exists(path))
        return path;
    snprintf(path, len, "%s/data.win", UT_DIR);
    if (file_exists(path))
        return path;
    return NULL;
}

#if CONFIG_CPU == S5L8702 && !defined(SIMULATOR)
/* The game's Vorbis decoder's hot code and tables, linked to run from the
 * codecs' IRAM (tremor_shim/no_iram.h, app.lds). No codec runs once
 * playback is hard-stopped, so on launch the region is saved and they are
 * copied in; on exit the region is put back. */
extern char _ut_iramstart[], _ut_iramend[], _ut_iramcopy[];
static int s_iram_save = -1;

static void iram_take(void)
{
    size_t size = (size_t)(_ut_iramend - _ut_iramstart);

    if (size == 0)
        return;
    s_iram_save = core_alloc(size);
    if (s_iram_save > 0)
        memcpy(core_get_data(s_iram_save), _ut_iramstart, size);
    memcpy(_ut_iramstart, _ut_iramcopy, size);
    commit_discard_idcache();
    ut_log("UNDERTALE: %u KB of decoder in IRAM%s\n",
           (unsigned)(size >> 10), s_iram_save > 0 ? "" : " (region not saved)");
}

static void iram_give(void)
{
    size_t size = (size_t)(_ut_iramend - _ut_iramstart);

    if (s_iram_save <= 0)
        return;
    memcpy(_ut_iramstart, core_get_data(s_iram_save), size);
    commit_discard_idcache();
    core_free(s_iram_save);
    s_iram_save = -1;
}
#else
static void iram_take(void) {}
static void iram_give(void) {}
#endif

static bool pool_take(void)
{
    size_t avail = core_allocatable();
    size_t want;

    ut_log("UNDERTALE: %u MB free, audio buffer %u MB\n",
           (unsigned)(avail >> 20), (unsigned)(audio_buffer_size() >> 20));

    /* Music keeps nearly all of core in the playback buffer until it is
     * handed back, and a paused track keeps it exactly the same -- stopping
     * playback is not enough. */
    audio_hard_stop();
    iram_take();
    avail = core_allocatable();

    if (avail <= UT_RESERVE)
        goto fail;
    want = avail - UT_RESERVE;
    if (want > UT_HEAP_MAX)
        want = UT_HEAP_MAX;
#ifdef SIMULATOR
    {
        const char *cap = getenv("UNDERTALE_HEAP_MB");

        if (cap)
        {
            size_t mb = (size_t)atoi(cap);

            if (mb > 0 && mb * 1024 * 1024 < want)
                want = mb * 1024 * 1024;
        }
    }
#endif
    if (want < UT_HEAP_MIN)
        goto fail;

    s_pool_handle = core_alloc(want);
    if (s_pool_handle <= 0)
    {
        if (want == UT_HEAP_MIN)
            goto fail;
        want = UT_HEAP_MIN;
        s_pool_handle = core_alloc(want);
        if (s_pool_handle <= 0)
            goto fail;
    }

    s_pool_data = core_get_data_pinned(s_pool_handle);
    s_pool_size = want;
    ut_log("UNDERTALE: pool %u MB of %u MB free\n",
           (unsigned)(want >> 20), (unsigned)(core_allocatable() >> 20));
    return true;

fail:
    iram_give();
    return false;
}

static void pool_give(void)
{
    iram_give();
    if (s_pool_handle <= 0)
        return;
    core_put_data_pinned(s_pool_data);
    core_free(s_pool_handle);
    s_pool_handle = -1;
    s_pool_data = NULL;
    s_pool_size = 0;
}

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
}

static void screen_give_back(void)
{
    backlight_set_timeout(global_settings.backlight_timeout);
    backlight_set_timeout_plugged(global_settings.backlight_timeout_plugged);
    lcd_set_drawmode(DRMODE_SOLID);
    lcd_setfont(FONT_UI);
    lcd_set_viewport(NULL);
    viewportmanager_theme_undo(SCREEN_MAIN, true);
}

#define UT_VOL_SHOW_TICKS   (HZ * 3 / 2)
#define UT_VOL_DELAY_TICKS  (HZ * 2 / 5)
#define UT_VOL_REPEAT_TICKS (HZ / 10)
#define UT_VOL_BAR_W        200
#define UT_VOL_BAR_H        8

static int s_vol_dir;
static bool s_vol_chord;
static long s_vol_next;

/* Drawn over the game's frame for a moment after any volume change. */
static void draw_volume_bar(void)
{
    int lo = sound_min(SOUND_VOLUME);
    int hi = sound_max(SOUND_VOLUME);
    int x = (LCD_WIDTH - UT_VOL_BAR_W) / 2;
    int y = 8;
    int fill;

    if (hi <= lo)
        return;
    fill = (global_status.volume - lo) * (UT_VOL_BAR_W - 4) / (hi - lo);
    lcd_set_drawmode(DRMODE_SOLID);
    lcd_set_foreground(LCD_BLACK);
    lcd_fillrect(x - 2, y - 2, UT_VOL_BAR_W + 4, UT_VOL_BAR_H + 4);
    lcd_set_foreground(LCD_WHITE);
    lcd_drawrect(x, y, UT_VOL_BAR_W, UT_VOL_BAR_H);
    lcd_fillrect(x + 2, y + 2, fill, UT_VOL_BAR_H - 4);
}

/* Drawn frames and game frames over the last second, bottom left. Game frames
 * hold at the room speed while drawn frames drop when the player is slow.
 * The game's Show FPS option, read at launch. */
static bool s_show_fps = true;

static void draw_fps(void)
{
    static long since;
    static int presents, frames_at, shown_fps, shown_game;
    char text[24];

    presents++;
    if (TIME_AFTER(current_tick, since + HZ))
    {
        shown_fps = presents;
        shown_game = ut_frames - frames_at;
        presents = 0;
        frames_at = ut_frames;
        since = current_tick;
    }
    snprintf(text, sizeof(text), "%d fps  game %d", shown_fps, shown_game);
    lcd_setfont(FONT_SYSFIXED);
    lcd_set_drawmode(DRMODE_SOLID);
    lcd_set_foreground(LCD_WHITE);
    lcd_set_background(LCD_BLACK);
    lcd_putsxy(2, LCD_HEIGHT - 10, text);
}

#if CONFIG_CPU == S5L8702 && !defined(SIMULATOR)
#include "lcd-s5l8702.h"

/* GPIOs that pulsed at a refresh-like rate on a 6G: P6.7 and P4.3. */
static const uint8_t ut_te_candidates[] = { 0x37, 0x23 };

/* Returns the GPIO carrying the panel's tearing-effect line, or -1: the
 * first candidate whose rising edges over 120 ms come at a steady 12-22 ms
 * period, which is the panel refreshing. */
static int ut_find_te_gpio(void)
{
    unsigned c;

    for (c = 0; c < sizeof(ut_te_candidates); c++)
    {
        int n = ut_te_candidates[c];
        uint32_t mask = 1u << (n & 7);
        uint32_t edges[16];
        uint32_t start = USEC_TIMER, lo = ~0u, hi = 0;
        int count = 0, i;
        bool last = PDAT(n >> 3) & mask;

        while (USEC_TIMER - start < 120000 && count < 16)
        {
            bool now = PDAT(n >> 3) & mask;

            if (now && !last)
                edges[count++] = USEC_TIMER;
            last = now;
        }
        for (i = 1; i < count; i++)
        {
            uint32_t d = edges[i] - edges[i - 1];

            if (d < lo)
                lo = d;
            if (d > hi)
                hi = d;
        }
        ut_log("UNDERTALE: TE candidate P%d.%d: %d edges, period %u-%u us\n",
               n >> 3, n & 7, count, (unsigned)lo, (unsigned)hi);
        if (count >= 6 && lo >= 12000 && hi <= 22000 && hi - lo < 1000)
            return n;
    }
    return -1;
}
#endif

/* The rows draw_fps writes, at the bottom of the screen. */
#define UT_FPS_ROWS 10

/* lcd_update reads the frame where it is, so it is not first copied into
 * the screen's buffer (which keeps an older frame nothing draws over). The
 * FPS text goes into the frame itself and the rows under it are put back
 * afterwards: the renderer's buffer is left as it was. */
static void ut_present_in_place(fb_data *fb)
{
    static struct frame_buffer_t frame_fb;
    static struct viewport frame_vp;
    static fb_data under[UT_FPS_ROWS * LCD_WIDTH];
    fb_data *rows = fb + (LCD_HEIGHT - UT_FPS_ROWS) * LCD_WIDTH;
    struct viewport *saved;

    frame_fb.fb_ptr = fb;
    frame_fb.elems = LCD_WIDTH * LCD_HEIGHT;
    frame_vp.width = LCD_WIDTH;
    frame_vp.height = LCD_HEIGHT;
    frame_vp.buffer = &frame_fb;
    saved = lcd_set_viewport(&frame_vp);
    if (s_show_fps)
    {
        memcpy(under, rows, sizeof(under));
        draw_fps();
    }
    lcd_update();
    if (s_show_fps)
        memcpy(rows, under, sizeof(under));
    lcd_set_viewport(saved);
}

void ut_present_frame(const uint16_t *fb, int w, int h)
{
    int y;

    if (!fb)
        return;
    if (w > UT_SCREEN_W)
        w = UT_SCREEN_W;
    if (h > UT_SCREEN_H)
        h = UT_SCREEN_H;

    if (w == LCD_WIDTH && h == LCD_HEIGHT &&
        !(global_status.last_volume_change &&
          TIME_BEFORE(current_tick,
                      global_status.last_volume_change + UT_VOL_SHOW_TICKS)))
    {
        /* The renderer owns the buffer and gets it back unchanged. */
        ut_present_in_place((fb_data *)fb);
        ut_devtest_shot(fb, w, h);
        return;
    }
    for (y = 0; y < h; y++)
        memcpy(FBADDR(0, y), fb + (size_t)y * w,
               (size_t)w * sizeof(fb_data));
    if (global_status.last_volume_change &&
        TIME_BEFORE(current_tick,
                    global_status.last_volume_change + UT_VOL_SHOW_TICKS))
        draw_volume_bar();
    if (s_show_fps)
        draw_fps();
    lcd_update();
    ut_devtest_shot(fb, w, h);
}

uint32_t ut_buttons(void)
{
    int rb;
    uint32_t b = 0;

    if (ut_devtest_active())
        return ut_devtest_buttons();
    rb = button_status();

    /* The wheel is never in button_status(): each turn is only an event in
     * the queue. One turn, however long (its repeats are skipped), is one
     * press of the key it stands for. */
    {
        long ev;

        while ((ev = button_get(false)) != BUTTON_NONE)
        {
            if (IS_SYSEVENT(ev) || (ev & BUTTON_REPEAT))
                continue;
            rb |= ev & (BUTTON_SCROLL_FWD | BUTTON_SCROLL_BACK);
        }
    }

    if (rb & BUTTON_MENU)
        b |= UT_BTN_MENU;
    if (rb & BUTTON_PLAY)
        b |= UT_BTN_PLAY;
    if (rb & BUTTON_LEFT)
        b |= UT_BTN_LEFT;
    if (rb & BUTTON_RIGHT)
        b |= UT_BTN_RIGHT;
    if (rb & BUTTON_SELECT)
        b |= UT_BTN_SELECT;
    if (rb & BUTTON_SCROLL_FWD)
        b |= UT_BTN_SCROLL_FWD;
    if (rb & BUTTON_SCROLL_BACK)
        b |= UT_BTN_SCROLL_BACK;
#ifdef HAS_BUTTON_HOLD
    if (button_hold())
        b |= UT_BTN_HOLD;
#endif

#ifdef SIMULATOR
    if (ut_sim_owned)
        b = ut_sim_buttons;
#endif

    /* Select held with Prev or Next is the volume, repeating while held.
     * Menu with Prev or Next stays the diagonal walk. Once the chord is used
     * the game sees none of the three until Select is let go. */
    if (b & UT_BTN_SELECT)
    {
        int dir = (b & UT_BTN_RIGHT) ? 1 : (b & UT_BTN_LEFT) ? -1 : 0;

        if (dir && dir != s_vol_dir)
        {
            adjust_volume(dir);
            s_vol_next = current_tick + UT_VOL_DELAY_TICKS;
        }
        else if (dir && TIME_AFTER(current_tick, s_vol_next))
        {
            adjust_volume(dir);
            s_vol_next = current_tick + UT_VOL_REPEAT_TICKS;
        }
        if (dir)
            s_vol_chord = true;
        s_vol_dir = dir;
        if (s_vol_chord)
            b &= ~(UT_BTN_SELECT | UT_BTN_LEFT | UT_BTN_RIGHT);
    }
    else
    {
        s_vol_chord = false;
        s_vol_dir = 0;
    }
    return b;
}

uint64_t ut_now_us(void)
{
    return (uint64_t)current_tick * 1000000u / HZ;
}

uint32_t ut_usec(void)
{
#ifdef SIMULATOR
    return (uint32_t)ut_now_us();
#else
    return USEC_TIMER;
#endif
}

/* The codec can be at full volume when the game opens audio. The saved
 * volume is applied as the other games do on launch; sound_set_volume()
 * rather than setvol(), so the volume bar does not show. */
void ut_apply_volume(void)
{
    sound_set_volume(global_status.volume);
}

void ut_sleep_us(uint32_t us)
{
    uint32_t ticks = (uint32_t)(((uint64_t)us * HZ + 999999u) / 1000000u);

    if (ticks == 0)
        ticks = 1;
    sleep(ticks);
}

void ut_yield(void)
{
    yield();
}

void ut_thread_exit(void)
{
    thread_exit();
}

void ut_log(const char *fmt, ...)
{
    char buf[512];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);

#ifdef SIMULATOR
    fputs(buf, stderr);
#else
    if (s_log_on && s_log_lines < UT_LOG_MAX_LINES)
    {
        unsigned long t = current_tick;
        char line[sizeof(buf) + 24];
        int n = snprintf(line, sizeof(line), "[%lu.%02lu] %s", t / HZ,
                         t % HZ * 100 / HZ, buf);

        if (n < 0)
            return;
        if ((size_t) n >= sizeof(line))
            n = (int) sizeof(line) - 1;
        if (s_log_len + (size_t) n > sizeof(s_log_buf))
            ut_log_flush();
        memcpy(s_log_buf + s_log_len, line, (size_t) n);
        s_log_len += (size_t) n;
        s_log_lines++;
    }
#endif
}

void ut_log_flush(void)
{
#ifndef SIMULATOR
    int fd;

    if (s_log_len == 0)
        return;
    fd = open(UT_LOG, O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd >= 0)
    {
        write(fd, s_log_buf, s_log_len);
        close(fd);
    }
    s_log_len = 0;
#endif
}

static void ut_thread(void)
{
    ut_log("UNDERTALE: game thread entered\n");
    s_result = ut_engine_run(s_dir);

    {
        size_t used, peak, limit;

        ut_heap_stats(&used, &peak, &limit);
        ut_log("UNDERTALE: engine returned %d; heap peak %u of %u MB\n",
               s_result, (unsigned)(peak >> 20), (unsigned)(limit >> 20));
    }
    ut_log_flush();
}

static void ut_cover_thread(void)
{
    if (!ut_cover_render(s_cover_path, s_cover, s_cover_size))
        s_cover_size = -1;
}

/* The rendered cover, saved as raw native pixels, size x size. */
static bool cover_file(int size, bool save)
{
    char path[64];
    ssize_t bytes = (ssize_t)size * size * sizeof(fb_data);
    char extra;
    int fd;
    bool ok;

    snprintf(path, sizeof(path), "%s/cache/cover-%d.bin", UT_DIR, size);
    if (save)
    {
        mkdir(UT_DIR "/cache");
        fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    }
    else
        fd = open(path, O_RDONLY);
    if (fd < 0)
        return false;
    if (save)
        ok = write(fd, s_cover, bytes) == bytes;
    else
        ok = read(fd, s_cover, bytes) == bytes && read(fd, &extra, 1) == 0;
    close(fd);
    if (save && !ok)
        remove(path);
    return ok;
}

/* Parsing the data file costs seconds on the player, so the cover is rendered
 * once, saved, and redrawn from s_cover. */
bool undertale_cover_draw(int x, int y, int size)
{
    char path[64];
    unsigned int id;

    if (size < 8)
        return false;
    if (size > UT_COVER_SIDE)
        size = UT_COVER_SIDE;
    if (file_exists("/Undertale/cover.jpg"))
        return ut_cover_jpeg(x, y, size);
    if (s_cover_size == -1)
        return false;

    if (s_cover_size != size && cover_file(size, false))
        s_cover_size = size;
    if (s_cover_size != size)
    {
        if (!data_path(path, sizeof(path)))
            return false;
        s_cover_path = path;
        s_cover_size = size;
        id = create_thread(ut_cover_thread, s_stack, sizeof(s_stack), 0,
                           "undertale cover"
                           IF_PRIO(, PRIORITY_USER_INTERFACE)
                           IF_COP(, CPU));
        if (id == 0)
        {
            s_cover_size = 0;
            return false;
        }
#ifdef HAVE_ADJUSTABLE_CPU_FREQ
        cpu_boost(true);
#endif
        thread_wait(id);
#ifdef HAVE_ADJUSTABLE_CPU_FREQ
        cpu_boost(false);
#endif
        ut_log("UNDERTALE: cover thread done\n");
        if (s_cover_size == -1)
            return false;
        cover_file(size, true);
    }
    lcd_bitmap(s_cover, x, y, size, size);
    return true;
}

static int undertale_run_once(bool quiet)
{
    char path[64];
    unsigned int id;

    s_log_lines = 0;
    s_show_fps = game_option("fps", true);
    s_log_on = game_option("log", true) || ut_devtest_active();
    ut_log("--- launch ---\n");

    if (!data_path(path, sizeof(path)))
    {
        if (!quiet)
            splash(HZ * 2, "Put game.ios in /Undertale");
        return GO_TO_PREVIOUS;
    }

    mkdir(UT_DIR);
    mkdir(UT_SAVE_DIR);
    if (!quiet)
    {
        splash(0, "Loading Undertale...");
        ut_log("UNDERTALE: splash shown\n");
    }

    if (!pool_take())
    {
        if (!quiet)
            splash(HZ * 2, "Not enough memory for Undertale");
        return GO_TO_PREVIOUS;
    }

    if (!ut_heap_init(s_pool_data, s_pool_size))
    {
        pool_give();
        if (!quiet)
            splash(HZ * 2, "Not enough memory for Undertale");
        return GO_TO_PREVIOUS;
    }

    s_dir = UT_DIR;
    s_result = UT_ERR_LOAD;
    ut_frames = 0;
    ut_running = 1;
    ut_log("UNDERTALE: starting from %s\n", s_dir);

#ifdef SIMULATOR
    ut_harness_start();
#endif

    screen_take();
#if CONFIG_CPU == S5L8702 && !defined(SIMULATOR)
    {
        int te = ut_find_te_gpio();

        ut_log("UNDERTALE: frame sync %s\n", te >= 0 ? "on" : "off");
        if (te >= 0)
            lcd_set_te_gpio(te);
    }
#endif
    id = create_thread(ut_thread, s_stack, sizeof(s_stack), 0, "undertale"
                       IF_PRIO(, PRIORITY_USER_INTERFACE)
                       IF_COP(, CPU));
    if (id == 0)
    {
#ifdef SIMULATOR
        ut_harness_stop();
#endif
#if CONFIG_CPU == S5L8702 && !defined(SIMULATOR)
        lcd_set_te_gpio(-1);
#endif
        screen_give_back();
        ut_running = 0;
        ut_heap_deinit();
        pool_give();
        if (!quiet)
            splash(HZ * 2, "Cannot start Undertale");
        return GO_TO_PREVIOUS;
    }

#ifdef HAVE_ADJUSTABLE_CPU_FREQ
    cpu_boost(true);
#endif
    thread_wait(id);
#ifdef HAVE_ADJUSTABLE_CPU_FREQ
    cpu_boost(false);
#endif
#ifdef SIMULATOR
    ut_harness_stop();
#endif
#if CONFIG_CPU == S5L8702 && !defined(SIMULATOR)
    lcd_set_te_gpio(-1);
#endif

    screen_give_back();
    ut_running = 0;
    /* Presses only: a cable plugged in during the game still has to reach
     * USB mode once it is over. */
    button_clear_pressed();

    ut_heap_deinit();
    pool_give();

    if (!quiet)
    {
        if (s_result == UT_ERR_NO_MEMORY)
            splash(HZ * 2, "Not enough memory for Undertale");
        else if (s_result == UT_ERR_NO_DATA)
            splash(HZ * 2, "Put game.ios in /Undertale");
        else if (s_result != UT_OK)
            splash(HZ * 2, "Cannot load Undertale data");
    }

    ut_log_flush();
    return GO_TO_PREVIOUS;
}

int undertale_screen(void)
{
    return undertale_run_once(false);
}

#ifdef UNDERTALE_DEVTEST
/* Unattended: every script in /Undertale/tests runs in turn, each with its
 * own engine session, so a queue of tests finishes in one go. */
int undertale_tests_run(void)
{
    int count;
    int i;

    if (ut_running || !ut_devtest_take_queue())
        return 0;
    /* Hold wins: the queue is gone and nothing runs. */
    if (button_hold())
        return 0;
    count = ut_devtest_script_count();
    if (count <= 0)
        return 0;
    s_log_on = true;
    ut_log("--- tests: %d script(s) ---\n", count);
    for (i = 0; i < count; i++)
    {
        if (!ut_devtest_script_begin(i))
        {
            ut_log("UNDERTALE: test %d could not be read\n", i);
            continue;
        }
        splashf(HZ / 2, "Test %d/%d", i + 1, count);
        /* The engine's own result: run_once returns a menu code. */
        undertale_run_once(true);
        ut_devtest_script_end(s_result);
        if (ut_devtest_stopped())
            break;
    }
    ut_log("UNDERTALE: tests %s\n",
           ut_devtest_stopped() ? "stopped" : "finished");
    ut_log_flush();
    if (ut_devtest_stopped())
        splash(HZ * 2, "Tests stopped");
    else if (usb_detect() != USB_INSERTED)
        splash(HZ * 3, "Tests done: plug in");
    else
    {
        /* The cable never left: offer the disk back, as plugging it in
         * would. A batch stopped at the player stays on the menu. */
        splash(HZ, "Tests done");
        usb_status_event(USB_INSERTED);
    }
    return count;
}

bool undertale_tests_expected(void)
{
    return ut_devtest_expected();
}

bool undertale_tests_queued(void)
{
    return !button_hold() && ut_devtest_queued();
}
#endif /* UNDERTALE_DEVTEST */
