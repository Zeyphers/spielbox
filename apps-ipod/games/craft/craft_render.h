/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * The 3D view: a ray per pixel through the block grid, at a fraction of
 * the LCD's resolution, scaled up into the framebuffer.
 ****************************************************************************/

#ifndef CRAFT_RENDER_H
#define CRAFT_RENDER_H

#include <stdint.h>
#include <stdbool.h>
#include "games/craft/craft_math.h"
#include "games/craft/craft_tex.h"

/* The largest view the renderer is asked for: 320x240 at scale 2. */
#define CR_MAX_W 160
#define CR_MAX_H 120

struct cr_view
{
    fix x, y, z;            /* the eye */
    int yaw, pitch;
    int scale;              /* LCD pixels per rendered pixel: 2, 3 or 4 */
    int distance;           /* blocks to the end of the fog */
    int target;             /* index of the picked block, or -1 */
    int crack;              /* 0, or 1..9 as the target breaks */
    bool underwater;
    bool in_lava;
    int hurt;               /* 0..8, a red flash */
};

/* A billboard to draw over the world. */
struct cr_sprite
{
    fix x, y, z;            /* feet */
    fix height;             /* in blocks, for sizing the 16x32 sprite */
    int id;                 /* enum cr_sprite_id */
    bool flash;             /* hit just now: tinted red */
};

void cr_render_init(struct cr_art *art, uint16_t *zbuf);

/* Draws the world into the framebuffer. 'ticks' animates water and drives
 * the sun; 'sky' is the sky light 0..15 the time of day gives. */
void cr_render_world(const struct cr_view *v, uint32_t ticks);

void cr_render_sprites(const struct cr_view *v, const struct cr_sprite *s,
                       int n);

/* Sky light for a time of day, 4 at midnight to 15 at noon. */
int cr_sky_level(uint32_t ticks);

/* The camera basis for a view, shared with picking. */
void cr_view_basis(const struct cr_view *v, fix f[3], fix r[3], fix u[3]);

/* RGB565 helpers the HUD uses too. */
static inline uint16_t cr_scale565(uint16_t c, int s)   /* s 0..32 */
{
    uint32_t x = (c | ((uint32_t)c << 16)) & 0x07e0f81fu;
    x = ((x * (uint32_t)s) >> 5) & 0x07e0f81fu;
    return (uint16_t)(x | (x >> 16));
}

static inline uint16_t cr_mix565(uint16_t a, uint16_t b, int t) /* t 0..32 */
{
    uint32_t x = (a | ((uint32_t)a << 16)) & 0x07e0f81fu;
    uint32_t y = (b | ((uint32_t)b << 16)) & 0x07e0f81fu;
    x = ((x * (uint32_t)(32 - t) + y * (uint32_t)t) >> 5) & 0x07e0f81fu;
    return (uint16_t)(x | (x >> 16));
}

#endif /* CRAFT_RENDER_H */
