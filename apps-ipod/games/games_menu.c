/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Games: every game as a cover in the carousel the Album Covers screen
 * uses, the native games first and then each console's. Select opens the
 * game's own menu (Play, and Options where the game has any); PLAY starts
 * it straight away; Prev and Next jump between consoles.
 *
 * Parts: the game list, covers (rendered once to .aat files the carousel
 * loads), the carousel model, the game menu and options, launching.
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
#include "core_alloc.h"
#include "settings/settings.h"
#include "draw/viewport.h"
#include "draw/bmp.h"
#include "draw/jpeg_load.h"
#include "root_menu.h"
#include "system/activity.h"
#include "widgets/list.h"
#include "input/action.h"
#include "widgets/splash.h"
#include "metadata/art_cache.h"
#include "screens/covers/carousel.h"
#include "screens/covers/album_covers.h"
#include "screens/video/video_test.h"
#include "games/games_menu.h"
#include "games/game_options.h"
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

/* ---- the game list --------------------------------------------------- */

#define GAMES_MAX   80
#define COVER       128             /* the carousel's slide size */
#define COVER_DIR   "/.rockbox/games/coverflow"
#define COVER_FORMAT 1              /* bump to render every cover again */

enum console {
    CONSOLE_NATIVE = 0,
    CONSOLE_PS1,
    CONSOLE_N64,
    CONSOLE_PSP,
    CONSOLE_COUNT
};

/* The options a game's menu offers, by the key game_options stores. */
struct game_opt
{
    const char *key;
    const char *label;
    bool dflt;
};

static const struct game_opt opts_undertale[] = {
    { "fps", "Show FPS", true },
    { "log", "Debug log", true },
    { NULL, NULL, false },
};

static const struct game_opt opts_log[] = {
    { "log", "Debug log", true },
    { NULL, NULL, false },
};

struct native_game
{
    const char *title;
    const char *id;
    const unsigned short *art;  /* built-in cover, used when no JPEG is found */
    short art_w, art_h;
    int (*launch)(void);
    bool (*cover_draw)(int x, int y, int size);
    const struct game_opt *opts;
};

static const struct native_game native_games[] = {
    { "PodCraft", "podcraft", podcraftbox, BMPWIDTH_podcraftbox,
      BMPHEIGHT_podcraftbox, podcraft_screen, NULL, NULL },
    { "Wikipedia", "wikipedia", wikipediabox, BMPWIDTH_wikipediabox,
      BMPHEIGHT_wikipediabox, wiki_screen, NULL, NULL },
    { "DOOM", "doom", NULL, 0, 0, doom_screen, doom_cover_draw, NULL },
    { "Undertale", "undertale", NULL, 0, 0, undertale_screen,
      undertale_cover_draw, opts_undertale },
};

struct game
{
    signed char console;
    short index;                /* within that console's own list */
    char id[40];                /* stable: names its options and cover */
    char cover[16];             /* the .aat file's name, or "" */
};

static struct game games[GAMES_MAX];
static int game_count;
static int s_launch = -1;       /* the game PLAY or Play chose */
static int s_last;              /* the slide to open on */

static const char *game_name(int g, char *buf, size_t len)
{
    const struct game *gm = &games[g];

    switch (gm->console)
    {
        case CONSOLE_PS1: return ps1_game_name(gm->index, buf, len);
        case CONSOLE_N64: return n64_game_name(gm->index, buf, len);
        case CONSOLE_PSP: return psp_game_name(gm->index, buf, len);
        default:          return native_games[gm->index].title;
    }
}

static const char *console_name(int console)
{
    switch (console)
    {
        case CONSOLE_PS1: return str(LANG_PS1_GAMES);
        case CONSOLE_N64: return str(LANG_N64_GAMES);
        case CONSOLE_PSP: return str(LANG_PSP_GAMES);
        default:          return str(LANG_NATIVE_GAMES);
    }
}

static const struct game_opt *game_opts(int g)
{
    switch (games[g].console)
    {
        case CONSOLE_N64:
        case CONSOLE_PSP: return opts_log;
        case CONSOLE_PS1: return NULL;
        default:          return native_games[games[g].index].opts;
    }
}

static void make_id(struct game *gm, const char *prefix, const char *name)
{
    size_t n = strlcpy(gm->id, prefix, sizeof(gm->id));

    for (; *name && n + 1 < sizeof(gm->id); name++)
    {
        char c = *name;

        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')))
            c = '-';
        gm->id[n++] = c;
    }
    gm->id[n] = '\0';
}

