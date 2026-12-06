/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the game loop. This file sees Cinnamon's headers
 * only; the thread, LCD, buttons, clock and heap arrive through
 * ut_engine.h. It is compiled into the localised Cinnamon object, so its
 * exit() and abort() are the game's, not the firmware's.
 ****************************************************************************/

#include "games/game_quit.h"
#include <setjmp.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* rvalue.h formats int32_t with %d, which is right where int32_t is int and
 * a -Wformat warning on ARM. The imported headers are not ours to fix. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat"
#include "data_win.h"
#include "file_system.h"
#include "log.h"
#include "runner.h"
#include "runner_gamepad.h"
#include "runner_keyboard.h"
#include "runner_mouse.h"
#include "sw_renderer.h"
#include "text_utils.h"
#include "utils.h"
#include "vm.h"
#pragma GCC diagnostic pop

#include "ut_audio.h"
#include "ut_engine.h"
#include "ut_fastpath.h"
#include "ut_input.h"
#ifdef SIMULATOR
#include "ut_harness.h"
#endif

/* Diagnostic: every frame inside a battle, with the draw-path counters.
 * Each log line is a disk write on the player, so this halves the fight's
 * frame rate; keep it 0 except for a profiling run. */
#define UT_FIGHT_LOG 0

FileSystem *ut_file_system_create(const char *data_dir, const char *save_dir);
void ut_file_system_destroy(FileSystem *fs);

/* The loader gives up by longjmp'ing here, so a bad data file returns to the
 * Games list instead of taking the player with it. */
static jmp_buf s_abort;
static int s_abort_ready;

void exit(int status)
{
    ut_log("UNDERTALE: exit(%d) requested\n", status);
    if (s_abort_ready)
        longjmp(s_abort, 1);
    ut_thread_exit();
}

void abort(void)
{
    ut_log("UNDERTALE: abort() requested\n");
    ut_log_flush();
    if (s_abort_ready)
        longjmp(s_abort, 1);
    ut_thread_exit();
}

static void ut_log_heap(const char *label)
{
    size_t used, peak, limit;

    ut_heap_stats(&used, &peak, &limit);
    ut_log("UNDERTALE: heap %s %u/%u MB (peak %u)\n", label,
           (unsigned)(used >> 20), (unsigned)(limit >> 20),
           (unsigned)(peak >> 20));
}

/* Where a frame's time goes. Draw is the whole draw pass, game code in draw
 * events included; raster is the part of it spent inside the renderer. */
enum { T_STEP, T_AUDIO, T_DRAW, T_RASTER, T_PRESENT, T_ROOM, T_COUNT };
static uint32_t s_sect_us[T_COUNT];
static uint32_t s_sect_t0;
/* Inside T_DRAW: the room's views (each instance's Draw events and their
 * raster), and the GUI layer. The rest is the frame's set-up and finish. */
static uint32_t s_draw_views_us, s_draw_gui_us;

static void sect_start(void)
{
    s_sect_t0 = ut_usec();
}

static void sect_end(int which)
{
    uint32_t now = ut_usec();

    s_sect_us[which] += now - s_sect_t0;
    s_sect_t0 = now;
}

static RendererVtable s_raw;

/* Raster time and calls by renderer entry point, logged with the sections. */
enum { R_SPRITE, R_PART, R_TILED, R_TEXT, R_RECT, R_SURFACE, R_CLEAR,
       R_END, R_FB, R_COUNT };
static const char *const s_raster_names[R_COUNT] =
    { "sprite", "part", "tiled", "text", "rect", "surface", "clear", "end",
      "fb" };
static uint32_t s_raster_us[R_COUNT];
static uint32_t s_raster_calls[R_COUNT];

/* On a frame that will not be shown, draws aimed at the screen are dropped.
 * Draws into other surfaces still happen: a later frame may show them. */
static Runner *s_runner;
static bool s_discard;

static bool discarded(Renderer *r)
{
    int32_t t;

    if (!s_discard)
        return false;
    t = SWRenderer_getTargetSurface(r);
    return t < 0 || t == s_runner->applicationSurfaceId;
}

bool ut_engine_draws_discarded(Renderer *renderer)
{
    return discarded(renderer);
}

#define RASTER(which, call) do { uint32_t t0_ = ut_usec(), d_; call; \
    d_ = ut_usec() - t0_; s_sect_us[T_RASTER] += d_; \
    s_raster_us[which] += d_; s_raster_calls[which]++; } while (0)
#define DRAW(which, call) do { if (!discarded(r)) RASTER(which, call); \
    } while (0)

static void p_drawSprite(Renderer *r, int32_t tp, float x, float y, float ox,
                         float oy, float xs, float ys, float ang, uint32_t c,
                         float a)
{
#ifdef SIMULATOR
    if (ut_fastpath_capture_active())
    {
        ut_fastpath_record_sprite(r, tp, x, y, ox, oy, xs, ys, ang, c, a);
        if (ut_fastpath_capture_swallow())
            return;
    }
#endif
    DRAW(R_SPRITE, s_raw.drawSprite(r, tp, x, y, ox, oy, xs, ys, ang, c, a));
}

static void p_drawSpritePart(Renderer *r, int32_t tp, int32_t sx, int32_t sy,
                             int32_t sw, int32_t sh, float x, float y,
                             float xs, float ys, float ang, float px, float py,
                             uint32_t c, float a)
{
#ifdef SIMULATOR
    uint32_t t0 = ut_usec();
#endif

    DRAW(R_PART, s_raw.drawSpritePart(r, tp, sx, sy, sw, sh, x, y, xs, ys, ang,
                                px, py, c, a));
#ifdef SIMULATOR
    {
        uint32_t d = ut_usec() - t0;

        if (d > 500)
            ut_log("UNDERTALE: part slow %u us tpag %d src %d,%d %dx%d dst "
                   "%d,%d scale %.2f,%.2f ang %.1f alpha %.2f\n",
                   (unsigned) d, tp, sx, sy, sw, sh, (int) x, (int) y,
                   xs, ys, ang, a);
    }
#endif
}

static void p_drawRectangle(Renderer *r, float x1, float y1, float x2,
                            float y2, uint32_t c, float a, bool outline)
{
    DRAW(R_RECT, s_raw.drawRectangle(r, x1, y1, x2, y2, c, a, outline));
}

/* The game names PC keys: on the title and Instruction screens, and as [Z],
 * [X] and [C] wherever a line asks for a key ("Press [X] to Finish"). The
 * player has no keyboard, so those tokens name the buttons it does have.
 * An escaped token ("\[C]", the fallen child's name) is left alone. */
static const char *ut_button_text(const char *text)
{
    static char buf[512];
    static const struct
    {
        const char *from;
        const char *to;
    } map[] =
    {
        { "[PRESS Z OR ENTER]", "[PRESS SELECT]" },
        { "[Z or ENTER]", "[Select]" },
        { "[X or SHIFT]", "[Wheel back]" },
        { "[C or CTRL]", "[Wheel forward]" },
        { "[Z / ENTER]", "[Select]" },
        { "[X / SHIFT]", "[Wheel back]" },
        { "[C / CTRL]", "[Wheel forward]" },
        { "[Z]", "[Select]" },
        { "[X]", "[Wheel back]" },
        { "[C]", "[Wheel forward]" },
        { "[F4] - Fullscreen", "Always fullscreen" },
        { "[Hold ESC] - Quit", "[Menu+Select] - Quit" },
    };
    const char *p = text;
    size_t out = 0;

    if (strchr(text, '[') == NULL)
        return text;

    while (*p != '\0')
    {
        size_t i;
        bool matched = false;

        if (p[0] == '\\' && p[1] != '\0')
        {
            if (out + 3 >= sizeof(buf))
                return text;
            buf[out++] = *p++;
            buf[out++] = *p++;
            continue;
        }
        /* Every token starts with '['. */
        for (i = 0; *p == '[' && i < sizeof(map) / sizeof(map[0]); i++)
        {
            size_t from = strlen(map[i].from);

            if (strncmp(p, map[i].from, from) == 0)
            {
                size_t to = strlen(map[i].to);

                if (out + to + 1 >= sizeof(buf))
                    return text;
                memcpy(buf + out, map[i].to, to);
                out += to;
                p += from;
                matched = true;
                break;
            }
        }
        if (!matched)
        {
            if (out + 2 >= sizeof(buf))
                return text;
            buf[out++] = *p++;
        }
    }
    buf[out] = '\0';
    return buf;
}

