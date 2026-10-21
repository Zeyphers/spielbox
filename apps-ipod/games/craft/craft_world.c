/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * The world's blocks, their light, how a fresh one is grown and how it is
 * kept on disk.
 *
 * Light is Minecraft's flood fill. Adding light is a breadth-first spread
 * from the cells that gained it; taking it away is a second spread that
 * zeroes everything the old light could have reached and queues the
 * survivors on its rim to spread back in. Sky light falls straight down at
 * full strength and loses one per step any other way.
 *
 * Parts, in order:
 *   - light
 *   - changing a block
 *   - generation
 *   - files
 ****************************************************************************/

#include <string.h>
#include "file.h"
#include "kernel.h"             /* yield */
#include "games/craft/craft_world.h"

struct cr_world cw;

#define QLEN        (1 << 15)
#define E_SKY       0x80000000u
#define E_IDX       0x003fffffu
#define E_LEVEL(e)  (((e) >> 24) & 15)

#define DOWN        1           /* direction index of -y below */

/* Light a block takes away on the way through; 15 stops it. */
static uint8_t dimtab[64];

static uint32_t *q_add, *q_rem;
static unsigned add_head, add_tail, rem_head, rem_tail;

/** light **/

static inline int level(int idx, bool sky)
{
    return sky ? cw.light[idx] >> 4 : cw.light[idx] & 15;
}

static inline void set_level(int idx, bool sky, int l)
{
    if (sky)
        cw.light[idx] = (uint8_t)((cw.light[idx] & 0x0f) | (l << 4));
    else
        cw.light[idx] = (uint8_t)((cw.light[idx] & 0xf0) | l);
}

/* A full queue drops work rather than overrun: the cost is a patch of wrong
 * light, which the next change nearby repairs. */
static inline void add_push(int idx, bool sky)
{
    if (add_tail - add_head < QLEN)
        q_add[add_tail++ & (QLEN - 1)] = (uint32_t)idx | (sky ? E_SKY : 0);
}

static inline void rem_push(int idx, bool sky, int l)
{
    if (rem_tail - rem_head < QLEN)
        q_rem[rem_tail++ & (QLEN - 1)] = (uint32_t)idx | (sky ? E_SKY : 0)
                                       | ((uint32_t)l << 24);
}

/* The six neighbours of idx as index offsets, -y first. y is checked by
 * the caller; x and z cannot leave the world because no lit cell is ever
 * on the border ring. */
static int nb_off[6];

static void set_offsets(void)
{
    nb_off[0] = 1;
    nb_off[DOWN] = -1;
    nb_off[2] = 1 << CW_YBITS;
    nb_off[3] = -(1 << CW_YBITS);
    nb_off[4] = 1 << cw.shift;
    nb_off[5] = -(1 << cw.shift);
}

static void spread(void)
{
    while (add_head != add_tail)
    {
        uint32_t e = q_add[add_head++ & (QLEN - 1)];
        int idx = (int)(e & E_IDX), y = idx & (CW_H - 1), i;
        bool sky = (e & E_SKY) != 0;
        int l = level(idx, sky);

        if (l <= 1)
            continue;

        for (i = 0; i < 6; i++)
        {
            int n, d, nl;

            if ((i == 0 && y == CW_H - 1) || (i == DOWN && y == 0))
                continue;
            n = idx + nb_off[i];
            d = dimtab[cw.blk[n]];
            if (d >= 15)
                continue;
            nl = l - 1 - d;
            if (sky && i == DOWN && l == 15 && d == 0)
                nl = 15;
            if (nl > level(n, sky))
            {
                set_level(n, sky, nl);
                add_push(n, sky);
            }
        }
    }
}

