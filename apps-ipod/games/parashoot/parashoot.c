/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Parashoot: the iPod's Parachute, rebuilt for PodBox.
 *
 * A turret on the ground turns with the wheel and fires with Select.
 * Helicopters cross the sky and drop paratroopers; a trooper that reaches
 * the ground is one of five the turret can survive, and one that lands on
 * the turret ends it at once.
 *
 * The rules, as the firmware's game has them:
 *   - every shot costs a point, every target destroyed pays two, whatever
 *     destroyed it, so debris is the way to score;
 *   - a destroyed helicopter drops debris that kills what it falls through;
 *   - a trooper hit in the body just dies; hit in the canopy he drops and
 *     crushes the troopers under him;
 *   - 1000 points wins: no more helicopters come, the rest can be shot.
 *
 * Parts:
 *   - the aim table
 *   - the scene
 *   - the rules
 *   - drawing
 *   - the screen loop, and the simulator's screenshots
 ****************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "lcd.h"
#include "font.h"
#include "backlight.h"
#include "root_menu.h"
#include "input/action.h"
#include "system/activity.h"
#include "system/shutdown.h"
#include "draw/viewport.h"
#include "settings/settings.h"
#include "games/games_menu.h"
#include "games/parashoot/parashoot.h"

/* A turn of the wheel is three degrees: the barrel's whole arc is a shade
 * over two turns of the wheel, which is as fine as a 24-pixel barrel can
 * show. */
#define AIM_LIMIT       70
#define AIM_STEP        3

#define FPS             30
#define FRAME_TICKS     (HZ / FPS)

/* The field: a horizon line, sky above it, grass below. */
#define HORIZON         196
#define TURRET_X        (LCD_WIDTH / 2)
#define TURRET_PIVOT_Y  (HORIZON - 14)
#define BARREL_LEN      24

#define SHOT_COST       1
#define KILL_POINTS     2
#define WIN_SCORE       1000
#define MAX_LANDED      5

#define MAX_HELI        4
#define MAX_TROOP       14
#define MAX_BULLET      8
#define MAX_DEBRIS      48

/* Positions are 1/16 pixel so slow things move smoothly. */
#define SUB             16
#define PX(v)           ((v) >> 4)

#define C_SKY           LCD_RGBPACK(0x74, 0xac, 0xd2)
#define C_SKY_LOW       LCD_RGBPACK(0x9a, 0xc8, 0xe2)
#define C_HILL          LCD_RGBPACK(0x83, 0xb4, 0x5c)
#define C_GRASS         LCD_RGBPACK(0x4f, 0x8a, 0x37)
#define C_SOIL          LCD_RGBPACK(0x35, 0x59, 0x26)
#define C_TURRET        LCD_RGBPACK(0x37, 0x3f, 0x2e)
#define C_TURRET_HI     LCD_RGBPACK(0x60, 0x6c, 0x4e)
#define C_HELI          LCD_RGBPACK(0x33, 0x3b, 0x2b)
#define C_HELI_HI       LCD_RGBPACK(0x6d, 0x7a, 0x58)
#define C_CHUTE         LCD_RGBPACK(0xf4, 0xf6, 0xec)
#define C_TROOP         LCD_RGBPACK(0x93, 0x4f, 0x2c)
#define C_FLASH         LCD_RGBPACK(0xf7, 0xc4, 0x3c)
#define C_RED           LCD_RGBPACK(0xb5, 0x35, 0x2b)
#define C_HUD           LCD_RGBPACK(0x1c, 0x2a, 0x1e)
#define C_WHITE         LCD_WHITE
#define C_SHADE         LCD_RGBPACK(0x10, 0x1c, 0x14)

/* ---- the aim table -----------------------------------------------------
 * The barrel's end, one entry per degree from -70 to +70, both lengths
 * taken from a 24-pixel barrel. The table keeps sin and cos out of a
 * firmware that links no libm. */

