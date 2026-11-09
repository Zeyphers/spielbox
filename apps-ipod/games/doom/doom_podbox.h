/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * The two entry points DOOM offers the Games menu: its screen, and a
 * cover drawn from the WAD when no JPEG cover is present.
 ****************************************************************************/

#ifndef DOOM_PODBOX_H
#define DOOM_PODBOX_H

#include <stdbool.h>

int doom_screen(void);
bool doom_cover_draw(int x, int y, int size);

#endif /* DOOM_PODBOX_H */
