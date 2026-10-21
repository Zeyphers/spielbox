/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * The mobs. Each one decides what it wants every few seconds -- or every
 * frame once it has seen the player -- and walks there with the same body
 * physics the player has, jumping when a block is in the way.
 ****************************************************************************/

#include <string.h>
#include "games/craft/craft_mob.h"
#include "games/craft/craft_world.h"
#include "games/craft/craft_block.h"
#include "games/craft/craft_tex.h"

#define SPAWN_EVERY     150         /* ticks between spawn attempts */
#define NEAR_PIGS       5
#define NEAR_MONSTERS   6
#define DESPAWN         INT2FIX(72)
#define SIGHT           INT2FIX(16)
#define JUMP            (FIX_ONE * 84 / 10)

static struct cr_mob mobs[MAX_MOBS];
static int spawn_ticks;

void cr_mobs_clear(void)
{
    memset(mobs, 0, sizeof(mobs));
    spawn_ticks = 0;
}

static void body_for(struct cr_mob *m)
{
    switch (m->kind)
    {
        case MOB_PIG:
            m->body.half = FIX_ONE * 45 / 100;
            m->body.height = FIX_ONE * 9 / 10;
            m->health = 10;
            break;
        case MOB_ZOMBIE:
            m->body.half = FIX_ONE * 3 / 10;
            m->body.height = FIX_ONE * 195 / 100;
            m->health = 20;
            break;
        default:
            m->body.half = FIX_ONE * 3 / 10;
            m->body.height = FIX_ONE * 17 / 10;
            m->health = 20;
            break;
    }
}

static int count_near(const struct cr_player *pl, bool monsters)
{
    int i, n = 0;
    for (i = 0; i < MAX_MOBS; i++)
        if (mobs[i].kind && (mobs[i].kind != MOB_PIG) == monsters)
            n++;
    (void)pl;
    return n;
}

/* A cell a mob could stand in: room for its body, ground under its feet,
 * and the right light for its kind. */
static bool spawn_spot(int kind, int x, int y, int z, int sky)
{
    int below = cw_get(x, y - 1, z), l;

    if (!(cr_blocks[below].flags & BF_SOLID) || below == B_LEAVES
        || below == B_BIRCH_LEAVES || below == B_BORDER)
        return false;
    if (cw_get(x, y, z) != B_AIR || cw_get(x, y + 1, z) != B_AIR)
        return false;
    l = cw_light_at(cw_idx(x, y, z), sky);
    if (kind == MOB_PIG)
        return below == B_GRASS && l >= 9;
    return l < 7;
}

static void try_spawn(const struct cr_player *pl, bool monster, int sky,
                      uint32_t *rs)
{
    int a = cr_rand_n(rs, ANG_FULL), r = 18 + cr_rand_n(rs, 14);
    int x = FIX2INT(pl->body.x + cr_sin(a) * r);
    int z = FIX2INT(pl->body.z + cr_cos(a) * r);
    int kind = monster ? (cr_rand_n(rs, 3) ? MOB_ZOMBIE : MOB_CREEPER)
                       : MOB_PIG;
    int i, y, tries;

    if (x < 2 || z < 2 || x >= cw.size - 2 || z >= cw.size - 2)
        return;

    /* The surface first, then a few guesses below it for caves. */
    y = cw_top(x, z) + 1;
    for (tries = 0; tries < 6; tries++)
    {
        if (y > 0 && y < CW_H - 2 && spawn_spot(kind, x, y, z, sky))
            break;
        if (!monster)
            return;
        y = 2 + cr_rand_n(rs, cw_top(x, z) > 3 ? cw_top(x, z) - 2 : 1);
    }
    if (tries == 6)
        return;

    for (i = 0; i < MAX_MOBS; i++)
        if (!mobs[i].kind)
        {
            struct cr_mob *m = &mobs[i];
            memset(m, 0, sizeof(*m));
            m->kind = kind;
            body_for(m);
            m->body.x = INT2FIX(x) + FIX_HALF;
            m->body.z = INT2FIX(z) + FIX_HALF;
            m->body.y = INT2FIX(y);
            m->body.fall_from = m->body.y;
            m->yaw = cr_rand_n(rs, ANG_FULL);
            return;
        }
}

static void wander(struct cr_mob *m, uint32_t *rs)
{
    if (m->think > 0)
        return;
    m->think = 150 + cr_rand_n(rs, 350);
    m->walking = cr_rand_n(rs, 3) != 0;
    m->fleeing = false;
    m->yaw = cr_rand_n(rs, ANG_FULL);
}

