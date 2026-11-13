/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * The state the game's parts share: the player, the mode, the settings,
 * and what is on screen.
 ****************************************************************************/

#ifndef CRAFT_GAME_H
#define CRAFT_GAME_H

#include <stdint.h>
#include <stdbool.h>
#include "rbpaths.h"
#include "games/craft/craft_player.h"
#include "games/craft/craft_render.h"
#include "games/craft/craft_tex.h"

#define CRAFT_DIR       ROCKBOX_DIR "/podcraft"
#define CRAFT_WORLD     CRAFT_DIR "/world.pcw"
#define CRAFT_SETTINGS  CRAFT_DIR "/settings.bin"

struct cr_settings
{
    uint8_t version;
    uint8_t detail;         /* 0 high, 1 medium, 2 low */
    uint8_t distance;       /* index into cr_distances */
    uint8_t turn;           /* 1..5 */
    uint8_t invert;
    uint8_t autojump;
    uint8_t mobs;
    uint8_t fps;
    uint8_t seen_help;
};

/* What is saved beside the world. */
struct cr_saved
{
    uint32_t version;
    struct cr_player pl;
    uint8_t creative;
    int32_t fuel;
};

struct cr_game
{
    struct cr_player pl;
    bool creative;
    int fuel;

    /* Not saved. */
    bool tilt;              /* the wheel tilts the view, not turns it */
    bool autowalk;
    bool walking, strafe_l, strafe_r;
    struct cr_pick pick;
    int mob_target;
    fix mob_dist;
    int mine_idx, mine_ms, mine_need;
    int attack_ticks;
    int bob;                /* walking phase, for the held item */
    char toast[48];
    long toast_until;
    int fps;
    long autosave_tick;
    uint32_t rs;
};

extern struct cr_game cg;
extern struct cr_settings crs;
extern struct cr_art *cart;
extern const int cr_distances[4];

/* craft.c: saving now, and saving because USB or power-off is about to
 * take the disk away (a default_event_handler_ex() callback). */
bool craft_save(void);
void craft_emergency_save(void *unused);

/* Screen-space helpers, craft_hud.c. */
void hud_draw(const struct cr_view *v);
void hud_toast(const char *msg);
void hud_icon(int x, int y, int id, int scale);
void hud_fill(int x, int y, int w, int h, uint16_t c, int alpha);
void hud_text(int x, int y, const char *s, uint16_t c);
void hud_text_center(int y, const char *s, uint16_t c);
void hud_big_text(int x, int y, const char *s, uint16_t c, int scale);

/* Menus, craft_ui.c. Each returns false if USB took the player away. */
enum cr_pause_result
{
    PAUSE_RESUME = 0,
    PAUSE_QUIT,             /* saved, leave */
    PAUSE_QUIT_NOSAVE,
    PAUSE_NEW_WORLD,
    PAUSE_USB,
};

void ui_backdrop_take(uint16_t *store);
int ui_pause(void);
bool ui_inventory(void);
bool ui_crafting(bool furnace_only);
bool ui_settings(void);
bool ui_help(void);
bool ui_death(void);

/* The title screen: 0 continue, 1 new small, 2 new large, -1 leave,
 * -2 USB. */
int ui_title(bool can_continue, bool large_ok);

/* Which new world: 7 or 8 bits, 0 for back, -1 for USB. */
int ui_new_world(bool large_ok);

void ui_progress(const char *what, int pct);

#endif /* CRAFT_GAME_H */
