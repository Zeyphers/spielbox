/* Parashoot: the iPod's Parachute, for the Games menu. */
#ifndef PARASHOOT_H
#define PARASHOOT_H

/* Plays a game until the player leaves. Returns a root menu code. */
int parashoot_screen(void);

/* The carousel cover, drawn from the game's own palette. */
bool parashoot_cover_draw(int x, int y, int size);

#endif
