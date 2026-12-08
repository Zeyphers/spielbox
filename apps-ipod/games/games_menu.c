/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Games: every game as a cover in the carousel the Album Covers screen
 * uses, the last played first. Select starts a
 * game, or pops up its panel (Play, Options) when it has options to set;
 * PLAY starts it straight away.
 *
 * Parts: the game list, covers (rendered once to .aat files the carousel
 * loads), the carousel model, the game panel and options, launching.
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
#include "system/strutil.h"
#include "widgets/list.h"
#include "input/action.h"
#include "system/shutdown.h"
#include "widgets/splash.h"
#include "metadata/art_cache.h"
#include "screens/covers/carousel.h"
#include "screens/covers/album_covers.h"
#include "skin/skin_engine.h"
#include "screens/video/video_test.h"
#include "games/games_menu.h"
#include "games/game_options.h"
#include "games/game_quit.h"
#include "games/games_test.h"
#include "screens/wiki/wiki.h"
#include "games/n64/n64.h"
#include "games/psp/psp.h"
#include "games/craft/craft.h"
#include "games/doom/doom_podbox.h"
#include "games/undertale/undertale.h"
#include "games/parashoot/parashoot.h"
#include "games/rockbox/rockbox_games.h"
#include "games/rockbox/roms.h"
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
        snprintf(fullpath, sizeof(fullpath), "shots/%s", filename);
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

#define GAMES_MAX   256
#define COVER       128             /* the carousel's slide size */
#define COVER_DIR   "/.rockbox/games/coverflow"
#define RECENT_FILE "/.rockbox/games/recent.txt"  /* game ids, last played first */
#define COVER_FORMAT 1              /* bump to render every cover again */

enum console {
    CONSOLE_NATIVE = 0,
    CONSOLE_N64,
    CONSOLE_PSP,
    CONSOLE_GB,
    CONSOLE_ZX,
    CONSOLE_CHIP8,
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
    { "fps", "Show FPS", false },
    { "log", "Debug log", false },
    { "credits", "Credits", true },
    { NULL, NULL, false },
};

static const struct game_opt opts_doom[] = {
    { "autorun", "Always run", true },
    { "fps", "Show FPS", false },
    { NULL, NULL, false },
};

static const struct game_opt opts_log[] = {
    { "log", "Debug log", false },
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
    { "DOOM", "doom", NULL, 0, 0, doom_screen, doom_cover_draw,
      opts_doom },
    { "Undertale", "undertale", NULL, 0, 0, undertale_screen,
      undertale_cover_draw, opts_undertale },
    { "Rockblox", "rockblox", NULL, 0, 0, rockblox_screen, NULL, NULL },
    { "Brickmania", "brickmania", NULL, 0, 0, brickmania_screen, NULL, NULL },
    { "Jewels", "jewels", NULL, 0, 0, jewels_screen, NULL, NULL },
    { "Solitaire", "solitaire", NULL, 0, 0, solitaire_screen, NULL, NULL },
    { "Sudoku", "sudoku", NULL, 0, 0, sudoku_screen, NULL, NULL },
    { "Minesweeper", "minesweeper", NULL, 0, 0, minesweeper_screen, NULL, NULL },
    { "2048", "2048", NULL, 0, 0, game2048_screen, NULL, NULL },
    { "Chessbox", "chessbox", NULL, 0, 0, chessbox_screen, NULL, NULL },
    { "Space Rocks", "spacerocks", NULL, 0, 0, spacerocks_screen, NULL, NULL },
    { "SuperDom", "superdom", NULL, 0, 0, superdom_screen, NULL, NULL },
    { "Pac-Man", "pacman", NULL, 0, 0, pacbox_screen, NULL, NULL },
    { "Parachute", "parachute", NULL, 0, 0, parashoot_screen,
      parashoot_cover_draw, NULL },
};

struct game
{
    signed char console;
    short index;                /* within that console's own list */
    char id[40];                /* stable: names its options and cover */
    char cover[16];             /* the .aat file's name, or "" */
    bool played;                /* listed in RECENT_FILE */
};

static struct game games[GAMES_MAX];
static int game_count;
static int s_launch = -1;       /* the game PLAY or Play chose */