static void unspread(void)
{
    while (rem_head != rem_tail)
    {
        uint32_t e = q_rem[rem_head++ & (QLEN - 1)];
        int idx = (int)(e & E_IDX), y = idx & (CW_H - 1), i;
        bool sky = (e & E_SKY) != 0;
        int l = E_LEVEL(e);

        for (i = 0; i < 6; i++)
        {
            int n, nl, b;

            if ((i == 0 && y == CW_H - 1) || (i == DOWN && y == 0))
                continue;
            n = idx + nb_off[i];
            b = cw.blk[n];
            nl = level(n, sky);

            if (dimtab[b] >= 15)
            {
                /* Glowstone and lava keep their own light; they only need
                 * to shine back into what was just darkened. */
                if (!sky && cr_blocks[b].emit)
                    add_push(n, false);
                continue;
            }
            if (nl == 0)
                continue;

            if (nl < l || (sky && i == DOWN && l == 15 && nl == 15))
            {
                int keep = sky ? 0 : cr_blocks[b].emit;
                set_level(n, sky, keep);
                rem_push(n, sky, nl);
                if (keep)
                    add_push(n, false);
            }
            else
                add_push(n, sky);
        }
    }
}

static void relight_cell(int x, int y, int z, int old, int b)
{
    int idx = cw_idx(x, y, z), i, ch;

    if (dimtab[old] == dimtab[b] && cr_blocks[old].emit == cr_blocks[b].emit)
        return;

    add_head = add_tail = rem_head = rem_tail = 0;

    for (ch = 0; ch < 2; ch++)
    {
        bool sky = ch == 0;
        int l = level(idx, sky);
        if (l > 0)
        {
            set_level(idx, sky, 0);
            rem_push(idx, sky, l);
        }
    }
    unspread();

    if (dimtab[b] < 15)
    {
        for (i = 0; i < 6; i++)
        {
            int n;
            if ((i == 0 && y == CW_H - 1) || (i == DOWN && y == 0))
                continue;
            n = idx + nb_off[i];
            if (level(n, true))
                add_push(n, true);
            if (level(n, false))
                add_push(n, false);
        }
        if (y == CW_H - 1)
        {
            set_level(idx, true, 15);
            add_push(idx, true);
        }
    }
    if (cr_blocks[b].emit)
    {
        set_level(idx, false, cr_blocks[b].emit);
        add_push(idx, false);
    }
    spread();
}

void cw_light_all(void (*progress)(int pct))
{
    int x, z, y, rx, rz, side = cw.size;

    memset(cw.light, 0, (size_t)side * side * CW_H);

    /* Straight down from the sky, through whatever lets it. */
    for (x = 1; x < side - 1; x++)
        for (z = 1; z < side - 1; z++)
        {
            int base = cw_idx(x, 0, z), l = 15;
            for (y = CW_H - 1; y >= 0 && l > 0; y--)
            {
                int d = dimtab[cw.blk[base + y]];
                if (d >= 15)
                    break;
                l -= d;
                if (l < 0)
                    l = 0;
                cw.light[base + y] = (uint8_t)(l << 4);
            }
        }

    /* Then sideways, one patch of columns at a time so the queue only ever
     * holds one patch's rim. A cell seeds only if a neighbour is darker
     * than it would make it: the open sky, which is most of the world,
     * never enters the queue. */
    for (rx = 1; rx < side - 1; rx += 16)
    {
        if (progress)
            progress(rx * 70 / side);
        for (rz = 1; rz < side - 1; rz += 16)
        {
            add_head = add_tail = 0;
            for (x = rx; x < rx + 16 && x < side - 1; x++)
                for (z = rz; z < rz + 16 && z < side - 1; z++)
                {
                    int base = cw_idx(x, 0, z);
                    for (y = 0; y < CW_H; y++)
                    {
                        int idx = base + y, l = cw.light[idx] >> 4, i;
                        if (l <= 1)
                            continue;
                        for (i = 2; i < 6; i++)
                        {
                            int n = idx + nb_off[i];
                            if (dimtab[cw.blk[n]] < 15
                                && (cw.light[n] >> 4) < l - 1)
                            {
                                add_push(idx, true);
                                break;
                            }
                        }
                    }
                }
            spread();
        }
    }

    /* Torches, glowstone and lava. */
    add_head = add_tail = 0;
    for (x = 1; x < side - 1; x++)
    {
        if (progress && (x & 31) == 0)
            progress(70 + x * 30 / side);
        for (z = 1; z < side - 1; z++)
        {
            int base = cw_idx(x, 0, z);
            for (y = 0; y < CW_H; y++)
            {
                int e = cr_blocks[cw.blk[base + y]].emit;
                if (e)
                {
                    set_level(base + y, false, e);
                    add_push(base + y, false);
                }
            }
        }
        /* Lava lakes can seed more than the queue holds; drain as we go. */
        if (add_tail - add_head > QLEN / 2)
            spread();
    }
    spread();
}

