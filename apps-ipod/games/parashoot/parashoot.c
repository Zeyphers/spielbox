/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Parashoot: the iPod's Parachute, rebuilt for PodBox.
 *
 * An authentic rebuild of Apple's iPod click-wheel game Parachute.
 * A turret on the ground turns with the wheel and fires with Select.
 * Helicopters cross the sky and drop paratroopers; troopers stack into
 * human towers or land on the turret to destroy it.
 *
 * The rules, as the genuine 5.5G RetailOS firmware has them:
 *   - every shot costs 1 point, every target destroyed pays 2, whatever
 *     destroyed it, so debris is the way to score;
 *   - a destroyed helicopter drops debris that kills what it falls through;
 *   - a trooper hit in the body dies; hit in the canopy he drops and
 *     crushes troopers directly beneath him;
 *   - landing directly on the turret ends the game at once;
 *   - landed troopers stack on shoulders; reaching 4 high detonates the
 *     turret; 4 landed on either side also reaches the turret;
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
 * over two turns of the wheel, matching the 34-pixel barrel arc. */
#define AIM_LIMIT       70
#define AIM_STEP        3

#define FPS             30
#define FRAME_TICKS     (HZ / FPS)

/* The playfield: 320x240, status bar at y=0..23, sky y=24..239, base at 239. */
#define GROUND_Y        239
#define TURRET_X        (LCD_WIDTH / 2)
#define TURRET_PIVOT_Y  224
#define BARREL_LEN      34

#define SHOT_COST       1
#define KILL_POINTS     2
#define WIN_SCORE       1000
#define MAX_STACK       4

#define MAX_HELI        4
#define MAX_TROOP       14
#define MAX_BULLET      8
#define MAX_DEBRIS      48

/* Positions are 1/16 pixel so slow things move smoothly. */
#define SUB             16
#define PX(v)           ((v) >> 4)

/* ---- Authentic RetailOS 5.5G Palette ----------------------------------- */
#define C_BAR_TOP       LCD_RGBPACK(0xf7, 0xf7, 0xff)
#define C_BAR_BOT       LCD_RGBPACK(0xc6, 0xcb, 0xd6)
#define C_BAR_LINE      LCD_RGBPACK(0x5a, 0x61, 0x6b)
#define C_BATT_BORDER   LCD_RGBPACK(0x42, 0x49, 0x52)
#define C_BATT_FILL     LCD_RGBPACK(0x42, 0xc6, 0x42)

#define C_SKY_TOP       LCD_RGBPACK(0x6b, 0xa6, 0xf7)
#define C_SKY_BOT       LCD_RGBPACK(0xad, 0xcf, 0xf7)

#define C_TURRET_HI     LCD_RGBPACK(0xf7, 0xf7, 0xff)
#define C_TURRET_LIGHT  LCD_RGBPACK(0xd6, 0xdb, 0xe7)
#define C_TURRET_MID    LCD_RGBPACK(0x8c, 0x92, 0xa5)
#define C_TURRET_DARK   LCD_RGBPACK(0x5a, 0x65, 0x73)
#define C_TURRET_SHADOW LCD_RGBPACK(0x31, 0x34, 0x3a)

#define C_BALL_HI       LCD_RGBPACK(0xd6, 0xdf, 0xf7)
#define C_BALL_MID      LCD_RGBPACK(0x5a, 0x65, 0x73)
#define C_BALL_DARK     LCD_RGBPACK(0x18, 0x1c, 0x21)

#define C_HELI_BODY     LCD_RGBPACK(0x29, 0x2c, 0x33)
#define C_HELI_GLASS    LCD_RGBPACK(0xf7, 0x84, 0x21)
#define C_HELI_DOOR     LCD_RGBPACK(0x10, 0x14, 0x18)
#define C_HELI_ROTOR    LCD_RGBPACK(0x42, 0x49, 0x5a)

