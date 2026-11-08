/***************************************************************************
 * Ask AI: a question, picked from suggestions or typed on the wheel
 * keyboard, answered by the PFor model running on the player.
 *
 * The model (/.rockbox/ai/pfor-180m.llmcraft, 42 MB) and its tokenizer
 * (pfor-tokenizer.bin) are read into one buflib allocation of about 31 MB,
 * except the per-token embedding table, which stays on disk and costs one
 * 423-byte read per token. Playback is stopped to make the room.
 *
 * Parts: loading, the prompt picker, the answer screen, the flow.
 ***************************************************************************/
#include <string.h>
#include <stdio.h>
#include "string-extra.h"
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "lcd.h"
#include "font.h"
#include "button.h"
#include "backlight.h"
#include "file.h"
#include "core_alloc.h"
#include "audio.h"
#include "rbpaths.h"
#include "settings/settings.h"
#include "system/activity.h"
#include "system/shutdown.h"
#include "draw/viewport.h"
#include "draw/screen_access.h"
#include "draw/round_rect.h"
#include "audio/sound_feedback.h"
#include "widgets/splash.h"
#include "root_menu.h"
#include "screens/ask/ask.h"
#include "screens/ask/ask_draw.h"
#include "screens/ask/ask_keys.h"
#include "screens/ask/pfor.h"
#ifdef SIMULATOR
#include <stdlib.h>
#include "games/games_menu.h"
#endif

#define AI_DIR      ROCKBOX_DIR "/ai"
#define MODEL_FILE  AI_DIR "/pfor-180m.llmcraft"
#define TOK_FILE    AI_DIR "/pfor-tokenizer.bin"
#define MAX_ANSWER  256     /* tokens */

static struct pfor model;
static int model_fd = -1;
static int mem_handle;
static char question[ASK_KEYS_MAX + 1];
static char answer[2048];
static int answer_len;
static uint32_t tokens[PFOR_CONTEXT];
static uint16_t pieces[512];

/* ---- loading ---- */

static int fd_read(void *ctx, uint32_t offset, void *dst, uint32_t bytes)
{
    int fd = *(int *)ctx;
    return lseek(fd, offset, SEEK_SET) != (off_t)offset ||
           read(fd, dst, bytes) != (ssize_t)bytes;
}

static bool load(void)
{
    size_t need, tok_bytes;
    uint8_t *mem;
    int tok_fd, rc;

    model_fd = open(MODEL_FILE, O_RDONLY);
    tok_fd = open(TOK_FILE, O_RDONLY);
    if (model_fd < 0 || tok_fd < 0)
    {
        splash(HZ * 3, "Put pfor-180m.llmcraft and pfor-tokenizer.bin in "
                       AI_DIR);
        goto fail;
    }
    need = pfor_mem_needed(fd_read, &model_fd);
    tok_bytes = ffilesize(tok_fd);
    if (!need)
    {
        splash(HZ * 3, "The model file is not a PFor model");
        goto fail;
    }

    audio_stop();
    if (core_allocatable() < need + tok_bytes + 512 * 1024 ||
        (mem_handle = core_alloc(need + tok_bytes + 8)) <= 0)
    {
        mem_handle = 0;
        splash(HZ * 3, "Not enough memory for the model");
        goto fail;
    }
    mem = core_get_data_pinned(mem_handle);
    mem = (uint8_t *)(((uintptr_t)mem + 3) & ~(uintptr_t)3);

    splash(0, "Loading model...");
    rc = pfor_open(&model, fd_read, &model_fd, mem, need);
    if (rc == 0 && (read(tok_fd, mem + need, tok_bytes) != (ssize_t)tok_bytes
                    || pfor_tokenizer(&model, mem + need, tok_bytes)))
        rc = -10;
    if (rc)
    {
        splashf(HZ * 3, "The model could not be loaded (%d)", rc);
        goto fail;
    }
    close(tok_fd);
    return true;

fail:
    if (tok_fd >= 0)
        close(tok_fd);
    return false;
}