static void add_console(int console, int count, const char *prefix)
{
    char name[MAX_PATH];

    for (int i = 0; i < count && game_count < GAMES_MAX; i++)
    {
        struct game *gm = &games[game_count];

        gm->console = console;
        gm->index = i;
        gm->cover[0] = '\0';
        make_id(gm, prefix, game_name(game_count, name, sizeof(name)));
        game_count++;
    }
}

static void build_games(void)
{
    mkdir(PS1_DIR);
    mkdir(N64_DIR);
    mkdir(PSP_DIR);
    ps1_scan();
    n64_scan();
    psp_scan();

    game_count = 0;
    for (size_t i = 0; i < ARRAYLEN(native_games); i++)
    {
        struct game *gm = &games[game_count++];

        gm->console = CONSOLE_NATIVE;
        gm->index = i;
        gm->cover[0] = '\0';
        strlcpy(gm->id, native_games[i].id, sizeof(gm->id));
    }
    add_console(CONSOLE_PS1, ps1_game_count(), "ps1-");
    add_console(CONSOLE_N64, n64_game_count(), "n64-");
    add_console(CONSOLE_PSP, psp_game_count(), "psp-");
    if (s_last >= game_count)
        s_last = 0;
}

/* ---- covers ------------------------------------------------------------
 * Each cover is rendered once to a 128x128 .aat (the carousel's own slide
 * format) named by a hash of the game and of where its picture came from,
 * so a new or changed JPEG gets a new file. In order: a JPEG on the card,
 * the game drawing its own (DOOM, Undertale), a built-in bitmap, or a tile
 * in the console's colour with the title on it. */

enum cover_src { SRC_JPEG, SRC_DRAW, SRC_ART, SRC_TILE };

static fb_data *s_pix;              /* COVER x COVER, row-major */
static int s_pix_handle, s_jpeg_handle;
static size_t s_jpeg_bytes;

static unsigned int fnv(const char *s, unsigned int h)
{
    while (*s)
        h = (h ^ (unsigned char)*s++) * 16777619u;
    return h;
}

static bool native_jpeg(int index, char *path, size_t len)
{
    static const char *const dirs[] = {
        "/Games/covers", "/Games/Native/covers", "/Games",
        "/.rockbox/games/covers", "/PodCraft",
    };

    for (size_t d = 0; d < ARRAYLEN(dirs); d++)
    {
        snprintf(path, len, "%s/%s.jpg", dirs[d], native_games[index].id);
        if (file_exists(path))
            return true;
        snprintf(path, len, "%s/cover.jpg", dirs[d]);
        if (file_exists(path))
            return true;
    }
    path[0] = '\0';
    return false;
}

static bool game_jpeg(int g, char *path, size_t len)
{
    const struct game *gm = &games[g];

    switch (gm->console)
    {
        case CONSOLE_PS1: return ps1_game_cover(gm->index, path, len);
        case CONSOLE_N64: return n64_game_cover(gm->index, path, len);
        case CONSOLE_PSP: return psp_game_cover(gm->index, path, len);
        default:          return native_jpeg(gm->index, path, len);
    }
}

static unsigned int console_colour(int console)
{
    switch (console)
    {
        case CONSOLE_PS1: return LCD_RGBPACK(0x6d, 0x75, 0x93);
        case CONSOLE_N64: return LCD_RGBPACK(0x23, 0x95, 0x5a);
        case CONSOLE_PSP: return LCD_RGBPACK(0x4b, 0x56, 0x62);
        default:          return LCD_RGBPACK(0xd6, 0x45, 0x3d);
    }
}

/* Draws the cover into s_pix through a viewport over it; false when this
 * source has nothing to draw. */
