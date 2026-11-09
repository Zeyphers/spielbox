/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the single implementation unit for the vendored
 * stb_image and stb_ds. Both are inside the localised engine object.
 ****************************************************************************/

#define STB_IMAGE_IMPLEMENTATION
#define STBI_NO_THREAD_LOCALS
#include "stb_image.h"

#define STB_DS_IMPLEMENTATION
#include "stb_ds.h"
