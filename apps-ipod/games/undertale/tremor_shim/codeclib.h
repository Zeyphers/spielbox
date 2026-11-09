/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the few Rockbox codec macros libtremor expects.
 * libtremor is built from lib/rbcodec/codecs/libtremor unchanged; its
 * config-tremor.h includes "codeclib.h", and this file stands in for the
 * firmware one so the decoder can live in the game's object instead of a
 * .codec.
 ****************************************************************************/

#ifndef UT_TREMOR_CODECLIB_H
#define UT_TREMOR_CODECLIB_H

#include <stddef.h>
#include <stdint.h>

#ifndef ICODE_ATTR
#define ICODE_ATTR
#endif
#ifndef ICODE_ATTR_TREMOR_NOT_MDCT
#define ICODE_ATTR_TREMOR_NOT_MDCT
#endif
#ifndef ICONST_ATTR
#define ICONST_ATTR
#endif
#ifndef IBSS_ATTR
#define IBSS_ATTR
#endif
#ifndef MEM_ALIGN_ATTR
#define MEM_ALIGN_ATTR
#endif
#ifndef MEM_ALIGN_UP
#define MEM_ALIGN_UP(x) (x)
#endif
#ifndef MEM_ALIGN_DOWN
#define MEM_ALIGN_DOWN(x) (x)
#endif
#ifndef DEBUGF
#define DEBUGF(...) ((void)0)
#endif
#ifndef LIKELY
#define LIKELY(x) __builtin_expect(!!(x), 1)
#endif
#ifndef UNLIKELY
#define UNLIKELY(x) __builtin_expect(!!(x), 0)
#endif

/* Implemented by lib/rbcodec/codecs/lib/mdct.c. */
void ff_imdct_half(unsigned int nbits, int32_t *output,
                   const int32_t *input);

/* Both PodBox targets are little-endian; letoh32() is the identity. */
#ifndef letoh32
#define letoh32(x) ((uint32_t)(x))
#endif
#ifndef htole32
#define htole32(x) ((uint32_t)(x))
#endif

#endif /* UT_TREMOR_CODECLIB_H */