/** changing a block **/

static bool holds_up(int b)
{
    return (cr_blocks[b].flags & BF_SOLID) && cr_blocks[b].render != RK_CROSS;
}

/* What a falling block drops through. */
static bool passable(int b)
{
    return b == B_AIR || (cr_blocks[b].flags & BF_LIQUID)
        || cr_blocks[b].render == RK_CROSS;
}

static void place(int x, int y, int z, int b)
{
    int idx = cw_idx(x, y, z), old = cw.blk[idx];

    if (old == b)
        return;
    cw.blk[idx] = (uint8_t)b;
    if (b != B_AIR && y > cw.ymax)
        cw.ymax = y;
    relight_cell(x, y, z, old, b);
}

/* What follows from a cell changing: a block there with nothing under it
 * falls or breaks, and so may whatever was resting on it. */
static void settle(int x, int y, int z)
{
    int b, below;

    if (y < 1 || y >= CW_H)
        return;
    b = cw_get(x, y, z);
    below = cw_get(x, y - 1, z);

    if (b == B_CACTUS ? (below != B_SAND && below != B_CACTUS)
                      : ((cr_blocks[b].flags & BF_PLACE_ON)
                         && !holds_up(below)))
        place(x, y, z, B_AIR);
    else if ((cr_blocks[b].flags & BF_FALLS) && passable(below))
    {
        int ny = y - 1;
        while (ny > 1 && passable(cw_get(x, ny - 1, z)))
            ny--;
        place(x, y, z, B_AIR);
        place(x, ny, z, b);
    }

    if (y + 1 < CW_H
        && (cr_blocks[cw_get(x, y + 1, z)].flags & (BF_FALLS | BF_PLACE_ON)))
        settle(x, y + 1, z);
}

void cw_set(int x, int y, int z, int b)
{
    if (!cw_inside(x, y, z))
        return;
    if (x == 0 || z == 0 || x == cw.size - 1 || z == cw.size - 1)
        return;
    place(x, y, z, b);
    settle(x, y, z);
}

int cw_top(int x, int z)
{
    int y, base;

    if ((unsigned)x >= (unsigned)cw.size || (unsigned)z >= (unsigned)cw.size)
        return -1;
    base = cw_idx(x, 0, z);
    for (y = CW_H - 1; y >= 0; y--)
        if (cw.blk[base + y] != B_AIR)
            return y;
    return -1;
}

/** generation **/

enum { BIO_OCEAN, BIO_BEACH, BIO_PLAINS, BIO_FOREST, BIO_DESERT, BIO_SNOW,
       BIO_MOUNTAIN };

