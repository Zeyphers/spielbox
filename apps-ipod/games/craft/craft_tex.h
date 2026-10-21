/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * PodCraft's pixels: 16x16 RGB565 block textures, the item icons and the
 * mob sprites, all painted at start-up from a fixed seed, so nothing is
 * read from disk and every world looks the same.
 *
 * A texel of TEX_CLEAR is transparent.
 ****************************************************************************/

#ifndef CRAFT_TEX_H
#define CRAFT_TEX_H

#include <stdint.h>

#define TEX_SIZE    16
#define TEX_SHIFT   4
#define TEX_TEXELS  (TEX_SIZE * TEX_SIZE)
#define TEX_CLEAR   0

enum cr_tex_id
{
    T_STONE = 0,
    T_DIRT,
    T_GRASS_TOP,
    T_GRASS_SIDE,
    T_COBBLE,
    T_PLANKS,
    T_BEDROCK,
    T_SAND,
    T_GRAVEL,
    T_LOG_SIDE,
    T_LOG_TOP,
    T_LEAVES,
    T_GLASS,
    T_COAL_ORE,
    T_IRON_ORE,
    T_GOLD_ORE,
    T_DIAMOND_ORE,
    T_WATER,
    T_SNOW,
    T_SNOW_SIDE,
    T_CACTUS_SIDE,
    T_CACTUS_TOP,
    T_BRICK,
    T_BOOKSHELF,
    T_TABLE_TOP,
    T_TABLE_SIDE,
    T_FURNACE_FRONT,
    T_FURNACE_TOP,
    T_TORCH,
    T_RED_FLOWER,
    T_YELLOW_FLOWER,
    T_TALL_GRASS,
    T_SAPLING,
    T_WOOL,
    T_GLOWSTONE,
    T_TNT_SIDE,
    T_TNT_TOP,
    T_STONE_BRICK,
    T_BIRCH_SIDE,
    T_BIRCH_LEAVES,
    T_SANDSTONE,
    T_SANDSTONE_TOP,
    T_LAVA,
    T_OBSIDIAN,
    T_MOSSY,
    T_IRON_BLOCK,
    T_GOLD_BLOCK,
    T_DIAMOND_BLOCK,
    T_RED_WOOL,
    T_BLUE_WOOL,
    T_GREEN_WOOL,
    T_YELLOW_WOOL,
    T_BLACK_WOOL,
    T_PUMPKIN_SIDE,
    T_PUMPKIN_FACE,
    T_PUMPKIN_TOP,
    T_COUNT,
};

enum cr_sprite_id
{
    SPR_PIG = 0,
    SPR_ZOMBIE,
    SPR_CREEPER,
    SPR_COUNT,
};

/* Mob sprites are 16 wide and 32 tall; a short mob leaves the top clear. */
#define SPR_W 16
#define SPR_H 32

struct cr_art
{
    uint16_t tex[T_COUNT][TEX_TEXELS];
    uint16_t icon[128][TEX_TEXELS];             /* by item id */
    uint16_t sprite[SPR_COUNT][SPR_W * SPR_H];
    uint8_t crack[TEX_TEXELS];                  /* stage a texel cracks at */
    uint8_t cloud[64 * 64 / 8];                 /* 1 bit per 8x8 block cell */
};

/* Paints everything into 'art'. */
void cr_tex_build(struct cr_art *art);

static inline uint16_t cr_rgb(int r, int g, int b)
{
    uint16_t c;
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    c = (uint16_t)(((r & 0xf8) << 8) | ((g & 0xfc) << 3) | (b >> 3));
    return c == TEX_CLEAR ? 0x0821 : c;
}

#endif /* CRAFT_TEX_H */
