/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Rockbox implementation of the N64 host API.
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
#include "games/n64/n64_api.h"
#include "games/n64/n64_rom.h"
#include "games/game_options.h"

#ifdef SIMULATOR
#include <sys/time.h>
#endif

static char s_api_error[128] = { 0 };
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
    unsigned int tid = create_thread(fn, stack, stack_size, 0, "n64_game"
                                     IF_PRIO(, PRIORITY_USER_INTERFACE)
                                     IF_COP(, CPU));
    return (int)tid;
}

static void api_thread_wait(int id)
{
    if (id > 0)
        thread_wait((unsigned int)id);
}

static uint16_t *api_fb(int *stride)
{
    if (stride)
        *stride = LCD_WIDTH;
    return (uint16_t *)FBADDR(0, 0);
}

static void api_fb_update(void)
{
    lcd_update();
}

static void api_fb_update_rect(int x, int y, int w, int h)
{
    lcd_update_rect(x, y, w, h);
}

static uint32_t api_buttons(void)
{
    int b = button_status();
    uint32_t mask = 0;

    if (b & BUTTON_SELECT) mask |= N64_BTN_SELECT;
    if (b & BUTTON_PLAY)   mask |= N64_BTN_PLAY;
    if (b & BUTTON_MENU)   mask |= N64_BTN_MENU;
    if (b & BUTTON_LEFT)   mask |= N64_BTN_PREV;
    if (b & BUTTON_RIGHT)  mask |= N64_BTN_NEXT;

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

static bool api_usb_or_quit(void)
{
    if (game_quit_requested())
        return true;
    long b;

    while ((b = button_get(false)) != BUTTON_NONE)
    {
        if (IS_SYSEVENT(b))
        {
            if (default_event_handler(b) == SYS_USB_CONNECTED)
                return true;
        }
    }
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
    (void)mode;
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

static bool api_rom_read(struct n64_rom *rom, uint32_t off, void *buf, size_t n)
{
    return n64_rom_read(rom, off, buf, n);
}

/* The game's Debug log option, read at launch. */
static void api_log(const char *line)
{
    int fd;

    if (!game_option("log", false))
        return;
    fd = open("/.rockbox/n64/sm64/log.txt", O_WRONLY | O_CREAT | O_APPEND,
              0666);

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

static const struct n64_host_api host_api = {
    .usec = api_usec,
    .sleep_ticks = api_sleep_ticks,
    .yield = api_yield,
    .thread_run = api_thread_run,
    .thread_wait = api_thread_wait,
    .fb = api_fb,
    .fb_update = api_fb_update,
    .fb_update_rect = api_fb_update_rect,
    .buttons = api_buttons,
    .wheel = api_wheel,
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
    .rom_read = api_rom_read,
    .log = api_log,
    .set_error = api_set_error,
    .splash = api_splash
};

const struct n64_host_api *n64_get_host_api(void)
{
    return &host_api;
}

const char *n64_get_last_error(void)
{
    return s_api_error;
}

void n64_clear_last_error(void)
{
    s_api_error[0] = '\0';
}