void cr_mobs_update(const struct cr_player *pl, int dt, bool spawn,
                    bool hostile, uint32_t *rs, struct cr_mob_events *ev)
{
    int sky = cr_sky_level(cw.ticks), i;

    memset(ev, 0, sizeof(*ev));

    spawn_ticks -= dt;
    if (spawn && spawn_ticks <= 0)
    {
        spawn_ticks = SPAWN_EVERY;
        if (count_near(pl, false) < NEAR_PIGS && cr_rand_n(rs, 3) == 0)
            try_spawn(pl, false, sky, rs);
        if (hostile && count_near(pl, true) < NEAR_MONSTERS)
            try_spawn(pl, true, sky, rs);
    }

    for (i = 0; i < MAX_MOBS; i++)
    {
        struct cr_mob *m = &mobs[i];
        fix dx, dz, dist, speed = 0, landed;
        bool sees, blocked;

        if (!m->kind)
            continue;

        dx = pl->body.x - m->body.x;
        dz = pl->body.z - m->body.z;
        if (iabs(dx) > DESPAWN || iabs(dz) > DESPAWN
            || (!hostile && m->kind != MOB_PIG))
        {
            m->kind = MOB_NONE;
            continue;
        }
        dist = cr_sqrt(fmul(dx, dx) + fmul(dz, dz));
        sees = hostile && pl->health > 0 && dist < SIGHT
               && iabs(pl->body.y - m->body.y) < INT2FIX(6);

        m->think -= dt;
        if (m->hurt > 0)
            m->hurt -= dt;
        if (m->cooldown > 0)
            m->cooldown -= dt;

        switch (m->kind)
        {
            case MOB_PIG:
                wander(m, rs);
                if (m->walking)
                    speed = m->fleeing ? FIX_ONE * 45 / 10 : FIX_ONE * 3 / 2;
                break;

            case MOB_ZOMBIE:
                if (sees)
                {
                    m->yaw = cr_atan2(dx, dz);
                    speed = FIX_ONE * 26 / 10;
                    if (dist < FIX_ONE * 13 / 10 && m->cooldown <= 0)
                    {
                        ev->damage += 3;
                        m->cooldown = 100;
                    }
                }
                else
                {
                    wander(m, rs);
                    if (m->walking)
                        speed = FIX_ONE;
                }
                /* Zombies burn in open daylight. */
                if (sky > 11 && cw_inside(FIX2INT(m->body.x),
                                          FIX2INT(m->body.y) + 1,
                                          FIX2INT(m->body.z))
                    && (cw.light[cw_idx(FIX2INT(m->body.x),
                                        FIX2INT(m->body.y) + 1,
                                        FIX2INT(m->body.z))] >> 4) == 15
                    && m->cooldown <= 0)
                {
                    m->health -= 2;
                    m->hurt = 20;
                    m->cooldown = 50;
                }
                break;

            case MOB_CREEPER:
                if (sees && (dist < INT2FIX(3) || m->fuse > 0))
                {
                    m->fuse += dt;
                    if (dist > INT2FIX(5))
                        m->fuse = 0;
                    if (m->fuse >= 150)
                    {
                        ev->boom = true;
                        ev->boom_x = m->body.x;
                        ev->boom_y = m->body.y + FIX_HALF;
                        ev->boom_z = m->body.z;
                        m->kind = MOB_NONE;
                        continue;
                    }
                }
                else if (sees)
                {
                    m->yaw = cr_atan2(dx, dz);
                    speed = FIX_ONE * 22 / 10;
                }
                else
                {
                    wander(m, rs);
                    if (m->walking)
                        speed = FIX_ONE;
                    /* Creepers give up when the sun comes back. */
                    if (sky > 11 && cr_rand_n(rs, 2000) < dt)
                        m->kind = MOB_NONE;
                }
                break;
        }

        blocked = cr_body_move(&m->body,
                               fmul(fmul(cr_sin(m->yaw), speed), dt * 655),
                               fmul(fmul(cr_cos(m->yaw), speed), dt * 655),
                               dt, false, &landed);
        if (blocked && m->body.on_ground)
            m->body.vy = JUMP;
        if (m->body.in_water && m->body.vy < FIX_ONE * 2)
            m->body.vy = FIX_ONE * 2;
        if (blocked && !sees && m->kind != MOB_PIG)
            m->think = 0;
        if (landed > INT2FIX(3))
            m->health -= FIX2INT(landed) - 3;
        if (m->body.in_lava)
            m->health -= dt / 5 + 1;
        if (m->health <= 0 || m->body.y < 0)
            m->kind = MOB_NONE;
    }
}

