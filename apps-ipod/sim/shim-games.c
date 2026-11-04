/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Game engine blobs, which are ARM code a simulator cannot run. A sim plays
 * the PS1 games it links statically (the engines' hook.make) instead.
 ****************************************************************************/
#include "config.h"

#ifdef SIMULATOR

#include "games/ps1/ps1_blob.h"

enum ps1_blob_status ps1_blob_load(const char *blob_path,
                                   struct ps1_disc *disc, int *ret_code)
{
    (void)blob_path;
    (void)disc;
    (void)ret_code;
    return PS1_BLOB_WRONG_TARGET;
}

#endif /* SIMULATOR */
