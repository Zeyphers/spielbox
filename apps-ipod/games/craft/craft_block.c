/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * The block table and the rules read from it.
 ****************************************************************************/

#include <stddef.h>
#include "games/craft/craft_block.h"
#include "games/craft/craft_tex.h"

#define NEVER 0xffff

#define CUBE(n, t, f, tool, tier, drop, hard) \
    { n, t, t, t, RK_OPAQUE, BF_SOLID|BF_OPAQUE|BF_TARGET|(f), 0, 15, \
      tool, tier, drop, hard }
#define CUBE3(n, top, side, bot, f, tool, tier, drop, hard) \
    { n, top, side, bot, RK_OPAQUE, BF_SOLID|BF_OPAQUE|BF_TARGET|(f), 0, 15, \
      tool, tier, drop, hard }
#define PLANT(n, t, drop) \
    { n, t, t, t, RK_CROSS, BF_TARGET|BF_PLACE_ON, 0, 0, \
      TOOL_NONE, 0, drop, 0 }

const struct cr_block_def cr_blocks[64] =
{
    [B_AIR]         = { "Air", 0, 0, 0, RK_AIR, 0, 0, 0, 0, 0, B_AIR, 0 },
    [B_STONE]       = CUBE("Stone", T_STONE, 0, TOOL_PICK, 1, B_COBBLE, 15),
    [B_GRASS]       = CUBE3("Grass", T_GRASS_TOP, T_GRASS_SIDE, T_DIRT, 0,
                            TOOL_SHOVEL, 0, B_DIRT, 6),
    [B_DIRT]        = CUBE("Dirt", T_DIRT, 0, TOOL_SHOVEL, 0, B_DIRT, 5),
    [B_COBBLE]      = CUBE("Cobblestone", T_COBBLE, 0, TOOL_PICK, 1,
                           B_COBBLE, 20),
    [B_PLANKS]      = CUBE("Planks", T_PLANKS, 0, TOOL_AXE, 0, B_PLANKS, 20),
    [B_BEDROCK]     = CUBE("Bedrock", T_BEDROCK, 0, TOOL_NONE, 0, B_AIR,
                           NEVER),
    [B_SAND]        = CUBE("Sand", T_SAND, BF_FALLS, TOOL_SHOVEL, 0, B_SAND,
                           5),
    [B_GRAVEL]      = CUBE("Gravel", T_GRAVEL, BF_FALLS, TOOL_SHOVEL, 0,
                           B_GRAVEL, 6),
    [B_LOG]         = CUBE3("Log", T_LOG_TOP, T_LOG_SIDE, T_LOG_TOP, 0,
                            TOOL_AXE, 0, B_LOG, 20),
    [B_LEAVES]      = { "Leaves", T_LEAVES, T_LEAVES, T_LEAVES, RK_CUTOUT,
                        BF_SOLID|BF_TARGET, 0, 1, TOOL_NONE, 0, B_AIR, 2 },
    [B_GLASS]       = { "Glass", T_GLASS, T_GLASS, T_GLASS, RK_CUTOUT,
                        BF_SOLID|BF_TARGET, 0, 0, TOOL_NONE, 0, B_AIR, 3 },
    [B_COAL_ORE]    = CUBE("Coal Ore", T_COAL_ORE, 0, TOOL_PICK, 1, I_COAL,
                           30),
    [B_IRON_ORE]    = CUBE("Iron Ore", T_IRON_ORE, 0, TOOL_PICK, 2,
                           B_IRON_ORE, 30),
    [B_GOLD_ORE]    = CUBE("Gold Ore", T_GOLD_ORE, 0, TOOL_PICK, 3,
                           B_GOLD_ORE, 30),
    [B_DIAMOND_ORE] = CUBE("Diamond Ore", T_DIAMOND_ORE, 0, TOOL_PICK, 3,
                           I_DIAMOND, 30),
    [B_WATER]       = { "Water", T_WATER, T_WATER, T_WATER, RK_WATER,
                        BF_LIQUID, 0, 2, TOOL_NONE, 0, B_AIR, NEVER },
    [B_SNOW_GRASS]  = CUBE3("Snowy Grass", T_SNOW, T_SNOW_SIDE, T_DIRT, 0,
                            TOOL_SHOVEL, 0, B_DIRT, 6),
    [B_CACTUS]      = { "Cactus", T_CACTUS_TOP, T_CACTUS_SIDE, T_CACTUS_TOP,
                        RK_CUTOUT, BF_SOLID|BF_TARGET|BF_HURTS|BF_PLACE_ON,
                        0, 0, TOOL_NONE, 0, B_CACTUS, 4 },
    [B_BRICK]       = CUBE("Bricks", T_BRICK, 0, TOOL_PICK, 1, B_BRICK, 20),
    [B_BOOKSHELF]   = CUBE3("Bookshelf", T_PLANKS, T_BOOKSHELF, T_PLANKS, 0,
                            TOOL_AXE, 0, B_PLANKS, 15),
    [B_TABLE]       = CUBE3("Crafting Table", T_TABLE_TOP, T_TABLE_SIDE,
                            T_PLANKS, 0, TOOL_AXE, 0, B_TABLE, 25),
    [B_FURNACE]     = CUBE3("Furnace", T_FURNACE_TOP, T_FURNACE_FRONT,
                            T_FURNACE_TOP, 0, TOOL_PICK, 1, B_FURNACE, 35),
    [B_TORCH]       = { "Torch", T_TORCH, T_TORCH, T_TORCH, RK_CROSS,
                        BF_TARGET|BF_PLACE_ON, 14, 0, TOOL_NONE, 0, B_TORCH,
                        0 },
    [B_RED_FLOWER]  = PLANT("Rose", T_RED_FLOWER, B_RED_FLOWER),
    [B_YELLOW_FLOWER] = PLANT("Dandelion", T_YELLOW_FLOWER, B_YELLOW_FLOWER),
    [B_TALL_GRASS]  = PLANT("Tall Grass", T_TALL_GRASS, B_AIR),
    [B_SAPLING]     = PLANT("Sapling", T_SAPLING, B_SAPLING),
    [B_WOOL]        = CUBE("Wool", T_WOOL, 0, TOOL_NONE, 0, B_WOOL, 8),
    [B_GLOWSTONE]   = { "Glowstone", T_GLOWSTONE, T_GLOWSTONE, T_GLOWSTONE,
                        RK_OPAQUE, BF_SOLID|BF_OPAQUE|BF_TARGET, 15, 15,
                        TOOL_NONE, 0, B_GLOWSTONE, 3 },
    [B_TNT]         = CUBE3("TNT", T_TNT_TOP, T_TNT_SIDE, T_TNT_TOP, 0,
                            TOOL_NONE, 0, B_TNT, 0),
    [B_STONE_BRICK] = CUBE("Stone Bricks", T_STONE_BRICK, 0, TOOL_PICK, 1,
                           B_STONE_BRICK, 15),
    [B_BIRCH_LOG]   = CUBE3("Birch Log", T_LOG_TOP, T_BIRCH_SIDE, T_LOG_TOP,
                            0, TOOL_AXE, 0, B_BIRCH_LOG, 20),
    [B_BIRCH_LEAVES] = { "Birch Leaves", T_BIRCH_LEAVES, T_BIRCH_LEAVES,
                         T_BIRCH_LEAVES, RK_CUTOUT, BF_SOLID|BF_TARGET, 0, 1,
                         TOOL_NONE, 0, B_AIR, 2 },
    [B_SANDSTONE]   = CUBE3("Sandstone", T_SANDSTONE_TOP, T_SANDSTONE,
                            T_SANDSTONE_TOP, 0, TOOL_PICK, 1, B_SANDSTONE, 8),
    [B_LAVA]        = { "Lava", T_LAVA, T_LAVA, T_LAVA, RK_OPAQUE,
                        BF_LIQUID|BF_HURTS, 15, 15, TOOL_NONE, 0, B_AIR,
                        NEVER },
    [B_OBSIDIAN]    = CUBE("Obsidian", T_OBSIDIAN, 0, TOOL_PICK, 4,
                           B_OBSIDIAN, 500),
    [B_SNOW]        = CUBE("Snow", T_SNOW, 0, TOOL_SHOVEL, 0, B_SNOW, 2),
    [B_MOSSY_COBBLE] = CUBE("Mossy Cobblestone", T_MOSSY, 0, TOOL_PICK, 1,
                            B_MOSSY_COBBLE, 20),
    [B_IRON_BLOCK]  = CUBE("Iron Block", T_IRON_BLOCK, 0, TOOL_PICK, 2,
                           B_IRON_BLOCK, 50),
    [B_GOLD_BLOCK]  = CUBE("Gold Block", T_GOLD_BLOCK, 0, TOOL_PICK, 3,
                           B_GOLD_BLOCK, 30),
    [B_DIAMOND_BLOCK] = CUBE("Diamond Block", T_DIAMOND_BLOCK, 0, TOOL_PICK,
                             3, B_DIAMOND_BLOCK, 50),
    [B_RED_WOOL]    = CUBE("Red Wool", T_RED_WOOL, 0, TOOL_NONE, 0,
                           B_RED_WOOL, 8),
    [B_BLUE_WOOL]   = CUBE("Blue Wool", T_BLUE_WOOL, 0, TOOL_NONE, 0,
                           B_BLUE_WOOL, 8),
    [B_GREEN_WOOL]  = CUBE("Green Wool", T_GREEN_WOOL, 0, TOOL_NONE, 0,
                           B_GREEN_WOOL, 8),
    [B_YELLOW_WOOL] = CUBE("Yellow Wool", T_YELLOW_WOOL, 0, TOOL_NONE, 0,
                           B_YELLOW_WOOL, 8),
    [B_BLACK_WOOL]  = CUBE("Black Wool", T_BLACK_WOOL, 0, TOOL_NONE, 0,
                           B_BLACK_WOOL, 8),
    [B_PUMPKIN]     = CUBE3("Pumpkin", T_PUMPKIN_TOP, T_PUMPKIN_FACE,
                            T_PUMPKIN_TOP, 0, TOOL_AXE, 0, B_PUMPKIN, 10),
    [B_BORDER]      = { "Edge", 0, 0, 0, RK_END, BF_SOLID|BF_OPAQUE, 0, 15,
                        TOOL_NONE, 0, B_AIR, NEVER },
};

