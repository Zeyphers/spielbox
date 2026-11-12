/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Video playback: one clip on the screen, driven by the ported engine in
 * mpeg/. Music is stopped first and the engine's big buffer comes from
 * core_alloc, so playback gives everything back when it leaves.
 *
 * Play pauses and resumes, the wheel is the volume, left and right step
 * through 2x/4x/16x, Select cycles the aspect and a held Select opens the
 * options. The bar along the bottom carries the clock and progress, and
 * the .srt beside the clip is drawn over each frame as it is put up.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "tick.h"
#include "button.h"
#include "lcd.h"
#include "font.h"
#include "backlight.h"
#include "settings/settings.h"
#include "sound.h"
#include "audio.h"
#include "storage.h"
#include "lang.h"
#include "events.h"
#include "system/appevents.h"
#include "system/activity.h"
#include "draw/viewport.h"
#include "skin/statusbar_skinned.h"
#include "widgets/splash.h"
#include "widgets/list.h"
#include "root_menu.h"
#include "screens/video/mpeg/mpegplayer.h"
#include "screens/video/video_play.h"
#include "screens/video/video_resume.h"
#include "screens/video/video_opts.h"
#include "screens/video/video_sub.h"

/* The engine reads these; the old menus are gone, so both stay on. */
struct mpeg_settings mpeg_settings = { 1, 1, 0 };

/* The engine's big buffer, taken after music is stopped and given back
 * on the way out. stream_mgr.c fetches it through video_engine_buffer. */
static int engine_handle;
static uint8_t *engine_ptr;
static size_t engine_size;

void *video_engine_buffer(size_t *size_out)
{
    if (size_out)
        *size_out = engine_size;
    return engine_ptr;
}

bool video_engine_take(void)
{
    size_t avail = core_allocatable();
    size_t want;

    /* Leave a megabyte for the system; the disk buffer takes the rest. */
    if (avail <= 5 * 1024 * 1024)
        return false;
    want = avail - 1024 * 1024;
    if (want > 12 * 1024 * 1024)
        want = 12 * 1024 * 1024;

    engine_handle = core_alloc(want);
    if (engine_handle <= 0)
        return false;
    engine_ptr = core_get_data(engine_handle);
    engine_size = want;
    return true;
}

void video_engine_give_back(void)
{
    if (engine_handle > 0)
    {
        engine_handle = core_free(engine_handle);
        engine_ptr = NULL;
        engine_size = 0;
    }
}

/* The screen owns everything while a clip plays: no theme drawing over
 * the picture, and the backlight held on, since the buttons are read
 * without waking it. */
static int backlight_tmo = -1;
static int backlight_tmo_plugged = -1;

static void screen_take(void)
{
    struct viewport vp;

    viewportmanager_theme_enable(SCREEN_MAIN, false, &vp);
    lcd_set_viewport(NULL);
    lcd_set_backdrop(NULL);
    backlight_tmo = global_settings.backlight_timeout;
    backlight_tmo_plugged = global_settings.backlight_timeout_plugged;
    if (backlight_tmo > 0)
        backlight_set_timeout(0);
    if (backlight_tmo_plugged > 0)
        backlight_set_timeout_plugged(0);
}

static void screen_give_back(void)
{
    if (backlight_tmo >= 0)
        backlight_set_timeout(backlight_tmo);
    if (backlight_tmo_plugged >= 0)
        backlight_set_timeout_plugged(backlight_tmo_plugged);
    backlight_tmo = backlight_tmo_plugged = -1;
    lcd_set_drawmode(DRMODE_SOLID);
    lcd_setfont(FONT_UI);
    viewportmanager_theme_undo(SCREEN_MAIN, true);
}

static const char *base_name(const char *path)
{
    const char *base = strrchr(path, '/');

    return base ? base + 1 : path;
}

/* Stream ticks (45 kHz) as m:ss or h:mm:ss. */
static void format_ts(char *buf, size_t len, uint32_t ticks)
{
    struct hms hms;

    ts_to_hms(ticks, &hms);
    if (hms.hrs != 0)
    {
        /* A 32-bit tick count cannot reach 100 hours; the bound is for
         * the compiler, which cannot see that. */
        unsigned h = hms.hrs > 99 ? 99 : hms.hrs;
        snprintf(buf, len, "%u:%02u:%02u", h, hms.min, hms.sec);
    }
    else
        snprintf(buf, len, "%u:%02u", hms.min, hms.sec);
}

/* The options the clip plays with, and the state the per-frame callback
 * reads: the clock it should draw subtitles for, and the rows the bar
 * covers, so the text never lands under it. */
