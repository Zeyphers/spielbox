/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Relocatable N64 engine blob loader.
 ****************************************************************************/

#ifndef N64_BLOB_H
#define N64_BLOB_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "games/n64/n64_api.h"
#include "games/n64/n64_rom.h"

struct n64_blob_header
{
    char     magic[4];       /* "N64B" */
    uint32_t format;         /* 1 */
    uint32_t api_version;    /* N64_API_VERSION the blob was built against */
    char     target[16];     /* "ipod6g", NUL padded */
    uint32_t image_size;     /* bytes of code+rodata+data that follow */
    uint32_t bss_size;       /* zeroed bytes after the image */
    uint32_t entry;          /* offset of the entry function in the image */
    uint32_t reloc_count;    /* uint32_t offsets, after the image */
    uint32_t image_crc32;    /* of the image bytes, before relocation */
    uint32_t heap_wanted;    /* bytes the engine asks for beyond image+bss */
    uint32_t reserved[2];
};

enum n64_blob_status
{
    N64_BLOB_OK = 0,
    N64_BLOB_NOT_FOUND,
    N64_BLOB_WRONG_TARGET,
    N64_BLOB_BAD_HEADER,
    N64_BLOB_NO_MEM,
    N64_BLOB_CRC_ERR,
    N64_BLOB_BAD_RELOC,
    N64_BLOB_IO_ERR
};

enum n64_blob_status n64_blob_load(const char *blob_path,
                                   struct n64_rom *rom,
                                   const struct n64_host_api *api,
                                   int *ret_code);

#endif /* N64_BLOB_H */