#define C_CHUTE_WHITE   LCD_RGBPACK(0xf7, 0xf7, 0xff)
#define C_CHUTE_SHADE   LCD_RGBPACK(0xc6, 0xcb, 0xd6)
#define C_CHUTE_LINE    LCD_RGBPACK(0x84, 0x8a, 0x9c)
#define C_TROOP_SKIN    LCD_RGBPACK(0xf7, 0xb4, 0x8c)
#define C_TROOP_BODY    LCD_RGBPACK(0x29, 0x2c, 0x39)
#define C_TROOP_LEGS    LCD_RGBPACK(0x18, 0x1c, 0x21)

#define C_FLASH         LCD_RGBPACK(0xf7, 0xc4, 0x3c)
#define C_RED           LCD_RGBPACK(0xd6, 0x31, 0x29)
#define C_HUD_TEXT      LCD_RGBPACK(0x18, 0x1c, 0x21)

/* ---- the aim table -----------------------------------------------------
 * The barrel's end, one entry per degree from -70 to +70, both lengths
 * taken from a 34-pixel barrel. The table keeps sin and cos out of a
 * firmware that links no libm. */

static const signed char aim_dx[AIM_LIMIT * 2 + 1] = {
    -32, -32, -32, -31, -31, -31, -31, -30, -30, -30, -29, -29, -29, -29,
    -28, -28, -28, -27, -27, -26, -26, -26, -25, -25, -24, -24, -24, -23,
    -23, -22, -22, -21, -21, -20, -20, -20, -19, -19, -18, -18, -17, -16,
    -16, -15, -15, -14, -14, -13, -13, -12, -12, -11, -11, -10,  -9,  -9,
     -8,  -8,  -7,  -6,  -6,  -5,  -5,  -4,  -4,  -3,  -2,  -2,  -1,  -1,
      0,   1,   1,   2,   2,   3,   4,   4,   5,   5,   6,   6,   7,   8,
      8,   9,   9,  10,  11,  11,  12,  12,  13,  13,  14,  14,  15,  15,
     16,  16,  17,  18,  18,  19,  19,  20,  20,  20,  21,  21,  22,  22,
     23,  23,  24,  24,  24,  25,  25,  26,  26,  26,  27,  27,  28,  28,
     28,  29,  29,  29,  29,  30,  30,  30,  31,  31,  31,  31,  32,  32,
     32
};

static const signed char aim_dy[AIM_LIMIT * 2 + 1] = {
     12,  12,  13,  13,  14,  14,  15,  15,  16,  16,  17,  18,  18,  19,
     19,  20,  20,  20,  21,  21,  22,  22,  23,  23,  24,  24,  24,  25,
     25,  26,  26,  26,  27,  27,  28,  28,  28,  29,  29,  29,  29,  30,
     30,  30,  31,  31,  31,  31,  32,  32,  32,  32,  32,  33,  33,  33,
     33,  33,  33,  33,  33,  34,  34,  34,  34,  34,  34,  34,  34,  34,
     34,  34,  34,  34,  34,  34,  34,  34,  34,  34,  33,  33,  33,  33,
     33,  33,  33,  33,  32,  32,  32,  32,  32,  31,  31,  31,  31,  30,
     30,  30,  29,  29,  29,  29,  28,  28,  28,  27,  27,  26,  26,  26,
     25,  25,  24,  24,  24,  23,  23,  22,  22,  21,  21,  20,  20,  20,
     19,  19,  18,  18,  17,  16,  16,  15,  15,  14,  14,  13,  13,  12,
     12
};

/* ---- the scene --------------------------------------------------------- */

enum pstate {
    ST_INTRO,
    ST_PLAY,
    ST_OVER,
    ST_WON
};

struct heli {
    int x;                      /* centre of cabin, 1/16 pixel */
    int y;                      /* top of cabin, pixels */
    int vx;
    int drop;                   /* frames until the next trooper */
    signed char dir;            /* +1 flies right, -1 left */
    bool alive;
};

