/***************************************************************************
 * Wikipedia: an offline encyclopedia read from the wiki packs in
 * /.rockbox/wiki (wiki_pack.h), searched by title on the wheel keyboard.
 *
 * The search screen matches titles as they are typed and lists the first
 * few under the reel, with "Random article" while nothing is typed:
 *
 *   wheel  turn the reel     SELECT  add      >>  space      << delete
 *   PLAY   go to the list (wheel choose, SELECT open, MENU back to typing)
 *   MENU   leave
 *
 * Reading is wiki_read.c. Everything shares one buffer of about 1.3 MB,
 * which playback makes room for, so music keeps playing.
 ***************************************************************************/
#include <string.h>
#include <stdio.h>
#include "string-extra.h"
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "lcd.h"
#include "font.h"
#include "button.h"
#include "core_alloc.h"
#include "settings/settings.h"
#include "system/activity.h"
#include "draw/viewport.h"
#include "draw/screen_access.h"
#include "draw/round_rect.h"
#include "audio/sound_feedback.h"
#include "widgets/splash.h"
#include "root_menu.h"
#include "screens/ask/ask_draw.h"
#include "screens/ask/ask_keys.h"
#include "screens/wiki/wiki.h"
#include "screens/wiki/wiki_pack.h"
#include "screens/wiki/wiki_read.h"
#ifdef SIMULATOR
#include <stdlib.h>
#include "games/games_menu.h"
void wiki_read_test(const struct wiki_hit *hit, void (*shot)(const char *));
#endif

#define QUERY_MAX   60
#define SHOWN       4

static char query[QUERY_MAX + 1];
static int qlen;
static struct wiki_hit hits[SHOWN];
static int nhits;

static void draw_search(int sel)
{
    struct screen *s = &screens[SCREEN_MAIN];
    int lh = ask_font_height(ask_font_body), row_h = lh + 7;
    int top, box_h = lh + 12, y, cx, i, n;
    bool typing = sel < 0;

    lcd_set_background(ASK_BG);
    lcd_clear_display();
    top = ask_header("Wikipedia", "") + 6;

    /* the query, its newest end in view, with a cursor while typing */
    lcd_set_foreground(ASK_PANEL);
    fill_round_rect(s, ASK_MARGIN, top, LCD_WIDTH - 2 * ASK_MARGIN, box_h, 8);
    if (qlen)
    {
        const char *q = query;
        int room = LCD_WIDTH - 4 * ASK_MARGIN - 4;
        while (ask_text_width(ask_font_body, q, strlen(q)) > room)
            q++;
        ask_text(ask_font_body, 2 * ASK_MARGIN, top + 6, ASK_TEXT, q,
                 strlen(q));
        cx = 2 * ASK_MARGIN + ask_text_width(ask_font_body, q, strlen(q)) + 1;
        if (query[qlen - 1] == ' ')
            cx += ask_text_width(ask_font_body, " ", 1);
    }
    else
    {
        ask_text(ask_font_body, 2 * ASK_MARGIN, top + 6, ASK_FAINT,
                 "Search titles", 13);
        cx = 2 * ASK_MARGIN;
    }
    if (typing)
    {
        lcd_set_foreground(ASK_ACCENT);
        lcd_fillrect(cx, top + 8, 2, lh - 4);
    }
    y = top + box_h + 8;
    ask_reel_draw(y, false);
    y += ask_reel_height() + 8;

    n = qlen ? nhits : 1;
    for (i = 0; i < n && i < SHOWN; i++, y += row_h)
    {
        const char *title = qlen ? hits[i].title : "Random article";
        int x = 2 * ASK_MARGIN, w;

        if (i == sel)
        {
            lcd_set_foreground(ASK_PANEL);
            fill_round_rect(s, ASK_MARGIN, y, LCD_WIDTH - 2 * ASK_MARGIN,
                            row_h - 2, 8);
        }
        w = MIN(ask_text_width(ask_font_body, title, strlen(title)),
                LCD_WIDTH - x - 2 * ASK_MARGIN);
        wiki_fit(ask_font_body, x, y + 3, qlen ? ASK_TEXT : ASK_ACCENT, title,
                 LCD_WIDTH - x - 2 * ASK_MARGIN);
        if (qlen && hits[i].target[0] && x + w + 40 < LCD_WIDTH)
        {
            /* a redirect: where it leads, if there is room */
            char to[WIKI_TITLE + 8];
            snprintf(to, sizeof(to), "> %s", hits[i].target);
            wiki_fit(ask_font_small, x + w + 8,
                     y + 3 + lh - ask_font_height(ask_font_small) - 2,
                     ASK_DIM, to, LCD_WIDTH - x - w - 8 - 2 * ASK_MARGIN);
        }
    }
    if (qlen && !nhits)
        ask_text(ask_font_body, 2 * ASK_MARGIN, y + 3, ASK_FAINT,
                 "No titles start like that", 25);

    ask_footer(typing ? "Select add   >> space   << delete   Play list"
                      : "Select open   Wheel choose   Menu type");
    lcd_update();
}