static int terrain(int x, int z, int *biome)
{
    uint32_t s = cw.seed;
    fix c = cr_fbm2(x, z, 64, 4, s);
    fix d = cr_fbm2(x, z, 16, 3, s + 11);
    fix m = cr_noise2(x, z, 96, s + 22);
    fix t = cr_noise2(x, z, 128, s + 33);
    fix w = cr_noise2(x, z, 80, s + 44);
    int edge = x, h;
    fix fh;

    if (z < edge) edge = z;
    if (cw.size - 1 - x < edge) edge = cw.size - 1 - x;
    if (cw.size - 1 - z < edge) edge = cw.size - 1 - z;

    fh = INT2FIX(CW_SEA + 3) + c * 18 + d * 5;
    if (m > FIX_ONE / 5)
        fh += fmul(m - FIX_ONE / 5, INT2FIX(48));

    /* The world ends in sea, so its edge is a horizon and not a wall. */
    if (edge < 32)
        fh = INT2FIX(CW_SEA - 10)
             + (fh - INT2FIX(CW_SEA - 10)) / 32 * edge;

    h = clampi(FIX2INT(fh), 4, CW_H - 6);

    if (h < CW_SEA - 2)
        *biome = BIO_OCEAN;
    else if (h <= CW_SEA + 1)
        *biome = BIO_BEACH;
    else if (h > CW_SEA + 20)
        *biome = BIO_MOUNTAIN;
    else if (t > FIX_ONE / 5 && w < FIX_ONE / 10)
        *biome = BIO_DESERT;
    else if (t < -FIX_ONE / 4)
        *biome = BIO_SNOW;
    else if (w > FIX_ONE / 10)
        *biome = BIO_FOREST;
    else
        *biome = BIO_PLAINS;
    return h;
}

static void gen_columns(void (*progress)(int pct))
{
    int x, z, y, side = cw.size;
    uint32_t rs = cw.seed | 1;

    for (x = 0; x < side; x++)
    {
        if (progress && (x & 7) == 0)
            progress(x * 40 / side);
        for (z = 0; z < side; z++)
        {
            uint8_t *col = &cw.blk[cw_idx(x, 0, z)];
            int biome, h, top, fill, depth = 3, deep = B_STONE;

            if (x == 0 || z == 0 || x == side - 1 || z == side - 1)
            {
                memset(col, B_BORDER, CW_H);
                continue;
            }

            h = terrain(x, z, &biome);
            cw.light[x * side + z] = (uint8_t)biome;   /* scratch, for later */

            switch (biome)
            {
                case BIO_OCEAN:
                    top = cr_noise2(x, z, 8, cw.seed + 55) > 0 ? B_GRAVEL
                        : B_SAND;
                    fill = B_DIRT;
                    break;
                case BIO_BEACH:
                    top = fill = B_SAND;
                    break;
                case BIO_DESERT:
                    top = fill = B_SAND;
                    depth = 4;
                    deep = B_SANDSTONE;
                    break;
                case BIO_SNOW:
                    top = B_SNOW_GRASS;
                    fill = B_DIRT;
                    break;
                case BIO_MOUNTAIN:
                    top = h > CW_SEA + 27 ? B_SNOW
                        : h > CW_SEA + 23 ? B_STONE : B_GRASS;
                    fill = h > CW_SEA + 23 ? B_STONE : B_DIRT;
                    break;
                default:
                    top = B_GRASS;
                    fill = B_DIRT;
                    break;
            }

            for (y = 0; y < CW_H; y++)
            {
                int b;
                if (y == 0)
                    b = B_BEDROCK;
                else if (y <= 3 && cr_rand_n(&rs, 4) >= y)
                    b = B_BEDROCK;
                else if (y < h - depth - 3 || (deep == B_STONE
                                               && y < h - depth))
                    b = B_STONE;
                else if (y < h - depth)
                    b = deep;
                else if (y < h)
                    b = fill;
                else if (y == h)
                    b = top;
                else if (y <= CW_SEA)
                    b = B_WATER;
                else
                    b = B_AIR;
                col[y] = (uint8_t)b;
            }
        }
    }
}

