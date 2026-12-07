/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Rockbox implementation of the PSP host API.
 *
 * Two things here are load-bearing for the frame rate and are written around
 * the ARM926's lack of an integer divider:
 *
 *   - present() scales the guest's framebuffer onto the panel through column
 *     and row tables built once per geometry change. A divide per pixel would
 *     cost several milliseconds a frame on its own.
 *   - the whole thing is only touched from the engine's thread and the UI
 *     thread, which is stopped while the engine runs.
 ****************************************************************************/

#include "games/game_quit.h"
#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "file.h"
#include "dir.h"
#include "lcd.h"
#include "button.h"
#include "audio.h"
#include "pcm.h"
#include "pcm-internal.h"
#include "pcm_sampr.h"
#include "sound.h"
#include "usb.h"
#include "system/shutdown.h"
#include "widgets/splash.h"
#include "kernel/include/thread.h"
#include "games/psp/psp_api.h"
#include "games/psp/psp_iso.h"
#include "games/game_options.h"
#ifdef HAVE_HARDWARE_CLICK
#include "piezo.h"
#endif

#ifdef SIMULATOR
#include <sys/time.h>
#endif

static char s_api_error[128] = { 0 };
static struct psp_iso *s_disc = NULL;

static void (*s_pcm_fill)(int16_t *stereo, int frames) = NULL;
static int16_t s_pcm_buf[2][1024 * 2];
static int s_pcm_buf_idx = 0;
static bool s_pcm_active = false;

static uint32_t api_usec(void)
{
#ifdef SIMULATOR
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint32_t)(tv.tv_sec * 1000000u + tv.tv_usec);
#else
    return USEC_TIMER;
#endif
}

static void api_sleep_ticks(int ticks)
{
    sleep(ticks);
}

static void api_yield(void)
{
    yield();
}

static int api_thread_run(void (*fn)(void), void *stack, size_t stack_size)
{
    unsigned int tid = create_thread(fn, stack, stack_size, 0, "psp_game"
                                     IF_PRIO(, PRIORITY_USER_INTERFACE)
                                     IF_COP(, CPU));
    return (int)tid;
}

static void api_thread_wait(int id)
{
    if (id > 0)
        thread_wait((unsigned int)id);
}

/* Scaling tables: panel column/row -> source column/row. */
static uint16_t s_col[LCD_WIDTH];
static uint16_t s_row[LCD_HEIGHT];
static int s_drawn_w, s_drawn_h;

static void api_present(const uint16_t *fb, int w, int h, int stride)
{
    int dw, dh, ox, oy, x, y;

    if (!fb || w <= 0 || h <= 0 || stride < w)
        return;

    dw = LCD_WIDTH;
    dh = (LCD_WIDTH * h) / w;
    if (dh > LCD_HEIGHT)
    {
        dh = LCD_HEIGHT;
        dw = (LCD_HEIGHT * w) / h;
    }
    ox = (LCD_WIDTH - dw) / 2;
    oy = (LCD_HEIGHT - dh) / 2;

    if (dw != s_drawn_w || dh != s_drawn_h)
    {
        for (x = 0; x < dw; x++)
            s_col[x] = (uint16_t)((x * w) / dw);
        for (y = 0; y < dh; y++)
            s_row[y] = (uint16_t)((y * h) / dh);

        /* The letterbox bars are cleared once, when the geometry changes,
         * rather than every frame. */
        for (y = 0; y < LCD_HEIGHT; y++)
            memset(FBADDR(0, y), 0, LCD_WIDTH * sizeof(uint16_t));
        lcd_update();
        s_drawn_w = dw;
        s_drawn_h = dh;
    }

    for (y = 0; y < dh; y++)
    {
        const uint16_t *src = fb + (size_t)s_row[y] * stride;
        uint16_t *dst = (uint16_t *)FBADDR(ox, oy + y);

        for (x = 0; x < dw; x++)
            dst[x] = src[s_col[x]];
    }
    lcd_update_rect(ox, oy, dw, dh);
}

/* Turning the wheel tilts the world: clockwise holds R and anticlockwise L,
 * for as long as the thumb stays on the ring, and every notch turned clicks.
 * Without an absolute wheel (the simulator) a turn holds for TILT_HOLD after
 * its last scroll event instead. */