static struct video_opts vopts;
static volatile uint32_t frame_clock;
static volatile int frame_bar;
/* A held Select opened the menu, so its release is not a click; and a
 * release whose press landed on the list is not one either. */
static bool select_held;
static bool select_down;

/* Two filled triangles pointing 'dir' (>0 forward) and the rate text. */
static void draw_ff_mark(int x, int y, int h, int dir, int rate)
{
    char buf[16];
    int m, i;

    lcd_set_drawmode(DRMODE_SOLID);
    lcd_set_foreground(LCD_WHITE);
    for (m = 0; m < 2; m++)
    {
        int x0 = x + m * (h / 2 + 3);
        for (i = 0; i < h; i++)
        {
            int w = i <= h / 2 ? i : h - i;
            int x1 = dir > 0 ? x0 : x0 - w;
            lcd_drawline(x1, y + i, x1 + w, y + i);
        }
    }
    snprintf(buf, sizeof(buf), "%dx", rate);
    lcd_putsxy(x + h + 6, y - 1, buf);
}

/* Wipes the fast-run mark. The playing picture repaints any rows of its
 * own; the letterbox rows above it would otherwise keep the mark. */
static void clear_ff_mark(void)
{
    int x0 = LCD_WIDTH / 2 - 20 - 2;

    lcd_set_drawmode(DRMODE_SOLID);
    lcd_set_foreground(LCD_BLACK);
    lcd_fillrect(x0, 0, 64, 24);
    lcd_update();
}

static int osd_rows(void)
{
    return 3 * font_get(FONT_SYSFIXED)->height + 10;
}

/* The bar owns the bottom rows while it is up, so the picture is clipped
 * above them: a frame arriving between two bar updates would erase it and
 * it would flash back once a second. Passing 0 gives the frame back to the
 * engine. */
static void osd_exclude(int rows)
{
    struct vo_rect rc;

    vo_lock();
    if (rows > 0)
    {
        vo_rect_set_ext(&rc, 0, 0, LCD_WIDTH, LCD_HEIGHT - rows);
        vo_set_clip_rect(&rc);
    }
    else
    {
        vo_set_clip_rect(NULL);
    }
    vo_unlock();
}

static const char *const aspect_names[VIDEO_ASPECT_COUNT] =
{
    "Fit", "Fill", "Stretch"
};

/* Hand the engine the aspect the options ask for. The clip the bar set
 * has to go back on afterwards: vo_set_aspect recomputes the output rect
 * from the whole screen. */
static void apply_aspect(void)
{
    vo_lock();
    vo_set_aspect(vopts.aspect);
    vo_unlock();
}

/* Bottom status bar: the name, a progress bar and elapsed over total,
 * with the aspect at the right of the clock and the menu hint above it. */
static void draw_osd(const char *path, uint32_t shown, uint32_t duration,
                     bool paused, int ff_rate, int ff_dir)
{
    char tbuf[16], dbuf[16], line[64];
    int fh, bh, y, bw, fill, w, i;

    lcd_setfont(FONT_SYSFIXED);
    fh = font_get(FONT_SYSFIXED)->height;
    bh = osd_rows();
    y = LCD_HEIGHT - bh;

    lcd_set_drawmode(DRMODE_SOLID);
    lcd_set_foreground(LCD_BLACK);
    lcd_fillrect(0, y, LCD_WIDTH, bh);
    lcd_set_foreground(LCD_WHITE);

    strlcpy(line, base_name(path), sizeof(line));
    lcd_putsxy(8, y + 2, line);

    /* Three dots: a held Select opens the options. */
    for (i = 0; i < 3; i++)
        lcd_fillrect(LCD_WIDTH - 16 + i * 5, y + 3, 3, 3);

    format_ts(tbuf, sizeof(tbuf), shown);
    format_ts(dbuf, sizeof(dbuf), duration);
    if (paused && ff_rate == 0)
        snprintf(line, sizeof(line), "%s / %s  Paused", tbuf, dbuf);
    else
        snprintf(line, sizeof(line), "%s / %s", tbuf, dbuf);
    lcd_putsxy(8, y + 2 + 2 * fh, line);

    lcd_getstringsize(aspect_names[vopts.aspect], &w, NULL);
    lcd_putsxy(LCD_WIDTH - 8 - w, y + 2 + 2 * fh, aspect_names[vopts.aspect]);

    /* Progress bar between the name and the times. */
    bw = LCD_WIDTH - 16;
    lcd_drawrect(8, y + 2 + fh, bw, 6);
    fill = duration > 0 ? (int)((uint64_t)shown * (bw - 2) / duration) : 0;
    if (fill > 0)
        lcd_fillrect(9, y + 3 + fh, fill, 4);

    if (ff_rate != 0)
        draw_ff_mark(LCD_WIDTH / 2 - 20, 8, 12, ff_dir, ff_rate);

    lcd_update();
    /* Subtitles sit above the bar while it is up. */
    frame_bar = bh;
    osd_exclude(bh);
}

