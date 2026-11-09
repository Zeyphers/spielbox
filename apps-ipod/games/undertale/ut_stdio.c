/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the stdio the engine needs, over Rockbox's file
 * API. On the player there is no host fopen/fread; on the simulator these
 * names are localised into the engine object and shadow the host's, so both
 * builds run the same code.
 ****************************************************************************/

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "ut_cinnamon_compat.h"

#include "config.h"
#include "file.h"

struct ut_stdio
{
    int fd;
    int eof;
    int err;
};

FILE *fopen(const char *path, const char *mode)
{
    struct ut_stdio *f;
    int flags = 0;
    int fd;

    if (!path || !mode)
        return NULL;
    if (strchr(mode, '+'))
        flags = O_RDWR;
    else if (mode[0] == 'w')
        flags = O_WRONLY;
    else if (mode[0] == 'a')
        flags = O_WRONLY;
    else
        flags = O_RDONLY;

    if (mode[0] == 'w')
        flags |= O_CREAT | O_TRUNC;
    else if (mode[0] == 'a')
        flags |= O_CREAT | O_APPEND;

    fd = open(path, flags, 0666);
    if (fd < 0)
        return NULL;

    f = malloc(sizeof(*f));
    if (!f)
    {
        close(fd);
        return NULL;
    }
    f->fd = fd;
    f->eof = 0;
    f->err = 0;
    return (FILE *)f;
}

int fclose(FILE *stream)
{
    struct ut_stdio *f = (struct ut_stdio *)stream;
    int rc;

    if (!f)
        return EOF;
    rc = close(f->fd);
    free(f);
    return rc < 0 ? EOF : 0;
}

size_t fread(void *ptr, size_t size, size_t nmemb, FILE *stream)
{
    struct ut_stdio *f = (struct ut_stdio *)stream;
    size_t want;
    ssize_t n;

    if (!f || !ptr || size == 0 || nmemb == 0)
        return 0;
    want = size * nmemb;
    n = read(f->fd, ptr, want);
    if (n <= 0)
    {
        if (n == 0)
            f->eof = 1;
        else
            f->err = 1;
        return 0;
    }
    return (size_t)n / size;
}

size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream)
{
    struct ut_stdio *f = (struct ut_stdio *)stream;
    ssize_t n;

    if (!f || !ptr || size == 0 || nmemb == 0)
        return 0;
    n = write(f->fd, ptr, size * nmemb);
    if (n < 0)
    {
        f->err = 1;
        return 0;
    }
    return (size_t)n / size;
}

int fseek(FILE *stream, long offset, int whence)
{
    struct ut_stdio *f = (struct ut_stdio *)stream;

    if (!f)
        return -1;
    if (lseek(f->fd, offset, whence) < 0)
        return -1;
    f->eof = 0;
    return 0;
}

long ftell(FILE *stream)
{
    struct ut_stdio *f = (struct ut_stdio *)stream;

    if (!f)
        return -1;
    return (long)lseek(f->fd, 0, SEEK_CUR);
}

int fgetc(FILE *stream)
{
    unsigned char c;
    size_t n = fread(&c, 1, 1, stream);

    return n == 1 ? (int)c : EOF;
}

char *fgets(char *s, int size, FILE *stream)
{
    int i = 0;

    if (!s || size <= 0)
        return NULL;
    while (i < size - 1)
    {
        int c = fgetc(stream);

        if (c == EOF)
            break;
        s[i++] = (char)c;
        if (c == '\n')
            break;
    }
    if (i == 0)
        return NULL;
    s[i] = '\0';
    return s;
}

int fputc(int c, FILE *stream)
{
    unsigned char ch = (unsigned char)c;

    return fwrite(&ch, 1, 1, stream) == 1 ? c : EOF;
}

int fputs(const char *s, FILE *stream)
{
    size_t len = strlen(s);

    return fwrite(s, 1, len, stream) == len ? 0 : EOF;
}

int feof(FILE *stream)
{
    struct ut_stdio *f = (struct ut_stdio *)stream;

    return f ? f->eof : 1;
}

int ferror(FILE *stream)
{
    struct ut_stdio *f = (struct ut_stdio *)stream;

    return f ? f->err : 1;
}

int fflush(FILE *stream)
{
    (void)stream;
    return 0;
}

int setvbuf(FILE *stream, char *buf, int mode, size_t size)
{
    (void)stream;
    (void)buf;
    (void)mode;
    (void)size;
    return 0;
}

void rewind(FILE *stream)
{
    fseek(stream, 0, SEEK_SET);
}

int fileno(FILE *stream)
{
    struct ut_stdio *f = (struct ut_stdio *)stream;

    return f ? f->fd : -1;
}

#undef remove
#undef rename

int remove(const char *path)
{
    return FS_PREFIX(remove)(path);
}

int rename(const char *oldpath, const char *newpath)
{
    return FS_PREFIX(rename)(oldpath, newpath);
}