static void p_drawText(Renderer *r, const char *t, float x, float y, float xs,
                       float ys, float ang, float sep)
{
#ifdef SIMULATOR
    if (ut_fastpath_capture_active())
    {
        ut_fastpath_record_text(r, t, x, y, xs, ys, ang, sep);
        if (ut_fastpath_capture_swallow())
            return;
    }
#endif
    t = ut_button_text(t);
    DRAW(R_TEXT, s_raw.drawText(r, t, x, y, xs, ys, ang, sep));
}

static void p_drawTextColor(Renderer *r, const char *t, float x, float y,
                            float xs, float ys, float ang, int32_t c1,
                            int32_t c2, int32_t c3, int32_t c4, float a,
                            float sep)
{
#ifdef SIMULATOR
    if (ut_fastpath_capture_active())
    {
        ut_fastpath_record_text_color(r, t, x, y, xs, ys, ang, c1, c2, c3,
                                      c4, a, sep);
        if (ut_fastpath_capture_swallow())
            return;
    }
#endif
    t = ut_button_text(t);
    DRAW(R_TEXT, s_raw.drawTextColor(r, t, x, y, xs, ys, ang, c1, c2, c3, c4, a,
                               sep));
}

static void p_drawSpriteTiled(Renderer *r, int32_t tp, float ox, float oy,
                              float x, float y, float xs, float ys, bool tx,
                              bool ty, float rw, float rh, uint32_t c, float a)
{
    DRAW(R_TILED, s_raw.drawSpriteTiled(r, tp, ox, oy, x, y, xs, ys, tx, ty, rw, rh,
                                 c, a));
}

static void p_drawSurface(Renderer *r, int32_t id, int32_t sl, int32_t st,
                          int32_t sw, int32_t sh, float x, float y, float xs,
                          float ys, float ang, uint32_t c, float a)
{
    DRAW(R_SURFACE, s_raw.drawSurface(r, id, sl, st, sw, sh, x, y, xs, ys, ang, c, a));
}

static void p_clearScreen(Renderer *r, uint32_t c, float a)
{
    DRAW(R_CLEAR, s_raw.clearScreen(r, c, a));
}

static void p_endFrameEnd(Renderer *r)
{
    DRAW(R_END, s_raw.endFrameEnd(r));
}

/* Not timed: a room draws hundreds of circles of a few pixels each, and a
 * timer pair per circle costs more than the circle. */
static void p_fillFan(Renderer *r, float cx, float cy, float rx, float ry,
                      int32_t n, uint32_t c, float a)
{
    if (!discarded(r))
        s_raw.fillFan(r, cx, cy, rx, ry, n, c, a);
}

/* Times the renderer's pixel work by wrapping its heaviest entry points. */
static void profile_renderer(Renderer *r)
{
    RendererVtable *v = r->vtable;

    s_raw = *v;
    v->drawSprite = p_drawSprite;
    v->drawSpritePart = p_drawSpritePart;
    v->drawRectangle = p_drawRectangle;
    v->drawText = p_drawText;
    v->drawTextColor = p_drawTextColor;
    v->drawSpriteTiled = p_drawSpriteTiled;
    v->drawSurface = p_drawSurface;
    v->clearScreen = p_clearScreen;
    v->endFrameEnd = p_endFrameEnd;
    if (v->fillFan)
        v->fillFan = p_fillFan;
}

#ifdef SIMULATOR
/* ARM926 at 216 MHz. Setup costs are calibrated against the bench rooms;
 * pixel costs come from the inner loops in sw_renderer.o. */
#define SW_MODEL_HZ 216000000ull
#define SW_MODEL_WINDOW 150ull
#define SW_MODEL_AXIS_FAST_SETUP 800ull
#define SW_MODEL_AXIS_GEN_SETUP 28000ull
#define SW_MODEL_AFFINE_SETUP 30000ull
#define SW_MODEL_TRIANGLE_SETUP 30000ull
#define SW_MODEL_OPAQUE_PIXEL 22ull
#define SW_MODEL_COPY_PIXEL 4ull
#define SW_MODEL_ALPHA_PIXEL 80ull
#define SW_MODEL_COLOR_PIXEL 100ull
#define SW_MODEL_SCALED_PIXEL 10ull
#define SW_MODEL_FILL_SETUP 200ull
#define SW_MODEL_FILL_PIXEL 2ull
#define SW_MODEL_CLEAR_SETUP 100ull
#define SW_MODEL_CLEAR_PIXEL 2ull

static unsigned sw_model_ms10(const SWDrawStats *st)
{
    /* The 1:1 copies are charged as the row copy they are, not as the
     * sampling loop the other opaque pixels go through. */
    uint32_t copy = st->axis_copy_pixels;

    if (copy > st->axis_opaque_pixels)
        copy = st->axis_opaque_pixels;
    uint64_t c =
        (uint64_t)st->axis_fast_calls * SW_MODEL_AXIS_FAST_SETUP +
        (uint64_t)st->axis_generic_calls * SW_MODEL_AXIS_GEN_SETUP +
        (uint64_t)st->affine_calls * SW_MODEL_AFFINE_SETUP +
        (uint64_t)st->triangle_calls * SW_MODEL_TRIANGLE_SETUP +
        (uint64_t)(st->axis_opaque_pixels - copy) * SW_MODEL_OPAQUE_PIXEL +
        (uint64_t)copy * SW_MODEL_COPY_PIXEL +
        (uint64_t)st->axis_alpha_pixels * SW_MODEL_ALPHA_PIXEL +
        (uint64_t)st->axis_color_pixels * SW_MODEL_COLOR_PIXEL +
        (uint64_t)st->axis_scaled_pixels * SW_MODEL_SCALED_PIXEL +
        (uint64_t)st->affine_pixels * SW_MODEL_OPAQUE_PIXEL +
        (uint64_t)st->triangle_pixels * SW_MODEL_OPAQUE_PIXEL +
        (uint64_t)st->fill_calls * SW_MODEL_FILL_SETUP +
        (uint64_t)st->fill_pixels * SW_MODEL_FILL_PIXEL +
        (uint64_t)st->clear_calls * SW_MODEL_CLEAR_SETUP +
        (uint64_t)st->clear_pixels * SW_MODEL_CLEAR_PIXEL;

    return (unsigned)(c * 10000ull / (SW_MODEL_HZ * SW_MODEL_WINDOW));
}
#endif

/* Logs the game's own work per frame, sleep excluded, every 150 frames.
 * Section times are per game frame, skipped draws included. A test build
 * reports every 30: a script is a few hundred frames, and the windows then
 * show where a fight's time goes while it is happening. A normal player
 * build does not report: the block is a dozen lines, and writing them is a
 * pause the player sees. */
#define UT_STATS_EVERY 150
#ifdef UNDERTALE_DEVTEST
#undef UT_STATS_EVERY
#define UT_STATS_EVERY 30
#endif
#if defined(SIMULATOR) || defined(UNDERTALE_DEVTEST)
#define UT_STATS_LOG 1
#else
#define UT_STATS_LOG 0
#endif
static int s_stats_every = UT_STATS_EVERY;
/* A test's log written out after every stats block, so a freeze leaves it. */
static bool s_log_each_stats;

