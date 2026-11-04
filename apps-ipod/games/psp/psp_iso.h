/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * PSP UMD images: just enough ISO9660 to name a game, find its boot module,
 * and read files from the disc at the engine's request.
 ****************************************************************************/

#ifndef PSP_ISO_H
#define PSP_ISO_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define PSP_DISC_ID_MAX 16
#define PSP_TITLE_MAX   64
#define PSP_MODULE_MAX  32

/* One UMD image. psp_iso_open() reads the volume descriptor, PSP_GAME's
 * PARAM.SFO and the boot module beside it, which is all the games menu needs
 * to put a name and a disc serial on a disc. The engine then reads the rest
 * of the files through psp_iso_find()/psp_iso_read(). */
struct psp_iso
{
    const char *path;
    int fd;
    bool compressed;            /* CISO/CSO: not readable here, but listable */
    uint32_t bytes;             /* size of the image file */
    char volume_id[33];         /* ISO9660 volume identifier */
    uint32_t root_lba;          /* root directory, kept so a file lookup
                                 * does not re-read the volume descriptor */
    uint32_t root_size;

    char disc_id[PSP_DISC_ID_MAX];   /* PARAM.SFO DISC_ID, e.g. "UCUS98662" */
    char title[PSP_TITLE_MAX];       /* PARAM.SFO TITLE */
    char category[8];                /* PARAM.SFO CATEGORY, "UG" for a game */
    char system_ver[8];              /* PARAM.SFO PSP_SYSTEM_VER */

    bool have_module;
    bool encrypted;             /* ~PSP wrapper; the ELF is only inside it */
    char module[PSP_MODULE_MAX];/* the ~PSP module name, "" for a plain ELF */
    uint32_t module_offset;     /* absolute byte offset of the boot module */
    uint32_t module_size;
    uint32_t entry;             /* ELF e_entry, 0 when encrypted */
    uint32_t image_size;        /* ELF segment file bytes */
    uint32_t mem_size;          /* ELF segment bytes, bss included */
};

enum psp_iso_status
{
    PSP_ISO_OK = 0,
    PSP_ISO_OPEN_ERR,
    PSP_ISO_NOT_ISO,
    PSP_ISO_COMPRESSED,
    PSP_ISO_NO_GAME
};

/* A file name in a PSP games folder: .iso, or .cso so it can be listed and
 * told it is compressed rather than silently skipped. */
bool psp_is_disc_name(const char *name);

enum psp_iso_status psp_iso_open(struct psp_iso *iso, const char *path);
void psp_iso_close(struct psp_iso *iso);

/* Resolves a path on the disc ("/PSP_GAME/USRDIR/...") to a byte offset and
 * length. The leading slash is optional; matching is case-insensitive. */
bool psp_iso_find(struct psp_iso *iso, const char *path,
                  uint32_t *offset, uint32_t *size);

/* Reads up to len bytes, returning how many were read. Reads past the end of
 * the image stop at the end of it. */
uint32_t psp_iso_read(struct psp_iso *iso, uint32_t offset,
                      void *buf, uint32_t len);

#endif /* PSP_ISO_H */
