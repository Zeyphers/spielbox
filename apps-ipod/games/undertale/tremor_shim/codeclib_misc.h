/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the fixed-point multiply primitives libtremor's
 * misc.h takes from Rockbox's codeclib_misc.h. Only the arithmetic is
 * copied; the asm headers misc.h includes itself follow this shim.
 ****************************************************************************/

#ifndef _CODECLIB_MISC_H_
#define _CODECLIB_MISC_H_

#include <stdint.h>

#ifndef _LOW_ACCURACY_

#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
union magic {
    struct {
        int32_t hi;
        int32_t lo;
    } halves;
    int64_t whole;
};
#else
union magic {
    struct {
        int32_t lo;
        int32_t hi;
    } halves;
    int64_t whole;
};
#endif

#ifndef INCL_OPTIMIZED_MULT32
#define INCL_OPTIMIZED_MULT32
static inline int32_t MULT32(int32_t x, int32_t y)
{
    union magic magic;

    magic.whole = (int64_t)x * y;
    return magic.halves.hi;
}
#endif

#ifndef INCL_OPTIMIZED_MULT31
#define INCL_OPTIMIZED_MULT31
static inline int32_t MULT31(int32_t x, int32_t y)
{
    return MULT32(x, y) << 1;
}
#endif

#ifndef INCL_OPTIMIZED_MULT31_SHIFT15
#define INCL_OPTIMIZED_MULT31_SHIFT15
static inline int32_t MULT31_SHIFT15(int32_t x, int32_t y)
{
    union magic magic;

    magic.whole = (int64_t)x * y;
    return ((uint32_t)magic.halves.lo >> 15) | (magic.halves.hi << 17);
}
#endif

#ifndef INCL_OPTIMIZED_MULT31_SHIFT16
#define INCL_OPTIMIZED_MULT31_SHIFT16
static inline int32_t MULT31_SHIFT16(int32_t x, int32_t y)
{
    union magic magic;

    magic.whole = (int64_t)x * y;
    return ((uint32_t)magic.halves.lo >> 16) | (magic.halves.hi << 16);
}
#endif

/* The three macro forms below are called with outputs that alias inputs
 * (fft-ffmpeg_arm.h passes t5, t6 as both), so every input is read before
 * either output is written, as the ARM assembly versions do. */
#ifndef INCL_OPTIMIZED_XPROD32
#define INCL_OPTIMIZED_XPROD32
#define XPROD32(_a, _b, _t, _v, _x, _y) \
    { int32_t x_ = MULT32(_a, _t) + MULT32(_b, _v); \
      int32_t y_ = MULT32(_b, _t) - MULT32(_a, _v); \
      (_x) = x_; (_y) = y_; }
#endif

#ifndef INCL_OPTIMIZED_XPROD31
#define INCL_OPTIMIZED_XPROD31
static inline void XPROD31(int32_t a, int32_t b, int32_t t, int32_t v,
                           int32_t *x, int32_t *y)
{
    *x = MULT31(a, t) + MULT31(b, v);
    *y = MULT31(b, t) - MULT31(a, v);
}
#endif

#ifndef INCL_OPTIMIZED_XNPROD31
#define INCL_OPTIMIZED_XNPROD31
static inline void XNPROD31(int32_t a, int32_t b, int32_t t, int32_t v,
                            int32_t *x, int32_t *y)
{
    *x = MULT31(a, t) - MULT31(b, v);
    *y = MULT31(b, t) + MULT31(a, v);
}
#endif

#ifndef INCL_OPTIMIZED_XPROD31_R
#define INCL_OPTIMIZED_XPROD31_R
#define XPROD31_R(_a, _b, _t, _v, _x, _y) \
    { int32_t x_ = MULT31(_a, _t) + MULT31(_b, _v); \
      int32_t y_ = MULT31(_b, _t) - MULT31(_a, _v); \
      _x = x_; _y = y_; }
#endif

#ifndef INCL_OPTIMIZED_XNPROD31_R
#define INCL_OPTIMIZED_XNPROD31_R
#define XNPROD31_R(_a, _b, _t, _v, _x, _y) \
    { int32_t x_ = MULT31(_a, _t) - MULT31(_b, _v); \
      int32_t y_ = MULT31(_b, _t) + MULT31(_a, _v); \
      _x = x_; _y = y_; }
#endif

static inline int32_t VFLOAT_MULT(int32_t a, int32_t ap, int32_t b,
                                  int32_t bp, int32_t *p)
{
    if (a && b)
    {
#ifndef _LOW_ACCURACY_
        *p = ap + bp + 32;
        return MULT32(a, b);
#else
        *p = ap + bp + 31;
        return (a >> 15) * (b >> 16);
#endif
    }
    return 0;
}

static inline int32_t VFLOAT_ADD(int32_t a, int32_t ap, int32_t b,
                                 int32_t bp, int32_t *p)
{
    if (!a)
    {
        *p = bp;
        return b;
    }
    if (!b)
    {
        *p = ap;
        return a;
    }
    if (ap > bp)
    {
        int shift = ap - bp + 1;

        *p = ap + 1;
        a >>= 1;
        b = shift < 32 ? (b + (1 << (shift - 1))) >> shift : 0;
    }
    else
    {
        int shift = bp - ap + 1;

        *p = bp + 1;
        b >>= 1;
        a = shift < 32 ? (a + (1 << (shift - 1))) >> shift : 0;
    }
    a += b;
    if ((a & 0xc0000000) == 0xc0000000 || (a & 0xc0000000) == 0)
    {
        a <<= 1;
        (*p)--;
    }
    return a;
}

#endif /* !_LOW_ACCURACY_ */

#endif /* _CODECLIB_MISC_H_ */
