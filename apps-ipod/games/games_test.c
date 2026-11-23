/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Device tests for the Games screen; see games_test.h. A thread of its own
 * posts the script's presses and saves the screenshots, so the screen being
 * tested runs exactly as it does under a thumb.
 ****************************************************************************/

#ifdef UNDERTALE_DEVTEST

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include "string-extra.h"
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "thread.h"
#include "file.h"
#include "dir.h"
#include "lcd.h"
#include "button.h"
#include "usb.h"
#include "widgets/splash.h"
#include "system/strutil.h"
#include "games/games_menu.h"
#include "games/games_test.h"
#include "games/game_quit.h"

#define TEST_DIR    "/.rockbox/games/test"
#define TEST_QUEUE  TEST_DIR "/queue"
#define TEST_SCRIPT TEST_DIR "/script.txt"
#define TEST_LOG    TEST_DIR "/log.txt"
#define TEST_STEPS  96
#define RELEASE_AFTER 4             /* ticks between a press and its release */

struct step
{
    long tick;
    long button;                    /* 0 for shot or end */
    bool shot, end, quit, fired;
};

static struct step s_steps[TEST_STEPS];
static int s_step_count;
static long s_start;
static volatile bool s_active, s_done;
static const fb_data *s_screen;
/* Generous: the thread calls into the file system to save a screenshot. */
static long s_stack[4 * DEFAULT_STACK_SIZE / sizeof(long)];
static unsigned char s_row[LCD_WIDTH * 3];
static char s_log[4096];
static size_t s_log_len;

void games_test_log(const char *fmt, ...)
{
    va_list ap;
    int n;

    if (!s_active || s_log_len >= sizeof(s_log) - 1)
        return;
    n = snprintf(s_log + s_log_len, sizeof(s_log) - s_log_len, "[%ld] ",
                 current_tick - s_start);
    if (n > 0)
        s_log_len = MIN(s_log_len + n, sizeof(s_log) - 1);
    va_start(ap, fmt);
    n = vsnprintf(s_log + s_log_len, sizeof(s_log) - s_log_len, fmt, ap);
    va_end(ap);
    if (n > 0)
        s_log_len = MIN(s_log_len + n, sizeof(s_log) - 1);
}

bool games_test_active(void)
{
    return s_active;
}

bool games_tests_expected(void)
{
    return dir_exists(TEST_DIR);
}

bool games_tests_queued(void)
{
    return !button_hold() && file_exists(TEST_QUEUE);
}

static long button_named(const char *name)
{
    static const struct { const char *name; long button; } names[] = {
        { "down", BUTTON_SCROLL_FWD }, { "up", BUTTON_SCROLL_BACK },
        { "select", BUTTON_SELECT }, { "left", BUTTON_LEFT },
        { "right", BUTTON_RIGHT }, { "menu", BUTTON_MENU },
        { "play", BUTTON_PLAY },
    };

    for (size_t i = 0; i < ARRAYLEN(names); i++)
        if (!strcmp(name, names[i].name))
            return names[i].button;
    return 0;
}

static bool load_script(void)
{
    char line[64];
    int fd = open(TEST_SCRIPT, O_RDONLY);

    s_step_count = 0;
    if (fd < 0)
        return false;
    while (read_line(fd, line, sizeof(line)) > 0 && s_step_count < TEST_STEPS)
    {
        char *word = strchr(line, ' ');
        struct step *st = &s_steps[s_step_count];

        if (line[0] < '0' || line[0] > '9' || !word)
            continue;
        *word++ = '\0';
        memset(st, 0, sizeof(*st));
        st->tick = atoi(line);
        st->shot = !strcmp(word, "shot");
        st->end = !strcmp(word, "end");
        st->quit = !strcmp(word, "quit");
        st->button = button_named(word);
        if (st->shot || st->end || st->quit || st->button)
            s_step_count++;
    }
    close(fd);
    return s_step_count > 0;
}

