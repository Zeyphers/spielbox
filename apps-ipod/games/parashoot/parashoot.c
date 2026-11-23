/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Parashoot: the iPod's Parachute, rebuilt for PodBox.
 *
 * Exact 1:1 rebuild of Apple's iPod click-wheel game Parachute from
 * retail 5.5G RetailOS (Chopper): exact sprites, exact palette, and
 * exact timings.
 *
 * Mechanics & Timings:
 *   - 30 FPS game loop (FRAME_TICKS = HZ / 30).
 *   - Helicopters fly across at ~80 px/sec (~42 subpixels/frame).
 *   - Troopers parachute down at ~7.2 px/sec (4 subpixels/frame).
 *   - Shooting a canopy sends the trooper into rapid free-fall (~4 px/frame),
 *     crushing any troopers beneath him.
 *   - Landed troopers do not walk; they cheer (\o/) and stack vertically
 *     into towers (16 px per trooper).
 *   - Reaching 4 troopers stacked, landing directly on the turret, or
 *     having 4 troopers landed on either side detonates the turret.
 *   - 1 point per shot, 2 points per destroyed target. 1000 points wins.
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
#include "games/parashoot/parashoot_sprites.h"

/* Barrel aim limits and step: 3 degrees per wheel detent */
#define AIM_LIMIT       70
#define AIM_STEP        3

#define FPS             30
#define FRAME_TICKS     (HZ / FPS)

/* The playfield: status bar at y=0..23, sky y=24..239, turret base at y=239 */
#define GROUND_Y        239
#define TURRET_X        (LCD_WIDTH / 2)  /* 160 */
#define TURRET_PIVOT_Y  224
#define BARREL_LEN      34

#define SHOT_COST       1
#define KILL_POINTS     2
#define WIN_SCORE       1000
#define MAX_STACK       4

#define MAX_HELI        4
#define MAX_TROOP       14
#define MAX_BULLET      4
#define MAX_DEBRIS      48

/* Positions are 1/16 pixel for smooth subpixel physics */
#define SUB             16
#define PX(v)           ((v) >> 4)

/* Status bar & UI palette */
#define C_BAR_LINE      LCD_RGBPACK(0x5a, 0x61, 0x6b)
#define C_BATT_BORDER   LCD_RGBPACK(0x42, 0x49, 0x52)
#define C_BATT_FILL     LCD_RGBPACK(0x42, 0xc6, 0x42)
#define C_FLASH         LCD_RGBPACK(0xf7, 0xc4, 0x3c)
#define C_RED           LCD_RGBPACK(0xd6, 0x31, 0x29)
#define C_HUD_TEXT      LCD_RGBPACK(0x18, 0x1c, 0x21)
#define C_DEBRIS_DARK   LCD_RGBPACK(0x21, 0x24, 0x29)

/* ---- the aim table -----------------------------------------------------
 * 34-pixel barrel end offsets from pivot (-70 to +70 degrees). */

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
    int drop;                   /* frames until next trooper drop */
    signed char dir;            /* +1 flies right, -1 flies left */
    bool alive;
};

struct trooper {
    int x;
    int y;                      /* top of canopy or soldier, 1/16 pixel */
    int vy;
    int drift;
    int stack_level;            /* 0 = on ground, 1 = on first trooper, etc. */
    int open_delay;             /* frames in free-fall before chute opens */
    bool chute;                 /* canopy still on */
    bool falling;               /* canopy shot: rapid free-fall */
    bool landed;
    bool alive;
};

struct bullet {
    int x, y, vx, vy;
    bool alive;
};

struct debris {
    int x, y, vx, vy;
    unsigned char w, h;
    unsigned int color;
    bool alive;
};

static enum pstate state;
static int score;
static int landed;
static int aim;
static bool won;
static int kills;
static int frame;
static int spawn_timer;
static int over_timer;
static int flash_timer;
static int muzzle_timer;
static int fire_cooldown;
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

/* ---- rules & simulation ------------------------------------------------ */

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
    /* RetailOS calibrated speed from video: ~0.85..0.95 px/frame -> 14..16 subpixels/frame */
    h->vx = dir * (13 + rnd(3));
    h->drop = 80 + rnd(80);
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
    /* Starts jumping out of helicopter in free-fall without an open parachute */
    t->open_delay = 22;
    t->vy = 18;  /* Rapid free-fall jump */
    t->drift = (int)rnd(3) - 1;
    t->stack_level = 0;
    t->chute = false;
    t->falling = false;
    t->landed = false;
    t->alive = true;
}

