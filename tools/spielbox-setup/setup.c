/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Spielbox setup: puts the player's own copy of Undertale on an iPod running
 * Spielbox. It finds the game (Steam on macOS, Windows and Linux, GOG on
 * Windows, else a folder the player picks), finds the iPod (a drive with a
 * .rockbox folder), copies the data file and music to /Undertale, and builds
 * /Undertale/cache with the firmware's own renderer, since the iPod has too
 * little memory to decode the largest texture pages itself. Last it fetches
 * Undertale's and DOOM's store art for the Games carousel. It also converts
 * videos for the iPod's Video screen, with ffmpeg.
 *
 *   spielbox-setup [--dry-run] [undertale-folder [ipod-folder]]
 *   spielbox-setup videos [file-or-folder...]
 *
 * With no arguments it asks which of the two to do. --dry-run reports what
 * it found and writes nothing.
 ****************************************************************************/

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#define make_dir(p) _mkdir(p)
#else
#include <unistd.h>
#define make_dir(p) mkdir((p), 0777)
#endif

#include "ut_audio.h"
#include "ut_engine.h"
#include "stb_image.h"
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb_image_write.h"

#define PATH_MAX_LEN 1024
/* The engine's heap limit here (shim/heap_system.c): a 2048x2048 page
 * decodes through a 16 MB RGBA temporary. */
#define POOL_BYTES (128u * 1024u * 1024u)

/* ---- What the engine expects of its host. Setup runs no game, so most of
 * these do nothing. */
volatile uint32_t ut_sim_buttons;
volatile int ut_sim_owned;
volatile int ut_frames;
static int s_pages;
static bool s_cache_failed;
static bool s_verbose;

uint64_t ut_now_us(void) { return (uint64_t)clock() * 1000000u / CLOCKS_PER_SEC; }
uint32_t ut_usec(void) { return (uint32_t)ut_now_us(); }
void ut_sleep_us(uint32_t us) { (void)us; }
void ut_yield(void) { }
bool game_quit_requested(void) { return false; }
/* The engine replaces exit() with a call to this, so setup leaves by
 * _Exit, which it does not replace. */
void ut_thread_exit(void) { fflush(NULL); _Exit(0); }
void ut_log_flush(void) { }
uint32_t ut_buttons(void) { return 0; }
void ut_present_frame(const uint16_t *fb, int w, int h) { (void)fb; (void)w; (void)h; }
bool ut_audio_output_open(void) { return true; }
void ut_audio_output_start(const void *data, size_t size) { (void)data; (void)size; }
void ut_audio_output_stop(void) { }
void ut_audio_output_pause(bool paused) { (void)paused; }

void ut_log(const char *fmt, ...)
{
    char line[1024];
    const char *hit;
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    /* A freshly decoded page is written twice, so count by page number. */
    if ((hit = strstr(line, "Cached TXTR page ")) &&
        atoi(hit + 17) + 1 > s_pages)
        printf("\r  Texture pages built: %d", s_pages = atoi(hit + 17) + 1);
    if (strstr(line, "Cannot write texture cache") ||
        strstr(line, "Cannot create texture cache"))
        s_cache_failed = true;
    if (s_verbose || s_cache_failed)
        fputs(line, stderr);
}

/* ---- Small file helpers ---- */

static bool is_dir(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
}

static long long file_size(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && !S_ISDIR(st.st_mode) ? (long long)st.st_size : -1;
}

static void join(char *out, const char *a, const char *b)
{
    size_t n = strlen(a);
    bool sep = n && (a[n - 1] == '/' || a[n - 1] == '\\');
#ifdef _WIN32
    snprintf(out, PATH_MAX_LEN, "%s%s%s", a, sep ? "" : "\\", b);
#else
    snprintf(out, PATH_MAX_LEN, "%s%s%s", a, sep ? "" : "/", b);
#endif
}

static bool ends_with(const char *s, const char *tail)
{
    size_t n = strlen(s), m = strlen(tail);
    return n >= m && strcmp(s + n - m, tail) == 0;
}

static bool copy_file(const char *from, const char *to)
{
    static char buf[1 << 20];
    char tmp[PATH_MAX_LEN];
    FILE *in, *out;
    size_t n;
    bool ok = true;

    snprintf(tmp, sizeof(tmp), "%s.part", to);
    if (!(in = fopen(from, "rb")))
        return false;
    if (!(out = fopen(tmp, "wb")))
    {
        fclose(in);
        return false;
    }
    while (ok && (n = fread(buf, 1, sizeof(buf), in)) > 0)
        ok = fwrite(buf, 1, n, out) == n;
    ok = !ferror(in) && ok;
    fclose(in);
    ok = fclose(out) == 0 && ok;
    remove(to);
    if (ok && rename(tmp, to) == 0)
        return true;
    remove(tmp);
    return false;
}

/* Trims a typed or dragged-in path: quotes, trailing spaces and newline, and
 * the backslash-escaped spaces a macOS or Linux terminal adds. */
static void clean_path(char *p)
{
    char *r = p, *w = p;
    size_t n;

    while (isspace((unsigned char)*r) || *r == '"' || *r == '\'')
        r++;
    for (; *r; r++)
    {
#ifndef _WIN32
        if (*r == '\\' && r[1])
            r++;
#endif
        *w++ = *r;
    }
    *w = '\0';
    n = strlen(p);
    while (n && (isspace((unsigned char)p[n - 1]) || p[n - 1] == '"' ||
                 p[n - 1] == '\''))
        p[--n] = '\0';
    if (n > 1 && (p[n - 1] == '/' || p[n - 1] == '\\'))
        p[--n] = '\0';
}

