/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Relocatable PS1 engine blob loader. The layout is the N64 and PSP
 * sections' 60-byte header, the image, and one uint32 offset per absolute
 * word that needs the load address added; then one (offset, index) pair of
 * uint32s per word that needs the address of firmware symbol 'index' of
 * ps1_imports.h added.
 ****************************************************************************/

#ifndef PS1_BLOB_H
#define PS1_BLOB_H

#include <stdint.h>
#include "games/ps1/ps1_disc.h"

struct ps1_blob_header
{
    char     magic[4];       /* "PS1B" */
    uint32_t format;         /* 1 */
    uint32_t api_version;    /* PS1_API_VERSION the blob was built against */
    char     target[16];     /* "ipod6g", NUL padded */
    uint32_t image_size;     /* bytes of code+rodata+data that follow */
    uint32_t bss_size;       /* zeroed bytes after the image */
    uint32_t entry;          /* offset of ps1_entry() in the image */
    uint32_t reloc_count;    /* uint32_t offsets, after the image */
    uint32_t image_crc32;    /* of the image bytes, before relocation */
    uint32_t heap_wanted;    /* unused: the engines allocate their own */
    uint32_t import_count;   /* (offset, index) pairs, after the relocs */
    uint32_t reserved;
};

enum ps1_blob_status
{
    PS1_BLOB_OK = 0,
    PS1_BLOB_NOT_FOUND,
    PS1_BLOB_WRONG_TARGET,
    PS1_BLOB_BAD_HEADER,
    PS1_BLOB_NO_MEM,
    PS1_BLOB_CRC_ERR,
    PS1_BLOB_BAD_RELOC,
    PS1_BLOB_IO_ERR
};

/* Loads the engine, plays 'disc' until the player quits and frees the
 * engine again. *ret_code is the engine's root menu code. */
enum ps1_blob_status ps1_blob_load(const char *blob_path,
                                   struct ps1_disc *disc, int *ret_code);

#endif /* PS1_BLOB_H */
