/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * What is drawn over the world: the crosshair, the hotbar, hearts, hunger
 * and breath, the item in hand, and one line of news.
 *
 * Text that has to be large or crisp at any size uses a built-in 5x7
 * face scaled by whole pixels; everything else is the system font.
 ****************************************************************************/

#include <stdio.h>
#include <string.h>
#include "string-extra.h"
#include "config.h"
#include "lcd.h"
#include "font.h"
#include "kernel.h"
#include "games/craft/craft_game.h"
#include "games/craft/craft_world.h"
#include "games/craft/craft_block.h"

#define SLOT        22
#define BAR_X       ((LCD_WIDTH - SLOT * HOTBAR) / 2)
#define BAR_Y       (LCD_HEIGHT - SLOT - 2)

/* 5x7, rows top first, bit 4 the left column. */
static const uint8_t glyphs[][7] =
{
    {0x0e,0x11,0x11,0x1f,0x11,0x11,0x11}, {0x1e,0x11,0x11,0x1e,0x11,0x11,0x1e},
    {0x0e,0x11,0x10,0x10,0x10,0x11,0x0e}, {0x1e,0x11,0x11,0x11,0x11,0x11,0x1e},
    {0x1f,0x10,0x10,0x1e,0x10,0x10,0x1f}, {0x1f,0x10,0x10,0x1e,0x10,0x10,0x10},
    {0x0e,0x11,0x10,0x17,0x11,0x11,0x0f}, {0x11,0x11,0x11,0x1f,0x11,0x11,0x11},
    {0x0e,0x04,0x04,0x04,0x04,0x04,0x0e}, {0x07,0x02,0x02,0x02,0x02,0x12,0x0c},
    {0x11,0x12,0x14,0x18,0x14,0x12,0x11}, {0x10,0x10,0x10,0x10,0x10,0x10,0x1f},
    {0x11,0x1b,0x15,0x15,0x11,0x11,0x11}, {0x11,0x11,0x19,0x15,0x13,0x11,0x11},
    {0x0e,0x11,0x11,0x11,0x11,0x11,0x0e}, {0x1e,0x11,0x11,0x1e,0x10,0x10,0x10},
    {0x0e,0x11,0x11,0x11,0x15,0x12,0x0d}, {0x1e,0x11,0x11,0x1e,0x14,0x12,0x11},
    {0x0f,0x10,0x10,0x0e,0x01,0x01,0x1e}, {0x1f,0x04,0x04,0x04,0x04,0x04,0x04},
    {0x11,0x11,0x11,0x11,0x11,0x11,0x0e}, {0x11,0x11,0x11,0x11,0x11,0x0a,0x04},
    {0x11,0x11,0x11,0x15,0x15,0x15,0x0a}, {0x11,0x11,0x0a,0x04,0x0a,0x11,0x11},
    {0x11,0x11,0x11,0x0a,0x04,0x04,0x04}, {0x1f,0x01,0x02,0x04,0x08,0x10,0x1f},
    {0x0e,0x11,0x13,0x15,0x19,0x11,0x0e}, {0x04,0x0c,0x04,0x04,0x04,0x04,0x0e},
    {0x0e,0x11,0x01,0x02,0x04,0x08,0x1f}, {0x1f,0x02,0x04,0x02,0x01,0x11,0x0e},
    {0x02,0x06,0x0a,0x12,0x1f,0x02,0x02}, {0x1f,0x10,0x1e,0x01,0x01,0x11,0x0e},
    {0x06,0x08,0x10,0x1e,0x11,0x11,0x0e}, {0x1f,0x01,0x02,0x04,0x08,0x08,0x08},
    {0x0e,0x11,0x11,0x0e,0x11,0x11,0x0e}, {0x0e,0x11,0x11,0x0f,0x01,0x02,0x0c},
    {0x04,0x04,0x04,0x04,0x04,0x00,0x04},
};

static const uint8_t *glyph(char ch)
{
    if (ch >= 'a' && ch <= 'z')
        ch -= 'a' - 'A';
    if (ch >= 'A' && ch <= 'Z')
        return glyphs[ch - 'A'];
    if (ch >= '0' && ch <= '9')
        return glyphs[26 + ch - '0'];
    if (ch == '!')
        return glyphs[36];
    return NULL;
}

static inline void px(int x, int y, uint16_t c)
{
    if ((unsigned)x < LCD_WIDTH && (unsigned)y < LCD_HEIGHT)
        *FBADDR(x, y) = c;
}