static bool ask_line(char *out, size_t len)
{
    if (!fgets(out, (int)len, stdin))
        return false;
    clean_path(out);
    return out[0] != '\0';
}

/* The system's own folder picker, or false where there is none. */
static bool pick_folder(const char *prompt, char *out)
{
    char cmd[512];
    FILE *p;

#if defined(__APPLE__)
    snprintf(cmd, sizeof(cmd),
             "osascript -e 'POSIX path of (choose folder with prompt \"%s\")' "
             "2>/dev/null", prompt);
#elif defined(_WIN32)
    snprintf(cmd, sizeof(cmd),
             "powershell -NoProfile -Command \"Add-Type -AssemblyName "
             "System.Windows.Forms; $d = New-Object "
             "System.Windows.Forms.FolderBrowserDialog; $d.Description = '%s'; "
             "if ($d.ShowDialog() -eq 'OK') { $d.SelectedPath }\"", prompt);
#else
    snprintf(cmd, sizeof(cmd),
             "zenity --file-selection --directory --title=\"%s\" 2>/dev/null",
             prompt);
#endif
    if (!(p = popen(cmd, "r")))
        return false;
    out[0] = '\0';
    if (!fgets(out, PATH_MAX_LEN, p))
        out[0] = '\0';
    pclose(p);
    clean_path(out);
    return out[0] != '\0';
}

static bool ask_folder(const char *what, char *out)
{
    printf("\nCould not find %s on its own.\n", what);
    if (pick_folder(what, out) && is_dir(out))
        return true;
    printf("Drag the folder onto this window (or type its path), then press "
           "Enter:\n> ");
    fflush(stdout);
    return ask_line(out, PATH_MAX_LEN) && is_dir(out);
}

/* ---- Finding the game ---- */

static const char *const data_names[] = { "game.ios", "data.win", "game.unx" };

/* The game folder inside dir: dir itself, a Mac app bundle's Resources, or
 * the Linux build's assets folder. */
static bool game_folder(const char *dir, char *out, char *data_out)
{
    static const char *const subs[] =
    {
        "", "UNDERTALE.app/Contents/Resources", "Contents/Resources", "assets"
    };
    char base[PATH_MAX_LEN];

    for (size_t s = 0; s < sizeof(subs) / sizeof(*subs); s++)
    {
        if (*subs[s])
            join(base, dir, subs[s]);
        else
            snprintf(base, sizeof(base), "%s", dir);
        for (size_t i = 0; i < sizeof(data_names) / sizeof(*data_names); i++)
        {
            join(data_out, base, data_names[i]);
            if (file_size(data_out) > 0)
            {
                snprintf(out, PATH_MAX_LEN, "%s", base);
                return true;
            }
        }
    }
    return false;
}

/* Steam roots for this system, then every library libraryfolders.vdf
 * names under them. */
static int steam_libraries(char libs[][PATH_MAX_LEN], int max)
{
    char roots[4][PATH_MAX_LEN];
    int nroots = 0, n = 0;

#if defined(__APPLE__)
    const char *home = getenv("HOME");

    if (home)
        join(roots[nroots++], home, "Library/Application Support/Steam");
#elif defined(_WIN32)
    const char *pf = getenv("ProgramFiles(x86)");
    snprintf(roots[nroots++], PATH_MAX_LEN, "%s\\Steam",
             pf ? pf : "C:\\Program Files (x86)");
    snprintf(roots[nroots++], PATH_MAX_LEN, "C:\\Program Files\\Steam");
#else
    const char *home = getenv("HOME");

    if (home)
    {
        join(roots[nroots++], home, ".steam/steam");
        join(roots[nroots++], home, ".local/share/Steam");
        join(roots[nroots++], home,
             ".var/app/com.valvesoftware.Steam/.local/share/Steam");
    }
#endif
    for (int r = 0; r < nroots && n < max; r++)
    {
        char vdf[PATH_MAX_LEN], line[PATH_MAX_LEN];
        FILE *f;

        snprintf(libs[n++], PATH_MAX_LEN, "%s", roots[r]);
        join(vdf, roots[r], "steamapps/libraryfolders.vdf");
        if (!(f = fopen(vdf, "r")))
            continue;
        while (n < max && fgets(line, sizeof(line), f))
        {
            char *k = strstr(line, "\"path\""), *v, *e, *r, *w;

            if (!k || !(v = strchr(k + 6, '"')) || !(e = strrchr(v + 1, '"')))
                continue;
            *e = '\0';
            /* VDF escapes backslashes in Windows paths. */
            for (r = w = v + 1; *r; r++)
            {
                if (*r == '\\' && r[1] == '\\')
                    r++;
                *w++ = *r;
            }
            *w = '\0';
            snprintf(libs[n++], PATH_MAX_LEN, "%s", v + 1);
        }
        fclose(f);
    }
    return n;
}

