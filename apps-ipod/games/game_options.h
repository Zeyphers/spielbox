/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Per-game options: settings that sit outside a game (an FPS counter, a
 * debug log), set from the game's menu in Games and read by the game.
 ****************************************************************************/

#ifndef _GAME_OPTIONS_H_
#define _GAME_OPTIONS_H_

#include <stdbool.h>

/* A game's option, as saved; dflt when it has never been set. */
bool game_option_get(const char *game, const char *key, bool dflt);
void game_option_set(const char *game, const char *key, bool on);

/* Called by Games just before a game starts, so the game can ask for its
 * own options without knowing the id Games files it under. */
void game_options_begin(const char *game);
bool game_option(const char *key, bool dflt);

#endif /* _GAME_OPTIONS_H_ */