static void ut_frame_stats(uint64_t frame_us, bool drawn, Renderer *renderer)
{
    static uint64_t total_us, worst_us;
    static unsigned drawn_count;
    static uint32_t prev[T_COUNT];

    /* A frame over 150 ms (a room change, a load) gets its own lines. */
    if (frame_us > 150000)
    {
        ut_log("UNDERTALE: slow frame %d: %u ms: step %u, audio %u, draw %u "
               "(raster %u), present %u, room %u\n", ut_frames,
               (unsigned)(frame_us / 1000u),
               (unsigned)((s_sect_us[T_STEP] - prev[T_STEP]) / 1000u),
               (unsigned)((s_sect_us[T_AUDIO] - prev[T_AUDIO]) / 1000u),
               (unsigned)((s_sect_us[T_DRAW] - prev[T_DRAW]) / 1000u),
               (unsigned)((s_sect_us[T_RASTER] - prev[T_RASTER]) / 1000u),
               (unsigned)((s_sect_us[T_PRESENT] - prev[T_PRESENT]) / 1000u),
               (unsigned)((s_sect_us[T_ROOM] - prev[T_ROOM]) / 1000u));
        Runner_logLastStepPhases();
    }
#if UT_FIGHT_LOG
    if (renderer != NULL && s_runner != NULL && s_runner->currentRoom != NULL &&
        s_runner->currentRoom->name != NULL &&
        strstr(s_runner->currentRoom->name, "battle") != NULL)
    {
        static int fight_frames;

        if (fight_frames < 1800)
        {
            SWDrawStats st;
            uint32_t step = (uint32_t) ((s_sect_us[T_STEP] - prev[T_STEP]) / 1000u);
            uint32_t audio = (uint32_t) ((s_sect_us[T_AUDIO] - prev[T_AUDIO]) / 1000u);
            uint32_t draw = (uint32_t) ((s_sect_us[T_DRAW] - prev[T_DRAW]) / 1000u);
            uint32_t raster = (uint32_t) ((s_sect_us[T_RASTER] - prev[T_RASTER]) / 1000u);

            fight_frames++;
            SWRenderer_getDrawStats(renderer, &st);
            ut_log("FIGHT %d %s total %u step %u audio %u draw %u raster %u drawn %d inst %u\n",
                   ut_frames, s_runner->currentRoom->name,
                   (unsigned) (frame_us / 1000u), step, audio, draw, raster,
                   drawn ? 1 : 0, (unsigned) arrlenu(s_runner->instances));
            ut_log("FIGHT draw fast %u (%u px) gen %u (%u px) alpha %u opaque %u scaled %u crop %u miss %u/%u/%u/%u/%u\n",
                   (unsigned) st.axis_fast_calls,
                   (unsigned) st.axis_fast_pixels,
                   (unsigned) st.axis_generic_calls,
                   (unsigned) st.axis_generic_pixels,
                   (unsigned) st.axis_alpha_pixels,
                   (unsigned) st.axis_opaque_pixels,
                   (unsigned) st.axis_scaled_pixels,
                   (unsigned) st.crop_loads,
                   (unsigned) st.fast_miss[0], (unsigned) st.fast_miss[1],
                   (unsigned) st.fast_miss[2], (unsigned) st.fast_miss[3],
                   (unsigned) st.fast_miss[4]);
            if (fight_frames % 10 == 0)
            {
                size_t used, peak, limit;

                ut_heap_stats(&used, &peak, &limit);
                ut_log("FIGHT heap %u/%u peak %u MB\n",
                       (unsigned) (used >> 20), (unsigned) (limit >> 20),
                       (unsigned) (peak >> 20));
                if (s_runner->vmContext != NULL)
                    VM_logEventProfile(s_runner->vmContext, 10);
                Runner_logStepPhases(10);
            }
            SWRenderer_resetDrawStats(renderer);
        }
    }
#endif
    memcpy(prev, s_sect_us, sizeof(prev));

    total_us += frame_us;
    if (frame_us > worst_us)
        worst_us = frame_us;
    if (drawn)
        drawn_count++;
    if (UT_STATS_LOG && ut_frames % s_stats_every == 0)
    {
        size_t used, peak, limit;
        unsigned div = (unsigned) s_stats_every;
        static uint64_t last_underruns;
        struct ut_audio_stats as;

        size_t inst_total = arrlenu(s_runner->instances), inst_live = 0;
        for (size_t ii = 0; ii < inst_total; ii++)
            if (s_runner->instances[ii]->active)
                inst_live++;

        ut_heap_stats(&used, &peak, &limit);
        ut_audio_get_stats(&as);
        ut_log("UNDERTALE: frame %d, drawn %u/%d, work mean %u ms worst %u "
               "ms, heap %u/%u MB (peak %u), underruns %u, inst %u/%u\n", ut_frames,
               drawn_count, s_stats_every,
               (unsigned)(total_us / (1000u * div)),
               (unsigned)(worst_us / 1000u),
               (unsigned)(used >> 20), (unsigned)(limit >> 20),
               (unsigned)(peak >> 20),
               (unsigned)(as.underruns - last_underruns),
               (unsigned) inst_live, (unsigned) inst_total);
        last_underruns = as.underruns;
        ut_log("UNDERTALE: us/frame step %u, audio %u, draw %u (raster %u), "
               "present %u, room %u\n",
               (unsigned)(s_sect_us[T_STEP] / div),
               (unsigned)(s_sect_us[T_AUDIO] / div),
               (unsigned)(s_sect_us[T_DRAW] / div),
               (unsigned)(s_sect_us[T_RASTER] / div),
               (unsigned)(s_sect_us[T_PRESENT] / div),
               (unsigned)(s_sect_us[T_ROOM] / div));
        ut_log("UNDERTALE: draw us/frame views %u (raster in them), gui %u\n",
               (unsigned)(s_draw_views_us / div),
               (unsigned)(s_draw_gui_us / div));
        s_draw_views_us = 0;
        s_draw_gui_us = 0;
#ifdef SIMULATOR
        if (s_runner && s_runner->vmContext)
        {
            VMContext* v = s_runner->vmContext;

            ut_log("UNDERTALE: vm/frame real arith %u (%u int), cmp %u "
                   "(%u int), conv %u, libm %u, bbox %u (%u int, %u rot)\n",
                   (unsigned)(v->softStats.real_arith / div),
                   (unsigned)(v->softStats.real_arith_int / div),
                   (unsigned)(v->softStats.real_cmp / div),
                   (unsigned)(v->softStats.real_cmp_int / div),
                   (unsigned)(v->softStats.real_conv / div),
                   (unsigned)(v->softStats.libm_calls / div),
                   (unsigned)(v->softStats.bbox_calls / div),
                   (unsigned)(v->softStats.bbox_int / div),
                   (unsigned)(v->softStats.bbox_rotated / div));
            memset(&v->softStats, 0, sizeof(v->softStats));
        }
#endif
        {
            char line[256] = "";
            int len = 0;
            int i;

            for (i = 0; i < R_COUNT; i++)
            {
                if (s_raster_calls[i] == 0)
                    continue;
                len += snprintf(line + len, sizeof(line) - len,
                                " %s %u (%u)", s_raster_names[i],
                                (unsigned)(s_raster_us[i] / div),
                                (unsigned)(s_raster_calls[i] / div));
                if (len >= (int)sizeof(line))
                    break;
            }
            ut_log("UNDERTALE: raster us/frame (calls):%s\n", line);
            memset(s_raster_us, 0, sizeof(s_raster_us));
            memset(s_raster_calls, 0, sizeof(s_raster_calls));
        }
        {
            SWDrawStats st;

            SWRenderer_getDrawStats(renderer, &st);
#ifdef SIMULATOR
            {
                unsigned model10 = sw_model_ms10(&st);

                ut_log("UNDERTALE: model %u.%u ms raster on ARM926/216 "
                       "MHz\n", model10 / 10u, model10 % 10u);
            }
#endif
            ut_log("UNDERTALE: draws/frame axis-fast %u (%u px), axis-gen "
                   "%u (%u px), affine %u (%u px), tri %u (%u px)\n",
                   (unsigned)(st.axis_fast_calls / div),
                   (unsigned)(st.axis_fast_pixels / div),
                   (unsigned)(st.axis_generic_calls / div),
                   (unsigned)(st.axis_generic_pixels / div),
                   (unsigned)(st.affine_calls / div),
                   (unsigned)(st.affine_pixels / div),
                   (unsigned)(st.triangle_calls / div),
                   (unsigned)(st.triangle_pixels / div));
            ut_log("UNDERTALE: axis px/frame opaque %u, alpha %u, color "
                   "%u, scaled %u\n",
                   (unsigned)(st.axis_opaque_pixels / div),
                   (unsigned)(st.axis_alpha_pixels / div),
                   (unsigned)(st.axis_color_pixels / div),
                   (unsigned)(st.axis_scaled_pixels / div));
            ut_log("UNDERTALE: crop loads (total) %u, host clears "
                   "skipped %u\n", (unsigned)st.crop_loads,
                   (unsigned)st.host_clears_skipped);
            ut_log("UNDERTALE: fast-path misses (total) color %u, "
                   "transform %u, uv %u, scale %u, target %u\n",
                   (unsigned)st.fast_miss[SW_FAST_MISS_COLOR],
                   (unsigned)st.fast_miss[SW_FAST_MISS_TRANSFORM],
                   (unsigned)st.fast_miss[SW_FAST_MISS_UV],
                   (unsigned)st.fast_miss[SW_FAST_MISS_SCALE],
                   (unsigned)st.fast_miss[SW_FAST_MISS_TARGET]);
            if (s_runner)
                VM_logEventProfile(s_runner->vmContext, div);
            Runner_logStepPhases(div);
            ut_log("UNDERTALE: draws/frame fill %u (%u px), glyph %u, "
                   "surface %u (%u px), clear %u\n",
                   (unsigned)(st.fill_calls / div),
                   (unsigned)(st.fill_pixels / div),
                   (unsigned)(st.glyph_calls / div),
                   (unsigned)(st.surface_calls / div),
                   (unsigned)(st.surface_pixels / div),
                   (unsigned)(st.clear_calls / div));
            SWRenderer_resetDrawStats(renderer);
        }
        memset(s_sect_us, 0, sizeof(s_sect_us));
        memset(prev, 0, sizeof(prev));
        total_us = 0;
        worst_us = 0;
        drawn_count = 0;
        if (s_log_each_stats)
            ut_log_flush();
    }
}

