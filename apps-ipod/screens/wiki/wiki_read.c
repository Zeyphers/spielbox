/***************************************************************************
 * Wiki article reader. The markup (see wiki_pack.py) is laid out once into
 * rows, each with its y on one long page, and the wheel scrolls a window
 * over them. Reading gets the whole screen: no title bar or hints, only a
 * scroll bar.
 *
 *   wheel  scroll        >> / <<  page down / up      PLAY  contents
 *   SELECT open the outlined picture                  MENU  back
 *
 * Pictures decode when they first come into view, into a few cached slots.
 * The viewer shows one fitted to the screen, its caption over it:
 *
 *   wheel  next / previous picture    SELECT  caption on / off    MENU back
 *
 * Parts: memory and fonts, layout, drawing, contents, the viewer, the loop.
 ***************************************************************************/
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "lcd.h"
#include "font.h"
#include "button.h"
#include "rbpaths.h"
#include "system/shutdown.h"
#include "audio/sound_feedback.h"
#include "draw/screen_access.h"
#include "draw/round_rect.h"
#include "draw/jpeg_load.h"
#include "widgets/splash.h"
#include "screens/ask/ask_draw.h"
#include "screens/wiki/wiki_read.h"

#define MARGIN      10
#define TEXT_W      (LCD_WIDTH - 2 * MARGIN)
#define INDENT      14
#define MARKUP_CAP  (200 * 1024 + 1)    /* wiki_pack.py's MAX_MARKUP */
#define MAX_ROWS    12000
#define MAX_WRAP    400
#define MAX_PICS    300
#define MAX_HEADS   200
#define PIC_W       TEXT_W
#define PIC_H       160
#define SLOTS       4                   /* pictures on screen at once */

enum { R_TITLE, R_H2, R_H3, R_TEXT, R_BULLET, R_LIST, R_KEY, R_VALUE,
       R_PIC, R_CAPTION, R_RULE };

struct row
{
    int y, off;         /* off: into the markup, or a picture's id */
    short len, h;       /* len: bytes, or a picture's width */
    unsigned char kind;
};

struct slot
{
    int id;
    struct bitmap bm;   /* data is NULL when the picture failed */
    unsigned char *buf;
};

static char *markup;
static struct row *rows;
static void *work;
static unsigned char *view_buf;
static struct slot slots[SLOTS];
static size_t slot_bytes, view_bytes;
static int nrows, total_h, scroll, pack, next_slot;
static int pics[MAX_PICS], pic_cap[MAX_PICS], npics;
static int heads[MAX_HEADS], nheads;
static int font_serif = FONT_UI, font_bold = FONT_UI;

/* ---- memory and fonts ---- */

size_t wiki_read_mem(void)
{
    slot_bytes = ALIGN_UP(PIC_W * PIC_H * sizeof(fb_data) +
                          JPEG_DECODE_OVERHEAD + 64, 8);
    view_bytes = ALIGN_UP(LCD_WIDTH * LCD_HEIGHT * sizeof(fb_data) +
                          JPEG_DECODE_OVERHEAD + 64, 8);
    return ALIGN_UP(MARKUP_CAP, 8) + MAX_ROWS * sizeof(struct row) +
           ALIGN_UP(wiki_work_size(), 8) + SLOTS * slot_bytes + view_bytes;
}

void wiki_read_setup(void *mem)
{
    unsigned char *p = (unsigned char *)ALIGN_UP((uintptr_t)mem, 8);
    int k;

    markup = (char *)p;
    p += ALIGN_UP(MARKUP_CAP, 8);
    rows = (struct row *)p;
    p += MAX_ROWS * sizeof(struct row);
    work = p;
    p += ALIGN_UP(wiki_work_size(), 8);
    for (k = 0; k < SLOTS; k++, p += slot_bytes)
        slots[k].buf = p;
    view_buf = p;
}

static int load_font(const char *name)
{
    char path[MAX_PATH];
    int id;
    snprintf(path, sizeof(path), FONT_DIR "/%s", name);
    id = font_load(path);
    return id >= 0 ? id : FONT_UI;
}

void wiki_read_fonts(bool load)
{
    if (load)
    {
        font_serif = load_font("22-noto-serif.fnt");
        font_bold = load_font("18-noto-sans-bold.fnt");
        return;
    }
    if (font_serif != FONT_UI)
        font_unload(font_serif);
    if (font_bold != FONT_UI)
        font_unload(font_bold);
    font_serif = font_bold = FONT_UI;
}

