#ifndef WIKI_READ_H
#define WIKI_READ_H

#include <stddef.h>
#include "screens/wiki/wiki_pack.h"

/* The article reader and picture viewer. They draw on the bare LCD with
 * the theme switched off, in the Ask AI palette and fonts (ask_draw.h). */

/* Bytes the reader needs; wiki_read_setup carves them from mem. */
size_t wiki_read_mem(void);
void wiki_read_setup(void *mem);

/* Fonts the reader adds to ask_draw's; load before the memory is taken. */
void wiki_read_fonts(bool load);

/* Shows an article until the user leaves it. Returns 0, or -1 for USB. */
int wiki_read(const struct wiki_hit *hit);

/* Waits for a button press, handling system events; -1 for USB. */
long wiki_button(void);

/* Draws s in font, cut with an ellipsis to fit w pixels. */
void wiki_fit(int font, int x, int y, unsigned color, const char *s, int w);

#endif /* WIKI_READ_H */
