/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * PSP Games: the disc images in /PSP, and the games among them that this
 * build has an engine for.
 ****************************************************************************/

#ifndef PSP_H
#define PSP_H

#include <stdbool.h>
#include <stddef.h>
#include "games/psp/psp_iso.h"

#define PSP_DIR "/PSP"

/* The operating point the engine is built for. A recompiled game picks its
 * own render resolution; these are what the section's budget was measured
 * at, and what the engine's config file should start from. */
#define PSP_TARGET_FPS   15
#define PSP_RENDER_W     240
#define PSP_RENDER_H     136

/* Lists the discs found by psp_scan(), for the Games menu. psp_game_launch()
 * plays one and returns a root menu code. */
void psp_scan(void);
int psp_game_count(void);
const char *psp_game_name(int item, char *buf, size_t len);
bool psp_game_cover(int item, char *path, size_t len);
int psp_game_launch(int item);

#endif /* PSP_H */