struct trooper {
    int x;
    int y;                      /* top of canopy or soldier, 1/16 pixel */
    int vy;
    int drift;
    int stack_level;            /* 0 = on ground, 1 = on first trooper, etc. */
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
    t->stack_level = 0;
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
    burst(h->x, h->y * SUB, 10);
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
    burst(TURRET_X * SUB, TURRET_PIVOT_Y * SUB, 16);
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
        b->vx = aim_dx[i] * (16 * SUB) / BARREL_LEN;
        b->vy = -aim_dy[i] * (16 * SUB) / BARREL_LEN;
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
        if (b->y < 20 * SUB || b->x < -8 * SUB || b->x > (LCD_WIDTH + 8) * SUB)
        {
            b->alive = false;
            continue;
        }
        for (int h = 0; h < MAX_HELI && !spent; h++)
        {
            struct heli *hl = &helis[h];

            if (hl->alive && near(PX(b->x), PX(b->y), hl->x / SUB,
                                  hl->y, 16, 8))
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
            if (tr->chute && near(PX(b->x), PX(b->y), tx, ty + 4, 10, 6))
            {
                /* The canopy: the trooper drops on whatever is below. */
                tr->chute = false;
                tr->falling = true;
                tr->vy = 6 * SUB;
                kills++;
                score_add(KILL_POINTS);
                spent = true;
            }
            else if (near(PX(b->x), PX(b->y), tx, ty + 18, 5, 6))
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
    spawn_heli(rnd(2) ? LCD_WIDTH + 16 : -16, 36 + rnd(3) * 14,
                rnd(2) ? -1 : 1);
    spawn_timer = 96 - kills / 4;
    if (spawn_timer < 38)
        spawn_timer = 38;
}

static void land(struct trooper *t)
{
    int tx = PX(t->x);

    t->chute = false;
    t->landed = true;

    /* Landing directly on the turret ends the game at once */
    if (abs(tx - TURRET_X) < 28)
    {
        end_game(true);
        return;
    }

    /* Check if landing on an existing stack of troopers */
    int highest_level = -1;
    int stack_x = tx;

    for (int i = 0; i < MAX_TROOP; i++)
    {
        struct trooper *o = &troops[i];

        if (o == t || !o->alive || !o->landed)
            continue;
        if (abs(PX(o->x) - tx) < 14)
        {
            if (o->stack_level > highest_level)
            {
                highest_level = o->stack_level;
                stack_x = PX(o->x);
            }
        }
    }

    t->stack_level = highest_level + 1;
    t->x = stack_x * SUB;
    t->y = (GROUND_Y - 16 - t->stack_level * 16) * SUB;
    landed++;

    /* 4 troopers stacked reaches the turret and blows it up */
    if (t->stack_level >= (MAX_STACK - 1))
    {
        end_game(true);
        return;
    }

    /* 4 troopers landed on either side also reaches the turret */
    int left_count = 0, right_count = 0;
    for (int i = 0; i < MAX_TROOP; i++)
    {
        if (troops[i].alive && troops[i].landed)
        {
            if (PX(troops[i].x) < TURRET_X)
                left_count++;
            else
                right_count++;
        }
    }
    if (left_count >= MAX_STACK || right_count >= MAX_STACK)
    {
        end_game(true);
    }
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
            continue;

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
                if (abs(PX(o->x) - x) < 14 && PX(o->y) > y)
                    kill_trooper(o);
            }
            if (y >= GROUND_Y - 14)
            {
                if (abs(x - TURRET_X) < 28)
                    end_game(true);
                t->alive = false;
            }
            continue;
        }

        /* Check landing ground or landing on top of an existing stack */
        int target_y = GROUND_Y - 24;
        for (int n = 0; n < MAX_TROOP; n++)
        {
            struct trooper *o = &troops[n];

            if (o == t || !o->alive || !o->landed)
                continue;
            if (abs(PX(o->x) - x) < 14)
            {
                int top_y = PX(o->y) - 8;
                if (top_y < target_y)
                    target_y = top_y;
            }
        }

        if (y >= target_y)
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
        d->vy += SUB / 8;
        x = PX(d->x);
        y = PX(d->y);
        if (y >= GROUND_Y)
        {
            d->alive = false;
            continue;
        }
        for (int h = 0; h < MAX_HELI; h++)
        {
            if (helis[h].alive && near(x, y, helis[h].x / SUB,
                                       helis[h].y, 16, 8))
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
            if (near(x, y, PX(tr->x), PX(tr->y) + 8, 10, 10))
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
    /* Metallic iPod Status Bar (y=0..23) */
    for (int y = 0; y < 23; y++)
    {
        int r = 247 - (247 - 198) * y / 22;
        int g = 247 - (247 - 203) * y / 22;
        int b = 255 - (255 - 214) * y / 22;
        fill(0, y, LCD_WIDTH, 1, LCD_RGBPACK(r, g, b));
    }
    fill(0, 23, LCD_WIDTH, 1, C_BAR_LINE);

    /* Sky Gradient (y=24..239) in 27 bands of 8 pixels */
    for (int band = 0; band < 27; band++)
    {
        int y = 24 + band * 8;
        int r = 107 + (173 - 107) * band / 26;
        int g = 166 + (207 - 166) * band / 26;
        fill(0, y, LCD_WIDTH, 8, LCD_RGBPACK(r, g, 247));
    }
}