static bool find_game(char *dir, char *data)
{
    char libs[24][PATH_MAX_LEN], cand[PATH_MAX_LEN];
    int n = steam_libraries(libs, 24);

    for (int i = 0; i < n; i++)
    {
        join(cand, libs[i], "steamapps/common/Undertale");
        if (game_folder(cand, dir, data))
            return true;
    }
#ifdef _WIN32
    {
        static const char *const gog[] =
        {
            "C:\\GOG Games\\Undertale",
            "C:\\Program Files (x86)\\GOG Galaxy\\Games\\Undertale",
            "C:\\Program Files (x86)\\GOG.com\\Undertale",
        };
        for (size_t i = 0; i < sizeof(gog) / sizeof(*gog); i++)
            if (game_folder(gog[i], dir, data))
                return true;
    }
#endif
    return false;
}

/* ---- Finding the iPod ---- */

static bool is_rockbox_drive(const char *dir)
{
    char p[PATH_MAX_LEN];
    join(p, dir, ".rockbox");
    return is_dir(p);
}

static int find_ipods(char found[][PATH_MAX_LEN], int max)
{
    int n = 0;
#ifdef _WIN32
    for (char d = 'A'; d <= 'Z' && n < max; d++)
    {
        char root[4] = { d, ':', '\\', 0 };
        if (is_rockbox_drive(root))
            snprintf(found[n++], PATH_MAX_LEN, "%s", root);
    }
#else
    char bases[4][PATH_MAX_LEN];
    int nb = 0;

#ifdef __APPLE__
    snprintf(bases[nb++], PATH_MAX_LEN, "/Volumes");
#else
    const char *user = getenv("USER");

    if (user)
    {
        snprintf(bases[nb++], PATH_MAX_LEN, "/media/%s", user);
        snprintf(bases[nb++], PATH_MAX_LEN, "/run/media/%s", user);
    }
    snprintf(bases[nb++], PATH_MAX_LEN, "/media");
    snprintf(bases[nb++], PATH_MAX_LEN, "/mnt");
#endif
    for (int b = 0; b < nb; b++)
    {
        DIR *d = opendir(bases[b]);
        struct dirent *e;

        if (!d)
            continue;
        while (n < max && (e = readdir(d)))
        {
            char p[PATH_MAX_LEN];

            if (e->d_name[0] == '.')
                continue;
            join(p, bases[b], e->d_name);
            if (is_rockbox_drive(p))
                snprintf(found[n++], PATH_MAX_LEN, "%s", p);
        }
        closedir(d);
    }
#endif
    return n;
}

static bool choose_ipod(char *out)
{
    char found[8][PATH_MAX_LEN], line[16];
    int n = find_ipods(found, 8);

    if (n == 1)
    {
        snprintf(out, PATH_MAX_LEN, "%s", found[0]);
        return true;
    }
    if (n > 1)
    {
        printf("\nMore than one Rockbox player is connected:\n");
        for (int i = 0; i < n; i++)
            printf("  %d. %s\n", i + 1, found[i]);
        printf("Which one? ");
        fflush(stdout);
        if (fgets(line, sizeof(line), stdin) && atoi(line) >= 1 &&
            atoi(line) <= n)
        {
            snprintf(out, PATH_MAX_LEN, "%s", found[atoi(line) - 1]);
            return true;
        }
        return false;
    }
    return ask_folder("your iPod (the drive with a .rockbox folder)", out) &&
           is_rockbox_drive(out);
}

/* ---- The work ---- */

/* The GameMaker bytecode version: Cinnamon runs 16 and 17. */
static int bytecode_version(const char *data)
{
    unsigned char h[18];
    FILE *f = fopen(data, "rb");
    size_t n = f ? fread(h, 1, sizeof(h), f) : 0;

    if (f)
        fclose(f);
    if (n < sizeof(h) || memcmp(h, "FORM", 4) || memcmp(h + 8, "GEN8", 4))
        return -1;
    return h[17];
}

/* ---- Cover art: each game's store picture, downloaded rather than shipped
 * and cut square at the carousel's size. A crop is in fractions of the
 * picture's width; y < 0 centres it. */
#define COVER_SIDE 128

struct cover
{
    const char *id, *name, *url;
    float x, y, side;
};

static const struct cover covers[] = {
    { "undertale", "Undertale", "https://cdn.cloudflare.steamstatic.com/"
      "steam/apps/391540/library_600x900.jpg", 0.0f, -1.0f, 1.0f },
    /* The original DOOM's box art, the left half of the DOOM + DOOM II
     * capsule, inside its red frame. */
    { "doom", "DOOM", "https://cdn.cloudflare.steamstatic.com/"
      "steam/apps/2280/capsule_616x353.jpg", 14 / 616.0f, 6 / 616.0f,
      274 / 616.0f },
};

static void write_to_file(void *file, void *data, int size)
{
    fwrite(data, 1, (size_t)size, file);
}

/* The square at `crop` of the JPEG at `path`, averaged down to COVER_SIDE
 * and written over `path`. */
