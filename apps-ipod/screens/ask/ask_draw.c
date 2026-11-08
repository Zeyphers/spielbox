/***************************************************************************
 * Ask AI drawing helpers; see ask_draw.h.
 ***************************************************************************/
#include <string.h>
#include <stdio.h>
#include "config.h"
#include "system.h"
#include "lcd.h"
#include "font.h"
#include "rbpaths.h"
#include "power.h"
#include "powermgmt.h"
#include "draw/screen_access.h"
#include "draw/round_rect.h"
#include "screens/ask/ask_draw.h"

int ask_font_body = FONT_UI, ask_font_big = FONT_UI, ask_font_small = FONT_UI;

static int load_or_ui(const char *name)
{
    char path[MAX_PATH];
    int id;

    snprintf(path, sizeof(path), FONT_DIR "/%s", name);
    id = font_load(path);
    return id >= 0 ? id : FONT_UI;
}

void ask_fonts_load(void)
{
    ask_font_body = FONT_UI;
    ask_font_big = load_or_ui("26-noto-sans-medium.fnt");
    ask_font_small = load_or_ui("12-noto-sans.fnt");
}

void ask_fonts_unload(void)
{
    if (ask_font_big != FONT_UI)
        font_unload(ask_font_big);
    if (ask_font_small != FONT_UI)
        font_unload(ask_font_small);
    ask_font_big = ask_font_small = FONT_UI;
}

int ask_font_height(int font)
{
    return font_get(font)->height;
}

int ask_text_width(int font, const char *s, int len)
{
    char buf[128];
    int w = 0;

    len = MIN(len, (int)sizeof(buf) - 1);
    memcpy(buf, s, len);
    buf[len] = '\0';
    font_getstringsize(buf, &w, NULL, font);
    return w;
}

int ask_wrap(int font, const char *text, int w, short *starts, short *lens,
             int max)
{
    int n = 0, i = 0, len = strlen(text);

    while (i <= len && n < max)
    {
        int end = i, fit = i;

        /* grow a word at a time while the line still fits */
        while (end < len && text[end] != '\n')
        {
            int next = end;
            while (next < len && text[next] == ' ')
                next++;
            while (next < len && text[next] != ' ' && text[next] != '\n')
                next++;
            if (ask_text_width(font, text + i, next - i) > w)
                break;
            end = fit = next;
        }
        if (fit == i && end < len && text[end] != '\n')
        {
            /* one word wider than the line: break it by characters */
            fit = i + 1;
            while (fit < len && ask_text_width(font, text + i, fit + 1 - i) <= w)
                fit++;
        }
        starts[n] = i;
        lens[n++] = fit - i;
        i = fit;
        while (i < len && text[i] == ' ')
            i++;
        if (i < len && text[i] == '\n')
            i++;
        else if (i >= len)
            break;
    }
    return n;
}

void ask_text(int font, int x, int y, unsigned color, const char *s, int len)
{
    char buf[128];

    len = MIN(len, (int)sizeof(buf) - 1);
    memcpy(buf, s, len);
    buf[len] = '\0';
    lcd_setfont(font);
    lcd_set_foreground(color);
    lcd_set_drawmode(DRMODE_FG);
    lcd_putsxy(x, y, buf);
    lcd_set_drawmode(DRMODE_SOLID);
}

/* A battery outline filled to the charge, the percentage to its left;
 * returns the x where it starts. */
static int battery(int right, int h)
{
    int pct = battery_level(), bw = 22, bh = 11;
    int x = right - bw - 2, y = (h - bh) / 2, sh = ask_font_height(ask_font_small);
    char text[16];

    if (pct < 0)
        pct = 0;
    lcd_set_foreground(ASK_DIM);
    lcd_drawrect(x, y, bw, bh);
    lcd_fillrect(x + bw, y + 3, 2, bh - 6);
    lcd_set_foreground(charging_state() ? ASK_ACCENT :
                       pct <= 15 ? LCD_RGBPACK(0xef, 0x44, 0x44) : ASK_TEXT);
    lcd_fillrect(x + 2, y + 2, (bw - 4) * MIN(pct, 100) / 100, bh - 4);
    snprintf(text, sizeof(text), "%d%%", pct);
    x -= ask_text_width(ask_font_small, text, strlen(text)) + 4;
    ask_text(ask_font_small, x, (h - sh) / 2, ASK_DIM, text, strlen(text));
    return x;
}

int ask_header(const char *title, const char *status)
{
    int h = ask_font_height(ask_font_body) + 10;
    int right;

    lcd_set_foreground(ASK_PANEL);
    lcd_fillrect(0, 0, LCD_WIDTH, h);
    ask_text(ask_font_body, ASK_MARGIN, 5, ASK_TEXT, title, strlen(title));
    right = battery(LCD_WIDTH - ASK_MARGIN, h) - 10;
    if (status && *status)
    {
        int sw = ask_text_width(ask_font_small, status, strlen(status));
        ask_text(ask_font_small, right - sw,
                 (h - ask_font_height(ask_font_small)) / 2, ASK_DIM,
                 status, strlen(status));
    }
    return h;
}

int ask_footer(const char *hints)
{
    int h = ask_font_height(ask_font_small) + 6;
    int y = LCD_HEIGHT - h;

    lcd_set_foreground(ASK_PANEL);
    lcd_fillrect(0, y, LCD_WIDTH, h);
    ask_text(ask_font_small, ASK_MARGIN, y + 3, ASK_DIM, hints,
             strlen(hints));
    return y;
}
