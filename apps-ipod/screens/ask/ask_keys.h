#ifndef ASK_KEYS_H
#define ASK_KEYS_H

#define ASK_KEYS_MAX 150

/* Edits buf in place with the wheel keyboard. Returns 0 when the user asks,
 * -1 on cancel, -2 if USB was plugged in. */
int ask_keys(char *buf, int size);

/* Draws the keyboard for buf without waiting for input. */
void ask_keys_draw(const char *buf, int len);

#endif /* ASK_KEYS_H */
