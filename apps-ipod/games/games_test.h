/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Device tests for the Games screen, in test builds only (built with
 * UNDERTALE_DEVTEST, ./build-hw.sh <target> devtest). A script put in
 * /.rockbox/games/test with a "queue" file beside it runs as the cable
 * comes out, or at start-up after a firmware update: Games opens, the script's presses are posted on their ticks,
 * the screen is saved as shot_<tick>.bmp on the ticks it asks for, and
 * log.txt records how long each panel redraw took. The disk is offered
 * back over USB when it ends.
 *
 * script.txt, one step a line, ticks (HZ) since Games opened:
 *     <tick> down|up|select|left|right|menu|play|shot
 *     <tick> quit    leave the running game, as Menu+Select held does
 *     <tick> end     leave the test (MENU goes to the main menu first)
 * A game may add its own lines to the log (Rockboy's speed, each 2 s).
 ****************************************************************************/

#ifndef _GAMES_TEST_H_
#define _GAMES_TEST_H_

#include <stdbool.h>

#ifdef UNDERTALE_DEVTEST

bool games_tests_expected(void);
bool games_tests_queued(void);
void games_tests_run(void);
bool games_test_active(void);
void games_test_log(const char *fmt, ...);

#else

static inline bool games_tests_expected(void) { return false; }
static inline bool games_tests_queued(void) { return false; }
static inline void games_tests_run(void) { }
static inline bool games_test_active(void) { return false; }
static inline void games_test_log(const char *fmt, ...) { (void)fmt; }

#endif /* UNDERTALE_DEVTEST */

#endif /* _GAMES_TEST_H_ */
