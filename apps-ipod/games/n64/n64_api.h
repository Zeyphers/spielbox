/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * N64 engine host ABI: the single interface between an engine and Rockbox.
 ****************************************************************************/

#ifndef N64_API_H
#define N64_API_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define N64_API_VERSION 1

#define N64_BTN_SELECT  (1u << 0)
#define N64_BTN_PLAY    (1u << 1)
#define N64_BTN_MENU    (1u << 2)
#define N64_BTN_PREV    (1u << 3)
#define N64_BTN_NEXT    (1u << 4)

struct n64_rom;

struct n64_host_api
{
    /* time */
    uint32_t (*usec)(void);                 /* USEC_TIMER */
    void (*sleep_ticks)(int ticks);
    void (*yield)(void);
    /* threads: the engine's game loop runs on its own thread */
    int  (*thread_run)(void (*fn)(void), void *stack, size_t stack_size);
    void (*thread_wait)(int id);
    /* display: an RGB565 320x240 framebuffer, stride in pixels */
    uint16_t *(*fb)(int *stride);
    void (*fb_update)(void);
    void (*fb_update_rect)(int x, int y, int w, int h);
    /* input */
    uint32_t (*buttons)(void);              /* N64_BTN_* mask */
    int  (*wheel)(void);                    /* 0..95 or -1 */
    bool (*hold)(void);                     /* HOLD switch */
    bool (*usb_or_quit)(void);              /* true: leave now */
    /* audio: a ring the host drains from the PCM callback */
    bool (*pcm_start)(int rate, void (*fill)(int16_t *stereo, int frames));
    void (*pcm_stop)(void);
    /* files (absolute paths) */
    int  (*open)(const char *path, int flags, int mode);
    int  (*read)(int fd, void *buf, size_t n);
    int  (*write)(int fd, const void *buf, size_t n);
    long (*lseek)(int fd, long off, int whence);
    int  (*close)(int fd);
    int  (*mkdir)(const char *path);
    /* the cartridge, big-endian order */
    bool (*rom_read)(struct n64_rom *rom, uint32_t off, void *buf, size_t n);
    /* diagnostics */
    void (*log)(const char *line);          /* appended to the engine log */
    void (*set_error)(const char *msg);     /* shown on return */
    void (*splash)(int ticks, const char *msg);
};

#endif /* N64_API_H */
