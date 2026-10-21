/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * The world: a square of columns 64 blocks tall, a byte per block and a
 * byte of light per block, the light Minecraft's two channels -- the sky's
 * in the high nibble and torches' in the low.
 *
 * An index is (x << (bits + 6)) | (z << 6) | y, so a column is contiguous
 * and the renderer steps along any axis by adding a constant. The outermost
 * ring of columns is B_BORDER all the way up, which lets a ray run without
 * checking x and z at all.
 ****************************************************************************/

#ifndef CRAFT_WORLD_H
#define CRAFT_WORLD_H

#include <stdint.h>
#include <stdbool.h>
#include "games/craft/craft_math.h"
#include "games/craft/craft_block.h"

#define CW_H        64
#define CW_YBITS    6
#define CW_SEA      30

/* The day, in ticks of 1/100 s: twenty minutes, as Minecraft's. */
#define CW_DAY      (20 * 60 * 100)

struct cr_world
{
    uint8_t *blk;
    uint8_t *light;
    uint32_t *queue;        /* light work, two halves */
    int queue_len;          /* entries in each half */
    int bits;               /* log2 of the side */
    int size;
    int shift;              /* bits + CW_YBITS */
    int ymax;               /* nothing solid above this anywhere */
    uint32_t seed;
    fix spawn_x, spawn_y, spawn_z;
    uint32_t ticks;
};

extern struct cr_world cw;

static inline int cw_idx(int x, int y, int z)
{
    return (x << cw.shift) | (z << CW_YBITS) | y;
}

static inline bool cw_inside(int x, int y, int z)
{
    return (unsigned)x < (unsigned)cw.size && (unsigned)z < (unsigned)cw.size
        && (unsigned)y < CW_H;
}

static inline int cw_get(int x, int y, int z)
{
    if ((unsigned)x >= (unsigned)cw.size || (unsigned)z >= (unsigned)cw.size
        || y < 0)
        return B_BORDER;
    if (y >= CW_H)
        return B_AIR;
    return cw.blk[cw_idx(x, y, z)];
}

/* Combined light 0..15 at a cell, for the given sky brightness 0..15. */
static inline int cw_light_at(int idx, int sky)
{
    int l = cw.light[idx], s = (l >> 4) * sky / 15, b = l & 15;
    return s > b ? s : b;
}

/* Bytes the world needs for a side of 1 << bits, light queue included. */
long cw_bytes(int bits);

/* Points the world at its memory. */
void cw_attach(void *mem, int bits);

/* Changes a block and everything that follows from it: light, sand
 * falling, the plants it was holding up. */
void cw_set(int x, int y, int z, int b);

/* Recomputes all light from scratch. */
void cw_light_all(void (*progress)(int pct));

/* Builds a fresh world from 'seed'. progress() is called with 0..100 and
 * is where the caller draws and yields. */
void cw_generate(uint32_t seed, void (*progress)(int pct));

/* Grows a tree on (x,y,z), the block above the ground; false if there was
 * no room. */
bool cw_grow_tree(int x, int y, int z, uint32_t *rs);

/* Highest y that is not air in a column, or -1. */
int cw_top(int x, int z);

/* The player's state rides along with the world in one file: 'extra' is
 * saved after the header and handed back on load. */
bool cw_save(const char *path, const void *extra, int extra_len);
bool cw_load(const char *path, void *extra, int extra_len,
             void (*progress)(int pct));

/* The side length a file was saved with, or 0 if it is not a world. */
int cw_file_bits(const char *path);

#endif /* CRAFT_WORLD_H */