static void draw_heli(const struct heli *h)
{
    int x = h->x / SUB;
    int y = h->y;
    int dir = h->dir;           /* +1 flies right, -1 left */
    int rotor_phase = (frame / 3) & 1;

    /* Main rotor (42 px or 34 px spinning blur) */
    int rlen = rotor_phase ? 21 : 17;
    fill(x - rlen, y - 7, rlen * 2 + 1, 1, C_HELI_ROTOR);
    /* Rotor mast */
    fill(x - 1, y - 6, 2, 2, C_HELI_BODY);

    /* Sleek charcoal fuselage */
    fill(x - 10, y - 4, 21, 8, C_HELI_BODY);
    fill(x - 7, y - 5, 15, 1, C_HELI_BODY);
    fill(x - 7, y + 4, 15, 1, C_HELI_BODY);

    /* Orange cockpit glass on forward side */
    int gx = dir > 0 ? (x + 3) : (x - 9);
    fill(gx, y - 3, 7, 5, C_HELI_GLASS);
    fill(gx + (dir > 0 ? 1 : 0), y - 2, 5, 3, LCD_RGBPACK(0xff, 0xaa, 0x42));

    /* Open cabin door in center */
    fill(x - 2, y - 2, 5, 6, C_HELI_DOOR);

    /* Tail boom extending backward */
    int tail_end = dir > 0 ? (x - 22) : (x + 22);
    lcd_set_foreground(C_HELI_BODY);
    lcd_drawline(x - dir * 10, y, tail_end, y - 1);
    lcd_drawline(x - dir * 10, y + 1, tail_end, y);
    /* Vertical tail fin */
    fill(tail_end - (dir > 0 ? 0 : 2), y - 4, 3, 6, C_HELI_BODY);
    /* Tail rotor */
    fill(tail_end - 1, y - (rotor_phase ? 5 : 3), 1, rotor_phase ? 7 : 5, C_HELI_ROTOR);

    /* Landing skids */
    int skid_start = x - 9;
    fill(skid_start, y + 7, 19, 1, C_HELI_BODY);
    fill(x - 5, y + 5, 2, 2, C_HELI_BODY);
    fill(x + 4, y + 5, 2, 2, C_HELI_BODY);
}