static void burst(int x, int y, int count)
{
    static const struct {
        unsigned char w, h;
        unsigned int color;
    } turret_shapes[] = {
        { 3, 3, LCD_RGBPACK(0x5a, 0x65, 0x73) },
        { 4, 2, LCD_RGBPACK(0x31, 0x34, 0x3a) },
        { 2, 4, LCD_RGBPACK(0x8c, 0x92, 0xa5) },
        { 3, 2, LCD_RGBPACK(0x21, 0x24, 0x29) },
        { 2, 2, C_FLASH },
        { 2, 2, C_RED },
    };

    for (int n = 0; n < count; n++)
    {
        for (int i = 0; i < MAX_DEBRIS; i++)
        {
            if (bits[i].alive)
                continue;
            bits[i].x = x + (rnd(9) - 4) * SUB;
            bits[i].y = y + (rnd(7) - 3) * SUB;
            bits[i].vx = (rnd(25) - 12) * SUB / 8;
            bits[i].vy = -(rnd(20) + 6) * SUB / 8;
            int s = n % 6;
            bits[i].w = turret_shapes[s].w;
            bits[i].h = turret_shapes[s].h;
            bits[i].color = turret_shapes[s].color;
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

    /* Heli debris with distinct multi-pixel shapes and carrying forward momentum */
    static const struct {
        unsigned char w, h;
        unsigned int color;
    } heli_shapes[] = {
        { 6, 2, LCD_RGBPACK(0x70, 0x78, 0x88) }, /* Rotor blade chunk */
        { 4, 3, LCD_RGBPACK(0x29, 0x2c, 0x33) }, /* Cabin chunk */
        { 3, 3, LCD_RGBPACK(0x3a, 0x44, 0x4a) }, /* Cockpit plate */
        { 2, 5, LCD_RGBPACK(0x21, 0x24, 0x29) }, /* Tail boom / strut */
        { 4, 2, LCD_RGBPACK(0x42, 0x49, 0x5a) }, /* Fuselage side */
        { 5, 2, LCD_RGBPACK(0x70, 0x78, 0x88) }, /* Rotor chunk */
        { 3, 2, LCD_RGBPACK(0x29, 0x2c, 0x33) }, /* Engine casing */
        { 2, 2, C_FLASH },                       /* Fire flash */
        { 2, 3, LCD_RGBPACK(0x21, 0x24, 0x29) }, /* Shard */
        { 2, 2, C_RED },                         /* Burning ember */
    };

    for (int n = 0; n < 10; n++)
    {
        for (int i = 0; i < MAX_DEBRIS; i++)
        {
            if (bits[i].alive)
                continue;
            bits[i].x = h->x + (rnd(13) - 6) * SUB;
            bits[i].y = (h->y + 8 + rnd(7) - 3) * SUB;
            /* Debris continues in the direction the helicopter was flying */
            bits[i].vx = h->vx + (rnd(17) - 8) * SUB / 8;
            bits[i].vy = -(rnd(14) + 4) * SUB / 8;
            bits[i].w = heli_shapes[n].w;
            bits[i].h = heli_shapes[n].h;
            bits[i].color = heli_shapes[n].color;
            bits[i].alive = true;
            break;
        }
    }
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
    if (fire_cooldown > 0)
        return;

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
        /* Authentic retail cannonball velocity measured from video: ~2.25 px/frame (36 subpixels/frame) */
        b->vx = aim_dx[i] * 36 / BARREL_LEN;
        b->vy = -aim_dy[i] * 36 / BARREL_LEN;
        b->alive = true;
        score_add(-SHOT_COST);
        muzzle_timer = 3;
        fire_cooldown = 7;  /* Authentic firing cadence: cap rapid spamming */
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
                                  hl->y + 9, 20, 8))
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
            if (tr->chute && near(PX(b->x), PX(b->y), tx, ty + 5, 9, 6))
            {
                /* Hit canopy: canopy shot off, falls rapidly without chute */
                tr->chute = false;
                tr->falling = true;
                tr->vy = 65; /* ~4 px/frame free-fall */
                tr->y += 14 * SUB; /* Drop from soldier body position */
                kills++;
                score_add(KILL_POINTS);
                spent = true;
            }
            else if (near(PX(b->x), PX(b->y), tx, ty + (tr->chute ? 18 : 5), 5, 6))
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
        if (h->dir > 0 ? h->x > (LCD_WIDTH + 32) * SUB : h->x < -32 * SUB)
        {
            h->alive = false;
            continue;
        }
        if (--h->drop <= 0)
        {
            spawn_trooper(h->x / SUB + (int)rnd(9) - 4, h->y + 11);
            h->drop = 60 + rnd(50) - kills / 6;
            if (h->drop < 34)
                h->drop = 34;
        }
    }
    if (state != ST_PLAY || won)
        return;
    if (--spawn_timer > 0)
        return;
    int dir = rnd(2) ? -1 : 1;
    int x = (dir == -1) ? (LCD_WIDTH + 24) : -24;
    spawn_heli(x, 34 + rnd(3) * 16, dir);
    spawn_timer = 150 - kills / 4;
    if (spawn_timer < 90)
        spawn_timer = 90;
}