static const signed char aim_dx[AIM_LIMIT * 2 + 1] = {
    -23, -22, -22, -22, -22, -22, -22, -21, -21, -21, -21, -21, -20, -20,
    -20, -20, -19, -19, -19, -19, -18, -18, -18, -18, -17, -17, -17, -16,
    -16, -16, -15, -15, -15, -14, -14, -14, -13, -13, -13, -12, -12, -12,
    -11, -11, -11, -10, -10, -9, -9, -9, -8, -8, -7, -7, -7, -6, -6, -5,
    -5, -5, -4, -4, -3, -3, -3, -2, -2, -1, -1, 0, 0, 0, 1, 1, 2, 2, 3,
    3, 3, 4, 4, 5, 5, 5, 6, 6, 7, 7, 7, 8, 8, 9, 9, 9, 10, 10, 11, 11,
    11, 12, 12, 12, 13, 13, 13, 14, 14, 14, 15, 15, 15, 16, 16, 16, 17,
    17, 17, 18, 18, 18, 18, 19, 19, 19, 19, 20, 20, 20, 20, 21, 21, 21,
    21, 21, 22, 22, 22, 22, 22, 22, 23
};

static const signed char aim_dy[AIM_LIMIT * 2 + 1] = {
    8, 9, 9, 9, 10, 10, 11, 11, 11, 12, 12, 12, 13, 13, 13, 14, 14, 14,
    15, 15, 15, 16, 16, 16, 17, 17, 17, 18, 18, 18, 18, 19, 19, 19, 19,
    20, 20, 20, 20, 21, 21, 21, 21, 21, 22, 22, 22, 22, 22, 22, 23, 23,
    23, 23, 23, 23, 23, 23, 23, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24,
    24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 24, 23, 23, 23, 23,
    23, 23, 23, 23, 23, 22, 22, 22, 22, 22, 22, 21, 21, 21, 21, 21, 20,
    20, 20, 20, 19, 19, 19, 19, 18, 18, 18, 18, 17, 17, 17, 16, 16, 16,
    15, 15, 15, 14, 14, 14, 13, 13, 13, 12, 12, 12, 11, 11, 11, 10, 10,
    9, 9, 9, 8
};

/* ---- the scene --------------------------------------------------------- */

enum pstate {
    ST_INTRO,
    ST_PLAY,
    ST_OVER,
    ST_WON
};

struct heli {
    int x;                      /* centre of the cabin, 1/16 pixel */
    int y;                      /* top of the cabin, pixels */
    int vx;
    int drop;                   /* frames until the next trooper */
    signed char dir;            /* +1 flies right, -1 left */
    bool alive;
};

struct trooper {
    int x;
    int y;                      /* top of the canopy, 1/16 pixel */
    int vy;
    int drift;
    bool chute;                 /* canopy still on */
    bool falling;               /* canopy shot: falling on those below */
    bool landed;
    bool alive;
};

struct bullet {
    int x, y, vx, vy;
    bool alive;
};

struct debris {
    int x, y, vx, vy;
    bool alive;
};

static enum pstate state;
static int score;
static int landed;
static int aim;
static bool won;                /* 1000 reached: no more helicopters */
static int kills;
static int frame;
static int spawn_timer;
static int over_timer;
static int flash_timer;
static int muzzle_timer;
static bool turret_hit;
static bool usb_out;
static unsigned int seed;

static struct heli helis[MAX_HELI];
static struct trooper troops[MAX_TROOP];
static struct bullet shots[MAX_BULLET];
static struct debris bits[MAX_DEBRIS];

static int rnd(int n)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return n > 0 ? (int)(seed % (unsigned)n) : 0;
}

static void score_add(int points)
{
    score += points;
    if (score > WIN_SCORE)
        score = WIN_SCORE;
    if (score >= WIN_SCORE)
        won = true;
}

/* ---- the rules ---------------------------------------------------------
 * Everything below moves the scene one frame. */

static void spawn_heli(int x, int y, int dir)
{
    struct heli *h = NULL;

    for (int i = 0; i < MAX_HELI; i++)
    {
        if (!helis[i].alive)
        {
            h = &helis[i];
            break;
        }
    }
    if (!h)
        return;
    h->x = x * SUB;
    h->y = y;
    h->vx = dir * (11 + rnd(4)) * SUB / 10;
    h->drop = 60 + rnd(50);
    h->dir = dir;
    h->alive = true;
}

