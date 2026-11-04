/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * N64 Games. The player brings their own ROMs: each image in /N64 is
 * opened, its cartridge header read, and the ID looked up among the games
 * this build has an engine for. A cartridge it does not know is still listed,
 * by file name, so an unsupported image says so rather than vanishing.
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
#include "storage.h"
#include "core_alloc.h"
#include "audio.h"
#include "pcm.h"
#include "pcm-internal.h"
#include "pcm_sampr.h"
#include "sound.h"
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
#include "games/n64/n64.h"
#include "games/n64/n64_blob.h"
#include "games/games_menu.h"

#define ROM_MAX 32
#define COVER_PAD 4

struct n64_game
{
    const char *id;
    uint8_t version;
    const char *title;
    const char *engine;
};

int (*n64_sm64_entry)(const struct n64_host_api *, struct n64_rom *,
                      void *heap, size_t heap_size) __attribute__((weak)) = NULL;

static const struct n64_game games[] = {
    { "NSME", 0x00, "Super Mario 64", "sm64" },
};

struct rom_entry
{
    char file[MAX_PATH];
    char id[5];
    char title[32];
    uint8_t version;
    const struct n64_game *game;
};

static struct rom_entry roms[ROM_MAX];
static int rom_count;

static struct viewport list_vp[NB_SCREENS];
static struct viewport cover_vp;
static int cover_side;
static int cover_handle = 0;
static size_t cover_bytes = 0;

static struct gui_synclist *active_lists = NULL;
static int cached_cover_item = -1;
static int cached_cover_w = 0;
static int cached_cover_h = 0;

static const struct n64_game *identify(const char *path, char *id,
                                       char *title, size_t len,
                                       uint8_t *version)
{
    struct n64_rom rom;
    const struct n64_game *found = NULL;

    id[0] = '\0';
    title[0] = '\0';
    *version = 0;

    if (!n64_rom_open(&rom, path))
        return NULL;

    if (n64_rom_id(&rom, id, title, len))
    {
        n64_rom_read(&rom, 0x3F, version, 1);
        for (size_t i = 0; i < ARRAYLEN(games); i++)
        {
            if (!strcmp(id, games[i].id) && *version == games[i].version)
            {
                found = &games[i];
                break;
            }
        }
    }

    n64_rom_close(&rom);
    return found;
}

static void scan_dir(const char *dir_path)
{
    DIR *dir = opendir(dir_path);
    struct dirent *entry;

    if (!dir)
        return;

    while (rom_count < ROM_MAX && (entry = readdir(dir)) != NULL)
    {
        struct rom_entry *r = &roms[rom_count];

        if (entry->d_name[0] == '.' || !is_rom_name(entry->d_name)
            || snprintf(r->file, sizeof(r->file), "%s/%s",
                        dir_path, entry->d_name) >= (int)sizeof(r->file))
            continue;

        bool dup = false;
        for (int i = 0; i < rom_count; i++)
        {
            const char *b1 = strrchr(roms[i].file, '/');
            const char *b2 = strrchr(r->file, '/');
            if (b1 && b2 && !strcmp(b1, b2))
            {
                dup = true;
                break;
            }
        }
        if (dup)
            continue;

        r->game = identify(r->file, r->id, r->title, sizeof(r->title),
                           &r->version);
        rom_count++;
    }
    closedir(dir);
}

void n64_scan(void)
{
    rom_count = 0;
    scan_dir("/Games/N64");
    scan_dir(N64_DIR);
}

static const char *rom_display_name(int item, void *data, char *buf, size_t len)
{
    const struct rom_entry *r = &roms[item];
    const char *base = strrchr(r->file, '/') + 1;
    const char *ext = strrchr(base, '.');

    (void)data;
    if (r->game)
        return r->game->title;

    if (ext)
        snprintf(buf, len, "%.*s", (int)(ext - base), base);
    else
        snprintf(buf, len, "%s", base);
    return buf;
}

int n64_game_count(void)
{
    return rom_count;
}

const char *n64_game_name(int item, char *buf, size_t len)
{
    return rom_display_name(item, NULL, buf, len);
}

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

