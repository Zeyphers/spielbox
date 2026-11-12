/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Games menu: every game in one list, under a bold heading for each console
 * (PlayStation 1, Nintendo 64, Native), with the selected game's cover.
 ****************************************************************************/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "string-extra.h"
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "file.h"
#include "dir.h"
#include "lang.h"
#include "lcd.h"
#include "font.h"
#include "backlight.h"
#include "core_alloc.h"
#include "audio.h"
#include "settings/settings.h"
#include "system/shutdown.h"
#include "system/volume.h"
#include "draw/viewport.h"
#include "draw/bmp.h"
#include "draw/jpeg_load.h"
#include "screendump.h"
#include "skin/statusbar_skinned.h"
#include "root_menu.h"
#include "system/activity.h"
#include "widgets/list.h"
#include "widgets/splash.h"
#include "events.h"
#include "system/appevents.h"
#include "games/games_menu.h"
#include "screens/wiki/wiki.h"
#include "games/ps1/ps1.h"
#include "games/n64/n64.h"
#include "games/psp/psp.h"
#include "games/craft/craft.h"
#include "games/doom/doom_podbox.h"
#include "games/undertale/undertale.h"
#include "bitmaps/podcraftbox.h"
#include "bitmaps/wikipediabox.h"

#ifdef SIMULATOR
void test_save_screen(const char *filename)
{
    char fullpath[MAX_PATH];
    const char *dir = getenv("PODBOX_SHOTS_DIR");

    if (dir && *dir)
        snprintf(fullpath, sizeof(fullpath), "%s/%s", dir, filename);
    else
        snprintf(fullpath, sizeof(fullpath),
                 "~/spielbox/podbox-psp/.build/psp/shots/%s",
                 filename);
    FILE *f = fopen(fullpath, "wb");
    if (!f) return;
    int w = LCD_WIDTH, h = LCD_HEIGHT;
    uint32_t row_bytes = (w * 3 + 3) & ~3;
    uint32_t image_size = row_bytes * h;
    uint32_t file_size = 54 + image_size;
    uint8_t header[54] = {
        'B', 'M',
        file_size & 0xff, (file_size >> 8) & 0xff, (file_size >> 16) & 0xff, (file_size >> 24) & 0xff,
        0, 0, 0, 0, 54, 0, 0, 0, 40, 0, 0, 0,
        w & 0xff, (w >> 8) & 0xff, (w >> 16) & 0xff, (w >> 24) & 0xff,
        h & 0xff, (h >> 8) & 0xff, (h >> 16) & 0xff, (h >> 24) & 0xff,
        1, 0, 24, 0, 0, 0, 0, 0,
        image_size & 0xff, (image_size >> 8) & 0xff, (image_size >> 16) & 0xff, (image_size >> 24) & 0xff,
        0x13, 0x0b, 0, 0, 0x13, 0x0b, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0
    };
    fwrite(header, 1, 54, f);
    uint8_t *row = malloc(row_bytes);
    if (!row) { fclose(f); return; }
    for (int y = h - 1; y >= 0; y--)
    {
        memset(row, 0, row_bytes);
        const uint16_t *src_row = (const uint16_t *)FBADDR(0, y);
        for (int x = 0; x < w; x++)
        {
            uint16_t p = src_row[x];
            uint8_t r = ((p >> 11) & 0x1f) * 255 / 31;
            uint8_t g = ((p >> 5) & 0x3f) * 255 / 63;
            uint8_t b = (p & 0x1f) * 255 / 31;
            row[x * 3 + 0] = b;
            row[x * 3 + 1] = g;
            row[x * 3 + 2] = r;
        }
        fwrite(row, 1, row_bytes, f);
    }
    free(row);
    fclose(f);
}
#endif

/* One list for every game: a bold heading per console, its games under it.
 * A console with nothing found on disk is left out, heading and all. */

#define COVER_PAD 4
#define ROW_MAX   80

enum console {
    CONSOLE_PS1 = 0,
    CONSOLE_N64,
    CONSOLE_PSP,
    CONSOLE_NATIVE,
    CONSOLE_COUNT
};

struct row
{
    signed char console;
    signed char heading;    /* 1 on a console's heading row */
    short game;             /* index within that console's list */
};

struct native_game
{
    const char *title;
    const char *cover_id;
    const unsigned short *art;  /* built-in cover, used when no JPEG is found */
    short art_w, art_h;
    int (*launch)(void);
    bool (*cover_draw)(int x, int y, int size);
};