static bool render_cover(int g, enum cover_src src, const char *jpeg)
{
    static struct frame_buffer_t fb;
    static struct viewport vp;
    const struct native_game *ng = games[g].console == CONSOLE_NATIVE ?
                                   &native_games[games[g].index] : NULL;
    struct viewport *saved;
    fb_data *backdrop;
    bool ok = true;

    memset(&vp, 0, sizeof(vp));
    fb.fb_ptr = s_pix;
    fb.elems = COVER * COVER;
    fb.stride = STRIDE_MAIN(COVER, COVER);
    fb.get_address_fn = NULL;
    vp.width = COVER;
    vp.height = COVER;
    vp.buffer = &fb;
    vp.font = FONT_UI;
    vp.drawmode = DRMODE_SOLID;
    /* The theme's backdrop is addressed relative to the screen's own
     * buffer, so drawing over it here would read from nowhere. */
    backdrop = lcd_get_backdrop();
    lcd_set_backdrop(NULL);
    saved = lcd_set_viewport(&vp);
    lcd_set_background(LCD_BLACK);
    lcd_set_foreground(LCD_WHITE);
    lcd_clear_viewport();

    switch (src)
    {
        case SRC_JPEG:
        {
            struct bitmap bm;

            memset(&bm, 0, sizeof(bm));
            bm.width = COVER;
            bm.height = COVER;
            bm.data = core_get_data_pinned(s_jpeg_handle);
            ok = read_jpeg_file(jpeg, &bm, (int)s_jpeg_bytes,
                                FORMAT_NATIVE | FORMAT_RESIZE | FORMAT_DITHER,
                                NULL) > 0;
            if (ok)
                lcd_bitmap((fb_data *)bm.data, (COVER - bm.width) / 2,
                           (COVER - bm.height) / 2, bm.width, bm.height);
            core_unpin(s_jpeg_handle);
            break;
        }
        case SRC_DRAW:
            ok = ng && ng->cover_draw && ng->cover_draw(0, 0, COVER);
            break;
        case SRC_ART:
            ok = ng && ng->art;
            if (ok)
                lcd_bitmap((const fb_data *)ng->art, (COVER - ng->art_w) / 2,
                           (COVER - ng->art_h) / 2, ng->art_w, ng->art_h);
            break;
        case SRC_TILE:
        {
            char name[MAX_PATH];
            const char *title = game_name(g, name, sizeof(name));
            int w, h;

            lcd_set_background(console_colour(games[g].console));
            lcd_clear_viewport();
            lcd_setfont(font_get_ui_bold());
            lcd_getstringsize(title, &w, &h);
            lcd_putsxy(w < COVER - 8 ? (COVER - w) / 2 : 4,
                       (COVER - h) / 2, title);
            lcd_setfont(FONT_UI);
            break;
        }
    }
    lcd_set_viewport(saved);
    lcd_set_backdrop(backdrop);
    return ok;
}

/* s_pix as an .aat: the header, then the pixels column by column, which is
 * the order the carousel draws in. */
static bool write_aat(const char *path)
{
    struct art_cache_header hdr = {
        .magic = ART_CACHE_MAGIC, .version = ART_CACHE_FORMAT_VERSION,
        .width = COVER, .height = COVER, .layout = AA_COLUMNS, .pad = 0,
    };
    fb_data col[COVER];
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    bool ok;

    if (fd < 0)
        return false;
    ok = write(fd, &hdr, sizeof(hdr)) == sizeof(hdr);
    for (int x = 0; ok && x < COVER; x++)
    {
        for (int y = 0; y < COVER; y++)
            col[y] = s_pix[y * COVER + x];
        ok = write(fd, col, sizeof(col)) == (ssize_t)sizeof(col);
    }
    close(fd);
    if (!ok)
        remove(path);
    return ok;
}

static void cover_path(const char *name, char *path, size_t len)
{
    snprintf(path, len, COVER_DIR "/%s.aat", name);
}

/* Finds or renders the cover from src; false when src has none. */
static bool try_cover(int g, enum cover_src src, const char *jpeg,
                      bool *announced)
{
    char sig[MAX_PATH + 24], path[MAX_PATH];
    unsigned int h;

    if (src == SRC_JPEG)
    {
        int fd = open(jpeg, O_RDONLY);

        if (fd < 0)
            return false;
        snprintf(sig, sizeof(sig), "|jpeg|%s|%ld", jpeg, (long)lseek(fd, 0, SEEK_END));
        close(fd);
    }
    else
        snprintf(sig, sizeof(sig), "|src%d", (int)src);
    h = fnv(sig, fnv(games[g].id, 2166136261u + COVER_FORMAT));
    snprintf(games[g].cover, sizeof(games[g].cover), "%08x", h);
    cover_path(games[g].cover, path, sizeof(path));
    if (file_exists(path))
        return true;
    if (!*announced)
    {
        splash(0, "Preparing covers...");
        *announced = true;
    }
    if (render_cover(g, src, jpeg) && write_aat(path))
        return true;
    games[g].cover[0] = '\0';
    return false;
}

