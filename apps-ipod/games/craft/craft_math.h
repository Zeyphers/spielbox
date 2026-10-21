/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * PodCraft's arithmetic. Neither target has an FPU and the 6G's ARM926 has
 * no divide instruction, so everything is 16.16 fixed point and the inner
 * loops take reciprocals from a table rather than dividing.
 *
 * Angles are 1024 to the turn.
 ****************************************************************************/

#ifndef CRAFT_MATH_H
#define CRAFT_MATH_H

#include <stdint.h>
#include <stdbool.h>

typedef int32_t fix;

#define FIX_SHIFT   16
#define FIX_ONE     (1 << FIX_SHIFT)
#define FIX_HALF    (1 << (FIX_SHIFT - 1))
#define INT2FIX(i)  ((fix)(i) << FIX_SHIFT)
#define FIX2INT(f)  ((int)((f) >> FIX_SHIFT))   /* floor, for either sign */
#define FIX_FRAC(f) ((f) & (FIX_ONE - 1))

#define ANG_FULL    1024
#define ANG_QUARTER 256
#define ANG_MASK    (ANG_FULL - 1)

/* What a reciprocal saturates to: far enough that a ray never steps along an
 * axis it is parallel to, near enough that adding it to a t never overflows. */
#define FIX_INF     0x3fffffff

static inline fix fmul(fix a, fix b)
{
    return (fix)(((int64_t)a * b) >> FIX_SHIFT);
}

static inline fix fdiv(fix a, fix b)
{
    return (fix)(((int64_t)a << FIX_SHIFT) / b);
}

static inline int iabs(int v)
{
    return v < 0 ? -v : v;
}

static inline int clampi(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

fix cr_sin(int a);
fix cr_cos(int a);

/* atan2 in angle units, for pointing mobs at the player. */
int cr_atan2(fix y, fix x);

/* 1/v for a positive 16.16 v, to about 0.1%; FIX_INF for anything under
 * 1/1024. Inline because the renderer takes three per pixel.
 *
 * v = M * 2^(31-n) in raw units with M in 1..2, so 2^32/v = 2^(n+1)/M, and
 * the table holds 2^30/M for M's top nine fraction bits. */
#define RECIP_BITS 9
extern int32_t cr_recip_tab[1 << RECIP_BITS];

static inline fix cr_recip(fix v)
{
    int n, i;

    if (v < 64)
        return FIX_INF;
    n = __builtin_clz((uint32_t)v);
    i = (int)(((uint32_t)v << n) >> (31 - RECIP_BITS)) & ((1 << RECIP_BITS) - 1);
    if (n <= 29)
        return cr_recip_tab[i] >> (29 - n);
    return cr_recip_tab[i] << (n - 29);
}

/* sqrt of a 16.16 value, as 16.16. */
fix cr_sqrt(fix v);

/* xorshift32. A zero state stays zero, so seeds are forced odd. */
static inline uint32_t cr_rand(uint32_t *s)
{
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

/* 0 .. n-1 */
static inline int cr_rand_n(uint32_t *s, int n)
{
    return (int)((cr_rand(s) >> 8) % (uint32_t)n);
}

/* A position's own random number, the same every time it is asked. */
static inline uint32_t cr_hash3(int x, int y, int z, uint32_t seed)
{
    uint32_t h = seed ^ ((uint32_t)x * 374761393u)
                      ^ ((uint32_t)y * 668265263u)
                      ^ ((uint32_t)z * 2246822519u);
    h = (h ^ (h >> 13)) * 1274126177u;
    return h ^ (h >> 16);
}

/* Smooth value noise in -FIX_ONE..FIX_ONE, one lattice cell per 'scale'
 * blocks; and the same summed over octaves. */
fix cr_noise2(int x, int z, int scale, uint32_t seed);
fix cr_fbm2(int x, int z, int scale, int octaves, uint32_t seed);

void cr_math_init(void);

#endif /* CRAFT_MATH_H */
