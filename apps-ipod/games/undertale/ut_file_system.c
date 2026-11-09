/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: Cinnamon's file system over Rockbox's. Reads come
 * from /Undertale, writes from /Undertale/save, and a save file shadows a
 * data file of the same name. The game's paths stay game-relative.
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "config.h"
#include "file.h"
#include "dir.h"

#include "file_system.h"
#include "stb_ds.h"

struct ut_fs
{
    FileSystem base;
    char *data_dir;
    char *save_dir;
};

struct ut_binary
{
    int fd;
    char *path;
};

static char *ut_join(const char *base, const char *rel)
{
    char *out;
    size_t bl, rl, i;

    if (!rel)
        return NULL;
    if (rel[0] == '/')
        return strdup(rel);

    bl = strlen(base);
    rl = strlen(rel);
    out = malloc(bl + rl + 2);
    if (!out)
        return NULL;
    memcpy(out, base, bl);
    if (bl && base[bl - 1] != '/')
        out[bl++] = '/';
    memcpy(out + bl, rel, rl + 1);
    for (i = bl; out[i]; i++)
    {
        if (out[i] == '\\')
            out[i] = '/';
    }
    return out;
}

static char *ut_read_path(struct ut_fs *fs, const char *rel)
{
    char *save;
    char *data;

    if (!rel)
        return NULL;
    if (rel[0] == '/')
        return strdup(rel);

    save = ut_join(fs->save_dir, rel);
    if (save && file_exists(save))
        return save;
    free(save);

    data = ut_join(fs->data_dir, rel);
    return data;
}

static char *ut_write_path(struct ut_fs *fs, const char *rel)
{
    if (!rel)
        return NULL;
    if (rel[0] == '/')
        return strdup(rel);
    return ut_join(fs->save_dir, rel);
}

static bool ut_read_all(const char *path, uint8_t **out, size_t *size)
{
    int fd = open(path, O_RDONLY);
    off_t len;
    uint8_t *buf;
    size_t done = 0;

    if (fd < 0)
        return false;
    len = lseek(fd, 0, SEEK_END);
    if (len < 0 || lseek(fd, 0, SEEK_SET) < 0)
    {
        close(fd);
        return false;
    }

    buf = malloc((size_t)len + 1);
    if (!buf)
    {
        close(fd);
        return false;
    }
    while (done < (size_t)len)
    {
        ssize_t n = read(fd, buf + done, (size_t)len - done);

        if (n <= 0)
        {
            free(buf);
            close(fd);
            return false;
        }
        done += (size_t)n;
    }
    close(fd);

    *out = buf;
    *size = (size_t)len;
    return true;
}

static bool ut_write_all(const char *path, const void *data, size_t size)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    const uint8_t *p = data;
    size_t done = 0;

    if (fd < 0)
        return false;
    while (done < size)
    {
        ssize_t n = write(fd, p + done, size - done);

        if (n <= 0)
        {
            close(fd);
            return false;
        }
        done += (size_t)n;
    }
    close(fd);
    return true;
}

static void ut_create_parents(struct ut_fs *fs, const char *rel)
{
    char buf[256];
    size_t i, len;

    snprintf(buf, sizeof(buf), "%s/%s", fs->save_dir, rel);
    len = strlen(buf);
    for (i = strlen(fs->save_dir) + 1; i < len; i++)
    {
        if (buf[i] == '/')
        {
            buf[i] = '\0';
            mkdir(buf);
            buf[i] = '/';
        }
    }
}

static char *ut_resolve(FileSystem *base, const char *rel)
{
    struct ut_fs *fs = (struct ut_fs *)base;

    return ut_join(fs->data_dir, rel);
}

static bool ut_exists(FileSystem *base, const char *rel)
{
    struct ut_fs *fs = (struct ut_fs *)base;
    char *path = ut_read_path(fs, rel);
    bool exists = path && file_exists(path);

    free(path);
    return exists;
}

static char *ut_read_text(FileSystem *base, const char *rel)
{
    struct ut_fs *fs = (struct ut_fs *)base;
    char *path = ut_read_path(fs, rel);
    uint8_t *data = NULL;
    size_t size = 0;

    if (!path)
        return NULL;
    if (!ut_read_all(path, &data, &size))
    {
        free(path);
        return NULL;
    }
    free(path);
    data[size] = '\0';
    return (char *)data;
}

