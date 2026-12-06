/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the boundary between the localised Cinnamon object
 * (ut_engine.c and the game) and the Rockbox-facing platform layer
 * (undertale.c).
 ****************************************************************************/

#ifndef UT_ENGINE_H
#define UT_ENGINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define UT_SCREEN_W 320
#define UT_SCREEN_H 240

/* ut_engine_run() results. Anything but UT_OK is shown as a splash by the
 * platform layer. */
#define UT_OK            0
#define UT_ERR_LOAD     -1
#define UT_ERR_NO_MEMORY -2
#define UT_ERR_NO_DATA  -3

/* Runs the game until it quits. dir is /Undertale (or the host harness's
 * game directory). */
int ut_engine_run(const char *dir);

/* Whether draws to the current renderer target are being dropped because
 * the engine is not presenting this frame. */
struct Renderer;
bool ut_engine_draws_discarded(struct Renderer *renderer);

#ifdef SIMULATOR
/* Decodes every texture page and writes its cache file, without running the
 * game. Used by the host harness to pre-build a cache. */
int ut_engine_prebuild_cache(const char *dir);
#endif

/* Set by the player's launcher: show the credits splash before the game. */
extern int ut_show_splash;

/* Implemented by undertale.c, outside the localised object. */
void ut_present_frame(const uint16_t *fb, int w, int h);
uint32_t ut_buttons(void);
uint64_t ut_now_us(void);
/* Microsecond counter for profiling; wraps, so only differences mean
 * anything. Tick resolution in the simulator. */
uint32_t ut_usec(void);
/* Tops up the game's audio queue; call during work that can outlast it. */
void ut_audio_pump(void);
void ut_audio_pump_due(void);
/* Applies the player's saved volume to the codec. */
void ut_apply_volume(void);
void ut_sleep_us(uint32_t us);
void ut_yield(void);
void ut_thread_exit(void) __attribute__((noreturn));
void ut_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* Writes the buffered log lines to the card; called where a pause is
 * expected anyway. */
void ut_log_flush(void);

/* Implemented by ut_heap.c, inside the localised object. The pool is one
 * pinned core_alloc block taken for the duration of a launch. */
bool ut_heap_init(void *pool, size_t size);
void ut_heap_deinit(void);
void ut_heap_stats(size_t *used, size_t *peak, size_t *limit);
/* For a failed allocation the caller recovered from. */
void ut_heap_clear_oom(void);
bool ut_heap_oom(void);

/* Called by ut_heap.c when an allocation cannot be met: release one cached
 * texture page and return true, or false when nothing is left. The hook is
 * registered by the renderer and must not allocate from this heap. */
typedef bool (*ut_heap_release_fn)(void);
void ut_heap_set_release_hook(ut_heap_release_fn hook);

/* Frames presented since the engine started. */
extern volatile int ut_frames;

#endif /* UT_ENGINE_H */