/* Wipes the status bar area once the bar hides itself. The playing picture
 * repaints its own rows on the next frame; the letterbox rows below it
 * would otherwise keep the last bar pixels forever. */
static void hide_osd(void)
{
    int bh = osd_rows();
    int y = LCD_HEIGHT - bh;

    lcd_set_drawmode(DRMODE_SOLID);
    lcd_set_foreground(LCD_BLACK);
    lcd_fillrect(0, y, LCD_WIDTH, bh);
    lcd_update();
    frame_bar = 0;
    osd_exclude(0);
}

/* After every frame the engine puts up: the cue for the clock the player
 * last looked at. Runs on the video thread, so it touches nothing but the
 * snapshot globals above. */
static void frame_drawn(void)
{
    if (!vopts.subs || !video_sub_present())
        return;
    video_sub_draw(frame_clock, vopts.sub_size, vopts.sub_colour,
                   vopts.sub_pos, frame_bar);
}

/* ---- the options menu ---- */

static const char *const size_names[VIDEO_SUB_SIZE_COUNT] =
{
    "Small", "Normal", "Large"
};
static const char *const pos_names[2] = { "Bottom", "Top" };
static const char *const colour_names[VIDEO_SUB_COLOUR_COUNT] =
{
    "White", "Yellow", "Cyan", "Green", "Pink"
};

static const char *opt_name(int item, void *data, char *buf, size_t len)
{
    (void)data;
    switch (item)
    {
    case 0:
        snprintf(buf, len, "Aspect: %s", aspect_names[vopts.aspect]);
        break;
    case 1:
        if (!video_sub_present())
            strlcpy(buf, "Subtitles: None", len);
        else
            snprintf(buf, len, "Subtitles: %s", vopts.subs ? "On" : "Off");
        break;
    case 2:
        snprintf(buf, len, "Subtitle size: %s", size_names[vopts.sub_size]);
        break;
    case 3:
        snprintf(buf, len, "Subtitle colour: %s",
                 colour_names[vopts.sub_colour]);
        break;
    default:
        snprintf(buf, len, "Subtitle position: %s", pos_names[vopts.sub_pos]);
        break;
    }
    return buf;
}

/* OK changes the row in place; MENU closes the menu rather than leaving
 * the player, so this returns CANCEL for it. */
static int opt_action(int action, struct gui_synclist *lists)
{
    int sel;

    if (action == ACTION_STD_MENU || action == ACTION_STD_CANCEL)
        return ACTION_STD_CANCEL;
    if (action != ACTION_STD_OK)
        return action;

    sel = gui_synclist_get_sel_pos(lists);
    switch (sel)
    {
    case 0:
        vopts.aspect = (uint8_t)((vopts.aspect + 1) % VIDEO_ASPECT_COUNT);
        break;
    case 1:
        if (video_sub_present())
            vopts.subs = !vopts.subs;
        break;
    case 2:
        vopts.sub_size = (uint8_t)((vopts.sub_size + 1) % VIDEO_SUB_SIZE_COUNT);
        video_sub_set_size(vopts.sub_size);
        break;
    case 3:
        vopts.sub_colour = (uint8_t)((vopts.sub_colour + 1)
                                     % VIDEO_SUB_COLOUR_COUNT);
        break;
    default:
        vopts.sub_pos = vopts.sub_pos == VIDEO_SUB_BOTTOM
                        ? VIDEO_SUB_TOP : VIDEO_SUB_BOTTOM;
        break;
    }
    video_opts_save(&vopts);
    return ACTION_REDRAW;
}

static void options_menu(void)
{
    struct simplelist_info info;
    char title[] = "Video Options";

    simplelist_info_init(&info, title, 5, NULL);
    info.get_name = opt_name;
    info.action_callback = opt_action;
    simplelist_show_list(&info);
}