static void draw_trooper(const struct trooper *t)
{
    int x = PX(t->x);
    int y = PX(t->y);

    if (t->landed)
    {
        /* Landed trooper cheering with arms in V (\o/) */
        lcd_set_foreground(C_TROOP_BODY);
        lcd_drawline(x - 5, y, x - 2, y + 5);
        lcd_drawline(x + 5, y, x + 2, y + 5);
        fill(x - 1, y + 1, 3, 3, C_TROOP_SKIN);
        fill(x - 2, y + 4, 5, 5, C_TROOP_BODY);
        fill(x - 2, y + 9, 5, 1, C_TROOP_LEGS);
        fill(x - 3, y + 10, 2, 6, C_TROOP_LEGS);
        fill(x + 2, y + 10, 2, 6, C_TROOP_LEGS);
        return;
    }
    if (t->falling)
    {
        /* Free-falling soldier after chute shot */
        lcd_set_foreground(C_TROOP_BODY);
        lcd_drawline(x - 4, y, x - 2, y + 4);
        lcd_drawline(x + 4, y, x + 2, y + 4);
        fill(x - 1, y + 1, 3, 3, C_TROOP_SKIN);
        fill(x - 2, y + 4, 5, 5, C_TROOP_BODY);
        fill(x - 2, y + 9, 2, 4, C_TROOP_LEGS);
        fill(x + 1, y + 9, 2, 4, C_TROOP_LEGS);
        return;
    }
    if (t->chute)
    {
        /* Authentic curved dome canopy (18x9 px) */
        fill(x - 6, y, 13, 2, C_CHUTE_WHITE);
        fill(x - 8, y + 2, 17, 3, C_CHUTE_WHITE);
        fill(x - 9, y + 5, 19, 3, C_CHUTE_WHITE);
        fill(x - 9, y + 8, 19, 1, C_CHUTE_SHADE);
        fill(x - 4, y + 1, 8, 2, LCD_WHITE);

        /* 4 suspension lines */
        lcd_set_foreground(C_CHUTE_LINE);
        lcd_drawline(x - 8, y + 9, x - 2, y + 15);
        lcd_drawline(x - 4, y + 9, x - 1, y + 15);
        lcd_drawline(x + 4, y + 9, x + 1, y + 15);
        lcd_drawline(x + 8, y + 9, x + 2, y + 15);

        /* Soldier dangling */
        fill(x - 1, y + 14, 3, 3, C_TROOP_SKIN);
        fill(x - 2, y + 17, 5, 4, C_TROOP_BODY);
        fill(x - 2, y + 21, 2, 3, C_TROOP_LEGS);
        fill(x + 1, y + 21, 2, 3, C_TROOP_LEGS);
    }
}

static void draw_turret(void)
{
    int i = aim + AIM_LIMIT;
    int mx = TURRET_X + aim_dx[i];
    int my = TURRET_PIVOT_Y - aim_dy[i];
    int dx = aim_dx[i];
    int dy = aim_dy[i];

    /* 3D Shaded Metallic Barrel: 5 parallel lines offset perpendicularly */
    for (int k = -2; k <= 2; k++)
    {
        int ox = (k * dy) / BARREL_LEN;
        int oy = (k * dx) / BARREL_LEN;
        unsigned int col;

        if (k == 0)
            col = C_TURRET_HI;
        else if (k == 1)
            col = C_TURRET_LIGHT;
        else if (k == -1)
            col = C_TURRET_MID;
        else
            col = C_TURRET_DARK;

        lcd_set_foreground(col);
        lcd_drawline(TURRET_X + ox, TURRET_PIVOT_Y + oy, mx + ox, my + oy);
    }

    /* Metallic Silver Dome Base */
    fill(TURRET_X - 6, 210, 13, 1, C_TURRET_LIGHT);
    fill(TURRET_X - 8, 211, 17, 1, C_TURRET_LIGHT);
    fill(TURRET_X - 9, 212, 19, 1, C_TURRET_LIGHT);
    fill(TURRET_X - 11, 213, 23, 3, C_TURRET_LIGHT);
    fill(TURRET_X - 12, 216, 25, 2, C_TURRET_MID);
    fill(TURRET_X - 13, 218, 27, 5, C_TURRET_MID);

    /* Dome highlight & edge shadows */
    fill(TURRET_X - 4, 212, 8, 4, C_TURRET_HI);
    fill(TURRET_X - 12, 218, 2, 5, C_TURRET_DARK);
    fill(TURRET_X + 11, 218, 2, 5, C_TURRET_DARK);

    /* Shoulder Wings (x=132..186, y=223..239) */
    fill(TURRET_X - 22, 223, 45, 1, C_TURRET_MID);
    fill(TURRET_X - 23, 224, 47, 2, C_TURRET_MID);
    fill(TURRET_X - 25, 226, 51, 1, C_TURRET_MID);
    fill(TURRET_X - 26, 227, 53, 1, C_TURRET_MID);
    fill(TURRET_X - 27, 228, 55, 12, C_TURRET_DARK);

    /* Upper wing highlights */
    fill(TURRET_X - 22, 223, 10, 2, C_TURRET_LIGHT);
    fill(TURRET_X + 12, 223, 10, 2, C_TURRET_LIGHT);
    fill(TURRET_X - 27, 239, 55, 1, C_TURRET_SHADOW);

    /* Pivot cap */
    fill(TURRET_X - 4, TURRET_PIVOT_Y - 4, 9, 9, C_TURRET_MID);
    fill(TURRET_X - 2, TURRET_PIVOT_Y - 2, 5, 5, C_TURRET_HI);

    if (muzzle_timer > 0)
        fill(mx - 3, my - 3, 7, 7, C_FLASH);
    if (flash_timer > 0)
    {
        int r = (18 - flash_timer) * 3 + 6;

        fill(TURRET_X - r, TURRET_PIVOT_Y - r, r * 2, r * 2, C_FLASH);
        fill(TURRET_X - r / 2, TURRET_PIVOT_Y - r / 2, r, r, C_RED);
    }
}

