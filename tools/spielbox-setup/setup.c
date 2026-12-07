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
 * videos for the iPod's Video screen, with ffmpeg, makes Wikipedia packs
 * from Kiwix downloads, sorts game files into the iPod's game folders, and
 * backs up and restores saves.
 *
 *   spielbox-setup [--dry-run] [undertale-folder [ipod-folder]]
 *   spielbox-setup videos [file-or-folder...]
 *   spielbox-setup install [release-zip]
 *   spielbox-setup wikipedia [file.zim]
 *   spielbox-setup games [file-or-folder...]
 *   spielbox-setup backup | restore
 *
 * With no arguments it asks which task to do. --dry-run reports what
 * it found and writes nothing. Install also puts the Rockbox bootloader on,
 * through a second copy of setup run as `--bootloader` (see there).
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
#include <winioctl.h>
#define make_dir(p) _mkdir(p)
#define remove_dir(p) _rmdir(p)
#define sleep_ms(ms) Sleep(ms)
#else
#include <unistd.h>
#define make_dir(p) mkdir((p), 0777)
#define remove_dir(p) rmdir(p)
#define sleep_ms(ms) usleep((ms) * 1000)
#endif
#ifdef __APPLE__
#include <mach-o/dyld.h>
#include <sys/mount.h>
#endif

#include "bootloaders.h"
#include "ipodpatcher.h"
#include "mks5lboot.h"
#include "ui.h"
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
static int s_pages, s_pages_total;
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
    if ((hit = strstr(line, " texture pages)")))
    {
        while (hit > line && isdigit((unsigned char)hit[-1]))
            hit--;
        s_pages_total = atoi(hit);
    }
    /* A freshly decoded page is written twice, so count by page number. */
    if ((hit = strstr(line, "Cached TXTR page ")) &&
        atoi(hit + 17) + 1 > s_pages)
    {
        s_pages = atoi(hit + 17) + 1;
        if (s_pages_total)
            ui_progress((double)s_pages / s_pages_total,
                        "%d of %d texture pages", s_pages, s_pages_total);
        else
            ui_progress(-1, "%d texture pages", s_pages);
    }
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

/* Copies through a .part file, adding to *done and showing it against
 * `total` bytes. */
static bool copy_file(const char *from, const char *to, long long *done,
                      long long total)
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
    {
        ok = fwrite(buf, 1, n, out) == n;
        *done += (long long)n;
        ui_progress((double)*done / total, "%lld of %lld MB", *done >> 20,
                    total >> 20);
    }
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

/* An iPod still on Apple's software, which Install Spielbox can set up. */
static bool is_apple_ipod(const char *dir)
{
    char p[PATH_MAX_LEN];
    join(p, dir, "iPod_Control");
    return is_dir(p);
}

/* iPods with Spielbox (or Rockbox) on them, and with `any` those still on
 * Apple's software too. */
static int find_ipods(char found[][PATH_MAX_LEN], int max, bool any)
{
    int n = 0;
#ifdef _WIN32
    for (char d = 'A'; d <= 'Z' && n < max; d++)
    {
        char root[4] = { d, ':', '\\', 0 };
        if (is_rockbox_drive(root) || (any && is_apple_ipod(root)))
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
            if (is_rockbox_drive(p) || (any && is_apple_ipod(p)))
                snprintf(found[n++], PATH_MAX_LEN, "%s", p);
        }
        closedir(d);
    }
#endif
    return n;
}

/* ---- Other programs: curl, ffmpeg, unzip and the file pickers ---- */

typedef void (*line_fn)(const char *line, void *arg);

static void split_lines(const char *buf, size_t len, char *line, size_t *n,
                        line_fn fn, void *arg)
{
    for (size_t i = 0; i < len; i++)
    {
        if (buf[i] == '\n' || buf[i] == '\r')
        {
            line[*n] = '\0';
            if (*n && fn)
                fn(line, arg);
            *n = 0;
        }
        else if (*n + 1 < PATH_MAX_LEN)
            line[(*n)++] = buf[i];
    }
}

/* Runs `cmd` with no window of its own, handing `fn` each line it prints
 * on stdout or stderr, split at \n or \r so progress bars come through;
 * its exit code, or -1 when it could not start. */
static int run(const char *cmd, line_fn fn, void *arg)
{
    char buf[512], line[PATH_MAX_LEN];
    size_t n = 0;
#ifdef _WIN32
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    STARTUPINFOA si = { sizeof(si) };
    PROCESS_INFORMATION pi;
    HANDLE rd, wr;
    DWORD got, code = (DWORD)-1;
    char *cl = _strdup(cmd);

    if (!cl || !CreatePipe(&rd, &wr, &sa, 0))
        return free(cl), -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = wr;
    if (!CreateProcessA(NULL, cl, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL,
                        NULL, &si, &pi))
    {
        CloseHandle(rd), CloseHandle(wr), free(cl);
        return -1;
    }
    CloseHandle(wr);
    free(cl);
    while (ReadFile(rd, buf, sizeof(buf), &got, NULL) && got)
        split_lines(buf, got, line, &n, fn, arg);
    split_lines("\n", 1, line, &n, fn, arg);
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess), CloseHandle(pi.hThread);
    return (int)code;
#else
    char full[4 * PATH_MAX_LEN + 8];
    size_t got;
    FILE *p;
    int rc;

    snprintf(full, sizeof(full), "%s 2>&1", cmd);
    if (!(p = popen(full, "r")))
        return -1;
    while ((got = fread(buf, 1, sizeof(buf), p)) > 0)
        split_lines(buf, got, line, &n, fn, arg);
    split_lines("\n", 1, line, &n, fn, arg);
    rc = pclose(p);
    return WIFEXITED(rc) ? WEXITSTATUS(rc) : -1;
#endif
}

struct picked
{
    void (*add)(const char *path, void *arg);
    void *arg;
    int n;
};

/* A picker prints errors too: only a line naming something that exists is
 * a choice. */
static void picked_line(const char *line, void *arg)
{
    struct picked *p = arg;
    char path[PATH_MAX_LEN];

    snprintf(path, sizeof(path), "%s", line);
    clean_path(path);
    if (path[0] && (is_dir(path) || file_size(path) >= 0))
        p->add(path, p->arg), p->n++;
}

/* The system's own picker, for a folder or for files (and folders) to
 * convert: how many were chosen, or -1 where there is no picker. */
static int pick(bool folder, const char *prompt,
                void (*add)(const char *path, void *arg), void *arg)
{
    char cmd[1024];
    struct picked p = { add, arg, 0 };
    int n = ui_pick(folder, prompt, add, arg), rc;

    if (n >= 0)
        return n;
#if defined(__APPLE__)
    snprintf(cmd, sizeof(cmd), folder ?
             "osascript -e 'POSIX path of (choose folder with prompt \"%s\")'" :
             "osascript -e 'set fs to choose file with prompt \"%s\" with "
             "multiple selections allowed' -e 'set out to \"\"' -e 'repeat "
             "with f in fs' -e 'set out to out & POSIX path of f & linefeed' "
             "-e 'end repeat' -e 'return out'", prompt);
#elif defined(_WIN32)
    /* An invisible topmost owner keeps the dialog in front of the window. */
    snprintf(cmd, sizeof(cmd),
             "powershell -NoProfile -STA -Command \"[Console]::OutputEncoding "
             "= [Text.Encoding]::UTF8; Add-Type -AssemblyName "
             "System.Windows.Forms; $f = New-Object System.Windows.Forms.Form "
             "-Property @{TopMost=$true}; %s; if ($d.ShowDialog($f) -eq 'OK') "
             "{ %s }\"", folder ?
             "$d = New-Object System.Windows.Forms.FolderBrowserDialog; "
             "$d.Description = '%s'" :
             "$d = New-Object System.Windows.Forms.OpenFileDialog; "
             "$d.Multiselect = $true; $d.Title = '%s'",
             folder ? "$d.SelectedPath" : "$d.FileNames");
    {
        char tmp[1024];

        snprintf(tmp, sizeof(tmp), cmd, prompt);
        snprintf(cmd, sizeof(cmd), "%s", tmp);
    }
#else
    snprintf(cmd, sizeof(cmd),
             "zenity --file-selection %s --title=\"%s\" 2>/dev/null",
             folder ? "--directory" : "--multiple --separator='\n'", prompt);
#endif
    rc = run(cmd, picked_line, &p);
    /* No picker at all: the shell's "not found", or PowerShell missing. */
    return p.n == 0 && (rc == 127 || rc == -1) ? -1 : p.n;
}

static void take_path(const char *path, void *arg)
{
    snprintf(arg, PATH_MAX_LEN, "%s", path);
}

/* A folder the player chooses with the picker, or types where there is
 * none. */
static bool pick_folder(const char *prompt, char *out)
{
    int n;

    out[0] = '\0';
    if ((n = pick(true, prompt, take_path, out)) > 0)
        return is_dir(out);
    if (n == 0 || !ui_text("Type the folder's path (or drag it onto this "
                           "window), then press Enter:", out, PATH_MAX_LEN))
        return false;
    clean_path(out);
    return is_dir(out);
}

/* The iPod to write to: the one plugged in, or the one the player picks.
 * With none plugged in it says how, and waits. `any` takes an iPod without
 * Spielbox too, for installing it. */
/* For an iPod that does not show up: the usual causes, then Apple's disk
 * mode, which every computer sees, while setup watches for the drive. */
static void connect_help(bool any)
{
    static const char *const next[] = { "Next", "Cancel" };
    static const char *const start[] = { "Start", "Cancel" };
    char found[8][PATH_MAX_LEN];

    if (ui_choose("Check the connection\n\n"
                  "1. Plug the iPod straight into this computer with an iPod "
                  "cable, not into a hub or a keyboard.\n"
                  "2. Turn the Hold switch off.\n"
                  "3. If the battery is empty, let it charge for a few "
                  "minutes.\n\n"
                  "If it still does not show up, the next two steps put it "
                  "in disk mode, where every computer can see it.",
                  next, 2) != 0 ||
        ui_choose("[hold: menu center] Disk mode, step 1 of 2\n\n"
                  "With the iPod plugged in, hold Menu and the center button "
                  "together until the iPod restarts and the Apple logo "
                  "shows, about 6 seconds.", next, 2) != 0 ||
        ui_choose("[hold: center play] Disk mode, step 2 of 2\n\n"
                  "The moment the Apple logo shows, let go, then hold the "
                  "center button and Play/Pause until the iPod says Disk "
                  "Mode.\n\n"
                  "Press Start, then do both steps. Setup watches for the "
                  "iPod.", start, 2) != 0)
        return;
    for (int s = 0; s < 60 && find_ipods(found, 8, any) == 0; s++)
    {
        ui_progress(-1, "%s", s < 8  ? "Step 1: hold Menu and the center "
                                       "button until the Apple logo shows"
                            : s < 20 ? "Step 2: hold the center button and "
                                       "Play/Pause until it says Disk Mode"
                                     : "Waiting for the iPod to show up as a "
                                       "drive");
        sleep_ms(1000);
    }
}