static bool ut_write_text(FileSystem *base, const char *rel, const char *text)
{
    struct ut_fs *fs = (struct ut_fs *)base;
    char *path = ut_write_path(fs, rel);
    bool ok;

    if (!path)
        return false;
    ut_create_parents(fs, rel);
    ok = ut_write_all(path, text, strlen(text));
    free(path);
    return ok;
}

static bool ut_delete(FileSystem *base, const char *rel)
{
    struct ut_fs *fs = (struct ut_fs *)base;
    char *path = ut_write_path(fs, rel);
    bool ok;

    if (!path)
        return false;
    ok = remove(path) == 0;
    free(path);
    return ok;
}

static bool ut_read_binary(FileSystem *base, const char *rel, uint8_t **out,
                           int32_t *out_size)
{
    struct ut_fs *fs = (struct ut_fs *)base;
    char *path = ut_read_path(fs, rel);
    uint8_t *data = NULL;
    size_t size = 0;
    bool ok;

    if (!path)
        return false;
    ok = ut_read_all(path, &data, &size);
    free(path);
    if (!ok)
        return false;
    *out = data;
    *out_size = (int32_t)size;
    return true;
}

static bool ut_write_binary(FileSystem *base, const char *rel,
                            const uint8_t *data, int32_t size)
{
    struct ut_fs *fs = (struct ut_fs *)base;
    char *path = ut_write_path(fs, rel);
    bool ok;

    if (!path)
        return false;
    ut_create_parents(fs, rel);
    ok = ut_write_all(path, data, (size_t)size);
    free(path);
    return ok;
}

static void *ut_binary_open(FileSystem *base, const char *rel, int32_t mode)
{
    struct ut_fs *fs = (struct ut_fs *)base;
    struct ut_binary *h;
    char *path = NULL;
    int flags;

    if (mode == GML_FILE_BIN_WRITE)
    {
        path = ut_write_path(fs, rel);
        if (!path)
            return NULL;
        ut_create_parents(fs, rel);
        flags = O_WRONLY | O_CREAT | O_TRUNC;
    }
    else if (mode == GML_FILE_BIN_READWRITE)
    {
        path = ut_read_path(fs, rel);
        if (!path)
            return NULL;
        if (file_exists(path))
            flags = O_RDWR;
        else
        {
            free(path);
            path = ut_write_path(fs, rel);
            if (!path)
                return NULL;
            ut_create_parents(fs, rel);
            flags = O_RDWR | O_CREAT;
        }
    }
    else
    {
        path = ut_read_path(fs, rel);
        if (!path)
            return NULL;
        flags = O_RDONLY;
    }

    h = malloc(sizeof(*h));
    if (!h)
    {
        free(path);
        return NULL;
    }
    h->fd = open(path, flags, 0666);
    if (h->fd < 0)
    {
        free(path);
        free(h);
        return NULL;
    }
    h->path = path;
    return h;
}

static void ut_binary_close(FileSystem *base, void *handle)
{
    struct ut_binary *h = handle;

    (void)base;
    if (!h)
        return;
    close(h->fd);
    free(h->path);
    free(h);
}

static int32_t ut_binary_read(FileSystem *base, void *handle, void *dst,
                              int32_t n)
{
    struct ut_binary *h = handle;
    ssize_t got;

    (void)base;
    if (!h || n <= 0)
        return 0;
    got = read(h->fd, dst, (size_t)n);
    return got < 0 ? 0 : (int32_t)got;
}

static int32_t ut_binary_write(FileSystem *base, void *handle, const void *src,
                               int32_t n)
{
    struct ut_binary *h = handle;
    ssize_t put;

    (void)base;
    if (!h || n <= 0)
        return 0;
    put = write(h->fd, src, (size_t)n);
    return put < 0 ? 0 : (int32_t)put;
}

static int32_t ut_binary_tell(FileSystem *base, void *handle)
{
    struct ut_binary *h = handle;

    (void)base;
    if (!h)
        return 0;
    return (int32_t)lseek(h->fd, 0, SEEK_CUR);
}

static bool ut_binary_seek(FileSystem *base, void *handle, int32_t pos)
{
    struct ut_binary *h = handle;

    (void)base;
    if (!h)
        return false;
    return lseek(h->fd, pos, SEEK_SET) >= 0;
}

static int32_t ut_binary_size(FileSystem *base, void *handle)
{
    struct ut_binary *h = handle;
    off_t cur, end;

    (void)base;
    if (!h)
        return 0;
    cur = lseek(h->fd, 0, SEEK_CUR);
    end = lseek(h->fd, 0, SEEK_END);
    lseek(h->fd, cur, SEEK_SET);
    return end < 0 ? 0 : (int32_t)end;
}

