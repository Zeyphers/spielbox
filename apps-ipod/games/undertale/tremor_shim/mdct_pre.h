/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the pre-include for lib/rbcodec/codecs/lib/mdct.c.
 * That file is shared with the codec build and includes its codeclib.h by
 * its own relative name, so the guard is claimed here and libtremor's
 * headers are supplied instead. This keeps the upstream source untouched.
 ****************************************************************************/

#ifndef UT_TREMOR_MDCT_PRE_H
#define UT_TREMOR_MDCT_PRE_H

#define __CODECLIB_H__
#include "codeclib.h"
#include "codeclib_misc.h"

#endif /* UT_TREMOR_MDCT_PRE_H */
