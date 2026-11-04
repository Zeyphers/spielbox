/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Games menu: every game in one list, under a bold heading for each console
 * (PlayStation 1, Nintendo 64, Native), with the selected game's cover.
 ****************************************************************************/

#ifndef GAMES_MENU_H
#define GAMES_MENU_H

/* Lists every game until the player leaves. Returns a root menu code. */
int games_screen(void);

#ifdef SIMULATOR
void test_save_screen(const char *filename);
#endif

#endif /* GAMES_MENU_H */
