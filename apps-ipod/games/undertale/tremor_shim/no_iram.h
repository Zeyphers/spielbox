/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: where the embedded Vorbis decoder's IRAM-marked code
 * and tables go. config.h sets USE_IRAM for the player, which would put its
 * window tables and PCM buffers in the small core IRAM, already full; it is
 * undefined here, before config-tremor.h sees it. Forced after config.h.
 ****************************************************************************/

#ifndef UT_TREMOR_NO_IRAM_H
#define UT_TREMOR_NO_IRAM_H

#ifdef USE_IRAM
#undef USE_IRAM
#endif

/* The decoder's hot functions and constant tables: on the iPod Classic in
 * the codecs' IRAM, which the game loads on launch (undertale.c, app.lds);
 * no codec runs while it plays. Elsewhere, ordinary code and data. Its
 * per-stream buffers stay in the heap: the game decodes several streams at
 * once, where a codec has one. */
#if CONFIG_CPU == S5L8702 && !defined(SIMULATOR)
#define UT_TREMOR_ICODE __attribute__((section(".ut_icode")))
#define UT_TREMOR_ICONST __attribute__((section(".ut_irodata")))
#else
#define UT_TREMOR_ICODE
#define UT_TREMOR_ICONST
#endif

#ifdef ICONST_ATTR
#undef ICONST_ATTR
#endif
#define ICONST_ATTR UT_TREMOR_ICONST

#ifdef ICODE_ATTR
#undef ICODE_ATTR
#endif
#define ICODE_ATTR UT_TREMOR_ICODE
#ifdef ICODE_ATTR_TREMOR_NOT_MDCT
#undef ICODE_ATTR_TREMOR_NOT_MDCT
#endif
#define ICODE_ATTR_TREMOR_NOT_MDCT UT_TREMOR_ICODE

#endif /* UT_TREMOR_NO_IRAM_H */
