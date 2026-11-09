/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * PS1 Games. The player brings their own discs: each image in /PS1 is
 * opened, its boot serial read, and the serial looked up among the games
 * this build has an engine for. A disc it does not know is still listed, by
 * file name, so a misnamed or unsupported image says so rather than
 * vanishing. The selected disc's cover, /PS1/covers/<serial>.jpg, sits to
 * the right of the list.
 ****************************************************************************/

#include <stdio.h>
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
#include "input/action.h"
#include "system/shutdown.h"
#include "settings/settings.h"
#include "sound.h"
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
#include "games/ps1/ps1.h"
#include "games/ps1/ps1_blob.h"
#include "games/games_menu.h"

#define DISC_MAX    32
#define COVER_DIR   PS1_DIR "/covers"
#define COVER_PAD   4       /* around the cover, inside its own viewport */

struct ps1_game
{
    const char *serial;
    const char *title;
    const char *dir;        /* /.rockbox/ps1/<dir>/engine.bin */
    int (**engine)(struct ps1_disc *disc);
};

int (*ps1_silent_hill)(struct ps1_disc *disc) __attribute__((weak)) = NULL;
int (*ps1_gran_turismo_2)(struct ps1_disc *disc) __attribute__((weak)) = NULL;

#if !defined(SIMULATOR) && !defined(ROCKBOX_HAS_LOGF)
/* The import table names the CPU-boost logging hook even on a target built
 * without logf.  Forward it to the real boost; there is no log to write. */
void cpu_boost_(bool on_off, char *location, int line)
{
    (void)location;
    (void)line;
    cpu_boost(on_off);
}
#endif

static const struct ps1_game games[] = {
    { "SLUS-00707", "Silent Hill", "sh1", &ps1_silent_hill },
    { "SCUS-94488", "Gran Turismo 2", "gt2", &ps1_gran_turismo_2 },
};

struct disc_entry
{
    char file[MAX_PATH];
    char serial[PS1_SERIAL_MAX];    /* "" when the disc had none to read */
    const struct ps1_game *game;
};

static struct disc_entry discs[DISC_MAX];
static int disc_count;

/* The list takes the UI viewport less a square on its right for the cover. */
static struct viewport list_vp[NB_SCREENS];
static struct viewport cover_vp;
static int cover_side;
static int cover_handle;
static size_t cover_bytes;

static bool is_disc_name(const char *name)
{
    const char *ext = strrchr(name, '.');

    return ext && (!strcasecmp(ext, ".bin") || !strcasecmp(ext, ".iso")
                   || !strcasecmp(ext, ".img"));
}

static const struct ps1_game *identify(const char *path, char *serial)
{
    struct ps1_disc disc;
    const struct ps1_game *found = NULL;

    serial[0] = '\0';
    if (!ps1_disc_open(&disc, path))
        return NULL;
    if (ps1_disc_serial(&disc, serial))
    {
        for (size_t i = 0; i < ARRAYLEN(games); i++)
        {
            if (!strcmp(serial, games[i].serial))
                found = &games[i];
        }
    }
    ps1_disc_close(&disc);
    return found;
}

static void scan_dir(const char *dir_path)
{
    DIR *dir = opendir(dir_path);
    struct dirent *entry;

    if (!dir)
        return;
    while (disc_count < DISC_MAX && (entry = readdir(dir)) != NULL)
    {
        struct disc_entry *d = &discs[disc_count];

        if (entry->d_name[0] == '.' || !is_disc_name(entry->d_name)
            || snprintf(d->file, sizeof(d->file), "%s/%s",
                        dir_path, entry->d_name) >= (int)sizeof(d->file))
            continue;

        bool dup = false;
        for (int i = 0; i < disc_count; i++)
        {
            const char *b1 = strrchr(discs[i].file, '/');
            const char *b2 = strrchr(d->file, '/');
            if (b1 && b2 && !strcmp(b1, b2))
            {
                dup = true;
                break;
            }
        }
        if (dup)
            continue;

        d->game = identify(d->file, d->serial);
        disc_count++;
    }
    closedir(dir);
}

void ps1_scan(void)
{
    disc_count = 0;
    scan_dir("/Games/PS1");
    scan_dir(PS1_DIR);
}

static const char *disc_name(int item, void *data, char *buf, size_t len)
{
    const struct disc_entry *d = &discs[item];
    const char *base = strrchr(d->file, '/') + 1;
    const char *ext = strrchr(base, '.');

    (void)data;
    if (d->game)
        return d->game->title;
    snprintf(buf, len, "%.*s", (int)(ext - base), base);
    return buf;
}

/* Split the UI viewport: a square cover on the right (120x120, leaving
 * enough room on the left for titles like "Gran Turismo 2" without overlap),
 * and the list in what is left. */
