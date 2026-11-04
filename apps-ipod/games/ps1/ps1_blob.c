/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Relocatable PS1 engine blob loader.
 ****************************************************************************/

#include <stdio.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "file.h"
#include "core_alloc.h"
#include "crc32.h"
#include "widgets/splash.h"
#include "games/ps1/ps1_blob.h"

#if defined(IPOD_6G)
#define PS1_CURRENT_TARGET "ipod6g"
#elif defined(IPOD_VIDEO)
#define PS1_CURRENT_TARGET "ipodvideo"
#else
#define PS1_CURRENT_TARGET "unknown"
#endif

/* ps1_imports.S: the address of each symbol in ps1_imports.h */
extern const uint32_t ps1_imports[];

enum
{
#define PS1_IMPORT(name) PS1_IMPORT_##name,
#include "games/ps1/ps1_imports.h"
#undef PS1_IMPORT
    PS1_IMPORT_COUNT
};

/* Adds 'base' to each listed word, or with 'pairs' the address of the
 * import each pair names. */
static enum ps1_blob_status patch(int fd, uint8_t *base, uint32_t image_size,
                                  uint32_t count, bool pairs)
{
    uint32_t buf[64];
    size_t per = pairs ? 2 : 1;

    while (count > 0)
    {
        size_t batch = MIN(count, ARRAYLEN(buf) / per);
        ssize_t bytes = batch * per * sizeof(uint32_t);

        if (read(fd, buf, bytes) != bytes)
            return PS1_BLOB_IO_ERR;
        for (size_t i = 0; i < batch; i++)
        {
            uint32_t off = buf[i * per];
            uint32_t add = (uint32_t)(uintptr_t)base;

            if (off > image_size - 4 || (off & 3) != 0)
                return PS1_BLOB_BAD_RELOC;
            if (pairs)
            {
                if (buf[i * 2 + 1] >= PS1_IMPORT_COUNT)
                    return PS1_BLOB_BAD_RELOC;
                add = ps1_imports[buf[i * 2 + 1]];
            }
            *(uint32_t *)(base + off) += add;
        }
        count -= batch;
    }
    return PS1_BLOB_OK;
}

enum ps1_blob_status ps1_blob_load(const char *blob_path,
                                   struct ps1_disc *disc, int *ret_code)
{
    struct ps1_blob_header hdr;
    enum ps1_blob_status status;
    int fd;
    size_t total_size, free_mem;
    int handle;
    uint8_t *base;
    int (*entry)(struct ps1_disc *);

    fd = open(blob_path, O_RDONLY);
    if (fd < 0)
        return PS1_BLOB_NOT_FOUND;

    if (read(fd, &hdr, sizeof(hdr)) != sizeof(hdr))
    {
        close(fd);
        return PS1_BLOB_IO_ERR;
    }

    if (memcmp(hdr.magic, "PS1B", 4) != 0 || hdr.format != 1
        || hdr.api_version != PS1_API_VERSION)
    {
        close(fd);
        return PS1_BLOB_BAD_HEADER;
    }

    if (strncmp(hdr.target, PS1_CURRENT_TARGET, sizeof(hdr.target)) != 0)
    {
        close(fd);
        return PS1_BLOB_WRONG_TARGET;
    }

    if (hdr.image_size < 4 || hdr.image_size > 32 * 1024 * 1024
        || hdr.bss_size > 32 * 1024 * 1024 || hdr.entry >= hdr.image_size
        || hdr.reloc_count > 1000000 || hdr.import_count > 1000000)
    {
        close(fd);
        return PS1_BLOB_BAD_HEADER;
    }

    total_size = (size_t)hdr.image_size + hdr.bss_size;
    free_mem = core_allocatable();
    if (total_size > free_mem)
    {
        close(fd);
        splashf(HZ * 3, "Need %d MB, %d MB free",
                (int)((total_size + 1048575) / 1048576),
                (int)(free_mem / 1048576));
        return PS1_BLOB_NO_MEM;
    }

    handle = core_alloc(total_size);
    if (handle <= 0)
    {
        close(fd);
        return PS1_BLOB_NO_MEM;
    }

    base = core_get_data_pinned(handle);
    status = PS1_BLOB_OK;
    if (read(fd, base, hdr.image_size) != (ssize_t)hdr.image_size)
        status = PS1_BLOB_IO_ERR;
    else if (crc_32(base, hdr.image_size, 0xffffffff) != hdr.image_crc32)
        status = PS1_BLOB_CRC_ERR;
    else
        status = patch(fd, base, hdr.image_size, hdr.reloc_count, false);
    if (status == PS1_BLOB_OK)
        status = patch(fd, base, hdr.image_size, hdr.import_count, true);
    close(fd);

    if (status == PS1_BLOB_OK)
    {
        memset(base + hdr.image_size, 0, hdr.bss_size);
        commit_discard_idcache();
        entry = (int (*)(struct ps1_disc *))(base + hdr.entry);
        *ret_code = entry(disc);
    }

    core_unpin(handle);
    core_free(handle);
    return status;
}