/* Opens result sel, or a random article when nothing is typed. */
static int open_result(int sel)
{
    struct wiki_hit h;

    if (qlen)
        h = hits[sel];
    else if (!wiki_random(&h))
        return 0;
    return wiki_read(&h);
}

/* Returns 0 when left, -1 for USB. */
static int search(void)
{
    int sel = -1;       /* -1 while typing, else the result chosen */

    while (1)
    {
        long b;
        int rows = qlen ? nhits : 1;

        draw_search(sel);
        if ((b = wiki_button()) < 0)
            return -1;
        if (sel < 0)
        {
            keyclick_click(true, b);
            switch (ask_reel_key(b, query, &qlen, sizeof(query)))
            {
                case ASK_REEL_EDITED:
                    nhits = wiki_search(query, hits, SHOWN);
                    break;
                case ASK_REEL_DONE:
                    if (rows)
                        sel = 0;
                    break;
                case ASK_REEL_CANCEL:
                    return 0;
            }
            continue;
        }
        if (b == BUTTON_SCROLL_FWD)
            sel = MIN(sel + 1, rows - 1);
        else if (b == BUTTON_SCROLL_BACK)
            sel = MAX(sel - 1, 0);
        else if (b == BUTTON_MENU || b == BUTTON_LEFT || b == BUTTON_PLAY)
        {
            keyclick_click(true, b);
            sel = -1;
        }
        else if (b == BUTTON_SELECT || b == BUTTON_RIGHT)
        {
            keyclick_click(true, b);
            if (open_result(sel) < 0)
                return -1;
        }
    }
}

static void custom_screen(bool on)
{
    static struct viewport vp;
    if (on)
    {
        viewportmanager_theme_enable(SCREEN_MAIN, false, &vp);
        lcd_set_backdrop(NULL);
    }
    else
    {
        lcd_set_drawmode(DRMODE_SOLID);
        lcd_setfont(FONT_UI);
        lcd_set_foreground(global_settings.fg_color);
        lcd_set_background(global_settings.bg_color);
        viewportmanager_theme_undo(SCREEN_MAIN, true);
    }
}

#ifdef SIMULATOR
/* ROCKBOX_WIKI=<query>: screenshots of each screen for that query. */
static void test_run(const char *q)
{
    strlcpy(query, "", sizeof(query));
    qlen = 0;
    draw_search(-1);
    test_save_screen("wiki_1_empty.bmp");
    strlcpy(query, q, sizeof(query));
    qlen = strlen(query);
    nhits = wiki_search(query, hits, SHOWN);
    draw_search(0);
    test_save_screen("wiki_2_search.bmp");
    if (nhits)
        wiki_read_test(&hits[0], test_save_screen);
}
#endif

int wiki_screen(void)
{
    size_t need;
    int handle, rc = 0;

    ask_fonts_load();
    wiki_read_fonts(true);
    if (!wiki_open())
    {
        splash(HZ * 3, "Put a wiki pack in " WIKI_DIR);
        goto done;
    }
    need = wiki_read_mem() + 16;
    if ((handle = core_alloc(need)) <= 0)
    {
        splash(HZ * 3, "Not enough memory for Wikipedia");
        goto done;
    }
    wiki_read_setup(core_get_data_pinned(handle));
    push_current_activity(ACTIVITY_PLUGIN);
    custom_screen(true);
#ifdef SIMULATOR
    if (getenv("ROCKBOX_WIKI"))
    {
        test_run(getenv("ROCKBOX_WIKI"));
        exit(0);
    }
#endif
    rc = search();
    custom_screen(false);
    pop_current_activity();
    core_put_data_pinned(core_get_data(handle));
    core_free(handle);
done:
    wiki_close();
    wiki_read_fonts(false);
    ask_fonts_unload();
    return rc < 0 ? GO_TO_ROOT : GO_TO_PREVIOUS;
}
