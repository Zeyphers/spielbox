/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: keep the embedded Vorbis decoder out of IRAM.
 * config.h sets USE_IRAM for the player, which makes libtremor place its
 * window tables and PCM buffers in the small core IRAM. The decoder is a
 * second copy of that code, and the Undertale object already fills the
 * remaining IRAM with the engine's own code. Forced after config.h so
 * config-tremor.h sees it undefined.
 ****************************************************************************/

#ifndef UT_TREMOR_NO_IRAM_H
#define UT_TREMOR_NO_IRAM_H

#ifdef USE_IRAM
#undef USE_IRAM
#endif

/* config.h also routes constant tables to .irodata through this attribute. */
#ifdef ICONST_ATTR
#undef ICONST_ATTR
#endif
#define ICONST_ATTR

/* The decoder's hot functions go to .icode through these two. */
#ifdef ICODE_ATTR
#undef ICODE_ATTR
#endif
#define ICODE_ATTR
#ifdef ICODE_ATTR_TREMOR_NOT_MDCT
#undef ICODE_ATTR_TREMOR_NOT_MDCT
#endif
#define ICODE_ATTR_TREMOR_NOT_MDCT

#endif /* UT_TREMOR_NO_IRAM_H */
