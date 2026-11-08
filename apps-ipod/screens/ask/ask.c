/***************************************************************************
 * Ask AI: a question typed on the on-screen keyboard, answered by the PFor
 * model running on the player.
 *
 * The model (/.rockbox/ai/pfor-180m.llmcraft, 42 MB) and its tokenizer
 * (pfor-tokenizer.bin) are read into one buflib allocation of about 31 MB,
 * except the per-token embedding table, which stays on disk and costs one
 * 423-byte read per token. Playback is stopped to make the room.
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
#include "widgets/splash.h"
#include "widgets/keyboard.h"
#include "root_menu.h"
#include "screens/ask/ask.h"
#include "screens/ask/pfor.h"
#ifdef SIMULATOR
#include <stdlib.h>
#include "games/games_menu.h"
#endif

#define AI_DIR      ROCKBOX_DIR "/ai"
#define MODEL_FILE  AI_DIR "/pfor-180m.llmcraft"
#define TOK_FILE    AI_DIR "/pfor-tokenizer.bin"
#define MAX_ANSWER  256     /* tokens */
#define MARGIN      4

static struct pfor model;
static int model_fd = -1;
static int mem_handle;
static char question[160];
static char answer[2048];
static int answer_len;
static uint32_t tokens[PFOR_CONTEXT];
static uint16_t pieces[512];

static int fd_read(void *ctx, uint32_t offset, void *dst, uint32_t bytes)
{
    int fd = *(int *)ctx;
    return lseek(fd, offset, SEEK_SET) != (off_t)offset ||
           read(fd, dst, bytes) != (ssize_t)bytes;
}

/* Word-wraps the question and answer, drawing the lines that end at the
 * bottom so the newest text is always on screen. */
static void draw(const char *status)
{
    static char text[sizeof(question) + sizeof(answer) + 8];
    static short starts[256], lens[256];
    int h = font_get(FONT_UI)->height, rows = (LCD_HEIGHT - h - 2) / h;
    int n = 0, i, len, w;
    const char *p;

    snprintf(text, sizeof(text), "%s\n\n%s", question, answer);
    len = strlen(text);
    for (i = 0; i < len && n < 256; )
    {
        int end = i, cut = -1;
        char save;

        while (end < len && text[end] != '\n')
        {
            save = text[end + 1];
            text[end + 1] = '\0';
            lcd_getstringsize(text + i, &w, NULL);
            text[end + 1] = save;
            if (w > LCD_WIDTH - 2 * MARGIN)
                break;
            if (text[end] == ' ')
                cut = end;
            end++;
        }
        if (end < len && text[end] != '\n' && cut > i)
            end = cut;
        if (end == i && text[end] != '\n')
            end++;
        starts[n] = i;
        lens[n++] = end - i;
        i = end;
        if (i < len && (text[i] == '\n' || text[i] == ' '))
            i++;
    }

    lcd_clear_display();
    for (i = n > rows ? n - rows : 0, w = 0; i < n; i++, w++)
    {
        char line[96];
        len = MIN(lens[i], (int)sizeof(line) - 1);
        memcpy(line, text + starts[i], len);
        line[len] = '\0';
        lcd_putsxy(MARGIN, w * h, line);
    }
    p = status;
    lcd_hline(0, LCD_WIDTH - 1, LCD_HEIGHT - h - 2);
    lcd_putsxy(MARGIN, LCD_HEIGHT - h, p);
    lcd_update();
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

/* Polls the buttons without waiting. Returns 1 to stop, -1 for USB. */
static int stop_requested(void)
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
    }
    return 0;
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
    answer_len = 0;
    if (n <= 0)
    {
        strlcpy(answer, "Only plain English letters can be read.",
                sizeof(answer));
        return 0;
    }

    pfor_reset(&model);
    model.rng = current_tick | 1;
    cpu_boost(true);
    for (i = 0; i < n && !stop; i++)
    {
        char status[32];
        snprintf(status, sizeof(status), "Reading %d/%d", i + 1, n);
        draw(status);
        if (pfor_step(&model, tokens[i], i == n - 1, &next))
            stop = 2;
        else
            stop = stop_requested();
    }
    for (i = 0; i < MAX_ANSWER && !stop && next != PFOR_EOS &&
         next != PFOR_IM_END; i++)
    {
        const uint8_t *piece = pfor_piece(&model, next, &len);
        if (answer_len + len >= (int)sizeof(answer) - 4)
            break;
        append_utf8(piece, len);
        draw("MENU: stop");
        if (pfor_step(&model, next, 1, &next))
            stop = 2;
        else
            stop = stop_requested();
    }
    cpu_boost(false);
    if (stop == 2)
        strlcat(answer, " [error]", sizeof(answer));
    return stop < 0 ? -1 : 0;
}

int ask_screen(void)
{
    struct viewport vp;
    bool usb = false;

    if (!load())
    {
        unload();
        return GO_TO_PREVIOUS;
    }
    push_current_activity(ACTIVITY_PLUGIN);

    while (!usb)
    {
        long b = BUTTON_NONE;

        question[0] = '\0';
#ifdef SIMULATOR
        /* Test hook: answer one question from the environment, save the
         * screen and quit. */
        if (getenv("ROCKBOX_ASK"))
        {
            strlcpy(question, getenv("ROCKBOX_ASK"), sizeof(question));
            model.temperature = 0.0f;   /* greedy, to match the host test */
        }
        else
#endif
        if (kbd_input(question, sizeof(question), NULL) < 0 || !question[0])
            break;

        viewportmanager_theme_enable(SCREEN_MAIN, false, &vp);
        lcd_set_backdrop(NULL);
        lcd_setfont(FONT_UI);
        if (answer_question() < 0)
            usb = true;
#ifdef SIMULATOR
        if (getenv("ROCKBOX_ASK"))
        {
            draw("SELECT: ask again  MENU: exit");
            test_save_screen("ask_01.bmp");
            exit(0);
        }
#endif
        while (!usb)
        {
            draw("SELECT: ask again  MENU: exit");
            b = button_get(true);
            if (IS_SYSEVENT(b))
            {
                if (default_event_handler(b) == SYS_USB_CONNECTED)
                    usb = true;
            }
            else if (b == BUTTON_SELECT || b == BUTTON_MENU)
                break;
        }
        viewportmanager_theme_undo(SCREEN_MAIN, true);
        if (b == BUTTON_MENU)
            break;
    }

    pop_current_activity();
    unload();
    return usb ? GO_TO_ROOT : GO_TO_PREVIOUS;
}