static void layout(void)
{
    struct viewport ui;

    gui_synclist_set_viewport_defaults(&ui, SCREEN_MAIN);
    cover_side = MIN(ui.height - 2 * COVER_PAD, 120);
    cover_vp = ui;
    cover_vp.width = cover_side + 2 * COVER_PAD;
    cover_vp.x = ui.x + ui.width - cover_vp.width;

    FOR_NB_SCREENS(i)
        gui_synclist_set_viewport_defaults(&list_vp[i], i);
    list_vp[SCREEN_MAIN].width -= cover_vp.width;
}

static struct gui_synclist *active_lists = NULL;
static int cached_cover_item = -1;
static int cached_cover_w = 0;
static int cached_cover_h = 0;

int ps1_game_count(void)
{
    return disc_count;
}

const char *ps1_game_name(int item, char *buf, size_t len)
{
    return disc_name(item, NULL, buf, len);
}

bool ps1_game_cover(int item, char *path, size_t len)
{
    const char *dirs[] = { "/Games/PS1/covers", COVER_DIR, "/Games/covers" };

    if (item < 0 || item >= disc_count || !discs[item].serial[0])
        return false;
    for (size_t d = 0; d < ARRAYLEN(dirs); d++)
    {
        snprintf(path, len, "%s/%s.jpg", dirs[d], discs[item].serial);
        if (file_exists(path))
            return true;
    }
    path[0] = '\0';
    return false;
}

/* The cover of disc 'item', fitted into the square; the square is left
 * empty when there is no cover, or no memory to decode one into.
 * When force_reload is false, re-blits the already-decoded bitmap from RAM. */
static void draw_cover(int item, bool force_reload)
{
    char path[MAX_PATH];
    struct bitmap bm;

    lcd_set_viewport(&cover_vp);
    lcd_clear_viewport();
    if (cover_handle > 0 && item >= 0 && item < disc_count && discs[item].serial[0])
    {
        if (force_reload || item != cached_cover_item)
        {
            cached_cover_item = item;
            cached_cover_w = 0;
            cached_cover_h = 0;
            if (ps1_game_cover(item, path, sizeof(path)))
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
            lcd_bitmap((fb_data *)data, (cover_vp.width - cached_cover_w) / 2,
                       (cover_vp.height - cached_cover_h) / 2,
                       cached_cover_w, cached_cover_h);
            core_unpin(cover_handle);
        }
    }
    else
    {
        cached_cover_item = -1;
        cached_cover_w = 0;
        cached_cover_h = 0;
    }
    lcd_update_viewport();
    lcd_set_viewport(NULL);
}

static void cover_ui_update_cb(unsigned short id, void *event_data, void *user_data)
{
    (void)id;
    (void)event_data;
    (void)user_data;
    if (active_lists)
    {
        int sel = gui_synclist_get_sel_pos(active_lists);
        draw_cover(sel, false);
    }
}

static void cover_theme_changed_cb(unsigned short id, void *event_data, void *user_data)
{
    (void)id;
    (void)event_data;
    (void)user_data;
    layout();
    cached_cover_item = -1;
    if (active_lists)
    {
        int sel = gui_synclist_get_sel_pos(active_lists);
        draw_cover(sel, true);
    }
}

/* Shows the list until a disc is picked, and returns its index: -1 when the
 * player backs out, -2 when MENU or USB sends them to the root. The cover's
 * buffer lives only as long as the list, so a game never has it. */
