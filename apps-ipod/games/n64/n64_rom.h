/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * N64 cartridge ROM access: format detection, byte-order normalization,
 * and header parsing.
 ****************************************************************************/

#ifndef N64_ROM_H
#define N64_ROM_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define N64_DIR "/N64"

enum n64_byte_order
{
    N64_ORDER_UNKNOWN = 0,
    N64_ORDER_BE,       /* .z64: 80 37 12 40 */
    N64_ORDER_BS,       /* .v64: 37 80 40 12 (16-bit byte-swapped) */
    N64_ORDER_LE        /* .n64: 40 12 37 80 (32-bit little-endian) */
};

struct n64_rom
{
    const char *path;
    int fd;
    int order;
    uint32_t size;
};

bool is_rom_name(const char *name);
bool n64_rom_open(struct n64_rom *rom, const char *path);
void n64_rom_close(struct n64_rom *rom);
bool n64_rom_read(struct n64_rom *rom, uint32_t offset, void *buf, size_t len);
bool n64_rom_id(struct n64_rom *rom, char id[5], char *title, size_t len);

#endif /* N64_ROM_H */
