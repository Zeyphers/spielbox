#ifndef _BS_REAL_TYPE_H_
#define _BS_REAL_TYPE_H_

#include "common.h"
#include <math.h>
#include <stdint.h>
#include <stdlib.h>

#ifndef INFINITY
#define INFINITY ((float)1e39)
#endif

#ifdef NO_ISNAN
#define isnan(x) (x != x)
#endif
#ifdef NO_ISINF
#define isinf(x) ((x) == INFINITY || (x) == -INFINITY)
#endif

#ifdef USE_FLOAT_REALS

typedef float GMLReal;

#define GMLReal_sin sinf
#define GMLReal_cos cosf
#define GMLReal_tan tanf
#define GMLReal_acos acosf
#define GMLReal_asin asinf
#define GMLReal_atan atanf
#define GMLReal_atan2 atan2f
#define GMLReal_sqrt sqrtf
#define GMLReal_fabs fabsf
#define GMLReal_fmod fmodf
#define GMLReal_floor floorf
#define GMLReal_ceil ceilf
#define GMLReal_round roundf
#define GMLReal_pow powf
#define GMLReal_log logf
#define GMLReal_log2 log2f
#define GMLReal_log10 log10f
#define GMLReal_fmax fmaxf
#define GMLReal_fmin fminf
#define GMLReal_nextafter nextafterf
#define GMLReal_strtod(str, endptr) strtof(str, endptr)

#else

typedef double GMLReal;

#define GMLReal_sin sin
#define GMLReal_cos cos
#define GMLReal_tan tan
#define GMLReal_acos acos
#define GMLReal_asin asin
#define GMLReal_atan atan
#define GMLReal_atan2 atan2
#define GMLReal_sqrt sqrt
#define GMLReal_fabs fabs
#define GMLReal_fmod fmod
#define GMLReal_floor floor
#define GMLReal_ceil ceil
#define GMLReal_round round
#define GMLReal_pow pow
#define GMLReal_log log
#define GMLReal_log2 log2
#define GMLReal_log10 log10
#define GMLReal_fmax fmax
#define GMLReal_fmin fmin
#define GMLReal_nextafter nextafter
#define GMLReal_strtod(str, endptr) strtod(str, endptr)

#endif

// Round-half-to-even (banker's rounding).
// While the original runner uses "llrint(double)", we use our own banker's rounding implementation to avoid quirks in specific platforms (like the PlayStation 2) having different llrint rounding implementations.
static inline GMLReal GMLReal_bankersRound(GMLReal v) {
#ifdef USE_FLOAT_REALS
    /* Below 2^22, from the IEEE bits: no software-float call at all. A zero
     * result is +0 unless the input was itself a zero. Checked against the
     * float arithmetic it replaces for every float in the range. */
    union { float f; uint32_t u; } b = { v };
    uint32_t mag = b.u & 0x7FFFFFFFu;

    if (mag == 0) return v;
    if (mag < 0x4A800000u) {            /* |v| < 2^22 */
        int32_t e = (int32_t) (mag >> 23) - 127;
        uint32_t sh, mask, half, rem;

        if (e < -1) return 0.0f;        /* |v| < 0.5 */
        if (e == -1) {                  /* 0.5 <= |v| < 1 */
            if (mag == 0x3F000000u) return 0.0f;
            b.u = (b.u & 0x80000000u) | 0x3F800000u;
            return b.f;
        }
        sh = 23u - (uint32_t) e;
        mask = (1u << sh) - 1u;
        half = 1u << (sh - 1u);
        rem = mag & mask;
        mag &= ~mask;
        if (rem > half || (rem == half && (mag & (1u << sh)) != 0))
            mag += 1u << sh;
        b.u = (b.u & 0x80000000u) | mag;
        return b.f;
    }
#endif
    if (isnan(v) || isinf(v)) return v;
    GMLReal f = GMLReal_floor(v);
    GMLReal frac = v - f;
    if (0.5 > frac) return f;
    if (frac > 0.5) return f + 1.0;
    // Exactly halfway: round to the even neighbor.
    int64_t fi = (int64_t) f;
    return (fi & 1) == 0 ? f : f + 1.0;
}

#endif /* _BS_REAL_TYPE_H_ */
