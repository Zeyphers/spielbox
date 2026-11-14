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

/* Unattended tests (ut_devtest.h, scripts/devtest.sh), in a build made for
 * them; any other build answers "none" to all three. */
#ifdef UNDERTALE_DEVTEST
/* Runs the scripts queued in /Undertale/tests, if any, and returns how many
 * there were; the Hold switch being on means none. */
int undertale_tests_run(void);
/* The disk has a test folder, so a host that ejects is queueing tests. */
bool undertale_tests_expected(void);
/* A batch is waiting and Hold is off. */
bool undertale_tests_queued(void);
#else
static inline int undertale_tests_run(void)
{
    return 0;
}

static inline bool undertale_tests_expected(void)
{
    return false;
}

static inline bool undertale_tests_queued(void)
{
    return false;
}
#endif

/* Draws a square cover at x,y, from /Undertale/cover.jpg when it exists and
 * otherwise from the game's own title sprite. False means no cover was
 * available, so the menu can fall back to its built-in art. */
bool undertale_cover_draw(int x, int y, int size);

#endif /* UNDERTALE_H */