static bool file_present(const char *path)
{
    FILE *f = fopen(path, "rb");

    if (!f)
        return false;
    fclose(f);
    return true;
}

/* One table: remapping a key is one line per action. The wheel is a pulse
 * rather than a held key, below. */
static const struct
{
    uint32_t bit;
    int32_t key;
} s_key_map[] =
{
    { UT_BTN_MENU,   VK_UP },
    { UT_BTN_PLAY,   VK_DOWN },
    { UT_BTN_LEFT,   VK_LEFT },
    { UT_BTN_RIGHT,  VK_RIGHT },
    { UT_BTN_SELECT, 'Z' },
    { UT_BTN_HOLD,   'C' },
};

#ifndef SIMULATOR
#include "ut_devtest.h"
/* Rockbox has no strdup, and the bench parsers below only need a copy of a
 * line they then tokenise. Test builds serve the bench knobs from a script
 * instead of the environment, so getenv is answered by the test module; in
 * a normal build it answers nothing and no knob is ever set. */
static char *ut_strdup(const char *s)
{
    size_t len = strlen(s) + 1;
    char *copy = (char *) malloc(len);

    if (copy != NULL)
        memcpy(copy, s, len);
    return copy;
}

#define strdup(s) ut_strdup(s)
#define getenv(name) ut_devtest_setting(name)
#endif

#define UT_WHEEL_FRAMES 6       /* ~200 ms at 30 fps */
#define UT_QUIT_FRAMES  30      /* one second at 30 fps */
#define UT_MAX_SKIP     4       /* at least one frame in five is drawn */

static bool s_bench_freeze_room;
static int s_bench_held_frame;  /* the last frame a room change was held */

/* Bench-only: create an object at a frame so one effect can be timed without
 * playing up to it. Coordinates default to the middle of the room. */
#define UT_SPAWN_MAX 4
static struct
{
    int frame;
    int32_t object;
    float x, y;
} s_spawn[UT_SPAWN_MAX];
static int s_spawn_count;
/* Sprite donor for a spawned effect: the object whose first instance lends
 * its sprite, scale, angle and alpha. */
static int32_t s_spawn_from = -1;
static int32_t s_spawn_sprite = -1;
/* A vapor object reads its particle table from mydata, which the death
 * script fills in. The harness can supply a table to time the same cloud. */
static int s_dust_rows, s_dust_cols, s_dust_wd = 1;

static void ut_parse_spawns(DataWin *data_win)
{
    const char *spec = getenv("UNDERTALE_SPAWN");
    char *copy;
    char *save = NULL;
    char *tok;

    {
        const char *dust = getenv("UNDERTALE_SPAWN_DUST");

        if (dust != NULL)
            sscanf(dust, "%d:%d:%d", &s_dust_rows, &s_dust_cols,
                   &s_dust_wd);
        if (s_dust_rows > 0 && s_dust_cols <= 0)
            s_dust_cols = s_dust_rows;
    }
    if (!spec || !*spec)
        return;
    copy = strdup(spec);
    if (!copy)
        return;
    for (tok = strtok_r(copy, ",", &save);
         tok && s_spawn_count < UT_SPAWN_MAX;
         tok = strtok_r(NULL, ",", &save))
    {
        char *fields[4];
        char *p = tok;
        int n = 1;
        int32_t object = -1;
        uint32_t i;

        fields[0] = p;
        while (n < 4 && (p = strchr(p, ':')) != NULL)
        {
            *p++ = '\0';
            fields[n++] = p;
        }
        if (n < 2)
        {
            ut_log("UNDERTALE: SPAWN needs frame:object\n");
            continue;
        }
        for (i = 0; i < data_win->objt.count; i++)
        {
            if (strcmp(data_win->objt.objects[i].name, fields[1]) == 0)
            {
                object = (int32_t)i;
                break;
            }
        }
        if (object < 0)
        {
            ut_log("UNDERTALE: no object named %s for SPAWN\n", fields[1]);
            continue;
        }
        s_spawn[s_spawn_count].frame = atoi(fields[0]);
        s_spawn[s_spawn_count].object = object;
        s_spawn[s_spawn_count].x = n > 2 ? (float)atoi(fields[2]) : 160.0f;
        s_spawn[s_spawn_count].y = n > 3 ? (float)atoi(fields[3]) : 120.0f;
        ut_log("UNDERTALE: spawn %s at frame %d (%d,%d)\n", fields[1],
               s_spawn[s_spawn_count].frame,
               (int)s_spawn[s_spawn_count].x,
               (int)s_spawn[s_spawn_count].y);
        s_spawn_count++;
    }
    free(copy);
}

static void ut_run_spawns(Runner *runner)
{
    int i;

    for (i = 0; i < s_spawn_count; i++)
    {
        Instance *inst;

        if (s_spawn[i].frame != ut_frames)
            continue;
        inst = Runner_createInstance(runner, s_spawn[i].x, s_spawn[i].y,
                                     s_spawn[i].object);
        if (!inst)
        {
            ut_log("UNDERTALE: could not spawn %s\n",
                   runner->dataWin->objt.objects[s_spawn[i].object].name);
            continue;
        }
        if (s_spawn_sprite >= 0)
        {
            inst->spriteIndex = s_spawn_sprite;
            inst->imageIndex = 0;
            inst->imageXscale = 1.0f;
            inst->imageYscale = 1.0f;
            inst->imageAngle = 0.0f;
            inst->imageAlpha = 1.0f;
        }
        else if (s_spawn_from >= 0)
        {
            size_t n = arrlenu(runner->instances);
            size_t j;

            for (j = 0; j < n; j++)
            {
                Instance *src = runner->instances[j];

                if (src == inst || src->destroyed ||
                    src->objectIndex != s_spawn_from)
                    continue;
                inst->spriteIndex = src->spriteIndex;
                inst->imageIndex = src->imageIndex;
                inst->imageXscale = src->imageXscale;
                inst->imageYscale = src->imageYscale;
                inst->imageAngle = src->imageAngle;
                inst->imageAlpha = src->imageAlpha;
                break;
            }
        }
#ifdef SIMULATOR
        /* The dust cloud is a bench feature of the simulator's fastpath. */
        if (s_dust_rows > 0 &&
            strstr(runner->dataWin->objt.objects[s_spawn[i].object].name,
                   "obj_vaporized") != NULL)
            ut_fastpath_dust_table(runner, inst, s_dust_rows, s_dust_cols,
                                   s_dust_wd);
#endif
        ut_log("UNDERTALE: spawned %s at frame %d sprite %d\n",
               runner->dataWin->objt.objects[s_spawn[i].object].name,
               ut_frames, (int)inst->spriteIndex);
    }
}

/* Room jumps scripted at a frame, through the same transition a door or an
 * encounter uses. Up to four; names are resolved once. */