static int row_font(int kind)
{
    switch (kind)
    {
        case R_TITLE:   return ask_font_big;
        case R_H2:      return font_serif;
        case R_H3:      return font_bold;
        case R_KEY:
        case R_CAPTION: return ask_font_small;
        default:        return ask_font_body;
    }
}

/* ---- layout ---- */

static void add_row(int kind, int off, int len, int h, int *y)
{
    struct row *r;
    if (nrows >= MAX_ROWS)
        return;
    r = &rows[nrows++];
    r->y = *y;
    r->off = off;
    r->len = len;
    r->h = h;
    r->kind = kind;
    *y += h;
}

/* Wraps a block of text into rows; leading is added to each line. */
static void add_text(int kind, char *text, int width, int leading, int *y)
{
    static short starts[MAX_WRAP], lens[MAX_WRAP];
    int font = row_font(kind), lh = ask_font_height(font) + leading, n, i;

    if (strlen(text) > 30000)
        text[30000] = '\0';     /* ask_wrap's offsets are shorts */
    n = ask_wrap(font, text, width, starts, lens, MAX_WRAP);
    for (i = 0; i < n; i++)
        add_row(kind == R_BULLET && i ? R_LIST : kind,
                text - markup + starts[i], lens[i], lh, y);
}

static void fit(int *w, int *h, int mw, int mh)
{
    if (*w > mw)
    {
        *h = *h * mw / *w;
        *w = mw;
    }
    if (*h > mh)
    {
        *w = *w * mh / *h;
        *h = mh;
    }
    *w = MAX(*w, 1);
    *h = MAX(*h, 1);
}

static void layout(void)
{
    char *p = markup;
    int y = 10, prev = 0;

    nrows = npics = nheads = 0;
    while (*p)
    {
        char kind = *p++, *text = p, *end = strchr(p, '\n'), *tab;

        if (end)
            *end = '\0';
        tab = strchr(text, '\t');
        if (tab && (kind == 'K' || kind == 'I'))
            *tab++ = '\0';
        if (prev == 'K' && kind != 'K')
            y += 10;            /* after the infobox */
        switch (kind)
        {
            case 'T':
                add_text(R_TITLE, text, TEXT_W, 0, &y);
                add_row(R_RULE, 0, 0, 12, &y);
                break;
            case '2':
                y += 12;
                if (nheads < MAX_HEADS)
                    heads[nheads++] = nrows;
                add_text(R_H2, text, TEXT_W, 0, &y);
                add_row(R_RULE, 0, 0, 8, &y);
                break;
            case '3':
            case '4':
                y += 8;
                if (nheads < MAX_HEADS)
                    heads[nheads++] = nrows;
                add_text(R_H3, text, TEXT_W, 2, &y);
                y += 2;
                break;
            case 'P':
                add_text(R_TEXT, text, TEXT_W, 3, &y);
                y += 8;
                break;
            case 'L':
                add_text(R_BULLET, text, TEXT_W - INDENT, 3, &y);
                y += 3;
                break;
            case 'K':
                if (prev != 'K')
                    add_row(R_VALUE, 0, 0, 6, &y);  /* panel's top edge */
                add_text(R_KEY, text, TEXT_W - 8, 1, &y);
                if (tab)
                    add_text(R_VALUE, tab, TEXT_W - 8, 2, &y);
                add_row(R_VALUE, 0, 0, 5, &y);
                break;
            case 'I':
            {
                int id = atoi(text), w, h;
                if (npics < MAX_PICS && wiki_picture_size(pack, id, &w, &h))
                {
                    fit(&w, &h, PIC_W, PIC_H);
                    y += 4;
                    pics[npics] = nrows;
                    pic_cap[npics++] = tab && *tab ? tab - markup : -1;
                    add_row(R_PIC, id, w, h + 6, &y);
                    if (tab && *tab)
                        add_text(R_CAPTION, tab, TEXT_W - 20, 2, &y);
                    y += 10;
                }
                break;
            }
        }
        prev = kind;
        p = end ? end + 1 : text + strlen(text);
    }
    total_h = y + 20;
}

/* ---- drawing ---- */

static struct slot *picture(int id, int w, int h)
{
    struct slot *s;
    int k;

