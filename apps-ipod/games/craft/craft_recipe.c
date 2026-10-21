/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * The recipe book.
 ****************************************************************************/

#include <stdio.h>
#include <string.h>
#include "games/craft/craft_recipe.h"
#include "games/craft/craft_block.h"
#include "games/craft/craft_world.h"

#define R1(o, n, s, a, an)              { o, n, s, { { a, an } } }
#define R2(o, n, s, a, an, b, bn)       { o, n, s, { { a, an }, { b, bn } } }

#define TOOLS(base, mat) \
    R2(base + 0,  1, AT_TABLE, mat, 3, I_STICK, 2), \
    R2(base + 4,  1, AT_TABLE, mat, 1, I_STICK, 2), \
    R2(base + 8,  1, AT_TABLE, mat, 3, I_STICK, 2), \
    R2(base + 12, 1, AT_TABLE, mat, 2, I_STICK, 1)

const struct cr_recipe cr_recipes[] =
{
    R1(B_PLANKS, 4, AT_HAND, B_LOG, 1),
    R1(B_PLANKS, 4, AT_HAND, B_BIRCH_LOG, 1),
    R1(I_STICK, 4, AT_HAND, B_PLANKS, 2),
    R1(B_TABLE, 1, AT_HAND, B_PLANKS, 4),
    R2(B_TORCH, 4, AT_HAND, I_COAL, 1, I_STICK, 1),
    R1(B_FURNACE, 1, AT_TABLE, B_COBBLE, 8),
    TOOLS(I_WOOD_PICK, B_PLANKS),
    TOOLS(I_STONE_PICK, B_COBBLE),
    TOOLS(I_IRON_PICK, I_IRON),
    TOOLS(I_DIAMOND_PICK, I_DIAMOND),
    R1(B_SANDSTONE, 1, AT_HAND, B_SAND, 4),
    R1(B_STONE_BRICK, 4, AT_TABLE, B_STONE, 4),
    R1(B_BOOKSHELF, 1, AT_TABLE, B_PLANKS, 9),
    R2(B_TNT, 1, AT_TABLE, I_GUNPOWDER, 5, B_SAND, 4),
    R1(B_IRON_BLOCK, 1, AT_TABLE, I_IRON, 9),
    R1(B_GOLD_BLOCK, 1, AT_TABLE, I_GOLD, 9),
    R1(B_DIAMOND_BLOCK, 1, AT_TABLE, I_DIAMOND, 9),
    R1(I_IRON, 9, AT_HAND, B_IRON_BLOCK, 1),
    R1(I_GOLD, 9, AT_HAND, B_GOLD_BLOCK, 1),
    R1(I_DIAMOND, 9, AT_HAND, B_DIAMOND_BLOCK, 1),
    R2(B_GLOWSTONE, 1, AT_TABLE, B_TORCH, 4, B_GLASS, 1),
    R1(B_GLASS, 1, AT_FURNACE, B_SAND, 1),
    R1(B_STONE, 1, AT_FURNACE, B_COBBLE, 1),
    R1(I_IRON, 1, AT_FURNACE, B_IRON_ORE, 1),
    R1(I_GOLD, 1, AT_FURNACE, B_GOLD_ORE, 1),
    R1(I_COOKED_PORK, 1, AT_FURNACE, I_PORK, 1),
    R1(I_COAL, 1, AT_FURNACE, B_LOG, 1),
    R1(I_COAL, 1, AT_FURNACE, B_BIRCH_LOG, 1),
    R1(B_BRICK, 1, AT_FURNACE, B_GRAVEL, 1),
};
const int cr_recipe_count = sizeof(cr_recipes) / sizeof(cr_recipes[0]);

/* Smelts a fuel buys: coal eight, a log two, a plank one. */
static const struct { unsigned char id, smelts; } fuels[] =
{
    { I_COAL, 8 }, { B_LOG, 2 }, { B_BIRCH_LOG, 2 }, { B_PLANKS, 1 },
};

void cr_stations_near(int x, int y, int z, bool *table, bool *furnace)
{
    int i, j, k;

    *table = *furnace = false;
    for (i = x - 4; i <= x + 4; i++)
        for (k = z - 4; k <= z + 4; k++)
            for (j = y - 3; j <= y + 4; j++)
            {
                int b = cw_get(i, j, k);
                if (b == B_TABLE)
                    *table = true;
                else if (b == B_FURNACE)
                    *furnace = true;
            }
}

static bool has_fuel(const struct cr_player *p, int fuel)
{
    unsigned i;
    if (fuel > 0)
        return true;
    for (i = 0; i < sizeof(fuels) / sizeof(fuels[0]); i++)
        if (cr_inv_count(p, fuels[i].id))
            return true;
    return false;
}

bool cr_can_make(const struct cr_player *p, const struct cr_recipe *r,
                 bool table, bool furnace, int fuel)
{
    int i;

    if (r->station == AT_TABLE && !table)
        return false;
    if (r->station == AT_FURNACE && (!furnace || !has_fuel(p, fuel)))
        return false;
    for (i = 0; i < 3 && r->in[i][0]; i++)
        if (cr_inv_count(p, r->in[i][0]) < r->in[i][1])
            return false;
    return true;
}

bool cr_make(struct cr_player *p, const struct cr_recipe *r, bool table,
             bool furnace, int *fuel)
{
    int i;

    if (!cr_can_make(p, r, table, furnace, *fuel))
        return false;

    for (i = 0; i < 3 && r->in[i][0]; i++)
        cr_inv_take(p, r->in[i][0], r->in[i][1]);

    if (r->station == AT_FURNACE)
    {
        if (*fuel <= 0)
        {
            unsigned f;
            /* The ingredient may itself have been the last fuel. */
            for (f = 0; f < sizeof(fuels) / sizeof(fuels[0]); f++)
                if (cr_inv_take(p, fuels[f].id, 1))
                {
                    *fuel += fuels[f].smelts;
                    break;
                }
            if (*fuel <= 0)
            {
                for (i = 0; i < 3 && r->in[i][0]; i++)
                    cr_inv_add(p, r->in[i][0], r->in[i][1]);
                return false;
            }
        }
        (*fuel)--;
    }

    /* What does not fit in the inventory is lost. */
    cr_inv_add(p, r->out, r->count);
    return true;
}

void cr_recipe_text(const struct cr_recipe *r, char *buf, int len)
{
    int i, n = 0;

    buf[0] = '\0';
    for (i = 0; i < 3 && r->in[i][0] && n < len; i++)
        n += snprintf(buf + n, len - n, "%s%d %s", i ? ", " : "",
                      r->in[i][1], cr_item_name(r->in[i][0]));
}
