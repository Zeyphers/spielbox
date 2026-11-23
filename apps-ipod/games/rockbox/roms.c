#include "games/rockbox/rbport.h"
#include "games/rockbox/roms.h"

#define ROMS_MAX 128            /* per folder */
#define POOL     16384          /* every file name, end to end */

enum plugin_status rockboy_plugin_start(const void *parameter);
enum plugin_status zxbox_plugin_start(const void *parameter);
enum plugin_status chip8_plugin_start(const void *parameter);
enum plugin_status pacbox_plugin_start(const void *parameter);

static const struct
{
    const char *dir;
    const char *exts;           /* ".gb.gbc." : each one between dots */
    const char *name;           /* names the emulator's .cfg */
    enum plugin_status (*start)(const void *);
} systems[ROMS_COUNT] = {
    [ROMS_GB]    = { "/Games/GB", ".gb.gbc.sgb.", "rockboy",
                     rockboy_plugin_start },
    [ROMS_ZX]    = { "/Games/ZX", ".tap.tzx.z80.sna.", "zxbox",
                     zxbox_plugin_start },
    [ROMS_CHIP8] = { "/Games/Chip8", ".ch8.", "chip8", chip8_plugin_start },
};

static char pool[POOL];
static int pool_used;
static short roms[ROMS_COUNT][ROMS_MAX];    /* offsets into pool */
static int counts[ROMS_COUNT];

static const char *rom_file(int sys, int item)
{
    return &pool[roms[sys][item]];
}

static bool has_ext(const char *exts, const char *file)
{
    const char *dot = strrchr(file, '.');
    char want[8];

    if (!dot || strlen(dot) >= sizeof(want) - 1)
        return false;
    snprintf(want, sizeof(want), "%s.", dot);
    for (char *c = want; *c; c++)
        *c = tolower(*c);
    return strstr(exts, want) != NULL;
}

static int name_cmp(const void *a, const void *b)
{
    return strcasecmp(&pool[*(const short *)a], &pool[*(const short *)b]);
}

void roms_scan(void)
{
    /* Pac-Man has no ROM list, but its folder is made with the others so
     * there is somewhere to put the six files. */
    mkdir("/Games/PacMan");
    pool_used = 0;
    for (int s = 0; s < ROMS_COUNT; s++)
    {
        DIR *dir;
        struct dirent *entry;

        counts[s] = 0;
        mkdir(systems[s].dir);
        if (!(dir = opendir(systems[s].dir)))
            continue;
        while (counts[s] < ROMS_MAX && (entry = readdir(dir)) != NULL)
        {
            size_t len = strlen(entry->d_name) + 1;

            if (entry->d_name[0] == '.' || pool_used + len > POOL
                || !has_ext(systems[s].exts, entry->d_name))
                continue;
            memcpy(&pool[pool_used], entry->d_name, len);
            roms[s][counts[s]++] = pool_used;
            pool_used += len;
        }
        closedir(dir);
        qsort(roms[s], counts[s], sizeof(roms[s][0]), name_cmp);
    }
}

int roms_count(int sys)
{
    return counts[sys];
}

/* The file's name without its extension: what its cover is called. */
static void rom_base(int sys, int item, char *buf, size_t len)
{
    const char *file = rom_file(sys, item);
    const char *dot = strrchr(file, '.');

    snprintf(buf, len, "%.*s", (int)(dot - file), file);
}

/* The title shown: the file's name without its release tags, so
 * "Legend of Zelda, The - Link's Awakening DX (USA, Europe) (Rev 2)" is
 * "The Legend of Zelda - Link's Awakening DX". */
const char *roms_name(int sys, int item, char *buf, size_t len)
{
    char base[MAX_PATH];
    char *cut, *the;

    rom_base(sys, item, base, sizeof(base));
    if ((cut = strstr(base, " (")) || (cut = strstr(base, " [")))
        *cut = '\0';
    if ((the = strstr(base, ", The")) && (the[5] == '\0' || the[5] == ' '))
    {
        *the = '\0';
        snprintf(buf, len, "The %s%s", base, the + 5);
    }
    else
        strlcpy(buf, base, len);
    return buf;
}

bool roms_cover(int sys, int item, char *path, size_t len)
{
    char name[MAX_PATH];

    rom_base(sys, item, name, sizeof(name));
    snprintf(path, len, "%s/covers/%s.jpg", systems[sys].dir, name);
    if (file_exists(path))
        return true;
    path[0] = '\0';
    return false;
}

int roms_launch(int sys, int item)
{
    char path[MAX_PATH];

    snprintf(path, sizeof(path), "%s/%s", systems[sys].dir, rom_file(sys, item));
    return rbport_run(systems[sys].start, systems[sys].name, path);
}

int pacbox_screen(void)
{
    return rbport_run(pacbox_plugin_start, "pacbox", NULL);
}