static void put16(unsigned char *p, unsigned v)
{
    p[0] = v & 0xff;
    p[1] = (v >> 8) & 0xff;
}

static void put32(unsigned char *p, unsigned long v)
{
    put16(p, v & 0xffff);
    put16(p + 2, (v >> 16) & 0xffff);
}

/* The screen as a 24-bit BMP, bottom row first. */
static void save_shot(long tick)
{
    unsigned char hdr[54];
    char path[64];
    int fd;

    snprintf(path, sizeof(path), TEST_DIR "/shot_%04ld.bmp", tick);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return;
    memset(hdr, 0, sizeof(hdr));
    hdr[0] = 'B';
    hdr[1] = 'M';
    put32(hdr + 2, 54 + LCD_WIDTH * LCD_HEIGHT * 3);
    put32(hdr + 10, 54);
    put32(hdr + 14, 40);
    put32(hdr + 18, LCD_WIDTH);
    put32(hdr + 22, LCD_HEIGHT);
    put16(hdr + 26, 1);
    put16(hdr + 28, 24);
    put32(hdr + 34, LCD_WIDTH * LCD_HEIGHT * 3);
    write(fd, hdr, sizeof(hdr));
    for (int y = LCD_HEIGHT - 1; y >= 0; y--)
    {
        const fb_data *src = s_screen + y * LCD_WIDTH;

        for (int x = 0; x < LCD_WIDTH; x++)
        {
            unsigned v = src[x];

            s_row[x * 3] = (v & 31) * 255 / 31;
            s_row[x * 3 + 1] = ((v >> 5) & 63) * 255 / 63;
            s_row[x * 3 + 2] = ((v >> 11) & 31) * 255 / 31;
        }
        write(fd, s_row, sizeof(s_row));
    }
    close(fd);
}

static void test_thread(void)
{
    while (!s_done)
    {
        long elapsed = current_tick - s_start;
        bool left = false;

        for (int i = 0; i < s_step_count; i++)
        {
            struct step *st = &s_steps[i];

            if (st->fired)
                continue;
            left = true;
            if (st->tick > elapsed)
                continue;
            st->fired = true;
            if (st->shot)
                save_shot(st->tick);
            else if (st->end)
                s_done = true;
            else if (st->quit)
                game_quit_force();
            else
            {
                long data = (st->button == BUTTON_SCROLL_FWD ||
                             st->button == BUTTON_SCROLL_BACK) ? 1 << 24 : 0;

                button_queue_post(st->button, data);
                if (!data)
                {
                    sleep(RELEASE_AFTER);
                    button_queue_post(st->button | BUTTON_REL, 0);
                }
            }
        }
        if (!left)
            s_done = true;
        sleep(1);
    }
    thread_exit();
}

void games_tests_run(void)
{
    struct viewport *vp;
    int fd;

    if (!games_tests_queued())
        return;
    remove(TEST_QUEUE);
    if (!load_script())
        return;
    vp = lcd_set_viewport(NULL);
    s_screen = vp->buffer->fb_ptr;
    lcd_set_viewport(vp);
    s_log_len = 0;
    s_done = false;
    s_active = true;
    s_start = current_tick;
    games_test_log("start, %d steps\n", s_step_count);
    if (create_thread(test_thread, s_stack, sizeof(s_stack), 0, "games test"
                      IF_PRIO(, PRIORITY_USER_INTERFACE)
                      IF_COP(, CPU)) == 0)
    {
        s_active = false;
        return;
    }
    /* Games returns when the script's MENU takes it to the main menu. */
    games_screen();
    while (!s_done)
        sleep(HZ / 10);
    games_test_log("end\n");
    s_active = false;
    fd = open(TEST_LOG, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd >= 0)
    {
        write(fd, s_log, s_log_len);
        close(fd);
    }
    if (usb_detect() == USB_INSERTED)
    {
        splash(HZ, "Games test done");
        usb_status_event(USB_INSERTED);
    }
    else
        splash(HZ * 3, "Games test done: plug in");
}

#endif /* UNDERTALE_DEVTEST */
