/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * PodCraft's screen: memory, the controls, the rules of play and the loop
 * that runs them.
 *
 * The controls are built around one thumb on a click wheel. The wheel
 * turns, or after a tap of Play tilts the view up and down. Menu walks --
 * held, or toggled on with a tap so the thumb is free to steer. Select
 * places on a tap and mines on a hold. Left and Right change the hotbar
 * slot on a tap and step sideways on a hold. Walking into a step climbs it,
 * so there is no jump button to find; Select with nothing in reach jumps.
 *
 * A tap is anything released within a quarter second. Presses and
 * releases are read from the button queue rather than sampled, so a tap
 * that starts and ends between two frames still counts.
 *
 * Parts, in order:
 *   - memory and files
 *   - input
 *   - acting on the world
 *   - the player's turn
 *   - the world's turn
 *   - the loop
 *   - the screen
 ****************************************************************************/

#include "games/game_quit.h"
#include <stdio.h>
#include <string.h>
#include "string-extra.h"
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "lcd.h"
#include "font.h"
#include "button.h"
#include "backlight.h"
#include "file.h"
#include "dir.h"
#include "core_alloc.h"
#include "audio.h"
#include "settings/settings.h"
#include "system/activity.h"
#include "system/shutdown.h"
#include "draw/viewport.h"
#include "widgets/splash.h"
#include "root_menu.h"
#include "games/craft/craft.h"
#include "games/craft/craft_game.h"
#include "games/craft/craft_world.h"
#include "games/craft/craft_block.h"
#include "games/craft/craft_mob.h"
#include "games/craft/craft_recipe.h"

#define SAVE_VERSION    1
#define SETTINGS_VER    2
#define TAP_TICKS       (HZ / 4)
#define AUTOSAVE_TICKS  (HZ * 60 * 10)
#define JUMP_SPEED      (FIX_ONE * 84 / 10)
#define MAX_FUSES       8
#define RANDOM_TICKS    32

struct cr_game cg;
struct cr_settings crs;
struct cr_art *cart;
const int cr_distances[4] = { 16, 24, 32, 48 };

static int mem_handle;
static uint8_t *world_mem;
static uint16_t *zbuf, *backdrop_buf;
static int max_bits;
static bool world_ready;
static bool usb_seen;           /* a screen opened from play met USB */

/** memory and files **/

static void prefs_default(void)
{
    memset(&crs, 0, sizeof(crs));
    crs.version = SETTINGS_VER;
    crs.detail = 0;
    crs.distance = 1;
    crs.turn = 3;
    crs.autojump = 1;
    crs.mobs = 1;
}

static void prefs_load(void)
{
    int fd = open(CRAFT_SETTINGS, O_RDONLY);

    prefs_default();
    if (fd < 0)
        return;
    if (read(fd, &crs, sizeof(crs)) != sizeof(crs) || crs.version != SETTINGS_VER
        || crs.detail > 2 || crs.distance > 3 || crs.turn < 1 || crs.turn > 5)
        prefs_default();
    close(fd);
}

