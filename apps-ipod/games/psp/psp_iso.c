/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * PSP UMD images. A UMD is an ISO9660 volume with a fixed shape: a
 * PSP_GAME directory holding PARAM.SFO (the disc serial and title) and
 * SYSDIR, which holds the boot module. This reads that much and no more,
 * then hands the rest of the disc to the engine as a byte range.
 *
 * Two details of the discs matter to the reader:
 *
 *   - EBOOT.BIN is usually a ~PSP wrapper around the real ELF, encrypted with
 *     a per-firmware KIRK key. Nothing here tries to open it. Many discs also
 *     ship SYSDIR/BOOT.BIN, the same ELF unwrapped -- LocoRoco does -- and
 *     that is what the recompiler wants.
 *   - .cso is a compressed image. It is recognised so the game list can say
 *     so instead of producing a confusing parsing failure.
 ****************************************************************************/

#include <stdio.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>
#include "config.h"
#include "system.h"
#include "file.h"
#include "string-extra.h"
#include "games/psp/psp_iso.h"

#define DISC_SECTOR 2048u
#define PVD_LBA     16u
#define PATH_MAX_PSP 128

/* One sector, reused: everything below runs on the UI thread, and 2 KB on a
 * thread stack that also holds the list and the cover decoder is not free. */
static uint8_t s_sector[DISC_SECTOR];

/* The ~PSP wrapper and the ELF inside it. */
#define PSP_MAGIC 0x5053507eu     /* "~PSP" little-endian */

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
           | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint16_t le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}

static bool read_at(struct psp_iso *iso, uint32_t offset,
                    void *buf, uint32_t len)
{
    uint8_t *dst = (uint8_t *)buf;

    if (iso->fd < 0 || offset >= iso->bytes)
        return false;
    if (len > iso->bytes - offset)
        len = iso->bytes - offset;
    if (lseek(iso->fd, (off_t)offset, SEEK_SET) < 0)
        return false;

    while (len > 0)
    {
        ssize_t n = read(iso->fd, dst, len);

        if (n <= 0)
            return false;
        dst += n;
        len -= (uint32_t)n;
    }
    return true;
}

bool psp_is_disc_name(const char *name)
{
    const char *ext = strrchr(name, '.');

    return ext && (!strcasecmp(ext, ".iso") || !strcasecmp(ext, ".cso"));
}

/* Looks one name up in the directory starting at dir_lba. Returns the entry's
 * extent and size; *is_dir says which it was. */
static bool dir_lookup(struct psp_iso *iso, uint32_t dir_lba, uint32_t dir_size,
                       const char *name, uint32_t *lba, uint32_t *size,
                       bool *is_dir)
{
    uint32_t done;

    for (done = 0; done < dir_size; done += DISC_SECTOR)
    {
        uint32_t off = 0;

        if (!read_at(iso, (dir_lba * DISC_SECTOR) + done, s_sector,
                     DISC_SECTOR))
            return false;

        while (off + 33 <= DISC_SECTOR)
        {
            uint8_t record_len = s_sector[off];
            uint8_t name_len;
            const char *entry_name;
            char trimmed[PSP_TITLE_MAX];

            if (record_len == 0)
                break;              /* rest of this sector is padding */

            name_len = s_sector[off + 32];
            if (record_len < 33 + name_len)
                break;

            entry_name = (const char *)&s_sector[off + 33];
            /* ISO9660 stores names with a ";1" version suffix and the
             * directories are plain. Both are compared without it. */
            snprintf(trimmed, sizeof(trimmed), "%.*s", name_len, entry_name);
            {
                char *semi = strchr(trimmed, ';');
                if (semi)
                    *semi = '\0';
            }

            if (!strcasecmp(trimmed, name))
            {
                *lba = le32(&s_sector[off + 2]);
                *size = le32(&s_sector[off + 10]);
                *is_dir = (s_sector[off + 25] & 0x02) != 0;
                return true;
            }

            off += record_len;
        }
    }
    return false;
}

