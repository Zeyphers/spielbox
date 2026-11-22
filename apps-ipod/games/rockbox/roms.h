/* The ROM folders the Rockbox emulators play from, one Games-menu console
 * each. A cover is <folder>/covers/<ROM name without extension>.jpg. */
#ifndef ROMS_H
#define ROMS_H

#include <stdbool.h>
#include <stddef.h>

enum rom_system { ROMS_GB, ROMS_ZX, ROMS_CHIP8, ROMS_COUNT };

void roms_scan(void);
int roms_count(int sys);
const char *roms_name(int sys, int item, char *buf, size_t len);
bool roms_cover(int sys, int item, char *path, size_t len);
int roms_launch(int sys, int item);

/* Pac-Man has one board and no ROM to choose: a plain Games row. */
int pacbox_screen(void);

#endif
