/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Crafting and smelting. A recipe is a list of ingredients and where it
 * may be made: anywhere, at a crafting table, or at a furnace, which also
 * burns fuel.
 *
 * There is no grid: a recipe is picked from a list, which a wheel can do
 * and a 3x3 drag-and-drop can not.
 ****************************************************************************/

#ifndef CRAFT_RECIPE_H
#define CRAFT_RECIPE_H

#include <stdbool.h>
#include "games/craft/craft_player.h"

enum cr_station
{
    AT_HAND = 0,
    AT_TABLE,
    AT_FURNACE,
};

struct cr_recipe
{
    unsigned char out, count, station;
    unsigned char in[3][2];         /* item, count; a zero item ends it */
};

extern const struct cr_recipe cr_recipes[];
extern const int cr_recipe_count;

/* Whether a crafting table and a furnace are within reach of (x,y,z). */
void cr_stations_near(int x, int y, int z, bool *table, bool *furnace);

/* Whether it can be made now, given the stations at hand. */
bool cr_can_make(const struct cr_player *p, const struct cr_recipe *r,
                 bool table, bool furnace, int fuel);

/* Makes it once; false if it could not. *fuel is the furnace's credit,
 * topped up from the inventory as smelting needs it. */
bool cr_make(struct cr_player *p, const struct cr_recipe *r, bool table,
             bool furnace, int *fuel);

/* "2 Planks, 1 Stick" for a recipe's ingredients. */
void cr_recipe_text(const struct cr_recipe *r, char *buf, int len);

#endif /* CRAFT_RECIPE_H */
