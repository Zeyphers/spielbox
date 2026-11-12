/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Video options: the aspect, subtitle and colour choices the player
 * remembers between clips. They live in /.rockbox/video_opts rather than
 * the settings tree, so they stay with the screen that owns them.
 ****************************************************************************/

#ifndef VIDEO_OPTS_H
#define VIDEO_OPTS_H

#include <stdint.h>

#define VIDEO_ASPECT_FIT     0  /* whole picture, black bars around it */
#define VIDEO_ASPECT_FILL    1  /* zoom until the screen is covered */
#define VIDEO_ASPECT_STRETCH 2  /* whole picture, pushed to the screen */
#define VIDEO_ASPECT_COUNT   3

#define VIDEO_SUB_SMALL  0
#define VIDEO_SUB_NORMAL 1
#define VIDEO_SUB_LARGE  2
#define VIDEO_SUB_SIZE_COUNT 3

#define VIDEO_SUB_BOTTOM 0
#define VIDEO_SUB_TOP    1

#define VIDEO_SUB_COLOUR_COUNT 5

struct video_opts
{
    uint8_t aspect;
    uint8_t subs;        /* subtitles on or off */
    uint8_t sub_size;    /* VIDEO_SUB_* */
    uint8_t sub_colour;  /* index into the subtitle palette */
    uint8_t sub_pos;     /* VIDEO_SUB_BOTTOM or VIDEO_SUB_TOP */
};

void video_opts_load(struct video_opts *o);
void video_opts_save(const struct video_opts *o);

#endif /* VIDEO_OPTS_H */