static void unload(void)
{
    if (mem_handle > 0)
    {
        core_put_data_pinned(core_get_data(mem_handle));
        core_free(mem_handle);
    }
    mem_handle = 0;
    if (model_fd >= 0)
        close(model_fd);
    model_fd = -1;
}

/* ---- the prompt picker ---- */

static const char *const suggestions[] = {
    "Type your own question...",
    "What is the capital of France?",
    "Why is the sky blue?",
    "Tell me a fun fact about space.",
    "Write a short poem about music.",
    "Tell me a short story about a cat.",
    "How do I make a cup of tea?",
    "Give me three tips for sleeping better.",
    "What is a black hole?",
    "Explain how a rainbow forms.",
};
#define SUGGESTIONS ((int)(sizeof(suggestions) / sizeof(*suggestions)))

/* One row per suggestion, the chosen one on an accent bar; the list scrolls
 * to keep it in view. */
static void draw_picker(int sel)
{
    struct screen *s = &screens[SCREEN_MAIN];
    int lh = ask_font_height(ask_font_body), row_h = lh + 14;
    int top, bottom, rows, first, i, y;

    lcd_set_background(ASK_BG);
    lcd_clear_display();
    top = ask_header("Ask AI", "") + 6;
    bottom = ask_footer("Select ask   Wheel choose   Menu back") - 4;
    rows = (bottom - top) / row_h;
    first = sel < rows ? 0 : sel - rows + 1;

    for (i = first, y = top; i < SUGGESTIONS && y + row_h <= bottom;
         i++, y += row_h)
    {
        const char *t = suggestions[i];
        unsigned color = i == 0 ? ASK_ACCENT : ASK_TEXT;
        if (i == sel)
        {
            lcd_set_foreground(i == 0 ? ASK_ACCENT : ASK_PANEL);
            fill_round_rect(s, ASK_MARGIN, y, LCD_WIDTH - 2 * ASK_MARGIN,
                            row_h - 4, 8);
            color = ASK_TEXT;
        }
        ask_text(ask_font_body, 2 * ASK_MARGIN, y + 5, color, t, strlen(t));
    }

    if (SUGGESTIONS > rows)
    {
        int h = (bottom - top) * rows / SUGGESTIONS;
        lcd_set_foreground(ASK_FAINT);
        lcd_fillrect(LCD_WIDTH - 3, top + (bottom - top - h) * first /
                     (SUGGESTIONS - rows), 2, h);
    }
    lcd_update();
}

/* Returns the chosen row, -1 to leave, or -2 for USB. */
static int pick(int sel)
{
#ifdef SIMULATOR
    if (getenv("ROCKBOX_ASK"))
    {
        draw_picker(2);
        test_save_screen("ask_1_picker.bmp");
        return 0;
    }
#endif
    while (1)
    {
        long b;

        draw_picker(sel);
        b = button_get_w_tmo(HZ * 30);   /* redraws the battery now and then */
        if (b == BUTTON_NONE || (b & BUTTON_REL))
            continue;
        if (IS_SYSEVENT(b))
        {
            if (default_event_handler(b) == SYS_USB_CONNECTED)
                return -2;
            continue;
        }
        keyclick_click(true, b);
        switch (b & ~BUTTON_REPEAT)
        {
            case BUTTON_SCROLL_FWD:
                sel = (sel + 1) % SUGGESTIONS;
                break;
            case BUTTON_SCROLL_BACK:
                sel = (sel + SUGGESTIONS - 1) % SUGGESTIONS;
                break;
            case BUTTON_SELECT:
            case BUTTON_PLAY:
                return sel;
            case BUTTON_MENU:
                return -1;
        }
    }
}

/* ---- the answer screen ---- */

enum phase { READING, WRITING, STOPPING, DONE, STOPPED };

static enum phase phase;
static int read_done, read_total, words;
static long write_start;
static int scroll = -1;         /* pixels from the top, or -1 to follow */
static int scroll_max;
static bool usb_seen;

