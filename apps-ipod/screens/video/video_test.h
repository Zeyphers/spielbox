/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Simulator-only test harness for the Video screen. It drives the real
 * button queue, the real keymap and the real filter path, so a scripted
 * run looks at the same pixels a player would. Nothing here reaches a
 * hardware build: SOURCES only compiles video_test.c under SIMULATOR,
 * and every helper below folds to a no-op everywhere else.
 *
 * ROCKBOX_AUTO_VIDEO=1  boot straight into the Video screen
 * VIDEO_KEYS="tick:button,..."
 *     scripted button presses, injected at the given tick (HZ ticks
 *     since the Video screen opened). Buttons by name: up down left
 *     right select menu play context (long select) and scroll+N /
 *     scroll-N for wheel clicks. "type:TEXT" arms the answer the
 *     filter prompt takes instead of opening the keyboard.
 * VIDEO_SHOTS=<dir>     with VIDEO_SHOT_TICKS="t1,t2,..." write the LCD
 *     to <dir>/video_<tick>.bmp (24-bit, bottom-up, BGR) at each tick.
 *     <dir> must already exist
 * VIDEO_RUN=N           exit(0) the simulator N ticks after the Video
 *     screen opened
 *
 * The schedule runs from a tick task, so a script carries on and exits
 * even when the screen is left or a splash is up.
 ****************************************************************************/
#ifndef VIDEO_TEST_H
#define VIDEO_TEST_H

#include <stdbool.h>
#include <stddef.h>

#ifdef SIMULATOR

void video_test_open(void);
bool video_test_filter(char *buf, size_t size);
bool video_test_autoboot(void);

#else /* everything below is the hardware build: do nothing */

static inline void video_test_open(void)
{
}

static inline bool video_test_filter(char *buf, size_t size)
{
    (void)buf;
    (void)size;
    return false;
}

static inline bool video_test_autoboot(void)
{
    return false;
}

#endif /* SIMULATOR */

#endif /* VIDEO_TEST_H */
