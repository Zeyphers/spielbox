/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the float maths the engine needs. The cross
 * toolchain has no libm, so these are computed in software. They are the
 * portable versions of what libm would give; accuracy is enough for
 * GameMaker's float real type, not for a calculator.
 ****************************************************************************/

#include <stdint.h>
#include <math.h>

#include "ut_cinnamon_compat.h"

#define UT_PI       3.14159265358979323846f
#define UT_HALF_PI  1.57079632679489661923f
#define UT_LN2      0.69314718055994530942f
#define UT_INV_LN2  1.44269504088896340736f

float fabsf(float x)
{
    return x < 0.0f ? -x : x;
}

double fabs(double x)
{
    return x < 0.0 ? -x : x;
}

/* From the IEEE bits: no 64-bit conversions, which are library calls on the
 * ARM926. Matches the conversion-based version it replaced for all 2^32
 * floats, including +0 for -0 and a fraction's floor below zero. */
float floorf(float x)
{
    union
    {
        float f;
        uint32_t u;
    } b = { x };
    uint32_t mag = b.u & 0x7FFFFFFFu;
    uint32_t frac;
    int32_t e;

    if (mag >= 0x4B000000u)     /* |x| >= 2^23, infinity or NaN */
        return x;
    if (mag == 0)
        return 0.0f;
    e = (int32_t)(mag >> 23) - 127;
    if (e < 0)                  /* 0 < |x| < 1 */
        return (b.u >> 31) ? -1.0f : 0.0f;
    frac = 0x7FFFFFu >> e;
    if ((mag & frac) == 0)
        return x;
    b.u &= ~frac;
    return (b.u >> 31) ? b.f - 1.0f : b.f;
}

double floor(double x)
{
    return (double)floorf((float)x);
}

float ceilf(float x)
{
    return -floorf(-x);
}

double ceil(double x)
{
    return -floor((double)x);
}

float truncf(float x)
{
    return x < 0.0f ? ceilf(x) : floorf(x);
}

double trunc(double x)
{
    return x < 0.0 ? ceil(x) : floor(x);
}

float roundf(float x)
{
    return x < 0.0f ? ceilf(x - 0.5f) : floorf(x + 0.5f);
}

double round(double x)
{
    return x < 0.0 ? ceil(x - 0.5) : floor(x + 0.5);
}

/* fdlibm's digit-by-digit square root: integer operations only, rounded to
 * nearest like an FPU's (checked against every positive float). */
float sqrtf(float x)
{
    union { float f; int32_t i; } v = { x };
    int32_t ix = v.i, m, s, q, t;
    uint32_t r;

    if ((ix & 0x7fffffff) == 0)
        return 0.0f;
    if (ix < 0)
        return 0.0f / 0.0f;
    if (ix >= 0x7f800000)
        return x;
    m = ix >> 23;
    if (m == 0)
    {
        int32_t i;

        for (i = 0; (ix & 0x00800000) == 0; i++)
            ix <<= 1;
        m -= i - 1;
    }
    m -= 127;
    ix = (ix & 0x007fffff) | 0x00800000;
    if (m & 1)
        ix += ix;
    m >>= 1;
    ix += ix;
    q = s = 0;
    r = 0x01000000;
    while (r != 0)
    {
        t = s + (int32_t) r;
        if (t <= ix)
        {
            s = t + (int32_t) r;
            ix -= t;
            q += (int32_t) r;
        }
        ix += ix;
        r >>= 1;
    }
    if (ix != 0)
        q += q & 1;
    v.i = (q >> 1) + 0x3f000000 + (m << 23);
    return v.f;
}

double sqrt(double x)
{
    return (double)sqrtf((float)x);
}

/* Quadrant reduction by pi/2 in three parts, then short polynomials on
 * [-pi/4, pi/4]: no divides, about 7e-8 worst error over the angles a game
 * uses. Very large or NaN arguments are folded by fmodf first. */
static float sin_kernel(float r)
{
    float z = r * r;

    return r + r * z * (-1.6666654611e-1f + z * (8.3321608736e-3f +
                                                 z * -1.9515295891e-4f));
}

static float cos_kernel(float r)
{
    float z = r * r;

    return 1.0f + z * (-0.5f + z * (4.166664568298827e-2f +
                                    z * (-1.388731625493765e-3f +
                                         z * 2.443315711809948e-5f)));
}