static void spawn_trooper(int x, int y)
{
    struct trooper *t = NULL;

    for (int i = 0; i < MAX_TROOP; i++)
    {
        if (!troops[i].alive)
        {
            t = &troops[i];
            break;
        }
    }
    if (!t)
        return;
    t->x = x * SUB;
    t->y = y * SUB;
    t->vy = (5 + rnd(3)) * SUB / 10;
    t->drift = (int)rnd(3) - 1;
    t->chute = true;
    t->falling = false;
    t->landed = false;
    t->alive = true;
}

static void burst(int x, int y, int count)
{
    for (int n = 0; n < count; n++)
    {
        for (int i = 0; i < MAX_DEBRIS; i++)
        {
            if (bits[i].alive)
                continue;
            bits[i].x = x + (rnd(9) - 4) * SUB;
            bits[i].y = y + (rnd(7) - 3) * SUB;
            bits[i].vx = (rnd(9) - 4) * SUB / 4;
            bits[i].vy = (rnd(5) - 1) * SUB / 4;
            bits[i].alive = true;
            break;
        }
    }
}

static void kill_heli(struct heli *h)
{
    if (!h->alive)
        return;
    h->alive = false;
    kills++;
    score_add(KILL_POINTS);
    burst(h->x, h->y * SUB, 7);
}

static void kill_trooper(struct trooper *t)
{
    if (!t->alive)
        return;
    t->alive = false;
    kills++;
    score_add(KILL_POINTS);
}

static void end_game(bool hit)
{
    if (state != ST_PLAY)
        return;
    state = ST_OVER;
    turret_hit = hit;
    over_timer = 0;
    flash_timer = 0;
    /* The wreck that finishes the turret: debris from the sky, as a
     * destroyed helicopter's is. */
    burst(TURRET_X, 6, 10);
}

static void fire(void)
{
    int i = aim + AIM_LIMIT;
    int mx = TURRET_X + aim_dx[i];
    int my = TURRET_PIVOT_Y - aim_dy[i];

    for (int n = 0; n < MAX_BULLET; n++)
    {
        struct bullet *b = &shots[n];

        if (b->alive)
            continue;
        b->x = mx * SUB;
        b->y = my * SUB;
        b->vx = aim_dx[i] * (12 * SUB) / BARREL_LEN;
        b->vy = -aim_dy[i] * (12 * SUB) / BARREL_LEN;
        b->alive = true;
        score_add(-SHOT_COST);
        muzzle_timer = 3;
        return;
    }
}

static bool near(int ax, int ay, int bx, int by, int w, int h)
{
    return ax >= bx - w && ax <= bx + w && ay >= by - h && ay <= by + h;
}

static void move_bullets(void)
{
    for (int i = 0; i < MAX_BULLET; i++)
    {
        struct bullet *b = &shots[i];
        bool spent = false;

        if (!b->alive)
            continue;
        b->x += b->vx;
        b->y += b->vy;
        if (b->y < -8 * SUB || b->x < -8 * SUB || b->x > (LCD_WIDTH + 8) * SUB)
        {
            b->alive = false;
            continue;
        }
        for (int h = 0; h < MAX_HELI && !spent; h++)
        {
            struct heli *hl = &helis[h];

            if (hl->alive && near(PX(b->x), PX(b->y), hl->x / SUB,
                                  hl->y + 4, 12, 7))
            {
                kill_heli(hl);
                spent = true;
            }
        }
        for (int t = 0; t < MAX_TROOP && !spent; t++)
        {
            struct trooper *tr = &troops[t];
            int tx, ty;

            if (!tr->alive)
                continue;
            tx = PX(tr->x);
            ty = PX(tr->y);
            if (tr->chute && near(PX(b->x), PX(b->y), tx, ty + 4, 9, 5))
            {
                /* The canopy: the trooper drops on whatever is below. */
                tr->chute = false;
                tr->falling = true;
                tr->vy = 5 * SUB;
                kills++;
                score_add(KILL_POINTS);
                spent = true;
            }
            else if (near(PX(b->x), PX(b->y), tx, ty + 16, 3, 4))
            {
                kill_trooper(tr);
                spent = true;
            }
        }
        if (spent)
            b->alive = false;
    }
}