#define UT_ROOM_AT_MAX 4
static struct
{
    int frame;
    int32_t room;
} s_room_at[UT_ROOM_AT_MAX];
static int s_room_at_count;

static uint32_t s_prev_bits;
static int s_x_frames;
static int s_c_frames;
static int s_quit_frames;
static int s_quit;

static void input_frame(Runner *runner)
{
    RunnerKeyboardState *kb = runner->keyboard;
    uint32_t bits = ut_buttons();
    uint32_t changed = bits ^ s_prev_bits;
    unsigned i;

    for (i = 0; i < sizeof(s_key_map) / sizeof(s_key_map[0]); i++)
    {
        if (changed & s_key_map[i].bit)
        {
            if (bits & s_key_map[i].bit)
                RunnerKeyboard_onKeyDown(kb, s_key_map[i].key);
            else
                RunnerKeyboard_onKeyUp(kb, s_key_map[i].key);
        }
    }

    if ((bits & UT_BTN_SCROLL_BACK) && !(s_prev_bits & UT_BTN_SCROLL_BACK))
    {
        if (s_x_frames == 0)
            RunnerKeyboard_onKeyDown(kb, 'X');
        s_x_frames = UT_WHEEL_FRAMES;
    }
    if ((bits & UT_BTN_SCROLL_FWD) && !(s_prev_bits & UT_BTN_SCROLL_FWD))
    {
        if (s_c_frames == 0)
            RunnerKeyboard_onKeyDown(kb, 'C');
        s_c_frames = UT_WHEEL_FRAMES;
    }
    if (s_x_frames > 0 && --s_x_frames == 0)
        RunnerKeyboard_onKeyUp(kb, 'X');
    if (s_c_frames > 0 && --s_c_frames == 0)
        RunnerKeyboard_onKeyUp(kb, 'C');

    if ((bits & (UT_BTN_MENU | UT_BTN_SELECT)) ==
        (UT_BTN_MENU | UT_BTN_SELECT))
    {
        if (++s_quit_frames >= UT_QUIT_FRAMES)
            s_quit = 1;
    }
    else
    {
        s_quit_frames = 0;
    }

    s_prev_bits = bits;
}

static void set_window_title(const char *title)
{
    (void)title;
}

static bool get_window_size(int32_t *w, int32_t *h)
{
    *w = UT_SCREEN_W;
    *h = UT_SCREEN_H;
    return true;
}

static void set_window_size(int32_t w, int32_t h)
{
    (void)w;
    (void)h;
}

static bool window_has_focus(void)
{
    return true;
}

static void set_cursor(int32_t cursor)
{
    (void)cursor;
}

/* ---- The credits splash: who brought the game to the iPod, drawn with the
 * game's own fonts and SOUL and voiced with its own sounds, before the
 * first room. Any button but Hold skips it. */

int ut_show_splash;

#define UT_SPLASH_FRAMES 230
#define UT_GREY   0xA0A0A0u     /* BGR, as the renderer takes colours */
#define UT_WHITE  0xFFFFFFu
#define UT_YELLOW 0x00FFFFu
#define UT_RED    0x0000FFu

/* The index of the resource called `want` in a DataWin table, or -1. */
#define UT_NAMED(table, count, want)                                       \
    ({                                                                     \
        int32_t found_ = -1;                                               \
        for (uint32_t i_ = 0; i_ < (count) && found_ < 0; i_++)            \
            if ((table)[i_].name && strcmp((table)[i_].name, want) == 0)   \
                found_ = (int32_t)i_;                                      \
        found_;                                                            \
    })

/* 0..1, easing out over `frames` frames from `start`. */
static float ut_splash_in(int f, int start, int frames)
{
    float p = (float)(f - start) / (float)frames;

    if (p <= 0.0f)
        return 0.0f;
    if (p >= 1.0f)
        return 1.0f;
    p = 1.0f - p;
    return 1.0f - p * p * p;
}

static void ut_splash_text(Renderer *r, int32_t font, const char *text,
                           int len, float y, uint32_t colour, float alpha)
{
    char buf[32];
    float w;

    if (font < 0 || alpha <= 0.0f)
        return;
    /* Placed by the whole line, so a name being typed grows rightwards. */
    w = TextUtils_measureLineWidth(&r->dataWin->font.fonts[font], text,
                                   (int32_t)strlen(text));
    snprintf(buf, sizeof(buf), "%.*s", len, text);
    r->drawFont = font;
    r->drawHalign = 0;
    r->drawColor = colour;
    r->drawAlpha = alpha;
    r->vtable->drawText(r, buf, (float)(int)(160.0f - w / 2.0f), y, 1.0f,
                        1.0f, 0.0f, -1.0f);
}

/* A line fading in as it slides up into place. */
static void ut_splash_push(Renderer *r, int f, int start, int32_t font,
                           const char *text, float y, uint32_t colour,
                           float push)
{
    float p = ut_splash_in(f, start, 12);

    ut_splash_text(r, font, text, 99, y + (1.0f - p) * push, colour, p);
}

/* A name typed a letter every 2 frames, a text blip for each letter. */
static void ut_splash_type(Renderer *r, AudioSystem *a, int32_t blip, int f,
                           int start, int32_t font, const char *text,
                           float y, uint32_t colour)
{
    int n = (f - start) / 2 + 1;
    int len = (int)strlen(text);

    if (f < start)
        return;
    if ((f - start) % 2 == 0 && n <= len && blip >= 0)
        a->vtable->playSound(a, blip, 0, false);
    ut_splash_text(r, font, text, n < len ? n : len, y, colour, 1.0f);
}

static void ut_splash(Runner *runner)
{
    DataWin *dw = runner->dataWin;
    Renderer *r = runner->renderer;
    AudioSystem *a = runner->audioSystem;
    int32_t maintext = UT_NAMED(dw->font.fonts, dw->font.count, "fnt_maintext");
    int32_t big = UT_NAMED(dw->font.fonts, dw->font.count, "fnt_main");
    int32_t small = UT_NAMED(dw->font.fonts, dw->font.count, "fnt_small");
    int32_t heart = UT_NAMED(dw->sprt.sprites, dw->sprt.count, "spr_heart");
    int32_t blip = UT_NAMED(dw->sond.sounds, dw->sond.count, "SND_TXT2");
    int32_t noise = UT_NAMED(dw->sond.sounds, dw->sond.count, "mus_intronoise");
    int32_t ding = UT_NAMED(dw->sond.sounds, dw->sond.count, "snd_select");
    uint64_t next = ut_now_us();
    bool armed = false;
    /* The first room makes the cameras, so the splash brings its own. */
    GMLCamera camera = { .viewWidth = UT_SCREEN_W, .viewHeight = UT_SCREEN_H };

    Runner_updateCameraViewSimple(&camera);

    for (int f = 0; f <= UT_SPLASH_FRAMES; f++)
    {
        uint32_t held = ut_buttons() & ~UT_BTN_HOLD;
        int32_t w, h;
        const uint16_t *fb;

        /* The press that launched the game is let go first. */
        if (!held)
            armed = true;
        else if (armed || game_quit_requested())
            break;

        SWRenderer_clearFrameBuffer(r, 0);
        r->vtable->beginFrame(r, UT_SCREEN_W, UT_SCREEN_H, UT_SCREEN_W,
                              UT_SCREEN_H);
        r->vtable->beginView(r, 0, 0, UT_SCREEN_W, UT_SCREEN_H, 0, 0,
                             UT_SCREEN_W, UT_SCREEN_H, 0.0f);
        r->vtable->applyProjection(r, &camera.viewMatrix,
                                   &camera.projectionMatrix);
        if (f >= 10 && heart >= 0)
        {
            float p = ut_splash_in(f, 10, 10);

            Renderer_drawSpriteExt(r, heart, 0, 152.0f, 28.0f - (1.0f - p) * 10.0f,
                                   1.0f, 1.0f, 0.0f, UT_RED, p);
            if (f == 10 && noise >= 0)
                a->vtable->playSound(a, noise, 0, false);
        }
        ut_splash_push(r, f, 34, maintext, "BROUGHT TO THE iPOD BY", 64.0f,
                       UT_GREY, 8.0f);
        ut_splash_type(r, a, blip, f, 50, big, "Zeyphers", 80.0f, UT_WHITE);
        ut_splash_push(r, f, 90, maintext, "SPECIAL THANKS", 130.0f, UT_GREY,
                       8.0f);
        ut_splash_type(r, a, blip, f, 106, big, "Cinnamon", 146.0f,
                       UT_YELLOW);
        ut_splash_push(r, f, 130, small, "BY PROJECT SUNSHINE", 186.0f,
                       UT_GREY, 4.0f);
        if (f == 130 && ding >= 0)
            a->vtable->playSound(a, ding, 0, false);
        /* The end fades to black. */
        if (f > UT_SPLASH_FRAMES - 20)
            r->vtable->drawRectangle(r, 0.0f, 0.0f, UT_SCREEN_W, UT_SCREEN_H,
                                     0, ut_splash_in(f, UT_SPLASH_FRAMES - 20,
                                                     15) * 1.0f, false);
        r->vtable->endView(r);
        r->vtable->endFrameInit(r);
        r->vtable->endFrameEnd(r);
        fb = SWRenderer_getFrameBuffer(r, &w, &h);
        if (fb)
            ut_present_frame(fb, w, h);

        a->vtable->update(a, 1.0f / 30.0f);
        ut_audio_pump();
        next += 1000000u / 30u;
        while (ut_now_us() < next)
            ut_sleep_us((uint32_t)(next - ut_now_us()));
    }
    a->vtable->stopAll(a);
    r->drawAlpha = 1.0f;
    r->drawColor = UT_WHITE;
    r->drawFont = -1;
    r->drawHalign = 0;
}