static bool make_cover(const char *path, const struct cover *c,
                       const char *out)
{
    static unsigned char sq[COVER_SIDE * COVER_SIDE * 3];
    unsigned char *file, *img;
    long long n = file_size(path);
    int w, h, ch, side, x0, y0;
    FILE *f;
    bool ok;

    if (n <= 0 || !(file = malloc((size_t)n)) || !(f = fopen(path, "rb")))
        return false;
    ok = fread(file, 1, (size_t)n, f) == (size_t)n;
    fclose(f);
    img = ok ? stbi_load_from_memory(file, (int)n, &w, &h, &ch, 3) : NULL;
    free(file);
    if (!img)
        return false;
    side = (int)(c->side * w);
    x0 = (int)(c->x * w);
    y0 = c->y < 0 ? (h - side) / 2 : (int)(c->y * w);
    ok = side >= COVER_SIDE && x0 >= 0 && y0 >= 0 && x0 + side <= w &&
         y0 + side <= h;
    for (int oy = 0; ok && oy < COVER_SIDE; oy++)
        for (int ox = 0; ox < COVER_SIDE; ox++)
        {
            int ya = y0 + oy * side / COVER_SIDE;
            int yb = y0 + (oy + 1) * side / COVER_SIDE;
            int xa = x0 + ox * side / COVER_SIDE;
            int xb = x0 + (ox + 1) * side / COVER_SIDE;
            unsigned sum[3] = { 0, 0, 0 }, cnt = (unsigned)((yb - ya) * (xb - xa));

            for (int y = ya; y < yb; y++)
                for (int x = xa; x < xb; x++)
                    for (int k = 0; k < 3; k++)
                        sum[k] += img[(y * w + x) * 3 + k];
            for (int k = 0; k < 3; k++)
                sq[(oy * COVER_SIDE + ox) * 3 + k] =
                    (unsigned char)((sum[k] + cnt / 2) / cnt);
        }
    stbi_image_free(img);
    if (!ok || !(f = fopen(out, "wb")))
        return false;
    ok = stbi_write_jpg_to_func(write_to_file, f, COVER_SIDE, COVER_SIDE, 3,
                                sq, 90) != 0;
    return fclose(f) == 0 && ok;
}

/* /Games/covers/<id>.jpg, which the carousel shows ahead of the picture it
 * draws from the game's own files. A cover already there is the player's,
 * and stays. */
static void fetch_covers(const char *ipod)
{
    char dir[PATH_MAX_LEN], out[PATH_MAX_LEN], tmp[PATH_MAX_LEN];
    char cmd[3 * PATH_MAX_LEN];

    join(tmp, ipod, "Games");
    make_dir(tmp);
    join(dir, tmp, "covers");
    make_dir(dir);
    printf("\nFetching cover art for the Games menu ...\n");
    for (size_t i = 0; i < sizeof(covers) / sizeof(covers[0]); i++)
    {
        const struct cover *c = &covers[i];

        snprintf(tmp, sizeof(tmp), "%s.jpg", c->id);
        join(out, dir, tmp);
        if (file_size(out) > 0)
        {
            printf("  %-10s already has a cover, kept\n", c->name);
            continue;
        }
        snprintf(tmp, sizeof(tmp), "%s.download", out);
        /* curl ships with macOS, Windows 10 and later, and most Linux. */
        snprintf(cmd, sizeof(cmd), "curl -fsSL --max-time 30 -o \"%s\" \"%s\"",
                 tmp, c->url);
        if (system(cmd) == 0 && make_cover(tmp, c, out))
            printf("  %-10s %s\n", c->name, out);
        else
        {
            remove(out);
            printf("  %-10s could not download its cover; the game's own "
                   "picture is used\n", c->name);
        }
        remove(tmp);
    }
}

static void finish(int code)
{
    printf("\nPress Enter to close.");
    fflush(stdout);
    getchar();
    fflush(NULL);
    _Exit(code);
}

/* ---- Videos: anything ffmpeg can read, converted to the MPEG the iPod's
 * Video screen plays and written to /Video. ffmpeg is the player's own if
 * this computer has one, else a build downloaded once into tool_dir(). */

#define VIDEO_MAX 256

#ifdef _WIN32
#define NO_OUTPUT " >NUL 2>&1"
#define FFMPEG_EXE "ffmpeg.exe"
#define FFMPEG_URL "https://www.gyan.dev/ffmpeg/builds/ffmpeg-release-essentials.zip"
#define FFMPEG_MB 120
#else
#define NO_OUTPUT " >/dev/null 2>&1"
#define FFMPEG_EXE "ffmpeg"
#define RIEDL "https://ffmpeg.martin-riedl.de/redirect/latest/"
#if defined(__APPLE__) && defined(__aarch64__)
#define FFMPEG_URL RIEDL "macos/arm64/release/ffmpeg.zip"
#elif defined(__APPLE__)
#define FFMPEG_URL RIEDL "macos/amd64/release/ffmpeg.zip"
#elif defined(__aarch64__)
#define FFMPEG_URL RIEDL "linux/arm64/release/ffmpeg.zip"
#else
#define FFMPEG_URL RIEDL "linux/amd64/release/ffmpeg.zip"
#endif
#define FFMPEG_MB 35
#endif

static const char *const video_exts[] = {
    ".mp4", ".m4v", ".mov", ".mkv", ".avi", ".wmv", ".webm", ".flv", ".mpg",
    ".mpeg", ".ts", ".mts", ".m2ts", ".3gp", ".ogv", ".vob", ".divx",
};

static char s_ffmpeg[PATH_MAX_LEN];

/* `s` quoted for the shell system() runs: single quotes on macOS and Linux,
 * double quotes on Windows, where no file name can hold one. */
