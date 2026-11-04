/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * PS1 disc images: which kind a file is, reading its sectors, and the two
 * things the PS1 list needs from its ISO 9660 filesystem -- a root-directory
 * lookup and the boot serial in SYSTEM.CNF.
 *
 * A raw sector is 12 bytes of sync, a 4-byte header and an 8-byte Mode 2
 * subheader before its 2048 data bytes. Every PS1 data track is Mode 2 Form
 * 1, so the data always starts 24 bytes in.
 ****************************************************************************/

#include <string.h>
#include <ctype.h>
#include "string-extra.h"
#include "config.h"
#include "file.h"
#include "games/ps1/ps1_disc.h"

#define RAW_DATA_OFFSET     24
#define PVD_LBA             16

static const uint8_t sync_pattern[12] = {
    0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x00
};

static uint8_t sector[PS1_SECTOR_DATA];

static uint32_t le32(const uint8_t *p)
{
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool read_at(int fd, off_t pos, void *buf, size_t len)
{
    return lseek(fd, pos, SEEK_SET) == pos && read(fd, buf, len) == (ssize_t)len;
}

bool ps1_disc_open(struct ps1_disc *disc, const char *path)
{
    uint8_t head[16];
    off_t size;

    disc->path = path;
    disc->fd = open(path, O_RDONLY);
    if (disc->fd < 0)
        return false;
    size = ffilesize(disc->fd);

    /* The volume descriptor is sector 16 on every data disc, so it tells
     * the two layouts apart without trusting the file's extension. */
    if (read_at(disc->fd, (off_t)PVD_LBA * PS1_SECTOR_RAW, head, sizeof(head))
        && !memcmp(head, sync_pattern, sizeof(sync_pattern)))
    {
        disc->raw = true;
        disc->sectors = size / PS1_SECTOR_RAW;
    }
    else if (read_at(disc->fd, (off_t)PVD_LBA * PS1_SECTOR_DATA, head, 6)
             && !memcmp(head + 1, "CD001", 5))
    {
        disc->raw = false;
        disc->sectors = size / PS1_SECTOR_DATA;
    }
    else
    {
        ps1_disc_close(disc);
        return false;
    }
    return true;
}

void ps1_disc_close(struct ps1_disc *disc)
{
    if (disc->fd >= 0)
        close(disc->fd);
    disc->fd = -1;
}

bool ps1_disc_read(struct ps1_disc *disc, long lba, void *buf, int count)
{
    uint8_t *out = buf;

    if (lba < 0 || lba + count > disc->sectors)
        return false;
    if (!disc->raw)
        return read_at(disc->fd, (off_t)lba * PS1_SECTOR_DATA, out,
                       (size_t)count * PS1_SECTOR_DATA);

    for (int i = 0; i < count; i++)
    {
        if (!read_at(disc->fd, (off_t)(lba + i) * PS1_SECTOR_RAW
                     + RAW_DATA_OFFSET, out, PS1_SECTOR_DATA))
            return false;
        out += PS1_SECTOR_DATA;
    }
    return true;
}

bool ps1_disc_read_raw(struct ps1_disc *disc, long lba, void *buf)
{
    if (!disc->raw || lba < 0 || lba >= disc->sectors)
        return false;
    return read_at(disc->fd, (off_t)lba * PS1_SECTOR_RAW, buf, PS1_SECTOR_RAW);
}

/* A directory record's name matches 'name' up to its ";1" version. A name
 * with no extension is recorded with its dot, "SILENT.;1". */
static bool name_matches(const uint8_t *rec, const char *name)
{
    int len = rec[32];
    const char *id = (const char *)rec + 33;
    int n = strlen(name);

    if (len < n || strncasecmp(id, name, n))
        return false;
    if (n < len && id[n] == '.')
        n++;
    return len == n || id[n] == ';';
}

bool ps1_disc_find(struct ps1_disc *disc, const char *name,
                   long *lba, long *size)
{
    long dir_lba, dir_size;

    if (!ps1_disc_read(disc, PVD_LBA, sector, 1))
        return false;
    dir_lba = le32(sector + 156 + 2);
    dir_size = le32(sector + 156 + 10);

    for (long done = 0; done < dir_size; done += PS1_SECTOR_DATA)
    {
        if (!ps1_disc_read(disc, dir_lba + done / PS1_SECTOR_DATA, sector, 1))
            return false;
        /* Records never straddle a sector; a zero length ends this one. */
        for (int i = 0; i < PS1_SECTOR_DATA && sector[i] != 0; i += sector[i])
        {
            if (i + 33 > PS1_SECTOR_DATA || i + sector[i] > PS1_SECTOR_DATA)
                break;
            if (name_matches(sector + i, name))
            {
                *lba = le32(sector + i + 2);
                *size = le32(sector + i + 10);
                return true;
            }
        }
    }
    return false;
}

bool ps1_disc_serial(struct ps1_disc *disc, char *serial)
{
    long lba, size;
    char *p, *end;
    int n = 0;

    if (!ps1_disc_find(disc, "SYSTEM.CNF", &lba, &size)
        || !ps1_disc_read(disc, lba, sector, 1))
        return false;
    sector[PS1_SECTOR_DATA - 1] = '\0';

    /* "BOOT = cdrom:\SLUS_007.07;1": the executable's name is the serial
     * with its dash written as an underscore and a dot after five digits. */
    p = strstr((char *)sector, "BOOT");
    if (!p)
        return false;
    end = strchr(p, ';');
    p = strrchr(p, '\\');
    if (!p || !end || end < p)
        return false;

    for (p++; p < end && n < PS1_SERIAL_MAX - 1; p++)
    {
        if (*p == '_')
            serial[n++] = '-';
        else if (*p != '.')
            serial[n++] = toupper(*p);
    }
    serial[n] = '\0';
    return n > 0;
}