int video_play(const char *path)
{
    uint32_t duration = 0, shown = 0, resume = 0;
    bool paused = false, show_osd = true;
    long osd_tick = 0, step_tick = 0, time_tick = 0;
    int ff_rate = 0, ff_dir = 1;
    int ret = GO_TO_PREVIOUS;
    bool opened = false, engine_up = false;

    video_opts_load(&vopts);

    /* Music owns nearly all of core while it plays; stopping it frees
     * the heap the engine's buffer comes from. Playback reclaims the
     * audio buffer when music next starts. */
    audio_hard_stop();
    screen_take();

    if (!video_engine_take())
    {
        splash(HZ * 2, "Not enough memory");
        goto out_screen;
    }

    if (stream_init() < STREAM_OK)
    {
        splash(HZ * 2, "Playback failed");
        goto out_buffer;
    }
    engine_up = true;

    if (stream_open(path) < STREAM_OK)
    {
        splash(HZ * 2, "Playback failed");
        goto out_engine;
    }
    opened = true;

    video_sub_open(path);
    video_sub_set_size(vopts.sub_size);

    duration = stream_get_duration();
    resume = video_resume_get(path);
    if (resume >= duration && duration > 0)
        resume = 0;

    if (stream_seek(resume, SEEK_SET) < STREAM_OK)
        resume = 0;
    if (stream_play() < STREAM_OK)
    {
        splash(HZ * 2, "Playback failed");
        goto out_file;
    }
    shown = resume;
    frame_clock = resume;
    stream_set_callback(VIDEO_SET_POST_FRAME_CALLBACK, (void *)frame_drawn);

    lcd_setfont(FONT_SYSFIXED);
    lcd_set_foreground(LCD_WHITE);
    lcd_set_background(LCD_BLACK);
    lcd_clear_display();
    lcd_update();
    stream_show_vo(true);
    apply_aspect();
    draw_osd(path, shown, duration, false, 0, 1);
    osd_tick = current_tick;
    time_tick = current_tick;

    while (stream_status() != STREAM_STOPPED)
    {
        long btn = button_get_w_tmo(HZ / 10);
        long now = current_tick;
        long plain = btn & ~(BUTTON_REL | BUTTON_REPEAT);
        uint32_t clock_start;

        /* Subtitles follow the clock whether or not the bar is up. The
         * engine's clock stops with playback, so a paused picture keeps
         * the time it was paused at. */
        if (!paused && ff_rate == 0)
            frame_clock = stream_get_seek_time(&clock_start) - clock_start;

        /* Select acts on release, so a held one opens the menu rather than
         * cycling the aspect on its way there. */
        if (plain == BUTTON_SELECT && (btn & (BUTTON_REL | BUTTON_REPEAT)))
        {
            if (btn & BUTTON_REPEAT)
            {
                select_held = true;
                btn = BUTTON_SELECT | BUTTON_REPEAT;
            }
            else
            {
                btn = (select_down && !select_held) ? BUTTON_SELECT
                                                    : BUTTON_NONE;
                select_held = select_down = false;
            }
        }
        else if (plain == BUTTON_SELECT)
        {
            /* The press itself; the release decides what it was. */
            select_down = true;
            btn = BUTTON_NONE;
        }
        else if (btn & (BUTTON_REL | BUTTON_REPEAT))
        {
            /* The wheel repeats while it turns; anything else repeating
             * or coming up is not a click. */
            if ((btn & ~BUTTON_REPEAT) == BUTTON_SCROLL_FWD ||
                (btn & ~BUTTON_REPEAT) == BUTTON_SCROLL_BACK)
                btn &= ~BUTTON_REPEAT;
            else if (btn & BUTTON_REL)
                btn = BUTTON_NONE;
            else
                btn &= ~BUTTON_REPEAT;
        }

        if (btn == (BUTTON_SELECT | BUTTON_REPEAT))
        {
            bool playing = !paused && ff_rate == 0;
            uint32_t start;

            keyclick_click(true, BUTTON_SELECT);
            if (playing)
            {
                stream_pause();
                paused = true;
            }
            /* The bar is gone while the menu is up, so the picture gets the
             * whole screen back; otherwise the rows it covered keep the
             * menu's pixels. */
            show_osd = false;
            frame_bar = 0;
            osd_exclude(0);
            options_menu();
            apply_aspect();
            osd_exclude(0);
            stream_draw_frame(false);
            if (playing)
            {
                stream_resume();
                paused = false;
            }
            shown = stream_get_seek_time(&start) - start;
            frame_clock = shown;
            show_osd = true;
            osd_tick = now;
            draw_osd(path, shown, duration, paused, ff_rate, ff_dir);
        }
        else if (btn == BUTTON_SCROLL_FWD || btn == BUTTON_SCROLL_BACK)
        {
            adjust_volume(btn == BUTTON_SCROLL_FWD ? 1 : -1);
            show_osd = true;
            osd_tick = now;
            draw_osd(path, shown, duration, paused, ff_rate, ff_dir);
        }
        else if (btn == BUTTON_PLAY)
        {
            keyclick_click(true, btn);
            if (ff_rate != 0)
            {
                /* Play quits the fast run where the picture is. */
                ff_rate = 0;
                clear_ff_mark();
                stream_draw_frame(false);
                stream_resume();
                paused = false;
            }
            else if (paused)
            {
                stream_resume();
                paused = false;
            }
            else
            {
                shown = frame_clock;
                stream_pause();
                paused = true;
            }
            show_osd = true;
            osd_tick = now;
            draw_osd(path, shown, duration, paused, ff_rate, ff_dir);
        }
        else if (btn == BUTTON_SELECT)
        {
            /* The aspect gets the one button the player has to spare. */
            keyclick_click(true, btn);
            vopts.aspect = (uint8_t)((vopts.aspect + 1) % VIDEO_ASPECT_COUNT);
            video_opts_save(&vopts);
            apply_aspect();
            if (paused || ff_rate != 0)
                stream_draw_frame(false);
            show_osd = true;
            osd_tick = now;
            draw_osd(path, shown, duration, paused, ff_rate, ff_dir);
        }
        else if (btn == BUTTON_LEFT || btn == BUTTON_RIGHT)
        {
            int dir = (btn == BUTTON_RIGHT) ? 1 : -1;

            keyclick_click(true, btn);
            if (!stream_can_seek())
            {
                /* Nothing to step through; ignore the click. */
            }
            else if (ff_rate == 0 || ff_dir != dir)
            {
                ff_dir = dir;
                ff_rate = 2;
                stream_pause();
                paused = true;
                step_tick = now - HZ; /* step at once */
            }
            else if (ff_rate == 2)
                ff_rate = 4;
            else if (ff_rate == 4)
                ff_rate = 16;
            else
            {
                /* The fourth click: back to normal speed where the
                 * picture is. */
                ff_rate = 0;
                clear_ff_mark();
                stream_draw_frame(false);
                stream_resume();
                paused = false;
            }
            show_osd = true;
            osd_tick = now;
            draw_osd(path, shown, duration, paused, ff_rate, ff_dir);
        }
        else if (btn == BUTTON_MENU)
        {
            keyclick_click(true, btn);
            break;
        }
        else if (btn != BUTTON_NONE)
        {
            if (IS_SYSEVENT(btn))
            {
                /* Freeze the picture before the handler takes over. */
                stream_stop();
                video_resume_set(path, stream_get_resume_time());
                if (default_event_handler(btn) == SYS_USB_CONNECTED)
                    ret = GO_TO_ROOT;
                break;
            }
        }

        /* Step through keyframes at the chosen multiple. */
        if (ff_rate != 0 && now - step_tick >= HZ / 4)
        {
            int64_t next = (int64_t)shown
                         + (int64_t)ff_dir * ff_rate * (TS_SECOND / 4);

            step_tick = now;
            if (next < 0)
                next = 0;
            if ((uint64_t)next >= duration && duration > 0)
                next = duration > 0 ? (int64_t)duration - 1 : 0;
            shown = (uint32_t)next;
            frame_clock = shown;
            stream_seek(shown, SEEK_SET);
            stream_draw_frame(false);
            draw_osd(path, shown, duration, paused, ff_rate, ff_dir);
        }

        /* The bar follows playback and then gets out of the way. */
        if (show_osd && ff_rate == 0 && !paused)
        {
            if (now - time_tick >= HZ / 2)
            {
                uint32_t s;

                time_tick = now;
                shown = stream_get_seek_time(&s) - s;
                if (shown > duration)
                    shown = duration;
                frame_clock = shown;
                draw_osd(path, shown, duration, paused, 0, 1);
            }
            if (now - osd_tick >= 3 * HZ)
            {
                show_osd = false;
                hide_osd();
            }
        }
    }

    /* Stopping refreshes the engine's resume time to the picture that was
     * showing; leaving through the end of the file clears the entry, and
     * leaving anywhere else remembers it. */
    osd_exclude(0);
    stream_stop();
    video_resume_set(path, stream_get_resume_time());
    video_sub_close();

out_file:
    if (opened)
        stream_close();
out_engine:
    if (engine_up)
        stream_exit();
out_buffer:
    video_engine_give_back();
out_screen:
    screen_give_back();
    return ret;
}