static void prefs_save(void)
{
    int fd = open(CRAFT_SETTINGS, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return;
    write(fd, &crs, sizeof(crs));
    close(fd);
}

bool craft_save(void)
{
    struct cr_saved s;

    memset(&s, 0, sizeof(s));
    s.version = SAVE_VERSION;
    s.pl = cg.pl;
    s.creative = cg.creative;
    s.fuel = cg.fuel;
    return cw_save(CRAFT_WORLD, &s, sizeof(s));
}

void craft_emergency_save(void *unused)
{
    (void)unused;
    if (world_ready)
        craft_save();
    prefs_save();
}

static long total_bytes(int bits)
{
    return sizeof(struct cr_art) + 16
         + CR_MAX_W * CR_MAX_H * sizeof(uint16_t)
         + LCD_WIDTH * LCD_HEIGHT * sizeof(uint16_t)
         + cw_bytes(bits) + 16;
}

static bool mem_take(void)
{
    uint8_t *p;
    int bits;

    /* The playback buffer keeps nearly all of core until it is handed back,
     * playing or paused alike. */
    audio_hard_stop();

    for (bits = 8; bits >= 7; bits--)
    {
        long need = total_bytes(bits);
        if ((long)core_allocatable() < need + 512 * 1024)
            continue;
        mem_handle = core_alloc(need);
        if (mem_handle > 0)
        {
            max_bits = bits;
            break;
        }
    }
    if (mem_handle <= 0)
        return false;

    p = core_get_data_pinned(mem_handle);
    p = (uint8_t *)(((uintptr_t)p + 15) & ~(uintptr_t)15);
    cart = (struct cr_art *)p;
    p += sizeof(struct cr_art);
    zbuf = (uint16_t *)p;
    p += CR_MAX_W * CR_MAX_H * sizeof(uint16_t);
    backdrop_buf = (uint16_t *)p;
    p += LCD_WIDTH * LCD_HEIGHT * sizeof(uint16_t);
    world_mem = (uint8_t *)(((uintptr_t)p + 15) & ~(uintptr_t)15);
    return true;
}

static void mem_give_back(void)
{
    if (mem_handle > 0)
    {
        core_put_data_pinned(core_get_data(mem_handle));
        core_free(mem_handle);
    }
    mem_handle = 0;
}

/** input **/

enum { KEY_MENU, KEY_PLAY, KEY_SELECT, KEY_LEFT, KEY_RIGHT, KEY_COUNT };

static const long key_bits[KEY_COUNT] =
{
    BUTTON_MENU, BUTTON_PLAY, BUTTON_SELECT, BUTTON_LEFT, BUTTON_RIGHT,
};

static struct
{
    bool down;
    bool held;          /* down past a tap */
    long since;
} keys[KEY_COUNT];

static int wheel_last = -1;

/* What a frame's input asks for beyond moving. */
enum
{
    WANT_NOTHING = 0,
    WANT_PAUSE,
    WANT_USB,
};

static void keys_clear(void)
{
    memset(keys, 0, sizeof(keys));
    wheel_last = -1;
    button_clear_queue();
}

static void hotbar_step(int d)
{
    const struct cr_slot *s;

    cg.pl.sel = (cg.pl.sel + HOTBAR + d) % HOTBAR;
    s = &cg.pl.inv[cg.pl.sel];
    if (s->count)
        hud_toast(cr_item_name(s->id));
    cg.mine_idx = -1;
}

static void use_or_place(void);

static void key_released(int k)
{
    bool tap = !keys[k].held;

    keys[k].down = keys[k].held = false;
    if (!tap)
        return;

    switch (k)
    {
        case KEY_MENU:
            cg.autowalk = !cg.autowalk;
            break;
        case KEY_PLAY:
            cg.tilt = !cg.tilt;
            break;
        case KEY_SELECT:
            use_or_place();
            break;
        case KEY_LEFT:
            hotbar_step(-1);
            break;
        case KEY_RIGHT:
            hotbar_step(1);
            break;
    }
}

/* Drains the button queue; returns the wheel's movement in clicks (96 to
 * the turn) and what else was asked for. */
static int read_input(int *clicks)
{
    long b, status;
    int k, want = WANT_NOTHING;

    *clicks = 0;
    while ((b = button_get(false)) != BUTTON_NONE)
    {
        if (IS_SYSEVENT(b))
        {
            if (default_event_handler_ex(b, craft_emergency_save, NULL)
                == SYS_USB_CONNECTED)
                return WANT_USB;
            continue;
        }
        if (b & (BUTTON_SCROLL_FWD | BUTTON_SCROLL_BACK))
        {
#ifndef HAVE_WHEEL_POSITION
            /* One event is four clicks of the wheel. */
            *clicks += (b & BUTTON_SCROLL_FWD) ? 4 : -4;
#endif
            continue;
        }
        if (b & BUTTON_REPEAT)
            continue;
        for (k = 0; k < KEY_COUNT; k++)
        {
            if (!(b & key_bits[k]))
                continue;
            if (b & BUTTON_REL)
            {
                if (keys[k].down)
                    key_released(k);
            }
            else if (!keys[k].down)
            {
                keys[k].down = true;
                keys[k].held = false;
                keys[k].since = current_tick;
            }
        }
    }

#ifdef HAVE_WHEEL_POSITION
    /* The wheel's own position, read every frame, is exact however fast it
     * turns; scroll events are dropped once one is waiting. */
    {
        int pos = wheel_status();
        if (pos >= 0 && wheel_last >= 0)
        {
            int d = pos - wheel_last;
            if (d > 48)
                d -= 96;
            else if (d < -48)
                d += 96;
            *clicks += d;
        }
        wheel_last = pos;
    }
#endif

    /* A release the queue dropped. */
    status = button_status();
    for (k = 0; k < KEY_COUNT; k++)
    {
        if (keys[k].down && !(status & key_bits[k]))
            key_released(k);
        if (keys[k].down && !keys[k].held
            && TIME_AFTER(current_tick, keys[k].since + TAP_TICKS))
        {
            keys[k].held = true;
            if (k == KEY_PLAY)
                want = WANT_PAUSE;
        }
    }
    return want;
}

static void look(int clicks)
{
    static const int per_click[6] = { 0, 4, 6, 8, 11, 14 };
    int d = clicks * per_click[crs.turn];

    /* A fast spin turns further than a slow one. */
    if (iabs(clicks) > 6)
        d = d * 3 / 2;

    if (cg.tilt)
    {
        cg.pl.pitch += (crs.invert ? -d : d) * 3 / 4;
        cg.pl.pitch = clampi(cg.pl.pitch, -ANG_QUARTER + 16,
                             ANG_QUARTER - 16);
    }
    else
        cg.pl.yaw = (cg.pl.yaw + d) & ANG_MASK;
}

/** acting on the world **/

static struct
{
    int x, y, z, ticks;
} fuses[MAX_FUSES];

static fix eye_y(void)
{
    return cg.pl.body.y + PL_EYE;
}

static void damage(int n)
{
    if (cg.creative || n <= 0)
        return;
    cg.pl.health -= n;
    cg.pl.hurt = 30;
}

static bool holds_up(int b)
{
    return (cr_blocks[b].flags & BF_SOLID) && cr_blocks[b].render != RK_CROSS;
}

static void light_fuse(int x, int y, int z, int ticks)
{
    int i;
    for (i = 0; i < MAX_FUSES; i++)
        if (fuses[i].ticks > 0 && fuses[i].x == x && fuses[i].y == y
            && fuses[i].z == z)
            return;
    for (i = 0; i < MAX_FUSES; i++)
        if (fuses[i].ticks <= 0)
        {
            fuses[i].x = x;
            fuses[i].y = y;
            fuses[i].z = z;
            fuses[i].ticks = ticks;
            return;
        }
}

static void explode(fix ex, fix ey, fix ez, int r)
{
    int cx = FIX2INT(ex), cy = FIX2INT(ey), cz = FIX2INT(ez), x, y, z;
    fix dx, dy, dz, d;

    for (x = cx - r; x <= cx + r; x++)
        for (z = cz - r; z <= cz + r; z++)
            for (y = cy - r; y <= cy + r; y++)
            {
                int b = cw_get(x, y, z), dd;
                dd = (x - cx) * (x - cx) + (y - cy) * (y - cy)
                     + (z - cz) * (z - cz);
                if (dd > r * r + (int)(cr_hash3(x, y, z, cw.seed) & 1))
                    continue;
                if (b == B_AIR || b == B_BEDROCK || b == B_BORDER
                    || b == B_WATER || b == B_LAVA || b == B_OBSIDIAN)
                    continue;
                if (b == B_TNT)
                {
                    light_fuse(x, y, z, 30 + cr_rand_n(&cg.rs, 40));
                    continue;
                }
                cw_set(x, y, z, B_AIR);
            }

    cr_mobs_blast(ex, ey, ez, INT2FIX(r * 2));

    dx = cg.pl.body.x - ex;
    dy = cg.pl.body.y + FIX_ONE - ey;
    dz = cg.pl.body.z - ez;
    d = cr_sqrt(fmul(dx, dx) + fmul(dy, dy) + fmul(dz, dz));
    if (d < INT2FIX(r * 2))
    {
        damage(FIX2INT(fmul(FIX_ONE - d / (r * 2), INT2FIX(18))));
        cg.pl.body.vy += FIX_ONE * 6;
    }
    hud_toast("BOOM!");
}

/* A block's remains, into the inventory. */
static void collect(int b, bool harvest)
{
    int drop = cr_blocks[b].drop, n = 1;

    if (cg.creative || !harvest)
        return;
    if (b == B_LEAVES || b == B_BIRCH_LEAVES)
    {
        uint32_t r = cr_rand_n(&cg.rs, 100);
        drop = r < 6 ? B_SAPLING : (r < 8 && b == B_LEAVES) ? I_APPLE : 0;
    }
    if (!drop)
        return;
    if (cr_inv_add(&cg.pl, drop, n))
        hud_toast("Inventory full");
}

static void break_block(int x, int y, int z)
{
    int b = cw_get(x, y, z), i;
    bool harvest;
    static const int8_t side[5][3] = {
        { 0, 1, 0 }, { 1, 0, 0 }, { -1, 0, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };

    cr_break_ms(b, cg.pl.inv[cg.pl.sel].count ? cg.pl.inv[cg.pl.sel].id : 0,
                &harvest);
    cw_set(x, y, z, B_AIR);
    collect(b, harvest);
    if (!cg.creative)
        cr_inv_wear(&cg.pl);

    /* Water next to the hole runs into it. */
    for (i = 0; i < 5; i++)
        if (cw_get(x + side[i][0], y + side[i][1], z + side[i][2]) == B_WATER)
        {
            cw_set(x, y, z, B_WATER);
            break;
        }
    cg.mine_idx = -1;
    cg.mine_ms = 0;
}

static void attack(void)
{
    const struct cr_slot *s = &cg.pl.inv[cg.pl.sel];
    int id = s->count ? s->id : 0, dmg = 1, drop, n;

    if (cg.attack_ticks > 0)
        return;
    cg.attack_ticks = 40;

    if (cr_tool_kind(id) == TOOL_SWORD)
        dmg = 3 + cr_tool_tier(id);
    else if (cr_is_tool(id))
        dmg = 1 + cr_tool_tier(id);
    if (cg.creative)
        dmg = 100;

    drop = cr_mob_hit(cg.mob_target, dmg, cg.pl.body.x, cg.pl.body.z, &cg.rs,
                      &n);
    if (cr_is_tool(id) && !cg.creative)
        cr_inv_wear(&cg.pl);
    if (drop && n && !cg.creative)
        cr_inv_add(&cg.pl, drop, n);
}

static void jump(void)
{
    if (cg.pl.flying)
        return;
    if (cg.pl.body.on_ground)
        cg.pl.body.vy = JUMP_SPEED;
    else if (cg.pl.body.in_water)
        cg.pl.body.vy = FIX_ONE * 4;
}

static void place(int id)
{
    const struct cr_pick *p = &cg.pick;
    int cur = cw_get(p->nx, p->ny, p->nz);
    const struct cr_block_def *d = &cr_blocks[id];
    struct cr_body *b = &cg.pl.body;
    struct cr_body cell;

    if (!cw_inside(p->nx, p->ny, p->nz) || p->ny >= CW_H - 1)
        return;
    if (cur != B_AIR && cur != B_WATER && cur != B_LAVA
        && cur != B_TALL_GRASS)
        return;

    if (d->flags & BF_PLACE_ON)
    {
        int below = cw_get(p->nx, p->ny - 1, p->nz);
        if (id == B_CACTUS ? (below != B_SAND && below != B_CACTUS)
                           : !holds_up(below))
        {
            hud_toast("That needs solid ground");
            return;
        }
    }

    if (d->flags & BF_SOLID)
    {
        /* Would the block be inside the player? */
        memset(&cell, 0, sizeof(cell));
        cell.half = b->half;
        cell.height = b->height;
        cw.blk[cw_idx(p->nx, p->ny, p->nz)] = B_STONE;
        if (!cr_body_fits(&cell, b->x, b->y, b->z))
        {
            /* Straight down under the feet: lift the player onto it, which
             * is how a pillar is built without a jump button. */
            bool under = p->nx == FIX2INT(b->x) && p->nz == FIX2INT(b->z)
                         && p->ny == FIX2INT(b->y);
            fix ny = INT2FIX(p->ny + 1);
            if (!under || !cr_body_fits(&cell, b->x, ny, b->z))
            {
                cw.blk[cw_idx(p->nx, p->ny, p->nz)] = (uint8_t)cur;
                return;
            }
            b->y = ny;
            b->vy = 0;
            b->fall_from = ny;
        }
        cw.blk[cw_idx(p->nx, p->ny, p->nz)] = (uint8_t)cur;
    }

    cw_set(p->nx, p->ny, p->nz, id);
    if (!cg.creative)
        cg.pl.inv[cg.pl.sel].count--;
}

static void open_screen(int which);

static void use_or_place(void)
{
    struct cr_slot *s = &cg.pl.inv[cg.pl.sel];
    int id = s->count ? s->id : 0, b;

    if (cg.mob_target >= 0 && (!cg.pick.hit || cg.mob_dist < cg.pick.dist))
    {
        attack();
        return;
    }

    if (!cg.creative && cr_food_value(id) && cg.pl.food < 20)
    {
        cg.pl.food = clampi(cg.pl.food + cr_food_value(id), 0, 20);
        s->count--;
        hud_toast("Yum!");
        return;
    }

    if (!cg.pick.hit)
    {
        jump();
        return;
    }

    b = cw_get(cg.pick.x, cg.pick.y, cg.pick.z);
    if (b == B_TNT)
    {
        light_fuse(cg.pick.x, cg.pick.y, cg.pick.z, 300);
        hud_toast("TNT lit - run!");
        return;
    }
    if (b == B_TABLE || b == B_FURNACE)
    {
        open_screen(b == B_FURNACE ? 2 : 1);
        return;
    }
    if (id > 0 && id < 64)
        place(id);
}

static void dig(int dt)
{
    const struct cr_pick *p = &cg.pick;
    int idx, b, held;
    bool harvest;

    if (cg.mob_target >= 0 && (!p->hit || cg.mob_dist < p->dist))
    {
        attack();
        return;
    }
    if (!p->hit)
        return;

    idx = cw_idx(p->x, p->y, p->z);
    b = cw.blk[idx];
    held = cg.pl.inv[cg.pl.sel].count ? cg.pl.inv[cg.pl.sel].id : 0;

    if (cg.creative)
    {
        if (cg.attack_ticks <= 0 && cr_blocks[b].hardness != 0xffff)
        {
            break_block(p->x, p->y, p->z);
            cg.attack_ticks = 25;
        }
        return;
    }

    if (idx != cg.mine_idx)
    {
        cg.mine_idx = idx;
        cg.mine_ms = 0;
        cg.mine_need = cr_break_ms(b, held, &harvest);
    }
    if (cg.mine_need < 0)
        return;
    cg.mine_ms += dt * 10;
    if (cg.mine_ms >= cg.mine_need)
        break_block(p->x, p->y, p->z);
}

/** the player's turn **/

static void player_turn(int dt)
{
    struct cr_player *pl = &cg.pl;
    struct cr_body *b = &pl->body;
    int forward = (cg.autowalk || keys[KEY_MENU].down) ? 1 : 0;
    int strafe = (keys[KEY_RIGHT].held ? 1 : 0) - (keys[KEY_LEFT].held ? 1 : 0);
    fix speed, fx = cr_sin(pl->yaw), fz = cr_cos(pl->yaw), mx, mz;
    int left = dt, eye;

    cg.walking = forward || strafe;

    if (pl->flying)
        speed = INT2FIX(9);
    else if (b->in_lava)
        speed = FIX_ONE;
    else if (b->in_water)
        speed = FIX_ONE * 22 / 10;
    else
        speed = FIX_ONE * 43 / 10;

    mx = fmul(fx, speed) * forward + fmul(fz, speed) * strafe;
    mz = fmul(fz, speed) * forward - fmul(fx, speed) * strafe;

    if (pl->flying)
    {
        fix cp = cr_cos(pl->pitch);
        mx = fmul(fx, fmul(speed, cp)) * forward + fmul(fz, speed) * strafe;
        mz = fmul(fz, fmul(speed, cp)) * forward - fmul(fx, speed) * strafe;
        b->vy = fmul(cr_sin(pl->pitch), speed) * forward;
    }
    else if (b->in_water || b->in_lava)
    {
        /* Look where to swim: up, down, or float at the surface. */
        if (forward && pl->pitch > 30)
            b->vy = FIX_ONE * 26 / 10;
        else if (forward && pl->pitch < -30)
            b->vy = -FIX_ONE * 26 / 10;
        else if (pl->head_water && b->vy < FIX_ONE)
            b->vy = FIX_ONE;
        else if (!pl->head_water && b->vy < 0)
            b->vy = 0;
    }

    while (left > 0)
    {
        int step = left > 2 ? 2 : left;
        fix landed;
        bool blocked = cr_body_move(b, mx * step / 100, mz * step / 100, step,
                                    pl->flying, &landed);
        left -= step;

        if (blocked && forward && !pl->flying)
        {
            if (b->in_water || b->in_lava)
                b->vy = FIX_ONE * 45 / 10;
            else if (b->on_ground && crs.autojump
                     && cr_body_fits(b, b->x + fx * 45 / 100,
                                     b->y + FIX_ONE + FIX_ONE / 16,
                                     b->z + fz * 45 / 100)
                     && cr_body_fits(b, b->x, b->y + FIX_ONE + FIX_ONE / 16,
                                     b->z))
                b->vy = JUMP_SPEED;
        }
        if (landed > FIX_ONE * 35 / 10)
            damage(FIX2INT(landed) - 3);
    }

    if (b->y > INT2FIX(CW_H - 3))
    {
        b->y = INT2FIX(CW_H - 3);
        if (b->vy > 0)
            b->vy = 0;
    }
    if (b->y < -INT2FIX(8))
        damage(100);

    if (cg.walking && b->on_ground)
        cg.bob = (cg.bob + dt * 7) & ANG_MASK;

    eye = cw_get(FIX2INT(b->x), FIX2INT(eye_y()), FIX2INT(b->z));
    pl->head_water = eye == B_WATER;

    if (pl->hurt > 0)
        pl->hurt -= dt;
    if (cg.attack_ticks > 0)
        cg.attack_ticks -= dt;

    if (cg.creative)
    {
        pl->health = 20;
        pl->food = 20;
        pl->air = PL_AIR;
        return;
    }

    /* What hurts. */
    pl->harm_ticks += dt;
    if (pl->harm_ticks >= 50)
    {
        pl->harm_ticks = 0;
        if (b->in_lava)
            damage(4);
        else if (cr_body_touches(b, BF_HURTS))
            damage(1);
    }

    if (pl->head_water)
    {
        pl->air -= dt;
        if (pl->air <= -100)
        {
            pl->air = 0;
            damage(2);
        }
    }
    else if (pl->air < PL_AIR)
        pl->air = pl->air + dt * 10 > PL_AIR ? PL_AIR : pl->air + dt * 10;

    /* Hunger: walking and mining make it come sooner. */
    pl->food_ticks += dt + (cg.walking ? dt / 2 : 0)
                      + (keys[KEY_SELECT].held ? dt / 2 : 0);
    if (pl->food_ticks >= 4500)
    {
        pl->food_ticks = 0;
        if (pl->food > 0)
            pl->food--;
    }
    pl->regen_ticks += dt;
    if (pl->food >= 18 && pl->health < 20 && pl->regen_ticks >= 300)
    {
        pl->regen_ticks = 0;
        pl->health++;
        pl->food_ticks += 600;
    }
    else if (pl->food == 0 && pl->regen_ticks >= 400)
    {
        pl->regen_ticks = 0;
        if (pl->health > 1)
            damage(1);
    }
}

/** the world's turn **/

static void random_ticks(void)
{
    int i;

    for (i = 0; i < RANDOM_TICKS; i++)
    {
        int x = FIX2INT(cg.pl.body.x) + cr_rand_n(&cg.rs, 49) - 24;
        int z = FIX2INT(cg.pl.body.z) + cr_rand_n(&cg.rs, 49) - 24;
        int y = 1 + cr_rand_n(&cg.rs, cw.ymax + 1);
        int b = cw_get(x, y, z), above;

        if (b == B_SAPLING)
        {
            if (cr_rand_n(&cg.rs, 12) == 0)
            {
                cw_set(x, y, z, B_AIR);
                if (!cw_grow_tree(x, y, z, &cg.rs))
                    cw_set(x, y, z, B_SAPLING);
            }
        }
        else if (b == B_DIRT)
        {
            above = cw_get(x, y + 1, z);
            if (above == B_AIR && (cw.light[cw_idx(x, y + 1, z)] >> 4) >= 9
                && (cw_get(x + 1, y, z) == B_GRASS
                    || cw_get(x - 1, y, z) == B_GRASS
                    || cw_get(x, y, z + 1) == B_GRASS
                    || cw_get(x, y, z - 1) == B_GRASS))
                cw_set(x, y, z, B_GRASS);
        }
        else if (b == B_GRASS)
        {
            above = cw_get(x, y + 1, z);
            if (cr_blocks[above].flags & BF_OPAQUE)
                cw_set(x, y, z, B_DIRT);
        }
    }
}

static void world_turn(int dt)
{
    struct cr_mob_events ev;
    int i;

    cw.ticks += dt;
    random_ticks();

    for (i = 0; i < MAX_FUSES; i++)
    {
        if (fuses[i].ticks <= 0)
            continue;
        fuses[i].ticks -= dt;
        if (fuses[i].ticks <= 0)
        {
            int x = fuses[i].x, y = fuses[i].y, z = fuses[i].z;
            if (cw_get(x, y, z) == B_TNT)
            {
                cw_set(x, y, z, B_AIR);
                explode(INT2FIX(x) + FIX_HALF, INT2FIX(y) + FIX_HALF,
                        INT2FIX(z) + FIX_HALF, 3);
            }
        }
    }

    cr_mobs_update(&cg.pl, dt, true, crs.mobs && !cg.creative, &cg.rs, &ev);
    damage(ev.damage);
    if (ev.boom)
        explode(ev.boom_x, ev.boom_y, ev.boom_z, 3);
}

static void aim(void)
{
    struct cr_view v;
    fix f[3], r[3], u[3], ey = eye_y();

    memset(&v, 0, sizeof(v));
    v.yaw = cg.pl.yaw;
    v.pitch = cg.pl.pitch;
    cr_view_basis(&v, f, r, u);
    cr_pick_block(cg.pl.body.x, ey, cg.pl.body.z, f[0], f[1], f[2],
                  cg.creative ? PL_REACH + FIX_ONE : PL_REACH, &cg.pick);
    cg.mob_target = cr_mob_pick(cg.pl.body.x, ey, cg.pl.body.z, f[0], f[1],
                                f[2], PL_REACH - FIX_ONE, &cg.mob_dist);
    if (!cg.pick.hit)
        cg.mine_idx = -1;
}

/** the loop **/

static void draw_frame(void)
{
    struct cr_view v;
    struct cr_sprite spr[MAX_MOBS];
    int n, eye;
    static const int scales[3] = { 2, 3, 4 };

    memset(&v, 0, sizeof(v));
    v.x = cg.pl.body.x;
    v.y = eye_y();
    v.z = cg.pl.body.z;
    v.yaw = cg.pl.yaw;
    v.pitch = cg.pl.pitch;
    v.scale = scales[crs.detail];
    v.distance = cr_distances[crs.distance];
    v.target = -1;
    if (cg.pick.hit && !(cg.mob_target >= 0 && cg.mob_dist < cg.pick.dist))
        v.target = cw_idx(cg.pick.x, cg.pick.y, cg.pick.z);
    if (!cg.creative && cg.mine_idx >= 0 && cg.mine_idx == v.target
        && cg.mine_need > 0 && cg.mine_ms > 0)
        v.crack = 1 + cg.mine_ms * 9 / cg.mine_need;
    eye = cw_get(FIX2INT(v.x), FIX2INT(v.y), FIX2INT(v.z));
    v.underwater = eye == B_WATER;
    v.in_lava = eye == B_LAVA;
    v.hurt = cg.pl.hurt > 0 ? (cg.pl.hurt + 3) / 4 : 0;

    cr_render_world(&v, cw.ticks);
    n = cr_mob_sprites(spr, MAX_MOBS);
    cr_render_sprites(&v, spr, n);
    hud_draw(&v);
    lcd_update();
}

static void open_screen(int which)
{
    bool ok;

    ui_backdrop_take(backdrop_buf);
    if (which == 0)
        ok = ui_inventory();
    else
        ok = ui_crafting(which == 2);
    keys_clear();
    if (!ok)
        usb_seen = true;
}

static int hold_pause(void)
{
    ui_backdrop_take(backdrop_buf);
    lcd_setfont(FONT_UI);
    hud_text_center(LCD_HEIGHT / 2 - 8, "Paused - slide Hold off", 0xffff);
    lcd_setfont(FONT_SYSFIXED);
    lcd_update();
    while (button_hold())
    {
        long b = button_get_w_tmo(HZ / 4);
        if (IS_SYSEVENT(b) && default_event_handler_ex(b,
                craft_emergency_save, NULL) == SYS_USB_CONNECTED)
            return WANT_USB;
    }
    keys_clear();
    return WANT_NOTHING;
}

static void respawn(void)
{
    struct cr_body *b = &cg.pl.body;

    b->x = cw.spawn_x;
    b->y = cw.spawn_y;
    b->z = cw.spawn_z;
    b->vy = 0;
    b->fall_from = b->y;
    cg.pl.health = 20;
    cg.pl.food = 20;
    cg.pl.air = PL_AIR;
    cg.pl.hurt = 0;
    cg.pl.flying = false;

    /* The spawn may have been built over since. */
    while (!cr_body_fits(b, b->x, b->y, b->z) && b->y < INT2FIX(CW_H - 3))
        b->y += FIX_ONE;
}

/* Plays until the player asks to leave; returns the enum cr_pause_result
 * that ended it. */
static int play(void)
{
    long last = current_tick, fps_tick = current_tick;
    int frames = 0, result = PAUSE_RESUME;

    cr_mobs_clear();
    memset(fuses, 0, sizeof(fuses));
    cg.tilt = cg.autowalk = false;
    cg.mine_idx = -1;
    cg.toast[0] = '\0';
    cg.autosave_tick = current_tick + AUTOSAVE_TICKS;
    keys_clear();
    world_ready = true;
    usb_seen = false;

    cpu_boost(true);

    for (;;)
    {
        long now = current_tick;
        int dt = clampi((int)(now - last), 1, 10), clicks, want;
        last = now;

        want = read_input(&clicks);
        if (game_quit_requested())
        {
            result = PAUSE_QUIT;        /* saved on the way out */
            break;
        }
        if (usb_seen)
            want = WANT_USB;
        if (want == WANT_USB)
        {
            result = PAUSE_USB;
            break;
        }
        if (button_hold())
        {
            if (hold_pause() == WANT_USB)
            {
                result = PAUSE_USB;
                break;
            }
            last = current_tick;
            continue;
        }
        if (want == WANT_PAUSE)
        {
            ui_backdrop_take(backdrop_buf);
            result = ui_pause();
            keys_clear();
            prefs_save();
            if (result != PAUSE_RESUME)
                break;
            last = current_tick;
            continue;
        }

        look(clicks);
        aim();
        if (keys[KEY_SELECT].held)
            dig(dt);
        else
            cg.mine_idx = -1;
        player_turn(dt);
        world_turn(dt);

        if (cg.pl.health <= 0)
        {
            draw_frame();
            ui_backdrop_take(backdrop_buf);
            if (!ui_death())
            {
                result = PAUSE_USB;
                break;
            }
            respawn();
            keys_clear();
            last = current_tick;
            continue;
        }

        if (TIME_AFTER(current_tick, cg.autosave_tick))
        {
            hud_toast("Saving...");
            draw_frame();
            craft_save();
            cg.autosave_tick = current_tick + AUTOSAVE_TICKS;
            last = current_tick;
        }

        draw_frame();

        frames++;
        if (TIME_AFTER(current_tick, fps_tick + HZ))
        {
            cg.fps = frames;
            frames = 0;
            fps_tick = current_tick;
        }

        /* Never faster than 30fps: the rest belongs to the music. */
        if (current_tick - now < HZ / 30)
            sleep(HZ / 30 - (current_tick - now));
        else
            yield();
    }

    cpu_boost(false);
    return result;
}

/** the screen **/

static void progress(int pct)
{
    ui_progress("Building terrain", pct);
    yield();
}

static void load_progress(int pct)
{
    ui_progress("Loading world", pct);
    yield();
}

static void new_world(int bits)
{
    cw_attach(world_mem, bits);
    cw_generate(current_tick * 2654435761u ^ 0x5eed, progress);
    memset(&cg, 0, sizeof(cg));
    cg.rs = (uint32_t)current_tick | 1;
    cr_player_reset(&cg.pl);
    cg.pl.yaw = ANG_QUARTER / 2;

    /* Something to start with: Survival begins empty-handed. */
    progress(100);
    craft_save();
}

static bool load_world(int bits)
{
    struct cr_saved s;

    cw_attach(world_mem, bits);
    if (!cw_load(CRAFT_WORLD, &s, sizeof(s), load_progress)
        || s.version != SAVE_VERSION)
        return false;
    memset(&cg, 0, sizeof(cg));
    cg.rs = (uint32_t)current_tick | 1;
    cg.pl = s.pl;
    cg.creative = s.creative;
    cg.fuel = s.fuel;
    return true;
}

static void screen_take(void)
{
    struct viewport vp;

    viewportmanager_theme_enable(SCREEN_MAIN, false, &vp);
    lcd_set_backdrop(NULL);
    lcd_setfont(FONT_SYSFIXED);
    if (global_settings.backlight_timeout > 0)
        backlight_set_timeout(0);
    if (global_settings.backlight_timeout_plugged > 0)
        backlight_set_timeout_plugged(0);
}

static void screen_give_back(void)
{
    backlight_set_timeout(global_settings.backlight_timeout);
    backlight_set_timeout_plugged(global_settings.backlight_timeout_plugged);
    lcd_set_drawmode(DRMODE_SOLID);
    lcd_setfont(FONT_UI);
    viewportmanager_theme_undo(SCREEN_MAIN, true);
}

int podcraft_screen(void)
{
    bool usb = false;

    cr_math_init();
    if (!mem_take())
    {
        splash(HZ * 2, "Not enough memory for PodCraft");
        return GO_TO_PREVIOUS;
    }

    push_current_activity(ACTIVITY_PODCRAFT);
    screen_take();
    mkdir(CRAFT_DIR);
    prefs_load();
    cr_tex_build(cart);
    cr_render_init(cart, zbuf);
    world_ready = false;

    while (!usb)
    {
        int saved = cw_file_bits(CRAFT_WORLD);
        int choice = ui_title(saved && saved <= max_bits, max_bits >= 8);
        int result;

        if (choice == -2)
        {
            usb = true;
            break;
        }
        if (choice == -1)
            break;

        if (choice == 0)
        {
            if (!load_world(saved))
            {
                splash(HZ * 2, "The saved world could not be read");
                continue;
            }
        }
        else
        {
            new_world(choice == 2 ? 8 : 7);
            cg.creative = false;
        }

        if (!crs.seen_help)
        {
            ui_backdrop_take(backdrop_buf);
            if (!ui_help())
            {
                usb = true;
                break;
            }
            crs.seen_help = 1;
            prefs_save();
        }

        do
        {
            result = play();
            if (result == PAUSE_NEW_WORLD)
            {
                int bits = ui_new_world(max_bits >= 8);
                if (bits < 0)
                    result = PAUSE_USB;
                else if (bits > 0)
                {
                    bool creative = cg.creative;
                    new_world(bits);
                    cg.creative = creative;
                }
            }
        } while (result == PAUSE_NEW_WORLD);

        if (result == PAUSE_QUIT)
        {
            ui_progress("Saving", 50);
            craft_save();
        }
        world_ready = false;
        if (result == PAUSE_USB)
            usb = true;
        if (game_quit_requested())
            break;
    }

    prefs_save();
    screen_give_back();
    pop_current_activity();
    mem_give_back();
    return GO_TO_PREVIOUS;
}