    for (k = 0; k < SLOTS; k++)
        if (slots[k].id == id)
            return slots[k].bm.data ? &slots[k] : NULL;
    s = &slots[next_slot];
    next_slot = (next_slot + 1) % SLOTS;
    s->id = id;
    if (wiki_picture(pack, id, &s->bm, w, h, s->buf, slot_bytes) < 0)
        s->bm.data = NULL;
    return s->bm.data ? s : NULL;
}

void wiki_fit(int font, int x, int y, unsigned color, const char *s, int w)
{
    char buf[128];
    int len = MIN((int)strlen(s), (int)sizeof(buf) - 4);

    memcpy(buf, s, len);
    buf[len] = '\0';
    while (len > 0 && ask_text_width(font, buf, strlen(buf)) > w)
    {
        while (--len > 0 && (buf[len] & 0xc0) == 0x80)
            ;               /* back to a UTF-8 character's first byte */
        strcpy(buf + len, "...");
    }
    ask_text(font, x, y, color, buf, strlen(buf));
}

/* The first row reaching below y. */
static int row_at(int y)
{
    int lo = 0, hi = nrows;
    while (lo < hi)
    {
        int mid = (lo + hi) / 2;
        if (rows[mid].y + rows[mid].h <= y)
            lo = mid + 1;
        else
            hi = mid;
    }
    return lo;
}

/* Draws the window at scroll; returns the outlined picture or -1. */
static int draw_page(void)
{
    struct screen *scr = &screens[SCREEN_MAIN];
    int i, focus = -1, k = 0;

    lcd_set_background(ASK_BG);
    lcd_clear_display();
    for (i = row_at(scroll); i < nrows && rows[i].y < scroll + LCD_HEIGHT;
         i++)
    {
        struct row *r = &rows[i];
        int sy = r->y - scroll, font = row_font(r->kind);
        const char *s = markup + r->off;

        switch (r->kind)
        {
            case R_RULE:
                lcd_set_foreground(ASK_FAINT);
                lcd_hline(MARGIN, LCD_WIDTH - MARGIN, sy + r->h / 2 - 1);
                break;
            case R_KEY:
            case R_VALUE:
                lcd_set_foreground(ASK_PANEL);
                lcd_fillrect(MARGIN - 4, sy, TEXT_W + 8, r->h);
                if (r->len)
                    ask_text(font, MARGIN + 4, sy,
                             r->kind == R_KEY ? ASK_DIM : ASK_TEXT, s, r->len);
                break;
            case R_BULLET:
                lcd_set_foreground(ASK_DIM);
                fill_round_rect(scr, MARGIN + 3,
                                sy + ask_font_height(font) / 2 - 2, 5, 5, 2);
                /* fall through */
            case R_LIST:
                ask_text(font, MARGIN + INDENT, sy, ASK_TEXT, s, r->len);
                break;
            case R_CAPTION:
                ask_text(font, (LCD_WIDTH -
                         ask_text_width(font, s, r->len)) / 2, sy, ASK_DIM,
                         s, r->len);
                break;
            case R_PIC:
            {
                struct slot *p = picture(r->off, r->len, r->h - 6);
                int w = p ? p->bm.width : r->len;
                int h = p ? p->bm.height : r->h - 6;
                int x = (LCD_WIDTH - w) / 2, y = sy + 3;
                bool whole = sy >= 0 && sy + r->h <= LCD_HEIGHT;

                if (p)
                    lcd_bitmap((fb_data *)p->bm.data, x, y, w, h);
                else
                {
                    lcd_set_foreground(ASK_PANEL);
                    lcd_fillrect(x, y, w, h);
                }
                while (k < npics && pics[k] != i)
                    k++;
                if (focus < 0 && (whole || (sy < LCD_HEIGHT / 2 &&
                                            sy + r->h > LCD_HEIGHT / 2)))
                {
                    focus = k;
                    lcd_set_foreground(ASK_ACCENT);
                    lcd_drawrect(x - 3, y - 3, w + 6, h + 6);
                    lcd_drawrect(x - 2, y - 2, w + 4, h + 4);
                }
                break;
            }
            default:
                ask_text(font, MARGIN, sy, ASK_TEXT, s, r->len);
        }
    }
    if (total_h > LCD_HEIGHT)
    {
        int bar = MAX(LCD_HEIGHT * LCD_HEIGHT / total_h, 12);
        lcd_set_foreground(ASK_FAINT);
        lcd_fillrect(LCD_WIDTH - 3, (LCD_HEIGHT - bar) * scroll /
                     (total_h - LCD_HEIGHT), 2, bar);
    }
    lcd_update();
    return focus;
}