static void ut_binary_rewrite(FileSystem *base, void *handle)
{
    struct ut_binary *h = handle;

    (void)base;
    if (!h)
        return;
    close(h->fd);
    h->fd = open(h->path, O_RDWR | O_CREAT | O_TRUNC, 0666);
}

static bool ut_directory_exists(FileSystem *base, const char *rel)
{
    struct ut_fs *fs = (struct ut_fs *)base;
    char *path = ut_read_path(fs, rel);
    bool ok = path && dir_exists(path);

    free(path);
    return ok;
}

static bool ut_create_directory(FileSystem *base, const char *rel)
{
    struct ut_fs *fs = (struct ut_fs *)base;
    char *path = ut_write_path(fs, rel);
    bool ok = false;

    if (!path)
        return false;
    if (mkdir(path) == 0 || dir_exists(path))
        ok = true;
    free(path);
    return ok;
}

static bool ut_delete_directory(FileSystem *base, const char *rel)
{
    struct ut_fs *fs = (struct ut_fs *)base;
    char *path = ut_write_path(fs, rel);
    bool ok;

    if (!path)
        return false;
    ok = rmdir(path) == 0;
    free(path);
    return ok;
}

static void ut_list_push(FileSystemDirEntry **list, const char *name,
                         bool is_dir)
{
    int32_t i;

    for (i = 0; i < (int32_t)arrlen(*list); i++)
    {
        if (!strcmp((*list)[i].name, name))
            return;
    }

    {
        FileSystemDirEntry e;

        e.name = strdup(name);
        e.isDirectory = is_dir;
        if (e.name)
            arrput(*list, e);
    }
}

static void ut_list_one(FileSystemDirEntry **list, const char *path)
{
    DIR *dir = opendir(path);
    struct dirent *ent;

    if (!dir)
        return;
    while ((ent = readdir(dir)) != NULL)
    {
        char *full;

        if (!strcmp(ent->d_name, ".") || !strcmp(ent->d_name, ".."))
            continue;
        full = ut_join(path, ent->d_name);
        if (!full)
            continue;
        ut_list_push(list, ent->d_name, dir_exists(full));
        free(full);
    }
    closedir(dir);
}

static FileSystemDirEntry *ut_list_directory(FileSystem *base, const char *rel)
{
    struct ut_fs *fs = (struct ut_fs *)base;
    FileSystemDirEntry *list = NULL;
    char *path;

    if (rel && rel[0] == '/')
    {
        ut_list_one(&list, rel);
        return list;
    }

    path = ut_join(fs->save_dir, rel);
    if (path)
    {
        ut_list_one(&list, path);
        free(path);
    }
    path = ut_join(fs->data_dir, rel);
    if (path)
    {
        ut_list_one(&list, path);
        free(path);
    }
    return list;
}

static FileSystemVtable s_vtable =
{
    .resolvePath = ut_resolve,
    .fileExists = ut_exists,
    .readFileText = ut_read_text,
    .writeFileText = ut_write_text,
    .deleteFile = ut_delete,
    .readFileBinary = ut_read_binary,
    .writeFileBinary = ut_write_binary,
    .binaryOpen = ut_binary_open,
    .binaryClose = ut_binary_close,
    .binaryRead = ut_binary_read,
    .binaryWrite = ut_binary_write,
    .binaryTell = ut_binary_tell,
    .binarySeek = ut_binary_seek,
    .binarySize = ut_binary_size,
    .binaryRewrite = ut_binary_rewrite,
    .directoryExists = ut_directory_exists,
    .createDirectory = ut_create_directory,
    .deleteDirectory = ut_delete_directory,
    .listDirectory = ut_list_directory,
};

FileSystem *ut_file_system_create(const char *data_dir, const char *save_dir)
{
    struct ut_fs *fs = calloc(1, sizeof(*fs));

    if (!fs)
        return NULL;
    fs->base.vtable = &s_vtable;
    fs->data_dir = strdup(data_dir);
    fs->save_dir = strdup(save_dir);
    if (!fs->data_dir || !fs->save_dir)
    {
        free(fs->data_dir);
        free(fs->save_dir);
        free(fs);
        return NULL;
    }
    return &fs->base;
}

void ut_file_system_destroy(FileSystem *base)
{
    struct ut_fs *fs = (struct ut_fs *)base;

    if (!fs)
        return;
    free(fs->data_dir);
    free(fs->save_dir);
    free(fs);
}
