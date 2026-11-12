/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Subtitles: the .srt beside a clip, parsed once into a cue table and
 * drawn over the picture after every frame the engine puts on the screen.
 * The parse keeps the text in one buffer -- a file is read whole and the
 * cues index into it -- and drops the <i>/<font> tags SRT files carry.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include "string-extra.h"
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "file.h"
#include "dir.h"
#include "lcd.h"
#include "font.h"
#include "core_alloc.h"
#include "screens/video/video_sub.h"

#define SUB_BYTES      (256*1024)
#define SUB_MAX_CUES   600
#define SUB_ROW_LEN    72
#define SUB_MAX_ROWS   3
#define SUB_TICKS_MS   45   /* the engine's 45 kHz clock, per millisecond */
#define SUB_LARGE_FONT "/.rockbox/fonts/22-noto-sans-medium.fnt"

struct cue
{
    uint32_t start, end;  /* 45 kHz ticks */
    uint32_t off, len;    /* into blob */
};

static struct cue cues[SUB_MAX_CUES];
static int cue_count;
static char *blob;
static size_t blob_len;
static int blob_handle = -1;
static int large_font = -1;

static const unsigned sub_colours[VIDEO_SUB_COLOUR_COUNT] =
{
    LCD_RGBPACK(255, 255, 255),
    LCD_RGBPACK(255, 222,  64),
    LCD_RGBPACK(128, 224, 255),
    LCD_RGBPACK(150, 255, 150),
    LCD_RGBPACK(255, 160, 220),
};

/* ---- parsing ---- */

static const char *line_end(const char *p, const char *end)
{
    while (p < end && *p != '\n' && *p != '\r')
        p++;
    return p;
}

/* Past one line terminator, and no further: a blank line stays visible to
 * whoever is counting them. */
static const char *advance(const char *p, const char *end)
{
    p = line_end(p, end);
    if (p < end && *p == '\r')
        p++;
    if (p < end && *p == '\n')
        p++;
    return p;
}

static const char *digits(const char *s, unsigned *v, int n)
{
    int i;

    *v = 0;
    for (i = 0; i < n; i++)
    {
        if (*s < '0' || *s > '9')
            return NULL;
        *v = *v * 10 + (unsigned)(*s++ - '0');
    }
    return s;
}

/* hh:mm:ss,mmm -- the comma is a full stop in some files. */
static bool parse_ts(const char *s, uint32_t *out)
{
    unsigned h, m, sec, ms;

    if (!(s = digits(s, &h, 2)) || *s++ != ':'
        || !(s = digits(s, &m, 2)) || *s++ != ':'
        || !(s = digits(s, &sec, 2)) || (*s != ',' && *s != '.'))
        return false;
    s++;
    if (!(s = digits(s, &ms, 3)))
        return false;
    *out = ((h * 3600u + m * 60u + sec) * 1000u + ms) * SUB_TICKS_MS;
    return true;
}

/* Compacts the cue's text in place: no tags, no carriage returns, no
 * trailing blank lines. */
static void strip_markup(struct cue *c)
{
    char *t = blob + c->off;
    char *end = t + c->len;
    char *d = t, *s = t;
    bool tag = false;

    while (s < end)
    {
        if (*s == '<')
        {
            tag = true;
            s++;
            continue;
        }
        if (tag)
        {
            if (*s == '>')
                tag = false;
            s++;
            continue;
        }
        if (*s == '\r')
        {
            s++;
            continue;
        }
        *d++ = *s++;
    }
    while (d > t && (d[-1] == '\n' || d[-1] == ' '))
        d--;
    c->len = (uint32_t)(d - t);
}

static void parse(void)
{
    const char *end = blob + blob_len;
    const char *p = blob;

    while (p < end && cue_count < SUB_MAX_CUES)
    {
        const char *le, *arrow = NULL, *q;
        uint32_t start, stop;
        struct cue *c;

        while (p < end && (*p == '\n' || *p == '\r'))
            p++;
        if (p >= end)
            break;
        le = line_end(p, end);

        for (q = p; q + 3 <= le; q++)
        {
            if (q[0] == '-' && q[1] == '-' && q[2] == '>')
            {
                arrow = q;
                break;
            }
        }
        if (!arrow || !parse_ts(p, &start))
        {
            p = advance(p, end);
            continue;
        }
        q = arrow + 3;
        while (q < le && *q == ' ')
            q++;
        if (!parse_ts(q, &stop) || stop <= start)
        {
            p = advance(p, end);
            continue;
        }

        /* The text runs from the next line to the next blank one. */
        {
            const char *t = advance(p, end);
            const char *tend = t;

            while (tend < end)
            {
                const char *e = line_end(tend, end);

                if (e == tend)
                    break;
                tend = advance(tend, end);
            }
            c = &cues[cue_count];
            c->start = start;
            c->end = stop;
            c->off = (uint32_t)(t - blob);
            c->len = (uint32_t)(tend - t);
            strip_markup(c);
            if (c->len > 0)
                cue_count++;
            p = tend;
        }
    }
}

/* Last cue that starts at or before 't', or -1. */
static int find_cue(uint32_t t)
{
    int lo = 0, hi = cue_count - 1, best = -1;

    while (lo <= hi)
    {
        int mid = (lo + hi) / 2;

        if (cues[mid].start <= t)
        {
            best = mid;
            lo = mid + 1;
        }
        else
        {
            hi = mid - 1;
        }
    }
    return best;
}

/* ---- drawing ---- */

