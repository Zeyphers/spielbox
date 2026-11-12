/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Video resume: one saved position per file, so stopping a clip and
 * playing it again picks up where it left off. The table lives under
 * /.rockbox/ and is keyed by file name; the clips all live in /Video,
 * so the name alone tells them apart.
 ****************************************************************************/
#ifndef VIDEO_RESUME_H
#define VIDEO_RESUME_H

#include <stdint.h>

/* Saved position in stream ticks (45 kHz, like the engine's clock), or 0
 * when the file has no saved position. */
uint32_t video_resume_get(const char *path);

/* Remember 'pos' for 'path'; a zero position clears the entry. */
void video_resume_set(const char *path, uint32_t pos);

#endif /* VIDEO_RESUME_H */