static void move_helicopters(void)
{
    for (int i = 0; i < MAX_HELI; i++)
    {
        struct heli *h = &helis[i];

        if (!h->alive)
            continue;
        h->x += h->vx;
        if (h->dir > 0 ? h->x > (LCD_WIDTH + 24) * SUB : h->x < -24 * SUB)
        {
            h->alive = false;
            continue;
        }
        if (--h->drop <= 0)
        {
            spawn_trooper(h->x / SUB + (int)rnd(9) - 4, h->y + 11);
            h->drop = 70 + rnd(60) - kills / 6;
            if (h->drop < 34)
                h->drop = 34;
        }
    }
    if (state != ST_PLAY || won)
        return;
    if (--spawn_timer > 0)
        return;
    spawn_heli(rnd(2) ? LCD_WIDTH + 16 : -16, 34 + rnd(3) * 12,
               rnd(2) ? -1 : 1);
    spawn_timer = 96 - kills / 4;
    if (spawn_timer < 38)
        spawn_timer = 38;
}

static void land(struct trooper *t)
{
    t->y = (HORIZON - 14) * SUB;
    t->landed = true;
    t->chute = false;
    landed++;
    if (abs(PX(t->x) - TURRET_X) < 20)
    {
        end_game(true);
        return;
    }
    if (landed >= MAX_LANDED)
        end_game(false);
}

static void move_troopers(void)
{
    for (int i = 0; i < MAX_TROOP; i++)
    {
        struct trooper *t = &troops[i];
        int x, y;

        if (!t->alive)
            continue;
        if (t->landed)
        {
            /* Landed troopers walk on the turret; reaching it ends the
             * game the way landing on it does. */
            int step = (PX(t->x) < TURRET_X) ? SUB / 8 : -SUB / 8;

            t->x += step;
            if (abs(PX(t->x) - TURRET_X) < 22)
                end_game(true);
            continue;
        }
        t->y += t->vy;
        t->x += t->drift;
        x = PX(t->x);
        y = PX(t->y);

        if (t->falling)
        {
            for (int n = 0; n < MAX_TROOP; n++)
            {
                struct trooper *o = &troops[n];

                if (o == t || !o->alive)
                    continue;
                if (abs(PX(o->x) - x) < 12 && PX(o->y) > y)
                    kill_trooper(o);
            }
            if (y >= HORIZON - 16)
            {
                if (abs(x - TURRET_X) < 20)
                    end_game(true);
                t->alive = false;
            }
            continue;
        }
        if (y >= HORIZON - 22)
            land(t);
    }
}

static void move_debris(void)
{
    for (int i = 0; i < MAX_DEBRIS; i++)
    {
        struct debris *d = &bits[i];
        int x, y;

        if (!d->alive)
            continue;
        d->x += d->vx;
        d->y += d->vy;
        d->vy += SUB / 6;
        x = PX(d->x);
        y = PX(d->y);
        if (y >= HORIZON)
        {
            d->alive = false;
            continue;
        }
        for (int h = 0; h < MAX_HELI; h++)
        {
            if (helis[h].alive && near(x, y, helis[h].x / SUB,
                                       helis[h].y + 4, 11, 7))
            {
                kill_heli(&helis[h]);
                d->alive = false;
                break;
            }
        }
        if (!d->alive)
            continue;
        for (int t = 0; t < MAX_TROOP; t++)
        {
            struct trooper *tr = &troops[t];

            if (!tr->alive)
                continue;
            if (near(x, y, PX(tr->x), PX(tr->y) + 8, 9, 10))
            {
                kill_trooper(tr);
                d->alive = false;
                break;
            }
        }
    }
}

static void reset_game(void)
{
    memset(helis, 0, sizeof(helis));
    memset(troops, 0, sizeof(troops));
    memset(shots, 0, sizeof(shots));
    memset(bits, 0, sizeof(bits));
    score = 0;
    landed = 0;
    kills = 0;
    aim = 0;
    won = false;
    frame = 0;
    over_timer = 0;
    flash_timer = 0;
    muzzle_timer = 0;
    turret_hit = false;
    spawn_timer = 30;
    seed = 0x51a7c0deu;
    state = ST_INTRO;
}