static void draw_bullet(int cx, int cy)
{
    /* 7x7 metallic cannonball with specular highlight */
    fill(cx - 1, cy - 3, 3, 1, C_BALL_MID);
    fill(cx - 2, cy - 2, 5, 1, C_BALL_MID);
    fill(cx - 3, cy - 1, 7, 3, C_BALL_MID);
    fill(cx - 2, cy + 2, 5, 1, C_BALL_MID);
    fill(cx - 1, cy + 3, 3, 1, C_BALL_MID);

    /* Specular highlight top-left */
    fill(cx - 1, cy - 2, 2, 2, C_BALL_HI);
    fill(cx, cy - 1, 1, 1, LCD_WHITE);

    /* Bottom-right shadow */
    fill(cx + 1, cy + 1, 2, 1, C_BALL_DARK);
    fill(cx, cy + 2, 2, 1, C_BALL_DARK);
}

static void draw_hud(void)
{
    char buf[16];
    int w, h;
    int bx = LCD_WIDTH - 28;
    int by = 6;

    /* iPod battery icon in header */
    fill(bx, by, 22, 11, C_BATT_BORDER);
    fill(bx + 1, by + 1, 20, 9, LCD_RGBPACK(0xd6, 0xdb, 0xe7));
    fill(bx + 2, by + 2, 18, 7, C_BATT_FILL);
    fill(bx + 22, by + 3, 2, 5, C_BATT_BORDER);

    /* Score: raw integer next to battery icon, matching RetailOS */
    lcd_setfont(FONT_UI);
    lcd_set_drawmode(DRMODE_FG);
    snprintf(buf, sizeof(buf), "%d", score);
    lcd_getstringsize(buf, &w, &h);
    text(bx - 6 - w, by - 1, buf, C_HUD_TEXT);
    lcd_set_drawmode(DRMODE_SOLID);
}

static void draw_intro(void)
{
    fill(0, 84, LCD_WIDTH, 84, LCD_RGBPACK(0x18, 0x1c, 0x24));
    lcd_setfont(font_get_ui_bold());
    text_centre(92, "PARASHOOT", LCD_WHITE);
    lcd_setfont(FONT_UI);
    text_centre(116, "Shoot the paratroopers before they land.", C_CHUTE_WHITE);
    text_centre(138, "Wheel  aim     Select  fire     Menu  leave", C_CHUTE_WHITE);
    text_centre(158, "Select to start", C_FLASH);
}