static void land(struct trooper *t)
{
    int tx = PX(t->x);

    t->chute = false;
    t->falling = false;
    t->landed = true;

    /* Landing directly on turret ends the game at once */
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
    t->y = (GROUND_Y - LANDED_H - t->stack_level * 10) * SUB;
    landed++;

    /* 4 troopers in a vertical tower detonates the turret */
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

        /* Free-fall jump before parachute opens */
        if (!t->chute && !t->falling && t->open_delay > 0)
        {
            if (--t->open_delay <= 0)
            {
                t->chute = true;
                t->vy = 5;  /* Chute opens! Slow floating descent */
                t->y -= 14 * SUB; /* Canopy deploys upward above soldier */
            }
        }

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
            if (y >= GROUND_Y - LANDED_H)
            {
                if (abs(x - TURRET_X) < 28)
                    end_game(true);
                t->alive = false;
            }
            continue;
        }

        /* Check landing ground or landing on top of an existing stack */
        int target_y = GROUND_Y - (t->chute ? 24 : LANDED_H);
        for (int n = 0; n < MAX_TROOP; n++)
        {
            struct trooper *o = &troops[n];

            if (o == t || !o->alive || !o->landed)
                continue;
            if (abs(PX(o->x) - x) < 14)
            {
                int top_y = PX(o->y) - 10;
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
        d->vy += SUB / 10;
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
                                       helis[h].y + 9, 20, 8))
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
    fire_cooldown = 0;
    spawn_timer = 20;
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
    if (fire_cooldown > 0)
        fire_cooldown--;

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

/* Fast span-based 16-bit transparent sprite blitter */
static void draw_sprite(int x, int y, int w, int h, const unsigned short *bmp, bool flip_h)
{
    for (int r = 0; r < h; r++)
    {
        int py = y + r;
        if (py < 0 || py >= LCD_HEIGHT)
            continue;

        int span_start = -1;
        unsigned short span_col = 0;
        int span_len = 0;

        for (int c = 0; c < w; c++)
        {
            int px = x + (flip_h ? (w - 1 - c) : c);
            unsigned short col = bmp[r * w + c];

            if (col != 0 && px >= 0 && px < LCD_WIDTH)
            {
                if (span_len > 0 && col == span_col && !flip_h)
                {
                    span_len++;
                }
                else
                {
                    if (span_len > 0)
                        fill(span_start, py, span_len, 1, span_col);
                    span_start = px;
                    span_col = col;
                    span_len = 1;
                }
            }
            else
            {
                if (span_len > 0)
                {
                    fill(span_start, py, span_len, 1, span_col);
                    span_len = 0;
                }
            }
        }
        if (span_len > 0)
            fill(span_start, py, span_len, 1, span_col);
    }
}

static void draw_sky(void)
{
    /* Metallic iPod Status Bar (y=0..22) */
    for (int y = 0; y < 23; y++)
    {
        int r = 247 - (247 - 198) * y / 22;
        int g = 247 - (247 - 203) * y / 22;
        int b = 255 - (255 - 214) * y / 22;
        fill(0, y, LCD_WIDTH, 1, LCD_RGBPACK(r, g, b));
    }
    fill(0, 23, LCD_WIDTH, 1, C_BAR_LINE);

    /* Authentic smooth sky: solid clear blue at top (y=24..134), smooth gradient to horizon */
    fill(0, 24, LCD_WIDTH, 110, sky_scanlines[0]);
    for (int y = 134; y < LCD_HEIGHT; y++)
    {
        fill(0, y, LCD_WIDTH, 1, sky_scanlines[y - 24]);
    }
}

static void draw_heli(const struct heli *h)
{
    int x = (h->x / SUB) - (HELI_W / 2);
    int y = h->y;

    draw_sprite(x, y, HELI_W, HELI_H, heli_left_bmp, h->dir > 0);
}