int cr_mob_pick(fix x, fix y, fix z, fix dx, fix dy, fix dz, fix reach,
                fix *dist)
{
    int i, best = -1;
    fix best_t = reach;

    for (i = 0; i < MAX_MOBS; i++)
    {
        const struct cr_mob *m = &mobs[i];
        fix lo[3], hi[3], o[3] = { x, y, z }, d[3] = { dx, dy, dz };
        fix tmin = 0, tmax = best_t;
        int k;

        if (!m->kind)
            continue;
        lo[0] = m->body.x - m->body.half;
        hi[0] = m->body.x + m->body.half;
        lo[1] = m->body.y;
        hi[1] = m->body.y + m->body.height;
        lo[2] = m->body.z - m->body.half;
        hi[2] = m->body.z + m->body.half;

        for (k = 0; k < 3; k++)
        {
            fix t1, t2;
            if (iabs(d[k]) < 16)
            {
                if (o[k] < lo[k] || o[k] > hi[k])
                    break;
                continue;
            }
            t1 = fdiv(lo[k] - o[k], d[k]);
            t2 = fdiv(hi[k] - o[k], d[k]);
            if (t1 > t2)
            {
                fix s = t1;
                t1 = t2;
                t2 = s;
            }
            if (t1 > tmin)
                tmin = t1;
            if (t2 < tmax)
                tmax = t2;
            if (tmin > tmax)
                break;
        }
        if (k == 3)
        {
            best = i;
            best_t = tmin;
        }
    }
    *dist = best_t;
    return best;
}

static void knock(struct cr_mob *m, fix fx, fix fz, fix strength)
{
    fix dx = m->body.x - fx, dz = m->body.z - fz, landed;
    fix len = cr_sqrt(fmul(dx, dx) + fmul(dz, dz));

    if (len < FIX_ONE / 16)
        return;
    dx = fmul(fdiv(dx, len), strength);
    dz = fmul(fdiv(dz, len), strength);
    cr_body_move(&m->body, dx, dz, 0, false, &landed);
    m->body.vy = FIX_ONE * 5;
}

int cr_mob_hit(int i, int damage, fix x, fix z, uint32_t *rs, int *count)
{
    struct cr_mob *m = &mobs[i];
    int kind = m->kind;

    *count = 0;
    if (!kind || m->hurt > 10)
        return 0;

    m->health -= damage;
    m->hurt = 30;
    knock(m, x, z, FIX_ONE * 6 / 10);

    if (kind == MOB_PIG)
    {
        m->fleeing = m->walking = true;
        m->think = 300;
        m->yaw = cr_atan2(m->body.x - x, m->body.z - z);
    }

    if (m->health > 0)
        return 0;

    m->kind = MOB_NONE;
    switch (kind)
    {
        case MOB_PIG:
            *count = 1 + cr_rand_n(rs, 3);
            return I_PORK;
        case MOB_ZOMBIE:
            *count = cr_rand_n(rs, 3);
            return *count ? I_FLESH : 0;
        default:
            *count = cr_rand_n(rs, 3);
            return *count ? I_GUNPOWDER : 0;
    }
}

void cr_mobs_blast(fix x, fix y, fix z, fix radius)
{
    int i;

    for (i = 0; i < MAX_MOBS; i++)
    {
        struct cr_mob *m = &mobs[i];
        fix dx, dy, dz, d;
        if (!m->kind)
            continue;
        dx = m->body.x - x;
        dy = m->body.y - y;
        dz = m->body.z - z;
        d = cr_sqrt(fmul(dx, dx) + fmul(dy, dy) + fmul(dz, dz));
        if (d >= radius)
            continue;
        m->health -= FIX2INT(fmul(FIX_ONE - fdiv(d, radius), INT2FIX(16)));
        m->hurt = 30;
        knock(m, x, z, FIX_ONE);
        if (m->health <= 0)
            m->kind = MOB_NONE;
    }
}

int cr_mob_sprites(struct cr_sprite *out, int max)
{
    int i, n = 0;

    for (i = 0; i < MAX_MOBS && n < max; i++)
    {
        const struct cr_mob *m = &mobs[i];
        if (!m->kind)
            continue;
        out[n].x = m->body.x;
        out[n].y = m->body.y;
        out[n].z = m->body.z;
        out[n].height = INT2FIX(2);
        out[n].id = m->kind == MOB_PIG ? SPR_PIG
                  : m->kind == MOB_ZOMBIE ? SPR_ZOMBIE : SPR_CREEPER;
        out[n].flash = m->hurt > 0 || (m->fuse > 0 && (m->fuse / 15) & 1);
        n++;
    }
    return n;
}
