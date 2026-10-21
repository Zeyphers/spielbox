/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Tables and the few functions behind craft_math.h.
 ****************************************************************************/

#include "games/craft/craft_math.h"

/* sin over the first quarter turn, 16.16, one entry per angle unit. */
static const int32_t sin_q[ANG_QUARTER + 1] = {
    0, 402, 804, 1206, 1608, 2010, 2412, 2814,
    3216, 3617, 4019, 4420, 4821, 5222, 5623, 6023,
    6424, 6824, 7224, 7623, 8022, 8421, 8820, 9218,
    9616, 10014, 10411, 10808, 11204, 11600, 11996, 12391,
    12785, 13180, 13573, 13966, 14359, 14751, 15143, 15534,
    15924, 16314, 16703, 17091, 17479, 17867, 18253, 18639,
    19024, 19409, 19792, 20175, 20557, 20939, 21320, 21699,
    22078, 22457, 22834, 23210, 23586, 23961, 24335, 24708,
    25080, 25451, 25821, 26190, 26558, 26925, 27291, 27656,
    28020, 28383, 28745, 29106, 29466, 29824, 30182, 30538,
    30893, 31248, 31600, 31952, 32303, 32652, 33000, 33347,
    33692, 34037, 34380, 34721, 35062, 35401, 35738, 36075,
    36410, 36744, 37076, 37407, 37736, 38064, 38391, 38716,
    39040, 39362, 39683, 40002, 40320, 40636, 40951, 41264,
    41576, 41886, 42194, 42501, 42806, 43110, 43412, 43713,
    44011, 44308, 44604, 44898, 45190, 45480, 45769, 46056,
    46341, 46624, 46906, 47186, 47464, 47741, 48015, 48288,
    48559, 48828, 49095, 49361, 49624, 49886, 50146, 50404,
    50660, 50914, 51166, 51417, 51665, 51911, 52156, 52398,
    52639, 52878, 53114, 53349, 53581, 53812, 54040, 54267,
    54491, 54714, 54934, 55152, 55368, 55582, 55794, 56004,
    56212, 56418, 56621, 56823, 57022, 57219, 57414, 57607,
    57798, 57986, 58172, 58356, 58538, 58718, 58896, 59071,
    59244, 59415, 59583, 59750, 59914, 60075, 60235, 60392,
    60547, 60700, 60851, 60999, 61145, 61288, 61429, 61568,
    61705, 61839, 61971, 62101, 62228, 62353, 62476, 62596,
    62714, 62830, 62943, 63054, 63162, 63268, 63372, 63473,
    63572, 63668, 63763, 63854, 63944, 64031, 64115, 64197,
    64277, 64354, 64429, 64501, 64571, 64639, 64704, 64766,
    64827, 64884, 64940, 64993, 65043, 65091, 65137, 65180,
    65220, 65259, 65294, 65328, 65358, 65387, 65413, 65436,
    65457, 65476, 65492, 65505, 65516, 65525, 65531, 65535,
    65536,
};

fix cr_sin(int a)
{
    a &= ANG_MASK;
    if (a < ANG_QUARTER)
        return sin_q[a];
    if (a < 2 * ANG_QUARTER)
        return sin_q[2 * ANG_QUARTER - a];
    if (a < 3 * ANG_QUARTER)
        return -sin_q[a - 2 * ANG_QUARTER];
    return -sin_q[ANG_FULL - a];
}

fix cr_cos(int a)
{
    return cr_sin(a + ANG_QUARTER);
}

int cr_atan2(fix y, fix x)
{
    /* Binary search on the octant's tangent is plenty for aiming. */
    int ax = iabs(x), ay = iabs(y), a, lo = 0, hi = ANG_QUARTER / 2;

    if (ax == 0 && ay == 0)
        return 0;

    if (ay <= ax)
    {
        /* angle in 0..128 with tan = ay/ax */
        while (lo < hi)
        {
            int mid = (lo + hi + 1) >> 1;
            /* sin(mid)*ax <= cos(mid)*ay  <=>  tan(mid) <= ay/ax */
            if ((int64_t)sin_q[mid] * ax <= (int64_t)sin_q[ANG_QUARTER - mid] * ay)
                lo = mid;
            else
                hi = mid - 1;
        }
        a = lo;
    }
    else
    {
        while (lo < hi)
        {
            int mid = (lo + hi + 1) >> 1;
            if ((int64_t)sin_q[mid] * ay <= (int64_t)sin_q[ANG_QUARTER - mid] * ax)
                lo = mid;
            else
                hi = mid - 1;
        }
        a = ANG_QUARTER - lo;
    }

    if (x < 0)
        a = 2 * ANG_QUARTER - a;
    if (y < 0)
        a = -a;
    return a & ANG_MASK;
}

int32_t cr_recip_tab[1 << RECIP_BITS];

fix cr_sqrt(fix v)
{
    /* Integer sqrt of v << 16 gives 16.16 directly. */
    uint64_t x = (uint64_t)(uint32_t)(v < 0 ? 0 : v) << FIX_SHIFT;
    uint64_t r = 0, bit = (uint64_t)1 << 46;

    while (bit > x)
        bit >>= 2;
    while (bit)
    {
        if (x >= r + bit)
        {
            x -= r + bit;
            r = (r >> 1) + bit;
        }
        else
            r >>= 1;
        bit >>= 2;
    }
    return (fix)r;
}

static inline fix lattice(int x, int z, uint32_t seed)
{
    return (fix)(cr_hash3(x, 0, z, seed) & 0x1ffff) - FIX_ONE;
}

/* 3t^2 - 2t^3 on a 16.16 t in 0..1 */
static inline fix smooth(fix t)
{
    return fmul(fmul(t, t), INT2FIX(3) - 2 * t);
}

static inline int floordiv(int a, int b)
{
    return a >= 0 ? a / b : -((-a + b - 1) / b);
}

fix cr_noise2(int x, int z, int scale, uint32_t seed)
{
    int cx = floordiv(x, scale), cz = floordiv(z, scale);
    fix tx = smooth((x - cx * scale) * FIX_ONE / scale);
    fix tz = smooth((z - cz * scale) * FIX_ONE / scale);
    fix a = lattice(cx, cz, seed), b = lattice(cx + 1, cz, seed);
    fix c = lattice(cx, cz + 1, seed), d = lattice(cx + 1, cz + 1, seed);
    fix ab = a + fmul(b - a, tx);
    fix cd = c + fmul(d - c, tx);
    return ab + fmul(cd - ab, tz);
}

fix cr_fbm2(int x, int z, int scale, int octaves, uint32_t seed)
{
    fix sum = 0, amp = FIX_ONE, norm = 0;

    while (octaves-- > 0 && scale > 0)
    {
        sum += fmul(cr_noise2(x, z, scale, seed), amp);
        norm += amp;
        amp >>= 1;
        scale >>= 1;
        seed = seed * 747796405u + 2891336453u;
    }
    return fdiv(sum, norm);
}

void cr_math_init(void)
{
    int i;

    for (i = 0; i < (1 << RECIP_BITS); i++)
    {
        /* M = 1 + (i + 0.5)/512, so 2^30/M = 2^40 / (2 * (512 + i) + 1) */
        uint64_t den = (uint64_t)(2 * ((1 << RECIP_BITS) + i) + 1);
        cr_recip_tab[i] = (int32_t)(((uint64_t)1 << 40) / den);
    }
}