static void quote(char *out, size_t len, const char *s)
{
#ifdef _WIN32
    snprintf(out, len, "\"%s\"", s);
#else
    size_t n = 0;

    out[n++] = '\'';
    for (; *s && n + 5 < len; s++)
        if (*s == '\'')
            n += (size_t)snprintf(out + n, len - n, "'\\''");
        else
            out[n++] = *s;
    out[n++] = '\'';
    out[n] = '\0';
#endif
}

static int run(const char *cmd)
{
#ifdef _WIN32
    /* cmd.exe drops the first and last quote of a line that starts with
     * one, so the whole line is quoted once more. */
    char line[4 * PATH_MAX_LEN];

    snprintf(line, sizeof(line), "\"%s\"", cmd);
    return system(line);
#else
    return system(cmd);
#endif
}

static bool is_video(const char *name)
{
    const char *ext = strrchr(name, '.');

    for (size_t i = 0; ext && i < sizeof(video_exts) / sizeof(video_exts[0]); i++)
    {
        const char *a = ext, *b = video_exts[i];

        while (*a && tolower((unsigned char)*a) == *b)
            a++, b++;
        if (!*a && !*b)
            return true;
    }
    return false;
}

static void make_dirs(const char *path)
{
    char p[PATH_MAX_LEN];

    snprintf(p, sizeof(p), "%s", path);
    for (char *c = p + 1; *c; c++)
        if (*c == '/' || *c == '\\')
        {
            char keep = *c;

            *c = '\0';
            make_dir(p);
            *c = keep;
        }
    make_dir(p);
}

/* Where a downloaded ffmpeg is kept between runs. */
static void tool_dir(char *out)
{
#ifdef _WIN32
    const char *base = getenv("LOCALAPPDATA");

    join(out, base ? base : ".", "Spielbox");
#elif defined(__APPLE__)
    snprintf(out, PATH_MAX_LEN, "%s/Library/Application Support/Spielbox",
             getenv("HOME") ? getenv("HOME") : ".");
#else
    snprintf(out, PATH_MAX_LEN, "%s/.local/share/spielbox",
             getenv("HOME") ? getenv("HOME") : ".");
#endif
}

static bool find_file(const char *dir, const char *name, char *out, int depth)
{
    DIR *d = opendir(dir);
    struct dirent *e;
    bool found = false;

    if (!d)
        return false;
    while (!found && (e = readdir(d)))
    {
        char p[PATH_MAX_LEN];

        if (e->d_name[0] == '.')
            continue;
        join(p, dir, e->d_name);
        if (strcmp(e->d_name, name) == 0 && file_size(p) > 0)
            snprintf(out, PATH_MAX_LEN, "%s", p), found = true;
        else if (depth > 0 && is_dir(p))
            found = find_file(p, name, out, depth - 1);
    }
    closedir(d);
    return found;
}

static bool ffmpeg_runs(const char *path)
{
    char q[PATH_MAX_LEN + 8], cmd[PATH_MAX_LEN + 64];

    quote(q, sizeof(q), path);
    snprintf(cmd, sizeof(cmd), "%s -version" NO_OUTPUT, q);
    return run(cmd) == 0;
}

static void ffmpeg_help(void)
{
    printf("\nInstall ffmpeg yourself, then run this again:\n"
#ifdef _WIN32
           "  Download \"ffmpeg-release-essentials.zip\" from\n"
           "  https://www.gyan.dev/ffmpeg/builds/ , open it, and copy\n"
           "  bin\\ffmpeg.exe into the folder this program is in.\n"
#elif defined(__APPLE__)
           "  Download it from https://ffmpeg.org/download.html , or if you\n"
           "  use Homebrew, run: brew install ffmpeg\n"
#else
           "  Ubuntu or Debian:  sudo apt install ffmpeg\n"
           "  Fedora:            sudo dnf install ffmpeg\n"
           "  Arch:              sudo pacman -S ffmpeg\n"
#endif
           );
}

/* ffmpeg into s_ffmpeg: a copy downloaded earlier, this computer's own, or
 * a fresh download once the player agrees. SPIELBOX_FFMPEG_URL names another
 * zip to download (a mirror, or a file:// URL to test with) and skips the
 * computer's own. */