#define TILT_NOTCH 4                    /* wheel positions to a click, of 96 */
#define TILT_HOLD  (HZ / 4)
static int  s_tilt;                     /* -1 L, 0 level, 1 R */
static int  s_turn;                     /* positions turned since the last click */
static long s_turned_at;

static void tilt_turn(int d)
{
    s_turn += d;
    while (s_turn >= TILT_NOTCH || s_turn <= -TILT_NOTCH)
    {
        const int dir = s_turn > 0 ? 1 : -1;

        s_turn -= dir * TILT_NOTCH;
        s_tilt = dir;
        s_turned_at = current_tick;
#ifdef HAVE_HARDWARE_CLICK
        piezo_button_beep(false, false);
#endif
    }
}

static void tilt_poll(void)
{
#ifdef HAVE_WHEEL_POSITION
    static int last = -1;
    const int pos = wheel_status();

    if (pos >= 0 && last >= 0)
    {
        int d = pos - last;

        if (d > 48)       d -= 96;
        else if (d < -48) d += 96;
        tilt_turn(d);
    }
    last = pos;
    if (pos < 0)
        s_tilt = s_turn = 0;
#else
    if (TIME_AFTER(current_tick, s_turned_at + TILT_HOLD))
        s_tilt = 0;
#endif
}

/* Center is Cross, Play is Circle, Menu is Start. The wheel's left and right
 * quadrants are the d-pad's sides and its rotation is up and down, because
 * an iPod Classic has no separate up and down buttons. Left and Right are
 * also L and R, which LocoRoco tilts with, as is turning the wheel, and
 * Center is also both together, its jump: the wheel cannot press Left and
 * Right at once. */
static uint32_t api_buttons(void)
{
    int b = button_status();
    uint32_t mask = 0;

    tilt_poll();
    if (s_tilt > 0) mask |= PSP_BTN_R;
    if (s_tilt < 0) mask |= PSP_BTN_L;

    if (b & BUTTON_SCROLL_BACK) mask |= PSP_BTN_UP;
    if (b & BUTTON_SCROLL_FWD)  mask |= PSP_BTN_DOWN;
    if (b & BUTTON_LEFT)        mask |= PSP_BTN_LEFT | PSP_BTN_L;
    if (b & BUTTON_RIGHT)       mask |= PSP_BTN_RIGHT | PSP_BTN_R;
    if (b & BUTTON_SELECT)      mask |= PSP_BTN_CROSS | PSP_BTN_L | PSP_BTN_R;
    if (b & BUTTON_PLAY)        mask |= PSP_BTN_CIRCLE;
    if (b & BUTTON_MENU)        mask |= PSP_BTN_START;

    return mask;
}

static int api_wheel(void)
{
#ifdef HAVE_WHEEL_POSITION
    return wheel_status();
#else
    return -1;
#endif
}

static bool api_hold(void)
{
#ifdef HAS_BUTTON_HOLD
    return button_hold();
#else
    return false;
#endif
}

/* Menu is a tap for Start and a hold for leaving, so the hold is timed here
 * rather than left to the engine. */
#define QUIT_HOLD_US (1500 * 1000)

static bool api_usb_or_quit(void)
{
    if (game_quit_requested())
        return true;
    static bool menu_down = false;
    static uint32_t menu_since = 0;
    long b;

    while ((b = button_get(false)) != BUTTON_NONE)
    {
        if (IS_SYSEVENT(b))
        {
            if (default_event_handler(b) == SYS_USB_CONNECTED)
                return true;
        }
#ifndef HAVE_WHEEL_POSITION
        else if (b & BUTTON_SCROLL_FWD)
            tilt_turn(TILT_NOTCH);
        else if (b & BUTTON_SCROLL_BACK)
            tilt_turn(-TILT_NOTCH);
#endif
    }

    if (button_status() & BUTTON_MENU)
    {
        if (!menu_down)
        {
            menu_down = true;
            menu_since = api_usec();
        }
        else if (api_usec() - menu_since >= QUIT_HOLD_US)
        {
            menu_down = false;
            return true;
        }
    }
    else
        menu_down = false;

#ifdef HAVE_USB_POWER
    if (usb_inserted())
        return true;
#endif
    return false;
}

