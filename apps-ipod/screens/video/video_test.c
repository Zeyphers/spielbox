/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Simulator-only test harness for the Video screen. See video_test.h for
 * the environment variables. This file compiles only under SIMULATOR
 * (see the SOURCES entry); the shared headers keep every call site in
 * video.c and root_menu.c free of guards.
 *
 * Buttons are injected as real queue events, so they travel the same
 * action state machine a finger would: presses post the bare code and a
 * release follows a few ticks later, and context posts a repeat between
 * the two, the way the button driver would for a held Select.
 ****************************************************************************/

#ifdef SIMULATOR

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "string-extra.h"
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "tick.h"
#include "button.h"
#include "lcd.h"
#include "screens/video/video_test.h"

#define TEST_MAX_POSTS   96
#define TEST_MAX_SHOTS   16
#define TEST_MAX_DIR     200
#define TEST_MAX_TEXT    64

/* A release trails its press so the action system sees both halves, and a
 * repeat sits between them for a long press, the way held Select behaves. */
#define TEST_RELEASE_AFTER 4
#define TEST_REPEAT_AFTER  25
#define TEST_FILTER_WAIT   (5 * HZ)

struct test_post
{
    long tick;
    long button;
    int data;
    bool fired;
};

struct test_type
{
    long tick;
    char text[TEST_MAX_TEXT];
    bool fired;
};

static bool test_active;
static bool test_parsed;
static bool test_started;
static long test_opened;
static struct test_type type_events[8];
static int type_count;
static struct test_post posts[TEST_MAX_POSTS];
static int post_count;
static long shot_ticks[TEST_MAX_SHOTS];
static bool shot_fired[TEST_MAX_SHOTS];
static int shot_count;
static long run_ticks;
static char shots_dir[TEST_MAX_DIR];
static char pending_text[TEST_MAX_TEXT];

static void add_post(long tick, long button, int data)
{
    if (post_count < TEST_MAX_POSTS)
    {
        posts[post_count].tick = tick;
        posts[post_count].button = button;
        posts[post_count].data = data;
        posts[post_count].fired = false;
        post_count++;
    }
}

/* A click is the press and, for everything but the wheel, the release the
 * driver reports a few ticks later. The wheel reports no release at all. */
static void add_click(long tick, long button, int data)
{
    add_post(tick, button, data);
    if (button != BUTTON_SCROLL_FWD && button != BUTTON_SCROLL_BACK)
        add_post(tick + TEST_RELEASE_AFTER, button | BUTTON_REL, 0);
}

static void add_press(long tick, const char *name, size_t len)
{
    int i, n = 0, dir = 1;

    if (len == 2 && !memcmp(name, "up", 2))
    {
        add_click(tick, BUTTON_SCROLL_BACK, 1 << 24);
        return;
    }
    if (len == 4 && !memcmp(name, "down", 4))
    {
        add_click(tick, BUTTON_SCROLL_FWD, 1 << 24);
        return;
    }
    if (len == 4 && !memcmp(name, "left", 4))
    {
        add_click(tick, BUTTON_LEFT, 0);
        return;
    }
    if (len == 5 && !memcmp(name, "right", 5))
    {
        add_click(tick, BUTTON_RIGHT, 0);
        return;
    }
    if (len == 6 && !memcmp(name, "select", 6))
    {
        add_click(tick, BUTTON_SELECT, 0);
        return;
    }
    if (len == 4 && !memcmp(name, "menu", 4))
    {
        add_click(tick, BUTTON_MENU, 0);
        return;
    }
    if (len == 4 && !memcmp(name, "play", 4))
    {
        add_click(tick, BUTTON_PLAY, 0);
        return;
    }
    if (len == 7 && !memcmp(name, "context", 7))
    {
        add_post(tick, BUTTON_SELECT, 0);
        add_post(tick + TEST_REPEAT_AFTER, BUTTON_SELECT | BUTTON_REPEAT, 0);
        add_post(tick + TEST_REPEAT_AFTER + TEST_RELEASE_AFTER,
                 BUTTON_SELECT | BUTTON_REL, 0);
        return;
    }
    if (len > 7 && !memcmp(name, "scroll+", 7))
        n = atoi(name + 7);
    else if (len > 7 && !memcmp(name, "scroll-", 7))
    {
        n = atoi(name + 7);
        dir = -1;
    }
    else if (len > 5 && !memcmp(name, "type:", 5))
    {
        /* Armed when its tick comes, not at parse: the prompt may open
         * before or after, and re-entering the screen re-arms it. */
        if (type_count < 8)
        {
            type_events[type_count].tick = tick;
            snprintf(type_events[type_count].text,
                     sizeof(type_events[type_count].text), "%.*s",
                     (int)(len - 5), name + 5);
            type_events[type_count].fired = false;
            type_count++;
        }
        return;
    }
    else
        return;

    if (n <= 0)
        n = 1;
    if (n > 16)
        n = 16;
    for (i = 0; i < n; i++)
        add_click(tick, dir < 0 ? BUTTON_SCROLL_BACK : BUTTON_SCROLL_FWD,
                  1 << 24);
}

static void parse_keys(const char *keys)
{
    const char *p = keys;

    while (*p)
    {
        const char *comma, *colon;
        long tick;

        colon = strchr(p, ':');
        if (!colon)
            break;
        /* A type: answer holds its own colon, so the tick ends at the
         * first one and the button runs to the comma. */
        tick = strtol(p, NULL, 10);
        comma = strchr(colon + 1, ',');
        if (!comma)
            comma = colon + 1 + strlen(colon + 1);
        add_press(tick, colon + 1, (size_t)(comma - (colon + 1)));
        p = *comma ? comma + 1 : comma;
    }
}

