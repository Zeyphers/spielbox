/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * PodCraft: a block world to explore, mine and build in, played on the
 * click wheel.
 ****************************************************************************/

#ifndef CRAFT_H
#define CRAFT_H

/* Runs the game until the player leaves it. Takes several megabytes from
 * the audio buffer for as long as it runs; the music plays on. Returns a
 * root menu code. */
int podcraft_screen(void);

#endif /* CRAFT_H */