static void step(void)
{
    frame++;

    if (muzzle_timer > 0)
        muzzle_timer--;
    if (flash_timer > 0)
        flash_timer--;

    if (state == ST_OVER)
    {
        over_timer++;
        move_debris();
        if (over_timer == 40 && turret_hit)
            flash_timer = 18;
        return;
    }
    if (state != ST_PLAY)
        return;

    move_helicopters();
    move_bullets();
    move_troopers();
    move_debris();

    if (state != ST_PLAY)
        return;

    if (won)
    {
        bool clear = true;

        for (int i = 0; i < MAX_HELI; i++)
            clear = clear && !helis[i].alive;
        for (int i = 0; i < MAX_TROOP; i++)
            clear = clear && !troops[i].alive;
        if (clear)
            state = ST_WON;
    }
}

/* ---- drawing ----------------------------------------------------------- */

static void fill(int x, int y, int w, int h, unsigned int colour)
{
    lcd_set_foreground(colour);
    lcd_fillrect(x, y, w, h);
}

/* Text over the scene: the glyphs only, so a band behind them shows. */
static void text(int x, int y, const char *s, unsigned int colour)
{
    lcd_set_foreground(colour);
    lcd_set_drawmode(DRMODE_FG);
    lcd_putsxy(x, y, s);
    lcd_set_drawmode(DRMODE_SOLID);
}

static void text_centre(int y, const char *s, unsigned int colour)
{
    int w, h;

    lcd_set_foreground(colour);
    lcd_getstringsize(s, &w, &h);
    text((LCD_WIDTH - w) / 2, y, s, colour);
}

static void draw_sky(void)
{
    fill(0, 0, LCD_WIDTH, HORIZON - 28, C_SKY);
    fill(0, HORIZON - 28, LCD_WIDTH, 14, C_SKY_LOW);
    fill(0, HORIZON - 14, LCD_WIDTH, 14, C_SKY_LOW);
    fill(0, HORIZON, LCD_WIDTH, LCD_HEIGHT - HORIZON, C_GRASS);
    fill(0, HORIZON, LCD_WIDTH, 3, C_HILL);
    fill(0, HORIZON + 30, LCD_WIDTH, LCD_HEIGHT - HORIZON - 30, C_SOIL);
}

static void draw_heli(const struct heli *h)
{
    int x = h->x / SUB;
    int y = h->y;
    int side = h->dir > 0 ? -1 : 1;
    int rotor = (frame / 4) & 1;

    fill(x - 10, y + 1, 19, 7, C_HELI);
    fill(x - 6, y, 10, 2, C_HELI);
    fill(x + side * 6, y + 2, 4, 4, C_HELI_HI);
    /* tail boom and fin */
    lcd_set_foreground(C_HELI);
    lcd_drawline(x + side * 10, y + 4, x + side * 21, y + 1);
    lcd_drawline(x + side * 21, y + 1, x + side * 21, y + 5);
    /* mast, and the rotor as two positions of a blur */
    lcd_set_foreground(C_SHADE);
    lcd_drawline(x, y - 3, x, y + 1);
    lcd_drawline(x - (rotor ? 13 : 9), y - 3, x + (rotor ? 13 : 9), y - 3);
    /* skids */
    lcd_drawline(x - 7, y + 9, x + 7, y + 9);
    lcd_drawline(x - 4, y + 8, x - 4, y + 9);
    lcd_drawline(x + 4, y + 8, x + 4, y + 9);
}

