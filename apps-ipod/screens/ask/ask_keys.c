/***************************************************************************
 * Ask AI keyboard: a reel of characters turned by the wheel, the current one
 * large in the middle and three either side so the next ones are in view.
 *
 *   wheel   move along the reel      SELECT  add the character
 *   >>      space                    <<      delete (repeats when held)
 *   PLAY    done                     MENU    cancel
 *
 * The first letter, and the first after ". ", "? " or "! ", is capitalised.
 ***************************************************************************/
#include <string.h>
#include <stdio.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "lcd.h"
#include "button.h"
#include "system/shutdown.h"
#include "audio/sound_feedback.h"
#include "draw/screen_access.h"
#include "draw/round_rect.h"
#include "screens/ask/ask_draw.h"
#include "screens/ask/ask_keys.h"

static const char reel[] = "abcdefghijklmnopqrstuvwxyz?.,'!-0123456789";
#define REEL_LEN ((int)sizeof(reel) - 1)
static int pos;

static bool capital_next(const char *buf, int len)
{
    if (len == 0)
        return true;
    return len >= 2 && buf[len - 1] == ' ' &&
           (buf[len - 2] == '.' || buf[len - 2] == '?' || buf[len - 2] == '!');
}

static char reel_char(int i, bool upper)
{
    char c = reel[((i % REEL_LEN) + REEL_LEN) % REEL_LEN];
    return (upper && c >= 'a' && c <= 'z') ? c - 32 : c;
}

int ask_reel_height(void)
{
    return ask_font_height(ask_font_big) + 14;
}

void ask_reel_draw(int cy, bool upper)
{
    struct screen *s = &screens[SCREEN_MAIN];
    int bh = ask_reel_height(), bw = 44, mid = cy + bh / 2, d;
    static const int gap[4] = { 0, 50, 94, 134 };
    static const unsigned shade[4] = { ASK_TEXT, ASK_TEXT, ASK_DIM,
                                       ASK_FAINT };

    lcd_set_foreground(ASK_ACCENT);
    fill_round_rect(s, LCD_WIDTH / 2 - bw / 2, cy, bw, bh, 10);
    for (d = -3; d <= 3; d++)
    {
        int font = d == 0 ? ask_font_big : ask_font_body;
        char c = reel_char(pos + d, upper);
        int w = ask_text_width(font, &c, 1);
        int x = LCD_WIDTH / 2 + (d < 0 ? -gap[-d] : gap[d]) - w / 2;
        ask_text(font, x, mid - ask_font_height(font) / 2,
                 shade[d < 0 ? -d : d], &c, 1);
    }
}

bool ask_reel_upper(const char *buf, int len)
{
    return capital_next(buf, len);
}

int ask_reel_key(long b, char *buf, int *len, int size)
{
    switch (b & ~BUTTON_REPEAT)
    {
        case BUTTON_SCROLL_FWD:
            pos = (pos + 1) % REEL_LEN;
            break;
        case BUTTON_SCROLL_BACK:
            pos = (pos + REEL_LEN - 1) % REEL_LEN;
            break;
        case BUTTON_SELECT:
            if (!(b & BUTTON_REPEAT) && *len < size - 1)
            {
                buf[*len] = reel_char(pos, capital_next(buf, *len));
                buf[++*len] = '\0';
                return ASK_REEL_EDITED;
            }
            break;
        case BUTTON_RIGHT:
            if (*len && buf[*len - 1] != ' ' && *len < size - 1)
            {
                buf[(*len)++] = ' ';
                buf[*len] = '\0';
                return ASK_REEL_EDITED;
            }
            break;
        case BUTTON_LEFT:
            if (*len)
            {
                buf[--*len] = '\0';
                return ASK_REEL_EDITED;
            }
            break;
        case BUTTON_PLAY:
            return ASK_REEL_DONE;
        case BUTTON_MENU:
            return ASK_REEL_CANCEL;
    }
    return 0;
}

void ask_keys_draw(const char *buf, int len)
{
    static short starts[ASK_MAX_LINES], lens[ASK_MAX_LINES];
    struct screen *s = &screens[SCREEN_MAIN];
    bool upper = capital_next(buf, len);
    int lh = ask_font_height(ask_font_body);
    int top, box_h, n, first, i, y, cx;
    char status[16];

    lcd_set_background(ASK_BG);
    lcd_clear_display();
    snprintf(status, sizeof(status), "%d left", ASK_KEYS_MAX - len);
    top = ask_header("Ask anything", status) + 8;

    /* the question so far, newest three lines, with a cursor after it */
    box_h = 3 * lh + 12;
    lcd_set_foreground(ASK_PANEL);
    fill_round_rect(s, ASK_MARGIN, top, LCD_WIDTH - 2 * ASK_MARGIN, box_h, 8);
    n = ask_wrap(ask_font_body, buf, LCD_WIDTH - 4 * ASK_MARGIN - 4, starts,
                 lens, ASK_MAX_LINES);
    first = n > 3 ? n - 3 : 0;
    y = top + 6;
    if (len == 0)
        ask_text(ask_font_body, 2 * ASK_MARGIN, y, ASK_FAINT,
                 "Turn the wheel to pick letters", 30);
    for (i = first; i < n; i++, y += lh)
        if (len)
            ask_text(ask_font_body, 2 * ASK_MARGIN, y, ASK_TEXT,
                     buf + starts[i], lens[i]);
    i = n - 1;
    cx = 2 * ASK_MARGIN + (len ? ask_text_width(ask_font_body, buf + starts[i],
                                                 lens[i]) + 1 : 0);
    if (len && buf[len - 1] == ' ')
        cx += ask_text_width(ask_font_body, " ", 1);
    lcd_set_foreground(ASK_ACCENT);
    lcd_fillrect(cx, top + 6 + (i - first) * lh + 2, 2, lh - 4);

    ask_reel_draw(top + box_h + 16, upper);

    ask_footer("Select add   >> space   << delete   Play ask   Menu back");
    lcd_update();
}

int ask_keys(char *buf, int size)
{
    int len = strlen(buf);

    if (size > ASK_KEYS_MAX + 1)
        size = ASK_KEYS_MAX + 1;
    while (1)
    {
        long b;

        ask_keys_draw(buf, len);
        b = button_get(true);
        if (IS_SYSEVENT(b))
        {
            if (default_event_handler(b) == SYS_USB_CONNECTED)
                return -2;
            continue;
        }
        if (b & BUTTON_REL)
            continue;
        keyclick_click(true, b);    /* follows the user's click settings */
        switch (ask_reel_key(b, buf, &len, size))
        {
            case ASK_REEL_DONE:
                while (len && buf[len - 1] == ' ')
                    buf[--len] = '\0';
                if (len)
                    return 0;
                break;
            case ASK_REEL_CANCEL:
                return -1;
        }
    }
}
