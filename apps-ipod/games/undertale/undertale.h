/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the entry points the Games menu uses. The engine
 * lives in cinnamon/ (imported unchanged) and is wrapped by ut_engine.c.
 ****************************************************************************/

#ifndef UNDERTALE_H
#define UNDERTALE_H

#include <stdbool.h>

/* Plays until the player quits. Returns a root menu code; the Games list is
 * always returned to, whatever happened. */
int undertale_screen(void);
int undertale_tests_run(void);

/* Draws a square cover at x,y, from /Undertale/cover.jpg when it exists and
 * otherwise from the game's own title sprite. False means no cover was
 * available, so the menu can fall back to its built-in art. */
bool undertale_cover_draw(int x, int y, int size);

#endif /* UNDERTALE_H */