static bool ut_data_file(const char *dir, char *path, size_t len)
{
    snprintf(path, len, "%s/game.ios", dir);
    if (file_present(path))
        return true;
    snprintf(path, len, "%s/data.win", dir);
    return file_present(path);
}

static DataWin *ut_parse_data_win(const char *path)
{
    DataWinParserOptions options = {0};
    DataWin *dw;
    uint32_t i;

    options.parseGen8 = true;
    options.parseOptn = true;
    options.parseLang = true;
    options.parseExtn = true;
    options.parseSond = true;
    options.parseAgrp = true;
    options.parseSprt = true;
    options.parseBgnd = true;
    options.parsePath = true;
    options.parseScpt = true;
    options.parseGlob = true;
    options.parseShdr = true;
    options.parseFont = true;
    options.parseTmln = true;
    options.parseObjt = true;
    options.parseRoom = true;
    options.parseTpag = true;
    options.parseCode = true;
    options.parseVari = true;
    options.parseFunc = true;
    options.parseStrg = true;
    options.parseTxtr = true;
    options.parseAudo = true;
    options.skipLoadingPreciseMasksForNonPreciseSprites = true;
    options.loadType = DATAWINLOADTYPE_LOAD_PER_CHUNK;
    options.lazyLoadRooms = true;
    options.lazyLoadTextures = true;
    options.lazyLoadAudio = true;

    dw = DataWin_parse(path, options);
    /* The key names are swapped in the strings themselves, so a line is
     * measured (and centred) with the text it shows. */
    for (i = 0; dw && i < dw->strg.count; i++)
    {
        const char *s = dw->strg.strings[i];
        const char *t = s ? ut_button_text(s) : s;
        char *copy;

        if (t == s || strcmp(t, s) == 0)
            continue;
        copy = malloc(strlen(t) + 1);
        if (copy)
            dw->strg.strings[i] = strcpy(copy, t);
    }
    return dw;
}

/* Sets GML globals from UNDERTALE_GLOBALS="name=value,..." before a step,
 * so a bench can trigger an encounter (global.encounter) or pick a battle
 * group (global.battlegroup) the way a scripted encounter does.
 * "name[i]=value" sets one element of an existing array (global.flag). */
static void ut_apply_globals(Runner *runner)
{
    const char *spec = getenv("UNDERTALE_GLOBALS");
    VMContext *gvm;
    Instance *global;
    char *copy;
    char *save = NULL;
    char *tok;

    if (spec == NULL || *spec == '\0')
        return;
    gvm = runner->vmContext;
    global = gvm->globalScopeInstance;
    if (global == NULL)
        return;
    copy = strdup(spec);
    if (copy == NULL)
        return;
    for (tok = strtok_r(copy, ",", &save); tok != NULL;
         tok = strtok_r(NULL, ",", &save))
    {
        char *eq = strchr(tok, '=');

        if (eq == NULL)
            continue;
        *eq++ = '\0';
        {
            char *br = strchr(tok, '[');

            if (br != NULL)
            {
                int idx = atoi(br + 1);
                RValue arr;
                RValue *slot;

                *br = '\0';
                arr = Instance_getSelfVar(global,
                                          VM_getOrAllocateVarID(gvm, tok));
                if (arr.type != RVALUE_ARRAY || idx < 0)
                    continue;
                GMLArray_growTo(arr.array, idx + 1);
                slot = GMLArray_slot(arr.array, idx);
                if (slot != NULL)
                    *slot = RValue_makeReal((GMLReal) atoi(eq));
                continue;
            }
        }
        Instance_setSelfVar(global, VM_getOrAllocateVarID(gvm, tok),
                            RValue_makeReal((GMLReal) atoi(eq)));
    }
    free(copy);
}

