/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * PS1 Games: the disc images in /PS1, and the games among them that this
 * build can run.
 ****************************************************************************/

#ifndef PS1_H
#define PS1_H

#include "games/ps1/ps1_disc.h"

#define PS1_DIR     "/PS1"

/* Lists the discs until the player leaves. Returns a root menu code. */
int ps1_screen(void);

/* The discs found by ps1_scan(), for a menu listing them beside other games.
 * ps1_game_launch() plays one and returns a root menu code. */
void ps1_scan(void);
int ps1_game_count(void);
const char *ps1_game_name(int item, char *buf, size_t len);
bool ps1_game_cover(int item, char *path, size_t len);
int ps1_game_launch(int item);

/* A game's engine: plays from the open disc until the player quits, and
 * returns a root menu code. Each is NULL here, in a weak definition, and
 * set by its engine's source where that is part of the build (a simulator).
 * Where it is NULL, the engine is loaded from /.rockbox/ps1/ at launch. */
extern int (*ps1_silent_hill)(struct ps1_disc *disc);
extern int (*ps1_gran_turismo_2)(struct ps1_disc *disc);

#endif /* PS1_H */