static bool get_ffmpeg(const char *self)
{
    static const char *const known[] = {
#ifdef _WIN32
        "ffmpeg.exe",
#else
        "ffmpeg", "/opt/homebrew/bin/ffmpeg", "/usr/local/bin/ffmpeg",
        "/usr/bin/ffmpeg",
#endif
    };
    const char *url = getenv("SPIELBOX_FFMPEG_URL");
    char dir[PATH_MAX_LEN], zip[PATH_MAX_LEN], here[PATH_MAX_LEN];
    char qz[PATH_MAX_LEN + 8], qd[PATH_MAX_LEN + 8], cmd[4 * PATH_MAX_LEN];
    char line[16];
    const char *slash;

    tool_dir(dir);
    if (find_file(dir, FFMPEG_EXE, s_ffmpeg, 4) && ffmpeg_runs(s_ffmpeg))
        return true;
    /* Next to this program, where the help above says to put it. */
    slash = strrchr(self, '/');
#ifdef _WIN32
    if (strrchr(self, '\\') > slash)
        slash = strrchr(self, '\\');
#endif
    if (slash)
    {
        snprintf(here, sizeof(here), "%.*s", (int)(slash - self), self);
        join(s_ffmpeg, here, FFMPEG_EXE);
        if (!url && file_size(s_ffmpeg) > 0 && ffmpeg_runs(s_ffmpeg))
            return true;
    }
    for (size_t i = 0; !url && i < sizeof(known) / sizeof(known[0]); i++)
        if (ffmpeg_runs(known[i]))
        {
            snprintf(s_ffmpeg, sizeof(s_ffmpeg), "%s", known[i]);
            return true;
        }

    printf("\nTo convert videos this uses ffmpeg, a free video converter, and\n"
           "this computer does not have it yet. Download it now? It is about\n"
           "%d MB and is kept for next time in\n  %s\n"
           "Press Enter to download it, or type n and press Enter to stop: ",
           FFMPEG_MB, dir);
    if (fgets(line, sizeof(line), stdin) && tolower((unsigned char)line[0]) == 'n')
    {
        ffmpeg_help();
        return false;
    }
    make_dirs(dir);
    join(zip, dir, "ffmpeg.zip");
    quote(qz, sizeof(qz), zip);
    quote(qd, sizeof(qd), dir);
    snprintf(cmd, sizeof(cmd), "curl -fL --retry 3 --progress-bar -o %s \"%s\"",
             qz, url ? url : FFMPEG_URL);
    if (run(cmd) != 0)
    {
        printf("\nThe download did not work. Check the internet connection.\n");
        ffmpeg_help();
        return false;
    }
#ifdef _WIN32
    snprintf(cmd, sizeof(cmd), "tar -xf %s -C %s" NO_OUTPUT, qz, qd);
#else
    snprintf(cmd, sizeof(cmd), "unzip -o -q %s -d %s" NO_OUTPUT, qz, qd);
#endif
    if (run(cmd) != 0 || !find_file(dir, FFMPEG_EXE, s_ffmpeg, 4))
    {
        printf("\nCould not unpack ffmpeg.\n");
        ffmpeg_help();
        return false;
    }
    remove(zip);
#ifndef _WIN32
    chmod(s_ffmpeg, 0755);
#endif
    if (!ffmpeg_runs(s_ffmpeg))
    {
        printf("\nThe downloaded ffmpeg does not run on this computer.\n");
        ffmpeg_help();
        return false;
    }
    printf("ffmpeg is ready.\n");
    return true;
}

/* Adds `path` to the list, or a folder's videos. */
static void add_video(char list[][PATH_MAX_LEN], int *n, const char *path)
{
    if (is_dir(path))
    {
        DIR *d = opendir(path);
        struct dirent *e;

        while (d && (e = readdir(d)) && *n < VIDEO_MAX)
            if (e->d_name[0] != '.' && is_video(e->d_name))
                join(list[(*n)++], path, e->d_name);
        if (d)
            closedir(d);
    }
    else if (file_size(path) > 0 && *n < VIDEO_MAX)
        snprintf(list[(*n)++], PATH_MAX_LEN, "%s", path);
    else if (path[0])
        printf("  Not a file: %s\n", path);
}

/* Paths dropped or typed on one line: quoted, or with spaces escaped by a
 * backslash as macOS and Linux terminals drop them. */
static void add_typed(char list[][PATH_MAX_LEN], int *n, const char *line)
{
    char p[PATH_MAX_LEN];

    while (*line)
    {
        size_t k = 0;
        char q = 0;

        while (isspace((unsigned char)*line))
            line++;
        if (*line == '"' || *line == '\'')
            q = *line++;
        for (; *line && (q ? *line != q : !isspace((unsigned char)*line)); line++)
        {
#ifndef _WIN32
            if (!q && *line == '\\' && line[1])
                line++;
#endif
            if (k + 1 < sizeof(p))
                p[k++] = *line;
        }
        if (q && *line)
            line++;
        p[k] = '\0';
        if (k)
            add_video(list, n, p);
    }
}

/* The system's own file picker, many files at once; the count chosen. */
static int pick_videos(char list[][PATH_MAX_LEN])
{
    const char *cmd =
#if defined(__APPLE__)
        "osascript -e 'set fs to choose file with prompt \"Choose the videos "
        "to put on your iPod\" with multiple selections allowed' -e 'set out "
        "to \"\"' -e 'repeat with f in fs' -e 'set out to out & POSIX path of "
        "f & linefeed' -e 'end repeat' -e 'return out' 2>/dev/null";
#elif defined(_WIN32)
        "powershell -NoProfile -Command \"Add-Type -AssemblyName "
        "System.Windows.Forms; $d = New-Object "
        "System.Windows.Forms.OpenFileDialog; $d.Multiselect = $true; "
        "$d.Title = 'Choose the videos to put on your iPod'; "
        "if ($d.ShowDialog() -eq 'OK') { $d.FileNames }\"";
#else
        "zenity --file-selection --multiple --separator='\n' "
        "--title='Choose the videos to put on your iPod' 2>/dev/null";
#endif
    char line[PATH_MAX_LEN];
    FILE *p = popen(cmd, "r");
    int n = 0;

    while (p && fgets(line, sizeof(line), p))
    {
        clean_path(line);
        if (line[0])
            add_video(list, &n, line);
    }
    if (p)
        pclose(p);
    return n;
}

/* A FAT-safe name for the converted file: the source's, minus its
 * extension, with the characters FAT refuses swapped out. */