static bool get_ipod(char *out, bool any)
{
    static const char *const waiting[] = {
        "Try Again", "Help Me Connect It", "Choose the iPod's Drive…",
        "Cancel"
    };
    char found[8][PATH_MAX_LEN];
    const char *names[8];
    int n, k;

    for (;;)
    {
        n = find_ipods(found, 8, any);
        if (n == 0 && find_ipods(found, 8, true) > 0)
        {
            ui_say("%s does not have Spielbox on it yet.", found[0]);
            return false;
        }
        if (n == 1)
        {
            snprintf(out, PATH_MAX_LEN, "%s", found[0]);
            return true;
        }
        if (n > 1)
        {
            for (int i = 0; i < n; i++)
                names[i] = found[i];
            k = ui_choose("More than one iPod with Spielbox is plugged in. "
                          "Which one should setup use?", names, n);
            if (k < 0)
                return false;
            snprintf(out, PATH_MAX_LEN, "%s", found[k]);
            return true;
        }
        k = ui_choose("Your iPod is not showing up\n\nPlug it into this "
                      "computer with its USB cable and wait until it appears "
                      "as a drive, then choose Try Again.", waiting, 4);
        if (k == 1)
            connect_help(any);
        else if (k == 2 && pick_folder("Choose your iPod", out))
        {
            if (is_rockbox_drive(out) || (any && is_apple_ipod(out)))
                return true;
            ui_say("%s has no .rockbox folder, so Spielbox is not on it. "
                   "Install Spielbox on the iPod first (see the README).", out);
        }
        else if (k != 0 && k != 2)
            return false;
    }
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
    for (size_t i = 0; i < sizeof(covers) / sizeof(covers[0]); i++)
    {
        const struct cover *c = &covers[i];

        snprintf(tmp, sizeof(tmp), "%s.jpg", c->id);
        join(out, dir, tmp);
        if (file_size(out) > 0)
        {
            ui_say("%s already has a cover, kept", c->name);
            continue;
        }
        snprintf(tmp, sizeof(tmp), "%s.download", out);
        /* curl ships with macOS, Windows 10 and later, and most Linux. */
        snprintf(cmd, sizeof(cmd), "curl -fsSL --max-time 30 -o \"%s\" \"%s\"",
                 tmp, c->url);
        if (run(cmd, NULL, NULL) == 0 && make_cover(tmp, c, out))
            ui_say("%s: done", c->name);
        else
        {
            remove(out);
            ui_say("%s: could not download its cover; the game's own "
                   "picture is used", c->name);
        }
        remove(tmp);
    }
}

/* ---- Videos: anything ffmpeg can read, converted to the MPEG the iPod's
 * Video screen plays and written to /Video. ffmpeg is this computer's own
 * if it has one, else a build downloaded once into tool_dir(). */

#define VIDEO_MAX 256

#ifdef _WIN32
#define FFMPEG_EXE "ffmpeg.exe"
#define FFMPEG_URL "https://www.gyan.dev/ffmpeg/builds/ffmpeg-release-essentials.zip"
#define FFMPEG_MB 120
#else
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
static const char *s_self;
static char s_videos[VIDEO_MAX][PATH_MAX_LEN];
static int s_nvideos;

/* `s` quoted for a command line: single quotes for the shell on macOS and
 * Linux, double quotes on Windows, where no file name can hold one. */
static void quote(char *out, size_t len, const char *s)
{
#ifdef _WIN32
    /* A closing backslash would escape the quote: E:\ becomes "E:\\". */
    size_t n = strlen(s);

    snprintf(out, len, "\"%s%s\"", s, n && s[n - 1] == '\\' ? "\\" : "");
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
    char q[PATH_MAX_LEN + 8], cmd[PATH_MAX_LEN + 32];

    quote(q, sizeof(q), path);
    snprintf(cmd, sizeof(cmd), "%s -version", q);
    return run(cmd, NULL, NULL) == 0;
}

static const char ffmpeg_help[] =
    "Install ffmpeg yourself, then run setup again. "
#ifdef _WIN32
    "Download \"ffmpeg-release-essentials.zip\" from "
    "https://www.gyan.dev/ffmpeg/builds/, open it, and copy bin\\ffmpeg.exe "
    "into the folder setup is in.";
#elif defined(__APPLE__)
    "Download it from https://ffmpeg.org/download.html, or if you use "
    "Homebrew, run: brew install ffmpeg";
#else
    "On Ubuntu or Debian: sudo apt install ffmpeg. On Fedora: sudo dnf "
    "install ffmpeg. On Arch: sudo pacman -S ffmpeg.";
#endif

/* curl's progress bar ends in a percentage. */
static void download_line(const char *line, void *arg)
{
    const char *pc = strrchr(line, '%');

    if (pc && pc > line)
    {
        while (pc > line && (isdigit((unsigned char)pc[-1]) || pc[-1] == '.'))
            pc--;
        ui_progress(atof(pc) / 100.0, "%.0f%%", atof(pc));
    }
}

/* ffmpeg into s_ffmpeg: a copy downloaded earlier, one next to setup, this
 * computer's own, or a fresh download once the player agrees. NULL on
 * success, else what went wrong. SPIELBOX_FFMPEG_URL names another zip to
 * download (a mirror, or a file:// URL to test with) and skips the
 * computer's own. */
static const char *get_ffmpeg(void)
{
    static const char *const known[] = {
#ifdef _WIN32
        "ffmpeg.exe",
#else
        "ffmpeg", "/opt/homebrew/bin/ffmpeg", "/usr/local/bin/ffmpeg",
        "/usr/bin/ffmpeg",
#endif
    };
    static const char *const ask[] = { "Download ffmpeg", "Cancel" };
    const char *url = getenv("SPIELBOX_FFMPEG_URL");
    char dir[PATH_MAX_LEN], zip[PATH_MAX_LEN], here[PATH_MAX_LEN];
    char qz[PATH_MAX_LEN + 8], qd[PATH_MAX_LEN + 8], cmd[4 * PATH_MAX_LEN];
    char question[512];
    const char *slash = s_self ? strrchr(s_self, '/') : NULL;

    tool_dir(dir);
    if (find_file(dir, FFMPEG_EXE, s_ffmpeg, 4) && ffmpeg_runs(s_ffmpeg))
        return NULL;
#ifdef _WIN32
    if (s_self && strrchr(s_self, '\\') > slash)
        slash = strrchr(s_self, '\\');
#endif
    if (slash && !url)
    {
        snprintf(here, sizeof(here), "%.*s", (int)(slash - s_self), s_self);
        join(s_ffmpeg, here, FFMPEG_EXE);
        if (file_size(s_ffmpeg) > 0 && ffmpeg_runs(s_ffmpeg))
            return NULL;
    }
    for (size_t i = 0; !url && i < sizeof(known) / sizeof(known[0]); i++)
        if (ffmpeg_runs(known[i]))
        {
            snprintf(s_ffmpeg, sizeof(s_ffmpeg), "%s", known[i]);
            return NULL;
        }

    snprintf(question, sizeof(question),
             "To convert videos, setup uses ffmpeg, a free video converter, "
             "and this computer does not have it yet. Download it now? It is "
             "about %d MB, and is kept for next time.", FFMPEG_MB);
    if (ui_choose(question, ask, 2) != 0)
        return "ffmpeg was not downloaded.";
    ui_say("Downloading ffmpeg into %s", dir);
    make_dirs(dir);
    join(zip, dir, "ffmpeg.zip");
    quote(qz, sizeof(qz), zip);
    quote(qd, sizeof(qd), dir);
    snprintf(cmd, sizeof(cmd), "curl -fL --retry 3 --progress-bar -o %s \"%s\"",
             qz, url ? url : FFMPEG_URL);
    if (run(cmd, download_line, NULL) != 0)
        return "The download did not work. Check the internet connection.";
#ifdef _WIN32
    snprintf(cmd, sizeof(cmd), "tar -xf %s -C %s", qz, qd);
#else
    snprintf(cmd, sizeof(cmd), "unzip -o -q %s -d %s", qz, qd);
#endif
    if (run(cmd, NULL, NULL) != 0 || !find_file(dir, FFMPEG_EXE, s_ffmpeg, 4))
        return "Could not unpack ffmpeg.";
    remove(zip);
#ifndef _WIN32
    chmod(s_ffmpeg, 0755);
#endif
    if (!ffmpeg_runs(s_ffmpeg))
        return "The downloaded ffmpeg does not run on this computer.";
    ui_say("ffmpeg is ready.");
    return NULL;
}

/* Adds a video, or a folder's videos, to s_videos. */
static void add_video(const char *path, void *arg)
{
    if (is_dir(path))
    {
        DIR *d = opendir(path);
        struct dirent *e;

        while (d && (e = readdir(d)) && s_nvideos < VIDEO_MAX)
            if (e->d_name[0] != '.' && is_video(e->d_name))
                join(s_videos[s_nvideos++], path, e->d_name);
        if (d)
            closedir(d);
    }
    else if (file_size(path) > 0 && s_nvideos < VIDEO_MAX)
        snprintf(s_videos[s_nvideos++], PATH_MAX_LEN, "%s", path);
    else if (path[0])
        ui_say("Not a file: %s", path);
}

/* Paths typed or dropped on one line: quoted, or with spaces escaped by a
 * backslash as macOS and Linux terminals drop them. */
static void add_typed(const char *line, void (*add)(const char *, void *))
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
            add(p, NULL);
    }
}