void hud_big_text(int x, int y, const char *s, uint16_t c, int scale)
{
    for (; *s; s++, x += 6 * scale)
    {
        const uint8_t *g = glyph(*s);
        int r, b, i, j;
        if (!g)
            continue;
        for (r = 0; r < 7; r++)
            for (b = 0; b < 5; b++)
                if (g[r] & (0x10 >> b))
                    for (j = 0; j < scale; j++)
                        for (i = 0; i < scale; i++)
                            px(x + b * scale + i, y + r * scale + j, c);
    }
}

void hud_fill(int x, int y, int w, int h, uint16_t c, int alpha)
{
    int i, j;

    for (j = y < 0 ? 0 : y; j < y + h && j < LCD_HEIGHT; j++)
    {
        fb_data *row = FBADDR(0, j);
        for (i = x < 0 ? 0 : x; i < x + w && i < LCD_WIDTH; i++)
            row[i] = alpha >= 32 ? c : cr_mix565(row[i], c, alpha);
    }
}

void hud_text(int x, int y, const char *s, uint16_t c)
{
    lcd_set_drawmode(DRMODE_FG);
    lcd_set_foreground(0);
    lcd_putsxy(x + 1, y + 1, (const unsigned char *)s);
    lcd_set_foreground(c);
    lcd_putsxy(x, y, (const unsigned char *)s);
    lcd_set_drawmode(DRMODE_SOLID);
}

void hud_text_center(int y, const char *s, uint16_t c)
{
    int w, h;
    lcd_getstringsize((const unsigned char *)s, &w, &h);
    hud_text((LCD_WIDTH - w) / 2, y, s, c);
}

void hud_icon(int x, int y, int id, int scale)
{
    const uint16_t *img;
    int i, j, a, b;

    if (id <= 0 || id >= 128)
        return;
    img = cart->icon[id];
    for (j = 0; j < TEX_SIZE; j++)
        for (i = 0; i < TEX_SIZE; i++)
        {
            uint16_t c = img[j * TEX_SIZE + i];
            if (c == TEX_CLEAR)
                continue;
            for (b = 0; b < scale; b++)
                for (a = 0; a < scale; a++)
                    px(x + i * scale + a, y + j * scale + b, c);
        }
}

static void number(int x, int y, int n)
{
    char buf[8];
    int len;

    snprintf(buf, sizeof(buf), "%d", n);
    len = strlen(buf);
    x -= len * 6;
    hud_big_text(x + 1, y + 1, buf, 0, 1);
    hud_big_text(x, y, buf, 0xffff, 1);
}

/* A heart or a drumstick, 7 wide: full, half or an empty outline. */
static void pip(int x, int y, int fill, bool heart)
{
    static const char *const heart_art[6] = {
        ".##.##.", "#######", "#######", ".#####.", "..###..", "...#..." };
    static const char *const food_art[6] = {
        "...###.", "..#####", "..#####", ".####..", "##.....", "#......" };
    const char *const *art = heart ? heart_art : food_art;
    uint16_t full = heart ? cr_rgb(220, 20, 30) : cr_rgb(185, 120, 60);
    uint16_t empty = cr_rgb(40, 20, 20);
    int r, c;

    for (r = 0; r < 6; r++)
        for (c = 0; c < 7; c++)
        {
            if (art[r][c] != '#')
                continue;
            if (fill == 2 || (fill == 1 && c < 4))
                px(x + c, y + r, full);
            else
                px(x + c, y + r, empty);
        }
}

static void bubble(int x, int y)
{
    static const char *const art[6] = {
        "..##..", ".#..#.", "#...##", "#....#", ".#..#.", "..##.." };
    int r, c;
    for (r = 0; r < 6; r++)
        for (c = 0; c < 6; c++)
            if (art[r][c] == '#')
                px(x + c, y + r, cr_rgb(200, 220, 255));
}

static void crosshair(int cx, int cy)
{
    int i;
    for (i = -5; i <= 5; i++)
    {
        fb_data *p;
        if (i == 0)
            continue;
        p = FBADDR(cx + i, cy);
        *p = ~*p;
        p = FBADDR(cx, cy + i);
        *p = ~*p;
    }
}

