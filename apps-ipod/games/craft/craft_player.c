/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Moving boxes through the block grid, finding what the crosshair is on,
 * and the inventory's bookkeeping.
 *
 * A body moves one axis at a time and no more than a quarter block per
 * step, so it can never pass through a block however fast it falls; when a
 * step would overlap something it is put flush against the face instead.
 ****************************************************************************/

#include <string.h>
#include "games/craft/craft_player.h"
#include "games/craft/craft_world.h"
#include "games/craft/craft_block.h"

#define GRAVITY     INT2FIX(28)     /* blocks per second squared */
#define TERMINAL    INT2FIX(40)
#define QUARTER     (FIX_ONE / 4)

static bool solid(int x, int y, int z)
{
    return (cr_blocks[cw_get(x, y, z)].flags & BF_SOLID) != 0;
}

bool cr_body_fits(const struct cr_body *b, fix x, fix y, fix z)
{
    int x0 = FIX2INT(x - b->half), x1 = FIX2INT(x + b->half - 1);
    int y0 = FIX2INT(y), y1 = FIX2INT(y + b->height - 1);
    int z0 = FIX2INT(z - b->half), z1 = FIX2INT(z + b->half - 1);
    int i, j, k;

    for (i = x0; i <= x1; i++)
        for (k = z0; k <= z1; k++)
            for (j = y0; j <= y1; j++)
                if (solid(i, j, k))
                    return false;
    return true;
}

bool cr_body_touches(const struct cr_body *b, int flags)
{
    const fix e = FIX_ONE / 16;
    int x0 = FIX2INT(b->x - b->half - e), x1 = FIX2INT(b->x + b->half + e);
    int y0 = FIX2INT(b->y - e), y1 = FIX2INT(b->y + b->height);
    int z0 = FIX2INT(b->z - b->half - e), z1 = FIX2INT(b->z + b->half + e);
    int i, j, k;

    for (i = x0; i <= x1; i++)
        for (k = z0; k <= z1; k++)
            for (j = y0; j <= y1; j++)
                if (cr_blocks[cw_get(i, j, k)].flags & flags)
                    return true;
    return false;
}

/* One axis: 0 x, 1 y, 2 z. True if something stopped it. */
static bool slide(struct cr_body *b, int axis, fix d)
{
    while (d)
    {
        fix s = d > QUARTER ? QUARTER : d < -QUARTER ? -QUARTER : d;
        fix p[3] = { b->x, b->y, b->z }, lead, snap;

        p[axis] += s;
        if (cr_body_fits(b, p[0], p[1], p[2]))
        {
            b->x = p[0];
            b->y = p[1];
            b->z = p[2];
            d -= s;
            continue;
        }

        /* Flush against the face of the cell the leading edge entered. */
        if (axis == 1)
            snap = s > 0 ? INT2FIX(FIX2INT(b->y + b->height + s))
                           - b->height - 1
                         : INT2FIX(FIX2INT(b->y + s) + 1);
        else
        {
            fix c = axis == 0 ? b->x : b->z;
            lead = s > 0 ? c + b->half + s : c - b->half + s;
            snap = s > 0 ? INT2FIX(FIX2INT(lead)) - b->half - 1
                         : INT2FIX(FIX2INT(lead) + 1) + b->half;
        }
        p[axis] = snap;
        if ((s > 0 ? snap >= (axis == 0 ? b->x : axis == 1 ? b->y : b->z)
                   : snap <= (axis == 0 ? b->x : axis == 1 ? b->y : b->z))
            && cr_body_fits(b, p[0], p[1], p[2]))
        {
            b->x = p[0];
            b->y = p[1];
            b->z = p[2];
        }
        return true;
    }
    return false;
}

static int block_at(fix x, fix y, fix z)
{
    return cw_get(FIX2INT(x), FIX2INT(y), FIX2INT(z));
}

bool cr_body_move(struct cr_body *b, fix dx, fix dz, int dt, bool fly,
                  fix *landed)
{
    fix dy;
    bool hit, wet;
    int mid;

    *landed = 0;

    if (!fly)
    {
        if (b->in_water || b->in_lava)
        {
            /* Water holds a body up: it sinks slowly, and whatever speed
             * it brought in bleeds away. */
            b->vy -= GRAVITY / 6 * dt / 100;
            b->vy -= b->vy * dt / 25;
            if (b->vy < -INT2FIX(2))
                b->vy = -INT2FIX(2);
        }
        else
            b->vy -= GRAVITY * dt / 100;
        if (b->vy < -TERMINAL)
            b->vy = -TERMINAL;
    }

    dy = b->vy * dt / 100;
    hit = slide(b, 0, dx);
    hit |= slide(b, 2, dz);

    if (slide(b, 1, dy))
    {
        if (dy < 0)
            b->on_ground = true;
        b->vy = 0;
    }
    else
        b->on_ground = false;

    mid = block_at(b->x, b->y + b->height / 2, b->z);
    wet = block_at(b->x, b->y + FIX_ONE / 8, b->z) == B_WATER
          || mid == B_WATER;
    b->in_lava = block_at(b->x, b->y + FIX_ONE / 8, b->z) == B_LAVA
                 || mid == B_LAVA;
    b->in_water = wet;

    if (fly || wet || b->in_lava)
        b->fall_from = b->y;
    else if (b->on_ground)
    {
        *landed = b->fall_from - b->y;
        b->fall_from = b->y;
    }
    else if (b->y > b->fall_from)
        b->fall_from = b->y;

    return hit;
}