static void scroll_to(int y)
{
    scroll = MAX(0, MIN(y, total_h - LCD_HEIGHT));
}

long wiki_button(void)
{
    while (1)
    {
        long b = button_get(true);
        if (IS_SYSEVENT(b))
        {
            if (default_event_handler(b) == SYS_USB_CONNECTED)
                return -1;
            continue;
        }
        if (!(b & BUTTON_REL))
            return b & ~BUTTON_REPEAT;
    }
}

/* ---- contents ---- */

static void draw_contents(int sel)
{
    struct screen *scr = &screens[SCREEN_MAIN];
    int lh = ask_font_height(ask_font_body), row_h = lh + 8;
    int top = ask_header("Contents", "") + 4;
    int bottom = ask_footer("Select jump   Wheel choose   Menu back");
    int fits = (bottom - top) / row_h, first, i, y;

    first = MAX(0, MIN(sel - fits / 2, nheads - fits));
    for (i = first, y = top; i < nheads && i < first + fits; i++, y += row_h)
    {
        struct row *r = &rows[heads[i]];
        int x = 2 * ASK_MARGIN + (r->kind == R_H3 ? INDENT : 0);
        if (i == sel)
        {
            lcd_set_foreground(ASK_PANEL);
            fill_round_rect(scr, ASK_MARGIN, y, LCD_WIDTH - 2 * ASK_MARGIN,
                            row_h - 2, 8);
        }
        wiki_fit(ask_font_body, x, y + 4, r->kind == R_H3 ? ASK_DIM : ASK_TEXT,
                 markup + r->off, LCD_WIDTH - x - 2 * ASK_MARGIN);
    }
    lcd_update();
}

/* Jumps to a section. Returns 0, or -1 for USB. */
static int contents(void)
{
    int sel = 0;

    if (!nheads)
        return 0;
    while (sel + 1 < nheads && rows[heads[sel + 1]].y <= scroll + 20)
        sel++;
    while (1)
    {
        long b;
        lcd_set_background(ASK_BG);
        lcd_clear_display();
        draw_contents(sel);
        if ((b = wiki_button()) < 0)
            return -1;
        if (b == BUTTON_SCROLL_FWD)
            sel = MIN(sel + 1, nheads - 1);
        else if (b == BUTTON_SCROLL_BACK)
            sel = MAX(sel - 1, 0);
        else if (b == BUTTON_SELECT || b == BUTTON_RIGHT)
        {
            keyclick_click(true, b);
            scroll_to(rows[heads[sel]].y - 12);
            return 0;
        }
        else if (b == BUTTON_MENU || b == BUTTON_LEFT || b == BUTTON_PLAY)
        {
            keyclick_click(true, b);
            return 0;
        }
    }
}

/* ---- the viewer ---- */

static void draw_viewer(int k, struct bitmap *bm, bool ok, bool caption)
{
    struct screen *scr = &screens[SCREEN_MAIN];
    static short starts[8], lens[8];
    char count[16];
    int sh = ask_font_height(ask_font_small), cw;

    lcd_set_background(LCD_BLACK);
    lcd_clear_display();
    if (ok)
        lcd_bitmap((fb_data *)bm->data, (LCD_WIDTH - bm->width) / 2,
                   (LCD_HEIGHT - bm->height) / 2, bm->width, bm->height);
    else
        ask_text(ask_font_body, MARGIN, LCD_HEIGHT / 2 - 10, ASK_DIM,
                 "This picture could not be shown", 31);
    if (caption && pic_cap[k] >= 0)
    {
        const char *cap = markup + pic_cap[k];
        int n = ask_wrap(ask_font_small, cap, LCD_WIDTH - 2 * MARGIN,
                         starts, lens, 8), i, y;
        n = MIN(n, 3);
        y = LCD_HEIGHT - n * (sh + 2) - 10;
        lcd_set_foreground(ASK_PANEL);
        lcd_fillrect(0, y - 6, LCD_WIDTH, LCD_HEIGHT - y + 6);
        for (i = 0; i < n; i++, y += sh + 2)
            ask_text(ask_font_small, MARGIN, y, ASK_TEXT, cap + starts[i],
                     lens[i]);
    }
    if (npics > 1)
    {
        snprintf(count, sizeof(count), "%d / %d", k + 1, npics);
        cw = ask_text_width(ask_font_small, count, strlen(count));
        lcd_set_foreground(ASK_PANEL);
        fill_round_rect(scr, LCD_WIDTH - cw - 16, 6, cw + 10, sh + 6, 6);
        ask_text(ask_font_small, LCD_WIDTH - cw - 11, 9, ASK_DIM, count,
                 strlen(count));
    }
    lcd_update();
}