static const struct native_game native_games[] = {
    { "PodCraft", "podcraft", podcraftbox, BMPWIDTH_podcraftbox,
      BMPHEIGHT_podcraftbox, podcraft_screen, NULL },
    { "Wikipedia", "wikipedia", wikipediabox, BMPWIDTH_wikipediabox,
      BMPHEIGHT_wikipediabox, wiki_screen, NULL },
    { "DOOM", "doom", NULL, 0, 0, doom_screen, doom_cover_draw },
    { "Undertale", "undertale", NULL, 0, 0, undertale_screen,
      undertale_cover_draw },
};

static struct row rows[ROW_MAX];
static int row_count;

static struct viewport list_vp[NB_SCREENS];
static struct viewport cover_vp;
static int cover_side;
static int cover_handle;
static size_t cover_bytes;
static struct gui_synclist *active_lists;
static int cached_cover_row = -1;
static int cached_cover_w;
static int cached_cover_h;

static int console_count(int console)
{
    switch (console)
    {
        case CONSOLE_PS1:    return ps1_game_count();
        case CONSOLE_N64:    return n64_game_count();
        case CONSOLE_PSP:    return psp_game_count();
        case CONSOLE_NATIVE: return ARRAYLEN(native_games);
        default:             return 0;
    }
}

static void build_rows(void)
{
    mkdir(PS1_DIR);
    mkdir(N64_DIR);
    mkdir(PSP_DIR);
    ps1_scan();
    n64_scan();
    psp_scan();

    row_count = 0;
    for (int c = 0; c < CONSOLE_COUNT; c++)
    {
        int n = console_count(c);

        if (n == 0 || row_count >= ROW_MAX)
            continue;
        rows[row_count++] = (struct row){ c, 1, 0 };
        for (int g = 0; g < n && row_count < ROW_MAX; g++)
            rows[row_count++] = (struct row){ c, 0, g };
    }
}

static const char *row_name(int item, void *data, char *buf, size_t len)
{
    const struct row *r = &rows[item];

    (void)data;
    if (r->heading)
    {
        switch (r->console)
        {
            case CONSOLE_PS1:    return str(LANG_PS1_GAMES);
            case CONSOLE_N64:    return str(LANG_N64_GAMES);
            case CONSOLE_PSP:    return str(LANG_PSP_GAMES);
            default:             return str(LANG_NATIVE_GAMES);
        }
    }
    switch (r->console)
    {
        case CONSOLE_PS1:    return ps1_game_name(r->game, buf, len);
        case CONSOLE_N64:    return n64_game_name(r->game, buf, len);
        case CONSOLE_PSP:    return psp_game_name(r->game, buf, len);
        default:             return native_games[r->game].title;
    }
}

/* Headings in the theme's bold font. */
static int row_font(int item, void *data)
{
    (void)data;
    return rows[item].heading ? font_get_ui_bold() : -1;
}

static bool native_cover(int game, char *path, size_t len)
{
    const char *dirs[] = {
        "/Games/covers", "/Games/Native/covers", "/Games",
        "/.rockbox/games/covers", "/PodCraft",
    };

    for (size_t d = 0; d < ARRAYLEN(dirs); d++)
    {
        snprintf(path, len, "%s/%s.jpg", dirs[d], native_games[game].cover_id);
        if (file_exists(path))
            return true;
        snprintf(path, len, "%s/cover.jpg", dirs[d]);
        if (file_exists(path))
            return true;
    }
    path[0] = '\0';
    return false;
}

static bool row_cover(int item, char *path, size_t len)
{
    const struct row *r = &rows[item];

    if (r->heading)
        return false;
    switch (r->console)
    {
        case CONSOLE_PS1:    return ps1_game_cover(r->game, path, len);
        case CONSOLE_N64:    return n64_game_cover(r->game, path, len);
        case CONSOLE_PSP:    return psp_game_cover(r->game, path, len);
        default:             return native_cover(r->game, path, len);
    }
}

/* A square cover on the right, the list in what is left. */
static void layout(void)
{
    struct viewport ui;

    gui_synclist_set_viewport_defaults(&ui, SCREEN_MAIN);
    cover_side = MIN(ui.height - 2 * COVER_PAD, 128);
    cover_vp = ui;
    cover_vp.width = cover_side + 2 * COVER_PAD;
    cover_vp.x = ui.x + ui.width - cover_vp.width;

    FOR_NB_SCREENS(i)
        gui_synclist_set_viewport_defaults(&list_vp[i], i);
    list_vp[SCREEN_MAIN].width -= cover_vp.width;
}