void cr_pick_block(fix x, fix y, fix z, fix dx, fix dy, fix dz, fix reach,
                   struct cr_pick *p)
{
    int cx = FIX2INT(x), cy = FIX2INT(y), cz = FIX2INT(z);
    int sx = dx > 0 ? 1 : -1, sy = dy > 0 ? 1 : -1, sz = dz > 0 ? 1 : -1;
    fix tdx = dx ? fdiv(FIX_ONE, iabs(dx)) : FIX_INF;
    fix tdy = dy ? fdiv(FIX_ONE, iabs(dy)) : FIX_INF;
    fix tdz = dz ? fdiv(FIX_ONE, iabs(dz)) : FIX_INF;
    fix tmx = dx ? fmul(dx > 0 ? FIX_ONE - FIX_FRAC(x) : FIX_FRAC(x), tdx)
                 : FIX_INF;
    fix tmy = dy ? fmul(dy > 0 ? FIX_ONE - FIX_FRAC(y) : FIX_FRAC(y), tdy)
                 : FIX_INF;
    fix tmz = dz ? fmul(dz > 0 ? FIX_ONE - FIX_FRAC(z) : FIX_FRAC(z), tdz)
                 : FIX_INF;
    fix t;

    p->hit = false;
    for (;;)
    {
        int px = cx, py = cy, pz = cz, b;

        if (tmx < tmy && tmx < tmz)
        {
            t = tmx;
            cx += sx;
            tmx += tdx;
        }
        else if (tmy < tmz)
        {
            t = tmy;
            cy += sy;
            tmy += tdy;
        }
        else
        {
            t = tmz;
            cz += sz;
            tmz += tdz;
        }
        if (t > reach || cy < 0 || cy >= CW_H)
            return;

        b = cw_get(cx, cy, cz);
        if (b == B_BORDER)
            return;
        if (cr_blocks[b].flags & BF_TARGET)
        {
            p->hit = true;
            p->x = cx;
            p->y = cy;
            p->z = cz;
            p->nx = px;
            p->ny = py;
            p->nz = pz;
            p->dist = t;
            return;
        }
    }
}

void cr_player_reset(struct cr_player *p)
{
    memset(p, 0, sizeof(*p));
    p->body.half = PL_HALF;
    p->body.height = PL_HEIGHT;
    p->body.x = cw.spawn_x;
    p->body.y = cw.spawn_y;
    p->body.z = cw.spawn_z;
    p->body.fall_from = p->body.y;
    p->health = 20;
    p->food = 20;
    p->air = PL_AIR;
}

int cr_inv_add(struct cr_player *p, int id, int count)
{
    int pass, i, max = cr_item_stack(id);

    /* Topping up stacks already started, then the first free slot. */
    for (pass = 0; pass < 2 && count > 0; pass++)
        for (i = 0; i < INV_SLOTS && count > 0; i++)
        {
            struct cr_slot *s = &p->inv[i];
            int room;
            if (pass == 0 ? (s->id != id || s->count == 0) : s->count != 0)
                continue;
            if (pass == 1)
            {
                s->id = (uint8_t)id;
                s->wear = 0;
            }
            room = max - s->count;
            if (room > count)
                room = count;
            s->count = (uint8_t)(s->count + room);
            count -= room;
        }
    return count;
}

int cr_inv_count(const struct cr_player *p, int id)
{
    int i, n = 0;
    for (i = 0; i < INV_SLOTS; i++)
        if (p->inv[i].count && p->inv[i].id == id)
            n += p->inv[i].count;
    return n;
}

int cr_inv_take(struct cr_player *p, int id, int count)
{
    int i, got = 0;

    /* From the back, so the hotbar is the last to empty. */
    for (i = INV_SLOTS - 1; i >= 0 && got < count; i--)
    {
        struct cr_slot *s = &p->inv[i];
        int n;
        if (!s->count || s->id != id)
            continue;
        n = count - got;
        if (n > s->count)
            n = s->count;
        s->count = (uint8_t)(s->count - n);
        got += n;
    }
    return got;
}

void cr_inv_wear(struct cr_player *p)
{
    struct cr_slot *s = &p->inv[p->sel];

    if (!s->count || !cr_is_tool(s->id))
        return;
    if (++s->wear >= cr_tool_uses(s->id))
    {
        s->count = 0;
        s->wear = 0;
    }
}
