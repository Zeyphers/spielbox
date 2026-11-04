/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Relocatable PSP engine blob loader. The layout is the one the N64 section
 * uses: a 60-byte header, the image, then one uint32 offset per absolute
 * word that needs the load address added.
 ****************************************************************************/

#ifndef PSP_BLOB_H
#define PSP_BLOB_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "games/psp/psp_api.h"

struct psp_blob_header
{
    char     magic[4];       /* "PSPB" */
    uint32_t format;         /* 1 */
    uint32_t api_version;    /* PSP_API_VERSION the blob was built against */
    char     target[16];     /* "ipod6g", NUL padded */
    uint32_t image_size;     /* bytes of code+rodata+data that follow */
    uint32_t bss_size;       /* zeroed bytes after the image */
    uint32_t entry;          /* offset of the entry function in the image */
    uint32_t reloc_count;    /* uint32_t offsets, after the image */
    uint32_t image_crc32;    /* of the image bytes, before relocation */
    uint32_t heap_wanted;    /* bytes the engine asks for beyond image+bss */
    uint32_t reserved[2];
};

enum psp_blob_status
{
    PSP_BLOB_OK = 0,
    PSP_BLOB_NOT_FOUND,
    PSP_BLOB_WRONG_TARGET,
    PSP_BLOB_BAD_HEADER,
    PSP_BLOB_NO_MEM,
    PSP_BLOB_CRC_ERR,
    PSP_BLOB_BAD_RELOC,
    PSP_BLOB_IO_ERR
};

/* Loads and runs the engine, returning the engine's own exit code in
 * *ret_code. The engine asks for guest RAM through heap_wanted; it gets one
 * block for its image, its bss and that RAM together. */
enum psp_blob_status psp_blob_load(const char *blob_path,
                                   const struct psp_host_api *api,
                                   int *ret_code);

#endif /* PSP_BLOB_H */
