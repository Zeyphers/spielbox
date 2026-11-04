/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * N64 Games: the cartridge images in /N64, and the games among them that
 * this build can run.
 ****************************************************************************/

#ifndef N64_H
#define N64_H

#include "games/n64/n64_rom.h"
#include "games/n64/n64_api.h"

int n64_screen(void);

/* The ROMs found by n64_scan(), for a menu listing them beside other games.
 * n64_game_launch() plays one and returns a root menu code. */
void n64_scan(void);
int n64_game_count(void);
const char *n64_game_name(int item, char *buf, size_t len);
bool n64_game_cover(int item, char *path, size_t len);
int n64_game_launch(int item);

const struct n64_host_api *n64_get_host_api(void);
const char *n64_get_last_error(void);
void n64_clear_last_error(void);

#endif /* N64_H */