static void video_name(const char *src, char *out, size_t len)
{
    const char *base = src, *dot;
    size_t n;

    for (const char *c = src; *c; c++)
        if (*c == '/' || *c == '\\')
            base = c + 1;
    dot = strrchr(base, '.');
    n = dot && dot > base ? (size_t)(dot - base) : strlen(base);
    if (n > len - 5)
        n = len - 5;
    for (size_t i = 0; i < n; i++)
        out[i] = strchr("\\/:*?\"<>|", base[i]) ? '_' : base[i];
    snprintf(out + n, len - n, ".mpg");
}

/* Waits for an iPod to be plugged in, telling the player how; a path
 * typed or dropped at the prompt is taken instead. */
static bool wait_for_ipod(char *out)
{
    char found[8][PATH_MAX_LEN];

    while (find_ipods(found, 8) == 0)
    {
        printf("\nYour iPod is not showing up. Plug it into this computer with "
               "its USB cable,\nwait until it appears as a drive, then press "
               "Enter. (If it is already\nthere, drag it onto this window and "
               "press Enter.)\n> ");
        if (!fgets(out, PATH_MAX_LEN, stdin))
            return false;
        clean_path(out);
        if (out[0])
            return is_rockbox_drive(out);
    }
    return choose_ipod(out);
}

static int put_videos(int argc, char **argv, const char *self)
{
    static char list[VIDEO_MAX][PATH_MAX_LEN];
    char ipod[PATH_MAX_LEN], dir[PATH_MAX_LEN], name[256], out[PATH_MAX_LEN];
    char part[PATH_MAX_LEN], qi[PATH_MAX_LEN + 8], qo[PATH_MAX_LEN + 8];
    char qf[PATH_MAX_LEN + 8], cmd[4 * PATH_MAX_LEN], line[PATH_MAX_LEN];
    int n = 0, done = 0, kept = 0, failed = 0;

    if (!wait_for_ipod(ipod))
    {
        printf("\nThat is not a Rockbox player: there is no .rockbox folder "
               "on it. Install\nSpielbox first (see README), then run this "
               "again.\n");
        return 1;
    }
    printf("\niPod found: %s\n", ipod);
    if (!get_ffmpeg(self))
        return 1;

    for (int i = 0; i < argc; i++)
        add_video(list, &n, argv[i]);
    if (n == 0)
    {
        printf("\nChoose the videos to put on your iPod in the window that "
               "opens.\n");
        n = pick_videos(list);
    }
    if (n == 0)
    {
        printf("Drag the videos (or a folder of them) onto this window, then "
               "press Enter:\n> ");
        if (fgets(line, sizeof(line), stdin))
            add_typed(list, &n, line);
    }
    if (n == 0)
    {
        printf("\nNo videos chosen.\n");
        return 1;
    }

    join(dir, ipod, "Video");
    make_dir(dir);
    quote(qf, sizeof(qf), s_ffmpeg);
    for (int i = 0; i < n; i++)
    {
        video_name(list[i], name, sizeof(name));
        join(out, dir, name);
        printf("\n%d of %d: %s\n", i + 1, n, name);
        if (file_size(out) > 0)
        {
            printf("  already on the iPod, skipped\n");
            kept++;
            continue;
        }
        snprintf(part, sizeof(part), "%s.part", out);
        quote(qi, sizeof(qi), list[i]);
        quote(qo, sizeof(qo), part);
        /* Fit inside the 320x240 screen, at most 30 frames a second, as
         * MPEG-2 video with MPEG audio layer 2 in an MPEG program stream. */
        snprintf(cmd, sizeof(cmd),
                 "%s -hide_banner -loglevel error -stats -y -i %s "
                 "-map 0:v:0 -map 0:a:0? -sn -dn "
                 "-vf scale=320:240:force_original_aspect_ratio=decrease:"
                 "force_divisible_by=2 -fpsmax 30 "
                 "-c:v mpeg2video -b:v 1000k -maxrate 1500k -bufsize 1835k "
                 "-c:a mp2 -b:a 192k -ar 44100 -ac 2 -f mpeg %s",
                 qf, qi, qo);
        if (run(cmd) == 0 && file_size(part) > 0 && rename(part, out) == 0)
            done++;
        else
        {
            remove(part);
            printf("  could not convert this one\n");
            failed++;
        }
    }

    printf("\nDone: %d converted, %d already there", done, kept);
    if (failed)
        printf(", %d could not be converted", failed);
    printf(".\nThey are in %s.\n\nEject the iPod, then choose Video on its "
           "home screen.\n", dir);
    return failed && !done ? 1 : 0;
}

