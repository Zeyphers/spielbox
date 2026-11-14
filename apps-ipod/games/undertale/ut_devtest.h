/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: unattended tests on the player itself.
 *
 * A test is a text script in /Undertale/tests. The same knobs the host
 * harness reads from the environment (start room, globals, spawns, stats)
 * are served from the script here, and the script also drives the buttons
 * and asks for frame dumps, so a run needs nobody at the wheel. A queue of
 * scripts runs in one go.
 *
 * Only a build made with UNDERTALE_DEVTEST (./build-hw.sh <target> devtest)
 * has any of it. In every other build the hooks below compile to nothing,
 * and the simulator's harness keeps using getenv.
 ****************************************************************************/

#ifndef UT_DEVTEST_H
#define UT_DEVTEST_H

#include <stdbool.h>
#include <stdint.h>

#ifdef UNDERTALE_DEVTEST

/* Consumes the queue marker: true when a batch was queued. */
bool ut_devtest_take_queue(void);

/* A batch is queued; and the disk has a test folder at all, which is what
 * marks a player as one that tests are run on. */
bool ut_devtest_queued(void);
bool ut_devtest_expected(void);

/* Numbers of scripts queued in /Undertale/tests, and the script itself. */
int ut_devtest_script_count(void);
const char *ut_devtest_script_name(int index);

/* Parses script `index` and arms it for the next engine run. */
bool ut_devtest_script_begin(int index);
void ut_devtest_script_end(int result);

/* The setting a script set, by the harness's own environment name. */
const char *ut_devtest_setting(const char *name);

/* Frame hooks, called from the player's button and present paths. */
uint32_t ut_devtest_buttons(void);
bool ut_devtest_should_quit(void);
void ut_devtest_shot(const uint16_t *fb, int w, int h);

/* True while a script is armed, so quiet mode and the hooks are on. */
bool ut_devtest_active(void);

/* True once a real button, Hold or the cable has stopped the batch. */
bool ut_devtest_stopped(void);

#else /* !UNDERTALE_DEVTEST */

static inline const char *ut_devtest_setting(const char *name)
{
    (void)name;
    return NULL;
}

static inline uint32_t ut_devtest_buttons(void)
{
    return 0;
}

static inline bool ut_devtest_should_quit(void)
{
    return false;
}

static inline void ut_devtest_shot(const uint16_t *fb, int w, int h)
{
    (void)fb;
    (void)w;
    (void)h;
}

static inline bool ut_devtest_active(void)
{
    return false;
}

#endif /* UNDERTALE_DEVTEST */

#endif /* UT_DEVTEST_H */