static int count_words(void)
{
    int n = 0, i;
    for (i = 0; i < answer_len; i++)
        if (answer[i] != ' ' && answer[i] != '\n' &&
            (i == 0 || answer[i - 1] == ' ' || answer[i - 1] == '\n'))
            n++;
    return n;
}

static void draw_answer(void)
{
    static short starts[ASK_MAX_LINES], lens[ASK_MAX_LINES];
    struct screen *s = &screens[SCREEN_MAIN];
    struct viewport vp;
    int lh = ask_font_height(ask_font_body);
    int top, bottom, qn, an, bubble_h, total, off, y, i;
    char status[40];
    const char *hints;

    switch (phase)
    {
        case READING:
            snprintf(status, sizeof(status), "Thinking...");
            hints = "Menu stop";
            break;
        case WRITING:
        {
            long t = current_tick - write_start;
            int tenths = t > 0 ? words * HZ * 10 / t : 0;
            snprintf(status, sizeof(status), "%d words  %d.%d/s", words,
                     tenths / 10, tenths % 10);
            hints = "Menu stop   Wheel scroll";
            break;
        }
        case STOPPING:
            snprintf(status, sizeof(status), "Stopping...");
            hints = "Finishing the current word";
            break;
        default:
            snprintf(status, sizeof(status), "%s%d words",
                     phase == STOPPED ? "Stopped  " : "", words);
            hints = "Select new question   Wheel scroll   Menu back";
            break;
    }

    lcd_set_background(ASK_BG);
    lcd_clear_display();
    top = ask_header("Ask AI", status);
    if (phase == READING && read_total)
    {
        lcd_set_foreground(ASK_ACCENT);
        lcd_fillrect(0, top, LCD_WIDTH * read_done / read_total, 3);
    }
    bottom = ask_footer(hints);
    top += 8;

    viewport_set_defaults(&vp, SCREEN_MAIN);    /* theme is off: full screen */
    vp.y = top;
    vp.height = bottom - 4 - top;
    lcd_set_viewport(&vp);

    qn = ask_wrap(ask_font_body, question,
                  LCD_WIDTH - 2 * ASK_MARGIN - 20, starts, lens, 8);
    bubble_h = qn * lh + 12;
    an = answer_len ? ask_wrap(ask_font_body, answer,
                               LCD_WIDTH - 2 * ASK_MARGIN - 6,
                               starts + qn, lens + qn, ASK_MAX_LINES - qn)
                    : 0;
    total = bubble_h + 12 + (an ? an : 1) * lh;
    scroll_max = MAX(0, total - vp.height);
    off = scroll < 0 ? scroll_max : MIN(scroll, scroll_max);

    /* the question, in an accent bubble */
    y = -off;
    lcd_set_foreground(ASK_ACCENT);
    fill_round_rect(s, ASK_MARGIN, y, LCD_WIDTH - 2 * ASK_MARGIN, bubble_h,
                    10);
    for (i = 0; i < qn; i++)
        ask_text(ask_font_body, ASK_MARGIN + 10, y + 6 + i * lh, ASK_TEXT,
                 question + starts[i], lens[i]);

    /* the answer */
    y += bubble_h + 12;
    if (!an)
        ask_text(ask_font_body, ASK_MARGIN + 2, y, ASK_DIM,
                 phase == READING ? "Reading your question..." : "",
                 phase == READING ? 23 : 0);
    for (i = 0; i < an; i++, y += lh)
        if (y + lh > 0 && y < vp.height)
            ask_text(ask_font_body, ASK_MARGIN + 2, y, ASK_TEXT,
                     answer + starts[qn + i], lens[qn + i]);
    lcd_set_viewport(NULL);

    /* scroll position */
    if (scroll_max)
    {
        int h = vp.height * vp.height / total;
        lcd_set_foreground(ASK_FAINT);
        lcd_fillrect(LCD_WIDTH - 3, top + (vp.height - h) * off / scroll_max,
                     2, h);
    }
    lcd_update();
}

