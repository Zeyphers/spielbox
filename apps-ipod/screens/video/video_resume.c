/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Video resume: one saved position per file. A tiny flat file -- the
 * table is small, read whole on every lookup and written whole on every
 * save, and neither happens while anything is playing.
 ****************************************************************************/
#include <stdio.h>
#include <string.h>
#include "string-extra.h"
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "file.h"
#include "dir.h"
#include "screens/video/video_resume.h"

#define RESUME_FILE "/.rockbox/video_resume"
#define RESUME_MAX  32
#define NAME_LEN    64

struct resume_entry
{
    char name[NAME_LEN];
    uint32_t pos;
};

static const char *base_name(const char *path)
{
    const char *base = strrchr(path, '/');

    return base ? base + 1 : path;
}

/* The name field is NUL-padded on write, but a lookup key is a pointer
 * into a path buffer whose bytes past the NUL are anything at all, so
 * entries are matched on the key including its NUL, never on all 64. */
static bool name_matches(const char *entry, const char *base)
{
    size_t len = strlen(base);

    return len < NAME_LEN && !memcmp(entry, base, len + 1);
}

static int load_all(struct resume_entry *table)
{
    int fd = open(RESUME_FILE, O_RDONLY);
    int n = 0;

    memset(table, 0, sizeof(struct resume_entry) * RESUME_MAX);
    if (fd < 0)
        return 0;
    while (n < RESUME_MAX
           && read(fd, &table[n], sizeof(table[n])) == sizeof(table[n]))
        n++;
    close(fd);
    return n;
}

static void save_all(const struct resume_entry *table, int n)
{
    int fd = open(RESUME_FILE, O_WRONLY | O_CREAT | O_TRUNC);

    if (fd < 0)
        return;
    while (n-- > 0)
    {
        if (write(fd, table, sizeof(*table)) != sizeof(*table))
            break;
        table++;
    }
    close(fd);
}

uint32_t video_resume_get(const char *path)
{
    struct resume_entry table[RESUME_MAX];
    const char *base = base_name(path);
    int i, n = load_all(table);

    for (i = 0; i < n; i++)
    {
        if (name_matches(table[i].name, base))
            return table[i].pos;
    }
    return 0;
}

void video_resume_set(const char *path, uint32_t pos)
{
    struct resume_entry table[RESUME_MAX];
    const char *base = base_name(path);
    int i, n = load_all(table);

    for (i = 0; i < n; i++)
    {
        if (name_matches(table[i].name, base))
            break;
    }
    if (pos == 0)
    {
        /* Clearing: drop the entry, if there is one. */
        if (i < n)
        {
            memmove(&table[i], &table[i + 1],
                    (size_t)(n - i - 1) * sizeof(table[0]));
            save_all(table, n - 1);
        }
        return;
    }
    if (i == n)
    {
        /* New entry; make room by forgetting the oldest. */
        if (n == RESUME_MAX)
        {
            memmove(&table[0], &table[1],
                    (size_t)(RESUME_MAX - 1) * sizeof(table[0]));
            i = n = RESUME_MAX - 1;
        }
        memset(table[i].name, 0, NAME_LEN);
        strlcpy(table[i].name, base, NAME_LEN);
        n = i + 1;
    }
    table[i].pos = pos;
    save_all(table, n);
}
