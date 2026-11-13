/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Video. The player brings their own files: the MPEG-1/2 clips in /Video
 * are listed beside an info pane, the way the PS1 list sits beside its
 * cover. Choosing one plays it (see video_play.c); the runtime and
 * resolution rows and the thumbnail fill in once the selection settles.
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
#include "input/action.h"
#include "system/activity.h"
#include "system/shutdown.h"
#include "draw/viewport.h"
#include "skin/statusbar_skinned.h"
#include "root_menu.h"
#include "widgets/list.h"
#include "widgets/splash.h"
#include "widgets/keyboard.h"
#include "events.h"
#include "system/appevents.h"
#include "core_alloc.h"
#include "screens/video/video.h"
#include "screens/video/video_test.h"
#include "screens/video/video_play.h"
#include "screens/video/video_info.h"
#include "screens/video/video_resume.h"

#define VIDEO_MAX       128
#define VIDEO_FILTER_LEN 32
#define INFO_PAD        4   /* around the thumbnail, inside its own viewport */
/* The pane is only as wide as the square above it; the small fixed font is
 * what fits "Resolution: 1920x1080" there. */
#define INFO_FONT       FONT_SYSFIXED

struct video_entry
{
    char file[MAX_PATH];
    off_t size;
};

static struct video_entry videos[VIDEO_MAX];
static int video_count;

/* Indices into videos[] that pass the filter, in list order. */
static int shown[VIDEO_MAX];
static int shown_count;
static char video_filter[VIDEO_FILTER_LEN];

/* The list takes the UI viewport less a square on its right for the info
 * pane, the way the PS1 list leaves room for its cover. */
static struct viewport list_vp[NB_SCREENS];
static struct viewport info_vp;
static int info_side;

static const char *base_name(const char *path)
{
    const char *base = strrchr(path, '/');

    return base ? base + 1 : path;
}

static bool is_video_name(const char *name)
{
    const char *ext = strrchr(name, '.');

    return ext && (!strcasecmp(ext, ".mpg") || !strcasecmp(ext, ".mpeg")
                   || !strcasecmp(ext, ".m1v") || !strcasecmp(ext, ".m2v")
                   || !strcasecmp(ext, ".mpv") || !strcasecmp(ext, ".vob"));
}

static int compare_entry(const void *a, const void *b)
{
    return strcasecmp(base_name(((const struct video_entry *)a)->file),
                      base_name(((const struct video_entry *)b)->file));
}

/* Keeps shown[] to the entries whose name holds the filter text. An empty
 * filter shows everything. */
static void rebuild_shown(void)
{
    int i;

    shown_count = 0;
    for (i = 0; i < video_count; i++)
    {
        if (video_filter[0]
            && !strcasestr(base_name(videos[i].file), video_filter))
            continue;
        shown[shown_count++] = i;
    }
}

static void scan(void)
{
    DIR *dir = opendir(VIDEO_DIR);
    struct dirent *entry;

    video_count = 0;
    if (!dir)
        return;
    while (video_count < VIDEO_MAX && (entry = readdir(dir)) != NULL)
    {
        struct video_entry *v = &videos[video_count];
        int fd;

        if (entry->d_name[0] == '.' || !is_video_name(entry->d_name)
            || snprintf(v->file, sizeof(v->file), VIDEO_DIR "/%s",
                        entry->d_name) >= (int)sizeof(v->file))
            continue;
        v->size = 0;
        fd = open(v->file, O_RDONLY);
        if (fd >= 0)
        {
            v->size = ffilesize(fd);
            close(fd);
        }
        video_count++;
    }
    closedir(dir);
    qsort(videos, (size_t)video_count, sizeof(videos[0]), compare_entry);
    rebuild_shown();
}

static const char *video_name(int item, void *data, char *buf, size_t len)
{
    (void)data;
    (void)buf;
    (void)len;
    if (item < 0 || item >= shown_count)
        return "";
    return base_name(videos[shown[item]].file);
}

/* Split the UI viewport: a square info pane on the right, and the list in
 * what is left. The square is what the four lines under it leave, so the
 * runtime and resolution rows are never cut off the bottom. */
