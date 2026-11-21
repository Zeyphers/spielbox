/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: unattended tests on the player itself.
 *
 * Script format, one directive per line:
 *
 *   room room_battle              start room (UNDERTALE_START_ROOM)
 *   globals battlegroup=4         GML globals (UNDERTALE_GLOBALS)
 *   spawn 20:obj_firestormgen     objects at frames (UNDERTALE_SPAWN)
 *   stats 50                      stats every N frames
 *   allow_rooms 1                 let the room change on its own
 *   frames 300                    stop after N frames
 *   keys 60:SELECT:4,150:RIGHT:30 buttons by frame and duration
 *   shots 0,150,299               frames to dump as PPM
 *   shot_every 50                 or dump every N frames
 *                                 (a late frame is not shown, so a dump is of
 *                                 the first frame shown from the one named)
 *   out toriel-fight              output directory (/Undertale/tests/out/X)
 *   log_flush 1                   write the log out after every stats line,
 *                                 so a freeze still leaves it on disk
 *
 * Everything after '#' on a line is a comment. A file with no directives is
 * a quick render check of the opening room.
 *
 * The run is bounded by `frames`; frames are written under
 * /Undertale/tests/out/<name>/ and a line per script goes to
 * /Undertale/tests/results.txt, so results can be read back over USB.
 ****************************************************************************/

#ifdef UNDERTALE_DEVTEST

#include <stdbool.h>
#include <stdint.h>
#include <stdarg.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>

#include "config.h"
#include "button.h"
#include "dir.h"
#include "file.h"
#include "usb.h"
#include "ut_devtest.h"
#include "ut_input.h"

extern volatile int ut_frames;
void ut_log(const char *fmt, ...);

#define UT_TEST_DIR     "/Undertale/tests"
#define UT_TEST_OUT     "/Undertale/tests/out"
#define UT_TEST_QUEUE   "/Undertale/tests/queue"
#define UT_TEST_RESULTS "/Undertale/tests/results.txt"

#define UT_TEST_SCRIPTS 16
#define UT_TEST_NAME    32
#define UT_TEST_FILE    4096
#define UT_TEST_KEYS    128
#define UT_TEST_SHOTS   32
#define UT_TEST_MAX_W   640

static char s_scripts[UT_TEST_SCRIPTS][UT_TEST_NAME];
static int s_script_count;
static int s_script_index;

static char s_text[UT_TEST_FILE];
static char s_start_room[64];
static char s_globals[128];
static char s_spawn[256];
static char s_stats[16];
static char s_allow_rooms[8];
static char s_room_at[128];
static char s_out[UT_TEST_NAME];
static char s_log_flush[8];

struct ut_test_key
{
    int frame;
    int duration;
    uint32_t bits;
};

static struct ut_test_key s_keys[UT_TEST_KEYS];
static int s_key_count;
static int s_shots[UT_TEST_SHOTS];
static int s_shot_count;
static int s_shot_every;
static int s_shot_span;         /* last shot_every interval dumped */
static int s_frames;
static bool s_active;
static bool s_stopped;
static bool s_cable;            /* the cable was in when the batch began */