/* When force_reload is false, re-blits the cover already decoded. */
static void draw_cover(int item, bool force_reload)
{
    char path[MAX_PATH];
    struct bitmap bm;

    lcd_set_viewport(&cover_vp);
    lcd_clear_viewport();
    if (cover_handle > 0 && item >= 0 && item < row_count)
    {
        if (force_reload || item != cached_cover_row)
        {
            cached_cover_row = item;
            cached_cover_w = 0;
            cached_cover_h = 0;
            if (row_cover(item, path, sizeof(path)))
            {
                memset(&bm, 0, sizeof(bm));
                bm.width = cover_side;
                bm.height = cover_side;
                bm.data = core_get_data_pinned(cover_handle);
                if (read_jpeg_file(path, &bm, (int)cover_bytes,
                                   FORMAT_NATIVE | FORMAT_RESIZE
                                   | FORMAT_DITHER, NULL) > 0)
                {
                    cached_cover_w = bm.width;
                    cached_cover_h = bm.height;
                }
                core_unpin(cover_handle);
            }
        }
        if (cached_cover_w > 0 && cached_cover_h > 0)
        {
            void *data = core_get_data_pinned(cover_handle);
            lcd_bitmap((fb_data *)data,
                       (cover_vp.width - cached_cover_w) / 2,
                       (cover_vp.height - cached_cover_h) / 2,
                       cached_cover_w, cached_cover_h);
            core_unpin(cover_handle);
        }
        else if (!rows[item].heading && rows[item].console == CONSOLE_NATIVE)
        {
            const struct native_game *ng = &native_games[rows[item].game];
            bool drawn = false;

            if (ng->cover_draw)
                drawn = ng->cover_draw((cover_vp.width - cover_side) / 2,
                                       (cover_vp.height - cover_side) / 2,
                                       cover_side);
            if (!drawn && ng->art)
                lcd_bitmap((const fb_data *)ng->art,
                           (cover_vp.width - ng->art_w) / 2,
                           (cover_vp.height - ng->art_h) / 2,
                           ng->art_w, ng->art_h);
        }
    }
    else
    {
        cached_cover_row = -1;
    }
    lcd_update_viewport();
    lcd_set_viewport(NULL);
}

static void cover_ui_update_cb(unsigned short id, void *event_data,
                               void *user_data)
{
    (void)id;
    (void)event_data;
    (void)user_data;
    if (active_lists)
        draw_cover(gui_synclist_get_sel_pos(active_lists), false);
}

static void cover_theme_changed_cb(unsigned short id, void *event_data,
                                   void *user_data)
{
    (void)id;
    (void)event_data;
    (void)user_data;
    layout();
    cached_cover_row = -1;
    if (active_lists)
        draw_cover(gui_synclist_get_sel_pos(active_lists), true);
}

/* The game row nearest 'item' going in direction 'step', wrapping round;
 * headings are never selected. */
static int game_row(int item, int step)
{
    for (int n = 0; n < row_count; n++)
    {
        item = (item + row_count) % row_count;
        if (!rows[item].heading)
            return item;
        item += step;
    }
    return 0;
}

