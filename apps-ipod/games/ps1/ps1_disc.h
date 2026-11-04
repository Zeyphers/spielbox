/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * A PS1 disc image on the player's disk: a raw .bin of 2352-byte sectors,
 * as a .cue/.bin rip makes, or a .iso of bare 2048-byte data sectors. Reads
 * are by the disc's own sector number, the one a game asks the CD drive for.
 ****************************************************************************/

#ifndef PS1_DISC_H
#define PS1_DISC_H

#include <stdbool.h>
#include <stdint.h>

#define PS1_SECTOR_DATA     2048
#define PS1_SECTOR_RAW      2352
#define PS1_SERIAL_MAX      12      /* "SLUS-00707" and its terminator */

struct ps1_disc
{
    const char *path;       /* the image, as opened; the caller keeps it */
    int fd;
    bool raw;               /* 2352-byte sectors; else 2048 */
    long sectors;
};

bool ps1_disc_open(struct ps1_disc *disc, const char *path);
void ps1_disc_close(struct ps1_disc *disc);

/* The 2048 data bytes of 'count' sectors from 'lba'. */
bool ps1_disc_read(struct ps1_disc *disc, long lba, void *buf, int count);

/* One whole 2352-byte sector, for XA audio. False on a .iso, which has none
 * to give. */
bool ps1_disc_read_raw(struct ps1_disc *disc, long lba, void *buf);

/* Where a file in the disc's root directory starts and how long it is. */
bool ps1_disc_find(struct ps1_disc *disc, const char *name,
                   long *lba, long *size);

/* The serial the disc boots, read from SYSTEM.CNF: "SLUS-00707". */
bool ps1_disc_serial(struct ps1_disc *disc, char *serial);

#endif /* PS1_DISC_H */