static void draw_trooper(const struct trooper *t)
{
    int x = PX(t->x);
    int y = PX(t->y);

    if (t->landed)
    {
        fill(x - 1, y + 2, 3, 8, C_TROOP);
        fill(x - 1, y + 10, 1, 4, C_SHADE);
        fill(x + 1, y + 10, 1, 4, C_SHADE);
        return;
    }
    if (t->chute)
    {
        /* Canopy: a dome, a rim, and four lines to the harness. */
        fill(x - 7, y + 1, 15, 2, C_CHUTE);
        fill(x - 8, y + 3, 17, 3, C_CHUTE);
        fill(x - 5, y + 6, 11, 2, C_CHUTE);
        fill(x - 8, y + 8, 17, 1, C_TROOP);
        lcd_set_foreground(C_CHUTE);
        lcd_drawline(x - 7, y + 9, x - 1, y + 14);
        lcd_drawline(x + 7, y + 9, x + 1, y + 14);
        lcd_drawline(x - 4, y + 9, x - 1, y + 14);
        lcd_drawline(x + 4, y + 9, x + 1, y + 14);
    }
    fill(x - 1, y + 14, 3, 5, C_TROOP);
    fill(x - 1, y + 19, 1, 2, C_SHADE);
    fill(x + 1, y + 19, 1, 2, C_SHADE);
}

static void draw_turret(void)
{
    int i = aim + AIM_LIMIT;
    int mx = TURRET_X + aim_dx[i];
    int my = TURRET_PIVOT_Y - aim_dy[i];

    /* the mound the turret sits on */
    fill(TURRET_X - 18, HORIZON - 2, 36, 8, C_HILL);
    /* barrel, two shades so it reads as a cylinder */
    lcd_set_foreground(C_TURRET);
    lcd_drawline(TURRET_X, TURRET_PIVOT_Y, mx, my);
    lcd_drawline(TURRET_X + 1, TURRET_PIVOT_Y, mx + 1, my);
    lcd_set_foreground(C_TURRET_HI);
    lcd_drawline(TURRET_X, TURRET_PIVOT_Y - 1, mx, my - 1);
    /* the body: a dome on a widening base */
    for (int r = 0; r < 8; r++)
    {
        int w = 10 + r;

        fill(TURRET_X - w / 2, TURRET_PIVOT_Y + r, w, 1, C_TURRET);
    }
    fill(TURRET_X - 7, TURRET_PIVOT_Y + 8, 14, 4, C_TURRET);
    fill(TURRET_X - 9, TURRET_PIVOT_Y + 12, 18, 2, C_SHADE);
    fill(TURRET_X - 2, TURRET_PIVOT_Y - 1, 4, 2, C_TURRET_HI);

    if (muzzle_timer > 0)
        fill(mx - 2, my - 2, 5, 5, C_FLASH);
    if (flash_timer > 0)
    {
        int r = (18 - flash_timer) * 2 + 4;

        fill(TURRET_X - r, TURRET_PIVOT_Y - r, r * 2, r * 2, C_FLASH);
        fill(TURRET_X - r / 2, TURRET_PIVOT_Y - r / 2, r, r, C_RED);
    }
}

static void draw_hud(void)
{
    char buf[32];

    lcd_setfont(FONT_UI);
    lcd_set_drawmode(DRMODE_FG);
    snprintf(buf, sizeof(buf), "SCORE %d", score);
    text(8, 6, buf, C_HUD);

    /* The landings left: one trooper for each, darkened as he lands. */
    for (int i = 0; i < MAX_LANDED; i++)
    {
        int x = LCD_WIDTH - 14 - i * 13;

        if (i < landed)
            fill(x, 8, 8, 8, C_HUD);
        else
        {
            lcd_set_foreground(C_HUD);
            lcd_drawline(x, 8, x + 7, 8);
            lcd_drawline(x, 14, x + 7, 14);
            lcd_drawline(x, 8, x, 14);
            lcd_drawline(x + 7, 8, x + 7, 14);
        }
    }
    lcd_set_drawmode(DRMODE_SOLID);
}

static void draw_intro(void)
{
    fill(0, 84, LCD_WIDTH, 84, C_SHADE);
    lcd_setfont(font_get_ui_bold());
    text_centre(92, "PARASHOOT", C_WHITE);
    lcd_setfont(FONT_UI);
    text_centre(116, "Shoot the paratroopers before they land.", C_CHUTE);
    text_centre(138, "Wheel  aim     Select  fire     Menu  leave", C_CHUTE);
    text_centre(158, "Select to start", C_FLASH);
}