static float sin_quadrant(float x, int quarter)
{
    float ax = x < 0.0f ? -x : x;
    float fk, kf, r;
    int k;

    if (!(ax < 8192.0f))
    {
        if (x != x)
            return x;
        x = fmodf(x, 2.0f * UT_PI);
    }
    fk = x * 0.63661977236758134308f;
    k = (int)(fk + (fk < 0.0f ? -0.5f : 0.5f));
    kf = (float)k;
    r = ((x - kf * 1.5703125f) - kf * 4.8351287841796875e-4f) -
        kf * 3.13916473e-07f;
    switch ((k + quarter) & 3)
    {
        case 0:
            return sin_kernel(r);
        case 1:
            return cos_kernel(r);
        case 2:
            return -sin_kernel(r);
        default:
            return -cos_kernel(r);
    }
}

float sinf(float x)
{
    return sin_quadrant(x, 0);
}

/* sinf and cosf of one angle with one reduction: the same values, since
 * each is sin_quadrant's kernel for its quarter of the same k and r. */
void ut_sincosf(float x, float *s, float *c)
{
    float ax = x < 0.0f ? -x : x;
    float fk, kf, r, sk, ck;
    int k;

    if (!(ax < 8192.0f))
    {
        if (x != x)
        {
            *s = x;
            *c = x;
            return;
        }
        x = fmodf(x, 2.0f * UT_PI);
    }
    fk = x * 0.63661977236758134308f;
    k = (int)(fk + (fk < 0.0f ? -0.5f : 0.5f));
    kf = (float)k;
    r = ((x - kf * 1.5703125f) - kf * 4.8351287841796875e-4f) -
        kf * 3.13916473e-07f;
    sk = sin_kernel(r);
    ck = cos_kernel(r);
    switch (k & 3)
    {
        case 0: *s = sk; *c = ck; break;
        case 1: *s = ck; *c = -sk; break;
        case 2: *s = -sk; *c = -ck; break;
        default: *s = -ck; *c = sk; break;
    }
}

double sin(double x)
{
    return (double)sinf((float)x);
}

float cosf(float x)
{
    return sin_quadrant(x, 1);
}

double cos(double x)
{
    return (double)cosf((float)x);
}

float tanf(float x)
{
    float c = cosf(x);

    return c == 0.0f ? 0.0f / 0.0f : sinf(x) / c;
}

double tan(double x)
{
    return (double)tanf((float)x);
}

float atanf(float x)
{
    int invert = 0;
    float sign = 1.0f;
    float x2, sum;

    if (x != x)
        return x;
    if (x < 0.0f)
    {
        sign = -1.0f;
        x = -x;
    }
    if (x > 1.0f)
    {
        invert = 1;
        x = 1.0f / x;
    }

    x2 = x * x;
    sum = x * (0.9998660f + x2 * (-0.3302995f + x2 * (0.1801410f
          + x2 * (-0.0851330f + x2 * 0.0208351f))));

    if (invert)
        sum = UT_HALF_PI - sum;
    return sign * sum;
}

double atan(double x)
{
    return (double)atanf((float)x);
}

float atan2f(float y, float x)
{
    if (x > 0.0f)
        return atanf(y / x);
    if (x < 0.0f)
        return y >= 0.0f ? atanf(y / x) + UT_PI : atanf(y / x) - UT_PI;
    if (y > 0.0f)
        return UT_HALF_PI;
    if (y < 0.0f)
        return -UT_HALF_PI;
    return 0.0f;
}

double atan2(double y, double x)
{
    return (double)atan2f((float)y, (float)x);
}

float asinf(float x)
{
    if (x > 1.0f || x < -1.0f)
        return 0.0f / 0.0f;
    return atan2f(x, sqrtf(1.0f - x * x));
}

double asin(double x)
{
    return (double)asinf((float)x);
}

float acosf(float x)
{
    return UT_HALF_PI - asinf(x);
}

double acos(double x)
{
    return (double)acosf((float)x);
}

float fmodf(float x, float y)
{
    float q;

    if (y == 0.0f || x != x || y != y)
        return 0.0f / 0.0f;
    q = truncf(x / y);
    return x - q * y;
}

double fmod(double x, double y)
{
    return (double)fmodf((float)x, (float)y);
}

float frexpf(float x, int *exp)
{
    union
    {
        float f;
        uint32_t u;
    } v;
    uint32_t e;

    if (x == 0.0f || x != x || x == 1.0f / 0.0f || x == -1.0f / 0.0f)
    {
        if (exp)
            *exp = 0;
        return x;
    }

    v.f = x;
    e = (v.u >> 23) & 0xff;
    if (e == 0)
    {
        v.f = x * 8388608.0f;
        v.f = frexpf(v.f, exp);
        if (exp)
            *exp -= 23;
        return v.f;
    }

    if (exp)
        *exp = (int)e - 126;
    v.u = (v.u & 0x807fffffu) | (126u << 23);
    return v.f;
}