/* Moves the view by one line per wheel step; following the end again once
 * scrolled back down to it. */
static void scroll_by(int lines)
{
    int lh = ask_font_height(ask_font_body);
    int at = scroll < 0 ? scroll_max : scroll;
    at += lines * lh;
    if (at >= scroll_max)
        scroll = -1;
    else
        scroll = MAX(0, at);
}

/* The model calls this after every layer, about twelve times a word, so the
 * wheel and MENU answer quickly. Returns nonzero to stop the model. */
static int poll_input(void *ctx)
{
    long b;
    bool redraw = false;

    (void)ctx;
    while ((b = button_get(false)) != BUTTON_NONE)
    {
        if (IS_SYSEVENT(b))
        {
            if (default_event_handler(b) == SYS_USB_CONNECTED)
                usb_seen = true;
        }
        else if (b == BUTTON_MENU)
        {
            phase = STOPPING;
            redraw = true;
        }
        else if ((b & ~BUTTON_REPEAT) == BUTTON_SCROLL_FWD)
        {
            scroll_by(1);
            redraw = true;
        }
        else if ((b & ~BUTTON_REPEAT) == BUTTON_SCROLL_BACK)
        {
            scroll_by(-1);
            redraw = true;
        }
    }
    if (redraw)
        draw_answer();
    return usb_seen || phase == STOPPING;
}

/* Appends a token's bytes, holding back a UTF-8 character until it is
 * complete: a token can end part-way through one, and a stray byte draws
 * as a replacement glyph. */
static void append_utf8(const uint8_t *p, int len)
{
    static uint8_t pending[4];
    static int have, want;
    int i;

    if (answer_len == 0)
        have = want = 0;
    for (i = 0; i < len; i++)
    {
        uint8_t c = p[i];
        if (c < 0x80)
        {
            answer[answer_len++] = c;
            have = want = 0;
        }
        else if (c >= 0xc2 && c <= 0xf4)
        {
            pending[0] = c;
            have = 1;
            want = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : 2;
        }
        else if (c < 0xc0 && have && have < want)
        {
            pending[have++] = c;
            if (have == want)
            {
                memcpy(answer + answer_len, pending, have);
                answer_len += have;
                have = want = 0;
            }
        }
        else
            have = want = 0;
    }
    answer[answer_len] = '\0';
}

/* One model step: 0 to go on, 1 when stopped, -1 for USB, 2 on error. */
static int step(uint32_t token, int score, uint32_t *next)
{
    int rc = pfor_step(&model, token, score, next);
    if (usb_seen)
        return -1;
    if (rc == PFOR_STOPPED)
        return 1;
    return rc ? 2 : 0;
}

/* Answers the current question. Returns -1 if USB was plugged in. */
static int answer_question(void)
{
    static char prompt[sizeof(question) + 64];
    uint32_t next = 0;
    int n, i, stop = 0, len;

    snprintf(prompt, sizeof(prompt),
             "<|im_start|>user\n%s<|im_end|>\n<|im_start|>assistant\n",
             question);
    n = pfor_encode(&model, prompt, strlen(prompt), tokens, PFOR_CONTEXT,
                    pieces);
    answer[0] = '\0';
    answer_len = words = 0;
    scroll = -1;
    phase = READING;
    read_done = 0;
    read_total = n;
    if (n <= 0)
    {
        strlcpy(answer, "Only plain English letters can be read.",
                sizeof(answer));
        answer_len = strlen(answer);
        phase = STOPPED;
        return 0;
    }

    pfor_reset(&model);
    model.rng = current_tick | 1;
    model.poll = poll_input;
    usb_seen = false;
    cpu_boost(true);
    /* the screen stays lit while the model works */
    backlight_set_timeout(0);
    backlight_set_timeout_plugged(0);
    for (i = 0; i < n && !stop; i++)
    {
        read_done = i;
        draw_answer();
        stop = step(tokens[i], i == n - 1, &next);
    }
    if (!stop)
        phase = WRITING;
    write_start = current_tick;
    for (i = 0; i < MAX_ANSWER && !stop && next != PFOR_EOS &&
         next != PFOR_IM_END; i++)
    {
        const uint8_t *piece = pfor_piece(&model, next, &len);
        if (answer_len + len >= (int)sizeof(answer) - 16)
            break;
        append_utf8(piece, len);
        words = count_words();
        draw_answer();
#ifdef SIMULATOR
        if (getenv("ROCKBOX_ASK") && i == 12)
            test_save_screen("ask_3_writing.bmp");
#endif
        stop = step(next, 1, &next);
    }
    backlight_set_timeout(global_settings.backlight_timeout);
    backlight_set_timeout_plugged(global_settings.backlight_timeout_plugged);
    cpu_boost(false);
    phase = stop ? STOPPED : DONE;
    if (stop == 2)
        strlcat(answer, " [error]", sizeof(answer));
    answer_len = strlen(answer);
    return stop < 0 ? -1 : 0;
}