static void carve(int cx, int cy, int cz, fix r)
{
    int ri = FIX2INT(r) + 1, x, y, z;
    fix r2 = fmul(r, r);

    for (x = cx - ri; x <= cx + ri; x++)
        for (z = cz - ri; z <= cz + ri; z++)
            for (y = cy - ri; y <= cy + ri; y++)
            {
                int idx, b;
                fix dx = INT2FIX(x - cx), dy = INT2FIX(y - cy),
                    dz = INT2FIX(z - cz);
                if (y < 1 || y >= CW_H - 1 || x < 1 || z < 1
                    || x >= cw.size - 1 || z >= cw.size - 1)
                    continue;
                if (fmul(dx, dx) + fmul(dy, dy) * 2 + fmul(dz, dz) > r2)
                    continue;
                idx = cw_idx(x, y, z);
                b = cw.blk[idx];
                if (b == B_BEDROCK || b == B_WATER || b == B_AIR)
                    continue;
                /* Never open the sea floor: water does not flow here, and
                 * a hole under it would be a wall of standing water. */
                if (cw.blk[idx + 1] == B_WATER)
                    continue;
                cw.blk[idx] = (uint8_t)(y <= 5 ? B_LAVA : B_AIR);
            }
}

static void gen_caves(void (*progress)(int pct))
{
    uint32_t rs = (cw.seed * 31u) | 1;
    int n = cw.size * cw.size / 420, i, s;

    for (i = 0; i < n; i++)
    {
        fix x = INT2FIX(2 + cr_rand_n(&rs, cw.size - 4));
        fix z = INT2FIX(2 + cr_rand_n(&rs, cw.size - 4));
        fix y = INT2FIX(6 + cr_rand_n(&rs, CW_SEA));
        int yaw = cr_rand_n(&rs, ANG_FULL), pitch = cr_rand_n(&rs, 80) - 40;
        int len = 30 + cr_rand_n(&rs, 90);
        fix r = FIX_ONE + cr_rand_n(&rs, FIX_ONE + FIX_HALF);

        if (progress && (i & 15) == 0)
            progress(40 + i * 15 / n);

        for (s = 0; s < len; s++)
        {
            fix cp = cr_cos(pitch);
            fix rr = r + fmul(cr_sin(s * 23), FIX_HALF);
            x += fmul(fmul(cr_sin(yaw), cp), FIX_ONE);
            z += fmul(fmul(cr_cos(yaw), cp), FIX_ONE);
            y += fmul(cr_sin(pitch), FIX_ONE) / 2;
            yaw += cr_rand_n(&rs, 61) - 30;
            pitch = clampi(pitch + cr_rand_n(&rs, 31) - 15, -70, 70);
            carve(FIX2INT(x), FIX2INT(y), FIX2INT(z), rr);
        }
    }
}

static void vein(int b, int count, int ylo, int yhi, int size, uint32_t *rs)
{
    int per = count * (cw.size / 16) * (cw.size / 16), i, s;

    for (i = 0; i < per; i++)
    {
        int x = 1 + cr_rand_n(rs, cw.size - 2);
        int z = 1 + cr_rand_n(rs, cw.size - 2);
        int y = ylo + cr_rand_n(rs, yhi - ylo);
        for (s = 0; s < size; s++)
        {
            if (cw_inside(x, y, z) && x > 0 && z > 0 && x < cw.size - 1
                && z < cw.size - 1 && cw.blk[cw_idx(x, y, z)] == B_STONE)
                cw.blk[cw_idx(x, y, z)] = (uint8_t)b;
            switch (cr_rand_n(rs, 6))
            {
                case 0: x++; break;
                case 1: x--; break;
                case 2: z++; break;
                case 3: z--; break;
                case 4: y++; break;
                default: y--; break;
            }
        }
    }
}

static void put_leaf(int x, int y, int z, int leaf)
{
    if (cw_inside(x, y, z) && x > 0 && z > 0 && x < cw.size - 1
        && z < cw.size - 1)
    {
        uint8_t *p = &cw.blk[cw_idx(x, y, z)];
        if (*p == B_AIR || *p == B_TALL_GRASS)
            *p = (uint8_t)leaf;
    }
}