const uint8_t cr_creative_list[] =
{
    B_GRASS, B_DIRT, B_STONE, B_COBBLE, B_MOSSY_COBBLE, B_STONE_BRICK,
    B_BRICK, B_PLANKS, B_LOG, B_BIRCH_LOG, B_LEAVES, B_BIRCH_LEAVES,
    B_GLASS, B_SAND, B_SANDSTONE, B_GRAVEL, B_SNOW, B_SNOW_GRASS,
    B_WOOL, B_RED_WOOL, B_YELLOW_WOOL, B_GREEN_WOOL, B_BLUE_WOOL,
    B_BLACK_WOOL, B_BOOKSHELF, B_TABLE, B_FURNACE, B_PUMPKIN, B_TNT,
    B_GLOWSTONE, B_TORCH, B_RED_FLOWER, B_YELLOW_FLOWER, B_TALL_GRASS,
    B_SAPLING, B_CACTUS, B_COAL_ORE, B_IRON_ORE, B_GOLD_ORE,
    B_DIAMOND_ORE, B_IRON_BLOCK, B_GOLD_BLOCK, B_DIAMOND_BLOCK,
    B_OBSIDIAN, B_BEDROCK, B_WATER, B_LAVA,
};
const int cr_creative_count = sizeof(cr_creative_list);