static void layout(void)
{
    struct viewport ui;
    int fh = font_get(INFO_FONT)->height;

    gui_synclist_set_viewport_defaults(&ui, SCREEN_MAIN);
    info_side = MIN(ui.width / 2 - 2 * INFO_PAD,
                    ui.height - 2 * INFO_PAD - 4 * fh);
    info_side = MAX(info_side, 32);
    info_vp = ui;
    /* Wider than the square: file names are what the lines below it say,
     * and a name has to have somewhere to go. */
    info_vp.width = MIN(MAX(info_side + 2 * INFO_PAD, 144), ui.width - 150);
    info_vp.x = ui.x + ui.width - info_vp.width;
    /* Both fields come from the skin's viewport, and either can make the
     * pane draw nothing visible: DRMODE_SOLID because the rectangle around
     * the thumbnail draws with the viewport's own drawmode, and the default
     * flags because VP_FLAG_OWNER_UPDATE makes lcd_update_viewport() transfer
     * nothing. */
    info_vp.drawmode = DRMODE_SOLID;
    info_vp.flags = VP_DEFAULT_FLAGS;

    FOR_NB_SCREENS(i)
        gui_synclist_set_viewport_defaults(&list_vp[i], i);
    list_vp[SCREEN_MAIN].width -= info_vp.width;
}

/* "12.4 MB" style, one decimal up to a gigabyte of whole megabytes after. */
static void format_size(off_t size, char *buf, size_t len)
{
    if (size >= (off_t)1048576)
        snprintf(buf, len, "%ld.%ld MB", (long)(size / 1048576),
                 (long)((size % 1048576) * 10 / 1048576));
    else if (size >= (off_t)1024)
        snprintf(buf, len, "%ld.%ld KB", (long)(size / 1024),
                 (long)((size % 1024) * 10 / 1024));
    else
        snprintf(buf, len, "%ld B", (long)size);
}

static int text_w(int font, const char *s)
{
    int w;

    lcd_setfont(font);
    lcd_getstringsize(s, &w, NULL);
    return w;
}

/* 's' cut to 'maxw' pixels, with "..." where it was cut. A name is one line
 * and there is nowhere for the rest of it to go. */
static const char *fit(char *buf, size_t size, const char *s, int maxw)
{
    size_t len = strlcpy(buf, s, size);

    if (len >= size)
        len = size - 1;
    if (text_w(INFO_FONT, buf) <= maxw)
        return buf;
    while (len > 4 && text_w(INFO_FONT, buf) > maxw)
    {
        buf[--len] = '\0';
        if (len > 3)
        {
            buf[len - 1] = '.';
            buf[len - 2] = '.';
            buf[len - 3] = '.';
        }
    }
    return buf;
}

/* Info for one list row, filled in after the selection settles so scrolling
 * never waits on the disk. 'item' is a shown[] index, or -1 for none. */
static int info_item = -1;
static uint32_t info_dur;
static int info_w, info_h;
static bool info_thumb_ok;
static int info_tw, info_th, info_txo, info_tyo;
static int thumb_handle;
static uint16_t *thumb_bmp;
static int thumb_box;

#define THUMB_CACHE_DIR "/.rockbox/video_thumbs"
#define THUMB_CACHE_MAGIC 0x32565456ul /* 'VTV2': thumbnails from a sequence-header start */

struct thumb_cache_header
{
    uint32_t magic;
    uint16_t box, tw, th, xo, yo;
};

/* The thumbnail bitmap lives as long as the list, the way the PS1 cover
 * does; a clip never sees it. */
static void thumb_alloc(void)
{
    thumb_box = info_side;
    if (thumb_handle <= 0)
        thumb_handle = core_alloc((size_t)thumb_box * thumb_box * 2);
    thumb_bmp = thumb_handle > 0 ? core_get_data(thumb_handle) : NULL;
}

static void thumb_free(void)
{
    if (thumb_handle > 0)
        thumb_handle = core_free(thumb_handle);
    thumb_bmp = NULL;
    thumb_box = 0;
}

static void thumb_cache_path(const char *file, char *buf, size_t len)
{
    snprintf(buf, len, THUMB_CACHE_DIR "/%s.thumb", base_name(file));
}