static void pcm_callback(const void **start, size_t *size)
{
    int next_idx = s_pcm_buf_idx ^ 1;
    int16_t *buf = s_pcm_buf[next_idx];

    s_pcm_buf_idx = next_idx;
    if (s_pcm_fill)
        s_pcm_fill(buf, 1024);
    else
        memset(buf, 0, 1024 * 2 * sizeof(int16_t));

    *start = buf;
    *size = 1024 * 2 * sizeof(int16_t);
}

static bool api_pcm_start(int rate, void (*fill)(int16_t *stereo, int frames))
{
    s_pcm_fill = fill;
    s_pcm_buf_idx = 0;
    if (s_pcm_fill)
        s_pcm_fill(s_pcm_buf[0], 1024);
    else
        memset(s_pcm_buf[0], 0, sizeof(s_pcm_buf[0]));

    pcm_set_frequency(rate);
    pcm_play_data(pcm_callback, NULL, s_pcm_buf[0], sizeof(s_pcm_buf[0]));
    s_pcm_active = true;
    return true;
}

static void api_pcm_stop(void)
{
    if (s_pcm_active)
    {
        pcm_play_stop();
        s_pcm_active = false;
        s_pcm_fill = NULL;
    }
}

static int api_open(const char *path, int flags, int mode)
{
    return open(path, flags, mode);
}

static int api_read(int fd, void *buf, size_t n)
{
    return (int)read(fd, buf, n);
}

static int api_write(int fd, const void *buf, size_t n)
{
    return (int)write(fd, buf, n);
}

static long api_lseek(int fd, long off, int whence)
{
    return lseek(fd, off, whence);
}

static int api_close(int fd)
{
    return close(fd);
}

static int api_mkdir(const char *path)
{
    return mkdir(path);
}

static bool api_disc_find(const char *path, uint32_t *offset, uint32_t *size)
{
    return s_disc && psp_iso_find(s_disc, path, offset, size);
}

static uint32_t api_disc_read(uint32_t offset, void *buf, uint32_t len)
{
    return s_disc ? psp_iso_read(s_disc, offset, buf, len) : 0;
}

static uint32_t api_disc_size(void)
{
    return s_disc ? s_disc->bytes : 0;
}

/* The game's Debug log option, read at launch. */
static void api_log(const char *line)
{
    int fd;

    if (!game_option("log", false))
        return;
    fd = open("/.rockbox/psp/log.txt", O_WRONLY | O_CREAT | O_APPEND, 0666);

    if (fd >= 0)
    {
        write(fd, line, strlen(line));
        write(fd, "\n", 1);
        close(fd);
    }
}

static void api_set_error(const char *msg)
{
    if (msg)
        snprintf(s_api_error, sizeof(s_api_error), "%s", msg);
    else
        s_api_error[0] = '\0';
}

static void api_splash(int ticks, const char *msg)
{
    splash(ticks, msg);
}

static const struct psp_host_api host_api = {
    .usec = api_usec,
    .sleep_ticks = api_sleep_ticks,
    .yield = api_yield,
    .thread_run = api_thread_run,
    .thread_wait = api_thread_wait,
    .present = api_present,
    .buttons = api_buttons,
    .hold = api_hold,
    .usb_or_quit = api_usb_or_quit,
    .pcm_start = api_pcm_start,
    .pcm_stop = api_pcm_stop,
    .open = api_open,
    .read = api_read,
    .write = api_write,
    .lseek = api_lseek,
    .close = api_close,
    .mkdir = api_mkdir,
    .disc_find = api_disc_find,
    .disc_read = api_disc_read,
    .disc_size = api_disc_size,
    .log = api_log,
    .set_error = api_set_error,
    .splash = api_splash,
    .wheel = api_wheel
};

void psp_disc_attach(struct psp_iso *iso)
{
    s_disc = iso;
}

const struct psp_host_api *psp_get_host_api(void)
{
    return &host_api;
}

const char *psp_get_last_error(void)
{
    return s_api_error;
}

void psp_clear_last_error(void)
{
    s_api_error[0] = '\0';
}