/* Writes straight to the array; the caller relights. */
static bool tree_at(int x, int y, int z, int kind, uint32_t *rs)
{
    int h, i, dx, dz, log = kind == 1 ? B_BIRCH_LOG : B_LOG;
    int leaf = kind == 1 ? B_BIRCH_LEAVES : B_LEAVES;

    h = (kind == 2 ? 6 : 4) + cr_rand_n(rs, 3);
    if (y + h + 2 >= CW_H || x < 3 || z < 3 || x > cw.size - 4
        || z > cw.size - 4)
        return false;
    for (i = 0; i < h; i++)
    {
        int b = cw.blk[cw_idx(x, y + i, z)];
        if (b != B_AIR && b != B_SAPLING && b != B_TALL_GRASS)
            return false;
    }

    if (kind == 2)
    {
        /* A spruce: a cone of rings narrowing to a point. */
        int ly;
        for (ly = y + 2; ly <= y + h; ly++)
        {
            int r = ((y + h - ly) % 2 == 0) ? 1 : 2;
            if (ly >= y + h - 1)
                r = ly == y + h ? 0 : 1;
            for (dx = -r; dx <= r; dx++)
                for (dz = -r; dz <= r; dz++)
                    if (iabs(dx) + iabs(dz) <= r + (r > 1 ? 1 : 0))
                        put_leaf(x + dx, ly, z + dz, leaf);
        }
        put_leaf(x, y + h + 1, z, leaf);
    }
    else
    {
        int ly;
        for (ly = y + h - 3; ly <= y + h; ly++)
        {
            int r = ly >= y + h - 1 ? 1 : 2;
            for (dx = -r; dx <= r; dx++)
                for (dz = -r; dz <= r; dz++)
                {
                    if (iabs(dx) == r && iabs(dz) == r
                        && (ly == y + h || cr_rand_n(rs, 2)))
                        continue;
                    put_leaf(x + dx, ly, z + dz, leaf);
                }
        }
    }
    for (i = 0; i < h; i++)
        cw.blk[cw_idx(x, y + i, z)] = (uint8_t)log;
    if (cw.blk[cw_idx(x, y - 1, z)] == B_GRASS
        || cw.blk[cw_idx(x, y - 1, z)] == B_SNOW_GRASS)
        cw.blk[cw_idx(x, y - 1, z)] = B_DIRT;
    return true;
}

bool cw_grow_tree(int x, int y, int z, uint32_t *rs)
{
    int kind = cr_rand_n(rs, 5) == 0 ? 1 : 0, ox, oz, oy;

    if (!tree_at(x, y, z, kind, rs))
        return false;

    /* Light the whole crown in one pass rather than leaf by leaf. */
    for (ox = x - 2; ox <= x + 2; ox++)
        for (oz = z - 2; oz <= z + 2; oz++)
            for (oy = y; oy <= y + 9 && oy < CW_H; oy++)
            {
                int idx = cw_idx(ox, oy, oz);
                int b = cw.blk[idx];
                if (b != B_AIR)
                {
                    cw.blk[idx] = B_AIR;
                    place(ox, oy, oz, b);
                }
            }
    return true;
}