static bool thumb_cache_load(const char *file)
{
    char cpath[MAX_PATH + 32];
    struct thumb_cache_header hdr;
    int fd;
    ssize_t want;

    if (!thumb_bmp)
        return false;
    thumb_cache_path(file, cpath, sizeof(cpath));
    fd = open(cpath, O_RDONLY);
    if (fd < 0)
        return false;
    want = (ssize_t)sizeof(hdr)
         + (ssize_t)thumb_box * thumb_box * 2;
    if (read(fd, &hdr, sizeof(hdr)) != (ssize_t)sizeof(hdr)
        || hdr.magic != THUMB_CACHE_MAGIC || hdr.box != thumb_box
        || read(fd, thumb_bmp, (size_t)thumb_box * thumb_box * 2)
           != (ssize_t)thumb_box * thumb_box * 2)
    {
        close(fd);
        return false;
    }
    close(fd);
    (void)want;
    info_tw = hdr.tw;
    info_th = hdr.th;
    info_txo = hdr.xo;
    info_tyo = hdr.yo;
    return info_tw > 0 && info_th > 0;
}

static void thumb_cache_save(const char *file)
{
    char cpath[MAX_PATH + 32];
    struct thumb_cache_header hdr;
    int fd;

    if (!thumb_bmp || !info_thumb_ok)
        return;
    mkdir(THUMB_CACHE_DIR);
    thumb_cache_path(file, cpath, sizeof(cpath));
    fd = open(cpath, O_WRONLY | O_CREAT | O_TRUNC);
    if (fd < 0)
        return;
    hdr.magic = THUMB_CACHE_MAGIC;
    hdr.box = (uint16_t)thumb_box;
    hdr.tw = (uint16_t)info_tw;
    hdr.th = (uint16_t)info_th;
    hdr.xo = (uint16_t)info_txo;
    hdr.yo = (uint16_t)info_tyo;
    if (write(fd, &hdr, sizeof(hdr)) == (ssize_t)sizeof(hdr))
        write(fd, thumb_bmp, (size_t)thumb_box * thumb_box * 2);
    close(fd);
}

/* Fill the info cache for 'item' from the disk: headers first, then the
 * cached thumbnail, then a fresh decode. Nothing here starts playback. */
static void compute_info(int item)
{
    const char *file = videos[shown[item]].file;

    info_item = item;
    info_dur = 0;
    info_w = info_h = 0;
    info_thumb_ok = false;
    info_tw = info_th = info_txo = info_tyo = 0;
    video_probe(file, &info_dur, &info_w, &info_h);
    if (thumb_bmp)
    {
        if (thumb_cache_load(file))
        {
            info_thumb_ok = true;
        }
        else if (video_thumb(file, thumb_bmp, thumb_box, thumb_box,
                             &info_tw, &info_th, &info_txo, &info_tyo))
        {
            info_thumb_ok = true;
            thumb_cache_save(file);
        }
    }
}

/* Ticks as m:ss or h:mm:ss for the runtime row. */
static void format_runtime(uint32_t ticks, char *buf, size_t len)
{
    unsigned total = ticks / 45000;
    unsigned h = total / 3600, m = (total % 3600) / 60, s = total % 60;

    if (h != 0)
        snprintf(buf, len, "%u:%02u:%02u", h, m, s);
    else
        snprintf(buf, len, "%u:%02u", m, s);
}

/* The info pane for list row 'item', or an empty pane when there is no
 * row. Rows the probe has not filled in yet show "--"; the thumbnail
 * is an empty box until a settled row decodes one. */