static const char *game_name(int g, char *buf, size_t len)
{
    const struct game *gm = &games[g];

    switch (gm->console)
    {
        case CONSOLE_N64: return n64_game_name(gm->index, buf, len);
        case CONSOLE_PSP: return psp_game_name(gm->index, buf, len);
        case CONSOLE_GB:  return roms_name(ROMS_GB, gm->index, buf, len);
        case CONSOLE_ZX:  return roms_name(ROMS_ZX, gm->index, buf, len);
        case CONSOLE_CHIP8: return roms_name(ROMS_CHIP8, gm->index, buf, len);
        default:          return native_games[gm->index].title;
    }
}

static const char *console_name(int console)
{
    switch (console)
    {
        case CONSOLE_N64: return str(LANG_N64_GAMES);
        case CONSOLE_PSP: return str(LANG_PSP_GAMES);
        case CONSOLE_GB:  return str(LANG_GB_GAMES);
        case CONSOLE_ZX:  return str(LANG_ZX_GAMES);
        case CONSOLE_CHIP8: return str(LANG_CHIP8_GAMES);
        default:          return str(LANG_NATIVE_GAMES);
    }
}

static const struct game_opt *game_opts(int g)
{
    switch (games[g].console)
    {
        case CONSOLE_N64:
        case CONSOLE_PSP: return opts_log;
        case CONSOLE_GB:
        case CONSOLE_ZX:
        case CONSOLE_CHIP8: return NULL;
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
    /* PSP games need engine files no release ships, so their folder is
     * not made for the player: they list only once it is created. */
    mkdir(N64_DIR);
    n64_scan();
    psp_scan();
    roms_scan();

    game_count = 0;
    for (size_t i = 0; i < ARRAYLEN(native_games); i++)
    {
        struct game *gm = &games[game_count++];

        gm->console = CONSOLE_NATIVE;
        gm->index = i;
        gm->cover[0] = '\0';
        strlcpy(gm->id, native_games[i].id, sizeof(gm->id));
    }
    add_console(CONSOLE_N64, n64_game_count(), "n64-");
    add_console(CONSOLE_PSP, psp_game_count(), "psp-");
    add_console(CONSOLE_GB, roms_count(ROMS_GB), "gb-");
    add_console(CONSOLE_ZX, roms_count(ROMS_ZX), "zx-");
    add_console(CONSOLE_CHIP8, roms_count(ROMS_CHIP8), "chip8-");
}

/* ---- order -------------------------------------------------------------
 * The games played most recently come first, in RECENT_FILE's order. The
 * rest follow: the first three native games, N64, the ROMs (Game Boy, ZX,
 * Chip-8), the other native games, PSP. */

static int default_rank(const struct game *gm)
{
    switch (gm->console)
    {
        case CONSOLE_NATIVE: return gm->index < 3 ? 0 : 3;
        case CONSOLE_N64:    return 1;
        case CONSOLE_GB:
        case CONSOLE_ZX:
        case CONSOLE_CHIP8:  return 2;
        default:             return 5;
    }
}

static void order_games(void)
{
    static int key[GAMES_MAX];
    char line[sizeof(games[0].id)];
    int fd, n = 0;

    for (int g = 0; g < game_count; g++)
    {
        games[g].played = false;
        key[g] = GAMES_MAX + default_rank(&games[g]);
    }
    fd = open(RECENT_FILE, O_RDONLY);
    if (fd >= 0)
    {
        while (read_line(fd, line, sizeof(line)) > 0)
        {
            for (int g = 0; g < game_count; g++)
                if (!games[g].played && !strcmp(games[g].id, line))
                {
                    games[g].played = true;
                    key[g] = n++;
                    break;
                }
        }
        close(fd);
    }
    /* insertion sort: stable, so each group keeps its own order */
    for (int i = 1; i < game_count; i++)
    {
        struct game gm = games[i];
        int k = key[i], j = i;

        for (; j > 0 && key[j - 1] > k; j--)
        {
            games[j] = games[j - 1];
            key[j] = key[j - 1];
        }
        games[j] = gm;
        key[j] = k;
    }
}

/* Puts the game at the head of RECENT_FILE. The games are in that order
 * already, so the file is the played ones as they stand, this one first. */
static void mark_played(int g)
{
    int fd = open(RECENT_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0666);

    if (fd < 0)
        return;
    fdprintf(fd, "%s\n", games[g].id);
    for (int i = 0; i < game_count; i++)
        if (i != g && games[i].played)
            fdprintf(fd, "%s\n", games[i].id);
    close(fd);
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
        case CONSOLE_N64: return n64_game_cover(gm->index, path, len);
        case CONSOLE_PSP: return psp_game_cover(gm->index, path, len);
        case CONSOLE_GB:  return roms_cover(ROMS_GB, gm->index, path, len);
        case CONSOLE_ZX:  return roms_cover(ROMS_ZX, gm->index, path, len);
        case CONSOLE_CHIP8: return roms_cover(ROMS_CHIP8, gm->index, path, len);
        default:          return native_jpeg(gm->index, path, len);
    }
}

