/* Menu and Select held together for a second leaves any game: a tick task
 * watches for the hold while a game runs, and each game's own input code
 * asks game_quit_requested() and leaves its usual clean way. The iPod's
 * own reset is the same chord held several seconds longer. */
#ifndef GAME_QUIT_H
#define GAME_QUIT_H

#include <stdbool.h>

/* Around a game's launch, by the Games menu. disarm waits for the chord to
 * be let go, so the menu does not take it as Menu and Select. */
void game_quit_arm(void);
void game_quit_disarm(void);

bool game_quit_requested(void);

/* As if the chord had been held: the device tests' "quit" step. */
void game_quit_force(void);

/* For a game that sits in the firmware's own menus (the Rockbox ports):
 * once the chord is held, Menu is pressed for it every half second until
 * it reads the buttons itself. */
void game_quit_nudge_menus(void);

#endif