int main(int argc, char **argv)
{
    char src[PATH_MAX_LEN], data[PATH_MAX_LEN], ipod[PATH_MAX_LEN];
    char dest[PATH_MAX_LEN], to[PATH_MAX_LEN], from[PATH_MAX_LEN];
    const char *data_name;
    int bc, copied = 0, kept = 0, songs = 0;
    bool dry_run;
    long long bytes = 0;
    DIR *d;
    struct dirent *e;
    int rc;

    ut_heap_init(NULL, POOL_BYTES);
    s_verbose = getenv("SPIELBOX_VERBOSE") != NULL;
    if ((dry_run = argc > 1 && strcmp(argv[1], "--dry-run") == 0))
        argc--, argv++;
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc > 1 && strcmp(argv[1], "videos") == 0)
        finish(put_videos(argc - 2, argv + 2, argv[0]));
    if (argc == 1 && !dry_run)
    {
        char line[16];

        printf("Spielbox setup\n"
               "==============\n"
               "Plug in your iPod (with Spielbox on it) before you go on.\n\n"
               "What would you like to do?\n"
               "  1. Put Undertale on the iPod\n"
               "  2. Put videos on the iPod\n"
               "Type 1 or 2, then press Enter: ");
        if (fgets(line, sizeof(line), stdin) && line[0] == '2')
            finish(put_videos(0, NULL, argv[0]));
        printf("\n");
    }
    printf("Spielbox setup: Undertale\n"
           "=========================\n"
           "This copies your own copy of Undertale onto your iPod, and fetches\n"
           "cover art for Undertale and DOOM. Your saves on the iPod are left\n"
           "alone.\n");

    /* 1. The game */
    if (argc > 1)
        snprintf(src, sizeof(src), "%s", argv[1]), clean_path(src);
    if (!(argc > 1 ? game_folder(src, src, data) : find_game(src, data)))
    {
        char picked[PATH_MAX_LEN];
        if (!ask_folder("your Undertale folder", picked) ||
            !game_folder(picked, src, data))
        {
            printf("\nNo game.ios, data.win or game.unx there. Point me at the "
                   "folder Steam\nor GOG installed Undertale into.\n");
            finish(1);
        }
    }
    bc = bytecode_version(data);
    printf("\nUndertale found:  %s\n", src);
    if (bc != 16 && bc != 17)
    {
        printf("\nThis data file is GameMaker bytecode version %d; Spielbox "
               "runs versions\n16 and 17 (the Steam and GOG PC release, "
               "1.08). Console and Game Pass\nversions will not work.\n", bc);
        finish(1);
    }

    /* 2. The iPod */
    if (argc > 2)
        snprintf(ipod, sizeof(ipod), "%s", argv[2]), clean_path(ipod);
    if (argc > 2 ? !is_rockbox_drive(ipod) : !choose_ipod(ipod))
    {
        printf("\nThat is not a Rockbox player: there is no .rockbox folder "
               "on it. Install\nSpielbox first (see README), then run this "
               "again.\n");
        finish(1);
    }
    printf("iPod found:       %s\n", ipod);
    if (dry_run)
        finish(0);

    /* 3. Copy. The engine looks for game.ios, then data.win, so the Linux
     * build's game.unx goes over as data.win and the other name is removed
     * so an older copy cannot shadow this one. */
    join(dest, ipod, "Undertale");
    make_dir(dest);
    if (!is_dir(dest))
    {
        printf("\nCannot create %s (%s). Is the iPod read-only?\n", dest,
               strerror(errno));
        finish(1);
    }
    data_name = ends_with(data, "game.ios") ? "game.ios" : "data.win";
    join(to, dest, strcmp(data_name, "game.ios") ? "game.ios" : "data.win");
    if (file_size(to) >= 0 && remove(to) == 0)
        printf("Removed the old %s so it cannot shadow the new data file.\n", to);

    printf("\nCopying to %s ...\n", dest);
    join(to, dest, data_name);
    if (file_size(to) == file_size(data))
        kept++;
    else if (copy_file(data, to))
        copied++, bytes += file_size(data);
    else
    {
        printf("\nCould not write %s (%s). Is the iPod full?\n", to,
               strerror(errno));
        finish(1);
    }
    if (!(d = opendir(src)))
        finish(1);
    while ((e = readdir(d)))
    {
        if (!ends_with(e->d_name, ".ogg"))
            continue;
        songs++;
        join(from, src, e->d_name);
        join(to, dest, e->d_name);
        if (file_size(to) == file_size(from))
            kept++;
        else if (copy_file(from, to))
        {
            copied++, bytes += file_size(from);
            if (copied % 10 == 0)
                printf("  %d files copied\n", copied);
        }
        else
        {
            printf("\nCould not write %s (%s). Is the iPod full?\n", to,
                   strerror(errno));
            closedir(d);
            finish(1);
        }
    }
    closedir(d);
    printf("\r  %d files copied (%lld MB), %d already there\n", copied,
           bytes >> 20, kept);
    if (songs == 0)
        printf("  No .ogg music next to the data file: the game will be "
               "silent.\n");

    /* 4. The texture cache, read back from the iPod's own copy so it matches
     * the file the game will open. */
    printf("\nBuilding the texture cache (a minute or two) ...\n");
    rc = ut_engine_prebuild_cache(dest);
    if (rc != UT_OK || s_cache_failed)
    {
        printf("\n\nThe cache did not build (error %d). Run again with "
               "SPIELBOX_VERBOSE=1 set\nto see why.\n", rc);
        finish(1);
    }

    fetch_covers(ipod);

    printf("\nDone. On the iPod:\n"
           "  %s/%s   the game\n"
           "  %s/*.ogg     its music (%d files)\n"
           "  %s/cache/    textures, built for the iPod\n"
           "  %s/save/     your saves, created when you first save\n"
           "\nEject the iPod, open Games and choose Undertale.\n",
           dest, data_name, dest, songs, dest, dest);
    finish(0);
    return 0;
}
