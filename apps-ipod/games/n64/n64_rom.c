/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * N64 cartridge ROM access: format detection, byte-order normalization,
 * and header parsing.
 ****************************************************************************/

#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include "string-extra.h"
#include "config.h"
#include "file.h"
#include "games/n64/n64_rom.h"

bool is_rom_name(const char *name)
{
    const char *ext = strrchr(name, '.');

    return ext && (!strcasecmp(ext, ".z64")
                   || !strcasecmp(ext, ".v64")
                   || !strcasecmp(ext, ".n64"));
}

bool n64_rom_open(struct n64_rom *rom, const char *path)
{
    uint8_t magic[4];
    off_t sz;

    if (!rom || !path)
        return false;

    memset(rom, 0, sizeof(*rom));
    rom->fd = open(path, O_RDONLY);
    if (rom->fd < 0)
        return false;

    rom->path = path;
    sz = lseek(rom->fd, 0, SEEK_END);
    if (sz < 64)
    {
        close(rom->fd);
        rom->fd = -1;
        return false;
    }
    rom->size = (uint32_t)sz;
    lseek(rom->fd, 0, SEEK_SET);

    if (read(rom->fd, magic, 4) != 4)
    {
        close(rom->fd);
        rom->fd = -1;
        return false;
    }

    if (magic[0] == 0x80 && magic[1] == 0x37 && magic[2] == 0x12 && magic[3] == 0x40)
        rom->order = N64_ORDER_BE;
    else if (magic[0] == 0x37 && magic[1] == 0x80 && magic[2] == 0x40 && magic[3] == 0x12)
        rom->order = N64_ORDER_BS;
    else if (magic[0] == 0x40 && magic[1] == 0x12 && magic[2] == 0x37 && magic[3] == 0x80)
        rom->order = N64_ORDER_LE;
    else
    {
        rom->order = N64_ORDER_UNKNOWN;
        close(rom->fd);
        rom->fd = -1;
        return false;
    }

    return true;
}

void n64_rom_close(struct n64_rom *rom)
{
    if (rom && rom->fd >= 0)
    {
        close(rom->fd);
        rom->fd = -1;
    }
}

/* Read exactly len bytes, letting read() come back short. */
static bool read_at(int fd, uint32_t offset, void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;

    if (lseek(fd, offset, SEEK_SET) < 0)
        return false;

    while (len > 0)
    {
        ssize_t n = read(fd, p, len);

        if (n <= 0)
            return false;
        p += n;
        len -= (size_t)n;
    }
    return true;
}

bool n64_rom_read(struct n64_rom *rom, uint32_t offset, void *buf, size_t len)
{
    uint8_t bounce[4096];
    uint8_t *dst = (uint8_t *)buf;

    if (!rom || rom->fd < 0 || !buf)
        return false;

    if (offset + len > rom->size || offset + len < offset)
        return false;

    /* A .z64 cartridge is already in the order the engine wants, so the
     * caller's buffer can be filled directly. The old path bounced 512
     * bytes at a time and seeked before every one of them, which is
     * thousands of disk seeks for one level segment: on the player the
     * screen sat on the transition fade long enough to look like a hang. */
    if (rom->order == N64_ORDER_BE)
        return read_at(rom->fd, offset, buf, len);

    while (len > 0)
    {
        uint32_t chunk_start = offset & ~3u;
        uint32_t chunk_off = offset - chunk_start;
        size_t chunk_max = sizeof(bounce);
        size_t to_read;
        ssize_t nread;
        size_t copy_bytes;

        if (chunk_start + chunk_max > rom->size)
            to_read = rom->size - chunk_start;
        else
            to_read = chunk_max;

        if (lseek(rom->fd, chunk_start, SEEK_SET) < 0)
            return false;

        nread = read(rom->fd, bounce, to_read);
        if (nread <= 0 || (size_t)nread < chunk_off)
            return false;

        if (rom->order == N64_ORDER_BS)
        {
            size_t pairs = (size_t)nread / 2;
            for (size_t i = 0; i < pairs; i++)
            {
                uint8_t tmp = bounce[i * 2];
                bounce[i * 2] = bounce[i * 2 + 1];
                bounce[i * 2 + 1] = tmp;
            }
        }
        else if (rom->order == N64_ORDER_LE)
        {
            size_t words = (size_t)nread / 4;
            for (size_t i = 0; i < words; i++)
            {
                uint8_t b0 = bounce[i * 4 + 0];
                uint8_t b1 = bounce[i * 4 + 1];
                uint8_t b2 = bounce[i * 4 + 2];
                uint8_t b3 = bounce[i * 4 + 3];
                bounce[i * 4 + 0] = b3;
                bounce[i * 4 + 1] = b2;
                bounce[i * 4 + 2] = b1;
                bounce[i * 4 + 3] = b0;
            }
        }

        copy_bytes = (size_t)nread - chunk_off;
        if (copy_bytes > len)
            copy_bytes = len;

        memcpy(dst, bounce + chunk_off, copy_bytes);
        dst += copy_bytes;
        offset += copy_bytes;
        len -= copy_bytes;
    }

    return true;
}

bool n64_rom_id(struct n64_rom *rom, char id[5], char *title, size_t len)
{
    char raw_title[21];
    int i;

    if (!rom || !id || !title || len == 0)
        return false;

    if (!n64_rom_read(rom, 0x3B, id, 4))
        return false;
    id[4] = '\0';

    if (!n64_rom_read(rom, 0x20, raw_title, 20))
        return false;
    raw_title[20] = '\0';

    for (i = 19; i >= 0 && raw_title[i] == ' '; i--)
        raw_title[i] = '\0';

    snprintf(title, len, "%s", raw_title);
    return true;
}