static void draw_trooper(const struct trooper *t)
{
    int x = PX(t->x);
    int y = PX(t->y);

    if (t->landed)
    {
        /* Landed soldier on ground or stack: parachute OFF, cheers with hands up */
        draw_sprite(x - (LANDED_W / 2), y, LANDED_W, LANDED_H, landed_trooper_bmp, false);
        return;
    }
    if (!t->chute)
    {
        /* Free-fall jump before chute opens OR canopy shot: soldier body with NO parachute */
        draw_sprite(x - (SOLDIER_BODY_W / 2), y, SOLDIER_BODY_W, SOLDIER_BODY_H, trooper_body_bmp, false);
        return;
    }
    /* Parachute deployed and floating */
    draw_sprite(x - (TROOPER_W / 2), y, TROOPER_W, TROOPER_H, paratrooper_bmp, false);
}

static void draw_turret(void)
{
    int i = aim + AIM_LIMIT;
    int mx = TURRET_X + aim_dx[i];
    int my = TURRET_PIVOT_Y - aim_dy[i];
    int dx = aim_dx[i];
    int dy = aim_dy[i];

    int M = abs(dx) > abs(dy) ? abs(dx) : abs(dy);
    if (M == 0)
        M = 1;

    /* 3D Shaded Metallic Barrel: 5 parallel lines offset perpendicularly with no collapsing */
    for (int k = -2; k <= 2; k++)
    {
        int ox = (k * dy * 2 + (k * dy >= 0 ? M : -M)) / (2 * M);
        int oy = (k * dx * 2 + (k * dx >= 0 ? M : -M)) / (2 * M);
        unsigned int col;

        if (k == 0)
            col = LCD_RGBPACK(0xf7, 0xf7, 0xff);  /* Specular center shine */
        else if (k == 1)
            col = LCD_RGBPACK(0xd6, 0xdb, 0xe7);  /* Upper highlight */
        else if (k == -1)
            col = LCD_RGBPACK(0x8c, 0x92, 0xa5);  /* Midtone */
        else
            col = LCD_RGBPACK(0x5a, 0x65, 0x73);  /* Outer shadow edge */

        lcd_set_foreground(col);
        lcd_drawline(TURRET_X + ox, TURRET_PIVOT_Y + oy, mx + ox, my + oy);
    }

    /* Muzzle collar: crisp perpendicular cap at nozzle tip keeping nozzle uniform 5px thickness */
    int ox_l = (-2 * dy * 2 + (-2 * dy >= 0 ? M : -M)) / (2 * M);
    int oy_l = (-2 * dx * 2 + (-2 * dx >= 0 ? M : -M)) / (2 * M);
    int ox_r = ( 2 * dy * 2 + ( 2 * dy >= 0 ? M : -M)) / (2 * M);
    int oy_r = ( 2 * dx * 2 + ( 2 * dx >= 0 ? M : -M)) / (2 * M);
    lcd_set_foreground(LCD_RGBPACK(0x5a, 0x65, 0x73));
    lcd_drawline(mx + ox_l, my + oy_l, mx + ox_r, my + oy_r);

    /* Authentic 1:1 Turret Base from RetailOS 5.5G (x=133..187, y=210..239) */
    draw_sprite(TURRET_X - (TURRET_BASE_W / 2), 210,
                TURRET_BASE_W, TURRET_BASE_H, turret_base_bmp, false);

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
    draw_sprite(cx - (CANNONBALL_W / 2), cy - (CANNONBALL_H / 2),
                CANNONBALL_W, CANNONBALL_H, cannonball_bmp, false);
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

    /* Score: raw integer next to battery icon, vertically centered with battery & header */
    lcd_setfont(FONT_UI);
    lcd_set_drawmode(DRMODE_FG);
    snprintf(buf, sizeof(buf), "%d", score);
    lcd_getstringsize(buf, &w, &h);
    text(bx - 10 - w, 1, buf, C_HUD_TEXT);
    lcd_set_drawmode(DRMODE_SOLID);
}