int ut_engine_run(const char *dir)
{
    char path[256];
    char save_dir[256];
    DataWin *volatile data_win = NULL;
    VMContext *volatile vm = NULL;
    Renderer *volatile renderer = NULL;
    FileSystem *volatile fs = NULL;
    AudioSystem *volatile audio = NULL;
    Runner *volatile runner = NULL;
    char *game_argv[1] = { (char *)"undertale" };
    volatile int result = UT_ERR_LOAD;
    volatile bool aborted = false;
    int speed = 30;
    volatile int skipped = 0;
    uint64_t next_frame;
#ifdef SIMULATOR
    int draw_every = 0;
    volatile uint64_t parse_us = 0;
    volatile uint64_t frame_total_us = 0;
    volatile uint64_t frame_worst_us = 0;
    volatile int measured_frames = 0;
#endif

    if (!ut_data_file(dir, path, sizeof(path)))
    {
        ut_log("UNDERTALE: no game.ios or data.win in %s\n", dir);
        return UT_ERR_NO_DATA;
    }

    ut_log("UNDERTALE: loading %s\n", path);

    s_abort_ready = 1;
    if (setjmp(s_abort) != 0)
    {
        ut_log("UNDERTALE: loader aborted\n");
        aborted = true;
        goto cleanup;
    }

    {
#ifdef SIMULATOR
        uint64_t t0 = ut_now_us();
#endif
        data_win = ut_parse_data_win(path);
#ifdef SIMULATOR
        parse_us = ut_now_us() - t0;
#endif
    }
    if (!data_win)
    {
        ut_log("UNDERTALE: DataWin_parse failed\n");
        goto cleanup;
    }
    ut_log("UNDERTALE: parsed \"%s\" (WAD %u)\n",
           data_win->gen8.name, data_win->gen8.wadVersion);
    ut_log_heap("after parse");

    vm = VM_create(data_win);
    ut_fastpath_init(vm);
#ifdef SIMULATOR
    {
        const char *dump = getenv("UNDERTALE_DUMP_CODE");

        if (getenv("UNDERTALE_LIST_ROOMS"))
        {
            for (uint32_t i = 0; i < data_win->room.count; i++)
                fprintf(stderr, "ROOM %u %s\n", (unsigned)i,
                        data_win->room.rooms[i].name ?
                        data_win->room.rooms[i].name : "?");
        }

        {
            const char *font = getenv("UNDERTALE_DUMP_FONT");

            if (font && *font && (uint32_t) atoi(font) < data_win->font.count)
            {
                const Font *f = &data_win->font.fonts[atoi(font)];

                fprintf(stderr, "FONT %s em %.1f scale %.2f,%.2f aa %u "
                        "glyphs %u max height %u\n", f->name, f->emSize,
                        f->scaleX, f->scaleY, (unsigned) f->antiAliasing,
                        (unsigned) f->glyphCount,
                        (unsigned) f->maxGlyphHeight);
                for (uint32_t g = 0; g < f->glyphCount; g++)
                    fprintf(stderr, "GLYPH %d '%c' %ux%u at %u,%u shift %d "
                            "offset %d\n", f->glyphs[g].character,
                            f->glyphs[g].character < 127 &&
                            f->glyphs[g].character > 31 ?
                            f->glyphs[g].character : '?',
                            f->glyphs[g].sourceWidth,
                            f->glyphs[g].sourceHeight,
                            f->glyphs[g].sourceX, f->glyphs[g].sourceY,
                            f->glyphs[g].shift, f->glyphs[g].offset);
            }
        }

        if (dump && *dump)
        {
            for (uint32_t i = 0; i < data_win->code.count; i++)
            {
                if (strcmp(data_win->code.entries[i].name, dump) == 0)
                {
                    VM_disassemble(vm, (int32_t)i);
                    break;
                }
            }
        }
    }
#endif
#ifdef ENABLE_VM_GML_PROFILER
    {
        const char *profile = getenv("UNDERTALE_PROFILE");

        if (profile && *profile && *profile != '0')
            Profiler_setEnabled(&vm->profiler, true);
    }
#endif
    renderer = SWRenderer_create();
    if (renderer)
        SWRenderer_setGameDir(renderer, dir);
    ut_log_heap("after vm+renderer");
    snprintf(save_dir, sizeof(save_dir), "%s/save", dir);
    fs = ut_file_system_create(dir, save_dir);
    audio = ut_audio_create();
    if (!vm || !renderer || !fs || !audio)
    {
        ut_log("UNDERTALE: could not create runtime objects\n");
        goto cleanup;
    }
    profile_renderer(renderer);

    runner = Runner_create(data_win, vm, renderer, fs, audio);
    s_runner = runner;
    if (!runner)
    {
        ut_log("UNDERTALE: Runner_create failed\n");
        goto cleanup;
    }

    runner->osType = OS_WINDOWS;
    runner->setWindowTitle = set_window_title;
    runner->getWindowSize = get_window_size;
    runner->setWindowSize = set_window_size;
    runner->windowHasFocus = window_has_focus;
    runner->setCursor = set_cursor;
    Runner_setGameArgs(runner, game_argv, 1);
    if (ut_show_splash)
        ut_splash(runner);
    Runner_initFirstRoom(runner);

    ut_log("UNDERTALE: first room %s\n",
           runner->currentRoom ? runner->currentRoom->name : "(none)");

    /* One session's bench state must not reach the next game. */
    s_bench_freeze_room = false;
    s_bench_held_frame = -2;
    s_spawn_count = 0;
    ut_apply_globals(runner);

    /* A bench can start directly in a named room instead of scripting its way
     * through the opening. The room transition runs the same code as walking
     * in, so the room's own Create and Room Start events still fire. */
    {
        const char *start_room = getenv("UNDERTALE_START_ROOM");

        if (start_room && *start_room)
        {
            DataWin *dw = runner->dataWin;
            int32_t index = -1;

            for (uint32_t i = 0; i < dw->room.count; i++)
            {
                if (strcmp(dw->room.rooms[i].name, start_room) == 0)
                {
                    index = (int32_t)i;
                    break;
                }
            }
            if (index >= 0 && index != runner->currentRoomIndex)
            {
                const char *allow = getenv("UNDERTALE_ALLOW_ROOMS");

                Runner_startRoomForBench(runner, index);
                s_bench_freeze_room = !(allow && *allow && *allow != '0');
                ut_log("UNDERTALE: start room %s (room %d), room changes %s\n",
                       start_room, (int)index,
                       s_bench_freeze_room ? "frozen" : "allowed");
            }
            else if (index < 0)
            {
                ut_log("UNDERTALE: no room named %s\n", start_room);
            }
        }
    }

    {
        const char *at = getenv("UNDERTALE_ROOM_AT");

        s_room_at_count = 0;    /* a batch runs the engine once a script */
        if (at && *at)
        {
            char *copy = strdup(at);
            char *save = NULL;
            char *tok;

            for (tok = strtok_r(copy, ",", &save);
                 tok && s_room_at_count < UT_ROOM_AT_MAX;
                 tok = strtok_r(NULL, ",", &save))
            {
                char *sep = strchr(tok, ':');
                int32_t room = -1;

                if (!sep)
                    continue;
                *sep++ = '\0';
                for (uint32_t i = 0; i < data_win->room.count; i++)
                {
                    if (strcmp(data_win->room.rooms[i].name, sep) == 0)
                    {
                        room = (int32_t)i;
                        break;
                    }
                }
                if (room < 0)
                {
                    ut_log("UNDERTALE: no room named %s for ROOM_AT\n", sep);
                    continue;
                }
                s_room_at[s_room_at_count].frame = atoi(tok);
                s_room_at[s_room_at_count].room = room;
                s_room_at_count++;
                ut_log("UNDERTALE: room %s at frame %d\n", sep,
                       s_room_at[s_room_at_count - 1].frame);
            }
            free(copy);
        }
    }
#ifdef SIMULATOR
    /* A bench can execute one named code entry once, to reproduce a script
     * the game only reaches through a particular battle group. */
    {
        const char *name = getenv("UNDERTALE_CALL_CODE");

        if (name && *name)
        {
            uint32_t i;

            for (i = 0; i < data_win->code.count; i++)
            {
                if (data_win->code.entries[i].name != NULL &&
                    strcmp(data_win->code.entries[i].name, name) == 0)
                {
                    RValue result = VM_callCodeIndex(runner->vmContext,
                                                     (int32_t) i, NULL, 0);

                    RValue_free(&result);
                    ut_log("UNDERTALE: called %s\n", name);
                    break;
                }
            }
        }
    }
#endif
    ut_parse_spawns(data_win);
    {
        const char *from = getenv("UNDERTALE_SPAWN_FROM");

        if (from && *from)
        {
            uint32_t i;

            for (i = 0; i < data_win->objt.count; i++)
            {
                if (strcmp(data_win->objt.objects[i].name, from) == 0)
                {
                    s_spawn_from = (int32_t)i;
                    break;
                }
            }
            if (s_spawn_from < 0)
                ut_log("UNDERTALE: no object named %s for SPAWN_FROM\n",
                       from);
        }
    }
    {
        const char *name = getenv("UNDERTALE_SPAWN_SPRITE");

        if (name && *name)
        {
            uint32_t i;

            for (i = 0; i < data_win->sprt.count; i++)
            {
                if (strcmp(data_win->sprt.sprites[i].name, name) == 0)
                {
                    s_spawn_sprite = (int32_t)i;
                    break;
                }
            }
            if (s_spawn_sprite < 0)
                ut_log("UNDERTALE: no sprite named %s for SPAWN_SPRITE\n",
                       name);
        }
    }
    ut_log_heap("after first room");
    ut_log_flush();

    s_quit = 0;
    s_prev_bits = 0;
    s_x_frames = 0;
    s_c_frames = 0;
    s_quit_frames = 0;
    next_frame = ut_now_us();
    {
        const char *stats = getenv("UNDERTALE_STATS_EVERY");
        int every = stats ? atoi(stats) : 0;

        s_stats_every = every > 0 ? every : UT_STATS_EVERY;
        s_log_each_stats = getenv("UNDERTALE_LOG_FLUSH") != NULL;
    }
#ifdef SIMULATOR
    {
        const char *every = getenv("UNDERTALE_DRAW_EVERY");

        draw_every = every ? atoi(every) : 0;
    }
#endif

    while (!s_quit && !runner->shouldExit)
    {
        uint64_t frame_t0 = ut_now_us();
        bool draw;

#ifdef SIMULATOR
        ut_harness_frame_begin();
#endif
        RunnerKeyboard_beginFrame(runner->keyboard);
        RunnerGamepad_beginFrame(runner->gamepads);
        RunnerMouse_beginFrame(runner->mouse);
        input_frame(runner);
        ut_run_spawns(runner);
        sect_start();

        speed = (runner->currentRoom && runner->currentRoom->speed > 0)
                    ? (int)runner->currentRoom->speed : 30;
        runner->deltaTime = 1000000.0 / (double)speed;

        ut_apply_globals(runner);
        Runner_step(runner);
        sect_end(T_STEP);
        audio->vtable->update(audio, (float)(runner->deltaTime / 1000000.0));
        sect_end(T_AUDIO);

        /* The game keeps its own speed by not showing frames: a frame that
         * starts a whole frame late is not shown, up to UT_MAX_SKIP in a
         * row. Its draw events still run, since the game keeps state in
         * them; only their drawing to the screen is dropped. */
        draw = frame_t0 < next_frame + 1000000u / (unsigned)speed ||
               skipped >= UT_MAX_SKIP;
#ifdef SIMULATOR
        if (draw_every > 0)
            draw = ut_frames % draw_every == 0;
#endif
        skipped = draw ? 0 : skipped + 1;
        s_discard = !draw;

        {
            if (draw)
                RASTER(R_FB, SWRenderer_clearFrameBuffer(renderer, 0));

            if (!runner->appSurfaceEnabled)
            {
                runner->applicationWidth = UT_SCREEN_W;
                runner->applicationHeight = UT_SCREEN_H;
                runner->usingAppSurface = false;
            }
            else
            {
                if (runner->applicationWidth <= 0 ||
                    runner->applicationHeight <= 0)
                {
                    runner->applicationWidth =
                        (int32_t)data_win->gen8.defaultWindowWidth;
                    runner->applicationHeight =
                        (int32_t)data_win->gen8.defaultWindowHeight;
                }
                runner->usingAppSurface = true;
            }

            {
                int32_t game_w = runner->applicationWidth;
                int32_t game_h = runner->applicationHeight;
                int32_t fb_w = 0, fb_h = 0;
                const uint16_t *fb;

                Runner_drawPre(runner, UT_SCREEN_W, UT_SCREEN_H);
                Runner_beginFrame(runner, game_w, game_h, UT_SCREEN_W,
                                  UT_SCREEN_H, UT_SCREEN_W, UT_SCREEN_H);
                Runner_updateMousePosition(runner, UT_SCREEN_W, UT_SCREEN_H,
                                           0, 0);
                {
                    uint32_t v0 = ut_usec();

                    Runner_drawViews(runner, game_w, game_h, false);
                    s_draw_views_us += ut_usec() - v0;
                }
                renderer->vtable->endFrameInit(renderer);
                Runner_drawPost(runner, UT_SCREEN_W, UT_SCREEN_H);
                renderer->vtable->endFrameEnd(renderer);
                {
                    uint32_t g0 = ut_usec();

                    Runner_drawGUI(runner, UT_SCREEN_W, UT_SCREEN_H, game_w,
                                   game_h);
                    s_draw_gui_us += ut_usec() - g0;
                }

                sect_end(T_DRAW);
                s_discard = false;
                fb = SWRenderer_getFrameBuffer(renderer, &fb_w, &fb_h);
                if (fb && draw)
                {
                    ut_present_frame(fb, fb_w, fb_h);
                    sect_end(T_PRESENT);
#ifdef SIMULATOR
                    ut_harness_frame_end(fb, fb_w, fb_h);
#endif
                }
            }
        }
        ut_frames++;

        sect_start();
        {
            bool room_change = true;
            bool jump = false;
            int32_t i;

            for (i = 0; i < s_room_at_count; i++)
            {
                if (ut_frames == s_room_at[i].frame)
                {
                    runner->pendingRoom = s_room_at[i].room;
                    jump = true;
                }
            }
            if (s_bench_freeze_room && !jump)
            {
                /* Logged once per stretch of held frames. The room sweep
                 * stops counting at a door: a player held on one starts a
                 * new fade-out every frame. */
                if (runner->pendingRoom >= 0)
                {
                    if (ut_frames != s_bench_held_frame + 1)
                        ut_log("UNDERTALE: frame %d: room change held\n",
                               ut_frames);
                    s_bench_held_frame = ut_frames;
                }
                runner->pendingRoom = -1;
            }
            room_change = jump || !s_bench_freeze_room;
            if (room_change)
            {
                /* A room load can outlast the audio queue. */
                bool loading = runner->pendingRoom >= 0;

                uint32_t load_start = ut_usec();

                if (loading)
                    ut_audio_pump();
                Runner_handlePendingRoomChange(runner);
                if (loading)
                {
                    ut_audio_pump();
                    ut_log("UNDERTALE: room load %u ms\n",
                           (unsigned)((ut_usec() - load_start) / 1000u));
                    ut_log_flush();
                }
            }
        }
        sect_end(T_ROOM);

#ifdef SIMULATOR
        {
            uint64_t frame_us = ut_now_us() - frame_t0;

            frame_total_us += frame_us;
            if (frame_us > frame_worst_us)
                frame_worst_us = frame_us;
            measured_frames++;
        }
#endif
        ut_frame_stats(ut_now_us() - frame_t0, draw, renderer);

        next_frame += 1000000u / (unsigned)speed;
        {
            uint64_t now = ut_now_us();

            if (now < next_frame)
                ut_sleep_us((uint32_t)(next_frame - now));
            else if (now > next_frame + 4 * (1000000u / (unsigned)speed))
                next_frame = now;
        }
        ut_yield();
        if (game_quit_requested())
            s_quit = 1;

#ifdef SIMULATOR
        if (ut_harness_should_quit())
            s_quit = 1;
#else
        if (ut_devtest_should_quit())
            s_quit = 1;
#endif
    }

#ifdef SIMULATOR
    ut_fastpath_report();
#endif
    ut_log("UNDERTALE: quit at frame %d\n", ut_frames);
#ifdef SIMULATOR
    ut_log("UNDERTALE: sim parse %llu us, frame mean %llu us, worst %llu us "
           "over %d frames\n",
           (unsigned long long)parse_us,
           (unsigned long long)(measured_frames ?
               frame_total_us / (uint64_t)measured_frames : 0),
           (unsigned long long)frame_worst_us, measured_frames);
#endif
    result = UT_OK;

cleanup:
#ifdef ENABLE_VM_GML_PROFILER
    if (vm && vm->profiler)
    {
        char *report = Profiler_createReport(vm->profiler, 40,
                                             ut_frames > 0 ? ut_frames : 1);

        if (report)
        {
            ut_log("UNDERTALE: GML profile\n%s\n", report);
            free(report);
        }
    }
#endif
    s_abort_ready = 0;
    if (aborted)
    {
        /* After a longjmp the engine's structures may be inconsistent, so
         * they are not walked. The pool is discarded wholesale; stopping
         * sound and releasing files is all a failed load owns. */
        if (audio)
            audio->vtable->destroy(audio);
        if (fs)
            ut_file_system_destroy(fs);
        if (ut_heap_oom())
            return UT_ERR_NO_MEMORY;
        return result;
    }
    if (runner)
    {
        if (audio)
        {
            audio->vtable->destroy(audio);
            runner->audioSystem = NULL;
        }
        if (renderer)
            renderer->vtable->destroy(renderer);
        Runner_free(runner);
    }
    else
    {
        if (audio)
            audio->vtable->destroy(audio);
        if (renderer)
            renderer->vtable->destroy(renderer);
    }
    if (fs)
        ut_file_system_destroy(fs);
    if (vm)
        VM_free(vm);
    if (data_win)
        DataWin_free(data_win);

    if (ut_heap_oom())
        return UT_ERR_NO_MEMORY;
    return result;
}

#ifdef SIMULATOR
int ut_engine_prebuild_cache(const char *dir)
{
    char path[256];
    DataWin *data_win;
    Renderer *renderer;
    uint32_t page_count;
    int built;

    if (!ut_data_file(dir, path, sizeof(path)))
    {
        ut_log("UNDERTALE: no game.ios or data.win in %s\n", dir);
        return UT_ERR_NO_DATA;
    }
    data_win = ut_parse_data_win(path);
    if (!data_win)
    {
        ut_log("UNDERTALE: DataWin_parse failed\n");
        return UT_ERR_LOAD;
    }

    page_count = data_win->txtr.count;
    renderer = SWRenderer_create();
    if (!renderer)
    {
        DataWin_free(data_win);
        return UT_ERR_NO_MEMORY;
    }

    SWRenderer_setGameDir(renderer, dir);
    renderer->vtable->init(renderer, data_win);
    built = SWRenderer_prebuildCache(renderer);
    ut_log("UNDERTALE: prebuilt %d of %u texture pages in %s/cache\n",
           built, (unsigned) page_count, dir);

    renderer->vtable->destroy(renderer);
    DataWin_free(data_win);
    return built == (int) page_count ? UT_OK : UT_ERR_LOAD;
}
#endif
