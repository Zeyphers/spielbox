#ifndef _BS_SW_RENDERER_H_
#define _BS_SW_RENDERER_H_

#include "renderer.h"

// The software renderer always presents a 320x240 RGB565 framebuffer.
// Draw calls made at a larger logical size (for example the 640x480
// application surface used by the desktop window) are rasterized at the
// framebuffer's scale, so the game's 320x240 view lands 1:1.
#define SW_RENDERER_WIDTH  320
#define SW_RENDERER_HEIGHT 240

// Creates the software renderer. The returned Renderer must be destroyed
// through its vtable like any other renderer.
Renderer* SWRenderer_create(void);

// Sets the game directory. Converted texture pages are cached in
// <gameDir>/cache; NULL or "" disables the disk cache.
void SWRenderer_setGameDir(Renderer* renderer, const char* gameDir);

// Decodes every texture page, writing each one's cache file. Returns the
// number of pages decoded. The renderer must have been initialized with a
// DataWin.
int SWRenderer_prebuildCache(Renderer* renderer);

// Clears the 320x240 platform framebuffer (not the current render target).
// main.c calls this at the start of each frame, mirroring the GL clear.
void SWRenderer_clearFrameBuffer(Renderer* renderer, uint32_t color);

// Returns the platform-facing RGB565 framebuffer and its dimensions.
// The pointer is owned by the renderer and remains valid for its lifetime.
const uint16_t* SWRenderer_getFrameBuffer(Renderer* renderer, int32_t* outWidth, int32_t* outHeight);

/* The surface draws currently go to, or a negative value for the screen. */
int32_t SWRenderer_getTargetSurface(Renderer* renderer);

/* Draw-path counters. Counts accumulate until the caller resets them; the
 * engine logs and resets them every 150 frames. */
typedef struct {
    uint32_t axis_fast_calls, axis_fast_pixels;
    uint32_t axis_generic_calls, axis_generic_pixels;
    uint32_t axis_opaque_pixels, axis_alpha_pixels;
    uint32_t axis_color_pixels, axis_scaled_pixels;
    /* Of the opaque pixels, the ones a 1:1 row copy took instead of the
     * sampling loop. */
    uint32_t axis_copy_pixels;
    uint32_t affine_calls, affine_pixels;
    uint32_t triangle_calls, triangle_pixels;
    uint32_t fill_calls, fill_pixels;
    uint32_t clear_calls, clear_pixels;
    uint32_t glyph_calls;
    uint32_t surface_calls, surface_pixels;
    uint32_t crop_loads;
    uint32_t host_clears_skipped;
    /* Why an axis-aligned sprite missed the fast paths, by SW_FAST_MISS_*. */
    uint32_t fast_miss[5];
} SWDrawStats;

enum { SW_FAST_MISS_COLOR, SW_FAST_MISS_TRANSFORM, SW_FAST_MISS_UV,
       SW_FAST_MISS_SCALE, SW_FAST_MISS_TARGET };

void SWRenderer_getDrawStats(Renderer* renderer, SWDrawStats* out);
void SWRenderer_resetDrawStats(Renderer* renderer);

/* n copies of a whole-width row of a sprite side by side, each its width
 * apart, as n draw_sprite_part calls at x, x + width, ... draw them: one
 * draw instead of n. False, having drawn nothing, when the sprite or the
 * view does not allow it. */
bool SWRenderer_drawSpritePartRow(Renderer* renderer, int32_t spriteIndex,
                                  int32_t subimg, int32_t top, int32_t width,
                                  int32_t height, float x, float y, int32_t n);

/* Whether sprites drawn at room x plus whole numbers land on the same
 * pixel columns and texels as at x shifted by them: true when the view's
 * scale is 1 and x on screen is not within 1/256 of a pixel boundary, more
 * than float rounding of either position can move it. */
bool SWRenderer_columnsSettled(Renderer* renderer, float x);

/* count such rows, each step below the last, as count calls of the above
 * at y, y + step, ... draw them. False, having drawn nothing, when the
 * first would be. */
bool SWRenderer_drawSpritePartRows(Renderer* renderer, int32_t spriteIndex,
                                   int32_t subimg, int32_t top, int32_t width,
                                   int32_t height, float x, float y, int32_t n,
                                   int32_t count, float step);

#endif /* _BS_SW_RENDERER_H_ */
