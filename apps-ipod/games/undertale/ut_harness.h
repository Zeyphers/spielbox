/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the simulator-only unattended harness. The engine
 * calls these once a frame when SIMULATOR is defined.
 ****************************************************************************/

#ifndef UT_HARNESS_H
#define UT_HARNESS_H

#include <stdbool.h>
#include <stdint.h>

void ut_harness_start(void);
void ut_harness_stop(void);
void ut_harness_frame_begin(void);
void ut_harness_frame_end(const uint16_t *fb, int w, int h);
bool ut_harness_should_quit(void);

#endif /* UT_HARNESS_H */
