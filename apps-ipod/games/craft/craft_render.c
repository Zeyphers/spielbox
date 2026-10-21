/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * The raycaster. Every rendered pixel walks the block grid from the eye
 * (Amanatides and Woo's DDA) until it meets something, and is shaded by the
 * light of the cell it arrived from, the face it hit and the fog.
 *
 * The walk never checks x or z: the world's border ring stops every ray.
 * It checks y only on the axis that moves it, and the distance only when x
 * or z moves, since a ray that only climbs or falls leaves the world in at
 * most 64 steps.
 *
 * t is distance along the forward axis rather than along the ray, because
 * each ray is built as forward + right * x + up * y. Fog and the depth
 * buffer use it as it is.
 *
 * Parts, in order:
 *   - tables
 *   - sky
 *   - the walk
 *   - sprites
 ****************************************************************************/

/* The walk is most of the frame and -Os leaves a third of its speed on the
 * table, so this file alone is built for speed. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize ("O2")
#endif

#include <string.h>
#include "config.h"
#include "lcd.h"
#include "kernel.h"             /* yield */
#include "games/craft/craft_render.h"
#include "games/craft/craft_world.h"
#include "games/craft/craft_block.h"

#if LCD_STRIDEFORMAT == VERTICAL_STRIDE
#error PodCraft writes the framebuffer by rows
#endif

/* tan(35 degrees): a 70 degree horizontal field of view. */
#define HALF_FOV_TAN    45889

#define FACE_TOP        0
#define FACE_BOTTOM     1
#define FACE_X          2
#define FACE_Z          3
#define FACE_FLAT       4

#define CLOUD_Y         INT2FIX(96)
#define SKY_DEPTH       0xffff

static struct cr_art *art;
static uint16_t *zbuf;
static const uint16_t *btex[64][3];     /* top, bottom, side */
static uint8_t rkind[64];
static uint8_t ltab[5][256];            /* face, light byte -> 0..32 */
static uint8_t fogtab[64 * 16 + 2];     /* t in 1/16 blocks -> 0..32 */
static uint16_t skyband[64];
static uint16_t fogcol, cloudcol, watertint;
static int fog_blocks = -1, fog_kind = -1;
static int sun_x, sun_y, moon_x, moon_y, sun_r;
static bool sun_up, moon_up;
static int star_level;

/** tables **/

void cr_render_init(struct cr_art *a, uint16_t *z)
{
    int b;

    art = a;
    zbuf = z;
    fog_blocks = -1;
    for (b = 0; b < 64; b++)
    {
        const struct cr_block_def *d = &cr_blocks[b];
        btex[b][0] = art->tex[d->tex_top];
        btex[b][1] = art->tex[d->tex_bottom];
        btex[b][2] = art->tex[d->tex_side];
        rkind[b] = d->render;
    }
}

void cr_view_basis(const struct cr_view *v, fix f[3], fix r[3], fix u[3])
{
    fix sy = cr_sin(v->yaw), cy = cr_cos(v->yaw);
    fix sp = cr_sin(v->pitch), cp = cr_cos(v->pitch);

    f[0] = fmul(cp, sy);
    f[1] = sp;
    f[2] = fmul(cp, cy);
    r[0] = cy;
    r[1] = 0;
    r[2] = -sy;
    u[0] = -fmul(sp, sy);
    u[1] = cp;
    u[2] = -fmul(sp, cy);
}

int cr_sky_level(uint32_t ticks)
{
    int a = (int)((uint64_t)(ticks % CW_DAY) * ANG_FULL / CW_DAY);
    fix s = cr_sin(a) + FIX_ONE * 15 / 100;
    return 4 + FIX2INT(clampi(s, 0, FIX_HALF) * 2 * 11 + FIX_HALF);
}

/* Minecraft's light curve: each level is about four fifths of the one
 * above, with a floor so a cave is very dark but not black. */
static int brightness(int l)
{
    int b = l * 256 / 15;
    return 10 + (b * 256 / (768 - 2 * b)) * 246 / 256;
}

static void build_light(int sky)
{
    static const int face_shade[5] = { 256, 128, 205, 154, 225 };
    int f, l;

    for (l = 0; l < 256; l++)
    {
        int s = (l >> 4) * sky / 15, b = l & 15;
        int br = brightness(s > b ? s : b);
        for (f = 0; f < 5; f++)
            ltab[f][l] = (uint8_t)((br * face_shade[f] + 2047) >> 11);
    }
}

static void build_fog(int blocks, int kind)
{
    int i, n = blocks * 16, start = n * 65 / 100;

    if (blocks == fog_blocks && kind == fog_kind)
        return;
    fog_blocks = blocks;
    fog_kind = kind;
    for (i = 0; i <= n + 1 && i < (int)sizeof(fogtab); i++)
        fogtab[i] = (uint8_t)(i <= start ? 0
                  : i >= n ? 32 : (i - start) * 32 / (n - start));
}

/** sky **/

static void build_sky(const struct cr_view *v, uint32_t ticks, int W, int H,
                      fix dstep)
{
    static const uint8_t zen_day[3] = { 112, 160, 255 };
    static const uint8_t hor_day[3] = { 185, 212, 255 };
    static const uint8_t zen_night[3] = { 4, 6, 16 };
    static const uint8_t hor_night[3] = { 18, 22, 40 };
    int a = (int)((uint64_t)(ticks % CW_DAY) * ANG_FULL / CW_DAY);
    fix s = cr_sin(a), f[3], r[3], u[3], sd[3];
    int day = clampi(FIX2INT((s + FIX_ONE / 4) * 512), 0, 256);
    int dusk = clampi(256 - iabs(s) * 256 / (FIX_ONE * 3 / 10), 0, 256);
    int zc[3], hc[3], i, k;

    for (k = 0; k < 3; k++)
    {
        zc[k] = (zen_night[k] * (256 - day) + zen_day[k] * day) >> 8;
        hc[k] = (hor_night[k] * (256 - day) + hor_day[k] * day) >> 8;
    }
    /* Dawn and dusk warm the horizon. */
    hc[0] = (hc[0] * (256 - dusk / 2) + 240 * dusk / 2) >> 8;
    hc[1] = (hc[1] * (256 - dusk / 2) + 130 * dusk / 2) >> 8;
    hc[2] = (hc[2] * (256 - dusk / 2) + 70 * dusk / 2) >> 8;

    for (i = 0; i < 64; i++)
    {
        int m = clampi(i * 256 / 40, 0, 256);
        skyband[i] = cr_rgb((hc[0] * (256 - m) + zc[0] * m) >> 8,
                            (hc[1] * (256 - m) + zc[1] * m) >> 8,
                            (hc[2] * (256 - m) + zc[2] * m) >> 8);
    }
    fogcol = cr_rgb(hc[0], hc[1], hc[2]);
    cloudcol = cr_rgb(80 + day * 170 / 256, 85 + day * 170 / 256,
                      100 + day * 155 / 256);
    star_level = 256 - day;

    /* Sun and moon as squares, placed once per frame in screen space. */
    cr_view_basis(v, f, r, u);
    sd[0] = cr_cos(a);
    sd[1] = s;
    sd[2] = FIX_ONE / 5;
    sun_r = clampi(FIX2INT(fdiv(FIX_ONE / 12, dstep)), 1, 40);
    for (k = 0; k < 2; k++)
    {
        fix sz = fmul(sd[0], f[0]) + fmul(sd[1], f[1]) + fmul(sd[2], f[2]);
        int px = 0, py = 0;
        bool up = sz > FIX_ONE / 8;
        if (up)
        {
            fix inv = fdiv(FIX_ONE, fmul(sz, dstep));
            px = W / 2 + FIX2INT(fmul(fmul(sd[0], r[0]) + fmul(sd[2], r[2]),
                                      inv));
            py = H / 2 - FIX2INT(fmul(fmul(sd[0], u[0]) + fmul(sd[1], u[1])
                                      + fmul(sd[2], u[2]), inv));
        }
        if (k == 0)
        {
            sun_up = up;
            sun_x = px;
            sun_y = py;
        }
        else
        {
            moon_up = up;
            moon_x = px;
            moon_y = py;
        }
        sd[0] = -sd[0];
        sd[1] = -sd[1];
        sd[2] = -sd[2];
    }
}

static uint16_t sky_pixel(int px, int py, fix dx, fix dy, fix dz,
                          const struct cr_view *v, uint32_t ticks)
{
    uint16_t c;
    int band = clampi(FIX2INT((dy + FIX_ONE / 5) * 40), 0, 63);

    c = skyband[band];

    if (sun_up && iabs(px - sun_x) <= sun_r && iabs(py - sun_y) <= sun_r)
        return iabs(px - sun_x) < sun_r && iabs(py - sun_y) < sun_r
               ? cr_rgb(255, 250, 210) : cr_rgb(255, 230, 140);
    if (moon_up && iabs(px - moon_x) <= sun_r * 2 / 3
        && iabs(py - moon_y) <= sun_r * 2 / 3)
        return ((px ^ py) & 3) ? cr_rgb(225, 228, 235) : cr_rgb(170, 172, 185);

    if (dy > FIX_ONE / 40)
    {
        if (star_level > 128)
        {
            uint32_t h = cr_hash3(dx >> 10, dy >> 10, dz >> 10, 77);
            if ((h & 511) == 0)
                return cr_mix565(c, 0xffff, (star_level - 128) >> 2);
        }
        if (v->y < CLOUD_Y)
        {
            fix tc = fmul(CLOUD_Y - v->y, cr_recip(dy));
            if (tc < INT2FIX(400))
            {
                fix cx = v->x + fmul(dx, tc) + (fix)(ticks << 9);
                fix cz = v->z + fmul(dz, tc);
                int ix = (cx >> 19) & 63, iz = (cz >> 19) & 63;
                if (art->cloud[(iz * 64 + ix) >> 3] & (1 << (ix & 7)))
                    c = cr_mix565(c, cloudcol,
                                  28 - FIX2INT(tc) * 28 / 400);
            }
        }
    }
    return c;
}

/** the walk **/

/* Why a walk stopped, when it was not at a block. */
#define WALK_FAR    (-1)        /* out past the fog */
#define WALK_SKY    (-2)        /* above everything there is */

struct ray
{
    fix tm[3];                  /* t at the next boundary on each axis */
    fix td[3];                  /* t from one boundary to the next */
    int si[3];                  /* index step along each axis */
    int idx;
    int ylim;                   /* highest y the ray may climb to */
    fix tlim;
};

/* Steps a ray to the next cell that is not air and returns the axis it
 * crossed to get there.
 *
 * A cell's y is the low six bits of its index, so climbing needs no
 * counter, and falling needs no test at all: the bottom layer is bedrock
 * everywhere. Trap: folded back into its caller this loop no longer fits
 * the ARM926's registers and spills on every step. */
static int __attribute__((noinline)) walk(struct ray *r, const uint8_t *blk)
{
    fix tmx = r->tm[0], tmy = r->tm[1], tmz = r->tm[2];
    const fix tdx = r->td[0], tdy = r->td[1], tdz = r->td[2], tlim = r->tlim;
    const int six = r->si[0], siy = r->si[1], siz = r->si[2];
    const int ylim = r->ylim;
    int idx = r->idx, axis;

    for (;;)
    {
        if (tmx < tmy && tmx < tmz)
        {
            if (tmx > tlim)
            {
                axis = WALK_FAR;
                break;
            }
            idx += six;
            tmx += tdx;
            if (blk[idx])
            {
                axis = 0;
                break;
            }
        }
        else if (tmy < tmz)
        {
            idx += siy;
            tmy += tdy;
            if ((idx & (CW_H - 1)) > ylim)
            {
                axis = WALK_SKY;
                break;
            }
            if (blk[idx])
            {
                axis = 1;
                break;
            }
        }
        else
        {
            if (tmz > tlim)
            {
                axis = WALK_FAR;
                break;
            }
            idx += siz;
            tmz += tdz;
            if (blk[idx])
            {
                axis = 2;
                break;
            }
        }
    }
    r->tm[0] = tmx;
    r->tm[1] = tmy;
    r->tm[2] = tmz;
    r->idx = idx;
    return axis;
}

/* Where on a cross plant's two diagonal planes the ray lands between
 * entering and leaving the cell, if on anything opaque. */
static uint16_t cross_hit(int b, int idx, fix t0, fix t1,
                          const struct cr_view *v, fix dx, fix dy, fix dz,
                          fix *th)
{
    int cx = idx >> cw.shift, cy = idx & (CW_H - 1);
    int cz = (idx >> CW_YBITS) & (cw.size - 1);
    fix ox = v->x - INT2FIX(cx), oy = v->y - INT2FIX(cy),
        oz = v->z - INT2FIX(cz);
    fix best = FIX_INF;
    uint16_t hit = TEX_CLEAR;
    int p;

    for (p = 0; p < 2; p++)
    {
        /* x - z = 0, then x + z = 1 */
        fix a0 = p ? ox + oz - FIX_ONE : ox - oz;
        fix den = p ? dx + dz : dx - dz, t, hx, hy;
        uint16_t c;

        if (iabs(den) < 64)
            continue;
        t = fmul(-a0, cr_recip(iabs(den)));
        if (den < 0)
            t = -t;
        if (t < t0 || t > t1 || t >= best)
            continue;
        hx = ox + fmul(dx, t);
        hy = oy + fmul(dy, t);
        if (hx < 0 || hx >= FIX_ONE || hy < 0 || hy >= FIX_ONE)
            continue;
        c = btex[b][2][(15 - (hy >> 12)) * TEX_SIZE + (hx >> 12)];
        if (c != TEX_CLEAR)
        {
            best = t;
            hit = c;
        }
    }
    *th = best;
    return hit;
}

static void put_line(int py, const uint16_t *line, int w, int s)
{
    int y0 = py * s, x, k;

    if (s == 2)
    {
        uint32_t *a = (uint32_t *)FBADDR(0, y0);
        uint32_t *b = (uint32_t *)FBADDR(0, y0 + 1);
        for (x = 0; x < w; x++)
        {
            uint32_t c = line[x] | ((uint32_t)line[x] << 16);
            a[x] = c;
            b[x] = c;
        }
        return;
    }

    {
        fb_data *row = FBADDR(0, y0);
        int sx = 0, src = 0;
        for (x = 0; x < LCD_WIDTH; x++)
        {
            row[x] = line[src];
            if (++sx == s)
            {
                sx = 0;
                src++;
            }
        }
        for (k = 1; k < s && y0 + k < LCD_HEIGHT; k++)
            memcpy(FBADDR(0, y0 + k), row, LCD_WIDTH * sizeof(fb_data));
    }
}

/* One axis of a ray's set-up: the first boundary, the spacing and the
 * index step. */
static inline void ray_axis(struct ray *r, int a, fix d, fix frac, int stride)
{
    if (d > 0)
    {
        r->td[a] = cr_recip(d);
        r->tm[a] = fmul(FIX_ONE - frac, r->td[a]);
        r->si[a] = stride;
    }
    else if (d < 0)
    {
        r->td[a] = cr_recip(-d);
        r->tm[a] = fmul(frac, r->td[a]);
        r->si[a] = -stride;
    }
    else
    {
        r->td[a] = r->tm[a] = FIX_INF;
        r->si[a] = 0;
    }
}

void cr_render_world(const struct cr_view *view, uint32_t ticks)
{
    struct cr_view clamped = *view;
    const struct cr_view *v = &clamped;
    const int S = v->scale;
    const int W = (LCD_WIDTH + S - 1) / S, H = LCD_HEIGHT / S;
    const fix dstep = HALF_FOV_TAN * 2 / W;
    const uint8_t *blk = cw.blk, *light = cw.light;
    const int xs = 1 << cw.shift, zs = 1 << CW_YBITS;
    const int target = v->target, crack = v->crack;
    const int sky = cr_sky_level(ticks);
    const int wshift = (int)(ticks >> 4);
    int ex, ey, ez, idx0, ytop;
    fix fx, fy, fz, f[3], r[3], u[3], tlim;
    uint16_t line[LCD_WIDTH];
    int px, py, distance = v->distance;
    bool underwater = v->underwater;

    /* The walk's climb test needs the eye below the top layer. */
    if (clamped.y > INT2FIX(CW_H - 1) - 1)
        clamped.y = INT2FIX(CW_H - 1) - 1;
    ex = FIX2INT(v->x);
    ey = FIX2INT(v->y);
    ez = FIX2INT(v->z);
    fx = FIX_FRAC(v->x);
    fy = FIX_FRAC(v->y);
    fz = FIX_FRAC(v->z);
    idx0 = cw_idx(ex, ey, ez);
    ytop = cw.ymax > ey ? cw.ymax : ey;
    if (ytop > CW_H - 2)
        ytop = CW_H - 2;

    build_light(sky);
    build_sky(v, ticks, W, H, dstep);

    if (v->in_lava)
    {
        distance = 2;
        fogcol = cr_rgb(200, 60, 10);
    }
    else if (underwater)
    {
        distance = 10;
        fogcol = cr_scale565(cr_rgb(20, 45, 140), 8 + sky * 24 / 15);
    }
    build_fog(distance, v->in_lava ? 2 : underwater ? 1 : 0);
    tlim = INT2FIX(distance);
    watertint = cr_scale565(cr_rgb(40, 70, 200), 8 + sky * 24 / 15);

    cr_view_basis(v, f, r, u);

    for (py = 0; py < H; py++)
    {
        /* the ray at px = 0 on this row */
        fix vy = (H / 2 - py) * dstep - dstep / 2;
        fix hx0 = -(W / 2) * dstep + dstep / 2;
        fix dx = f[0] + fmul(u[0], vy) + fmul(r[0], hx0);
        fix dy = f[1] + fmul(u[1], vy);
        fix dz = f[2] + fmul(u[2], vy) + fmul(r[2], hx0);
        fix rsx = fmul(r[0], dstep), rsz = fmul(r[2], dstep);
        uint16_t *zrow = zbuf + py * W;

        for (px = 0; px < W; px++, dx += rsx, dz += rsz)
        {
            struct ray ray;
            int axis, b, k, face, texel, lidx, zd;
            fix t, wt = 0;
            bool water = false;
            uint16_t c, wc = 0;
            const uint16_t *tex;

            ray.idx = idx0;
            ray.tlim = tlim;
            ray_axis(&ray, 0, dx, fx, xs);
            ray_axis(&ray, 1, dy, fy, 1);
            ray_axis(&ray, 2, dz, fz, zs);
            ray.ylim = dy > 0 ? ytop : CW_H - 1;

            for (;;)
            {
                axis = walk(&ray, blk);
                if (axis == WALK_FAR)
                    goto far;
                if (axis == WALK_SKY)
                    goto open_sky;

                b = blk[ray.idx];
                k = rkind[b];
                t = ray.tm[axis] - ray.td[axis];

                if (k == RK_END)
                    goto far;
                if (k == RK_WATER)
                {
                    if (!underwater && !water)
                    {
                        /* The surface's own texel, drifting, and the rest
                         * of the ray carries on to whatever is under it. */
                        fix ha, hb;
                        water = true;
                        wt = t;
                        if (axis == 1)
                        {
                            ha = v->x + fmul(dx, t);
                            hb = v->z + fmul(dz, t);
                        }
                        else
                        {
                            ha = axis == 0 ? v->z + fmul(dz, t)
                                           : v->x + fmul(dx, t);
                            hb = v->y + fmul(dy, t);
                        }
                        wc = btex[B_WATER][0][((((hb >> 12) + wshift) & 15)
                                               << TEX_SHIFT)
                                              | (((ha >> 12) + wshift / 2)
                                                 & 15)];
                        wc = cr_scale565(wc, ltab[axis == 1 ? FACE_TOP
                                                  : FACE_X][light[ray.idx]]);
                    }
                    continue;
                }
                if (k == RK_CROSS)
                {
                    fix t1 = ray.tm[0] < ray.tm[1]
                             ? (ray.tm[0] < ray.tm[2] ? ray.tm[0] : ray.tm[2])
                             : (ray.tm[1] < ray.tm[2] ? ray.tm[1] : ray.tm[2]);
                    fix th;
                    c = cross_hit(b, ray.idx, t, t1, v, dx, dy, dz, &th);
                    if (c == TEX_CLEAR)
                        continue;
                    t = th;
                    c = cr_scale565(c, ltab[FACE_FLAT][light[ray.idx]]);
                    if (ray.idx == target)
                        c = cr_mix565(c, 0xffff, 6);
                    goto shaded;
                }
                /* Leaves and glass are one mass with their own kind: the
                 * faces between two of them are not drawn. */
                if (k == RK_CUTOUT && b == blk[ray.idx - ray.si[axis]])
                    continue;

                /* A cube face: which one, and where on it. */
                if (axis == 1)
                {
                    fix hx = v->x + fmul(dx, t), hz = v->z + fmul(dz, t);
                    texel = (((hz >> 12) & 15) << TEX_SHIFT)
                            | ((hx >> 12) & 15);
                    face = ray.si[1] < 0 ? FACE_TOP : FACE_BOTTOM;
                    tex = btex[b][ray.si[1] < 0 ? 0 : 1];
                }
                else
                {
                    fix hy = v->y + fmul(dy, t), ha;
                    if (axis == 0)
                    {
                        ha = v->z + fmul(dz, t);
                        face = FACE_X;
                        if (ray.si[0] < 0)
                            ha = -ha - 1;
                    }
                    else
                    {
                        ha = v->x + fmul(dx, t);
                        face = FACE_Z;
                        if (ray.si[2] > 0)
                            ha = -ha - 1;
                    }
                    texel = ((15 - ((hy >> 12) & 15)) << TEX_SHIFT)
                            | ((ha >> 12) & 15);
                    tex = btex[b][2];
                }
                c = tex[texel];
                if (c == TEX_CLEAR)
                    continue;

                /* Lit by the cell the ray arrived from; a see-through
                 * block carries its own light. */
                lidx = k == RK_CUTOUT ? ray.idx : ray.idx - ray.si[axis];
                c = cr_scale565(c, ltab[face][light[lidx]]);

                if (ray.idx == target)
                {
                    int tu = texel & 15, tv = texel >> TEX_SHIFT;
                    if (tu == 0 || tu == 15 || tv == 0 || tv == 15)
                        c = cr_rgb(20, 20, 20);
                    else if (crack && art->crack[texel] <= crack)
                        c = cr_scale565(c, 9);
                }
                goto shaded;
            }

        shaded:
            if (water)
            {
                c = cr_mix565(c, wc, clampi(15 + ((t - wt) >> 14), 15, 27));
                t = wt;
            }
            else if (underwater)
                c = cr_mix565(c, watertint, 10);
            zd = t >> 8;
            k = fogtab[t >> 12];
            if (k)
                c = cr_mix565(c, fogcol, k);
            goto done;

        far:
            /* Past the fog nothing shows; a ray still climbing there is
             * looking at the sky, and the sky at the horizon is the fog's
             * own colour, so the two meet without a seam. */
            c = (dy > 0 && !underwater && !v->in_lava)
                ? sky_pixel(px, py, dx, dy, dz, v, ticks) : fogcol;
            zd = SKY_DEPTH;
            if (water)
            {
                c = cr_mix565(c, wc, 26);
                zd = wt >> 8;
            }
            goto done;

        open_sky:
            c = underwater ? fogcol : sky_pixel(px, py, dx, dy, dz, v, ticks);
            zd = SKY_DEPTH;
            if (water)
            {
                c = cr_mix565(c, wc, 26);
                zd = wt >> 8;
            }

        done:
            line[px] = c;
            zrow[px] = (uint16_t)(zd > SKY_DEPTH ? SKY_DEPTH : zd);
        }

        if (v->hurt > 0)
            for (px = 0; px < W; px++)
                line[px] = cr_mix565(line[px], cr_rgb(200, 0, 0), v->hurt * 2);
        else if (v->in_lava)
            for (px = 0; px < W; px++)
                line[px] = cr_mix565(line[px], cr_rgb(255, 90, 0), 16);

        put_line(py, line, W, S);

        /* The music is decoded by threads that only run when this one
         * lets them. */
        if ((py & 15) == 15)
            yield();
    }
}

/** sprites **/

void cr_render_sprites(const struct cr_view *v, const struct cr_sprite *sp,
                       int n)
{
    const int S = v->scale;
    const int W = (LCD_WIDTH + S - 1) / S, H = LCD_HEIGHT / S;
    const fix dstep = HALF_FOV_TAN * 2 / W;
    const int sky = cr_sky_level(cw.ticks);
    fix f[3], r[3], u[3];
    int i;

    cr_view_basis(v, f, r, u);
    build_light(sky);

    for (i = 0; i < n; i++)
    {
        const struct cr_sprite *s = &sp[i];
        fix rx = s->x - v->x, ry = s->y - v->y, rz = s->z - v->z;
        fix z = fmul(rx, f[0]) + fmul(ry, f[1]) + fmul(rz, f[2]);
        fix cx, inv, by, ty;
        int sx, y0, y1, h, w, x0, x1, X, Y, lv, zd, cell;
        const uint16_t *img;
        fix du, dv, uu, vv;

        if (z < FIX_ONE / 3 || z > INT2FIX(v->distance))
            continue;
        inv = cr_recip(fmul(z, dstep));
        cx = fmul(rx, r[0]) + fmul(rz, r[2]);
        sx = (W / 2) * S + FIX2INT(fmul(cx, inv) * S);

        /* The image is twice as tall as it is wide and stands s->height
         * blocks from its bottom row to its top; a short mob is the bottom
         * of its image. */
        by = fmul(rx, u[0]) + fmul(ry, u[1]) + fmul(rz, u[2]);
        ty = by + fmul(s->height, u[1]);
        y1 = (H / 2) * S - FIX2INT(fmul(by, inv) * S);
        y0 = (H / 2) * S - FIX2INT(fmul(ty, inv) * S);
        h = y1 - y0;
        if (h < 2)
            continue;
        w = h / 2;
        x0 = sx - w / 2;
        x1 = x0 + w;
        zd = z >> 8;

        cell = cw_inside(FIX2INT(s->x), FIX2INT(s->y) + 1, FIX2INT(s->z))
               ? cw_idx(FIX2INT(s->x), FIX2INT(s->y) + 1, FIX2INT(s->z)) : -1;
        lv = cell >= 0 ? ltab[FACE_FLAT][cw.light[cell]] : 32;

        img = art->sprite[s->id];
        du = INT2FIX(SPR_W) / (w ? w : 1);
        dv = INT2FIX(SPR_H) / h;

        for (X = x0 < 0 ? 0 : x0, uu = (X - x0) * du;
             X < x1 && X < LCD_WIDTH; X++, uu += du)
        {
            int col = FIX2INT(uu), zcol = X / S;
            if (col >= SPR_W)
                break;
            for (Y = y0 < 0 ? 0 : y0, vv = (Y - y0) * dv;
                 Y < y1 && Y < LCD_HEIGHT; Y++, vv += dv)
            {
                int row = FIX2INT(vv);
                uint16_t c;
                if (row >= SPR_H)
                    break;
                c = img[row * SPR_W + col];
                if (c == TEX_CLEAR || zbuf[(Y / S) * W + zcol] <= zd)
                    continue;
                c = cr_scale565(c, lv);
                if (s->flash)
                    c = cr_mix565(c, cr_rgb(255, 0, 0), 14);
                *FBADDR(X, Y) = c;
            }
        }
    }
}
