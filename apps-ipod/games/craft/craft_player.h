/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Bodies in the world -- the player's and the mobs' -- and the player's
 * own state: health, hunger, breath and inventory.
 ****************************************************************************/

#ifndef CRAFT_PLAYER_H
#define CRAFT_PLAYER_H

#include <stdint.h>
#include <stdbool.h>
#include "games/craft/craft_math.h"

#define INV_SLOTS   36
#define HOTBAR      9

#define PL_HEIGHT   (FIX_ONE * 18 / 10)
#define PL_EYE      (FIX_ONE * 162 / 100)
#define PL_HALF     (FIX_ONE * 3 / 10)
#define PL_REACH    (FIX_ONE * 5)
#define PL_AIR      1500            /* ticks of breath: fifteen seconds */

struct cr_body
{
    fix x, y, z;            /* feet, centred */
    fix vy;
    fix half, height;
    fix fall_from;          /* highest point of the current fall */
    bool on_ground;
    bool in_water;          /* feet in water */
    bool in_lava;
};

struct cr_slot
{
    uint8_t id;
    uint8_t count;
    uint16_t wear;
};

struct cr_player
{
    struct cr_body body;
    int yaw, pitch;
    bool flying;
    bool head_water;
    int health;             /* half hearts, 0..20 */
    int food;               /* 0..20 */
    int air;                /* ticks */
    int food_ticks, regen_ticks, harm_ticks;
    int hurt;               /* flash, ticks */
    struct cr_slot inv[INV_SLOTS];
    int sel;
};

/* What the crosshair is on. */
struct cr_pick
{
    bool hit;
    int x, y, z;            /* the block */
    int nx, ny, nz;         /* the empty cell in front of the face */
    fix dist;
};

/* Moves a body by (dx, dz) and its own vertical speed over dt ticks,
 * falling unless 'fly'. Returns true if a wall stopped it sideways; sets
 * *landed to the distance fallen when it comes down. */
bool cr_body_move(struct cr_body *b, fix dx, fix dz, int dt, bool fly,
                  fix *landed);

/* Whether a body could stand here. */
bool cr_body_fits(const struct cr_body *b, fix x, fix y, fix z);

/* Touching any block with these flags. */
bool cr_body_touches(const struct cr_body *b, int flags);

void cr_pick_block(fix x, fix y, fix z, fix dx, fix dy, fix dz, fix reach,
                   struct cr_pick *p);

void cr_player_reset(struct cr_player *p);

/* Puts 'count' of an item in the inventory, hotbar first; returns what
 * did not fit. */
int cr_inv_add(struct cr_player *p, int id, int count);

/* How many of an item the inventory holds. */
int cr_inv_count(const struct cr_player *p, int id);

/* Removes up to 'count'; returns how many came out. */
int cr_inv_take(struct cr_player *p, int id, int count);

/* Wears the held tool; it breaks when worn out. */
void cr_inv_wear(struct cr_player *p);

#endif /* CRAFT_PLAYER_H */