bool n64_game_cover(int item, char *path, size_t maxlen)
{
    if (item < 0 || item >= rom_count)
        return false;

    const struct rom_entry *r = &roms[item];
    const char *base = strrchr(r->file, '/');
    base = base ? base + 1 : r->file;
    char base_no_ext[MAX_PATH];
    strlcpy(base_no_ext, base, sizeof(base_no_ext));
    char *dot = strrchr(base_no_ext, '.');
    if (dot)
        *dot = '\0';

    const char *dirs[] = {
        "/Games/N64/covers",
        "/N64/covers",
        "/Games/covers",
    };

    for (size_t d = 0; d < ARRAYLEN(dirs); d++)
    {
        if (r->id[0])
        {
            snprintf(path, maxlen, "%s/%s.jpg", dirs[d], r->id);
            if (file_exists(path)) return true;
        }
        snprintf(path, maxlen, "%s/%s.jpg", dirs[d], base_no_ext);
        if (file_exists(path)) return true;
        if (r->game && r->game->title)
        {
            snprintf(path, maxlen, "%s/%s.jpg", dirs[d], r->game->title);
            if (file_exists(path)) return true;
        }
    }
    path[0] = '\0';
    return false;
}

static void draw_cover(int item, bool force_reload)
{
    char path[MAX_PATH];
    struct bitmap bm;

    lcd_set_viewport(&cover_vp);
    lcd_clear_viewport();
    if (cover_handle > 0 && item >= 0 && item < rom_count)
    {
        if (force_reload || item != cached_cover_item)
        {
            cached_cover_item = item;
            cached_cover_w = 0;
            cached_cover_h = 0;
            if (n64_game_cover(item, path, sizeof(path)))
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

static int choose(int selection)
{
    struct gui_synclist lists;
    int action, sel, shown = -1, result;

    FOR_NB_SCREENS(i)
    {
        sb_set_persistent_title(str(LANG_N64_GAMES), Icon_NOICON, i);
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

    gui_synclist_init(&lists, rom_display_name, NULL, false, 1, list_vp);
    gui_synclist_set_title(&lists, str(LANG_N64_GAMES), Icon_NOICON);
    gui_synclist_set_nb_items(&lists, rom_count);
    gui_synclist_select_item(&lists, selection);
    gui_synclist_draw_settled(&lists);

    add_event_ex(GUI_EVENT_NEED_UI_UPDATE, false, cover_ui_update_cb, NULL);
    add_event_ex(GUI_EVENT_THEME_CHANGED, false, cover_theme_changed_cb, NULL);

#ifdef SIMULATOR
    if (getenv("ROCKBOX_AUTO_GAMES"))
    {
        gui_synclist_draw(&lists);
        draw_cover(0, true);
        lcd_update();
        test_save_screen("menu_02_n64_sm64.bmp");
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
        sb_set_persistent_title(str(LANG_N64_GAMES), Icon_NOICON, i);
        viewportmanager_theme_undo(i, false);
    }
    return result;
}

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
    /* A disk spun down between the game's rare writes takes 1-2 s to spin
     * up again with the game stopped waiting: keep it spinning while the
     * game runs. */
    storage_spindown(600);
}

static void screen_give_back(void)
{
    backlight_set_timeout(global_settings.backlight_timeout);
    backlight_set_timeout_plugged(global_settings.backlight_timeout_plugged);
    storage_spindown(global_settings.disk_spindown);
    lcd_set_drawmode(DRMODE_SOLID);
    lcd_setfont(FONT_UI);
    viewportmanager_theme_undo(SCREEN_MAIN, true);
}

static int launch(const struct rom_entry *r)
{
    char blob_path[MAX_PATH];
    struct n64_rom rom;
    int ret = GO_TO_PREVIOUS;
    int saved_vol;
    unsigned int saved_freq;

    if (!r->game)
    {
        splash(HZ * 2, "This game isn't supported yet");
        return GO_TO_PREVIOUS;
    }

    snprintf(blob_path, sizeof(blob_path), "/.rockbox/n64/%s/engine.bin",
             r->game->engine);

#ifdef SIMULATOR
    if (!n64_sm64_entry)
    {
        splash(HZ * 2, "This build has no engine for this game");
        return GO_TO_PREVIOUS;
    }
#else
#ifndef IPOD_6G
    splash(HZ * 2, "This game needs an iPod Classic");
    return GO_TO_PREVIOUS;
#else
    {
        int fd = open(blob_path, O_RDONLY);
        if (fd < 0)
        {
            splash(HZ * 2, "No engine installed for this game");
            return GO_TO_PREVIOUS;
        }
        close(fd);
    }
#endif
#endif

    if (!n64_rom_open(&rom, r->file))
    {
        splash(HZ * 2, "The ROM could not be read");
        return GO_TO_PREVIOUS;
    }

    splashf(0, "Loading %s...", r->game->title);

    audio_hard_stop();
    screen_take();
    cpu_boost(true);

    saved_vol = global_status.volume;
    saved_freq = pcm_get_frequency();

    {
        int min_vol = sound_min(SOUND_VOLUME);
        int max_vol = sound_max(SOUND_VOLUME);
        int vol_1_3 = (int)from_normalized_volume(33, min_vol, max_vol, 100);
        sound_set_volume(vol_1_3);
        global_status.volume = vol_1_3;
        setvol();
    }

    n64_clear_last_error();

#ifdef SIMULATOR
    {
        size_t heap_size = 32 * 1024 * 1024;
        size_t free_mem = core_allocatable();
        int handle;
        void *heap;

        if (free_mem < heap_size + 2 * 1024 * 1024)
        {
            if (free_mem > 4 * 1024 * 1024)
                heap_size = free_mem - 2 * 1024 * 1024;
            else
                heap_size = free_mem / 2;
        }

        handle = core_alloc(heap_size);
        if (handle <= 0)
        {
            splash(HZ * 2, "Not enough memory for N64 game");
            ret = GO_TO_PREVIOUS;
        }
        else
        {
            heap = core_get_data_pinned(handle);
            ret = n64_sm64_entry(n64_get_host_api(), &rom, heap, heap_size);
            core_unpin(handle);
            core_free(handle);
        }
    }
#else
    {
        enum n64_blob_status bstatus = n64_blob_load(blob_path, &rom,
                                                     n64_get_host_api(), &ret);
        if (bstatus != N64_BLOB_OK)
        {
            if (bstatus == N64_BLOB_WRONG_TARGET)
                splash(HZ * 2, "This game needs an iPod Classic");
            else if (bstatus == N64_BLOB_NOT_FOUND)
                splash(HZ * 2, "No engine installed for this game");
            else if (bstatus == N64_BLOB_CRC_ERR)
                splash(HZ * 2, "Engine CRC mismatch");
            else if (bstatus != N64_BLOB_NO_MEM)
                splash(HZ * 2, "Could not load engine blob");
            ret = GO_TO_PREVIOUS;
        }
    }
#endif

    n64_rom_close(&rom);
    cpu_boost(false);
    pcm_set_frequency(saved_freq ? saved_freq : SAMPR_44);
    sound_set_volume(saved_vol);
    global_status.volume = saved_vol;
    setvol();
    screen_give_back();

    if (ret != 0 && n64_get_last_error()[0] != '\0')
    {
        splash(HZ * 3, n64_get_last_error());
        n64_clear_last_error();
    }

    return ret;
}

int n64_screen(void)
{
    int sel = 0;
    int ret = GO_TO_PREVIOUS;

    mkdir(N64_DIR);
    n64_scan();
    if (rom_count == 0)
    {
        splash(HZ * 3, "Put N64 ROMs (.z64, .n64 or .v64) in /N64");
        return GO_TO_PREVIOUS;
    }

#ifdef SIMULATOR
    if (getenv("ROCKBOX_AUTO_N64") && rom_count > 0)
    {
        push_current_activity(ACTIVITY_N64);
        ret = launch(&roms[0]);
        pop_current_activity();
        return ret;
    }
#endif

    push_current_activity(ACTIVITY_N64);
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
        ret = launch(&roms[sel]);
    }

    pop_current_activity();
    return ret;
}

int n64_game_launch(int item)
{
    return launch(&roms[item]);
}