static unsigned int console_colour(int console)
{
    switch (console)
    {
        case CONSOLE_N64: return LCD_RGBPACK(0x23, 0x95, 0x5a);
        case CONSOLE_PSP: return LCD_RGBPACK(0x4b, 0x56, 0x62);
        case CONSOLE_GB:  return LCD_RGBPACK(0x8b, 0xac, 0x0f);
        case CONSOLE_ZX:  return LCD_RGBPACK(0x2b, 0x2b, 0x2b);
        case CONSOLE_CHIP8: return LCD_RGBPACK(0x3a, 0x5f, 0xa0);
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
    set_current_slide(0);       /* the last game played */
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

/* ---- the game panel ------------------------------------------------------
 * Select on a game with options opens a panel over the covers: the
 * cover on the left, the title and console beside it, then Play and
 * Options. Options opens in the same panel, each setting with its value;
 * Select turns one on or off. Prev goes back a step, MENU to the main menu
 * and PLAY starts the game, from either view. A game without options has
 * no panel: Select starts it. */

#define PANEL_PAD    8

static fb_data *s_panel_cover;  /* the game's cover, row-major, or NULL */
#define PANEL_OPTS_MAX 8
static bool s_opt_on[PANEL_OPTS_MAX];   /* the game's options, read on open */

/* The cover's .aat (column-major) into pix, row-major; s_panel_cover is
 * pix once it has all of it. */
static void load_panel_cover(int g, fb_data *pix)
{
    char path[MAX_PATH];
    struct art_cache_header hdr;
    fb_data col[COVER];
    int fd;

    s_panel_cover = NULL;
    if (!pix || !games_slide_file(g, path, sizeof(path)))
        return;
    fd = open(path, O_RDONLY);
    if (fd < 0)
        return;
    if (read(fd, &hdr, sizeof(hdr)) == sizeof(hdr) && hdr.width == COVER
        && hdr.height == COVER && hdr.layout == AA_COLUMNS)
    {
        int x;

        for (x = 0; x < COVER; x++)
        {
            if (read(fd, col, sizeof(col)) != (ssize_t)sizeof(col))
                break;
            for (int y = 0; y < COVER; y++)
                pix[y * COVER + x] = col[y];
        }
        if (x == COVER)
            s_panel_cover = pix;
    }
    close(fd);
}

/* One row: the label, and the value on the right if there is one. */
static void panel_row(int x, int y, int w, int h, const char *label,
                      const char *value, bool selected)
{
    int tw, th;

    if (selected)
    {
        lcd_set_foreground(global_settings.lss_color);
        lcd_fillrect(x, y, w, h);
        lcd_set_foreground(global_settings.lst_color);
    }
    else
    {
        lcd_set_foreground(LCD_RGBPACK(0x2a, 0x2d, 0x34));
        lcd_fillrect(x, y, w, h);
        lcd_set_foreground(LCD_WHITE);
    }
    lcd_set_drawmode(DRMODE_FG);
    lcd_getstringsize(label, &tw, &th);
    lcd_putsxy(x + 6, y + (h - th) / 2, label);
    if (value)
    {
        lcd_getstringsize(value, &tw, &th);
        lcd_putsxy(x + w - 6 - tw, y + (h - th) / 2, value);
    }
    lcd_set_drawmode(DRMODE_SOLID);
}

static int option_count(int g)
{
    const struct game_opt *opts = game_opts(g);
    int n = 0;

    while (opts && opts[n].key && n < PANEL_OPTS_MAX)
        n++;
    return n;
}

static void draw_panel(int g, bool options, int sel)
{
    const struct game_opt *opts = game_opts(g);
    struct viewport ui, panel, text;
    char name[MAX_PATH];
    int ui_h, bold_h, row_h, y, cover_x, cover_y, count = 0;

    /* All of the screen under the status bar, edge to edge: the theme's own
     * area is inset, and the covers drew to the edges, so anything narrower
     * leaves strips of them for the status bar to repaint bit by bit. */
    viewport_set_defaults(&ui, SCREEN_MAIN);
    panel = ui;
    panel.x = 0;
    panel.width = LCD_WIDTH;
    panel.height = LCD_HEIGHT - panel.y;
    lcd_set_viewport(&panel);
    lcd_set_background(LCD_RGBPACK(0x12, 0x13, 0x17));
    lcd_clear_viewport();

    cover_x = PANEL_PAD;
    cover_y = (panel.height - COVER) / 2;
    if (cover_y < PANEL_PAD)
        cover_y = PANEL_PAD;
    if (s_panel_cover)
        lcd_bitmap(s_panel_cover, cover_x, cover_y, COVER, COVER);

    /* The text column, its own viewport so a long title is clipped. */
    text = panel;
    text.x += cover_x + COVER + PANEL_PAD;
    text.y += PANEL_PAD;
    text.width = panel.width - (cover_x + COVER + 2 * PANEL_PAD);
    text.height = panel.height - 2 * PANEL_PAD;
    lcd_set_viewport(&text);
    lcd_set_background(LCD_RGBPACK(0x12, 0x13, 0x17));

    ui_h = font_get(screens[SCREEN_MAIN].getuifont())->height;
    bold_h = font_get(font_get_ui_bold())->height;
    row_h = ui_h + 8;
    y = 0;
    lcd_set_drawmode(DRMODE_FG);
    lcd_setfont(font_get_ui_bold());
    lcd_set_foreground(LCD_WHITE);
    lcd_putsxy(0, y, options ? "Options" : game_name(g, name, sizeof(name)));
    y += bold_h + 2;
    lcd_setfont(screens[SCREEN_MAIN].getuifont());
    lcd_set_foreground(LCD_RGBPACK(0x9a, 0xa1, 0xad));
    lcd_putsxy(0, y, options ? game_name(g, name, sizeof(name))
                             : console_name(games[g].console));
    y += ui_h + 10;
    lcd_set_drawmode(DRMODE_SOLID);

    if (options)
    {
        while (opts[count].key)
        {
            const struct game_opt *o = &opts[count];
            bool on = s_opt_on[count];

            panel_row(0, y, text.width, row_h, o->label,
                      on ? str(LANG_ON) : str(LANG_OFF), sel == count);
            y += row_h + 3;
            count++;
        }
    }
    else
    {
        panel_row(0, y, text.width, row_h, "Play", NULL, sel == 0);
        y += row_h + 3;
        if (option_count(g))
            panel_row(0, y, text.width, row_h, "Options", ">", sel == 1);
    }
    /* The whole screen: the status bar's own flush is held while the panel
     * is open, so this one carries the bar too. */
    lcd_set_viewport(NULL);
    lcd_update();
}

/* For the test log: microseconds, or ticks on the simulator. */
static unsigned long panel_us(void)
{
#ifdef SIMULATOR
    return (unsigned long)current_tick * (1000000 / HZ);
#else
    return USEC_TIMER;
#endif
}

/* The panel for game g: CAROUSEL_LAUNCH, CAROUSEL_MENU_STAY or GO_TO_ROOT. */
static int game_panel(int g)
{
    bool options = false;
    int sel = 0, main_sel = 0, ret;
    int handle = core_alloc(COVER * COVER * sizeof(fb_data));

    /* Pinned while the panel is open: the cover is read in pieces and
     * drawn on every redraw. */
    load_panel_cover(g, handle > 0 ? core_get_data_pinned(handle) : NULL);
    /* Read once: the file is on the disk, and the panel redraws on every
     * turn of the wheel. */
    for (int i = 0; i < option_count(g); i++)
        s_opt_on[i] = game_option_get(games[g].id, game_opts(g)[i].key,
                                      game_opts(g)[i].dflt);
    action_wait_for_release();
    /* A full repaint of the status bar (the disk going idle, colours fading
     * to the new cover) clears all of the screen below it too: held, it
     * reaches the display only under the panel's next redraw. */
    skin_inhibit_flush(true);
    while (1)
    {
        int count = options ? option_count(g) : (option_count(g) ? 2 : 1);
        unsigned long t0 = panel_us();
        int action;

        draw_panel(g, options, sel);
        games_test_log("panel %s sel %d drawn in %lu us\n",
                       options ? "options" : "main", sel, panel_us() - t0);
        action = get_action(CONTEXT_TREE, HZ);
        if (action != ACTION_NONE)
            games_test_log("panel action %d\n", action);
        switch (action)
        {
            case ACTION_STD_NEXT:
            case ACTION_STD_NEXTREPEAT:
                if (sel < count - 1)
                    sel++;
                break;
            case ACTION_STD_PREV:
            case ACTION_STD_PREVREPEAT:
                if (sel > 0)
                    sel--;
                break;
            case ACTION_STD_OK:
                if (options)
                {
                    const struct game_opt *o = &game_opts(g)[sel];

                    s_opt_on[sel] = !s_opt_on[sel];
                    game_option_set(games[g].id, o->key, s_opt_on[sel]);
                }
                else if (sel == 0)
                {
                    ret = CAROUSEL_LAUNCH;
                    goto out;
                }
                else
                {
                    options = true;
                    main_sel = sel;
                    sel = 0;
                }
                break;
            case ACTION_TREE_WPS:
                ret = CAROUSEL_LAUNCH;
                goto out;
            case ACTION_STD_CANCEL:
                if (options)
                {
                    options = false;
                    sel = main_sel;
                    break;
                }
                ret = CAROUSEL_MENU_STAY;
                goto out;
            case ACTION_STD_MENU:
                ret = GO_TO_ROOT;
                goto out;
            default:
                if (default_event_handler(action) == SYS_USB_CONNECTED)
                {
                    ret = GO_TO_ROOT;
                    goto out;
                }
                break;
        }
    }
out:
    /* The press that closed the panel is not over yet, and its release
     * would act on whatever comes next as well. */
    action_wait_for_release();
    s_panel_cover = NULL;
    if (handle > 0)
    {
        core_unpin(handle);
        core_free(handle);
    }
    /* A launch keeps the flush held: launch() releases it. */
    skin_inhibit_flush(ret == CAROUSEL_LAUNCH);
    if (ret == CAROUSEL_LAUNCH)
        s_launch = g;
    return ret;
}

/* Select on a cover: the game's panel. PLAY starts it straight away. */
static int games_enter(int index)
{
    return game_panel(index);
}

static int games_play(int index)
{
    s_launch = index;
    skin_inhibit_flush(true);   /* released by launch() */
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

static int launch_game(int g)
{
    const struct game *gm = &games[g];

    switch (gm->console)
    {
        case CONSOLE_N64: return n64_game_launch(gm->index);
        case CONSOLE_PSP: return psp_game_launch(gm->index);
        case CONSOLE_GB:  return roms_launch(ROMS_GB, gm->index);
        case CONSOLE_ZX:  return roms_launch(ROMS_ZX, gm->index);
        case CONSOLE_CHIP8: return roms_launch(ROMS_CHIP8, gm->index);
        default:          return native_games[gm->index].launch();
    }
}

/* The carousel gives the theme back as it closes, and the theme repaints its
 * menu at once: on the display that is a flash of the menu before the game.
 * So the flush is held from the moment PLAY is chosen until the theme is off
 * again, which drops the repaint unshown. */
static int launch(int g)
{
    int ret;

    FOR_NB_SCREENS(i)
        viewportmanager_theme_enable(i, false, NULL);
    skin_inhibit_flush(false);
    game_options_begin(games[g].id);
    game_quit_arm();
    ret = launch_game(g);
    game_quit_disarm();
    FOR_NB_SCREENS(i)
        viewportmanager_theme_undo(i, false);
    return ret;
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
    if (getenv("ROCKBOX_AUTO_PARASHOOT") || getenv("ROCKBOX_AUTO_PARACHUTE"))
    {
        game_options_begin("parachute");
        parashoot_screen();
        fprintf(stderr, "PARASHOOT: returned to Games\n");
        if (getenv("PARASHOOT_RUN") || getenv("PARACHUTE_RUN"))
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
    order_games();
    prepare_covers();
    games_model.title = str(LANG_GAMES);

    while (1)
    {
        s_launch = -1;
        ret = carousel_run(&games_model, NULL);
        if (ret != CAROUSEL_LAUNCH || s_launch < 0)
            break;
        mark_played(s_launch);
        if (launch(s_launch) == GO_TO_ROOT)
        {
            ret = GO_TO_ROOT;
            break;
        }
        order_games();              /* it is first now */
    }
    if (ret < 0)
        ret = GO_TO_PREVIOUS;

    pop_current_activity();
    return ret;
}