static int sub_font(uint8_t size)
{
    if (size == VIDEO_SUB_SMALL)
        return FONT_SYSFIXED;
    if (size == VIDEO_SUB_LARGE && large_font >= 0)
        return large_font;
    return FONT_UI;
}

/* Author line breaks are kept; anything wider than the screen wraps. */
static int wrap(const char *s, size_t len, int font, int maxw,
                char rows[][SUB_ROW_LEN], int max_rows)
{
    int n = 0;
    size_t i = 0;

    while (i < len && n < max_rows)
    {
        size_t start = i, lend, pos;

        while (i < len && s[i] != '\n')
            i++;
        lend = i;
        if (i < len)
            i++;

        pos = start;
        while (pos < lend && n < max_rows)
        {
            size_t best = pos, wend = pos;

            while (wend < lend)
            {
                size_t ws = wend, we;
                size_t n2;
                int tw;
                char trial[SUB_ROW_LEN];

                while (ws < lend && s[ws] == ' ')
                    ws++;
                if (ws >= lend)
                    break;
                we = ws;
                while (we < lend && s[we] != ' ')
                    we++;

                n2 = we - pos;
                if (n2 > SUB_ROW_LEN - 1)
                    n2 = SUB_ROW_LEN - 1;
                memcpy(trial, s + pos, n2);
                trial[n2] = '\0';
                font_getstringsize((const unsigned char *)trial, &tw, NULL,
                                   font);

                if (best > pos && tw > maxw)
                    break;      /* this word starts the next row */
                best = we;
                wend = we;
                if (tw > maxw)
                    break;      /* one word wider than the screen */
            }
            if (best <= pos)
                best = pos + 1;

            {
                size_t n2 = best - pos;

                if (n2 > SUB_ROW_LEN - 1)
                    n2 = SUB_ROW_LEN - 1;
                memcpy(rows[n], s + pos, n2);
                rows[n][n2] = '\0';
                n++;
            }
            pos = best;
            while (pos < lend && s[pos] == ' ')
                pos++;
        }
    }
    return n;
}

void video_sub_draw(uint32_t ticks, uint8_t size, uint8_t colour,
                    uint8_t pos, int bottom_avoid)
{
    char rows[SUB_MAX_ROWS][SUB_ROW_LEN];
    int idx, font, nrows, lh, top, i;
    const char *text;
    size_t len;
    unsigned fg;

    if (!blob || cue_count == 0)
        return;
    idx = find_cue(ticks);
    if (idx < 0 || ticks >= cues[idx].end)
        return;

    text = blob + cues[idx].off;
    len = cues[idx].len;

    font = sub_font(size);
    lcd_setfont(font);
    lh = font_get(font)->height;
    nrows = wrap(text, len, font, LCD_WIDTH - 8, rows, SUB_MAX_ROWS);
    if (nrows <= 0)
        return;

    if (pos == VIDEO_SUB_TOP)
        top = 6;
    else
        top = LCD_HEIGHT - 6 - nrows * lh - bottom_avoid;
    if (top < 0)
        top = 0;

    fg = sub_colours[colour < VIDEO_SUB_COLOUR_COUNT ? colour : 0];

    for (i = 0; i < nrows; i++)
    {
        int w = 0, x, y = top + i * lh;

        lcd_getstringsize((const unsigned char *)rows[i], &w, NULL);
        x = (LCD_WIDTH - w) / 2;
        if (x < 2)
            x = 2;
        /* Solid drawing with the background black gives the text its own
         * plate, which is what keeps it readable over a bright picture. */
        lcd_set_foreground(fg);
        lcd_putsxy(x, y, (const unsigned char *)rows[i]);
    }
    lcd_update_rect(0, top, LCD_WIDTH, nrows * lh + 1);
}

/* ---- loading ---- */

static bool srt_path(const char *video_path, const char *ext,
                     char *buf, size_t len)
{
    const char *dot = strrchr(video_path, '.');
    size_t base;

    if (!dot)
        return false;
    base = (size_t)(dot - video_path);
    if (base + 4 >= len)
        return false;
    memcpy(buf, video_path, base);
    memcpy(buf + base, ext, 5);
    return true;
}

void video_sub_close(void)
{
    if (blob_handle > 0)
        blob_handle = core_free(blob_handle);
    if (large_font >= 0)
    {
        font_unload(large_font);
        large_font = -1;
    }
    blob = NULL;
    blob_len = 0;
    cue_count = 0;
}

bool video_sub_open(const char *video_path)
{
    char path[MAX_PATH];
    int fd;
    ssize_t n;

    video_sub_close();
    if (!srt_path(video_path, ".srt", path, sizeof(path)))
        return false;

    fd = open(path, O_RDONLY);
    if (fd < 0 && srt_path(video_path, ".SRT", path, sizeof(path)))
        fd = open(path, O_RDONLY);
    if (fd < 0)
        return false;

    blob_handle = core_alloc(SUB_BYTES);
    if (blob_handle <= 0)
    {
        close(fd);
        return false;
    }
    blob = core_get_data(blob_handle);
    n = read(fd, blob, SUB_BYTES);
    close(fd);
    if (n <= 0)
    {
        video_sub_close();
        return false;
    }
    blob_len = (size_t)n;
    cue_count = 0;
    parse();
    if (cue_count == 0)
    {
        video_sub_close();
        return false;
    }
    return true;
}

bool video_sub_present(void)
{
    return blob != NULL && cue_count > 0;
}

void video_sub_set_size(int size)
{
    if (size == VIDEO_SUB_LARGE && large_font == -1)
        large_font = font_load(SUB_LARGE_FONT);
}