static void draw_info(int item)
{
    const struct video_entry *v = NULL;
    char sizebuf[24], runbuf[40], resbuf[40], namebuf[64];
    const char *base = "", *name = "";
    int fh, side, y;

    if (item >= 0 && item < shown_count)
        v = &videos[shown[item]];
    if (v)
    {
        base = base_name(v->file);
        format_size(v->size, sizebuf, sizeof(sizebuf));
    }
    else
    {
        strlcpy(sizebuf, "--", sizeof(sizebuf));
    }
    if (item == info_item && info_dur > 0)
    {
        char t[24];

        format_runtime(info_dur, t, sizeof(t));
        snprintf(runbuf, sizeof(runbuf), "Runtime: %s", t);
    }
    else
    {
        strlcpy(runbuf, "Runtime: --", sizeof(runbuf));
    }
    if (item == info_item && info_w > 0 && info_h > 0)
        snprintf(resbuf, sizeof(resbuf), "Resolution: %dx%d", info_w, info_h);
    else
        strlcpy(resbuf, "Resolution: --", sizeof(resbuf));

    lcd_set_viewport(&info_vp);
    lcd_clear_viewport();
    lcd_setfont(INFO_FONT);
    lcd_set_foreground(LCD_WHITE);
    fh = font_get(INFO_FONT)->height;

    /* The decoded frame, fitted and letterboxed, or the empty box. */
    side = info_side;
    if (item == info_item && info_thumb_ok && thumb_bmp)
    {
        lcd_set_foreground(LCD_BLACK);
        lcd_fillrect(INFO_PAD, INFO_PAD, side, side);
        lcd_bitmap_part((const fb_data *)thumb_bmp, 0, 0, thumb_box,
                        INFO_PAD + info_txo, INFO_PAD + info_tyo,
                        info_tw, info_th);
        /* The fill above turned the foreground black for the letterbox;
         * the rows below the box are drawn in the pane's own colour. */
        lcd_set_foreground(LCD_WHITE);
    }
    else
    {
        lcd_drawrect(INFO_PAD, INFO_PAD, side, side);
    }
    y = INFO_PAD + side + INFO_PAD;

    name = fit(namebuf, sizeof(namebuf), base,
               info_vp.width - 2 * INFO_PAD);
    lcd_putsxy(INFO_PAD, y, name);
    y += fh;
    lcd_putsxy(INFO_PAD, y, sizebuf);
    y += fh;
    lcd_putsxy(INFO_PAD, y, runbuf);
    y += fh;
    lcd_putsxy(INFO_PAD, y, resbuf);

    lcd_update_viewport();
    lcd_set_viewport(NULL);
}

/* The title names the filter while one is set, so a narrowed list says so. */
static void make_title(char *buf, size_t len)
{
    if (video_filter[0])
        snprintf(buf, len, "%s [%s]", str(LANG_VIDEO), video_filter);
    else
        snprintf(buf, len, "%s", str(LANG_VIDEO));
}

/* Long-select: change the filter through the on-screen keyboard. Accepting
 * an empty line clears it. */
static void prompt_filter(void)
{
    char buf[VIDEO_FILTER_LEN];

    strlcpy(buf, video_filter, sizeof(buf));
    /* The harness answers from its script; otherwise ask on the keyboard. */
    if (!video_test_filter(buf, sizeof(buf))
        && kbd_input(buf, sizeof(buf), NULL) < 0)
        return;
    strlcpy(video_filter, buf, sizeof(video_filter));
    rebuild_shown();
}

static struct gui_synclist *active_lists = NULL;

/* The theme repaints the screen on the same event and flushes it before
 * this runs, so the pane is drawn last and stays where it is put. */
static void info_actionupdate_cb(unsigned short id, void *event_data,
                                 void *user_data)
{
    (void)id;
    (void)event_data;
    (void)user_data;
    if (active_lists)
        draw_info(gui_synclist_get_sel_pos(active_lists));
}

static void info_theme_changed_cb(unsigned short id, void *event_data,
                                  void *user_data)
{
    (void)id;
    (void)event_data;
    (void)user_data;
    layout();
    /* The theme can resize the pane, and with it the thumbnail box. */
    thumb_free();
    thumb_alloc();
    info_item = -1;
    if (active_lists)
        draw_info(gui_synclist_get_sel_pos(active_lists));
}

/* Shows the list until a file is picked, and returns its shown[] index: -1
 * when the player backs out, -2 when MENU or USB sends them to the root.
 * The runtime, resolution and thumbnail fill in once the selection
 * settles, so scrolling never waits on the disk. */
#define INFO_SETTLE_TICKS (HZ / 2)

