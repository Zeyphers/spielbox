#include "games/rockbox/rbport.h"
#include "rockbox_games.h"

#define GAME(fn, name) \
    enum plugin_status fn##_plugin_start(const void *parameter); \
    int fn##_screen(void) { return rbport_run(fn##_plugin_start, name, NULL); }

GAME(game2048, "2048")
GAME(brickmania, "brickmania")
GAME(chessbox, "chessbox")
GAME(jewels, "jewels")
GAME(minesweeper, "minesweeper")
GAME(rockblox, "rockblox")
GAME(solitaire, "solitaire")
GAME(spacerocks, "spacerocks")
GAME(sudoku, "sudoku")
GAME(superdom, "superdom")