static bool find_path(struct psp_iso *iso, uint32_t root_lba, uint32_t root_size,
                      const char *path, uint32_t *lba, uint32_t *size,
                      bool *is_dir)
{
    char buf[PATH_MAX_PSP];
    char *save = NULL;
    char *part;
    uint32_t cur_lba = root_lba, cur_size = root_size;
    bool dir = true;

    while (*path == '/')
        path++;
    if (strlen(path) >= sizeof(buf))
        return false;
    strlcpy(buf, path, sizeof(buf));

    for (part = strtok_r(buf, "/", &save); part;
         part = strtok_r(NULL, "/", &save))
    {
        if (!dir || !dir_lookup(iso, cur_lba, cur_size, part,
                                &cur_lba, &cur_size, &dir))
            return false;
    }

    *lba = cur_lba;
    *size = cur_size;
    *is_dir = dir;
    return true;
}

bool psp_iso_find(struct psp_iso *iso, const char *path,
                  uint32_t *offset, uint32_t *size)
{
    uint32_t lba, len;
    bool is_dir;

    if (iso->fd < 0 || iso->compressed || !path)
        return false;

    if (!find_path(iso, iso->root_lba, iso->root_size, path,
                   &lba, &len, &is_dir)
        || is_dir || len == 0)
        return false;

    *offset = lba * DISC_SECTOR;
    *size = len;
    return true;
}

uint32_t psp_iso_read(struct psp_iso *iso, uint32_t offset,
                      void *buf, uint32_t len)
{
    uint32_t want = len;
    uint8_t *dst = (uint8_t *)buf;

    if (iso->fd < 0 || offset >= iso->bytes)
        return 0;
    if (want > iso->bytes - offset)
        want = iso->bytes - offset;
    if (lseek(iso->fd, (off_t)offset, SEEK_SET) < 0)
        return 0;

    len = 0;
    while (len < want)
    {
        ssize_t n = read(iso->fd, dst + len, want - len);

        if (n <= 0)
            break;
        len += (uint32_t)n;
    }
    return len;
}

/* PARAM.SFO: a key table and a data table, and 16-byte entries between them.
 * Only the four the games menu shows are copied, so the caller can read the
 * first kilobyte and stop. */
static void parse_sfo(struct psp_iso *iso, const uint8_t *sfo, uint32_t size)
{
    const struct
    {
        const char *key;
        char *dest;
        size_t len;
    } wanted[] = {
        { "DISC_ID",        iso->disc_id,    sizeof(iso->disc_id) },
        { "TITLE",          iso->title,      sizeof(iso->title) },
        { "CATEGORY",       iso->category,   sizeof(iso->category) },
        { "PSP_SYSTEM_VER", iso->system_ver, sizeof(iso->system_ver) },
    };
    uint32_t key_table, data_table, count, i;

    if (size < 20 || memcmp(sfo, "\0PSF", 4) != 0)
        return;
    key_table = le32(&sfo[8]);
    data_table = le32(&sfo[12]);
    count = le32(&sfo[16]);

    for (i = 0; i < count && 20 + (i + 1) * 16 <= size; i++)
    {
        const uint8_t *entry = &sfo[20 + i * 16];
        uint16_t key_off = le16(entry);
        uint16_t format = le16(entry + 2);
        uint32_t value_len = le32(entry + 4);
        uint32_t data_off = le32(entry + 12);
        const char *key;
        size_t k;

        if (format != 0x0204 || key_table + key_off >= size)
            continue;               /* not a UTF-8 string */
        key = (const char *)&sfo[key_table + key_off];
        if (data_table + data_off >= size)
            continue;
        if (value_len > size - (data_table + data_off))
            continue;

        for (k = 0; k < ARRAYLEN(wanted); k++)
        {
            if (strcmp(key, wanted[k].key))
                continue;
            snprintf(wanted[k].dest, wanted[k].len, "%.*s",
                     (int)(value_len < wanted[k].len - 1
                           ? value_len : wanted[k].len - 1),
                     (const char *)&sfo[data_table + data_off]);
            break;
        }
    }
}

/* The boot module: BOOT.BIN when the disc ships it plain, EBOOT.BIN
 * otherwise. Reads just the headers. */
