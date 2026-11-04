/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * PSP Games. The player brings their own discs: each image in /PSP is
 * opened, its PARAM.SFO read, and the disc serial looked up among the games
 * this build has an engine for. A disc it does not know is still listed, by
 * its serial and title, so an unsupported image says so rather than
 * vanishing.
 *
 * The games menu owns the list and the cover beside it, so this file is only
 * the disc scan and the launch path.
 ****************************************************************************/

#include <stdio.h>
#include <string.h>
#include "string-extra.h"
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "file.h"
#include "dir.h"
#include "lcd.h"
#include "font.h"
#include "backlight.h"
#include "audio.h"
#include "pcm.h"
#include "pcm-internal.h"
#include "pcm_sampr.h"
#include "settings/settings.h"
#include "sound.h"
#include "system/shutdown.h"
#include "system/volume.h"
#include "draw/viewport.h"
#include "root_menu.h"
#include "widgets/splash.h"
#include "games/psp/psp.h"
#include "games/psp/psp_blob.h"
#include "core_alloc.h"

#define DISC_MAX    32

/* One game this build has an engine for. The engine name is the directory
 * under /.rockbox/psp/ holding its blob. */
struct psp_game
{
    const char *disc_id;
    const char *title;
    const char *engine;
};

/* The simulator has no ARM to run the blob on: a host build of the engine,
 * linked in by .build/psp/hook.make, sets this, as Super Mario 64 does. */
int (*psp_locoro_entry)(const struct psp_host_api *, void *heap,
                        size_t heap_size) __attribute__((weak)) = NULL;

static const struct psp_game games[] = {
    { "UCUS98662", "LocoRoco", "locoro" },
};

struct disc_entry
{
    char file[MAX_PATH];
    char disc_id[PSP_DISC_ID_MAX];
    char title[PSP_TITLE_MAX];
    bool compressed;
    const struct psp_game *game;
};

static struct disc_entry discs[DISC_MAX];
static int disc_count;

static void identify(struct disc_entry *d)
{
    struct psp_iso iso;
    enum psp_iso_status status = psp_iso_open(&iso, d->file);

    if (status == PSP_ISO_COMPRESSED)
    {
        d->compressed = true;
        psp_iso_close(&iso);
        return;
    }
    if (status != PSP_ISO_OK)
    {
        psp_iso_close(&iso);
        return;
    }

    snprintf(d->disc_id, sizeof(d->disc_id), "%s", iso.disc_id);
    snprintf(d->title, sizeof(d->title), "%s", iso.title);

    for (size_t i = 0; i < ARRAYLEN(games); i++)
    {
        if (d->disc_id[0] && !strcmp(d->disc_id, games[i].disc_id))
            d->game = &games[i];
    }
    psp_iso_close(&iso);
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
        bool dup = false;

        if (entry->d_name[0] == '.' || !psp_is_disc_name(entry->d_name)
            || snprintf(d->file, sizeof(d->file), "%s/%s",
                        dir_path, entry->d_name) >= (int)sizeof(d->file))
            continue;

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

        identify(d);
        disc_count++;
    }
    closedir(dir);
}

void psp_scan(void)
{
    disc_count = 0;
    scan_dir("/Games/PSP");
    scan_dir(PSP_DIR);
}

/* The serial and title are better names than a file name, and a compressed
 * image says so rather than looking like a disc that failed to parse. */
static const char *disc_name(int item, char *buf, size_t len)
{
    const struct disc_entry *d = &discs[item];
    const char *base = strrchr(d->file, '/') + 1;
    const char *ext = strrchr(base, '.');

    if (d->game)
        return d->game->title;
    if (d->compressed)
    {
        snprintf(buf, len, "%.*s (compressed)",
                 (int)(ext ? ext - base : (long)strlen(base)), base);
        return buf;
    }
    if (d->title[0])
        return d->title;
    snprintf(buf, len, "%.*s", (int)(ext ? ext - base : (long)strlen(base)),
             base);
    return buf;
}

int psp_game_count(void)
{
    return disc_count;
}

const char *psp_game_name(int item, char *buf, size_t len)
{
    if (item < 0 || item >= disc_count)
        return "";
    return disc_name(item, buf, len);
}