static void hotbar(void)
{
    int i;

    hud_fill(BAR_X - 1, BAR_Y - 1, SLOT * HOTBAR + 2, SLOT + 2, 0, 18);
    for (i = 0; i < HOTBAR; i++)
    {
        const struct cr_slot *s = &cg.pl.inv[i];
        int x = BAR_X + i * SLOT, y = BAR_Y;
        uint16_t edge = i == cg.pl.sel ? 0xffff : cr_rgb(120, 120, 120);
        int k;

        for (k = 0; k < SLOT; k++)
        {
            px(x + k, y, edge);
            px(x + k, y + SLOT - 1, edge);
            px(x, y + k, edge);
            px(x + SLOT - 1, y + k, edge);
            if (i == cg.pl.sel)
            {
                px(x + k, y + 1, edge);
                px(x + 1, y + k, edge);
                px(x + k, y + SLOT - 2, edge);
                px(x + SLOT - 2, y + k, edge);
            }
        }
        if (!s->count)
            continue;
        hud_icon(x + 3, y + 3, s->id, 1);
        if (cr_is_tool(s->id) && s->wear)
        {
            int left = cr_tool_uses(s->id) - s->wear;
            int w = left * 14 / cr_tool_uses(s->id);
            hud_fill(x + 4, y + SLOT - 5, 14, 2, 0, 32);
            hud_fill(x + 4, y + SLOT - 5, w, 1,
                     cr_rgb(255 - w * 18, w * 18, 0), 32);
        }
        else if (s->count > 1 && !cg.creative)
            number(x + SLOT - 2, y + SLOT - 9, s->count);
    }
}

static void status(void)
{
    int i, y = BAR_Y - 9;

    for (i = 0; i < 10; i++)
    {
        int h = cg.pl.health - i * 2, f = cg.pl.food - (9 - i) * 2;
        pip(BAR_X + i * 8, y, h >= 2 ? 2 : h == 1 ? 1 : 0, true);
        pip(BAR_X + SLOT * HOTBAR - 8 - (9 - i) * 8, y,
            f >= 2 ? 2 : f == 1 ? 1 : 0, false);
    }
    if (cg.pl.air < PL_AIR)
    {
        int n = (cg.pl.air + PL_AIR / 20) * 10 / PL_AIR;
        for (i = 0; i < n; i++)
            bubble(BAR_X + SLOT * HOTBAR - 7 - i * 8, y - 8);
    }
}

static void held_item(void)
{
    const struct cr_slot *s = &cg.pl.inv[cg.pl.sel];
    int bob;

    if (!s->count)
        return;
    bob = FIX2INT(cr_sin(cg.bob) * 3);
    hud_icon(LCD_WIDTH - 58, BAR_Y - 62 + iabs(bob), s->id, 3);
}

void hud_toast(const char *msg)
{
    strlcpy(cg.toast, msg, sizeof(cg.toast));
    cg.toast_until = current_tick + HZ * 2;
}

void hud_draw(const struct cr_view *v)
{
    char buf[48];

    crosshair(LCD_WIDTH / 2, LCD_HEIGHT / 2);
    held_item();
    hotbar();
    if (!cg.creative)
        status();

    lcd_setfont(FONT_SYSFIXED);

    /* How the wheel and Menu are set, so the player can see what a turn of
     * the wheel will do before doing it. */
    {
        int x = 4;
        if (cg.tilt)
        {
            hud_text(x, 4, "LOOK UP/DOWN", cr_rgb(255, 230, 120));
            x += 80;
        }
        if (cg.autowalk)
            hud_text(x, 4, "WALKING", cr_rgb(150, 255, 150));
        else if (cg.pl.flying)
            hud_text(x, 4, "FLYING", cr_rgb(150, 220, 255));
    }

    if (crs.fps)
    {
        snprintf(buf, sizeof(buf), "%d fps", cg.fps);
        hud_text(LCD_WIDTH - 90, 4, buf, 0xffff);
        snprintf(buf, sizeof(buf), "%d %d %d", FIX2INT(cg.pl.body.x),
                 FIX2INT(cg.pl.body.y), FIX2INT(cg.pl.body.z));
        hud_text(LCD_WIDTH - 90, 14, buf, 0xffff);
    }

    if (TIME_BEFORE(current_tick, cg.toast_until) && cg.toast[0])
    {
        int w, h, y = cg.creative ? BAR_Y - 16 : BAR_Y - 34;
        lcd_getstringsize((unsigned char *)cg.toast, &w, &h);
        hud_fill((LCD_WIDTH - w) / 2 - 4, y - 2, w + 8, h + 4, 0, 16);
        hud_text_center(y, cg.toast, 0xffff);
    }
    (void)v;
}