static void draw_over(void)
{
    char buf[40];

    if (over_timer < 60)
        return;
    fill(0, 86, LCD_WIDTH, 70, LCD_RGBPACK(0x18, 0x1c, 0x24));
    lcd_setfont(font_get_ui_bold());
    text_centre(92, "TURRET DESTROYED", C_RED);
    lcd_setfont(FONT_UI);
    snprintf(buf, sizeof(buf), "SCORE %d", score);
    text_centre(118, buf, LCD_WHITE);
    text_centre(140, "Select  again", C_FLASH);
}

static void draw_won(void)
{
    fill(0, 86, LCD_WIDTH, 70, LCD_RGBPACK(0x18, 0x1c, 0x24));
    lcd_setfont(font_get_ui_bold());
    text_centre(92, "1000 POINTS", C_FLASH);
    lcd_setfont(FONT_UI);
    text_centre(118, "The sky is clear.", LCD_WHITE);
    text_centre(140, "Select  again", C_CHUTE_WHITE);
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
        draw_bullet(PX(shots[i].x), PX(shots[i].y));
    }

    for (int i = 0; i < MAX_DEBRIS; i++)
    {
        if (!bits[i].alive)
            continue;
        fill(PX(bits[i].x), PX(bits[i].y), 2, 2, C_BALL_DARK);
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
    spawn_trooper(TURRET_X - 6, 200);
    sim_steps(100);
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
    int cx = x + size / 2;
    int base_y = y + size;

    /* Sky background gradient from top to bottom */
    for (int b = 0; b < size; b++)
    {
        int r = 107 + (173 - 107) * b / size;
        int g = 166 + (207 - 166) * b / size;
        fill(x, y + b, size, 1, LCD_RGBPACK(r, g, 247));
    }

    /* Helicopter crossing the sky near top */
    int hx = x + size * 3 / 4;
    int hy = y + size / 5;
    fill(hx - size / 10, hy - size / 30, size / 5, size / 16, C_HELI_BODY);
    fill(hx + size / 20, hy - size / 40, size / 16, size / 24, C_HELI_GLASS);
    fill(hx - size / 8, hy - size / 20, size / 4, 1, C_HELI_ROTOR);

    /* Barrel aiming up-right */
    int i = 24 + AIM_LIMIT;
    int mx = cx + aim_dx[i] * size / 96;
    int my = (base_y - size / 10) - aim_dy[i] * size / 96;
    lcd_set_foreground(C_TURRET_DARK);
    lcd_drawline(cx - 1, base_y - size / 10, mx - 1, my);
    lcd_set_foreground(C_TURRET_HI);
    lcd_drawline(cx, base_y - size / 10, mx, my);
    lcd_set_foreground(C_TURRET_LIGHT);
    lcd_drawline(cx + 1, base_y - size / 10, mx + 1, my);

    /* Turret base at bottom center */
    fill(cx - size / 5, base_y - size / 14, size * 2 / 5, size / 14, C_TURRET_DARK);
    fill(cx - size / 10, base_y - size / 7, size / 5, size / 14, C_TURRET_MID);
    fill(cx - size / 16, base_y - size / 6, size / 8, size / 20, C_TURRET_LIGHT);
    fill(cx - size / 32, base_y - size / 8, size / 16, size / 16, C_TURRET_HI);

    /* Paratroopers descending */
    for (int p = 0; p < 2; p++)
    {
        int px = x + size / 4 + p * size / 3;
        int py = y + size / 3 + p * size / 6;

        /* Canopy */
        fill(px - size / 12, py, size / 6, size / 24, C_CHUTE_WHITE);
        fill(px - size / 10, py + size / 30, size / 5, size / 24, C_CHUTE_WHITE);
        fill(px - size / 10, py + size / 15, size / 5, 1, C_CHUTE_SHADE);

        /* Lines */
        lcd_set_foreground(C_CHUTE_LINE);
        lcd_drawline(px - size / 10, py + size / 14, px - 1, py + size / 8);
        lcd_drawline(px + size / 10, py + size / 14, px + 1, py + size / 8);

        /* Soldier */
        fill(px - 1, py + size / 8, 3, size / 12, C_TROOP_BODY);
    }

    return true;
}