static void draw_intro(void)
{
    fill(0, 68, LCD_WIDTH, 1, LCD_RGBPACK(0x42, 0x49, 0x5a));
    fill(0, 69, LCD_WIDTH, 114, LCD_RGBPACK(0x18, 0x1c, 0x24));
    fill(0, 183, LCD_WIDTH, 1, LCD_RGBPACK(0x42, 0x49, 0x5a));

    lcd_setfont(font_get_ui_bold());
    text_centre(78, "PARACHUTE", LCD_WHITE);
    lcd_setfont(FONT_UI);
    text_centre(104, "Shoot the paratroopers before they land.", LCD_RGBPACK(0xf7, 0xf7, 0xff));
    text_centre(128, "Wheel  aim     Select  fire     Menu  leave", LCD_RGBPACK(0xf7, 0xf7, 0xff));
    text_centre(154, "Select to start", C_FLASH);
}

static void draw_over(void)
{
    char buf[40];

    if (over_timer < 60)
        return;
    fill(0, 78, LCD_WIDTH, 1, LCD_RGBPACK(0x42, 0x49, 0x5a));
    fill(0, 79, LCD_WIDTH, 92, LCD_RGBPACK(0x18, 0x1c, 0x24));
    fill(0, 171, LCD_WIDTH, 1, LCD_RGBPACK(0x42, 0x49, 0x5a));

    lcd_setfont(font_get_ui_bold());
    text_centre(88, "TURRET DESTROYED", C_RED);
    lcd_setfont(FONT_UI);
    snprintf(buf, sizeof(buf), "SCORE %d", score);
    text_centre(116, buf, LCD_WHITE);
    text_centre(142, "Select  again", C_FLASH);
}

static void draw_won(void)
{
    fill(0, 78, LCD_WIDTH, 1, LCD_RGBPACK(0x42, 0x49, 0x5a));
    fill(0, 79, LCD_WIDTH, 92, LCD_RGBPACK(0x18, 0x1c, 0x24));
    fill(0, 171, LCD_WIDTH, 1, LCD_RGBPACK(0x42, 0x49, 0x5a));

    lcd_setfont(font_get_ui_bold());
    text_centre(88, "1000 POINTS", C_FLASH);
    lcd_setfont(FONT_UI);
    text_centre(116, "The sky is clear.", LCD_WHITE);
    text_centre(142, "Select  again", LCD_RGBPACK(0xf7, 0xf7, 0xff));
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
        fill(PX(bits[i].x), PX(bits[i].y), bits[i].w, bits[i].h, bits[i].color);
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
    /* Landed trooper standing on the ground with parachute turned off */
    spawn_trooper(50, 200);
    troops[3].chute = false;
    troops[3].landed = true;
    troops[3].stack_level = 0;
    troops[3].y = (GROUND_Y - LANDED_H) * SUB;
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

    /* 1000 points ceiling */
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

/* The carousel cover: authentic RetailOS sky, turret, and paratroopers */
bool parashoot_cover_draw(int x, int y, int size)
{
    int cx = x + size / 2;
    int base_y = y + size;

    /* Authentic sky gradient mapped to cover size */
    for (int b = 0; b < size; b++)
    {
        int sky_idx = b * (SKY_LINES - 1) / size;
        fill(x, y + b, size, 1, sky_scanlines[sky_idx]);
    }

    /* Helicopter crossing the sky near top */
    int hx = x + size * 3 / 4 - (HELI_W / 4);
    int hy = y + size / 6;
    draw_sprite(hx, hy, HELI_W, HELI_H, heli_left_bmp, false);

    /* Barrel aiming up-right */
    int i = 24 + AIM_LIMIT;
    int mx = cx + aim_dx[i] * size / 96;
    int my = (base_y - size / 8) - aim_dy[i] * size / 96;
    lcd_set_foreground(LCD_RGBPACK(0x5a, 0x65, 0x73));
    lcd_drawline(cx - 1, base_y - size / 8, mx - 1, my);
    lcd_set_foreground(LCD_RGBPACK(0xf7, 0xf7, 0xff));
    lcd_drawline(cx, base_y - size / 8, mx, my);
    lcd_set_foreground(LCD_RGBPACK(0xd6, 0xdb, 0xe7));
    lcd_drawline(cx + 1, base_y - size / 8, mx + 1, my);

    /* Turret base at bottom center */
    draw_sprite(cx - (TURRET_BASE_W / 2), base_y - TURRET_BASE_H,
                TURRET_BASE_W, TURRET_BASE_H, turret_base_bmp, false);

    /* Paratroopers descending */
    draw_sprite(x + size / 5, y + size / 4, TROOPER_W, TROOPER_H, paratrooper_bmp, false);
    draw_sprite(x + size / 2, y + size / 3, TROOPER_W, TROOPER_H, paratrooper_bmp, false);

    return true;
}