static void gen_surface(void (*progress)(int pct))
{
    uint32_t rs = (cw.seed * 7u) | 1;
    int x, z, side = cw.size;

    for (x = 3; x < side - 3; x++)
    {
        if (progress && (x & 15) == 0)
            progress(65 + x * 15 / side);
        for (z = 3; z < side - 3; z++)
        {
            int top = cw_top(x, z), biome = cw.light[x * side + z];
            int b = cw.blk[cw_idx(x, top, z)], r = cr_rand_n(&rs, 1000);

            if (top < 1 || top >= CW_H - 10)
                continue;

            if (b == B_GRASS || b == B_SNOW_GRASS)
            {
                int trees = biome == BIO_FOREST ? 55 : biome == BIO_SNOW ? 22
                          : biome == BIO_MOUNTAIN ? 12 : 6;
                if (r < trees)
                {
                    int kind = biome == BIO_SNOW ? 2
                             : (biome == BIO_FOREST && cr_rand_n(&rs, 4) == 0)
                             ? 1 : 0;
                    tree_at(x, top + 1, z, kind, &rs);
                }
                else if (b == B_GRASS && r < 200)
                    cw.blk[cw_idx(x, top + 1, z)] = B_TALL_GRASS;
                else if (b == B_GRASS && r < 215)
                    cw.blk[cw_idx(x, top + 1, z)] =
                        (r & 1) ? B_RED_FLOWER : B_YELLOW_FLOWER;
                else if (b == B_GRASS && r == 999 && cr_rand_n(&rs, 2))
                    cw.blk[cw_idx(x, top + 1, z)] = B_PUMPKIN;
            }
            else if (b == B_SAND && biome == BIO_DESERT && r < 9)
            {
                int h = 1 + cr_rand_n(&rs, 3), i;
                for (i = 1; i <= h; i++)
                    cw.blk[cw_idx(x, top + i, z)] = B_CACTUS;
            }
        }
    }
}

static void find_spawn(void)
{
    int c = cw.size / 2, r, x, z;

    for (r = 0; r < cw.size / 2 - 4; r++)
        for (x = c - r; x <= c + r; x++)
            for (z = c - r; z <= c + r; z++)
            {
                int top, b;
                if (iabs(x - c) != r && iabs(z - c) != r)
                    continue;
                top = cw_top(x, z);
                b = cw.blk[cw_idx(x, top, z)];
                if (top > CW_SEA && (b == B_GRASS || b == B_SAND
                                     || b == B_SNOW_GRASS))
                {
                    cw.spawn_x = INT2FIX(x) + FIX_HALF;
                    cw.spawn_z = INT2FIX(z) + FIX_HALF;
                    cw.spawn_y = INT2FIX(top + 1);
                    return;
                }
            }

    cw.spawn_x = cw.spawn_z = INT2FIX(c) + FIX_HALF;
    cw.spawn_y = INT2FIX(cw_top(c, c) + 1);
}

static void find_ymax(void)
{
    int x, z, top;

    cw.ymax = 0;
    for (x = 1; x < cw.size - 1; x++)
        for (z = 1; z < cw.size - 1; z++)
        {
            top = cw_top(x, z);
            if (top > cw.ymax)
                cw.ymax = top;
        }
}

void cw_generate(uint32_t seed, void (*progress)(int pct))
{
    uint32_t rs = (seed * 13u) | 1;

    cw.seed = seed;
    cw.ticks = CW_DAY / 4;      /* mid-morning */

    gen_columns(progress);
    gen_caves(progress);

    if (progress)
        progress(58);
    vein(B_COAL_ORE, 18, 4, CW_H - 6, 12, &rs);
    vein(B_IRON_ORE, 14, 2, 44, 7, &rs);
    vein(B_GOLD_ORE, 2, 2, 24, 7, &rs);
    vein(B_DIAMOND_ORE, 1, 2, 14, 6, &rs);
    vein(B_GRAVEL, 6, 4, 50, 16, &rs);
    vein(B_DIRT, 6, 4, 50, 16, &rs);

    gen_surface(progress);
    find_ymax();
    find_spawn();

    if (progress)
        progress(80);
    cw_light_all(NULL);
    if (progress)
        progress(100);
}

/** files **/

#define CW_MAGIC    0x31574350u     /* "PCW1" */

struct cw_header
{
    uint32_t magic;
    uint8_t bits, pad[3];
    uint32_t seed, ticks;
    int32_t spawn_x, spawn_y, spawn_z;
    int32_t extra_len;
};

long cw_bytes(int bits)
{
    long cells = (1L << bits) * (1L << bits) * CW_H;
    return cells * 2 + 2L * QLEN * sizeof(uint32_t);
}