/* Shows picture k and its neighbours. Returns 0, or -1 for USB. */
static int viewer(int k)
{
    struct bitmap bm;
    bool caption = true, ok = false;
    int shown = -1;

    while (1)
    {
        long b;
        if (shown != k)
        {
            ok = wiki_picture(pack, rows[pics[k]].off, &bm, LCD_WIDTH,
                              LCD_HEIGHT, view_buf, view_bytes) >= 0;
            shown = k;
        }
        draw_viewer(k, &bm, ok, caption);
        if ((b = wiki_button()) < 0)
            return -1;
        if (b == BUTTON_SCROLL_FWD && npics > 1)
            k = (k + 1) % npics;
        else if (b == BUTTON_SCROLL_BACK && npics > 1)
            k = (k + npics - 1) % npics;
        else if (b == BUTTON_SELECT)
            caption = !caption;
        else if (b == BUTTON_MENU || b == BUTTON_LEFT)
        {
            keyclick_click(true, b);
            /* back in the article with this picture in view */
            scroll_to(rows[pics[k]].y - (LCD_HEIGHT - rows[pics[k]].h) / 2);
            return 0;
        }
    }
}

/* ---- the loop ---- */

int wiki_read(const struct wiki_hit *hit)
{
    int lh = ask_font_height(ask_font_body) + 3, k;

    lcd_set_background(ASK_BG);
    lcd_clear_display();
    ask_text(ask_font_body, MARGIN, LCD_HEIGHT / 2 - 10, ASK_DIM,
             "Opening...", 10);
    lcd_update();
    pack = hit->pack;
    if (wiki_article(hit->pack, hit->id, markup, MARKUP_CAP, work) <= 0)
    {
        splash(HZ * 2, "This article could not be read");
        return 0;
    }
    for (k = 0; k < SLOTS; k++)
        slots[k].id = -1;
    layout();
    scroll = 0;
    while (1)
    {
        int focus = draw_page();
        long b = wiki_button();

        if (b < 0)
            return -1;
        switch (b)
        {
            case BUTTON_SCROLL_FWD:
                scroll_to(scroll + lh);
                break;
            case BUTTON_SCROLL_BACK:
                scroll_to(scroll - lh);
                break;
            case BUTTON_RIGHT:
                scroll_to(scroll + LCD_HEIGHT - 2 * lh);
                break;
            case BUTTON_LEFT:
                scroll_to(scroll - (LCD_HEIGHT - 2 * lh));
                break;
            case BUTTON_SELECT:
                if (focus >= 0)
                {
                    keyclick_click(true, b);
                    if (viewer(focus) < 0)
                        return -1;
                }
                break;
            case BUTTON_PLAY:
                keyclick_click(true, b);
                if (contents() < 0)
                    return -1;
                break;
            case BUTTON_MENU:
                keyclick_click(true, b);
                return 0;
        }
    }
}

#ifdef SIMULATOR
/* Test hooks for wiki.c's ROCKBOX_WIKI run. */
void wiki_read_test(const struct wiki_hit *hit, void (*shot)(const char *))
{
    int focus;
    pack = hit->pack;
    if (wiki_article(hit->pack, hit->id, markup, MARKUP_CAP, work) <= 0)
        return;
    for (focus = 0; focus < SLOTS; focus++)
        slots[focus].id = -1;
    layout();
    scroll = 0;
    draw_page();
    shot("wiki_3_article.bmp");
    scroll_to(npics > 1 ? rows[pics[1]].y - 40 : LCD_HEIGHT * 3);
    focus = draw_page();
    shot("wiki_4_scrolled.bmp");
    lcd_set_background(ASK_BG);
    lcd_clear_display();
    draw_contents(1);
    shot("wiki_5_contents.bmp");
    if (npics)
    {
        struct bitmap bm;
        bool ok = wiki_picture(pack, rows[pics[0]].off, &bm, LCD_WIDTH,
                               LCD_HEIGHT, view_buf, view_bytes) >= 0;
        draw_viewer(0, &bm, ok, true);
        shot("wiki_6_picture.bmp");
    }
    (void)focus;
}
#endif
