/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Video options: the aspect the player remembers between clips. It lives
 * in /.rockbox/video_opts rather than the settings tree, so it stays with
 * the screen that owns it.
 ****************************************************************************/

#ifndef VIDEO_OPTS_H
#define VIDEO_OPTS_H

#include <stdint.h>

#define VIDEO_ASPECT_FIT     0  /* whole picture, black bars around it */
#define VIDEO_ASPECT_FILL    1  /* zoom until the screen is covered */
#define VIDEO_ASPECT_STRETCH 2  /* whole picture, pushed to the screen */
#define VIDEO_ASPECT_COUNT   3

struct video_opts
{
    uint8_t aspect;
};

void video_opts_load(struct video_opts *o);
void video_opts_save(const struct video_opts *o);

#endif /* VIDEO_OPTS_H */