void cw_attach(void *mem, int bits)
{
    long cells = (1L << bits) * (1L << bits) * CW_H;
    uint8_t *p = mem;
    int i;

    cw.bits = bits;
    cw.size = 1 << bits;
    cw.shift = bits + CW_YBITS;
    cw.queue = (uint32_t *)p;
    cw.queue_len = QLEN;
    q_add = cw.queue;
    q_rem = cw.queue + QLEN;
    p += 2L * QLEN * sizeof(uint32_t);
    cw.blk = p;
    cw.light = p + cells;

    for (i = 0; i < 64; i++)
        dimtab[i] = (cr_blocks[i].flags & BF_OPAQUE) ? 15 : cr_blocks[i].dim;
    set_offsets();
}

/* Run-length pairs of (count, block); the queue is the I/O buffer, since
 * nothing is lighting while a file is open. */
bool cw_save(const char *path, const void *extra, int extra_len)
{
    struct cw_header h;
    uint8_t *buf = (uint8_t *)cw.queue;
    int fd, n = 0;
    long cells = (long)cw.size * cw.size * CW_H, i = 0;
    bool ok = true;
    const int cap = QLEN * 4 * 2 - 4;

    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return false;

    memset(&h, 0, sizeof(h));
    h.magic = CW_MAGIC;
    h.bits = (uint8_t)cw.bits;
    h.seed = cw.seed;
    h.ticks = cw.ticks;
    h.spawn_x = cw.spawn_x;
    h.spawn_y = cw.spawn_y;
    h.spawn_z = cw.spawn_z;
    h.extra_len = extra_len;

    if (write(fd, &h, sizeof(h)) != sizeof(h)
        || write(fd, extra, extra_len) != extra_len)
        ok = false;

    while (ok && i < cells)
    {
        uint8_t b = cw.blk[i];
        int run = 1;
        while (run < 255 && i + run < cells && cw.blk[i + run] == b)
            run++;
        buf[n++] = (uint8_t)run;
        buf[n++] = b;
        i += run;
        if (n >= cap || i >= cells)
        {
            if (write(fd, buf, n) != n)
                ok = false;
            n = 0;
            yield();
        }
    }
    if (close(fd) < 0)
        ok = false;
    return ok;
}

int cw_file_bits(const char *path)
{
    struct cw_header h;
    int fd = open(path, O_RDONLY);
    bool ok;

    if (fd < 0)
        return 0;
    ok = read(fd, &h, sizeof(h)) == sizeof(h) && h.magic == CW_MAGIC
         && (h.bits == 7 || h.bits == 8);
    close(fd);
    return ok ? h.bits : 0;
}

bool cw_load(const char *path, void *extra, int extra_len,
             void (*progress)(int pct))
{
    struct cw_header h;
    uint8_t *buf = (uint8_t *)cw.queue;
    int fd, got, k;
    long cells = (long)cw.size * cw.size * CW_H, i = 0;
    const int cap = QLEN * 4 * 2 & ~1;

    fd = open(path, O_RDONLY);
    if (fd < 0)
        return false;
    if (read(fd, &h, sizeof(h)) != sizeof(h) || h.magic != CW_MAGIC
        || h.bits != cw.bits || h.extra_len != extra_len
        || read(fd, extra, extra_len) != extra_len)
    {
        close(fd);
        return false;
    }

    while (i < cells && (got = read(fd, buf, cap)) > 0)
    {
        for (k = 0; k + 1 < got && i < cells; k += 2)
        {
            int run = buf[k];
            if (i + run > cells)
                run = (int)(cells - i);
            memset(&cw.blk[i], buf[k + 1], run);
            i += run;
        }
        if (progress)
            progress((int)(i * 40 / cells));
    }
    close(fd);
    if (i < cells)
        return false;

    cw.seed = h.seed;
    cw.ticks = h.ticks;
    cw.spawn_x = h.spawn_x;
    cw.spawn_y = h.spawn_y;
    cw.spawn_z = h.spawn_z;
    find_ymax();
    cw_light_all(progress);
    return true;
}