/* Until at least one video is chosen; false when the player gives up. */
static bool choose_videos(void)
{
    static const char *const again[] = { "Choose Videos…", "Cancel" };
    char line[4 * PATH_MAX_LEN];

    for (;;)
    {
        if (pick(false, "Choose the videos to put on your iPod", add_video,
                 NULL) < 0 &&
            ui_text("Type the path of a video, or of a folder of videos (or "
                    "drag it onto this window), then press Enter:",
                    line, sizeof(line)))
            add_typed(line, add_video);
        if (s_nvideos)
            return true;
        if (ui_choose("No videos were chosen.", again, 2) != 0)
            return false;
    }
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

struct convert
{
    double length;
    char last[256];
};

/* ffmpeg's -progress lines (out_time_us=) against the input's Duration;
 * any other line is kept in case it is the error. */
static void convert_line(const char *line, void *arg)
{
    struct convert *c = arg;
    const char *d = strstr(line, "Duration: ");
    int h, m, at;
    double s;

    if (d && !c->length && sscanf(d + 10, "%d:%d:%lf", &h, &m, &s) == 3)
        c->length = h * 3600 + m * 60 + s;
    else if (strncmp(line, "out_time_us=", 12) == 0)
    {
        at = (int)(atoll(line + 12) / 1000000);
        if (c->length > 0)
            ui_progress(at / c->length > 1 ? 1 : at / c->length,
                        "%d:%02d of %d:%02d", at / 60, at % 60,
                        (int)c->length / 60, (int)c->length % 60);
        else
            ui_progress(-1, "%d:%02d", at / 60, at % 60);
    }
    else if (!strchr(line, '='))
        snprintf(c->last, sizeof(c->last), "%s", line);
}

/* Converts the files named, or the ones the player picks, into /Video. */
static int do_videos(int argc, char **argv)
{
    char ipod[PATH_MAX_LEN], dir[PATH_MAX_LEN], name[256], out[PATH_MAX_LEN];
    char part[PATH_MAX_LEN], qi[PATH_MAX_LEN + 8], qo[PATH_MAX_LEN + 8];
    char qf[PATH_MAX_LEN + 8], cmd[4 * PATH_MAX_LEN], failures[1024] = "";
    const char *err;
    int done = 0, kept = 0, failed = 0;

    s_nvideos = 0;
    ui_step("Finding your iPod");
    if (!get_ipod(ipod, false))
    {
        ui_done(false, "No iPod with Spielbox", "Plug in the iPod with "
                "Spielbox on it, then try again. An iPod without Spielbox "
                "needs Install Spielbox first.");
        return 1;
    }
    ui_say("%s", ipod);
    ui_step("Getting the video converter");
    if ((err = get_ffmpeg()))
    {
        ui_done(false, "No video converter", "%s\n\n%s", err, ffmpeg_help);
        return 1;
    }
    for (int i = 0; i < argc; i++)
        add_video(argv[i], NULL);
    ui_step("Choosing videos");
    if (!s_nvideos && !choose_videos())
    {
        ui_done(false, "No videos chosen", "Nothing was put on the iPod.");
        return 1;
    }
    ui_say("%d chosen", s_nvideos);
    if (argc == 0)
    {
        static const char *const go[] = { "Convert", "Cancel" };
        char sure[2 * PATH_MAX_LEN];

        snprintf(sure, sizeof(sure), "Put %d video%s on this iPod?\n\n"
                 "Setup converts %s to fit the iPod's screen and saves %s in "
                 "the Video folder on %s. A long film takes a few minutes.",
                 s_nvideos, s_nvideos == 1 ? "" : "s",
                 s_nvideos == 1 ? "it" : "each one",
                 s_nvideos == 1 ? "it" : "them", ipod);
        if (ui_choose(sure, go, 2) != 0)
        {
            ui_done(false, "Nothing converted", "The iPod was left as it "
                    "was.");
            return 1;
        }
    }

    join(dir, ipod, "Video");
    make_dir(dir);
    quote(qf, sizeof(qf), s_ffmpeg);
    for (int i = 0; i < s_nvideos; i++)
    {
        struct convert c = { 0, "" };

        video_name(s_videos[i], name, sizeof(name));
        join(out, dir, name);
        ui_step("Converting %d of %d: %s", i + 1, s_nvideos, name);
        if (file_size(out) > 0)
        {
            ui_say("Already on the iPod, skipped");
            kept++;
            continue;
        }
        snprintf(part, sizeof(part), "%s.part", out);
        quote(qi, sizeof(qi), s_videos[i]);
        quote(qo, sizeof(qo), part);
        /* Fit inside the 320x240 screen, at most 30 frames a second, as
         * MPEG-2 video with MPEG audio layer 2 in an MPEG program stream. */
        snprintf(cmd, sizeof(cmd),
                 "%s -hide_banner -nostdin -nostats -progress pipe:1 -y "
                 "-i %s -map 0:v:0 -map 0:a:0? -sn -dn "
                 "-vf scale=320:240:force_original_aspect_ratio=decrease:"
                 "force_divisible_by=2 -fpsmax 30 "
                 "-c:v mpeg2video -b:v 1000k -maxrate 1500k -bufsize 1835k "
                 "-c:a mp2 -b:a 192k -ar 44100 -ac 2 -f mpeg %s",
                 qf, qi, qo);
        if (run(cmd, convert_line, &c) == 0 && file_size(part) > 0 &&
            rename(part, out) == 0)
        {
            ui_progress(1, "Done");
            done++;
        }
        else
        {
            remove(part);
            ui_fail("Could not convert this one%s%s", c.last[0] ? ": " : ".",
                    c.last);
            snprintf(failures + strlen(failures),
                     sizeof(failures) - strlen(failures), "\n%s", name);
            failed++;
        }
    }

    if (failed && !done && !kept)
    {
        ui_done(false, "The videos could not be converted",
                "ffmpeg could not read them. They may be damaged, or not "
                "videos at all.%s", failures);
        return 1;
    }
    ui_done(true, "Your videos are on the iPod",
            "%d converted%s%d already there.%s%s\n\nEject the iPod, then "
            "choose Video on its home screen.", done, ", ", kept,
            failed ? "\n\nThese could not be converted:" : "", failures);
    return 0;
}

/* ---- Undertale ---- */

static int do_undertale(const char *src_arg, const char *ipod_arg,
                        bool dry_run)
{
    char src[PATH_MAX_LEN], data[PATH_MAX_LEN], ipod[PATH_MAX_LEN];
    char dest[PATH_MAX_LEN], to[PATH_MAX_LEN], from[PATH_MAX_LEN];
    const char *data_name;
    int bc, copied = 0, kept = 0, songs = 0;
    long long total = 0, done = 0;
    DIR *d;
    struct dirent *e;
    int rc;

    /* 1. The game */
    ui_step("Finding Undertale");
    if (src_arg)
        snprintf(src, sizeof(src), "%s", src_arg), clean_path(src);
    if (!(src_arg ? game_folder(src, src, data) : find_game(src, data)))
    {
        static const char *const choose[] = { "Choose Folder…", "Cancel" };
        char picked[PATH_MAX_LEN];

        if (ui_choose("Setup could not find Undertale in your Steam or GOG "
                      "library. Choose the folder Undertale is installed in.",
                      choose, 2) != 0)
        {
            ui_done(false, "Undertale not found", "Nothing was copied.");
            return 1;
        }
        if (!pick_folder("Choose your Undertale folder", picked) ||
            !game_folder(picked, src, data))
        {
            ui_done(false, "Undertale not found", "There is no game.ios, "
                    "data.win or game.unx in that folder. Choose the folder "
                    "Steam or GOG installed Undertale into.");
            return 1;
        }
    }
    ui_say("%s", src);
    bc = bytecode_version(data);
    if (bc != 16 && bc != 17)
    {
        ui_done(false, "This Undertale will not run", "Its data file is "
                "GameMaker bytecode version %d; Spielbox runs versions 16 and "
                "17 (the Steam and GOG PC release, 1.08). Console and Game "
                "Pass versions will not work.", bc);
        return 1;
    }

    /* 2. The iPod */
    ui_step("Finding your iPod");
    if (ipod_arg)
        snprintf(ipod, sizeof(ipod), "%s", ipod_arg), clean_path(ipod);
    if (ipod_arg ? !is_rockbox_drive(ipod) : !get_ipod(ipod, false))
    {
        ui_done(false, "No iPod with Spielbox", "Plug in the iPod with "
                "Spielbox on it, then try again. An iPod without Spielbox "
                "needs Install Spielbox first.");
        return 1;
    }
    ui_say("%s", ipod);
    if (dry_run)
    {
        ui_done(true, "Dry run", "Found both; nothing was written.");
        return 0;
    }
    if (!ipod_arg)
    {
        static const char *const go[] = { "Copy Undertale", "Cancel" };
        char sure[3 * PATH_MAX_LEN];

        snprintf(sure, sizeof(sure), "Put Undertale on this iPod?\n\n"
                 "From: %s\nTo: %s\n\nSetup copies the game, about 150 MB, "
                 "then builds the 130 MB of pictures the iPod needs. It takes "
                 "a few minutes. Your music and saves are left alone.",
                 src, ipod);
        if (ui_choose(sure, go, 2) != 0)
        {
            ui_done(false, "Nothing copied", "The iPod was left as it was.");
            return 1;
        }
    }

    /* 3. Copy. The engine looks for game.ios, then data.win, so the Linux
     * build's game.unx goes over as data.win and the other name is removed
     * so an older copy cannot shadow this one. */
    ui_step("Copying the game");
    join(dest, ipod, "Undertale");
    make_dir(dest);
    if (!is_dir(dest))
    {
        ui_done(false, "Could not write to the iPod", "Cannot create %s (%s). "
                "Is the iPod read-only?", dest, strerror(errno));
        return 1;
    }
    data_name = ends_with(data, "game.ios") ? "game.ios" : "data.win";
    join(to, dest, strcmp(data_name, "game.ios") ? "game.ios" : "data.win");
    if (file_size(to) >= 0 && remove(to) == 0)
        ui_say("Removed the old %s so it cannot shadow the new data file.", to);

    /* What is still to copy, so the progress bar knows its end. */
    join(to, dest, data_name);
    if (file_size(to) != file_size(data))
        total += file_size(data);
    if (!(d = opendir(src)))
    {
        ui_done(false, "Could not read the game", "Cannot open %s (%s).", src,
                strerror(errno));
        return 1;
    }
    while ((e = readdir(d)))
        if (ends_with(e->d_name, ".ogg"))
        {
            join(from, src, e->d_name);
            join(to, dest, e->d_name);
            if (file_size(to) != file_size(from))
                total += file_size(from);
        }
    rewinddir(d);

    join(to, dest, data_name);
    if (file_size(to) == file_size(data))
        kept++;
    else if (copy_file(data, to, &done, total))
        copied++;
    else
    {
        closedir(d);
        ui_done(false, "Could not copy the game", "Could not write %s (%s). "
                "Is the iPod full?", to, strerror(errno));
        return 1;
    }
    while ((e = readdir(d)))
    {
        if (!ends_with(e->d_name, ".ogg"))
            continue;
        songs++;
        join(from, src, e->d_name);
        join(to, dest, e->d_name);
        if (file_size(to) == file_size(from))
            kept++;
        else if (copy_file(from, to, &done, total))
            copied++;
        else
        {
            closedir(d);
            ui_done(false, "Could not copy the game", "Could not write %s "
                    "(%s). Is the iPod full?", to, strerror(errno));
            return 1;
        }
    }
    closedir(d);
    ui_progress(1, "%d files copied (%lld MB), %d already there", copied,
                done >> 20, kept);
    if (songs == 0)
        ui_say("No .ogg music next to the data file: the game will be "
               "silent.");

    /* 4. The texture cache, read back from the iPod's own copy so it matches
     * the file the game will open. */
    ui_step("Building the texture cache");
    ui_say("This takes a minute or two.");
    s_pages = s_pages_total = 0;
    s_cache_failed = false;
    rc = ut_engine_prebuild_cache(dest);
    if (rc != UT_OK || s_cache_failed)
    {
        ui_done(false, "The texture cache did not build", "Error %d. Run "
                "setup from a terminal with SPIELBOX_VERBOSE=1 set to see "
                "why.", rc);
        return 1;
    }
    ui_progress(1, "%d texture pages", s_pages);

    ui_step("Fetching cover art");
    fetch_covers(ipod);

    ui_done(true, "Undertale is on your iPod", "Eject the iPod, open Games "
            "and choose Undertale. Your saves go in /Undertale/save on the "
            "iPod, and running setup again never touches them.");
    return 0;
}

/* ---- The bootloader: what makes an iPod start Rockbox rather than Apple's
 * software. These are Rockbox's own (bootloaders.h, from Rockbox's download
 * server), put on the way Rockbox Utility does it: ipodpatcher writes the
 * Video's into the firmware partition at the start of its disk, and
 * mks5lboot hands a Classic an installer over USB while it waits in its
 * recovery (DFU) mode. Disks and USB devices may need more rights than setup
 * has, so a second copy of setup does that part, asking for the password
 * only when the first try is refused:
 *
 *   spielbox-setup --bootloader <file.ipod> <disk or -> [<log>]
 *
 * It ends by printing "result: N"; 10 means access was refused.
 * SPIELBOX_FAKE_DFU=<file> rehearses a Classic: no iPod is needed, and the
 * installer it would have been sent is written to <file>. */

#define BOOT_MARK ".rockbox/spielbox-needs-bootloader"
#define BOOT_DENIED 10
#define BOOT_CANCELLED 11
#define BOOT_NO_IPOD 12

static bool is_file(const char *p)
{
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

/* The other half: runs in the second copy, prints for the first. */
static int write_bootloader(char *file, const char *disk)
{
    char err[256];

    if (strcmp(disk, "-") == 0)
    {
        int size, state, other = 0;
        const char *fake;
        FILE *f;
        unsigned char *dfu = mkdfu(DFU_INST, file, &size, err, sizeof(err));

        if (!dfu)
            return printf("%s\n", err), 1;
        /* A rehearsal: the iPod "appears", and the installer goes to a
         * file. */
        if ((fake = getenv("SPIELBOX_FAKE_DFU")))
        {
            for (int s = 0; s < 8; s++)
                printf("waiting\n"), fflush(stdout), sleep_ms(1000);
            printf("sending\n");
            fflush(stdout);
            sleep_ms(2000);
            return (f = fopen(fake, "wb")) &&
                   fwrite(dfu, 1, (size_t)size, f) == (size_t)size &&
                   fclose(f) == 0 ? 0 : 1;
        }
        /* Three minutes to reach DFU mode; access refused is an answer. */
        for (int s = 0; !ipoddfu_scan(0x1223, &state, 0, err, sizeof(err));
             s++)
        {
            if (strstr(err, "ACCESS"))
                return printf("%s\n", err), BOOT_DENIED;
            if (!strstr(err, "not found") && ++other > 5)
                return printf("%s\n", err), 1;
            if (s == 180)
                return BOOT_NO_IPOD;
            printf("waiting\n");
            fflush(stdout);
            sleep_ms(1000);
        }
        printf("sending\n");
        fflush(stdout);
        if (!ipoddfu_send(0x1223, dfu, size, err, sizeof(err)))
            return printf("%s\n", err), 1;
        return 0;
    }

    struct ipod_t ipod;
    int r;

    memset(&ipod, 0, sizeof(ipod));
    snprintf(ipod.diskname, sizeof(ipod.diskname), "%s", disk);
    if (ipod_alloc_buffer(&ipod, BUFFER_SIZE) < 0)
        return printf("[ERR] Out of memory\n"), 1;
    if ((r = ipod_open(&ipod, 0)) < 0)
        return r == -2 ? BOOT_DENIED : 1;
    if (read_partinfo(&ipod, 0) < 0 || ipod.pinfo[0].start == 0 ||
        ipod.pinfo[0].type != 0)
        return printf("[ERR] %s is not an iPod formatted for Windows\n",
                      disk), 1;
    ipod.start = (off_t)ipod.pinfo[0].start * ipod.sector_size;
    if (read_directory(&ipod) < 0 ||
        getmodel(&ipod, ipod.ipod_directory[ipod.ososimage].vers >> 8) < 0 ||
        strcmp(ipod.targetname, "ipodvideo") != 0)
        return printf("[ERR] %s is not an iPod Video\n", disk), 1;
    if (ipod_reopen_rw(&ipod) < 0)
        return BOOT_DENIED;
    r = add_bootloader(&ipod, file, FILETYPE_DOT_IPOD);
    ipod_close(&ipod);
    return r == 0 ? 0 : 1;
}

/* The whole disk the iPod's drive is on, as ipodpatcher names disks. */
static bool ipod_disk(const char *ipod, char *disk, size_t len)
{
#ifdef __APPLE__
    struct statfs st;
    char *s;

    if (statfs(ipod, &st) != 0)
        return false;
    snprintf(disk, len, "%s", st.f_mntfromname);    /* /dev/disk4s2 */
    if ((s = strrchr(disk, 's')) && s > disk + 9 && isdigit((unsigned char)s[1]))
        *s = '\0';
    return strncmp(disk, "/dev/disk", 9) == 0;
#elif defined(_WIN32)
    char vol[8];
    STORAGE_DEVICE_NUMBER n;
    DWORD got;
    HANDLE h;
    BOOL ok;

    snprintf(vol, sizeof(vol), "\\\\.\\%c:", ipod[0]);
    h = CreateFileA(vol, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                    OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return false;
    ok = DeviceIoControl(h, IOCTL_STORAGE_GET_DEVICE_NUMBER, NULL, 0, &n,
                         sizeof(n), &got, NULL);
    CloseHandle(h);
    snprintf(disk, len, "\\\\.\\PhysicalDrive%lu", n.DeviceNumber);
    return ok;
#else
    /* /proc/self/mounts writes a space in a path as \040. */
    char dev[PATH_MAX_LEN], at[PATH_MAX_LEN], want[PATH_MAX_LEN], *o;
    size_t n = strlen(ipod);
    bool found = false;
    FILE *f = fopen("/proc/self/mounts", "r");

    snprintf(want, sizeof(want), "%.*s", (int)(n > 1 && ipod[n - 1] == '/' ?
                                               n - 1 : n), ipod);
    while (f && !found && fscanf(f, "%1023s %1023s %*[^\n]", dev, at) == 2)
    {
        o = at;
        for (char *i = at; *i; i++)
            if (i[0] == '\\' && i[1] && i[2] && i[3])
                *o++ = (char)strtol((char[]){ i[1], i[2], i[3], 0 }, NULL, 8),
                i += 3;
            else
                *o++ = *i;
        *o = '\0';
        found = strcmp(at, want) == 0 && strncmp(dev, "/dev/", 5) == 0;
    }
    if (f)
        fclose(f);
    if (!found)
        return false;
    for (o = dev + strlen(dev); o > dev && isdigit((unsigned char)o[-1]); o--)
        o[-1] = '\0';
    snprintf(disk, len, "%s", dev);
    return true;
#endif
}

static void self_path(char *out)
{
#ifdef __APPLE__
    uint32_t n = PATH_MAX_LEN;
    char p[PATH_MAX_LEN];

    if (_NSGetExecutablePath(p, &n) != 0 || !realpath(p, out))
        snprintf(out, PATH_MAX_LEN, "%s", s_self);
#elif defined(_WIN32)
    GetModuleFileNameA(NULL, out, PATH_MAX_LEN);
#else
    ssize_t n = readlink("/proc/self/exe", out, PATH_MAX_LEN - 1);

    out[n > 0 ? n : 0] = '\0';
    if (n <= 0)
        snprintf(out, PATH_MAX_LEN, "%s", s_self);
#endif
}

struct boot_run
{
    int result;
    int waits;      /* seconds spent looking for a Classic in DFU mode */
    char err[256];
};

/* What to tell someone holding Menu and the center button, by how long
 * they have been at it. */
static const char *dfu_hint(int seconds)
{
    return seconds < 7  ? "Keep holding Menu and the center button: the iPod "
                          "restarts"
         : seconds < 20 ? "Keep holding, past the Apple logo, until the "
                          "screen goes black"
         : seconds < 45 ? "Still looking. Keep holding until the screen is "
                          "completely black"
                        : "Not found yet. If the iPod is back at its menus, "
                          "hold both buttons again";
}

static void boot_line(const char *line, void *arg)
{
    struct boot_run *b = arg;

    if (s_verbose)
        ui_say("%s", line);
    if (sscanf(line, "result: %d", &b->result) == 1)
        return;
    if (strcmp(line, "waiting") == 0)
        ui_progress(-1, "%s", dfu_hint(b->waits++));
    else if (strcmp(line, "sending") == 0)
    {
        ui_say("Found the iPod in recovery mode. You can let go.");
        ui_progress(-1, "Sending the bootloader");
    }
    else if (strstr(line, "(-128)") || strstr(line, "Not authorized"))
        b->result = BOOT_CANCELLED;
    else if (strncmp(line, "[ERR]", 5) == 0)
        snprintf(b->err, sizeof(b->err), "%s", line + 6);
}

/* Runs setup's other half with `file` and `disk`; with `admin`, as the
 * system administrator, after the system's own password prompt. */
static int run_writer(bool admin, const char *file, const char *disk)
{
    char self[PATH_MAX_LEN], args[3 * PATH_MAX_LEN], cmd[8 * PATH_MAX_LEN];
    char qs[PATH_MAX_LEN + 8], qf[PATH_MAX_LEN + 8], qd[PATH_MAX_LEN + 8];
    struct boot_run b = { -1, 0, "" };

    self_path(self);
    quote(qs, sizeof(qs), self);
    quote(qf, sizeof(qf), file);
    quote(qd, sizeof(qd), disk);
    snprintf(args, sizeof(args), "--bootloader %s %s", qf, qd);
#ifdef _WIN32
    if (admin)
    {
        /* An elevated program cannot share a pipe: it writes a log. */
        SHELLEXECUTEINFOA sei = { sizeof(sei) };
        char log[PATH_MAX_LEN], ql[PATH_MAX_LEN + 8], line[PATH_MAX_LEN];
        DWORD code = 1;
        FILE *f;

        tool_dir(log);
        join(log, log, "bootloader.log");
        quote(ql, sizeof(ql), log);
        snprintf(cmd, sizeof(cmd), "%s %s", args, ql);
        sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_NOASYNC;
        sei.lpVerb = "runas";
        sei.lpFile = self;
        sei.lpParameters = cmd;
        sei.nShow = SW_HIDE;
        if (!ShellExecuteExA(&sei))
            return GetLastError() == ERROR_CANCELLED ? BOOT_CANCELLED : 1;
        WaitForSingleObject(sei.hProcess, INFINITE);
        GetExitCodeProcess(sei.hProcess, &code);
        CloseHandle(sei.hProcess);
        if ((f = fopen(log, "r")))
        {
            while (fgets(line, sizeof(line), f))
            {
                line[strcspn(line, "\r\n")] = '\0';
                boot_line(line, &b);
            }
            fclose(f);
        }
        remove(log);
        b.result = (int)code;
    }
    else
    {
        snprintf(cmd, sizeof(cmd), "%s %s", qs, args);
        run(cmd, boot_line, &b);
    }
#else
    if (admin)
    {
#ifdef __APPLE__
        char inner[4 * PATH_MAX_LEN], qi[8 * PATH_MAX_LEN];

        snprintf(inner, sizeof(inner), "%s %s", qs, args);
        quote(qi, sizeof(qi), inner);
        snprintf(cmd, sizeof(cmd), "osascript -e 'on run a' -e 'do shell "
                 "script (item 1 of a) with prompt \"Spielbox Setup needs "
                 "your password to put the bootloader on your iPod.\" with "
                 "administrator privileges' -e 'end run' %s", qi);
#else
        snprintf(cmd, sizeof(cmd), "pkexec %s %s", qs, args);
#endif
        if (run(cmd, boot_line, &b) == 127 && b.result < 0)
            return BOOT_DENIED;
    }
    else
    {
        snprintf(cmd, sizeof(cmd), "%s %s", qs, args);
        run(cmd, boot_line, &b);
    }
#endif
    if (b.result != 0 && b.result != BOOT_CANCELLED && b.err[0])
        ui_fail("%s", b.err);
    return b.result < 0 ? 1 : b.result;
}

static void unmount_ipod(const char *ipod)
{
#ifdef _WIN32
    (void)ipod;
#else
    char q[PATH_MAX_LEN + 8], cmd[3 * PATH_MAX_LEN];

    quote(q, sizeof(q), ipod);
#ifdef __APPLE__
    snprintf(cmd, sizeof(cmd), "diskutil unmount %s", q);
#else
    snprintf(cmd, sizeof(cmd), "sync; gio mount -u %s || umount %s", q, q);
#endif
    run(cmd, NULL, NULL);
#endif
}

static int install_bootloader(const char *ipod, const char *target)
{
    static const char *const sure[] = { "Install Bootloader", "Not Now" };
    static const char *const ready[] = { "Start", "Not Now" };
    static const char *const again[] = { "Try Again", "Not Now" };
    static const char *const shows[] = {
        "It Started Spielbox", "It Started Apple's Software",
        "The Screen Stayed Black"
    };
    bool classic = strcmp(target, "ipod6g") == 0;
    char file[PATH_MAX_LEN], disk[PATH_MAX_LEN] = "-";
    FILE *f;
    int r, k;

    ui_step("Making the iPod start Spielbox");
    if (ui_choose("Install the bootloader now?\n\n"
                  "This is the part that makes the iPod start Spielbox. It "
                  "changes how the iPod starts up, not your music or files. "
                  "Apple's software stays on the iPod: hold Menu while it "
                  "turns on to use it.\n\n"
                  "Keep the iPod plugged in until setup says it is "
                  "finished.", sure, 2) != 0)
        goto later;

    tool_dir(file);
    join(file, file, classic ? "bootloader-ipod6g.ipod"
                             : "bootloader-ipodvideo.ipod");
    if (!(f = fopen(file, "wb")) ||
        fwrite(classic ? boot_ipod6g : boot_ipodvideo, 1,
               classic ? sizeof(boot_ipod6g) : sizeof(boot_ipodvideo), f) !=
            (classic ? sizeof(boot_ipod6g) : sizeof(boot_ipodvideo)) ||
        fclose(f) != 0)
    {
        ui_done(false, "The bootloader could not be saved", "%s", file);
        return 1;
    }
    if (!classic && !ipod_disk(ipod, disk, sizeof(disk)))
    {
        ui_done(false, "The iPod's disk was not found", "Unplug the iPod, "
                "plug it in again, then choose Install or update Spielbox "
                "again.");
        return 1;
    }

    if (classic &&
        ui_choose("[hold: menu center] Put the iPod into recovery mode\n\n"
                  "1. Keep the iPod plugged in, and turn its Hold switch "
                  "off.\n"
                  "2. Press Start, then hold Menu and the center button "
                  "together.\n"
                  "3. Keep holding while the iPod restarts and shows the "
                  "Apple logo, until the screen goes black: about 15 "
                  "seconds. Setup tells you when to let go.\n\n"
                  "If your computer offers to restore or update the iPod, "
                  "choose Cancel.", ready, 2) != 0)
        goto later;
    /* Recovery mode drops the drive, and so may ipodpatcher: write it out
     * first. */
    unmount_ipod(ipod);

    for (;;)
    {
        r = run_writer(false, file, disk);
        if (r == BOOT_DENIED)
        {
            ui_say("Your computer asks for your password to finish.");
            r = run_writer(true, file, disk);
        }
        if (r == 0 || r == BOOT_CANCELLED)
            break;
        if (r == BOOT_NO_IPOD)
        {
            ui_fail("The iPod did not go into recovery mode.");
            k = ui_choose("[hold: menu center] The iPod did not go into "
                          "recovery mode\n\n"
                          "If the Apple logo stayed on screen, the buttons "
                          "were let go too early. Press Try Again, then hold "
                          "Menu and the center button until the screen goes "
                          "black."
#ifdef _WIN32
                          "\n\nWindows also needs Apple's iPod driver for "
                          "this, which comes with iTunes or the Apple Devices "
                          "app."
#endif
                          , again, 2);
        }
        else
        {
            ui_fail("The bootloader did not go on.");
            k = ui_choose("The bootloader did not go on\n\n"
                          "Nothing on the iPod was changed. Check the cable, "
                          "then try again.", again, 2);
        }
        if (k != 0)
            break;
    }
    remove(file);
    if (r != 0)
        goto later;
    ui_progress(1, "Done");

    k = ui_choose(classic ? "Watch the iPod\n\nIt beeps twice and restarts "
                            "by itself. What does it show after a few "
                            "seconds?"
                          : "Unplug the iPod\n\nIt restarts by itself. What "
                            "does it show after a few seconds?",
                  shows, classic ? 3 : 2);
    if (k == 1 && classic)
    {
        ui_done(false, "The bootloader did not take", "The installer only "
                "works with Apple's newest iPod software. Update the iPod in "
                "Finder on a Mac or iTunes on Windows, choosing Update, not "
                "Restore, which keeps everything on it. Then choose Install "
                "or update Spielbox again: it goes straight to the "
                "bootloader.");
        return 1;
    }
    if (k == 1)
    {
        ui_done(false, "The bootloader did not take", "Plug the iPod back "
                "in, then choose Install or update Spielbox again: it goes "
                "straight to the bootloader.");
        return 1;
    }
    if (k == 2)
    {
        ui_done(false, "The iPod is still in recovery mode", "Hold Menu and "
                "the center button until the Apple logo shows, then let go. "
                "Once the iPod is back at its menus, choose Install or "
                "update Spielbox again: it goes straight to the "
                "bootloader.");
        return 1;
    }
    ui_done(true, "Spielbox is on your iPod", "Enjoy it. To start Apple's "
            "software instead, hold Menu while the iPod turns on.");
    return 0;

later:
    ui_done(false, "One step left", "Spielbox is on the iPod, but the iPod "
            "still starts Apple's software until the bootloader goes on. "
            "Whenever you are ready, make sure the iPod shows up as a drive "
            "(unplug it and plug it back in), then choose Install or update "
            "Spielbox again: it goes straight to this step.");
    return 1;
}

/* ---- Installing Spielbox: the release zip for this iPod, unzipped over
 * its root. The zip holds default-config.cfg, never config.cfg, so the
 * player's settings, database and saves stay. SPIELBOX_RELEASE_URL names
 * another place to download the zips from (a file:// folder to test). */

#define RELEASE_URL "https://github.com/Zeyphers/spielbox/releases/latest/download/"

/* Rockbox needs FAT: an iPod set up on a Mac is HFS+, and macOS is the one
 * system that shows it as a drive anyway. */
static bool formatted_for_mac(const char *ipod)
{
#ifdef __APPLE__
    struct statfs st;

    return statfs(ipod, &st) == 0 && strcmp(st.f_fstypename, "msdos") != 0;
#else
    (void)ipod;
    return false;
#endif
}

/* The build the iPod runs now, from Rockbox's own rockbox-info.txt. */
static bool read_target(const char *ipod, char *target, size_t len)
{
    char p[PATH_MAX_LEN], line[128];
    FILE *f;
    bool found = false;

    join(p, ipod, ".rockbox");
    join(p, p, "rockbox-info.txt");
    if (!(f = fopen(p, "r")))
        return false;
    while (!found && fgets(line, sizeof(line), f))
        if (sscanf(line, "Target: %31s", target) == 1 && len > 31)
            found = strcmp(target, "ipod6g") == 0 ||
                    strcmp(target, "ipodvideo") == 0;
    fclose(f);
    return found;
}

static void count_line(const char *line, void *arg)
{
    ++*(int *)arg;
}

struct unzip
{
    int done, total;
};

static void unzip_line(const char *line, void *arg)
{
    struct unzip *u = arg;

    u->done++;
    ui_progress(u->total ? (double)u->done / u->total : -1, "%d of %d files",
                u->done < u->total ? u->done : u->total, u->total);
}

static int do_install(const char *zip_arg)
{
    static const char *const models[] = {
        "iPod Classic: metal front, 80, 120 or 160 GB",
        "iPod Video: white or black plastic front, 30, 60 or 80 GB",
        "Cancel"
    };
    static const char *const go_fresh[] = { "Install", "Cancel" };
    static const char *const go_update[] = { "Update", "Cancel" };
    const char *base = getenv("SPIELBOX_RELEASE_URL"), *model;
    char sure[2 * PATH_MAX_LEN];
    char ipod[PATH_MAX_LEN], target[32] = "", dir[PATH_MAX_LEN];
    char zip[PATH_MAX_LEN], qz[PATH_MAX_LEN + 8], qd[PATH_MAX_LEN + 8];
    char cmd[4 * PATH_MAX_LEN], mark[PATH_MAX_LEN];
    struct unzip u = { 0, 0 };
    bool had_rockbox;
    FILE *f;
    int k;

    ui_step("Finding your iPod");
    if (!get_ipod(ipod, true))
    {
        ui_done(false, "No iPod", "Plug the iPod into this computer, then "
                "try again.");
        return 1;
    }
    ui_say("%s", ipod);
    if (formatted_for_mac(ipod))
    {
        ui_done(false, "This iPod is formatted for Mac", "Spielbox needs an "
                "iPod formatted for Windows. To change it, restore the iPod "
                "with iTunes on a Windows PC (this erases it), then run setup "
                "again and copy your music back afterwards.");
        return 1;
    }
    had_rockbox = is_rockbox_drive(ipod);

    ui_step("Checking which iPod this is");
    if (!read_target(ipod, target, sizeof(target)))
    {
        k = ui_choose("Which iPod is this?\n\nLook at the front of the "
                      "iPod, around the screen.", models, 3);
        if (k != 0 && k != 1)
        {
            ui_done(false, "Nothing installed", "Spielbox was not put on the "
                    "iPod.");
            return 1;
        }
        snprintf(target, sizeof(target), "%s", k ? "ipodvideo" : "ipod6g");
    }
    model = strcmp(target, "ipod6g") ? "iPod Video" : "iPod Classic";
    ui_say("%s", model);

    /* Marked until the bootloader is on, so a run that stops before then
     * offers it again: Spielbox deletes the mark when it first starts. */
    join(mark, ipod, BOOT_MARK);
    if (had_rockbox && is_file(mark))
        return install_bootloader(ipod, target);
    snprintf(sure, sizeof(sure), had_rockbox
             ? "Update Spielbox on this iPod?\n\n%s at %s.\n\nSetup "
               "downloads the newest Spielbox and copies it over the one on "
               "the iPod. Your settings, music and saves are kept."
             : "Put Spielbox on this iPod?\n\n%s at %s.\n\nSetup downloads "
               "Spielbox and copies it onto the iPod, then installs the "
               "Rockbox bootloader so the iPod starts it. Your music stays on "
               "the iPod, and so does Apple's software.", model, ipod);
    if (ui_choose(sure, had_rockbox ? go_update : go_fresh, 2) != 0)
    {
        ui_done(false, "Nothing changed", "The iPod was left as it was.");
        return 1;
    }

    tool_dir(dir);
    make_dirs(dir);
    if (zip_arg)
        snprintf(zip, sizeof(zip), "%s", zip_arg);
    else
    {
        ui_step("Downloading Spielbox");
        snprintf(cmd, sizeof(cmd), "spielbox-%s.zip", target);
        join(zip, dir, cmd);
        quote(qz, sizeof(qz), zip);
        snprintf(cmd, sizeof(cmd), "curl -fL --retry 3 --progress-bar -o %s "
                 "\"%sspielbox-%s.zip\"", qz, base ? base : RELEASE_URL,
                 target);
        if (run(cmd, download_line, NULL) != 0)
        {
            remove(zip);
            ui_done(false, "Spielbox could not be downloaded", "Check the "
                    "internet connection, then try again. You can also "
                    "download spielbox-%s.zip from "
                    "https://github.com/Zeyphers/spielbox/releases/latest and "
                    "unzip it onto the iPod yourself.", target);
            return 1;
        }
    }

    ui_step("Copying Spielbox to the iPod");
    quote(qz, sizeof(qz), zip);
    quote(qd, sizeof(qd), ipod);
#ifdef _WIN32
    snprintf(cmd, sizeof(cmd), "tar -tf %s", qz);
    run(cmd, count_line, &u.total);
    snprintf(cmd, sizeof(cmd), "tar -xvf %s -C %s", qz, qd);
#else
    snprintf(cmd, sizeof(cmd), "unzip -Z1 %s", qz);
    run(cmd, count_line, &u.total);
    snprintf(cmd, sizeof(cmd), "unzip -o %s -d %s", qz, qd);
#endif
    if (u.total == 0 || run(cmd, unzip_line, &u) != 0 ||
        !is_rockbox_drive(ipod))
    {
        ui_done(false, "Spielbox could not be copied", "Is the iPod full, or "
                "read-only? Nothing else on it was changed.");
        return 1;
    }
    ui_progress(1, "%d files", u.total);
    if (!zip_arg)
        remove(zip);

    if (!had_rockbox && (f = fopen(mark, "w")))
        fclose(f);
    if (!is_file(mark))
    {
        ui_done(true, "Spielbox is on your iPod", "Eject the iPod and unplug "
                "it. If it asks to restart, choose Yes. Your settings, music "
                "and saves are kept.");
        return 0;
    }
    return install_bootloader(ipod, target);
}

/* ---- Whole folders: measured, copied and removed ---- */

/* Names starting with a dot (macOS's ._ files, .DS_Store) are skipped. */
static long long tree_size(const char *path)
{
    DIR *d;
    struct dirent *e;
    long long n = 0;

    if (!is_dir(path))
        return file_size(path) > 0 ? file_size(path) : 0;
    if (!(d = opendir(path)))
        return 0;
    while ((e = readdir(d)))
    {
        char p[PATH_MAX_LEN];

        if (e->d_name[0] == '.')
            continue;
        join(p, path, e->d_name);
        n += tree_size(p);
    }
    closedir(d);
    return n;
}

/* How many files could not be copied. */
static int copy_tree(const char *from, const char *to, long long *done,
                     long long total)
{
    DIR *d;
    struct dirent *e;
    int failed = 0;

    if (!is_dir(from))
        return copy_file(from, to, done, total) ? 0 : 1;
    make_dirs(to);
    if (!(d = opendir(from)))
        return 1;
    while ((e = readdir(d)))
    {
        char a[PATH_MAX_LEN], b[PATH_MAX_LEN];

        if (e->d_name[0] == '.')
            continue;
        join(a, from, e->d_name);
        join(b, to, e->d_name);
        failed += copy_tree(a, b, done, total);
    }
    closedir(d);
    return failed;
}

static void rm_tree(const char *path)
{
    DIR *d = is_dir(path) ? opendir(path) : NULL;
    struct dirent *e;

    if (!d)
    {
        remove(path);
        return;
    }
    while ((e = readdir(d)))
    {
        char p[PATH_MAX_LEN];

        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        join(p, path, e->d_name);
        rm_tree(p);
    }
    closedir(d);
    remove_dir(path);
}

static const char *base_name(const char *path)
{
    const char *base = path;

    for (const char *c = path; *c; c++)
        if (*c == '/' || *c == '\\')
            base = c + 1;
    return base;
}

/* `ext` is lower case, with its dot. */
static bool has_ext(const char *name, const char *ext)
{
    const char *dot = strrchr(name, '.');

    if (!dot || strlen(dot) != strlen(ext))
        return false;
    for (; *dot; dot++, ext++)
        if (tolower((unsigned char)*dot) != *ext)
            return false;
    return true;
}

/* ---- Games: files sorted by type into the folders the iPod reads ---- */

#define FILES_MAX 256

static const struct { const char *ext, *dir; } game_dirs[] = {
    { ".wad", "DOOM" },
    { ".gb", "Games/GB" }, { ".gbc", "Games/GB" }, { ".sgb", "Games/GB" },
    { ".tap", "Games/ZX" }, { ".tzx", "Games/ZX" }, { ".z80", "Games/ZX" },
    { ".sna", "Games/ZX" },
    { ".ch8", "Games/Chip8" },
    { ".z64", "N64" }, { ".n64", "N64" }, { ".v64", "N64" },
};

static char s_files[FILES_MAX][PATH_MAX_LEN];
static int s_nfiles;

static const char *game_dir(const char *name)
{
    for (size_t i = 0; i < sizeof(game_dirs) / sizeof(game_dirs[0]); i++)
        if (has_ext(name, game_dirs[i].ext))
            return game_dirs[i].dir;
    return NULL;
}

/* A file is taken whatever it is, so a wrong one can be named; a folder
 * gives only the games in it. */
static void add_game(const char *path, void *arg)
{
    if (is_dir(path))
    {
        DIR *d = opendir(path);
        struct dirent *e;

        while (d && (e = readdir(d)) && s_nfiles < FILES_MAX)
            if (e->d_name[0] != '.' && game_dir(e->d_name))
                join(s_files[s_nfiles++], path, e->d_name);
        if (d)
            closedir(d);
    }
    else if (file_size(path) > 0 && s_nfiles < FILES_MAX)
        snprintf(s_files[s_nfiles++], PATH_MAX_LEN, "%s", path);
    else if (path[0])
        ui_say("Not a file: %s", path);
}

static int do_games(int argc, char **argv)
{
    static const char *const again[] = { "Choose Games…", "Cancel" };
    char ipod[PATH_MAX_LEN], dir[PATH_MAX_LEN], out[PATH_MAX_LEN];
    char line[4 * PATH_MAX_LEN], odd[1024] = "";
    long long total = 1, done = 0;
    int copied = 0, kept = 0, failed = 0, n64 = 0;

    s_nfiles = 0;
    ui_step("Finding your iPod");
    if (!get_ipod(ipod, false))
    {
        ui_done(false, "No iPod with Spielbox", "Plug in the iPod with "
                "Spielbox on it, then try again. An iPod without Spielbox "
                "needs Install Spielbox first.");
        return 1;
    }
    ui_say("%s", ipod);
    for (int i = 0; i < argc; i++)
        add_game(argv[i], NULL);
    ui_step("Choosing games");
    while (!s_nfiles)
    {
        if (pick(false, "Choose DOOM WADs and ROMs to put on your iPod",
                 add_game, NULL) < 0 &&
            ui_text("Type the path of a game file, or of a folder of them "
                    "(or drag it onto this window), then press Enter:",
                    line, sizeof(line)))
            add_typed(line, add_game);
        if (!s_nfiles && ui_choose("No games were chosen.\n\nSetup takes "
                                   "DOOM WADs (.wad), Game Boy (.gb .gbc "
                                   ".sgb), ZX Spectrum (.tap .tzx .z80 "
                                   ".sna), Chip-8 (.ch8) and N64 (.z64 .n64 "
                                   ".v64) files.", again, 2) != 0)
        {
            ui_done(false, "No games chosen", "Nothing was put on the iPod.");
            return 1;
        }
    }
    ui_say("%d chosen", s_nfiles);
    for (int i = 0; i < s_nfiles; i++)
        total += file_size(s_files[i]);

    ui_step("Copying to the iPod");
    for (int i = 0; i < s_nfiles; i++)
    {
        const char *name = base_name(s_files[i]), *sub = game_dir(name);

        if (!sub)
        {
            snprintf(odd + strlen(odd), sizeof(odd) - strlen(odd), "\n%s",
                     name);
            done += file_size(s_files[i]);
            continue;
        }
        join(dir, ipod, sub);
        make_dirs(dir);
        join(out, dir, name);
        if (file_size(out) == file_size(s_files[i]))
        {
            ui_say("%s: already on the iPod", name);
            done += file_size(s_files[i]);
            kept++;
        }
        else if (copy_file(s_files[i], out, &done, total))
        {
            ui_say("%s: into %s", name, sub);
            copied++;
            n64 += strcmp(sub, "N64") == 0;
        }
        else
        {
            ui_fail("%s: could not copy it. The iPod may be full.", name);
            failed++;
        }
    }
    ui_progress(1, "Done");

    if (!copied && !kept)
    {
        ui_done(false, "Nothing was copied", "%s%s",
                failed ? "The iPod may be full." :
                "None of these is a game Spielbox plays:", failed ? "" : odd);
        return 1;
    }
    ui_done(true, "Your games are on the iPod",
            "%d copied, %d already there%s.%s%s%s\n\nEject the iPod, then "
            "open Games: each one has its own cover.", copied, kept,
            failed ? ", some could not be copied" : "",
            odd[0] ? "\n\nThese are not games Spielbox plays, so they were "
                     "left out:" : "", odd,
            n64 ? "\n\nN64 games are listed, but do not start until the "
                  "tool that builds their engine is out." : "");
    return 0;
}

/* ---- Saves: copied between the iPod and a folder of dated backups on
 * this computer. Restoring backs up what is on the iPod first. */

/* Under the iPod's root. DOOM's folder also holds the WADs, so only its
 * saves and settings are taken. */
static const char *const save_paths[] = {
    "Undertale/save", ".rockbox/rockboy", ".rockbox/podcraft",
    ".rockbox/games", ".rockbox/config.cfg", "DOOM",
};

static bool doom_keeps(const char *name)
{
    return has_ext(name, ".dsg") || has_ext(name, ".cfg");
}

static void backups_dir(char *out)
{
#ifdef _WIN32
    const char *home = getenv("USERPROFILE");
#else
    const char *home = getenv("HOME");
#endif
    char docs[PATH_MAX_LEN];

    join(docs, home ? home : ".", "Documents");
    join(out, is_dir(docs) ? docs : home ? home : ".", "Spielbox Backups");
}

/* Every save under `from` (an iPod or a backup) to the same place under
 * `to`: how many files could not be copied, or -1 when there were none. */
static int copy_saves(const char *from, const char *to)
{
    long long total = 1, done = 0;
    int failed = 0, found = 0;

    for (int pass = 0; pass < 2; pass++)
        for (size_t i = 0; i < sizeof(save_paths) / sizeof(save_paths[0]); i++)
        {
            char a[PATH_MAX_LEN], b[PATH_MAX_LEN];
            bool doom = strcmp(save_paths[i], "DOOM") == 0;
            DIR *d;
            struct dirent *e;

            join(a, from, save_paths[i]);
            join(b, to, save_paths[i]);
            if (!doom && (is_dir(a) || file_size(a) >= 0))
            {
                if (pass == 0)
                {
                    total += tree_size(a);
                    found++;
                    continue;
                }
                if (!is_dir(a))
                {
                    char parent[PATH_MAX_LEN];

                    snprintf(parent, sizeof(parent), "%.*s",
                             (int)(base_name(b) - b - 1), b);
                    make_dirs(parent);
                }
                failed += copy_tree(a, b, &done, total);
            }
            for (d = doom ? opendir(a) : NULL; d && (e = readdir(d));)
            {
                char fa[PATH_MAX_LEN], fb[PATH_MAX_LEN];

                if (e->d_name[0] == '.' || !doom_keeps(e->d_name))
                    continue;
                join(fa, a, e->d_name);
                if (pass == 0)
                {
                    total += tree_size(fa);
                    found++;
                    continue;
                }
                make_dirs(b);
                join(fb, b, e->d_name);
                failed += !copy_file(fa, fb, &done, total);
            }
            if (doom && d)
                closedir(d);
        }
    return found ? failed : -1;
}

/* A new dated folder in backups_dir(), holding the iPod's saves: false
 * when the iPod has none, or they could not all be copied. */
static bool back_up(const char *ipod, char *dest)
{
    char root[PATH_MAX_LEN], stamp[32];
    time_t now = time(NULL);
    int r;

    backups_dir(root);
    strftime(stamp, sizeof(stamp), "%Y-%m-%d %H.%M.%S", localtime(&now));
    join(dest, root, stamp);
    make_dirs(dest);
    if ((r = copy_saves(ipod, dest)) != 0)
    {
        if (r < 0)
            rm_tree(dest);
        return false;
    }
    return true;
}

static int name_desc(const void *a, const void *b)
{
    return strcmp(b, a);
}

static int do_saves(const char *how)
{
    static const char *const ways[] = {
        "Back Up", "Restore a Backup…", "Cancel"
    };
    static const char *const sure[] = { "Restore", "Cancel" };
    char ipod[PATH_MAX_LEN], root[PATH_MAX_LEN], dest[PATH_MAX_LEN];
    char names[8][256], from[PATH_MAX_LEN], question[2 * PATH_MAX_LEN];
    const char *choices[9];
    DIR *d;
    struct dirent *e;
    int k = how ? strcmp(how, "restore") == 0 : -1, n = 0;

    ui_step("Finding your iPod");
    if (!get_ipod(ipod, false))
    {
        ui_done(false, "No iPod with Spielbox", "Plug in the iPod with "
                "Spielbox on it, then try again.");
        return 1;
    }
    ui_say("%s", ipod);
    backups_dir(root);
    if (k < 0)
        k = ui_choose("Back up or restore your saves?\n\nA backup copies "
                      "your saves from Undertale, DOOM, PodCraft and the "
                      "Game Boy, the Games options and your iPod's settings "
                      "into a dated folder on this computer.", ways, 3);

    if (k == 0)
    {
        ui_step("Backing up your saves");
        if (!back_up(ipod, dest))
        {
            if (is_dir(dest))
            {
                ui_done(false, "Some saves were not backed up", "This "
                        "computer may be out of space. What was copied is "
                        "in %s.", dest);
                return 1;
            }
            ui_done(false, "No saves yet", "The iPod has no saves or "
                    "settings to back up.");
            return 1;
        }
        ui_progress(1, "Done");
        ui_done(true, "Your saves are backed up", "They are in %s.\n\n"
                "Restore a Backup puts them back on this or another iPod.",
                dest);
        return 0;
    }
    if (k != 1)
    {
        ui_done(false, "Nothing changed", "The iPod was left as it was.");
        return 1;
    }

    ui_step("Choosing a backup");
    for (d = opendir(root); d && (e = readdir(d));)
    {
        char p[PATH_MAX_LEN];

        join(p, root, e->d_name);
        if (e->d_name[0] == '.' || !is_dir(p))
            continue;
        if (n < 8)
            snprintf(names[n++], sizeof(names[0]), "%s", e->d_name);
        else if (strcmp(e->d_name, names[7]) > 0)
            snprintf(names[7], sizeof(names[0]), "%s", e->d_name);
        qsort(names, (size_t)n, sizeof(names[0]), name_desc);
    }
    if (d)
        closedir(d);
    if (n == 0)
    {
        ui_done(false, "No backups yet", "There are no backups in %s. "
                "Back Up makes one.", root);
        return 1;
    }
    for (int i = 0; i < n; i++)
        choices[i] = names[i];
    choices[n] = "Cancel";
    k = ui_choose("Which backup should go back on the iPod? The newest is "
                  "first.", choices, n + 1);
    if (k < 0 || k == n)
    {
        ui_done(false, "Nothing changed", "The iPod was left as it was.");
        return 1;
    }
    join(from, root, names[k]);
    snprintf(question, sizeof(question), "Put back the saves from %s?\n\n"
             "They replace the same saves on %s. The saves on the iPod now "
             "are backed up first, so this can be undone.", names[k], ipod);
    if (ui_choose(question, sure, 2) != 0)
    {
        ui_done(false, "Nothing changed", "The iPod was left as it was.");
        return 1;
    }

    ui_step("Backing up the saves on the iPod now");
    if (!back_up(ipod, dest) && is_dir(dest))
    {
        ui_done(false, "Nothing was restored", "The saves on the iPod could "
                "not all be backed up first, so they were left as they "
                "were. This computer may be out of space.");
        return 1;
    }
    ui_step("Restoring %s", names[k]);
    if (copy_saves(from, ipod) > 0)
    {
        ui_done(false, "Some saves were not restored", "The iPod may be "
                "full. The saves it had before are in %s.", dest);
        return 1;
    }
    ui_progress(1, "Done");
    ui_done(true, "Your saves are back", "Eject the iPod and unplug it.%s%s%s",
            is_dir(dest) ? " The saves it had before are in " : "",
            is_dir(dest) ? dest : "", is_dir(dest) ? "." : "");
    return 0;
}

/* ---- Wikipedia: a Kiwix .zim made into the iPod's pack format by
 * tools/wiki_pack/wiki_pack.py, which is built into setup. It runs on this
 * computer's Python, in an environment of its own in tool_dir() with the
 * three packages the script needs. */

static const char wiki_pack_py[] =
#include "wiki_pack_py.h"
    ;

#define WIKI_IMPORTS "import libzim, lxml, PIL"

static bool python_runs(const char *py, const char *code)
{
    char cmd[2 * PATH_MAX_LEN];

    snprintf(cmd, sizeof(cmd), "%s -c \"%s\"", py, code);
    return run(cmd, NULL, NULL) == 0;
}

static void pip_line(const char *line, void *arg)
{
    if (strncmp(line, "Collecting ", 11) == 0 ||
        strncmp(line, "Downloading ", 12) == 0 ||
        strncmp(line, "Installing ", 11) == 0)
        ui_progress(-1, "%.80s", line);
}

/* A Python with the packages into `py`, quoted for a command line: NULL on
 * success, else what went wrong. */
static const char *get_python(char *py, size_t len)
{
    static const char *const bases[] = {
#ifdef _WIN32
        "py -3", "python",
#else
        "python3", "python",
#endif
    };
    static const char *const ask[] = { "Download Them", "Cancel" };
    char env[PATH_MAX_LEN], exe[PATH_MAX_LEN], qe[PATH_MAX_LEN + 8];
    char cmd[3 * PATH_MAX_LEN];
    const char *base = NULL;

    tool_dir(env);
    join(env, env, "wikipedia-python");
#ifdef _WIN32
    join(exe, env, "Scripts\\python.exe");
#else
    join(exe, env, "bin/python3");
#endif
    quote(py, len, exe);
    if (file_size(exe) > 0 && python_runs(py, WIKI_IMPORTS))
        return NULL;
    for (size_t i = 0; i < sizeof(bases) / sizeof(bases[0]); i++)
        if (python_runs(bases[i], "import sys, venv; "
                                  "sys.exit(sys.version_info < (3, 8))"))
        {
            base = bases[i];
            break;
        }
    if (!base)
        return "Wikipedia packs are made with Python 3, which this computer "
               "does not have. "
#ifdef _WIN32
               "Install it from https://www.python.org/downloads/ (tick "
               "\"Add python.exe to PATH\"), then run setup again.";
#elif defined(__APPLE__)
               "Install it from https://www.python.org/downloads/, then run "
               "setup again.";
#else
               "On Ubuntu or Debian: sudo apt install python3 python3-venv. "
               "On Fedora: sudo dnf install python3. Then run setup again.";
#endif
    if (ui_choose("To make the pack, setup needs three free Python packages "
                  "(libzim, lxml and Pillow), about 40 MB. Download them "
                  "now? They are kept for next time.", ask, 2) != 0)
        return "The packages were not downloaded.";
    ui_say("Downloading them into %s", env);
    make_dirs(env);
    quote(qe, sizeof(qe), env);
    snprintf(cmd, sizeof(cmd), "%s -m venv %s", base, qe);
    if (run(cmd, NULL, NULL) != 0)
        return "Python could not make an environment for the packages."
#ifndef _WIN32
               " On Ubuntu or Debian, run: sudo apt install python3-venv"
#endif
            ;
    snprintf(cmd, sizeof(cmd), "%s -m pip install --disable-pip-version-check "
             "--no-input libzim lxml Pillow", py);
    if (run(cmd, pip_line, NULL) != 0 || !python_runs(py, WIKI_IMPORTS))
        return "The packages did not install. Check the internet connection.";
    ui_say("The packages are ready.");
    return NULL;
}

#define WIKI_URL "https://download.kiwix.org/zim/wikipedia/"

/* The pack's folder name: the .zim's, less its date (_2024-06 or _2024-06b). */
static void pack_name(const char *zim, char *out, size_t len)
{
    size_t n;

    snprintf(out, len, "%s", base_name(zim));
    if ((n = strlen(out)) > 4 && has_ext(out, ".zim"))
        out[n -= 4] = '\0';
    if (n > 9 && out[n - 9] == '_' && out[n - 4] == '-' &&
        isdigit((unsigned char)out[n - 8]) &&
        isdigit((unsigned char)out[n - 2]) &&
        isalpha((unsigned char)out[n - 1]))
        out[n - 9] = '\0';
    else if (n > 8 && out[n - 8] == '_' && out[n - 3] == '-' &&
             isdigit((unsigned char)out[n - 7]) &&
             isdigit((unsigned char)out[n - 1]))
        out[n - 8] = '\0';
}

struct wiki_edition
{
    char file[256];
    char size[32];
    char label[128];
};

static void format_kiwix_size(const char *raw, char *out, size_t len)
{
    size_t n = strlen(raw);
    char unit = n ? raw[n - 1] : '\0';

    if (unit == 'K' || unit == 'M' || unit == 'G' || unit == 'T')
        snprintf(out, len, "%.*s %cB", (int)(n - 1), raw, unit);
    else
        snprintf(out, len, "%s", raw);
}

/* Fetches Kiwix's Wikipedia index and fills `out` with the newest file per
 * standard edition for `lang`. Returns count, or -1 if the index failed. */
static int list_kiwix_editions(const char *base_url, const char *lang,
                               struct wiki_edition *out, int max_out)
{
    static const struct { const char *key, *desc; } editions[] = {
        { "top_mini",  "Top articles — summaries only" },
        { "top_nopic", "Top articles — full text, no pictures" },
        { "top_maxi",  "Top articles — full text + pictures" },
        { "all_mini",  "All articles — summaries only" },
        { "all_nopic", "All articles — full text, no pictures" },
        { "all_maxi",  "All articles — full text + pictures" },
    };
    char idx[PATH_MAX_LEN], qi[PATH_MAX_LEN + 8], url[PATH_MAX_LEN];
    char cmd[2 * PATH_MAX_LEN], prefix[96], line[2048];
    struct wiki_edition best[6];
    FILE *f;
    int count = 0;

    memset(best, 0, sizeof(best));
    tool_dir(idx);
    make_dirs(idx);
    join(idx, idx, "wiki-index.html");
    quote(qi, sizeof(qi), idx);
    if (strncmp(base_url, "file://", 7) == 0 && ends_with(base_url, "/"))
        snprintf(url, sizeof(url), "%sindex.html", base_url);
    else
        snprintf(url, sizeof(url), "%s", base_url);
    snprintf(cmd, sizeof(cmd), "curl -fsSL --max-time 20 -o %s \"%s\"", qi, url);
    if (run(cmd, NULL, NULL) != 0 || !(f = fopen(idx, "r")))
    {
        remove(idx);
        return -1;
    }
    snprintf(prefix, sizeof(prefix), "wikipedia_%s_", lang);
    while (fgets(line, sizeof(line), f))
    {
        char *href = strstr(line, "href=\""), *end, *under, *dot, *tail;
        char fname[256], ed[64], sz[32] = "";
        size_t plen = strlen(prefix), flen;

        if (!href)
            continue;
        href += 6;
        if (strncmp(href, prefix, plen) != 0 || !(end = strchr(href, '"')))
            continue;
        flen = (size_t)(end - href);
        if (flen >= sizeof(fname))
            continue;
        memcpy(fname, href, flen);
        fname[flen] = '\0';
        if (!has_ext(fname, ".zim"))
            continue;
        dot = fname + flen - 4;
        *dot = '\0';
        under = strrchr(fname, '_');
        if (!under || under <= fname + plen ||
            !isdigit((unsigned char)under[1]) ||
            !isdigit((unsigned char)under[2]) ||
            !isdigit((unsigned char)under[3]) ||
            !isdigit((unsigned char)under[4]) || under[5] != '-')
            continue;
        snprintf(ed, sizeof(ed), "%.*s", (int)(under - (fname + plen)),
                 fname + plen);
        *dot = '.';

        /* The autoindex line ends with "YYYY-MM-DD HH:MM  SIZE". */
        tail = strstr(end, "</a>");
        if (tail)
        {
            char *p = tail + 4;
            while (*p)
            {
                char tok[32];
                size_t k = 0;

                while (*p && isspace((unsigned char)*p))
                    p++;
                while (*p && !isspace((unsigned char)*p) && k + 1 < sizeof(tok))
                    tok[k++] = *p++;
                tok[k] = '\0';
                if (k && tok[0] != '<')
                    snprintf(sz, sizeof(sz), "%s", tok);
            }
        }

        for (size_t i = 0; i < sizeof(editions) / sizeof(editions[0]); i++)
        {
            if (strcmp(ed, editions[i].key) != 0)
                continue;
            if (!best[i].file[0] || strcmp(fname, best[i].file) > 0)
            {
                snprintf(best[i].file, sizeof(best[i].file), "%s", fname);
                format_kiwix_size(sz, best[i].size, sizeof(best[i].size));
                snprintf(best[i].label, sizeof(best[i].label),
                         best[i].size[0] ? "%s (%s)" : "%s",
                         editions[i].desc, best[i].size);
            }
        }
    }
    fclose(f);
    remove(idx);

    for (int i = 0; i < 6 && count < max_out; i++)
        if (best[i].file[0])
            out[count++] = best[i];
    return count;
}

static bool valid_lang_code(const char *s)
{
    if (!s[0])
        return false;
    for (; *s; s++)
        if (!isalnum((unsigned char)*s) && *s != '-')
            return false;
    return true;
}

struct packing
{
    char last[256];
};

/* The script prints "articles N pictures M" as it goes, then "titles N"
 * and "pictures written N". */
static void pack_line(const char *line, void *arg)
{
    struct packing *p = arg;

    if (strncmp(line, "articles ", 9) == 0)
        ui_progress(-1, "%d articles so far", atoi(line + 9));
    else if (strncmp(line, "titles ", 7) == 0)
        ui_progress(-1, "Writing the picture files");
    else if (strncmp(line, "pictures written", 16) != 0)
        snprintf(p->last, sizeof(p->last), "%s", line);
}

static int do_wikipedia(const char *zim_arg)
{
    static const char *const mode_choices[] = {
        "Download Wikipedia", "Choose a .zim File…", "Cancel"
    };
    static const struct { const char *label, *code; } langs[] = {
        { "English", "en" },
        { "Simple English", "en-simple" },
        { "Spanish (Español)", "es" },
        { "French (Français)", "fr" },
        { "German (Deutsch)", "de" },
        { "Portuguese (Português)", "pt" },
        { "Italian (Italiano)", "it" },
        { "Japanese (日本語)", "ja" },
        { "Chinese (中文)", "zh" },
    };
    static const char *const go_local[] = { "Make the Pack", "Cancel" };
    static const char *const go_dl[] = { "Download and Install", "Cancel" };
    const char *base_url = getenv("SPIELBOX_WIKI_URL");
    char ipod[PATH_MAX_LEN], zim[PATH_MAX_LEN], dl_part[PATH_MAX_LEN];
    char name[256], dir[PATH_MAX_LEN], out[PATH_MAX_LEN], part[PATH_MAX_LEN];
    char titles[PATH_MAX_LEN], script[PATH_MAX_LEN], py[PATH_MAX_LEN + 8];
    char qs[PATH_MAX_LEN + 8], qz[PATH_MAX_LEN + 8], qp[PATH_MAX_LEN + 8];
    char cmd[5 * PATH_MAX_LEN], question[2 * PATH_MAX_LEN];
    char dl_url[2 * PATH_MAX_LEN], dl_size[32] = "";
    struct packing p = { "" };
    const char *err;
    bool downloaded = false;
    FILE *f;

    if (!base_url)
        base_url = WIKI_URL;

    ui_step("Finding your iPod");
    if (!get_ipod(ipod, false))
    {
        ui_done(false, "No iPod with Spielbox", "Plug in the iPod with "
                "Spielbox on it, then try again. An iPod without Spielbox "
                "needs Install Spielbox first.");
        return 1;
    }
    ui_say("%s", ipod);

    ui_step("Choosing Wikipedia");
    snprintf(zim, sizeof(zim), "%s", zim_arg ? zim_arg : "");
    dl_url[0] = '\0';
    if (!zim_arg)
    {
        int m = ui_choose("Choose a Wikipedia\n\nSetup can download Wikipedia "
                          "from Kiwix for you, or convert a .zim file you "
                          "already have.", mode_choices, 3);
        if (m == 0)
        {
            const char *lang_btns[11];
            char lang[64] = "", lang_title[64] = "";
            struct wiki_edition eds[6];
            const char *ed_btns[7];
            int nlangs = (int)(sizeof(langs) / sizeof(langs[0]));
            int k, ned, picked;

            for (int i = 0; i < nlangs; i++)
                lang_btns[i] = langs[i].label;
            lang_btns[nlangs] = "Other Language…";
            lang_btns[nlangs + 1] = "Cancel";
            k = ui_choose("Choose a language\n\nPick a Wikipedia language to "
                          "download from Kiwix.", lang_btns, nlangs + 2);
            if (k < 0 || k == nlangs + 1)
            {
                ui_done(false, "No Wikipedia chosen",
                        "Nothing was put on the iPod.");
                return 1;
            }
            if (k < nlangs)
            {
                snprintf(lang, sizeof(lang), "%s", langs[k].code);
                snprintf(lang_title, sizeof(lang_title), "%s", langs[k].label);
            }
            else
            {
                if (!ui_text("Type a Kiwix language code (for example ru, ar, "
                             "ko, nl, pl, uk, sv):", lang, sizeof(lang)))
                {
                    ui_done(false, "No Wikipedia chosen",
                            "Nothing was put on the iPod.");
                    return 1;
                }
                clean_path(lang);
                for (char *c = lang; *c; c++)
                    *c = (char)tolower((unsigned char)*c);
                if (!valid_lang_code(lang))
                {
                    ui_done(false, "Invalid language code",
                            "Language codes use letters, digits and hyphens "
                            "(for example en, en-simple, ru, ja).");
                    return 1;
                }
                snprintf(lang_title, sizeof(lang_title), "%s", lang);
            }

            ui_step("Checking Kiwix downloads");
            ui_say("Language: %s", lang_title);
            ned = list_kiwix_editions(base_url, lang, eds, 6);
            if (ned < 0)
            {
                ui_done(false, "Could not reach Kiwix", "Check your internet "
                        "connection, or download a .zim from "
                        "https://download.kiwix.org/zim/wikipedia/ and choose "
                        "Choose a .zim File….");
                return 1;
            }
            if (ned == 0)
            {
                ui_done(false, "No Wikipedia found", "No standard Wikipedia "
                        "downloads matched \"%s\" at "
                        "https://download.kiwix.org/zim/wikipedia/.", lang);
                return 1;
            }
            for (int i = 0; i < ned; i++)
                ed_btns[i] = eds[i].label;
            ed_btns[ned] = "Cancel";
            snprintf(question, sizeof(question),
                     "Choose which %s Wikipedia to download\n\nSmaller "
                     "editions download and convert much faster; larger ones "
                     "include more articles or pictures.", lang_title);
            picked = ui_choose(question, ed_btns, ned + 1);
            if (picked < 0 || picked == ned)
            {
                ui_done(false, "No Wikipedia chosen",
                        "Nothing was put on the iPod.");
                return 1;
            }
            tool_dir(zim);
            join(zim, zim, "wikipedia");
            make_dirs(zim);
            join(zim, zim, eds[picked].file);
            snprintf(dl_url, sizeof(dl_url), "%s%s", base_url, eds[picked].file);
            snprintf(dl_size, sizeof(dl_size), "%s", eds[picked].size);
            downloaded = true;
        }
        else if (m != 1)
        {
            ui_done(false, "No Wikipedia chosen",
                    "Nothing was put on the iPod.");
            return 1;
        }
    }

    while (!downloaded && (file_size(zim) <= 0 || !has_ext(zim, ".zim")))
    {
        if (zim_arg)
        {
            ui_done(false, "No Wikipedia chosen", "Nothing was put on the "
                    "iPod.");
            return 1;
        }
        zim[0] = '\0';
        if (pick(false, "Choose the Wikipedia .zim file", take_path, zim) < 0
            && ui_text("Type the path of the .zim file (or drag it onto this "
                       "window), then press Enter:", zim, sizeof(zim)))
            clean_path(zim);
        if (!zim[0])
        {
            ui_done(false, "No Wikipedia chosen", "Nothing was put on the "
                    "iPod.");
            return 1;
        }
        if (!has_ext(zim, ".zim"))
            ui_say("Not a .zim file: %s", zim);
    }
    ui_say("%s", downloaded ? base_name(zim) : zim);

    pack_name(zim, name, sizeof(name));
    join(dir, ipod, ".rockbox/wiki");
    join(out, dir, name);
    join(titles, out, "titles.txt");
    if (file_size(titles) > 0)
    {
        ui_done(true, "This Wikipedia is already on the iPod", "It is in "
                "%s. Eject the iPod, open Games and choose Wikipedia.", out);
        return 0;
    }
    if (!zim_arg)
    {
        if (downloaded)
            snprintf(question, sizeof(question),
                     "Download and install %s?\n\nDownload size: %s\n"
                     "Destination: %s\n\nSetup downloads it, converts it to "
                     "the iPod's pack format, and deletes the temporary .zim "
                     "afterwards. Small editions take minutes; full editions "
                     "can take hours.",
                     base_name(zim), dl_size[0] ? dl_size : "unknown", out);
        else
            snprintf(question, sizeof(question), "Put %s on this iPod?\n\n"
                     "Setup turns it into a pack for the iPod and writes it to "
                     "%s. A small download takes minutes, a whole Wikipedia "
                     "many hours: leave the iPod plugged in.",
                     base_name(zim), out);
        if (ui_choose(question, downloaded ? go_dl : go_local, 2) != 0)
        {
            ui_done(false, "Nothing changed", "The iPod was left as it was.");
            return 1;
        }
    }

    ui_step("Getting Python ready");
    if ((err = get_python(py, sizeof(py))))
    {
        ui_done(false, "Python is not ready", "%s", err);
        return 1;
    }
    tool_dir(script);
    join(script, script, "wiki_pack.py");
    if (!(f = fopen(script, "wb")) ||
        fwrite(wiki_pack_py, 1, sizeof(wiki_pack_py) - 1, f) !=
            sizeof(wiki_pack_py) - 1 ||
        fclose(f) != 0)
    {
        ui_done(false, "Setup could not write its converter", "%s", script);
        return 1;
    }

    if (downloaded && file_size(zim) <= 0)
    {
        ui_step("Downloading %s", base_name(zim));
        snprintf(dl_part, sizeof(dl_part), "%s.part", zim);
        quote(qz, sizeof(qz), dl_part);
        snprintf(cmd, sizeof(cmd),
                 "curl -fL --retry 3 --progress-bar -o %s \"%s\"", qz, dl_url);
        if (run(cmd, download_line, NULL) != 0 || rename(dl_part, zim) != 0)
        {
            remove(dl_part);
            ui_done(false, "Could not download Wikipedia", "The download did "
                    "not finish. Check your internet connection and free disk "
                    "space on this computer.");
            return 1;
        }
        ui_progress(1, "Downloaded");
    }

    ui_step("Making the Wikipedia pack");
    snprintf(part, sizeof(part), "%s.part", out);
    rm_tree(part);
    make_dirs(dir);
    quote(qs, sizeof(qs), script);
    quote(qz, sizeof(qz), zim);
    quote(qp, sizeof(qp), part);
    snprintf(cmd, sizeof(cmd), "%s -u %s %s %s", py, qs, qz, qp);
    if (run(cmd, pack_line, &p) != 0 || (rm_tree(out), rename(part, out) != 0))
    {
        rm_tree(part);
        ui_done(false, "The pack could not be made", "%s%sThe iPod may be "
                "full, or the .zim damaged. Nothing was left on the iPod.",
                p.last, p.last[0] ? "\n\n" : "");
        return 1;
    }
    if (downloaded)
        remove(zim);
    ui_progress(1, "Done");
    ui_done(true, "Wikipedia is on your iPod", "Eject the iPod, open Games "
            "and choose Wikipedia.");
    return 0;
}

/* ---- The window's side ---- */

static int run_task(const char *name)
{
    return strcmp(name, "videos") == 0      ? do_videos(0, NULL)
           : strcmp(name, "install") == 0   ? do_install(NULL)
           : strcmp(name, "wikipedia") == 0 ? do_wikipedia(NULL)
           : strcmp(name, "games") == 0     ? do_games(0, NULL)
           : strcmp(name, "saves") == 0     ? do_saves(NULL)
                                            : do_undertale(NULL, NULL, false);
}

static void list_ipods(char *out, size_t len)
{
    char found[8][PATH_MAX_LEN];
    int n = find_ipods(found, 8, true);
    size_t k = 0;

    /* "1" before an iPod with Spielbox, "0" before one without. */
    out[0] = '\0';
    for (int i = 0; i < n; i++)
        k += (size_t)snprintf(out + k, k < len ? len - k : 0, "%s%d%s",
                              i ? "\n" : "", is_rockbox_drive(found[i]),
                              found[i]);
}

/* A terminal run ends by waiting, so a double-clicked one stays readable. */
static void finish(int code)
{
    printf("\nPress Enter to close.");
    fflush(stdout);
    getchar();
    fflush(NULL);
    _Exit(code);
}

int main(int argc, char **argv)
{
    static const char *const tasks[] = {
        "Install or update Spielbox", "Put Undertale on the iPod",
        "Put videos on the iPod", "Put Wikipedia on the iPod",
        "Add games and ROMs", "Back up or restore saves"
    };
    bool dry_run;
    int k;

    ut_heap_init(NULL, POOL_BYTES);
    s_verbose = getenv("SPIELBOX_VERBOSE") != NULL;
    s_self = argv[0];
#ifdef _WIN32
    /* No "There is no disk in the drive" box while drives are searched. */
    SetErrorMode(SEM_FAILCRITICALERRORS);
    if (argc > 1)
        ui_console(false);
#endif
    if (argc > 3 && strcmp(argv[1], "--bootloader") == 0)
    {
        int r;

        if (argc > 4)
        {
            if (!freopen(argv[4], "w", stdout))
                _Exit(1);
            dup2(fileno(stdout), fileno(stderr));
        }
        setvbuf(stdout, NULL, _IONBF, 0);
        r = write_bootloader(argv[2], argv[3]);
        printf("result: %d\n", r);
        fflush(NULL);
        _Exit(r);
    }
    if ((dry_run = argc > 1 && strcmp(argv[1], "--dry-run") == 0))
        argc--, argv++;
    if (argc > 1 && strcmp(argv[1], "install") == 0)
    {
        setvbuf(stdout, NULL, _IONBF, 0);
        finish(do_install(argc > 2 ? argv[2] : NULL));
    }
    if (argc > 1 && strcmp(argv[1], "videos") == 0)
    {
        setvbuf(stdout, NULL, _IONBF, 0);
        finish(do_videos(argc - 2, argv + 2));
    }
    if (argc > 1 && strcmp(argv[1], "wikipedia") == 0)
    {
        setvbuf(stdout, NULL, _IONBF, 0);
        finish(do_wikipedia(argc > 2 ? argv[2] : NULL));
    }
    if (argc > 1 && strcmp(argv[1], "games") == 0)
    {
        setvbuf(stdout, NULL, _IONBF, 0);
        finish(do_games(argc - 2, argv + 2));
    }
    if (argc > 1 && (strcmp(argv[1], "backup") == 0 ||
                     strcmp(argv[1], "restore") == 0))
    {
        setvbuf(stdout, NULL, _IONBF, 0);
        finish(do_saves(argv[1]));
    }
    if (argc > 1 || dry_run)
    {
        setvbuf(stdout, NULL, _IONBF, 0);
        finish(do_undertale(argc > 1 ? argv[1] : NULL,
                            argc > 2 ? argv[2] : NULL, dry_run));
    }
    if (!getenv("SPIELBOX_TERMINAL") && ui_window(run_task, list_ipods))
    {
        fflush(NULL);
        _Exit(0);
    }

#ifdef _WIN32
    ui_console(true);
#endif
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("Spielbox setup\n==============\n"
           "Plug in your iPod (with Spielbox on it) before you go on.\n");
    k = ui_choose("What would you like to do?", tasks, 6);
    finish(k == 0   ? do_install(NULL)
           : k == 1 ? do_undertale(NULL, NULL, false)
           : k == 2 ? do_videos(0, NULL)
           : k == 3 ? do_wikipedia(NULL)
           : k == 4 ? do_games(0, NULL)
           : k == 5 ? do_saves(NULL) : 1);
    return 0;
}
