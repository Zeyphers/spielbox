/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Pigs, zombies and creepers: where they come from, what they want, and
 * what happens when the player hits them.
 *
 * Mobs are not saved. Pigs graze within sight of the player; at night and
 * in the dark, monsters come.
 ****************************************************************************/

#ifndef CRAFT_MOB_H
#define CRAFT_MOB_H

#include <stdbool.h>
#include "games/craft/craft_player.h"
#include "games/craft/craft_render.h"

#define MAX_MOBS 12

enum cr_mob_kind
{
    MOB_NONE = 0,
    MOB_PIG,
    MOB_ZOMBIE,
    MOB_CREEPER,
};

struct cr_mob
{
    int kind;
    struct cr_body body;
    int yaw;
    int health;
    int think;              /* ticks until the next decision */
    int hurt;               /* ticks of red flash */
    int fuse;               /* creeper: ticks lit, 0 if not */
    int cooldown;           /* ticks until it may attack again */
    bool walking, fleeing;
};

/* What a mob's turn did to the player, for the caller to apply. */
struct cr_mob_events
{
    int damage;             /* half hearts dealt to the player */
    bool boom;              /* a creeper went off */
    fix boom_x, boom_y, boom_z;
};

void cr_mobs_clear(void);

/* Spawning, thinking and moving, for dt ticks. 'hostile' is false in
 * peaceful play. */
void cr_mobs_update(const struct cr_player *pl, int dt, bool spawn,
                    bool hostile, uint32_t *rs, struct cr_mob_events *ev);

/* The mob the ray from the eye hits first within 'reach', or -1. */
int cr_mob_pick(fix x, fix y, fix z, fix dx, fix dy, fix dz, fix reach,
                fix *dist);

/* Hits mob i for 'damage' half hearts, knocked away from (x, z). Returns
 * the item it dropped if it died, else 0, with the count in *count. */
int cr_mob_hit(int i, int damage, fix x, fix z, uint32_t *rs, int *count);

/* An explosion's push and harm to every mob near it. */
void cr_mobs_blast(fix x, fix y, fix z, fix radius);

/* The mobs as sprites for the renderer; returns how many. */
int cr_mob_sprites(struct cr_sprite *out, int max);

#endif /* CRAFT_MOB_H */