static const char *const item_names[] =
{
    [I_STICK - 64]       = "Stick",
    [I_COAL - 64]        = "Coal",
    [I_IRON - 64]        = "Iron Ingot",
    [I_GOLD - 64]        = "Gold Ingot",
    [I_DIAMOND - 64]     = "Diamond",
    [I_APPLE - 64]       = "Apple",
    [I_PORK - 64]        = "Raw Porkchop",
    [I_COOKED_PORK - 64] = "Cooked Porkchop",
    [I_FLESH - 64]       = "Rotten Flesh",
    [I_GUNPOWDER - 64]   = "Gunpowder",
};

static const char *const tool_kinds[] = { "Pickaxe", "Shovel", "Axe", "Sword" };
static const char *const tool_tiers[] = { "Wooden", "Stone", "Iron",
                                          "Diamond" };

const char *cr_item_name(int id)
{
    static char buf[24];

    if (id > 0 && id < 64)
        return cr_blocks[id].name;
    if (id >= 64 && id < I_ITEM_END)
        return item_names[id - 64];
    if (cr_is_tool(id))
    {
        const char *a = tool_tiers[(id - I_TOOL_FIRST) % 4];
        const char *b = tool_kinds[(id - I_TOOL_FIRST) / 4];
        char *p = buf;

        while (*a)
            *p++ = *a++;
        *p++ = ' ';
        while (*b)
            *p++ = *b++;
        *p = '\0';
        return buf;
    }
    return "";
}

int cr_item_stack(int id)
{
    if (cr_is_tool(id))
        return 1;
    if (id == I_PORK || id == I_COOKED_PORK)
        return 16;
    return 64;
}

int cr_tool_uses(int id)
{
    static const int uses[] = { 60, 132, 251, 1562 };
    return cr_is_tool(id) ? uses[(id - I_TOOL_FIRST) % 4] : 0;
}

int cr_food_value(int id)
{
    switch (id)
    {
        case I_APPLE:       return 4;
        case I_PORK:        return 3;
        case I_COOKED_PORK: return 8;
        case I_FLESH:       return 2;
        default:            return 0;
    }
}

int cr_break_ms(int block, int held, bool *harvest)
{
    const struct cr_block_def *d = &cr_blocks[block & 63];
    int kind = cr_tool_kind(held), tier = cr_tool_tier(held);
    int speed = 1;

    if (d->hardness == NEVER)
    {
        *harvest = false;
        return -1;
    }

    *harvest = d->tier == 0 || (kind == d->tool && tier >= d->tier);

    if (kind != TOOL_NONE && kind == d->tool)
        speed = tier * 2;           /* wood 2, stone 4, iron 6, diamond 8 */
    else if (kind == TOOL_SWORD && (block == B_LEAVES
                                    || block == B_BIRCH_LEAVES))
        speed = 2;

    /* Minecraft's own figures: 1.5x the hardness in seconds when the tool
     * can take the block, 5x when it can not. */
    return d->hardness * (*harvest ? 150 : 500) / speed;
}