static uint32_t ut_test_button(const char *name, size_t len)
{
    static const struct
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

/* "MENU+RIGHT" */
static uint32_t ut_test_buttons(const char *text)
{
    uint32_t bits = 0;

    while (*text)
    {
        const char *end = strchr(text, '+');
        size_t len = end ? (size_t)(end - text) : strlen(text);

        bits |= ut_test_button(text, len);
        if (!end)
            break;
        text = end + 1;
    }
    return bits;
}

/* "10:SCROLL_FWD:60,90:LEFT:40" */
static void ut_test_parse_keys(char *text)
{
    char *tok;
    char *save = NULL;

    for (tok = strtok_r(text, ",", &save);
         tok != NULL && s_key_count < UT_TEST_KEYS;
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
        bits = ut_test_buttons(first);
        if (frame < 0 || duration <= 0 || bits == 0)
            continue;
        s_keys[s_key_count].frame = frame;
        s_keys[s_key_count].duration = duration;
        s_keys[s_key_count].bits = bits;
        s_key_count++;
    }
}

/* "0,150,299" */
static void ut_test_parse_shots(char *text)
{
    char *tok;
    char *save = NULL;

    for (tok = strtok_r(text, ",", &save);
         tok != NULL && s_shot_count < UT_TEST_SHOTS;
         tok = strtok_r(NULL, ",", &save))
    {
        int frame = atoi(tok);

        if (frame < 0)
            continue;
        s_shots[s_shot_count++] = frame;
    }
}

static void ut_test_copy(char *dst, size_t len, const char *src)
{
    if (len == 0)
        return;
    while (*src == ' ' || *src == '\t')
        src++;
    strncpy(dst, src, len - 1);
    dst[len - 1] = '\0';
    {
        size_t n = strlen(dst);

        while (n > 0 && (dst[n - 1] == ' ' || dst[n - 1] == '\t' ||
                         dst[n - 1] == '\r' || dst[n - 1] == '\n'))
            dst[--n] = '\0';
    }
}

/* Reads the whole script. Returns its length, or -1. */
static int ut_test_read(const char *path)
{
    int fd = open(path, O_RDONLY);
    int len;

    if (fd < 0)
        return -1;
    len = read(fd, s_text, sizeof(s_text) - 1);
    close(fd);
    if (len < 0)
        return -1;
    s_text[len] = '\0';
    return len;
}

static void ut_test_defaults(void)
{
    s_start_room[0] = '\0';
    s_globals[0] = '\0';
    s_spawn[0] = '\0';
    s_stats[0] = '\0';
    s_allow_rooms[0] = '\0';
    s_room_at[0] = '\0';
    s_out[0] = '\0';
    s_log_flush[0] = '\0';
    s_key_count = 0;
    s_shot_count = 0;
    s_shot_every = 0;
    s_shot_span = -1;
    s_frames = 0;
}

static void ut_test_parse(void)
{
    char *line = s_text;

    while (line != NULL && *line)
    {
        char *eol = strchr(line, '\n');
        char *hash = strchr(line, '#');
        char *value;

        if (hash != NULL && (eol == NULL || hash < eol))
            *hash = '\0';
        if (eol != NULL)
            *eol = '\0';
        value = strchr(line, ' ');
        if (value != NULL)
        {
            *value++ = '\0';
            if (!strcmp(line, "room"))
                ut_test_copy(s_start_room, sizeof(s_start_room), value);
            else if (!strcmp(line, "globals"))
                ut_test_copy(s_globals, sizeof(s_globals), value);
            else if (!strcmp(line, "spawn"))
                ut_test_copy(s_spawn, sizeof(s_spawn), value);
            else if (!strcmp(line, "stats"))
                ut_test_copy(s_stats, sizeof(s_stats), value);
            else if (!strcmp(line, "allow_rooms"))
                ut_test_copy(s_allow_rooms, sizeof(s_allow_rooms), value);
            else if (!strcmp(line, "room_at"))
                ut_test_copy(s_room_at, sizeof(s_room_at), value);
            else if (!strcmp(line, "out"))
                ut_test_copy(s_out, sizeof(s_out), value);
            else if (!strcmp(line, "log_flush"))
                ut_test_copy(s_log_flush, sizeof(s_log_flush), value);
            else if (!strcmp(line, "frames"))
                s_frames = atoi(value);
            else if (!strcmp(line, "shot_every"))
                s_shot_every = atoi(value);
            else if (!strcmp(line, "shots"))
                ut_test_parse_shots(value);
            else if (!strcmp(line, "keys"))
                ut_test_parse_keys(value);
        }
        line = eol ? eol + 1 : NULL;
    }
}

int ut_devtest_script_count(void)
{
    DIR *dir;
    struct dirent *entry;

    s_script_count = 0;
    dir = opendir(UT_TEST_DIR);
    if (dir == NULL)
        return 0;
    while ((entry = readdir(dir)) != NULL && s_script_count < UT_TEST_SCRIPTS)
    {
        size_t len = strlen(entry->d_name);

        /* A Mac writes a "._name.txt" beside every file it copies to FAT;
         * it is metadata, not a script. */
        if (entry->d_name[0] == '.' || len < 5 || len >= UT_TEST_NAME ||
            strcmp(entry->d_name + len - 4, ".txt") != 0)
            continue;
        strncpy(s_scripts[s_script_count], entry->d_name, UT_TEST_NAME - 1);
        s_scripts[s_script_count][UT_TEST_NAME - 1] = '\0';
        s_script_count++;
    }
    closedir(dir);
    /* In name order, so a numbered queue runs in the order it was written. */
    {
        int i;

        for (i = 1; i < s_script_count; i++)
        {
            char swap[UT_TEST_NAME];
            int j = i;

            strncpy(swap, s_scripts[i], UT_TEST_NAME);
            while (j > 0 && strcmp(s_scripts[j - 1], swap) > 0)
            {
                strncpy(s_scripts[j], s_scripts[j - 1], UT_TEST_NAME);
                j--;
            }
            strncpy(s_scripts[j], swap, UT_TEST_NAME);
        }
    }
    return s_script_count;
}

const char *ut_devtest_script_name(int index)
{
    if (index < 0 || index >= s_script_count)
        return NULL;
    return s_scripts[index];
}

bool ut_devtest_script_begin(int index)
{
    char path[128];
    const char *name = ut_devtest_script_name(index);

    if (name == NULL)
        return false;
    s_script_index = index;
    s_active = false;
    ut_test_defaults();
    snprintf(path, sizeof(path), UT_TEST_DIR "/%s", name);
    if (ut_test_read(path) < 0)
        return false;
    ut_test_parse();
    if (s_frames <= 0)
    {
        /* Unattended: a script with no budget still has to end. */
        s_frames = 600;
        ut_log("UNDERTALE: test %s has no frames, using %d\n", name, s_frames);
    }
    if (s_out[0] == '\0')
    {
        char *dot;

        ut_test_copy(s_out, sizeof(s_out), name);
        dot = strrchr(s_out, '.');
        if (dot != NULL)
            *dot = '\0';
    }
    s_active = true;
    ut_log("=== test %s ===\n", name);
    ut_log("UNDERTALE: test %s room %s frames %d keys %d shots %d\n",
           name, s_start_room[0] ? s_start_room : "(start)", s_frames,
           s_key_count, s_shot_count);
    return true;
}

void ut_devtest_script_end(int result)
{
    int fd;

    if (!s_active)
        return;
    ut_log("UNDERTALE: test %s done result %d frames %d\n",
           ut_devtest_script_name(s_script_index), result, ut_frames);
    fd = open(UT_TEST_RESULTS, O_WRONLY | O_CREAT | O_APPEND, 0666);
    if (fd >= 0)
    {
        fdprintf(fd, "%s result=%d frames=%d%s\n",
                 ut_devtest_script_name(s_script_index), result, ut_frames,
                 s_stopped ? " stopped" : "");
        close(fd);
    }
    s_active = false;
}

bool ut_devtest_active(void)
{
    return s_active;
}

const char *ut_devtest_setting(const char *name)
{
    if (!s_active)
        return NULL;
    if (!strcmp(name, "UNDERTALE_START_ROOM"))
        return s_start_room[0] ? s_start_room : NULL;
    if (!strcmp(name, "UNDERTALE_GLOBALS"))
        return s_globals[0] ? s_globals : NULL;
    if (!strcmp(name, "UNDERTALE_SPAWN"))
        return s_spawn[0] ? s_spawn : NULL;
    if (!strcmp(name, "UNDERTALE_STATS_EVERY"))
        return s_stats[0] ? s_stats : NULL;
    if (!strcmp(name, "UNDERTALE_ALLOW_ROOMS"))
        return s_allow_rooms[0] ? s_allow_rooms : NULL;
    if (!strcmp(name, "UNDERTALE_ROOM_AT"))
        return s_room_at[0] ? s_room_at : NULL;
    if (!strcmp(name, "UNDERTALE_LOG_FLUSH"))
        return s_log_flush[0] ? s_log_flush : NULL;
    return NULL;
}

uint32_t ut_devtest_buttons(void)
{
    uint32_t bits = 0;
    int i;

    for (i = 0; i < s_key_count; i++)
    {
        if (ut_frames >= s_keys[i].frame &&
            ut_frames < s_keys[i].frame + s_keys[i].duration)
            bits |= s_keys[i].bits;
    }
    return bits;
}

/* A script owns the game's buttons, so the real ones are the way out: any
 * press, the Hold switch or the cable going in ends the run and the batch,
 * and the cable then reaches USB mode as usual. A cable that was in from
 * the start is the unattended case and stops nothing. Only while a script
 * runs: a game started from the menu is never ended from here. */
bool ut_devtest_should_quit(void)
{
    if (!s_active)
        return false;
    if (!s_stopped &&
        (button_hold() || button_status() != BUTTON_NONE ||
         (!s_cable && usb_detect() == USB_INSERTED)))
    {
        s_stopped = true;
        ut_log("UNDERTALE: test stopped at the player\n");
    }
    return s_stopped || ut_frames >= s_frames;
}

bool ut_devtest_stopped(void)
{
    return s_stopped;
}

/* One frame as PPM (P6), the same conversion the host harness writes, so a
 * player frame can be compared with a host frame byte for byte. */
static void ut_test_write_ppm(const char *path, const uint16_t *fb,
                              int w, int h)
{
    static uint8_t row[UT_TEST_MAX_W * 3];
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    int x, y;

    if (fd < 0)
        return;
    fdprintf(fd, "P6\n%d %d\n255\n", w, h);
    for (y = 0; y < h; y++)
    {
        for (x = 0; x < w; x++)
        {
            uint16_t c = fb[(size_t)y * w + x];

            row[x * 3 + 0] = (uint8_t)(((c >> 11) & 0x1f) * 255 / 31);
            row[x * 3 + 1] = (uint8_t)(((c >> 5) & 0x3f) * 255 / 63);
            row[x * 3 + 2] = (uint8_t)((c & 0x1f) * 255 / 31);
        }
        write(fd, row, (size_t)w * 3);
    }
    close(fd);
}

void ut_devtest_shot(const uint16_t *fb, int w, int h)
{
    char dir[128];
    char path[160];
    bool wanted = false;
    int i;

    if (!s_active || fb == NULL || w <= 0 || h <= 0 || w > UT_TEST_MAX_W)
        return;
    for (i = 0; i < s_shot_count; i++)
    {
        if (s_shots[i] >= 0 && ut_frames >= s_shots[i])
        {
            s_shots[i] = -1;
            wanted = true;
        }
    }
    if (s_shot_every > 0 && ut_frames / s_shot_every != s_shot_span)
    {
        s_shot_span = ut_frames / s_shot_every;
        wanted = true;
    }
    if (!wanted)
        return;

    mkdir(UT_TEST_OUT);
    snprintf(dir, sizeof(dir), UT_TEST_OUT "/%s", s_out);
    mkdir(dir);
    snprintf(path, sizeof(path), "%s/%05d.ppm", dir, ut_frames);
    ut_test_write_ppm(path, fb, w, h);
    ut_log("UNDERTALE: test %s frame %d -> %s\n", s_out, ut_frames, path);
}

/* The marker goes before the first script runs, so a crash or a reset in
 * the middle of a batch leaves a player that starts normally. */
bool ut_devtest_take_queue(void)
{
    if (!file_exists(UT_TEST_QUEUE))
        return false;
    remove(UT_TEST_QUEUE);
    s_stopped = false;
    s_cable = usb_detect() == USB_INSERTED;
    return true;
}

bool ut_devtest_queued(void)
{
    return file_exists(UT_TEST_QUEUE);
}

bool ut_devtest_expected(void)
{
    return dir_exists(UT_TEST_DIR);
}

#endif /* UNDERTALE_DEVTEST */
