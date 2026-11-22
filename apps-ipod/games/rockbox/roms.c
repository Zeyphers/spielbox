#include "games/rockbox/rbport.h"
#include "games/rockbox/roms.h"

#define ROMS_MAX 128            /* per folder */
#define ROM_NAME 80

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

static char roms[ROMS_COUNT][ROMS_MAX][ROM_NAME];
static int counts[ROMS_COUNT];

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
    return strcasecmp(a, b);
}

void roms_scan(void)
{
    /* Pac-Man has no ROM list, but its folder is made with the others so
     * there is somewhere to put the six files. */
    mkdir("/Games/PacMan");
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
            if (entry->d_name[0] == '.'
                || strlen(entry->d_name) >= ROM_NAME
                || !has_ext(systems[s].exts, entry->d_name))
                continue;
            strlcpy(roms[s][counts[s]++], entry->d_name, ROM_NAME);
        }
        closedir(dir);
        qsort(roms[s], counts[s], ROM_NAME, name_cmp);
    }
}

int roms_count(int sys)
{
    return counts[sys];
}

const char *roms_name(int sys, int item, char *buf, size_t len)
{
    const char *file = roms[sys][item];
    const char *dot = strrchr(file, '.');

    snprintf(buf, len, "%.*s", (int)(dot - file), file);
    return buf;
}

bool roms_cover(int sys, int item, char *path, size_t len)
{
    char name[ROM_NAME];

    roms_name(sys, item, name, sizeof(name));
    snprintf(path, len, "%s/covers/%s.jpg", systems[sys].dir, name);
    if (file_exists(path))
        return true;
    path[0] = '\0';
    return false;
}

int roms_launch(int sys, int item)
{
    char path[MAX_PATH];

    snprintf(path, sizeof(path), "%s/%s", systems[sys].dir, roms[sys][item]);
    return rbport_run(systems[sys].start, systems[sys].name, path);
}

int pacbox_screen(void)
{
    return rbport_run(pacbox_plugin_start, "pacbox", NULL);
}