/* Returns the chosen row, GO_TO_PREVIOUS or GO_TO_ROOT. */
static int choose(int selection)
{
    struct gui_synclist lists;
    int action, sel, last, shown = -1, result;

    FOR_NB_SCREENS(i)
    {
        sb_set_persistent_title(str(LANG_GAMES), Icon_NOICON, i);
        viewportmanager_theme_enable(i, true, NULL);
    }
    layout();
    cover_bytes = BM_SCALED_SIZE(cover_side, cover_side, FORMAT_NATIVE, 0)
                  + JPEG_DECODE_OVERHEAD;
    cover_handle = core_alloc(cover_bytes);
    active_lists = &lists;
    cached_cover_row = -1;

    gui_synclist_init(&lists, row_name, NULL, false, 1, list_vp);
    gui_synclist_set_font_callback(&lists, row_font);
    gui_synclist_set_title(&lists, str(LANG_GAMES), Icon_NOICON);
    gui_synclist_set_nb_items(&lists, row_count);
    last = game_row(selection, 1);
    gui_synclist_select_item(&lists, last);
    gui_synclist_draw_settled(&lists);

    add_event_ex(GUI_EVENT_NEED_UI_UPDATE, false, cover_ui_update_cb, NULL);
    add_event_ex(GUI_EVENT_THEME_CHANGED, false, cover_theme_changed_cb, NULL);

#ifdef SIMULATOR
    if (getenv("ROCKBOX_AUTO_GAMES"))
    {
        const char *want = getenv("ROCKBOX_GAMES_ROW");
        int item = last;

        if (want)
        {
            for (int i = 0; i < row_count; i++)
            {
                if (!rows[i].heading && rows[i].console == CONSOLE_NATIVE &&
                    !strcmp(native_games[rows[i].game].cover_id, want))
                {
                    item = i;
                    break;
                }
            }
            gui_synclist_select_item(&lists, item);
        }
        gui_synclist_draw(&lists);
        draw_cover(item, true);
        lcd_update();
        test_save_screen("menu_01_games.bmp");
        exit(0);
    }
#endif

    while (1)
    {
        sel = gui_synclist_get_sel_pos(&lists);
        if (rows[sel].heading)
        {
            /* Moving onto a heading carries on past it, the way the
             * selection was going -- including the wrap from the bottom. */
            bool down = sel > last || (sel == 0 && last == row_count - 1);
            int step = down ? 1 : -1;
            sel = game_row(sel + step, step);
            gui_synclist_select_item(&lists, sel);
            gui_synclist_draw(&lists);
        }
        last = sel;
        if (sel != shown)
        {
            draw_cover(sel, true);
            shown = sel;
        }
        list_do_action(CONTEXT_TREE, HZ / 10, &lists, &action);
        if (action == ACTION_STD_OK)
        {
            result = gui_synclist_get_sel_pos(&lists);
            break;
        }
        else if (action == ACTION_STD_CANCEL)
        {
            result = GO_TO_PREVIOUS;
            break;
        }
        else if (action == ACTION_STD_MENU)
        {
            result = GO_TO_ROOT;
            break;
        }
        else if (action == ACTION_REDRAW)
        {
            gui_synclist_draw(&lists);
            draw_cover(sel, false);
            shown = sel;
        }
        else if (default_event_handler(action) == SYS_USB_CONNECTED)
        {
            result = GO_TO_ROOT;
            break;
        }
    }

    remove_event_ex(GUI_EVENT_NEED_UI_UPDATE, cover_ui_update_cb, NULL);
    remove_event_ex(GUI_EVENT_THEME_CHANGED, cover_theme_changed_cb, NULL);
    active_lists = NULL;
    cached_cover_row = -1;
    gui_synclist_scroll_stop(&lists);
    if (cover_handle > 0)
        cover_handle = core_free(cover_handle);

    FOR_NB_SCREENS(i)
    {
        sb_set_persistent_title(str(LANG_GAMES), Icon_NOICON, i);
        viewportmanager_theme_undo(i, false);
    }
    return result;
}

static int launch(int item)
{
    const struct row *r = &rows[item];

    switch (r->console)
    {
        case CONSOLE_PS1:    return ps1_game_launch(r->game);
        case CONSOLE_N64:    return n64_game_launch(r->game);
        case CONSOLE_PSP:    return psp_game_launch(r->game);
        default:             return native_games[r->game].launch();
    }
}

int games_screen(void)
{
    int sel = 0;
    int ret = GO_TO_PREVIOUS;

#ifdef SIMULATOR
    if (getenv("ROCKBOX_WIKI"))
        return wiki_screen();
#endif

    push_current_activity(ACTIVITY_GAMES);
    build_rows();
#ifdef SIMULATOR
    if (getenv("ROCKBOX_AUTO_DOOM"))
    {
        int runs = atoi(getenv("ROCKBOX_AUTO_DOOM"));
        int i;

        if (runs < 1)
            runs = 1;
        for (i = 0; i < runs; i++)
        {
            doom_screen();
            fprintf(stderr, "DOOM: returned to Games\n");
        }
        if (getenv("DOOM_RUN"))
            exit(0);
    }
    if (getenv("ROCKBOX_AUTO_UNDERTALE"))
    {
        int runs = atoi(getenv("ROCKBOX_AUTO_UNDERTALE"));
        int i;

        if (runs < 1)
            runs = 1;
        for (i = 0; i < runs; i++)
        {
            undertale_screen();
            fprintf(stderr, "UNDERTALE: returned to Games\n");
        }
        if (getenv("UNDERTALE_RUN"))
            exit(0);
    }
#endif
    while (1)
    {
        sel = choose(sel);
        if (sel == GO_TO_ROOT)
        {
            ret = GO_TO_ROOT;
            break;
        }
        if (sel == GO_TO_PREVIOUS || sel < 0)
            break;
        if (launch(sel) == GO_TO_ROOT)
        {
            ret = GO_TO_ROOT;
            break;
        }
    }

    pop_current_activity();
    return ret;
}
