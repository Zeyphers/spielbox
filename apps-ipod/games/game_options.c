/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Per-game options, kept in /.rockbox/games/options.cfg as one
 * "<game>.<key>: <0|1>" line each. The file is small and read whole.
 ****************************************************************************/

#include <stdio.h>
#include <string.h>
#include "string-extra.h"
#include "config.h"
#include "file.h"
#include "dir.h"
#include "games/game_options.h"

#define OPTIONS_DIR  "/.rockbox/games"
#define OPTIONS_FILE OPTIONS_DIR "/options.cfg"
#define OPTIONS_MAX  2048

static char s_current[48];
static char s_current_text[OPTIONS_MAX];   /* the file, read at begin */

/* The file's text, or "" when there is none. */
static int read_all(char *buf, int size)
{
    int fd = open(OPTIONS_FILE, O_RDONLY);
    int n = 0;

    if (fd >= 0)
    {
        n = read(fd, buf, size - 1);
        close(fd);
        if (n < 0)
            n = 0;
    }
    buf[n] = '\0';
    return n;
}

/* The line "<game>.<key>: " in text, or NULL. */
static char *find_line(char *text, const char *name)
{
    size_t len = strlen(name);
    char *p = text;

    while (p && *p)
    {
        if (!strncmp(p, name, len) && p[len] == ':')
            return p;
        p = strchr(p, '\n');
        if (p)
            p++;
    }
    return NULL;
}

/* The option's value in text, or dflt. */
static bool lookup(char *text, const char *game, const char *key, bool dflt)
{
    char name[96];
    char *line;

    snprintf(name, sizeof(name), "%s.%s", game, key);
    line = find_line(text, name);
    if (!line)
        return dflt;
    line += strlen(name) + 1;
    while (*line == ' ')
        line++;
    return *line == '1';
}

bool game_option_get(const char *game, const char *key, bool dflt)
{
    char text[OPTIONS_MAX];

    read_all(text, sizeof(text));
    return lookup(text, game, key, dflt);
}

void game_option_set(const char *game, const char *key, bool on)
{
    char text[OPTIONS_MAX], name[96];
    char *line, *end;
    int len = read_all(text, sizeof(text)), fd;

    snprintf(name, sizeof(name), "%s.%s", game, key);
    line = find_line(text, name);
    if (line)
    {
        end = strchr(line, '\n');
        end = end ? end + 1 : text + len;
        memmove(line, end, text + len - end + 1);
        len -= end - line;
    }
    len += snprintf(text + len, sizeof(text) - len, "%s: %d\n", name,
                    on ? 1 : 0);
    if (len >= (int)sizeof(text))
        return;
    mkdir(OPTIONS_DIR);
    fd = open(OPTIONS_FILE, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0)
        return;
    write(fd, text, len);
    close(fd);
}

void game_options_begin(const char *game)
{
    strlcpy(s_current, game, sizeof(s_current));
    read_all(s_current_text, sizeof(s_current_text));
}

/* From the copy read at begin: a game may ask often (on every log line),
 * and the file does not change while it runs. */
bool game_option(const char *key, bool dflt)
{
    if (!s_current[0])
        return dflt;
    return lookup(s_current_text, s_current, key, dflt);
}
