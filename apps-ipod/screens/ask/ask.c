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
#include "input/action.h"
#include "widgets/list.h"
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

static int picked;

static const char *pick_name(int item, void *data, char *buf, size_t len)
{
    (void)data;
    (void)buf;
    (void)len;
    return suggestions[item];
}

static int pick_action(int action, struct gui_synclist *lists)
{
#ifdef SIMULATOR
    if (getenv("ROCKBOX_ASK") && action == ACTION_NONE)
    {
        test_save_screen("ask_1_picker.bmp");
        picked = 0;
        return ACTION_STD_CANCEL;
    }
#endif
    if (action == ACTION_STD_OK)
    {
        picked = gui_synclist_get_sel_pos(lists);
        return ACTION_STD_CANCEL;
    }
    return action;
}

/* Returns the chosen row, -1 to leave, or -2 for USB or MENU. */
static int pick(int last)
{
    struct simplelist_info info;

    simplelist_info_init(&info, "Ask AI", SUGGESTIONS, NULL);
    info.get_name = pick_name;
    info.action_callback = pick_action;
    info.selection = last;
    info.speak_onshow = false;
#ifdef SIMULATOR
    if (getenv("ROCKBOX_ASK"))
        info.timeout = HZ / 2;
#endif
    picked = -1;
    if (simplelist_show_list(&info))
        return -2;
    return picked;
}

/* ---- the answer screen ---- */

enum phase { READING, WRITING, DONE, STOPPED };

static enum phase phase;
static int read_done, read_total, words;
static long write_start;
static int scroll = -1;         /* pixels from the top, or -1 to follow */
static int scroll_max;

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

/* Handles waiting input while the model runs. Returns 1 to stop, -1 for
 * USB, 0 to carry on. */
static int poll_input(void)
{
    long b;
    while ((b = button_get(false)) != BUTTON_NONE)
    {
        if (IS_SYSEVENT(b))
        {
            if (default_event_handler(b) == SYS_USB_CONNECTED)
                return -1;
        }
        else if (b == BUTTON_MENU)
            return 1;
        else if ((b & ~BUTTON_REPEAT) == BUTTON_SCROLL_FWD)
            scroll_by(1);
        else if ((b & ~BUTTON_REPEAT) == BUTTON_SCROLL_BACK)
            scroll_by(-1);
    }
    return 0;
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
    cpu_boost(true);
    for (i = 0; i < n && !stop; i++)
    {
        read_done = i;
        draw_answer();
        if (pfor_step(&model, tokens[i], i == n - 1, &next))
            stop = 2;
        else
            stop = poll_input();
    }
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
        if (pfor_step(&model, next, 1, &next))
            stop = 2;
        else
            stop = poll_input();
    }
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
            return 0;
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

    while (!usb)
    {
        row = pick(row);
        if (row == -2)
            usb = true;
        if (row < 0)
            break;

        custom_screen(true);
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
            {
                custom_screen(false);
                continue;
            }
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
            exit(0);
        }
#endif
        else if (review() < 0)
            usb = true;
        custom_screen(false);
    }

    pop_current_activity();
    unload();
    ask_fonts_unload();
    return usb ? GO_TO_ROOT : GO_TO_PREVIOUS;
}