bool psp_game_cover(int item, char *path, size_t len)
{
    const char *dirs[] = { "/Games/PSP/covers", PSP_DIR "/covers",
                           "/Games/covers" };
    char base_no_ext[MAX_PATH];
    const char *base;

    if (item < 0 || item >= disc_count)
        return false;

    base = strrchr(discs[item].file, '/');
    base = base ? base + 1 : discs[item].file;
    snprintf(base_no_ext, sizeof(base_no_ext), "%s", base);
    {
        char *dot = strrchr(base_no_ext, '.');
        if (dot)
            *dot = '\0';
    }

    for (size_t d = 0; d < ARRAYLEN(dirs); d++)
    {
        if (discs[item].disc_id[0])
        {
            snprintf(path, len, "%s/%s.jpg", dirs[d], discs[item].disc_id);
            if (file_exists(path))
                return true;
        }
        snprintf(path, len, "%s/%s.jpg", dirs[d], base_no_ext);
        if (file_exists(path))
            return true;
    }
    path[0] = '\0';
    return false;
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
    char blob_path[MAX_PATH];
    struct psp_iso iso;
    int ret = GO_TO_PREVIOUS;
    int saved_vol;
    unsigned int saved_freq;

    if (d->compressed)
    {
        splash(HZ * 2, "Unpack the .cso to a .iso first");
        return GO_TO_PREVIOUS;
    }
    if (!d->game)
    {
        splash(HZ * 2, "This disc isn't supported yet");
        return GO_TO_PREVIOUS;
    }

    snprintf(blob_path, sizeof(blob_path), "/.rockbox/psp/%s/engine.pspb",
             d->game->engine);
#ifdef SIMULATOR
    if (!psp_locoro_entry)
#else
    if (!file_exists(blob_path))
#endif
    {
        splash(HZ * 2, "No engine installed for this game");
        return GO_TO_PREVIOUS;
    }

    if (psp_iso_open(&iso, d->file) != PSP_ISO_OK)
    {
        splash(HZ * 2, "The disc image could not be read");
        return GO_TO_PREVIOUS;
    }

    splashf(0, "Loading %s...", d->game->title);

    /* Once anything has played, the audio buffer holds nearly all of core,
     * and stopping playback keeps it. A game's heap needs it back; playback
     * claims it again when music next starts. */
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

    psp_clear_last_error();
    psp_disc_attach(&iso);
#ifdef SIMULATOR
    {
        size_t heap_size = core_allocatable();
        int handle;

        if (heap_size > 56u << 20)
            heap_size = 56u << 20;
        handle = core_alloc(heap_size);
        if (handle > 0)
        {
            ret = psp_locoro_entry(psp_get_host_api(),
                                   core_get_data_pinned(handle), heap_size);
            core_unpin(handle);
            core_free(handle);
        }
        else
        {
            splash(HZ * 2, "Not enough memory for this game");
            ret = GO_TO_PREVIOUS;
        }
    }
#else
    {
        enum psp_blob_status bstatus = psp_blob_load(blob_path,
                                                     psp_get_host_api(), &ret);
        if (bstatus != PSP_BLOB_OK)
        {
            if (bstatus == PSP_BLOB_WRONG_TARGET)
                splash(HZ * 2, "This game needs an iPod Classic");
            else if (bstatus == PSP_BLOB_NOT_FOUND)
                splash(HZ * 2, "No engine installed for this game");
            else if (bstatus == PSP_BLOB_CRC_ERR)
                splash(HZ * 2, "Engine CRC mismatch");
            else if (bstatus != PSP_BLOB_NO_MEM)
                splash(HZ * 2, "Could not load engine blob");
            ret = GO_TO_PREVIOUS;
        }
    }
#endif
    psp_disc_attach(NULL);

    cpu_boost(false);
    pcm_set_frequency(saved_freq ? saved_freq : SAMPR_44);
    sound_set_volume(saved_vol);
    global_status.volume = saved_vol;
    setvol();
    screen_give_back();
    psp_iso_close(&iso);

    if (ret != 0 && psp_get_last_error()[0] != '\0')
    {
        splash(HZ * 3, psp_get_last_error());
        psp_clear_last_error();
    }

    return ret;
}

int psp_game_launch(int item)
{
    if (item < 0 || item >= disc_count)
        return GO_TO_PREVIOUS;
    return launch(&discs[item]);
}
