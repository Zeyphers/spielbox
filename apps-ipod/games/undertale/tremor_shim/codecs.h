/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: libtremor's os_types.h includes <codecs.h>, which in
 * Rockbox is the codec API. Nothing in the decoder path needs that API --
 * the packed oggmalloc.c is the only user and is not built here -- so the
 * include only has to exist.
 ****************************************************************************/

#ifndef UT_TREMOR_CODECS_H
#define UT_TREMOR_CODECS_H

#include <stddef.h>
#include <stdint.h>

#endif /* UT_TREMOR_CODECS_H */