static void prepare_covers(void)
{
    char jpeg[MAX_PATH];
    bool announced = false;

    mkdir("/.rockbox/games");
    mkdir(COVER_DIR);
    s_jpeg_bytes = BM_SCALED_SIZE(COVER, COVER, FORMAT_NATIVE, 0)
                   + JPEG_DECODE_OVERHEAD;
    s_pix_handle = core_alloc(COVER * COVER * sizeof(fb_data));
    s_jpeg_handle = core_alloc(s_jpeg_bytes);
    if (s_pix_handle <= 0 || s_jpeg_handle <= 0)
        goto out;
    s_pix = core_get_data_pinned(s_pix_handle);

    for (int g = 0; g < game_count; g++)
    {
        const struct native_game *ng = games[g].console == CONSOLE_NATIVE ?
                                       &native_games[games[g].index] : NULL;

        if (game_jpeg(g, jpeg, sizeof(jpeg))
            && try_cover(g, SRC_JPEG, jpeg, &announced))
            continue;
        if (ng && ng->cover_draw && try_cover(g, SRC_DRAW, NULL, &announced))
            continue;
        if (ng && ng->art && try_cover(g, SRC_ART, NULL, &announced))
            continue;
        try_cover(g, SRC_TILE, NULL, &announced);
    }
    core_unpin(s_pix_handle);
out:
    s_pix = NULL;
    if (s_pix_handle > 0)
        s_pix_handle = core_free(s_pix_handle);
    if (s_jpeg_handle > 0)
        s_jpeg_handle = core_free(s_jpeg_handle);
}

/* ---- the carousel model --------------------------------------------- */

static int games_build_index(void)
{
    return SUCCESS;
}

static int games_count(void)
{
    return game_count;
}

static unsigned int games_art_key(int index)
{
    (void)index;
    return 0;
}

static bool games_slide_file(int index, char *buf, size_t len)
{
    if (index < 0 || index >= game_count || !games[index].cover[0])
        return false;
    cover_path(games[index].cover, buf, len);
    return true;
}

/* The first game of the next or previous console. */
static int games_jump_next(void)
{
    for (int i = center_index + 1; i < game_count; i++)
        if (games[i].console != games[center_index].console)
            return i;
    return game_count - 1;
}

static int games_jump_prev(void)
{
    int i = center_index;

    if (i > 0 && games[i - 1].console != games[i].console)
        i--;
    while (i > 0 && games[i - 1].console == games[i].console)
        i--;
    return i;
}

/* The game's name, and under it the console it runs on. */
static void games_draw_text(void)
{
    char name[MAX_PATH];
    const char *title, *console;
    struct pf_caption cap;
    struct viewport *saved_vp;
    bool changed;

    if (global_settings.album_covers_show_album_name == ALBUM_NAME_HIDE)
        return;
    title = game_name(center_index, name, sizeof(name));
    console = console_name(games[center_index].console);
    saved_vp = carousel_text_begin();
    lcd_set_foreground(pf_fg_color);
    changed = carousel_caption_changed(center_index, 0);
    lcd_setfont(pf_bold_font);
    if (changed)
        set_scroll_line(title, PF_SCROLL_ALBUM);
    carousel_caption_layout(true, &cap);
    lcd_putsxy(get_scroll_line_offset(PF_SCROLL_ALBUM), cap.y1, title);
    lcd_setfont(screens[SCREEN_MAIN].getuifont());
    if (changed)
        set_scroll_line(console, PF_SCROLL_ARTIST);
    lcd_putsxy(get_scroll_line_offset(PF_SCROLL_ARTIST), cap.y2, console);
    carousel_text_end(saved_vp);
}

static void games_sort_noop(void)
{
}

static void games_set_initial(const char *selected_file)
{
    (void)selected_file;
    set_current_slide(s_last);
}

/* The Carousel settings menu Album Covers opens, acted on the same way. */
static int games_on_menu(void)
{
    int old_show_name = global_settings.album_covers_show_album_name;
    bool old_statusbar = global_settings.album_covers_statusbar;

    if (carousel_settings_menu() == MENU_ATTACHED_USB)
        return GO_TO_ROOT;
    if (global_settings.album_covers_show_album_name != old_show_name
        || global_settings.album_covers_statusbar != old_statusbar)
    {
        if (!carousel_reinit())
            return GO_TO_PREVIOUS;
    }
    carousel_refresh();
    return CAROUSEL_MENU_RELOADED;
}

/* ---- the game menu and its options ---------------------------------- */

static int s_menu_game;

static const char *option_name(int item, void *data, char *buf, size_t len)
{
    const struct game_opt *o = &game_opts(s_menu_game)[item];

    (void)data;
    snprintf(buf, len, "%s: %s", o->label,
             game_option_get(games[s_menu_game].id, o->key, o->dflt) ?
             str(LANG_ON) : str(LANG_OFF));
    return buf;
}

