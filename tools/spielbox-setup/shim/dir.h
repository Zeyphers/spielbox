#ifndef UT_HOST_DIR_H
#define UT_HOST_DIR_H

#include <dirent.h>
#include <stdbool.h>
#include <sys/stat.h>
#include <sys/types.h>

static inline bool dir_exists(const char *path)
{
    struct stat st;

    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* Rockbox's mkdir takes one argument; POSIX's also takes a mode. */
#ifdef _WIN32
#include <direct.h>
#define mkdir(path) _mkdir(path)
#else
#define mkdir(path) mkdir((path), 0777)
#endif

#endif