static void parse_shots(const char *shots)
{
    const char *p = shots;

    while (*p && shot_count < TEST_MAX_SHOTS)
    {
        shot_ticks[shot_count] = strtol(p, NULL, 10);
        shot_fired[shot_count] = false;
        shot_count++;
        p = strchr(p, ',');
        if (!p)
            break;
        p++;
    }
}

static void parse_once(void)
{
    const char *keys, *shots, *dir, *run;

    if (test_parsed)
        return;
    test_parsed = true;
    keys = getenv("VIDEO_KEYS");
    shots = getenv("VIDEO_SHOT_TICKS");
    dir = getenv("VIDEO_SHOTS");
    run = getenv("VIDEO_RUN");
    test_active = getenv("ROCKBOX_AUTO_VIDEO") || keys || shots || dir || run;
    if (!test_active)
        return;
    if (keys)
        parse_keys(keys);
    if (shots)
        parse_shots(shots);
    if (dir)
        strlcpy(shots_dir, dir, sizeof(shots_dir));
    if (run)
        run_ticks = strtol(run, NULL, 10);
}

static void put_u16(FILE *f, unsigned v)
{
    fputc(v & 0xff, f);
    fputc((v >> 8) & 0xff, f);
}

static void put_u32(FILE *f, unsigned long v)
{
    put_u16(f, v & 0xffff);
    put_u16(f, (v >> 16) & 0xffff);
}

/* The LCD as a 24-bit BMP: rows bottom-up, BGR, converted from RGB565. */
static void save_shot(long tick)
{
    char path[TEST_MAX_DIR + 32];
    FILE *f;
    int x, y;

    if (!shots_dir[0])
        return;
    snprintf(path, sizeof(path), "%s/video_%ld.bmp", shots_dir, tick);
    f = fopen(path, "wb");
    if (!f)
        return;
    lcd_update();
    lcd_set_viewport(NULL);
    fputc('B', f);
    fputc('M', f);
    put_u32(f, 54 + (unsigned long)LCD_WIDTH * LCD_HEIGHT * 3);
    put_u32(f, 0);
    put_u32(f, 54);
    put_u32(f, 40);
    put_u32(f, LCD_WIDTH);
    put_u32(f, LCD_HEIGHT);
    put_u16(f, 1);
    put_u16(f, 24);
    put_u32(f, 0);
    put_u32(f, (unsigned long)LCD_WIDTH * LCD_HEIGHT * 3);
    put_u32(f, 2835);
    put_u32(f, 2835);
    put_u32(f, 0);
    put_u32(f, 0);
    for (y = LCD_HEIGHT - 1; y >= 0; y--)
    {
        fb_data *src = FBADDR(0, y);

        for (x = 0; x < LCD_WIDTH; x++)
        {
            unsigned v = *src++;

            fputc(((v & 31) * 255) / 31, f);
            fputc((((v >> 5) & 63) * 255) / 63, f);
            fputc((((v >> 11) & 31) * 255) / 31, f);
        }
    }
    fclose(f);
}

static void video_test_tick(void);

void video_test_open(void)
{
    int i;

    parse_once();
    if (!test_active || test_started)
        return;
    test_started = true;
    test_opened = current_tick;
    pending_text[0] = '\0';
    for (i = 0; i < post_count; i++)
        posts[i].fired = false;
    for (i = 0; i < shot_count; i++)
        shot_fired[i] = false;
    for (i = 0; i < type_count; i++)
        type_events[i].fired = false;
    /* A task of its own, so a script that leaves the screen still gets
     * its presses, its shots and its exit. */
    tick_add_task(video_test_tick);
}

static void video_test_tick(void)
{
    int i;
    long elapsed;

    if (!test_active)
        return;
    elapsed = current_tick - test_opened;
    for (i = 0; i < type_count; i++)
    {
        if (!type_events[i].fired && type_events[i].tick <= elapsed)
        {
            type_events[i].fired = true;
            strlcpy(pending_text, type_events[i].text, sizeof(pending_text));
        }
    }
    for (i = 0; i < post_count; i++)
    {
        if (!posts[i].fired && posts[i].tick <= elapsed)
        {
            if (button_queue_full())
                break; /* next tick, once the queue has drained */
            posts[i].fired = true;
            button_queue_post(posts[i].button, posts[i].data);
        }
    }
    for (i = 0; i < shot_count; i++)
    {
        if (!shot_fired[i] && shot_ticks[i] <= elapsed)
        {
            shot_fired[i] = true;
            save_shot(shot_ticks[i]);
        }
    }
    if (run_ticks > 0 && elapsed >= run_ticks)
        exit(0);
}

bool video_test_filter(char *buf, size_t size)
{
    long until;

    if (!test_active || !buf || size == 0 || type_count == 0)
        return false;
    if (!pending_text[0])
    {
        /* The script arms its answer after the long-press, so wait for
         * it rather than demanding type: come first. */
        until = current_tick + TEST_FILTER_WAIT;
        while (!pending_text[0] && (until - current_tick) > 0)
            sleep(1);
        if (!pending_text[0])
            return false;
    }
    strlcpy(buf, pending_text, size);
    pending_text[0] = '\0';
    return true;
}

bool video_test_autoboot(void)
{
    parse_once();
    return test_active && getenv("ROCKBOX_AUTO_VIDEO") != NULL;
}

#endif /* SIMULATOR */