static void draw_over(void)
{
    char buf[40];

    if (over_timer < 60)
        return;
    fill(0, 86, LCD_WIDTH, 70, C_SHADE);
    lcd_setfont(font_get_ui_bold());
    text_centre(92, "TURRET DESTROYED", C_RED);
    lcd_setfont(FONT_UI);
    snprintf(buf, sizeof(buf), "SCORE %d", score);
    text_centre(118, buf, C_WHITE);
    text_centre(140, "Select  again", C_FLASH);
}

static void draw_won(void)
{
    fill(0, 86, LCD_WIDTH, 70, C_SHADE);
    lcd_setfont(font_get_ui_bold());
    text_centre(92, "1000 POINTS", C_FLASH);
    lcd_setfont(FONT_UI);
    text_centre(118, "The sky is clear.", C_WHITE);
    text_centre(140, "Select  again", C_CHUTE);
}

static void draw(void)
{
    lcd_set_drawmode(DRMODE_SOLID);
    draw_sky();

    for (int i = 0; i < MAX_HELI; i++)
        if (helis[i].alive)
            draw_heli(&helis[i]);

    for (int i = 0; i < MAX_TROOP; i++)
        if (troops[i].alive)
            draw_trooper(&troops[i]);

    if (state != ST_OVER || over_timer < 40)
        draw_turret();

    for (int i = 0; i < MAX_BULLET; i++)
    {
        if (!shots[i].alive)
            continue;
        fill(PX(shots[i].x) - 1, PX(shots[i].y) - 1, 2, 2, C_SHADE);
    }
    for (int i = 0; i < MAX_DEBRIS; i++)
    {
        if (!bits[i].alive)
            continue;
        fill(PX(bits[i].x), PX(bits[i].y), 2, 2, C_SHADE);
    }

    draw_hud();
    if (state == ST_INTRO)
        draw_intro();
    else if (state == ST_OVER)
        draw_over();
    else if (state == ST_WON)
        draw_won();
}

/* ---- the screen -------------------------------------------------------- */

static void screen_take(bool on)
{
    static struct viewport vp;

    if (on)
    {
        viewportmanager_theme_enable(SCREEN_MAIN, false, &vp);
        lcd_set_backdrop(NULL);
        lcd_set_viewport(NULL);
    }
    else
    {
        lcd_set_viewport(NULL);
        lcd_set_drawmode(DRMODE_SOLID);
        lcd_setfont(FONT_UI);
        lcd_set_foreground(global_settings.fg_color);
        lcd_set_background(global_settings.bg_color);
        backlight_set_timeout(global_settings.backlight_timeout);
        viewportmanager_theme_undo(SCREEN_MAIN, true);
    }
}

static void wait_frame(int *next)
{
    int now;

    *next += FRAME_TICKS;
    now = current_tick;
    if (TIME_AFTER(now, *next))
        *next = now;
    else
        sleep(*next - now);
}

/* True to stay in the screen. */
static bool handle(int action)
{
    if (default_event_handler(action) == SYS_USB_CONNECTED)
    {
        usb_out = true;
        return false;
    }
    switch (action)
    {
        case ACTION_STD_NEXT:
        case ACTION_STD_NEXTREPEAT:
            aim += AIM_STEP;
            if (aim > AIM_LIMIT)
                aim = AIM_LIMIT;
            break;
        case ACTION_STD_PREV:
        case ACTION_STD_PREVREPEAT:
            aim -= AIM_STEP;
            if (aim < -AIM_LIMIT)
                aim = -AIM_LIMIT;
            break;
        case ACTION_STD_OK:
            if (state == ST_PLAY)
                fire();
            else
            {
                reset_game();
                state = ST_PLAY;
                frame = 0;
            }
            break;
        case ACTION_STD_MENU:
        case ACTION_STD_CANCEL:
            return false;
        default:
            break;
    }
    return true;
}

#ifdef SIMULATOR
/* PARASHOOT_SHOTS: deterministic frames for the simulator, saved beside
 * the build. The SDL window cannot be driven, so the game poses itself:
 * a game in progress, debris from a helicopter, and the wreck. */
