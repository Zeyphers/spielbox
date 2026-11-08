/***************************************************************************
 * Ask AI drawing: palette, fonts and word wrap shared by the keyboard and
 * answer screens, which draw on the bare LCD with the theme switched off.
 ***************************************************************************/
#ifndef ASK_DRAW_H
#define ASK_DRAW_H

#include "lcd.h"

#define ASK_BG      LCD_RGBPACK(0x12, 0x14, 0x18)
#define ASK_PANEL   LCD_RGBPACK(0x22, 0x26, 0x2e)
#define ASK_TEXT    LCD_RGBPACK(0xec, 0xee, 0xf1)
#define ASK_DIM     LCD_RGBPACK(0x8a, 0x91, 0x9c)
#define ASK_FAINT   LCD_RGBPACK(0x4a, 0x50, 0x5a)
#define ASK_ACCENT  LCD_RGBPACK(0x3b, 0x82, 0xf6)

#define ASK_MARGIN  8
#define ASK_MAX_LINES 160

/* Fonts: body is the theme's UI font, big and small fall back to it. */
extern int ask_font_body, ask_font_big, ask_font_small;

void ask_fonts_load(void);
void ask_fonts_unload(void);

int ask_font_height(int font);
int ask_text_width(int font, const char *s, int len);

/* Splits text into lines no wider than w, breaking at spaces and newlines.
 * Fills starts/lens with up to max lines and returns the count. */
int ask_wrap(int font, const char *text, int w, short *starts, short *lens,
             int max);

/* Draws len bytes of s at x, y in font and colour. */
void ask_text(int font, int x, int y, unsigned color, const char *s, int len);

/* Title bar with a right-aligned status; returns the height it took. */
int ask_header(const char *title, const char *status);

/* One line of hints along the bottom; returns the y it starts at. */
int ask_footer(const char *hints);

#endif /* ASK_DRAW_H */
