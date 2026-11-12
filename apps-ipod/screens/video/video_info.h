/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Video info: a lightweight probe that reads a clip's runtime and
 * resolution straight from its pack and sequence headers, and a
 * thumbnail decoded from a frame about 10% in. Neither starts the
 * playback engine, so the list can show them while music keeps playing.
 * Both are best-effort: unknown values come back as zero.
 ****************************************************************************/
#ifndef VIDEO_INFO_H
#define VIDEO_INFO_H

#include <stdbool.h>
#include <stdint.h>

/* Fill in what the headers say. Duration is in stream ticks (45 kHz);
 * any value the headers do not give comes back as 0. */
bool video_probe(const char *path, uint32_t *dur_ticks, int *w, int *h);

/* Decode a frame from about 10% into the file and fit it into the
 * box_w x box_h RGB565 bitmap 'out', letterboxed. The fitted picture is
 * tw x th at (xoff, yoff) inside the box. Needs scratch memory while it
 * runs but keeps none afterwards. */
bool video_thumb(const char *path, uint16_t *out, int box_w, int box_h,
                 int *tw, int *th, int *xoff, int *yoff);

#endif /* VIDEO_INFO_H */
