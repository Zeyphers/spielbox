/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Relocatable PSP engine blob loader.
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
#include "games/psp/psp_blob.h"

#if defined(IPOD_6G)
#define PSP_CURRENT_TARGET "ipod6g"
#elif defined(IPOD_VIDEO)
#define PSP_CURRENT_TARGET "ipodvideo"
#else
#define PSP_CURRENT_TARGET "unknown"
#endif

enum psp_blob_status psp_blob_load(const char *blob_path,
                                   const struct psp_host_api *api,
                                   int *ret_code)
{
    struct psp_blob_header hdr;
    int fd;
    size_t total_size, free_mem;
    int handle;
    uint8_t *base;
    uint32_t crc;
    size_t relocs_remaining;
    uint32_t reloc_buf[64];
    int (*entry)(const struct psp_host_api *, void *, size_t);
    uintptr_t bss_end, heap_start;
    size_t heap_avail;

    if (!blob_path || !api || !ret_code)
        return PSP_BLOB_BAD_HEADER;

    fd = open(blob_path, O_RDONLY);
    if (fd < 0)
        return PSP_BLOB_NOT_FOUND;

    if (read(fd, &hdr, sizeof(hdr)) != sizeof(hdr))
    {
        close(fd);
        return PSP_BLOB_IO_ERR;
    }

    if (memcmp(hdr.magic, "PSPB", 4) != 0 || hdr.format != 1
        || hdr.api_version != PSP_API_VERSION)
    {
        close(fd);
        return PSP_BLOB_BAD_HEADER;
    }

    if (strncmp(hdr.target, PSP_CURRENT_TARGET, sizeof(hdr.target)) != 0)
    {
        close(fd);
        return PSP_BLOB_WRONG_TARGET;
    }

    if (hdr.image_size == 0 || hdr.image_size > 48 * 1024 * 1024
        || hdr.entry >= hdr.image_size || hdr.reloc_count > 1000000)
    {
        close(fd);
        return PSP_BLOB_BAD_HEADER;
    }

    total_size = (size_t)hdr.image_size + hdr.bss_size + hdr.heap_wanted + 64;
    free_mem = core_allocatable();
    if (total_size > free_mem)
    {
        char msg[64];

        close(fd);
        snprintf(msg, sizeof(msg), "Need %d MB, %d MB free",
                 (int)((total_size + 1048575) / 1048576),
                 (int)(free_mem / 1048576));
        splash(HZ * 3, msg);
        return PSP_BLOB_NO_MEM;
    }

    handle = core_alloc(total_size);
    if (handle <= 0)
    {
        close(fd);
        return PSP_BLOB_NO_MEM;
    }

    base = core_get_data_pinned(handle);
    if (read(fd, base, hdr.image_size) != (ssize_t)hdr.image_size)
    {
        core_unpin(handle);
        core_free(handle);
        close(fd);
        return PSP_BLOB_IO_ERR;
    }

    crc = crc_32(base, hdr.image_size, 0xffffffff);
    if (crc != hdr.image_crc32)
    {
        core_unpin(handle);
        core_free(handle);
        close(fd);
        return PSP_BLOB_CRC_ERR;
    }

    relocs_remaining = hdr.reloc_count;
    while (relocs_remaining > 0)
    {
        size_t batch = relocs_remaining < ARRAYLEN(reloc_buf)
                       ? relocs_remaining : ARRAYLEN(reloc_buf);
        size_t bytes_to_read = batch * sizeof(uint32_t);

        if (read(fd, reloc_buf, bytes_to_read) != (ssize_t)bytes_to_read)
        {
            core_unpin(handle);
            core_free(handle);
            close(fd);
            return PSP_BLOB_IO_ERR;
        }

        for (size_t i = 0; i < batch; i++)
        {
            uint32_t off = reloc_buf[i];

            if (off > hdr.image_size - 4 || (off & 3) != 0)
            {
                core_unpin(handle);
                core_free(handle);
                close(fd);
                return PSP_BLOB_BAD_RELOC;
            }
            *(uint32_t *)(base + off) += (uint32_t)(uintptr_t)base;
        }
        relocs_remaining -= batch;
    }

    close(fd);

    memset(base + hdr.image_size, 0, hdr.bss_size);
    commit_discard_idcache();

    entry = (int (*)(const struct psp_host_api *, void *, size_t))
            (base + hdr.entry);
    bss_end = (uintptr_t)base + hdr.image_size + hdr.bss_size;
    heap_start = (bss_end + 7) & ~((uintptr_t)7);
    heap_avail = ((uintptr_t)base + total_size) - heap_start;

    *ret_code = entry(api, (void *)heap_start, heap_avail);

    core_unpin(handle);
    core_free(handle);
    return PSP_BLOB_OK;
}
