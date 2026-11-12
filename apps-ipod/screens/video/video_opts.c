/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Video options: one small flat file, read when a clip starts and written
 * whenever the options menu changes something.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "file.h"
#include "screens/video/video_opts.h"

#define OPTS_FILE  "/.rockbox/video_opts"
#define OPTS_MAGIC 0x4f564250ul /* 'PBVO' */

struct opts_file
{
    uint32_t magic;
    struct video_opts opts;
};

/* Anything unreadable, short or from another version takes the defaults:
 * fit the picture, subtitles on, white, bottom. */
static void opts_default(struct video_opts *o)
{
    memset(o, 0, sizeof(*o));
    o->aspect = VIDEO_ASPECT_FIT;
    o->subs = 1;
    o->sub_size = VIDEO_SUB_NORMAL;
    o->sub_colour = 0;
    o->sub_pos = VIDEO_SUB_BOTTOM;
}

void video_opts_load(struct video_opts *o)
{
    struct opts_file f;
    int fd;

    opts_default(o);
    fd = open(OPTS_FILE, O_RDONLY);
    if (fd < 0)
        return;
    if (read(fd, &f, sizeof(f)) == (ssize_t)sizeof(f) && f.magic == OPTS_MAGIC
        && f.opts.aspect < VIDEO_ASPECT_COUNT
        && f.opts.sub_size < VIDEO_SUB_SIZE_COUNT
        && f.opts.sub_colour < VIDEO_SUB_COLOUR_COUNT
        && f.opts.sub_pos <= VIDEO_SUB_TOP)
        *o = f.opts;
    close(fd);
}

void video_opts_save(const struct video_opts *o)
{
    struct opts_file f;
    int fd;

    f.magic = OPTS_MAGIC;
    f.opts = *o;
    fd = open(OPTS_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return;
    write(fd, &f, sizeof(f));
    close(fd);
}
