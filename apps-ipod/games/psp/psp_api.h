/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * PSP engine host ABI: the single interface between a recompiled game and
 * Rockbox. A blob is built against this header, so the version field in its
 * header is checked against PSP_API_VERSION at load time.
 ****************************************************************************/

#ifndef PSP_API_H
#define PSP_API_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

#define PSP_API_VERSION 2

/* What the guest renders into. The panel is narrower and shorter, so the
 * host scales this down to fit and keeps the aspect ratio. */
#define PSP_SCREEN_W 480
#define PSP_SCREEN_H 272

/* Button bits for psp_host_api.buttons(). An iPod Classic has five buttons
 * and a hold switch, so the default mapping leaves L and R unbound; the
 * engine's input layer owns what a game does with them. */
#define PSP_BTN_CROSS    (1u << 0)
#define PSP_BTN_CIRCLE   (1u << 1)
#define PSP_BTN_SQUARE   (1u << 2)
#define PSP_BTN_TRIANGLE (1u << 3)
#define PSP_BTN_UP       (1u << 4)
#define PSP_BTN_DOWN     (1u << 5)
#define PSP_BTN_LEFT     (1u << 6)
#define PSP_BTN_RIGHT    (1u << 7)
#define PSP_BTN_L        (1u << 8)
#define PSP_BTN_R        (1u << 9)
#define PSP_BTN_START    (1u << 10)
#define PSP_BTN_SELECT   (1u << 11)

struct psp_iso;

struct psp_host_api
{
    /* time */
    uint32_t (*usec)(void);
    void (*sleep_ticks)(int ticks);
    void (*yield)(void);
    /* threads: the engine's game loop runs on its own thread */
    int  (*thread_run)(void (*fn)(void), void *stack, size_t stack_size);
    void (*thread_wait)(int id);
    /* display: an RGB565 PSP_SCREEN_W x PSP_SCREEN_H framebuffer, stride in
     * pixels; the host scales it onto the panel */
    void (*present)(const uint16_t *fb, int w, int h, int stride);
    /* input */
    uint32_t (*buttons)(void);              /* PSP_BTN_* mask */
    bool (*hold)(void);                     /* HOLD switch */
    bool (*usb_or_quit)(void);              /* true: leave now */
    /* audio: a ring the host drains from the PCM callback */
    bool (*pcm_start)(int rate, void (*fill)(int16_t *stereo, int frames));
    void (*pcm_stop)(void);
    /* files (absolute paths on the player) */
    int  (*open)(const char *path, int flags, int mode);
    int  (*read)(int fd, void *buf, size_t n);
    int  (*write)(int fd, const void *buf, size_t n);
    long (*lseek)(int fd, long off, int whence);
    int  (*close)(int fd);
    int  (*mkdir)(const char *path);
    /* the UMD, for the engine's sceIo and the module it loads from the disc:
     * paths look like "/PSP_GAME/USRDIR/..." and reads are byte ranges */
    bool (*disc_find)(const char *path, uint32_t *offset, uint32_t *size);
    uint32_t (*disc_read)(uint32_t offset, void *buf, uint32_t len);
    uint32_t (*disc_size)(void);
    /* diagnostics */
    void (*log)(const char *line);          /* appended to the engine log */
    void (*set_error)(const char *msg);     /* shown on return */
    void (*splash)(int ticks, const char *msg);
    /* the touch ring: where the thumb is, 0..95 clockwise from the top, or
     * -1 when nothing touches it. Rotation never reaches buttons(), so an
     * engine that wants it measures it from this. */
    int  (*wheel)(void);
};

/* The disc the running engine reads. Set before the blob is entered and
 * cleared when it returns; the API reads through it, not a copy. */
void psp_disc_attach(struct psp_iso *iso);

const struct psp_host_api *psp_get_host_api(void);
const char *psp_get_last_error(void);
void psp_clear_last_error(void);

#endif /* PSP_API_H */
