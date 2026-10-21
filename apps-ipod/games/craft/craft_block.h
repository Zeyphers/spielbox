/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * What PodCraft's blocks and items are: how they draw, what breaks them,
 * what they drop and what they light.
 *
 * Item ids below 64 are blocks and place as themselves; ids from 64 are
 * things that only live in the inventory.
 ****************************************************************************/

#ifndef CRAFT_BLOCK_H
#define CRAFT_BLOCK_H

#include <stdint.h>
#include <stdbool.h>

enum cr_block_id
{
    B_AIR = 0,
    B_STONE,
    B_GRASS,
    B_DIRT,
    B_COBBLE,
    B_PLANKS,
    B_BEDROCK,
    B_SAND,
    B_GRAVEL,
    B_LOG,
    B_LEAVES,
    B_GLASS,
    B_COAL_ORE,
    B_IRON_ORE,
    B_GOLD_ORE,
    B_DIAMOND_ORE,
    B_WATER,
    B_SNOW_GRASS,
    B_CACTUS,
    B_BRICK,
    B_BOOKSHELF,
    B_TABLE,
    B_FURNACE,
    B_TORCH,
    B_RED_FLOWER,
    B_YELLOW_FLOWER,
    B_TALL_GRASS,
    B_SAPLING,
    B_WOOL,
    B_GLOWSTONE,
    B_TNT,
    B_STONE_BRICK,
    B_BIRCH_LOG,
    B_BIRCH_LEAVES,
    B_SANDSTONE,
    B_LAVA,
    B_OBSIDIAN,
    B_SNOW,
    B_MOSSY_COBBLE,
    B_IRON_BLOCK,
    B_GOLD_BLOCK,
    B_DIAMOND_BLOCK,
    B_RED_WOOL,
    B_BLUE_WOOL,
    B_GREEN_WOOL,
    B_YELLOW_WOOL,
    B_BLACK_WOOL,
    B_PUMPKIN,
    B_COUNT,

    /* The world's edge. Never drawn, never broken, always solid. */
    B_BORDER = 63,
};

enum cr_item_id
{
    I_STICK = 64,
    I_COAL,
    I_IRON,
    I_GOLD,
    I_DIAMOND,
    I_APPLE,
    I_PORK,
    I_COOKED_PORK,
    I_FLESH,
    I_GUNPOWDER,
    I_ITEM_END,

    /* Tools: kind * 4 + tier, kinds pick, shovel, axe, sword and tiers
     * wood, stone, iron, diamond. */
    I_TOOL_FIRST = 80,
    I_WOOD_PICK = 80, I_STONE_PICK, I_IRON_PICK, I_DIAMOND_PICK,
    I_WOOD_SHOVEL, I_STONE_SHOVEL, I_IRON_SHOVEL, I_DIAMOND_SHOVEL,
    I_WOOD_AXE, I_STONE_AXE, I_IRON_AXE, I_DIAMOND_AXE,
    I_WOOD_SWORD, I_STONE_SWORD, I_IRON_SWORD, I_DIAMOND_SWORD,
    I_TOOL_END,
};

enum cr_tool_kind
{
    TOOL_NONE = 0,
    TOOL_PICK,
    TOOL_SHOVEL,
    TOOL_AXE,
    TOOL_SWORD,
};

/* How the renderer treats a cell its ray enters. */
enum cr_render_kind
{
    RK_AIR = 0,
    RK_OPAQUE,      /* a textured cube that stops the ray */
    RK_CUTOUT,      /* a cube whose clear texels let the ray through */
    RK_WATER,       /* tints what is behind it */
    RK_CROSS,       /* two crossed quads inside the cell: plants, torches */
    RK_END,         /* the world's edge */
};

#define BF_SOLID    0x01    /* collides */
#define BF_OPAQUE   0x02    /* stops light and hides neighbours */
#define BF_LIQUID   0x04
#define BF_TARGET   0x08    /* the crosshair can pick it */
#define BF_PLACE_ON 0x10    /* needs a solid block under it */
#define BF_FALLS    0x20    /* sand and gravel */
#define BF_HURTS    0x40    /* cactus and lava */

struct cr_block_def
{
    const char *name;
    uint8_t tex_top, tex_side, tex_bottom;
    uint8_t render;         /* enum cr_render_kind */
    uint8_t flags;
    uint8_t emit;           /* light given off, 0..15 */
    uint8_t dim;            /* extra light lost passing through */
    uint8_t tool;           /* enum cr_tool_kind that is quick on it */
    uint8_t tier;           /* least tool tier that gets a drop; 0 = hand */
    uint8_t drop;           /* item id, or B_AIR for nothing */
    uint16_t hardness;      /* tenths; 0xffff can not be broken */
};

extern const struct cr_block_def cr_blocks[64];

static inline bool cr_is_tool(int id)
{
    return id >= I_TOOL_FIRST && id < I_TOOL_END;
}

static inline int cr_tool_kind(int id)
{
    return cr_is_tool(id) ? (id - I_TOOL_FIRST) / 4 + TOOL_PICK : TOOL_NONE;
}

/* 1 wood .. 4 diamond, 0 for anything that is not a tool. */
static inline int cr_tool_tier(int id)
{
    return cr_is_tool(id) ? (id - I_TOOL_FIRST) % 4 + 1 : 0;
}

const char *cr_item_name(int id);
int cr_item_stack(int id);           /* most that fit in a slot */
int cr_tool_uses(int id);            /* durability */
int cr_food_value(int id);           /* hunger restored, 0 if not food */

/* How long the held item takes to break this block, in ms, and whether
 * doing so yields its drop. */
int cr_break_ms(int block, int held, bool *harvest);

/* The blocks creative mode offers, in palette order. */
extern const uint8_t cr_creative_list[];
extern const int cr_creative_count;

#endif /* CRAFT_BLOCK_H */