static int choose(int selection)
{
    struct gui_synclist lists;
    int action, sel, shown = -1, result;

    FOR_NB_SCREENS(i)
    {
        sb_set_persistent_title(str(LANG_PS1_GAMES), Icon_NOICON, i);
        viewportmanager_theme_enable(i, true, NULL);
    }
    layout();
    cover_bytes = BM_SCALED_SIZE(cover_side, cover_side, FORMAT_NATIVE, 0)
                  + JPEG_DECODE_OVERHEAD;
    cover_handle = core_alloc(cover_bytes);
    active_lists = &lists;
    cached_cover_item = -1;
    cached_cover_w = 0;
    cached_cover_h = 0;

    gui_synclist_init(&lists, disc_name, NULL, false, 1, list_vp);
    gui_synclist_set_title(&lists, str(LANG_PS1_GAMES), Icon_NOICON);
    gui_synclist_set_nb_items(&lists, disc_count);
    gui_synclist_select_item(&lists, selection);
    gui_synclist_draw_settled(&lists);

    add_event_ex(GUI_EVENT_NEED_UI_UPDATE, false, cover_ui_update_cb, NULL);
    add_event_ex(GUI_EVENT_THEME_CHANGED, false, cover_theme_changed_cb, NULL);

#ifdef SIMULATOR
    if (getenv("ROCKBOX_AUTO_GAMES"))
    {
        fprintf(stderr, "[PS1] AUTO_GAMES saving menu_03_ps1_discs.bmp\n");
        gui_synclist_draw(&lists);
        draw_cover(0, true);
        lcd_update();
        test_save_screen("menu_03_ps1_discs.bmp");
        remove_event_ex(GUI_EVENT_NEED_UI_UPDATE, cover_ui_update_cb, NULL);
        remove_event_ex(GUI_EVENT_THEME_CHANGED, cover_theme_changed_cb, NULL);
        if (cover_handle > 0)
            cover_handle = core_free(cover_handle);
        return GO_TO_PREVIOUS;
    }
#endif

    while (1)
    {
        sel = gui_synclist_get_sel_pos(&lists);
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
    cached_cover_item = -1;
    cached_cover_w = 0;
    cached_cover_h = 0;

    gui_synclist_scroll_stop(&lists);
    if (cover_handle > 0)
        cover_handle = core_free(cover_handle);
    FOR_NB_SCREENS(i)
    {
        sb_set_persistent_title(str(LANG_PS1_GAMES), Icon_NOICON, i);
        viewportmanager_theme_undo(i, false);
    }
    return result;
}

/* A game owns the whole screen: no theme drawing over it, and the backlight
 * held on, since the game reads the buttons without waking it. */
static void screen_take(void)
{
    struct viewport vp;

    viewportmanager_theme_enable(SCREEN_MAIN, false, &vp);
    lcd_set_viewport(NULL);
    lcd_set_backdrop(NULL);
    if (global_settings.backlight_timeout > 0)
        backlight_set_timeout(0);
    if (global_settings.backlight_timeout_plugged > 0)
        backlight_set_timeout_plugged(0);
}

static void screen_give_back(void)
{
    backlight_set_timeout(global_settings.backlight_timeout);
    backlight_set_timeout_plugged(global_settings.backlight_timeout_plugged);
    lcd_set_drawmode(DRMODE_SOLID);
    lcd_setfont(FONT_UI);
    viewportmanager_theme_undo(SCREEN_MAIN, true);
}

static int launch(const struct disc_entry *d)
{
    struct ps1_disc disc;
    char blob_path[MAX_PATH];
    int ret;

    if (!d->game)
    {
        splash(HZ * 2, "This disc isn't supported yet");
        return GO_TO_PREVIOUS;
    }
    snprintf(blob_path, sizeof(blob_path), "/.rockbox/ps1/%s/engine.bin",
             d->game->dir);
    if (!*d->game->engine && !file_exists(blob_path))
    {
        splash(HZ * 2, "No engine installed for this game");
        return GO_TO_PREVIOUS;
    }
    if (!ps1_disc_open(&disc, d->file))
    {
        splash(HZ * 2, "The disc image could not be read");
        return GO_TO_PREVIOUS;
    }
    /* Once anything has played, the audio buffer holds nearly all of core,
     * and stopping playback keeps it. A game's heap needs it back; playback
     * claims it again when music next starts. */
    audio_hard_stop();
    screen_take();
    /* Set PS1 games default volume to 1/3 */
    {
        int min_vol = sound_min(SOUND_VOLUME);
        int max_vol = sound_max(SOUND_VOLUME);
        int vol_1_3 = (int)from_normalized_volume(33, min_vol, max_vol, 100);
        sound_set_volume(vol_1_3);
        global_status.volume = vol_1_3;
        setvol();
    }
    /* A simulator links its engines in; the player loads them from disk. */
    if (*d->game->engine)
        ret = (*d->game->engine)(&disc);
    else
    {
        splashf(0, "Loading %s...", d->game->title);
        enum ps1_blob_status status = ps1_blob_load(blob_path, &disc, &ret);
        if (status != PS1_BLOB_OK)
        {
            if (status == PS1_BLOB_WRONG_TARGET)
                splash(HZ * 2, "This engine is for another player");
            else if (status == PS1_BLOB_CRC_ERR)
                splash(HZ * 2, "Engine CRC mismatch");
            else if (status != PS1_BLOB_NO_MEM)
                splash(HZ * 2, "Could not load engine blob");
            ret = GO_TO_PREVIOUS;
        }
    }
    screen_give_back();
    ps1_disc_close(&disc);
    return ret;
}

int ps1_screen(void)
{
    int sel = 0;
    int ret = GO_TO_PREVIOUS;

    mkdir(PS1_DIR);
    ps1_scan();
    if (disc_count == 0)
    {
        splash(HZ * 3, "Put PS1 disc images (.bin or .iso) in /PS1");
        return GO_TO_PREVIOUS;
    }

    push_current_activity(ACTIVITY_PS1);
    while (ret == GO_TO_PREVIOUS)
    {
        sel = choose(sel);
        if (sel == GO_TO_ROOT)
        {
            ret = GO_TO_ROOT;
            break;
        }
        if (sel == GO_TO_PREVIOUS || sel < 0)
            break;
        ret = launch(&discs[sel]);
    }

    pop_current_activity();
    return ret;
}

int ps1_game_launch(int item)
{
    return launch(&discs[item]);
}
