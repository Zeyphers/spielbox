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

// Clears the 320x240 platform framebuffer (not the current render target).
// main.c calls this at the start of each frame, mirroring the GL clear.
void SWRenderer_clearFrameBuffer(Renderer* renderer, uint32_t color);

// Returns the platform-facing RGB565 framebuffer and its dimensions.
// The pointer is owned by the renderer and remains valid for its lifetime.
const uint16_t* SWRenderer_getFrameBuffer(Renderer* renderer, int32_t* outWidth, int32_t* outHeight);

#endif /* _BS_SW_RENDERER_H_ */
