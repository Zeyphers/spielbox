/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Subtitles: the .srt file beside a clip, drawn over the picture as it
 * plays. Text, timing and layout only -- the styling lives in video_opts.
 ****************************************************************************/

#ifndef VIDEO_SUB_H
#define VIDEO_SUB_H

#include <stdint.h>
#include <stdbool.h>
#include "screens/video/video_opts.h"

/* Load clip.mpg's clip.srt. False when there is none, which the options
 * menu reports as "Subtitles: None". */
bool video_sub_open(const char *video_path);
void video_sub_close(void);

/* True while a parsed .srt is loaded. */
bool video_sub_present(void);

/* Load or drop the font a size needs; call from the paused menu path. */
void video_sub_set_size(int size);

/* Draw the cue covering 'ticks' (45 kHz, as the engine counts them), or
 * nothing. 'bottom_avoid' keeps the text clear of the status bar. */
void video_sub_draw(uint32_t ticks, uint8_t size, uint8_t colour,
                    uint8_t pos, int bottom_avoid);

#endif /* VIDEO_SUB_H */