static void read_module(struct psp_iso *iso)
{
    static const char *const candidates[] = {
        "/PSP_GAME/SYSDIR/BOOT.BIN",
        "/PSP_GAME/SYSDIR/EBOOT.BIN",
    };
    uint8_t hdr[64];
    size_t i;

    for (i = 0; i < ARRAYLEN(candidates); i++)
    {
        uint32_t offset, size;

        if (!psp_iso_find(iso, candidates[i], &offset, &size)
            || size < sizeof(hdr))
            continue;
        if (!read_at(iso, offset, hdr, sizeof(hdr)))
            continue;

        iso->have_module = true;
        iso->module_offset = offset;
        iso->module_size = size;

        if (le32(hdr) == PSP_MAGIC)
        {
            iso->encrypted = true;
            snprintf(iso->module, sizeof(iso->module), "%.*s",
                     (int)sizeof(iso->module) - 1, (const char *)&hdr[0x0A]);
            return;                 /* EBOOT is all this disc has */
        }

        if (memcmp(hdr, "\177ELF", 4) == 0)
        {
            uint32_t phoff = le32(&hdr[0x1C]);
            uint16_t phentsize = le16(&hdr[0x2A]);
            uint16_t phnum = le16(&hdr[0x2C]);
            uint32_t image = 0, mem = 0, p;

            iso->encrypted = false;
            iso->entry = le32(&hdr[0x18]);

            for (p = 0; p < phnum; p++)
            {
                uint8_t ph[32];

                if (phentsize < sizeof(ph)
                    || !read_at(iso, offset + phoff + p * phentsize,
                                ph, sizeof(ph)))
                    break;
                if (le32(ph) != 1)  /* PT_LOAD */
                    continue;
                image += le32(&ph[16]);
                mem += le32(&ph[20]);
            }
            iso->image_size = image;
            iso->mem_size = mem;
            return;
        }
        /* Neither an ELF nor a ~PSP: note the file and move on. */
        return;
    }
}

enum psp_iso_status psp_iso_open(struct psp_iso *iso, const char *path)
{
    uint8_t pvd[8];
    uint8_t root[34];
    uint8_t sfo[1024];
    uint32_t root_lba, root_size, sfo_off, sfo_size;
    bool is_dir;
    off_t size;

    if (!iso || !path)
        return PSP_ISO_OPEN_ERR;

    memset(iso, 0, sizeof(*iso));
    iso->fd = -1;
    iso->path = path;
    iso->fd = open(path, O_RDONLY);
    if (iso->fd < 0)
        return PSP_ISO_OPEN_ERR;

    size = lseek(iso->fd, 0, SEEK_END);
    if (size <= 0)
    {
        psp_iso_close(iso);
        return PSP_ISO_OPEN_ERR;
    }
    iso->bytes = (uint32_t)size;

    /* CISO images are listed by their file name and left unread. */
    if (read_at(iso, 0, pvd, 4) && !memcmp(pvd, "CISO", 4))
    {
        iso->compressed = true;
        return PSP_ISO_COMPRESSED;
    }

    if (!read_at(iso, PVD_LBA * DISC_SECTOR, s_sector, DISC_SECTOR)
        || memcmp(&s_sector[1], "CD001", 5) != 0)
    {
        psp_iso_close(iso);
        return PSP_ISO_NOT_ISO;
    }

    memcpy(iso->volume_id, &s_sector[40], 32);
    iso->volume_id[32] = '\0';
    {
        char *end = iso->volume_id + strlen(iso->volume_id);
        while (end > iso->volume_id && end[-1] == ' ')
            *--end = '\0';
    }

    memcpy(root, &s_sector[156], sizeof(root));
    root_lba = le32(&root[2]);
    root_size = le32(&root[10]);
    iso->root_lba = root_lba;
    iso->root_size = root_size;

    if (find_path(iso, root_lba, root_size, "/PSP_GAME",
                  &root_lba, &root_size, &is_dir))
    {
        if (find_path(iso, root_lba, root_size, "PARAM.SFO",
                      &sfo_off, &sfo_size, &is_dir))
        {
            if (sfo_size > sizeof(sfo))
                sfo_size = sizeof(sfo);
            if (read_at(iso, sfo_off * DISC_SECTOR, sfo, sfo_size))
                parse_sfo(iso, sfo, sfo_size);
        }
    }

    read_module(iso);

    if (!iso->disc_id[0] && !iso->title[0])
    {
        psp_iso_close(iso);
        return PSP_ISO_NO_GAME;
    }
    return PSP_ISO_OK;
}

void psp_iso_close(struct psp_iso *iso)
{
    if (iso && iso->fd >= 0)
    {
        close(iso->fd);
        iso->fd = -1;
    }
}