static void sim_steps(int n)
{
    for (int i = 0; i < n; i++)
        step();
}

static void sim_scene(void)
{
    reset_game();
    state = ST_PLAY;
    spawn_heli(70, 40, 1);
    spawn_heli(250, 52, -1);
    spawn_trooper(96, 78);
    spawn_trooper(150, 120);
    spawn_trooper(232, 62);
    aim = 18;
    frame = 20;
    sim_steps(28);
}

static void sim_shots(void)
{
    reset_game();
    draw();
    test_save_screen("parashoot_1_intro.bmp");

    sim_scene();
    draw();
    test_save_screen("parashoot_2_play.bmp");

    aim = 24;
    fire();
    sim_steps(30);
    draw();
    test_save_screen("parashoot_3_shot.bmp");

    kill_heli(&helis[0]);
    sim_steps(6);
    draw();
    test_save_screen("parashoot_4_debris.bmp");

    reset_game();
    state = ST_PLAY;
    landed = MAX_LANDED - 1;
    spawn_trooper(TURRET_X - 6, HORIZON - 40);
    sim_steps(150);
    draw();
    test_save_screen("parashoot_5_over.bmp");

    lcd_clear_display();
    parashoot_cover_draw((LCD_WIDTH - 128) / 2, (LCD_HEIGHT - 128) / 2, 128);
    test_save_screen("parashoot_6_cover.bmp");

    /* The ceiling: the last kill reaches 1000 and the sky clears. */
    reset_game();
    state = ST_PLAY;
    score = WIN_SCORE - KILL_POINTS;
    spawn_trooper(120, 100);
    kill_trooper(&troops[0]);
    sim_steps(2);
    draw();
    test_save_screen("parashoot_7_won.bmp");
}
#endif

int parashoot_screen(void)
{
    int next;
    bool run = true;

    usb_out = false;
    push_current_activity(ACTIVITY_PLUGIN);
    screen_take(true);

#ifdef SIMULATOR
    if (getenv("PARASHOOT_SHOTS"))
    {
        sim_shots();
        screen_take(false);
        pop_current_activity();
        exit(0);
    }
#endif

    reset_game();
    next = current_tick;
    while (run)
    {
        int action = get_action(CONTEXT_STD, 0);

        while (action != ACTION_NONE)
        {
            if (!handle(action))
            {
                run = false;
                break;
            }
            action = get_action(CONTEXT_STD, 0);
        }
        if (!run)
            break;
        step();
        draw();
        lcd_update();
        wait_frame(&next);
    }

    screen_take(false);
    pop_current_activity();
    return usb_out ? GO_TO_ROOT : GO_TO_PREVIOUS;
}

/* The carousel cover: the field, the turret and two troopers coming down. */
bool parashoot_cover_draw(int x, int y, int size)
{
    int horizon = y + size * 3 / 4;
    int cx = x + size / 2;
    int i;

    fill(x, y, size, horizon - y, C_SKY);
    fill(x, horizon - size / 12, size, size / 12, C_SKY_LOW);
    fill(x, horizon, size, y + size - horizon, C_GRASS);

    /* the turret */
    fill(cx - size / 16, horizon - size / 6, size / 8, size / 6, C_TURRET);
    lcd_set_foreground(C_TURRET);
    i = 20 + AIM_LIMIT;
    lcd_drawline(cx, horizon - size / 6, cx + aim_dx[i] * size / 96,
                 horizon - size / 6 - aim_dy[i] * size / 96);

    /* two canopies */
    for (i = 0; i < 2; i++)
    {
        int px = x + size / 4 + i * size / 2;
        int py = y + size / 6 + i * size / 10;

        fill(px - size / 10, py, size / 5, size / 24, C_CHUTE);
        fill(px - size / 8, py + size / 24, size / 4, size / 20, C_CHUTE);
        lcd_set_foreground(C_TROOP);
        lcd_drawline(px - size / 9, py + size / 12, px, py + size / 5);
        lcd_drawline(px + size / 9, py + size / 12, px, py + size / 5);
        fill(px - 1, py + size / 5, 3, size / 10, C_TROOP);
    }
    return true;
}