/* Select turns the highlighted option on or off; MENU goes back. True on
 * USB or a jump to the main menu. */
static bool options_menu(int g)
{
    const struct game_opt *opts = game_opts(g);
    struct simplelist_info info;
    char title[MAX_PATH];
    int count = 0, sel = 0;

    while (opts[count].key)
        count++;
    snprintf(title, sizeof(title), "%s", "Options");
    s_menu_game = g;
    while (1)
    {
        simplelist_info_init(&info, title, count, NULL);
        info.get_name = option_name;
        info.selection = sel;
        if (simplelist_show_list(&info))
            return true;
        action_wait_for_release();
        if (info.selection < 0)
            return false;
        sel = info.selection;
        game_option_set(games[g].id, opts[sel].key,
                        !game_option_get(games[g].id, opts[sel].key,
                                         opts[sel].dflt));
    }
}

static const char *game_menu_name(int item, void *data, char *buf,
                                  size_t len)
{
    (void)data;
    (void)buf;
    (void)len;
    if (item == 0)
        return games[s_menu_game].console == CONSOLE_NATIVE
               && !strcmp(games[s_menu_game].id, "wikipedia") ? "Open" : "Play";
    return "Options";
}

/* Select on a cover: Play, and Options where the game has any. MENU goes
 * back to the covers. */
static int games_enter(int index)
{
    char name[MAX_PATH];
    struct simplelist_info info;
    int sel = 0;

    while (1)
    {
        s_menu_game = index;
        simplelist_info_init(&info, (char *)game_name(index, name,
                                                      sizeof(name)),
                             game_opts(index) ? 2 : 1, NULL);
        info.get_name = game_menu_name;
        info.selection = sel;
        if (simplelist_show_list(&info))
            return GO_TO_ROOT;
        /* The press that closed the list is not over yet, and its release
         * would close whatever opens next as well. */
        action_wait_for_release();
        if (info.selection < 0)
            return CAROUSEL_MENU_STAY;
        if (info.selection == 0)
        {
            s_launch = index;
            return CAROUSEL_LAUNCH;
        }
        sel = info.selection;
        if (options_menu(index))
            return GO_TO_ROOT;
    }
}

static int games_play(int index)
{
    s_launch = index;
    return CAROUSEL_LAUNCH;
}

static struct carousel_model games_model = {
    .build_index = games_build_index,
    .count       = games_count,
    .art_key     = games_art_key,
    .enter       = games_enter,
    .jump_prev   = games_jump_prev,
    .jump_next   = games_jump_next,
    .draw_text   = games_draw_text,
    .sort_next   = games_sort_noop,
    .sort_prev   = games_sort_noop,
    .set_initial = games_set_initial,
    .on_menu     = games_on_menu,
    .slide_file  = games_slide_file,
    .play        = games_play,
    .owns_cache_version = false,
    .no_database = true,
    .keeps_activity = true,
    .title       = NULL,
};

/* ---- launching -------------------------------------------------------- */

static int launch(int g)
{
    const struct game *gm = &games[g];

    game_options_begin(gm->id);
    switch (gm->console)
    {
        case CONSOLE_PS1: return ps1_game_launch(gm->index);
        case CONSOLE_N64: return n64_game_launch(gm->index);
        case CONSOLE_PSP: return psp_game_launch(gm->index);
        default:          return native_games[gm->index].launch();
    }
}

int games_screen(void)
{
    int ret = GO_TO_PREVIOUS;

#ifdef SIMULATOR
    if (getenv("ROCKBOX_WIKI"))
        return wiki_screen();
#endif

    push_current_activity(ACTIVITY_GAMES);
    build_games();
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
            game_options_begin("undertale");
            undertale_screen();
            fprintf(stderr, "UNDERTALE: returned to Games\n");
        }
        if (getenv("UNDERTALE_RUN"))
            exit(0);
    }
    /* VIDEO_KEYS / VIDEO_SHOTS drive this screen the way they drive Video:
     * see screens/video/video_test.h. */
    video_test_open();
#endif
    prepare_covers();
    games_model.title = str(LANG_GAMES);

    while (1)
    {
        s_launch = -1;
        ret = carousel_run(&games_model, NULL);
        if (ret != CAROUSEL_LAUNCH || s_launch < 0)
            break;
        s_last = s_launch;
        if (launch(s_launch) == GO_TO_ROOT)
        {
            ret = GO_TO_ROOT;
            break;
        }
    }
    if (ret < 0)
        ret = GO_TO_PREVIOUS;

    pop_current_activity();
    return ret;
}
