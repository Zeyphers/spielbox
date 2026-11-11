#ifndef ASK_KEYS_H
#define ASK_KEYS_H

#include <stdbool.h>

#define ASK_KEYS_MAX 150

/* Edits buf in place with the wheel keyboard. Returns 0 when the user asks,
 * -1 on cancel, -2 if USB was plugged in. */
int ask_keys(char *buf, int size);

/* Draws the keyboard for buf without waiting for input. */
void ask_keys_draw(const char *buf, int len);

/* The reel on its own, for screens that lay out their own text: */
enum { ASK_REEL_EDITED = 1, ASK_REEL_DONE, ASK_REEL_CANCEL };

int ask_reel_height(void);
/* Draws the reel with its top at y; upper capitalises the letters. */
void ask_reel_draw(int y, bool upper);
/* Whether the next letter added to buf is a capital. */
bool ask_reel_upper(const char *buf, int len);
/* Applies button b to buf (len bytes, size the capacity): turns the reel,
 * adds, spaces or deletes. Returns ASK_REEL_EDITED when buf changed,
 * ASK_REEL_DONE for PLAY, ASK_REEL_CANCEL for MENU, else 0. */
int ask_reel_key(long b, char *buf, int *len, int size);

#endif /* ASK_KEYS_H */