static int choose(int selection)
{
    struct gui_synclist lists;
    char title[64];
    int action, sel, shown_sel = -1, result;
    long sel_tick = 0;

    FOR_NB_SCREENS(i)
    {
        sb_set_persistent_title(str(LANG_VIDEO), Icon_NOICON, i);
        viewportmanager_theme_enable(i, true, NULL);
    }
    layout();
    thumb_alloc();
    info_item = -1;
    make_title(title, sizeof(title));

    gui_synclist_init(&lists, video_name, NULL, false, 1, list_vp);
    gui_synclist_set_title(&lists, title, Icon_NOICON);
    gui_synclist_set_nb_items(&lists, shown_count);

    /* The status bar and the theme repaint the screen without the list
     * asking, and the info pane is not theirs to restore. Registered
     * before the first draw, which a repaint can already be waiting on. */
    active_lists = &lists;
    add_event_ex(GUI_EVENT_ACTIONUPDATE, false, info_actionupdate_cb, NULL);
    add_event_ex(GUI_EVENT_THEME_CHANGED, false, info_theme_changed_cb, NULL);

    gui_synclist_select_item(&lists, selection);
    gui_synclist_draw_settled(&lists);
    draw_info(gui_synclist_get_sel_pos(&lists));

    sel_tick = current_tick;
    while (1)
    {
        sel = gui_synclist_get_sel_pos(&lists);
        if (sel != shown_sel)
        {
            shown_sel = sel;
            sel_tick = current_tick;
            /* A new row starts blank; the old row's info must not linger. */
            if (sel != info_item)
            {
                info_item = -1;
                draw_info(sel);
            }
        }
        else if (sel != info_item && sel >= 0
                 && current_tick - sel_tick >= INFO_SETTLE_TICKS)
        {
            compute_info(sel);
            draw_info(sel);
        }
        list_do_action(CONTEXT_TREE, HZ / 10, &lists, &action);
        if (action == ACTION_STD_OK)
        {
            result = gui_synclist_get_sel_pos(&lists);
            break;
        }
        else if (action == ACTION_STD_CANCEL)
        {
            result = -1;
            break;
        }
        else if (action == ACTION_STD_MENU)
        {
            result = -2;
            break;
        }
        else if (action == ACTION_STD_CONTEXT)
        {
            prompt_filter();
            make_title(title, sizeof(title));
            sb_set_persistent_title(title, Icon_NOICON, 0);
            gui_synclist_set_title(&lists, title, Icon_NOICON);
            gui_synclist_set_nb_items(&lists, shown_count);
            gui_synclist_select_item(&lists, 0);
            gui_synclist_draw(&lists);
            sel = gui_synclist_get_sel_pos(&lists);
            draw_info(sel);
            shown_sel = sel;
        }
        else if (action == ACTION_REDRAW)
        {
            gui_synclist_draw(&lists);
            draw_info(gui_synclist_get_sel_pos(&lists));
            shown_sel = gui_synclist_get_sel_pos(&lists);
        }
        else if (default_event_handler(action) == SYS_USB_CONNECTED)
        {
            result = -2;
            break;
        }
    }

    remove_event_ex(GUI_EVENT_ACTIONUPDATE, info_actionupdate_cb, NULL);
    remove_event_ex(GUI_EVENT_THEME_CHANGED, info_theme_changed_cb, NULL);
    active_lists = NULL;
    info_item = -1;
    thumb_free();

    gui_synclist_scroll_stop(&lists);
    FOR_NB_SCREENS(i)
    {
        sb_set_persistent_title(str(LANG_VIDEO), Icon_NOICON, i);
        viewportmanager_theme_undo(i, false);
    }
    return result;
}

int video_screen(void)
{
    int sel = 0;
    int ret = GO_TO_PREVIOUS;

    video_test_open();
    mkdir(VIDEO_DIR);
    video_filter[0] = '\0';
    scan();
    if (video_count == 0)
    {
        splash(HZ * 3, "Put .mpg files in " VIDEO_DIR);
        return GO_TO_PREVIOUS;
    }

    push_current_activity(ACTIVITY_VIDEO);
    while (ret == GO_TO_PREVIOUS)
    {
        sel = choose(sel);
        if (sel == -2)
        {
            ret = GO_TO_ROOT;
            break;
        }
        if (sel < 0 || sel >= shown_count)
            break;
        if (video_play(videos[shown[sel]].file) == GO_TO_ROOT)
        {
            ret = GO_TO_ROOT;
            break;
        }
    }

    pop_current_activity();
    return ret;
}