/* Shows the finished answer. Returns 0 for a new question, -1 for USB. */
static int review(void)
{
    while (1)
    {
        long b;
        draw_answer();
        b = button_get(true);
        if (IS_SYSEVENT(b))
        {
            if (default_event_handler(b) == SYS_USB_CONNECTED)
                return -1;
        }
        else if ((b & ~BUTTON_REPEAT) == BUTTON_SCROLL_FWD)
            scroll_by(1);
        else if ((b & ~BUTTON_REPEAT) == BUTTON_SCROLL_BACK)
            scroll_by(-1);
        else if (b == BUTTON_SELECT || b == BUTTON_MENU)
        {
            keyclick_click(true, b);
            return 0;
        }
    }
}

/* ---- the flow ---- */

static void custom_screen(bool on)
{
    static struct viewport vp;
    if (on)
    {
        viewportmanager_theme_enable(SCREEN_MAIN, false, &vp);
        lcd_set_backdrop(NULL);
    }
    else
    {
        lcd_set_drawmode(DRMODE_SOLID);
        lcd_setfont(FONT_UI);
        lcd_set_foreground(global_settings.fg_color);
        lcd_set_background(global_settings.bg_color);
        viewportmanager_theme_undo(SCREEN_MAIN, true);
    }
}

int ask_screen(void)
{
    bool usb = false;
    int row = 1;

    ask_fonts_load();       /* before the model takes the free memory */
    if (!load())
    {
        unload();
        ask_fonts_unload();
        return GO_TO_PREVIOUS;
    }
    push_current_activity(ACTIVITY_PLUGIN);
    custom_screen(true);

    while (!usb)
    {
        row = pick(row);
        if (row == -2)
            usb = true;
        if (row < 0)
            break;

        if (row == 0)
        {
            int rc;
#ifdef SIMULATOR
            if (getenv("ROCKBOX_ASK"))
            {
                strlcpy(question, "Why is the sk", sizeof(question));
                ask_keys_draw(question, strlen(question));
                test_save_screen("ask_2_keys.bmp");
                strlcpy(question, getenv("ROCKBOX_ASK"), sizeof(question));
                rc = 0;
            }
            else
#endif
            {
                question[0] = '\0';
                rc = ask_keys(question, sizeof(question));
            }
            if (rc == -2)
                usb = true;
            if (rc < 0)
                continue;
        }
        else
            strlcpy(question, suggestions[row], sizeof(question));

        if (answer_question() < 0)
            usb = true;
#ifdef SIMULATOR
        else if (getenv("ROCKBOX_ASK"))
        {
            draw_answer();
            test_save_screen("ask_4_done.bmp");
            phase = STOPPING;
            draw_answer();
            test_save_screen("ask_5_stopping.bmp");
            exit(0);
        }
#endif
        else if (review() < 0)
            usb = true;
    }

    custom_screen(false);
    pop_current_activity();
    unload();
    ask_fonts_unload();
    return usb ? GO_TO_ROOT : GO_TO_PREVIOUS;
}