double frexp(double x, int *exp)
{
    return (double)frexpf((float)x, exp);
}

float ldexpf(float x, int exp)
{
    while (exp > 0)
    {
        x *= 2.0f;
        exp--;
    }
    while (exp < 0)
    {
        x *= 0.5f;
        exp++;
    }
    return x;
}

double ldexp(double x, int exp)
{
    return (double)ldexpf((float)x, exp);
}

float expf(float x)
{
    float k, r, term, sum;
    int n, i;

    if (x > 88.0f)
        return 1.0f / 0.0f;
    if (x < -88.0f)
        return 0.0f;

    k = roundf(x * UT_INV_LN2);
    r = x - k * UT_LN2;
    n = (int)k;

    term = 1.0f;
    sum = 1.0f;
    for (i = 1; i < 12; i++)
    {
        term *= r / (float)i;
        sum += term;
    }
    return ldexpf(sum, n);
}

double exp(double x)
{
    return (double)expf((float)x);
}

float logf(float x)
{
    float m, z, z2, term, sum;
    int e, i;

    if (x < 0.0f)
        return 0.0f / 0.0f;
    if (x == 0.0f)
        return -1.0f / 0.0f;
    if (x == 1.0f / 0.0f)
        return x;

    m = frexpf(x, &e);
    if (m < 0.70710678f)
    {
        m *= 2.0f;
        e--;
    }
    z = (m - 1.0f) / (m + 1.0f);
    z2 = z * z;
    term = z;
    sum = z;
    for (i = 3; i < 30; i += 2)
    {
        term *= z2;
        sum += term / (float)i;
    }
    return 2.0f * sum + (float)e * UT_LN2;
}

double log(double x)
{
    return (double)logf((float)x);
}

float log2f(float x)
{
    return logf(x) * UT_INV_LN2;
}

double log2(double x)
{
    return (double)log2f((float)x);
}

float log10f(float x)
{
    return logf(x) * 0.43429448190325182765f;
}

double log10(double x)
{
    return (double)log10f((float)x);
}

float powf(float x, float y)
{
    float result = 1.0f;
    int n;
    int negative = 0;

    if (y == 0.0f)
        return 1.0f;
    if (x == 0.0f)
        return y < 0.0f ? 1.0f / 0.0f : 0.0f;
    if (x < 0.0f)
    {
        if (y != floorf(y))
            return 0.0f / 0.0f;
        negative = ((int)y) & 1;
        x = -x;
    }

    if (y == floorf(y) && y >= -64.0f && y <= 64.0f)
    {
        n = (int)y;
        if (n < 0)
        {
            n = -n;
            x = 1.0f / x;
        }
        while (n)
        {
            if (n & 1)
                result *= x;
            x *= x;
            n >>= 1;
        }
    }
    else
    {
        result = expf(y * logf(x));
    }

    return negative ? -result : result;
}

double pow(double x, double y)
{
    return (double)powf((float)x, (float)y);
}

float fmaxf(float x, float y)
{
    if (x != x)
        return y;
    if (y != y)
        return x;
    return x > y ? x : y;
}

double fmax(double x, double y)
{
    return (double)fmaxf((float)x, (float)y);
}

float fminf(float x, float y)
{
    if (x != x)
        return y;
    if (y != y)
        return x;
    return x < y ? x : y;
}

double fmin(double x, double y)
{
    return (double)fminf((float)x, (float)y);
}

float copysignf(float x, float y)
{
    union
    {
        float f;
        uint32_t u;
    } a, b;

    a.f = x;
    b.f = y;
    a.u = (a.u & 0x7fffffffu) | (b.u & 0x80000000u);
    return a.f;
}

double copysign(double x, double y)
{
    return (double)copysignf((float)x, (float)y);
}

float nextafterf(float x, float y)
{
    union
    {
        float f;
        uint32_t u;
    } v;

    if (x != x || y != y)
        return x + y;
    if (x == y)
        return y;
    if (x == 0.0f)
        return copysignf(1.0e-45f, y);

    v.f = x;
    if ((y > x) == (x > 0.0f))
        v.u++;
    else
        v.u--;
    return v.f;
}

double nextafter(double x, double y)
{
    return (double)nextafterf((float)x, (float)y);
}
