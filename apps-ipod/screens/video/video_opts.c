/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Video options: one small flat file, read when a clip starts and written
 * whenever the aspect changes.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "file.h"
#include "screens/video/video_opts.h"

#define OPTS_FILE  "/.rockbox/video_opts"
#define OPTS_MAGIC 0x32564250ul /* 'PBV2' */

struct opts_file
{
    uint32_t magic;
    struct video_opts opts;
};

/* Anything unreadable, short or from another version takes the default:
 * fit the picture. */
static void opts_default(struct video_opts *o)
{
    memset(o, 0, sizeof(*o));
    o->aspect = VIDEO_ASPECT_FIT;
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
        && f.opts.aspect < VIDEO_ASPECT_COUNT)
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
