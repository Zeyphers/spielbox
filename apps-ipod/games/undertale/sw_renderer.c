#include "sw_renderer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__unix__) || defined(__APPLE__)
#include <sys/mman.h>
#include <unistd.h>
#endif

#include "dir.h"

#include "utils.h"
#include "text_utils.h"
#include "image_decoder.h"
#include "runner.h"
#include "data_win.h"
#include "ut_engine.h"
#include "stb_ds.h"

// Decoded texture pages live in a small LRU cache. Pages are decoded into
// RGB565 plus an 8-bit alpha plane (or a 1-bit mask when the source alpha is
// only ever 0/255). This keeps a 2048x2048 page around 8.5 MB instead of the
// 16 MB RGBA the decoder hands us.
//
// Converted pages are also cached on disk, so a page is decoded once. The file
// is a 32-byte little-endian header, the RGB565 plane, then the mask or alpha
// plane. The data.win blob offset and size key it to the data file it was made
// from; the total size is checked exactly, so a partial write is rejected.
#define SW_HEAP_HEADROOM (2u * 1024u * 1024u)
#define SW_TEXTURE_CACHE_MIN (14u * 1024u * 1024u)
#define SW_HEAP_RESERVE (16u * 1024u * 1024u)

#define SW_TXTR_MAGIC 0x43585455u /* "UTXC" */
/* Version 2 keeps each plane in vertical strips SW_TXTR_STRIP texels wide,
 * left to right, each strip's rows top to bottom, so a crop reads only its
 * own columns instead of whole page rows. Version 1, still read, is the same
 * layout with one strip as wide as the page. */
#define SW_TXTR_VERSION 2u
#define SW_TXTR_STRIP 64
/* Buffers for strip reads and writes: a crop's is sized to the crop up to
 * the first, so it rarely makes the heap evict anything. */
#define SW_TXTR_CROP_IO 8192u
#define SW_TXTR_PAGE_IO 65536u
#define SW_TXTR_HEADER_BYTES 32u
#define SW_TXTR_MAX_DIM 4096u
#define SW_TXTR_ALPHA_MASK 1u
#define SW_TXTR_ALPHA_8BIT 2u
#define SW_TXTR_CACHE_DIR_BYTES 512u
#define SW_TXTR_CACHE_PATH_BYTES 640u

typedef struct {
    uint16_t* rgb;
    uint8_t* alpha;     // 8-bit alpha, or NULL when mask is used
    uint8_t* mask;      // 1-bit alpha, used when source alpha is binary
    int32_t w, h;
    int32_t cropX, cropY;
    bool loaded;
    uint32_t lastUse;
    size_t bytes;
    /* The runs of nonzero alpha in each row, built on the first large
     * draw: row y's [start, end) pairs are spans[2 * spanRow[y]] up to
     * spans[2 * spanRow[y + 1]]. */
    uint16_t* spans;
    uint32_t* spanRow;
    bool spansTried;
    /* Whether every shown texel is one colour, solidRgb: 0 not yet
     * looked, 1 no, 2 yes. */
    uint8_t solid;
    uint16_t solidRgb;
    /* A new number each time the texels are filled, so (texture, gen)
     * names the same texels for as long as it is loaded. */
    uint32_t gen;
} SWTexture;

static uint32_t s_texGen;

/* A page keeps independently loaded regions. A draw whose rect is outside
 * the current crop takes its own slot instead of evicting the region other
 * draws are using. A battle with an enemy turning to dust uses more than 8
 * regions of one page, and each reload is a read from the cache file. */
#define SW_PAGE_CROPS 96

/* Blend tables for a solid source colour, shared by consecutive draws (the
 * dust's white particles differ only in alpha). */
typedef struct {
    bool valid;
    bool withAlpha;
    uint16_t s;
    uint8_t a;
    uint16_t lr[32], lg[64], lb[32];
    uint8_t la[256];
} SWBlendTables;

/* A translucent solid fill not yet applied: its rectangle and tables. */
#define SW_FILL_LIST 16
typedef struct {
    int32_t x0, y0, x1, y1;
    SWBlendTables bt;
} SWPendingFill;

/* One solid fill's red and green curves as one table, indexed by a pixel's
 * top eleven bits, and its blue curve in bytes (blue never exceeds 31). */
typedef struct {
    uint16_t rg[2048];
    uint8_t b[32];
} SWFillLut;

typedef uint32_t __attribute__((may_alias)) SWWord;

typedef struct {
    SWTexture crop[SW_PAGE_CROPS];
    bool failed;
} SWTexturePage;

typedef struct {
    uint16_t* rgb;
    uint8_t* alpha;
    /* The alpha plane, set aside while every alpha in it is 255 (alpha is
     * then NULL, which every reader takes as 255). A blended draw onto 255
     * leaves 255, so only an unblended draw, a copy into the surface or a
     * translucent clear brings it back (swAlphaAttach). */
    uint8_t* alphaSpare;
    int32_t logicalW, logicalH;
    int32_t w, h;
    float sx, sy;
} SWTarget;

typedef struct {
    bool used;
    SWTarget target;
} SWSurface;

/* A speech bubble drawn this frame: its rect in room coordinates. */
#define SW_MAX_BUBBLES 4
typedef struct {
    float x0, y0, x1, y1;
} SWBubble;

typedef struct {
    uint8_t alpha;
    bool white;
    uint8_t r[32];
    uint8_t g[64];
    uint8_t b[32];
} SWColorState;

/* A room tile cache composes maximal runs of consecutive tiles from the
 * runner's draw order, each into its own room-space buffer. The tile cache
 * section below states the exactness rules. The budget, at 3 bytes a pixel,
 * holds every run of Snowdin town (1.6M px) and Undyne's bridge (3.2M); a
 * run left out is drawn tile by tile every frame, some 9 ms in the town. */
#define SW_TILE_CACHE_MAX_PIXELS (7 * 512 * 1024)
#define SW_TILE_CACHE_MAX_SPANS  16384
#define SW_TILE_CACHE_MAX_INSIDE 256

typedef struct {
    int32_t y;
    int32_t x0;
    int32_t x1;
} SWTileSpan;

typedef struct {
    int32_t firstTile;      /* index into SWTileCache.indices */
    int32_t tileCount;
    int32_t endDrawable;    /* the drawable after its last tile, at the last
                             * walk that matched */
    uint16_t* rgb;
    SWTileSpan* spans;
    int32_t spanCount;
    int32_t* rowStart;      /* each row's first span, h + 1 of them */
    /* Coverage per pixel for a run with see-through tiles, its rgb then
     * premultiplied; NULL when every pixel is clear or solid. */
    uint8_t* alpha;
    int32_t originX, originY;
    int32_t w, h;
    bool built;
} SWTileCacheRun;

typedef struct {
    Room* room;
    int32_t count;          /* cached tiles, in draw order */
    int32_t capacity;
    int32_t* indices;
    RoomTile* tiles;
    int32_t runCount;
    SWTileCacheRun* runs;
    int32_t nextTile;
    int32_t nextRun;
    /* One past the last tile of the run accepted at its first tile this
     * frame, or 0. */
    int32_t acceptedEnd;
    int32_t blitDx, blitDy; /* the run's layer shift, in target pixels */
    /* Runs split where the tile depth changes, for a room whose layers in
     * one run shift apart; and the capture that split is still to do. */
    bool splitDepth;
    bool recapture;
    int32_t pixelsUsed;
    bool haveSet;
    bool contentTried;
    bool contentScaled;
    int32_t contentScaleXFix, contentScaleYFix;
    bool scaled;
    int32_t scaleXFix, scaleYFix;
    int32_t uStep, vStep;
    bool built;
    Room* diagnosedRoom;
    /* The last walk that matched: the draw list it walked, and the
     * instances it found inside a run (all hidden then). While the list is
     * unchanged, a run's check needs only those instances. */
    uint32_t walkVersion;
    bool walkValid;
    int32_t insideCount;
    Instance* inside[SW_TILE_CACHE_MAX_INSIDE];
    /* The runner's tileStateVersion when the tiles last matched. */
    bool tilesChecked;
    uint32_t tileVersion;
} SWTileCache;

typedef struct {
    int32_t tpagIndex;
    int32_t atlasX, atlasY;
    int32_t srcW, srcH;
    float drawX, drawY;
    uint32_t bgr;
} SWTileDraw;

typedef struct {
    Font* font;
    TexturePageItem* fontTpag;
    Sprite* spriteFontSprite;
} SWFontState;

typedef struct SWRenderer {
    Renderer base;

    SWTarget host;
    int32_t targetSurface;      // -1 = host framebuffer
    SWSurface* surfaces;
    uint32_t surfaceCount;

    SWTexturePage* textures;
    uint32_t textureCount;
    size_t textureBytes;
    uint32_t useCounter;

    int32_t clipX0, clipY0, clipX1, clipY1;
    Matrix4f wvp;
    Matrix4f drawTransform;
    struct SWFanCacheEntry* fanCache;   /* see swFillFan; NULL until used */
    uint32_t fanVictim;
    uint32_t fanAlphaBits;              /* swAlphaByte(alpha) of these bits */
    uint32_t fanRimKey[3];              /* rx, ry bits and n of these: */
    float fanRimX[65], fanRimY[65];     /* rx * circleCos[i], ry * circleSin[i] */
    uint8_t fanAlpha;                   /* (zero: 0.0f gives 0) */
    uint32_t* fanRec;                   /* recording a fan's writes, or NULL */
    int32_t fanRecN;
    bool wvpValid;

    int32_t gameW, gameH;
    int32_t windowW, windowH;

    /* Axis-aligned, integer-translation transform. The common tile/sprite
     * path then needs no float setup at all. The scaled form additionally
     * requires a power-of-two scale so its fixed-point steps are exact. */
    bool axisFastValid;
    bool axisFastScaled;
    /* No rotation or skew, whatever the scale and offset. */
    bool axisAligned;
    bool hostClearPending;
    uint16_t hostClearColor;
    /* The surface whose RGB buffer the 1:1 present handed to the host, or
     * -1. Its pixels are the host's as they were then; the host's buffer is
     * copied back into it before either is next touched (swSurfaceSettle,
     * swHostWrite) unless a full clear of the surface comes first. */
    int32_t swappedSurface;
    /* Translucent solid fills not yet applied (swFillRectFb), in order, on
     * one target: a fill of the last one's rectangle folds into its tables,
     * so the firestorm's three stacked screen overlays are one pass, and
     * fills over the same columns are one pass a row (Hotland's bands over
     * its dimmed screen). Any other use of the pixels applies them first
     * (swFlushFill). */
    bool fillPending;
    /* The one pending fill skips the pixels in s_fillHoles: opaque tile
     * runs blitted over it since, which replaced them. */
    bool fillHoled;
    SWTarget* fillTarget;
    int32_t fillCount;
    SWPendingFill fills[SW_FILL_LIST];
    SWFillLut fillLut;
    int32_t axisFastX, axisFastY;
    int32_t axisScaleXFix, axisScaleYFix;
    int32_t axisScaleTxFix, axisScaleTyFix;
    int32_t axisUStep, axisVStep;

    // GPU state
    int32_t blendMode;
    bool blendEnabled;
    bool alphaTestEnabled;
    uint8_t alphaTestRef;
    bool colorWriteR, colorWriteG, colorWriteB, colorWriteA;
    bool fogEnabled;
    uint32_t fogColor;
    uint16_t fogRGB;

    // Log-once flags for unsupported things.
    bool warnedShader;
    bool warnedBlendExt;
    bool warnedFog;
    bool warnedCreateSprite;
    bool warnedTextureHandle;
    bool warnedColorWrite;
    bool warnedTiledLimit;
    bool warnedSurfacePixels;
    bool droppedMappedTextures;

    SWTileCache tileCache;
    bool tileCacheViewDone;
    bool tileCacheBuildTried;
    bool tileCacheBusy;
    bool tileCacheOverride;
    /* The draw in progress may join the pending wing layers (s_wing), so
     * swFlushFill leaves them pending. */
    bool wingHold;
    /* Battle speech bubbles: which texture items are bubble sprites, and the
     * bubbles drawn this frame. */
    uint8_t* bubbleTpags;
    bool bubbleTpagsBuilt;
    int32_t bubbleCount;
    SWBubble bubbles[SW_MAX_BUBBLES];
    SWTarget tileCacheTarget;

    char cacheDir[SW_TXTR_CACHE_DIR_BYTES];
    bool cacheWriteFailed;
    SWDrawStats stats;
} SWRenderer;

// ===[ Small helpers ]===

static inline __attribute__((always_inline)) uint32_t swDiv255(uint32_t x) {
    return (x + 1u + (x >> 8)) >> 8;
}

/* Source over destination at alpha a (0-255), the three channels at once:
 * spread to 0x07E0F81F, alpha rounded to 32 steps. Within one step of the
 * exact /255 blend in every channel, at a third of the instructions. */
static inline __attribute__((always_inline)) uint16_t swBlendFast(
    uint16_t s, uint16_t d, uint32_t a) {
    uint32_t s32 = ((uint32_t) s | ((uint32_t) s << 16)) & 0x07E0F81Fu;
    uint32_t d32 = ((uint32_t) d | ((uint32_t) d << 16)) & 0x07E0F81Fu;
    uint32_t r = (d32 + (((s32 - d32) * ((a + 4u) >> 3)) >> 5)) & 0x07E0F81Fu;

    return (uint16_t) (r | (r >> 16));
}

static void swFillRGB565Row(uint16_t* dst, size_t count, uint16_t c)
{
    uint8_t lo = (uint8_t) (c & 0xFFu);
    uint8_t hi = (uint8_t) (c >> 8);
    if (lo == hi) {
        memset(dst, lo, count * sizeof(uint16_t));
        return;
    }
    /* Two pixels a word, eight words a pass: a full-screen clear is a
     * tenth of the instructions of one store a pixel. */
    if (count > 0 && ((uintptr_t) dst & 2u)) {
        *dst++ = c;
        count--;
    }
    {
        uint32_t v = (uint32_t) c * 0x00010001u;
        uint32_t* w = (uint32_t*) (void*) dst;
        size_t words = count / 2u;

        for (; words >= 8u; words -= 8u, w += 8) {
            w[0] = v; w[1] = v; w[2] = v; w[3] = v;
            w[4] = v; w[5] = v; w[6] = v; w[7] = v;
        }
        while (words--) *w++ = v;
        if (count & 1u) *(uint16_t*) (void*) w = c;
    }
}

static inline uint16_t swPack(int32_t r5, int32_t g6, int32_t b5) {
    return (uint16_t)((r5 << 11) | (g6 << 5) | b5);
}

static inline uint16_t swRGB565FromBGR(uint32_t color) {
    return swPack((int32_t)(BGR_R(color) >> 3), (int32_t)(BGR_G(color) >> 2), (int32_t)(BGR_B(color) >> 3));
}

static inline int32_t swClampi(int32_t v, int32_t lo, int32_t hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static inline float swAbsf(float v) {
    return v < 0.0f ? -v : v;
}

/* Float bit inspection. These run on the ARM926's integer unit, so they do
 * not pull in the soft-float helpers the draw path is trying to avoid. */
static inline uint32_t swFloatBits(float v) {
    union { float f; uint32_t u; } bits;
    bits.f = v;
    return bits.u;
}

/* The float compares, from the bits: each is a software call on the ARM.
 * Exact, NaN and -0 included; c in swAbsLess is a positive constant. */
static inline bool swAbsLess(float v, float c) {
    return (swFloatBits(v) & 0x7fffffffu) < swFloatBits(c);
}

static inline bool swFloatIsNaN(float v) {
    return (swFloatBits(v) & 0x7fffffffu) > 0x7f800000u;
}

/* Ordered like the floats, with -0 and +0 equal. */
static inline int32_t swFloatKey(float v) {
    uint32_t b = swFloatBits(v);

    return b >> 31 ? -(int32_t) (b & 0x7fffffffu) : (int32_t) b;
}

static inline bool swFLt(float a, float b) {
    return !swFloatIsNaN(a) && !swFloatIsNaN(b) && swFloatKey(a) < swFloatKey(b);
}

static inline bool swFLe(float a, float b) {
    return !swFloatIsNaN(a) && !swFloatIsNaN(b) && swFloatKey(a) <= swFloatKey(b);
}

static inline bool swFGt(float a, float b) { return swFLt(b, a); }

static inline bool swFGe(float a, float b) { return swFLe(b, a); }

static inline uint8_t swAlphaByte(float a) {
    if (swFLe(a, 0.0f)) return 0;
    if (swFGe(a, 1.0f)) return 255;
    return (uint8_t)(a * 255.0f + 0.5f);
}

/* The projection leaves a few 1e-5 artifacts in transforms that are meant to
 * be axis-aligned integers. Snap those once per view, not once per draw. */
static inline bool swFloatNearZero(float v)
{
    return swAbsLess(v, 0.0001f);
}

static inline bool swFloatNearOne(float v)
{
    return swAbsLess(v - 1.0f, 0.0001f);
}

static inline bool swFloatNearInt(float v, int32_t* out)
{
    int32_t r = (int32_t) (v + (swFGe(v, 0.0f) ? 0.5f : -0.5f));
    float d = v - (float) r;

    if (swFLt(d, 0.0f)) d = -d;
    if (swFGt(d, 0.001f)) return false;
    *out = r;
    return true;
}

/* Exact power-of-two axis scales, with their 16.16 value and source step. */
static inline bool swFloatAxisScale(float v, int32_t* fix, int32_t* step)
{
    uint32_t bits = swFloatBits(v);
    int32_t sign = (bits >> 31) ? -1 : 1;

    switch (bits & 0x7fffffffu) {
    case 0x3f000000u: /* 0.5 */
        *fix = sign * 32768;
        *step = sign * 131072;
        return true;
    case 0x3e800000u: /* 0.25 */
        *fix = sign * 16384;
        *step = sign * 262144;
        return true;
    case 0x40000000u: /* 2 */
        *fix = sign * 131072;
        *step = sign * 32768;
        return true;
    case 0x40800000u: /* 4 */
        *fix = sign * 262144;
        *step = sign * 16384;
        return true;
    default:
        return false;
    }
}

/* Returns true only for a finite float that is exactly an int32. */
static inline bool swFloatIsInt(float v, int32_t* out) {
    uint32_t bits = swFloatBits(v);
    uint32_t sign = bits >> 31;
    uint32_t exp = (bits >> 23) & 0xffu;
    uint32_t mant = bits & 0x7fffffu;
    int32_t e;

    if (exp == 0xffu) return false;
    if (exp == 0) {
        *out = 0;
        return mant == 0;
    }

    e = (int32_t) exp - 127;
    mant |= 0x800000u;
    if (e >= 23) {
        if (e > 30) return false;
        mant <<= (e - 23);
    } else if (e >= 0) {
        uint32_t frac = mant & ((1u << (23 - e)) - 1u);
        if (frac != 0) return false;
        mant >>= (23 - e);
    } else {
        return false;
    }

    *out = sign ? -(int32_t) mant : (int32_t) mant;
    return true;
}

/* 32.32 fixed point that holds a float's value exactly. A float sum is the
 * exact sum rounded to 24 bits, nearest-even, so the sprite route below can
 * repeat the float code's sums here and match it to the bit. */
#define SW_Q32_ONE ((int64_t) 1 << 32)
#define SW_Q32_HALF ((int64_t) 1 << 31)

/* v * 2^shift, when that is below 2^15 and a whole number of 2^-32. The
 * Q32 helpers work in 32-bit halves: 64-bit shifts by a variable amount are
 * long instruction sequences on the ARM926. */
static inline bool swFloatToQ32(float v, int32_t shift, int64_t* out)
{
    uint32_t bits = swFloatBits(v);
    uint32_t exp = (bits >> 23) & 0xffu;
    uint32_t mant = (bits & 0x7fffffu) | 0x800000u;
    uint32_t hi = 0, lo;
    uint64_t q;
    int32_t s;

    if (exp == 0) {
        *out = 0;
        return (bits & 0x7fffffu) == 0;
    }
    s = (int32_t) exp - 127 + shift + 9;
    if (s >= 0) {
        if (s > 23) return false;
        if (s) hi = mant >> (32 - s);
        lo = mant << s;
    } else {
        if (s < -23 || (mant & ((1u << -s) - 1u)) != 0) return false;
        lo = mant >> -s;
    }
    q = ((uint64_t) hi << 32) | lo;
    *out = (bits >> 31) ? -(int64_t) q : (int64_t) q;
    return true;
}

/* a rounded to 24 significant bits, nearest-even. */
static uint64_t swQ32RoundMag(uint64_t a)
{
    uint32_t hi = (uint32_t) (a >> 32), lo = (uint32_t) a;
    uint32_t unit, half, rem;
    int32_t drop;

    if (hi) {
        drop = 31 - __builtin_clz(hi) + 9;
        if (drop >= 32) {
            drop -= 32;
            unit = 1u << drop;
            rem = hi & (unit - 1u);
            if (rem == 0 && lo == 0) return a;
            hi -= rem;
            if (drop == 0) {
                if (lo > 0x80000000u || (lo == 0x80000000u && (hi & 1u)))
                    hi++;
            } else {
                half = unit >> 1;
                if (rem > half || (rem == half && (lo != 0 || (hi & unit))))
                    hi += unit;
            }
            return (uint64_t) hi << 32;
        }
    } else {
        if (lo == 0) return 0;
        drop = 31 - __builtin_clz(lo) - 23;
        if (drop <= 0) return a;
    }
    unit = 1u << drop;
    rem = lo & (unit - 1u);
    if (rem == 0) return a;
    lo -= rem;
    half = unit >> 1;
    if (rem > half || (rem == half && (lo & unit))) {
        lo += unit;
        if (lo == 0) hi++;
    }
    return ((uint64_t) hi << 32) | lo;
}

/* The float nearest v. Sums below 2^16 stay whole numbers of 2^-32. */
static inline int64_t swQ32Round(int64_t v)
{
    return v < 0 ? -(int64_t) swQ32RoundMag((uint64_t) -v)
                 : (int64_t) swQ32RoundMag((uint64_t) v);
}

/* (int32_t)(f * 65536.0f + (f >= 0.0f ? 0.5f : -0.5f)) for the float f that
 * holds v. |v| must be below 2^15. */
static inline int32_t swQ32ToFix16(int64_t v)
{
    uint64_t a = (uint64_t) (v < 0 ? -v : v) * 65536u + (uint64_t) SW_Q32_HALF;

    a = swQ32RoundMag(a) >> 32;
    return v < 0 ? -(int32_t) a : (int32_t) a;
}

/* (int32_t) ceilf(f - 0.5f) for the float f that holds v. */
static inline int32_t swQ32CeilHalf(int64_t v)
{
    v = swQ32Round(v - SW_Q32_HALF);
    return (int32_t) ((v + (SW_Q32_ONE - 1)) >> 32);
}

static SWRenderer* swRenderer(Renderer* renderer) {
    return (SWRenderer*) renderer;
}

/* Gives a surface back the pixels the present swapped out of it. */
static void swSurfaceSettle(SWRenderer* r, int32_t id) {
    if (id < 0 || id != r->swappedSurface) return;
    r->swappedSurface = -1;
    memcpy(r->surfaces[id].target.rgb, r->host.rgb,
           (size_t) SW_RENDERER_WIDTH * SW_RENDERER_HEIGHT * sizeof(uint16_t));
}

/* The host clear is deferred: a full-screen blit of the application surface
 * overwrites every host pixel, so the clear is only done if something else
 * reaches the host first. */
static void swHostSettle(SWRenderer* r) {
    size_t count = (size_t) SW_RENDERER_WIDTH * SW_RENDERER_HEIGHT;

    if (!r->hostClearPending) return;
    swSurfaceSettle(r, r->swappedSurface);
    r->hostClearPending = false;
    swFillRGB565Row(r->host.rgb, count, r->hostClearColor);
    if (r->host.alpha) memset(r->host.alpha, 255, count);
}

/* Before the host's pixels change. */
static void swHostWrite(SWRenderer* r) {
    swSurfaceSettle(r, r->swappedSurface);
    swHostSettle(r);
}

/* One row of a fill through its channel tables as bytes, tab's red at
 * 0, green at 32 and blue at 96: the ARM926 cannot scale a halfword load's
 * index, so a 16-bit table costs an extra add a lookup. Its own function,
 * and the masks and table bases hidden from the compiler, so that all of
 * it stays in registers. */
static __attribute__((noinline)) void swApplyFillByteRow(uint16_t* dst,
                                                         int32_t n,
                                                         const uint8_t* tab)
{
    const uint8_t* r8 = tab;
    const uint8_t* g8 = tab + 32;
    const uint8_t* b8 = tab + 96;
    uint32_t m63 = 63u, m31 = 31u;
    SWWord* w;
    SWWord* e;

    __asm__("" : "+r"(m63), "+r"(m31), "+r"(r8), "+r"(g8), "+r"(b8));
#define SW_TAB_PX(d)                                                        \
    ((uint32_t) r8[((d) >> 11) & m31] << 11 |                               \
     (uint32_t) g8[((d) >> 5) & m63] << 5 | b8[(d) & m31])
    if (((uintptr_t) dst & 2u) != 0 && n > 0) {
        uint32_t d = *dst;

        *dst++ = (uint16_t) SW_TAB_PX(d);
        n--;
    }
    w = (SWWord*) dst;
    for (e = w + (n >> 1); w < e; w++) {
        uint32_t two = *w;

        *w = (uint32_t) b8[two & m31] |
             (uint32_t) g8[(two >> 5) & m63] << 5 |
             (uint32_t) r8[(two >> 11) & m31] << 11 |
             (uint32_t) b8[(two >> 16) & m31] << 16 |
             (uint32_t) g8[(two >> 21) & m63] << 21 |
             (uint32_t) r8[two >> 27] << 27;
    }
    if (n & 1) {
        uint16_t* p = (uint16_t*) w;
        uint32_t d = *p;

        *p = (uint16_t) SW_TAB_PX(d);
    }
#undef SW_TAB_PX
}

/* Applies one solid fill's channel tables to a rectangle of a target. */
static void swApplyFillTables(SWTarget* t, int32_t x0, int32_t y0,
                              int32_t x1, int32_t y1,
                              const SWBlendTables* bt) {
    if (!t->alpha) {
        uint8_t tab[128];

        for (int32_t d = 0; d < 32; d++) {
            tab[d] = (uint8_t) (bt->lr[d] >> 11);
            tab[96 + d] = (uint8_t) bt->lb[d];
        }
        for (int32_t d = 0; d < 64; d++)
            tab[32 + d] = (uint8_t) (bt->lg[d] >> 5);
        for (int32_t y = y0; y < y1; y++)
            swApplyFillByteRow(t->rgb + (size_t) y * (size_t) t->w +
                                   (size_t) x0,
                               x1 - x0, tab);
        return;
    }
    for (int32_t y = y0; y < y1; y++) {
        uint16_t* dst = t->rgb + (size_t) y * (size_t) t->w + (size_t) x0;
        uint8_t* da = t->alpha + (size_t) y * (size_t) t->w + (size_t) x0;

        for (int32_t x = x0; x < x1; x++, dst++, da++) {
            uint16_t d = *dst;

            *dst = bt->lr[(d >> 11) & 31] | bt->lg[(d >> 5) & 63] |
                   bt->lb[d & 31];
            *da = bt->la[*da];
        }
    }
}

/* Whether every pixel of a rectangle is one colour, which *c gets: words
 * compared eight pixels a pass, stopping at the first that differs. */
static bool swRectUniform(const SWTarget* t, int32_t x0, int32_t y0,
                          int32_t x1, int32_t y1, uint16_t* c)
{
    uint16_t c0 = t->rgb[(size_t) y0 * (size_t) t->w + (size_t) x0];
    uint32_t cc = (uint32_t) c0 * 0x00010001u;

    for (int32_t y = y0; y < y1; y++) {
        const uint16_t* p = t->rgb + (size_t) y * (size_t) t->w + (size_t) x0;
        int32_t n = x1 - x0;
        const SWWord* w;

        if (((uintptr_t) p & 2u) && n > 0) {
            if (*p++ != c0) return false;
            n--;
        }
        w = (const SWWord*) (const void*) p;
        for (; n >= 8; n -= 8, w += 4)
            if ((w[0] ^ cc) | (w[1] ^ cc) | (w[2] ^ cc) | (w[3] ^ cc))
                return false;
        for (p = (const uint16_t*) (const void*) w; n > 0; n--, p++)
            if (*p != c0) return false;
    }
    *c = c0;
    return true;
}

static void swFillLutBuild(SWFillLut* l, const SWBlendTables* bt)
{
    for (int32_t i = 0; i < 2048; i += 64) {
        uint16_t red = bt->lr[i >> 6];

        for (int32_t g = 0; g < 64; g++)
            l->rg[i + g] = red | bt->lg[g];
    }
    for (int32_t i = 0; i < 32; i++)
        l->b[i] = (uint8_t) bt->lb[i];
}

static __attribute__((noinline)) void swFillLutRow(uint16_t* dst, int32_t n,
                                                  const SWFillLut* l)
{
    uint32_t m11 = 0xFFEu, m5 = 31u;
    const uint8_t* rg = (const uint8_t*) l->rg;
    const uint8_t* b = l->b;
    SWWord* w;

    __asm__("" : "+r"(m11), "+r"(m5), "+r"(rg), "+r"(b));
#define SW_LUT_PX(d, sr, sb) \
    ((uint32_t) *(const uint16_t*) (rg + (((d) >> (sr)) & m11)) | \
     b[((d) >> (sb)) & m5])
    if (((uintptr_t) dst & 2u) != 0 && n > 0) {
        uint32_t d = *dst;

        *dst++ = (uint16_t) SW_LUT_PX(d, 4, 0);
        n--;
    }
    w = (SWWord*) dst;
    for (; n >= 4; n -= 4, w += 2) {
        uint32_t p = w[0], q = w[1];

        w[0] = SW_LUT_PX(p, 4, 0) | SW_LUT_PX(p, 20, 16) << 16;
        w[1] = SW_LUT_PX(q, 4, 0) | SW_LUT_PX(q, 20, 16) << 16;
    }
    dst = (uint16_t*) w;
    for (; n > 0; n--, dst++) {
        uint32_t d = *dst;

        *dst = (uint16_t) SW_LUT_PX(d, 4, 0);
    }
#undef SW_LUT_PX
}

/* swApplyFillTables for a large fill on a target without alpha: two table
 * reads a pixel instead of three. The masks and table bases are hidden from
 * the compiler so each stays in a register: as constants, each index costs
 * an extra shift or add on the ARM926 (seven instructions a pixel, not
 * nine). */
static void swApplyFillLut(SWTarget* t, int32_t x0, int32_t y0,
                           int32_t x1, int32_t y1, SWFillLut* l,
                           const SWBlendTables* bt)
{
    uint16_t c;

    /* Over one colour, as a glow over a cleared screen is, the result is
     * one colour too. */
    if (swRectUniform(t, x0, y0, x1, y1, &c)) {
        c = bt->lr[(c >> 11) & 31] | bt->lg[(c >> 5) & 63] | bt->lb[c & 31];
        for (int32_t y = y0; y < y1; y++)
            swFillRGB565Row(t->rgb + (size_t) y * (size_t) t->w + (size_t) x0,
                            (size_t) (x1 - x0), c);
        return;
    }
    swFillLutBuild(l, bt);
    for (int32_t y = y0; y < y1; y++)
        swFillLutRow(t->rgb + (size_t) y * (size_t) t->w + (size_t) x0,
                     x1 - x0, l);
}

/* Applies q's tables after p's: each channel's result depends only on that
 * channel, so the two passes are one table. */
static void swComposeFill(SWBlendTables* p, const SWBlendTables* q,
                          bool withAlpha) {
    for (int32_t d = 0; d < 32; d++)
        p->lr[d] = q->lr[p->lr[d] >> 11];
    for (int32_t d = 0; d < 64; d++)
        p->lg[d] = q->lg[(p->lg[d] >> 5) & 63];
    for (int32_t d = 0; d < 32; d++)
        p->lb[d] = q->lb[p->lb[d]];
    if (withAlpha) {
        for (int32_t d = 0; d < 256; d++)
            p->la[d] = q->la[p->la[d]];
    }
}

static void swApplyFill(SWRenderer* r, SWTarget* t, int32_t x0, int32_t y0,
                        int32_t x1, int32_t y1, const SWBlendTables* bt) {
    /* The combined table costs about as much to build as 800 pixels save. */
    if (!t->alpha && (x1 - x0) * (y1 - y0) >= 4096) {
        swApplyFillLut(t, x0, y0, x1, y1, &r->fillLut, bt);
        return;
    }
    swApplyFillTables(t, x0, y0, x1, y1, bt);
}

/* Pixels of the pending fill's target that an opaque blit has replaced
 * since the fill, a bit each. */
#define SW_HOLE_W 320
#define SW_HOLE_H 240
static uint32_t s_fillHoles[SW_HOLE_H][SW_HOLE_W / 32];

/* The first bit at or after x, before end, that is set (flip 0) or clear
 * (flip ~0); end if none. */
static int32_t swBitFind(const uint32_t* bits, int32_t x, int32_t end,
                         uint32_t flip) {
    while (x < end) {
        uint32_t v = (bits[x >> 5] ^ flip) >> (x & 31);

        if (v != 0) {
            x += __builtin_ctz(v);
            return x < end ? x : end;
        }
        x = (x | 31) + 1;
    }
    return end;
}

static void swFlushFillHoles(SWRenderer* r) {
    SWTarget* t = r->fillTarget;
    const SWPendingFill* f = &r->fills[0];

    r->fillPending = false;
    r->fillHoled = false;
    r->fillCount = 0;
    swFillLutBuild(&r->fillLut, &f->bt);
    for (int32_t y = f->y0; y < f->y1; y++) {
        const uint32_t* bits = s_fillHoles[y];
        uint16_t* row = t->rgb + (size_t) y * (size_t) t->w;

        for (int32_t x = f->x0; x < f->x1;) {
            int32_t e = swBitFind(bits, x, f->x1, 0);

            if (e > x) swFillLutRow(row + x, e - x, &r->fillLut);
            x = swBitFind(bits, e, f->x1, ~0u);
        }
    }
}

static void swWingFlush(SWRenderer* r);

static void swFlushFill(SWRenderer* r) {
    SWTarget* t = r->fillTarget;
    const SWPendingFill* f = r->fills;
    int32_t n = r->fillCount, y0, y1;
    bool sameColumns = true;

    if (!r->wingHold) swWingFlush(r);
    if (!r->fillPending) return;
    if (r->fillHoled) {
        swFlushFillHoles(r);
        return;
    }
    y0 = f[0].y0;
    y1 = f[0].y1;
    r->fillPending = false;
    r->fillCount = 0;
    for (int32_t i = 1; i < n; i++) {
        if (f[i].x0 != f[0].x0 || f[i].x1 != f[0].x1) sameColumns = false;
        if (f[i].y0 < y0) y0 = f[i].y0;
        if (f[i].y1 > y1) y1 = f[i].y1;
    }
    if (n == 1 || !sameColumns) {
        for (int32_t i = 0; i < n; i++)
            swApplyFill(r, t, f[i].x0, f[i].y0, f[i].x1, f[i].y1, &f[i].bt);
        return;
    }
    /* Each stretch of rows that the same fills cover: their tables in
     * order, as one. */
    for (int32_t y = y0; y < y1;) {
        uint32_t mask = 0, m;
        int32_t e = y;
        SWBlendTables c;
        bool any = false;

        for (int32_t i = 0; i < n; i++)
            if (f[i].y0 <= y && y < f[i].y1) mask |= 1u << i;
        do {
            e++;
            m = 0;
            for (int32_t i = 0; e < y1 && i < n; i++)
                if (f[i].y0 <= e && e < f[i].y1) m |= 1u << i;
        } while (e < y1 && m == mask);
        for (int32_t i = 0; i < n; i++) {
            if (!(mask & (1u << i))) continue;
            if (!any) c = f[i].bt;
            else swComposeFill(&c, &f[i].bt, t->alpha != NULL);
            any = true;
        }
        if (any) swApplyFill(r, t, f[0].x0, y, f[0].x1, e, &c);
        y = e;
    }
}

/* The current target for its size and scale only: the pixels may still owe
 * a deferred clear. */
static SWTarget* swCurrentTargetInfo(SWRenderer* r) {
    if (r->tileCacheOverride) return &r->tileCacheTarget;
    if (0 > r->targetSurface) return &r->host;
    if ((uint32_t) r->targetSurface >= r->surfaceCount) return &r->host;
    if (!r->surfaces[r->targetSurface].used) return &r->host;
    return &r->surfaces[r->targetSurface].target;
}

static void swAlphaAttach(SWTarget* t) {
    if (!t->alphaSpare) return;
    t->alpha = t->alphaSpare;
    t->alphaSpare = NULL;
    memset(t->alpha, 255, (size_t) t->w * (size_t) t->h);
}

/* The current target for drawing into. */
static SWTarget* swCurrentTarget(SWRenderer* r) {
    SWTarget* t = swCurrentTargetInfo(r);

    swFlushFill(r);
    if (!r->blendEnabled) swAlphaAttach(t);
    if (t == &r->host) swHostWrite(r);
    else if (!r->tileCacheOverride) swSurfaceSettle(r, r->targetSurface);
    return t;
}

static inline bool swFastWhiteNormal(const SWRenderer* r, const SWColorState* cs) {
    return r->blendEnabled && r->blendMode == bm_normal &&
           !r->fogEnabled && !r->alphaTestEnabled &&
           r->colorWriteR && r->colorWriteG && r->colorWriteB && r->colorWriteA &&
           cs->white;
}

static void swSetClipFull(SWRenderer* r, SWTarget* t) {
    r->clipX0 = 0;
    r->clipY0 = 0;
    r->clipX1 = t->w;
    r->clipY1 = t->h;
}

static void swSetClipToPort(SWRenderer* r, SWTarget* t) {
    float x0 = (float) r->base.CPortX * t->sx;
    float y0 = (float) r->base.CPortY * t->sy;
    float x1 = (float) (r->base.CPortX + r->base.CPortW) * t->sx;
    float y1 = (float) (r->base.CPortY + r->base.CPortH) * t->sy;

    r->clipX0 = swClampi((int32_t) floorf(x0 + 0.5f), 0, t->w);
    r->clipY0 = swClampi((int32_t) floorf(y0 + 0.5f), 0, t->h);
    r->clipX1 = swClampi((int32_t) ceilf(x1 - 0.5f), 0, t->w);
    r->clipY1 = swClampi((int32_t) ceilf(y1 - 0.5f), 0, t->h);
    if (r->clipX1 < r->clipX0) r->clipX1 = r->clipX0;
    if (r->clipY1 < r->clipY0) r->clipY1 = r->clipY0;
}

static void swRecomputeTransform(SWRenderer* r) {
    if (!r->wvpValid) return;

    SWTarget* t = swCurrentTargetInfo(r);
    if (!t || t->w <= 0 || t->h <= 0) return;
    if (r->base.CPortW <= 0 || r->base.CPortH <= 0) return;

    float kx = (float) r->base.CPortW * t->sx * 0.5f;
    float ky = (float) r->base.CPortH * t->sy * 0.5f;
    float cx = ((float) r->base.CPortX + (float) r->base.CPortW * 0.5f) * t->sx;
    float cy = ((float) r->base.CPortY + (float) r->base.CPortH * 0.5f) * t->sy;

    // Pipeline: world -> clip (wvp) -> NDC -> physical framebuffer.
    // NDC +Y maps to the top of the framebuffer because the software output is
    // top-down and the game projection's +Y is down.
    Matrix4f* m = &r->drawTransform;
    memset(m, 0, sizeof(*m));
    m->m[0]  = r->wvp.m[0] * kx;
    m->m[1]  = -r->wvp.m[1] * ky;
    m->m[3]  = r->wvp.m[3];
    m->m[4]  = r->wvp.m[4] * kx;
    m->m[5]  = -r->wvp.m[5] * ky;
    m->m[7]  = -r->wvp.m[7];
    m->m[10] = 1.0f;
    m->m[12] = r->wvp.m[12] * kx + cx;
    m->m[13] = -r->wvp.m[13] * ky + cy;
    m->m[15] = r->wvp.m[15];

    r->axisFastValid = false;
    r->axisFastScaled = false;
    r->axisAligned = swFloatNearZero(m->m[1]) && swFloatNearZero(m->m[4]);
#ifdef SIMULATOR
    /* UNDERTALE_AXIS_ALIGNED_ONLY=1 sends every axis-aligned draw through
     * the integer-scale path, to check it against the reference frames. */
    {
        static int alignedOnly = -1;

        if (alignedOnly < 0) {
            const char* s = getenv("UNDERTALE_AXIS_ALIGNED_ONLY");

            alignedOnly = s && *s && *s != '0';
        }
        if (alignedOnly) return;
    }
#endif
    if (r->axisAligned) {
        int32_t tx, ty;

        if (swFloatNearOne(m->m[0]) && swFloatNearOne(m->m[5]) &&
            swFloatNearInt(m->m[12], &tx) &&
            swFloatNearInt(m->m[13], &ty)) {
            r->axisFastValid = true;
            r->axisFastX = tx;
            r->axisFastY = ty;
        } else if (swFloatNearInt(m->m[12], &tx) &&
                   swFloatNearInt(m->m[13], &ty)) {
            int32_t sx, sy, us, vs;

            if (swFloatAxisScale(m->m[0], &sx, &us) && sx > 0 &&
                swFloatAxisScale(m->m[5], &sy, &vs)) {
                r->axisFastValid = true;
                r->axisFastScaled = true;
                r->axisScaleXFix = sx;
                r->axisScaleYFix = sy;
                r->axisScaleTxFix = tx * 65536;
                r->axisScaleTyFix = ty * 65536;
                r->axisUStep = us;
                r->axisVStep = vs;
            }
        }
    }
}

static void swApplyProjection(Renderer* renderer, const Matrix4f* viewMatrix, const Matrix4f* projectionMatrix) {
    SWRenderer* r = swRenderer(renderer);
    Matrix4f world = r->base.gmlMatrices[MATRIX_WORLD];
    Matrix4f view = *viewMatrix;
    Matrix4f projection = *projectionMatrix;

    Matrix4f worldView;
    Matrix4f_multiply(&worldView, &view, &world);

    Matrix4f worldViewProjection;
    Matrix4f_multiply(&worldViewProjection, &projection, &worldView);

    r->base.gmlMatrices[MATRIX_VIEW] = view;
    r->base.gmlMatrices[MATRIX_PROJECTION] = projection;
    r->base.gmlMatrices[MATRIX_WORLD_VIEW] = worldView;
    r->base.gmlMatrices[MATRIX_WORLD_VIEW_PROJECTION] = worldViewProjection;
    r->wvp = worldViewProjection;
    r->wvpValid = true;
    swRecomputeTransform(r);
}

static void swSetGuiProjectionInternal(SWRenderer* r, int32_t guiW, int32_t guiH) {
    GMLCamera* camera = &r->base.runner->guiCamera;
    camera->allocated = true;
    camera->viewX = 0.0f;
    camera->viewY = 0.0f;
    camera->viewWidth = (float) guiW;
    camera->viewHeight = (float) guiH;
    camera->borderX = 0;
    camera->borderY = 0;
    camera->speedX = 0;
    camera->speedY = 0;
    camera->objectId = -1;
    camera->viewAngle = 0;

    Matrix4f projectionMatrix;
    Matrix4f_Orthographic(&projectionMatrix, (float) guiW, (float) guiH, 32000.0f, 0.0f);

    Matrix4f viewMatrix;
    float cx = (float) guiW * 0.5f;
    float cy = (float) guiH * 0.5f;
    Matrix4f_identity(&viewMatrix);
    Matrix4f_LookAt(&viewMatrix, cx, cy, -16000.0f, cx, cy, 16000.0f, 0.0f, 1.0f, 0.0f);

    camera->viewMatrix = viewMatrix;
    camera->projectionMatrix = projectionMatrix;
    r->base.cameraCurrent = GUI_CAMERA;
    swApplyProjection((Renderer*) r, &camera->viewMatrix, &camera->projectionMatrix);
}

// ===[ Texture cache ]===

static inline __attribute__((always_inline)) uint8_t
swTextureAlpha(const SWTexture* t, int32_t idx) {
    if (t->alpha) return t->alpha[idx];
    if (t->mask) return (t->mask[idx >> 3] >> (idx & 7)) & 1 ? 255 : 0;
    return 255;
}

// The desktop data file can be mmap'd as a whole, which leaves the compressed
// texture pages resident even though they are decoded on demand. Tell the OS
// it may discard those clean, file-backed pages; they fault back in if needed.
static void swDropMappedRange(const uint8_t* addr, size_t size) {
#if defined(MADV_DONTNEED) && (defined(__unix__) || defined(__APPLE__))
    if (addr == nullptr || size == 0) return;
    long pageSize = sysconf(_SC_PAGESIZE);
    if (pageSize <= 0) return;
    uintptr_t mask = (uintptr_t) pageSize - 1u;
    uintptr_t start = ((uintptr_t) addr) & ~mask;
    uintptr_t end = (((uintptr_t) addr) + size + mask) & ~mask;
    if (end > start)
        madvise((void*) start, end - start, MADV_DONTNEED);
#else
    (void) addr;
    (void) size;
#endif
}

static void swDropAllTextureBlobs(SWRenderer* r) {
    DataWin* dw = r->base.dataWin;
    if (!dw || !dw->mappedFile) return;
    for (uint32_t i = 0; i < dw->txtr.count; i++) {
        Texture* t = &dw->txtr.textures[i];
        if (t->blobSize == 0 || t->blobOffset == 0) continue;
        if ((uint64_t) t->blobOffset + (uint64_t) t->blobSize > (uint64_t) dw->fileSize) continue;
        swDropMappedRange(dw->mappedFile + t->blobOffset, t->blobSize);
    }
}

static void swEvictCrop(SWRenderer* r, uint32_t idx, SWTexture* t,
                        const char* why) {
    if (!t->loaded) return;
    free(t->rgb);
    free(t->alpha);
    free(t->mask);
    free(t->spans);
    free(t->spanRow);
    t->rgb = nullptr;
    t->alpha = nullptr;
    t->mask = nullptr;
    t->spans = nullptr;
    t->spanRow = nullptr;
    t->spansTried = false;
    t->solid = 0;
    t->loaded = false;
    size_t bytes = t->bytes;
    t->bytes = 0;
    if (bytes <= r->textureBytes) {
        r->textureBytes -= bytes;
    } else {
        r->textureBytes = 0;
    }
    logInfo("SW: Evicted TXTR page %u crop %d,%d (%u KB, %s), cache %.1f MB\n",
            (unsigned) idx, t->cropX, t->cropY, (unsigned) (bytes >> 10), why,
            (double) r->textureBytes / (1024.0 * 1024.0));
}

static void swEvictPage(SWRenderer* r, uint32_t idx, const char* why) {
    for (int32_t i = 0; SW_PAGE_CROPS > i; i++)
        swEvictCrop(r, idx, &r->textures[idx].crop[i], why);
}

// Chooses a slot for a new region: a free one, else the page's least
// recently used crop.
static SWTexture* swPageSlot(SWRenderer* r, uint32_t pageId) {
    SWTexturePage* p = &r->textures[pageId];
    SWTexture* oldest = &p->crop[0];
    int32_t i;

    for (i = 0; SW_PAGE_CROPS > i; i++) {
        if (!p->crop[i].loaded) return &p->crop[i];
    }
    for (i = 1; SW_PAGE_CROPS > i; i++) {
        if (p->crop[i].lastUse < oldest->lastUse) oldest = &p->crop[i];
    }
    swEvictCrop(r, pageId, oldest, "crop reuse");
    return oldest;
}

static bool swEvictOldestExcept(SWRenderer* r, uint32_t keepId,
                                const SWTexture* keepCrop, const char* why) {
    uint32_t oldestPage = 0;

    /* Pending wing layers still read their texture. */
    swWingFlush(r);
    uint32_t oldestUse = UINT32_MAX;
    SWTexture* oldest = nullptr;

    for (uint32_t i = 0; i < r->textureCount; i++) {
        if (i == keepId) continue;
        for (int32_t j = 0; SW_PAGE_CROPS > j; j++) {
            SWTexture* t = &r->textures[i].crop[j];
            if (!t->loaded || t == keepCrop) continue;
            if (t->lastUse < oldestUse) {
                oldestUse = t->lastUse;
                oldest = t;
                oldestPage = i;
            }
        }
    }
    if (!oldest) return false;
    swEvictCrop(r, oldestPage, oldest, why);
    return true;
}

static bool swEvictOldest(SWRenderer* r, uint32_t keepId, const char* why) {
    return swEvictOldestExcept(r, keepId, nullptr, why);
}

static SWRenderer* s_cacheOwner;

// Cache allocations run their own eviction, so the heap's release hook must
// not run inside them and evict the page they are loading.
static int s_cacheAllocDepth;

// Defined with the tile cache below: a cache is rebuilt from the room, so the
// heap reclaims it before any texture page.
static void swTileCacheFreeBuffers(SWTileCache* c);
static bool swTileCacheHasBuffers(const SWTileCache* c);
static size_t swTileCacheBufferBytes(const SWTileCache* c);

static void* swCacheMalloc(size_t size)
{
    void* p;

    s_cacheAllocDepth++;
    p = malloc(size);
    s_cacheAllocDepth--;
    return p;
}

static bool swCoverMemoRelease(void);
static bool swPalRelease(void);
static bool swRunMemoRelease(void);

// The heap calls this when an allocation cannot be met. A tile cache costs a
// rebuild from the room's tiles; a texture page costs a disk read and a
// decode, so the caches go first and a page only when none is left.
static bool swReleaseCachePage(void)
{
    SWRenderer* r = s_cacheOwner;

    if (r == nullptr || s_cacheAllocDepth > 0) return false;
    if (swCoverMemoRelease()) {
        logInfo("SW: Dropped coverage memo under memory pressure\n");
        return true;
    }
    if (swPalRelease()) {
        logInfo("SW: Dropped palette rows under memory pressure\n");
        return true;
    }
    if (swRunMemoRelease()) {
        logInfo("SW: Dropped mask runs under memory pressure\n");
        return true;
    }
    if (!r->tileCacheBusy && swTileCacheHasBuffers(&r->tileCache)) {
        size_t bytes = swTileCacheBufferBytes(&r->tileCache);

        swTileCacheFreeBuffers(&r->tileCache);
        logInfo("SW: Dropped tile cache under memory pressure (%u KB)\n",
                (unsigned) (bytes >> 10));
        return true;
    }
    // The newest crop may be the one a draw call is reading right now.
    const SWTexture* newest = nullptr;
    uint32_t newestUse = 0;
    for (uint32_t i = 0; i < r->textureCount; i++) {
        for (int32_t j = 0; SW_PAGE_CROPS > j; j++) {
            const SWTexture* t = &r->textures[i].crop[j];
            if (t->loaded && t->lastUse >= newestUse) {
                newestUse = t->lastUse;
                newest = t;
            }
        }
    }
    return swEvictOldestExcept(r, UINT32_MAX, newest, "allocation failed");
}

// The cache gets the heap minus a reserve for the parsed data file, the VM and
// the engine's own allocations. Decode temporaries are not charged to it.
static size_t swTextureBudget(void) {
    size_t limit = 0;
    ut_heap_stats(NULL, NULL, &limit);
    if (limit <= SW_HEAP_RESERVE) return SW_TEXTURE_CACHE_MIN;
    limit -= SW_HEAP_RESERVE;
    return limit < SW_TEXTURE_CACHE_MIN ? SW_TEXTURE_CACHE_MIN : limit;
}

// Cached pages are held to the budget.
static void swEvictFor(SWRenderer* r, size_t need, uint32_t keepId) {
    size_t budget = swTextureBudget();
    while (r->textureBytes + need > budget) {
        if (!swEvictOldest(r, keepId, "texture budget")) break;
    }
}

// A decode's temporaries are freed before the page is cached, so they only
// need free heap. Charging them to the budget empties the cache on every
// 1024x2048 page.
static void swEvictForTemp(SWRenderer* r, size_t need, uint32_t keepId) {
    size_t used = 0, limit = 0;

    ut_heap_stats(&used, NULL, &limit);
    if (used + need + SW_HEAP_HEADROOM <= limit) return;

    /* The tile cache is rebuilt from the room; a texture page evicted here
     * costs a disk read and a decode. */
    if (!r->tileCacheBusy && swTileCacheHasBuffers(&r->tileCache)) {
        size_t bytes = swTileCacheBufferBytes(&r->tileCache);

        swTileCacheFreeBuffers(&r->tileCache);
        logInfo("SW: Dropped tile cache for heap (%u KB)\n",
                (unsigned) (bytes >> 10));
    }

    for (;;) {
        ut_heap_stats(&used, NULL, &limit);
        if (used + need + SW_HEAP_HEADROOM <= limit) break;
        if (!swEvictOldest(r, keepId, "heap pressure")) break;
    }
}

// Dimensions from a compressed page header, so the cache can make room for
// the decoder's RGBA temporary before it is allocated.
static bool swBlobDimensions(const uint8_t* blob, size_t size, int32_t* w, int32_t* h) {
    if (blob == nullptr || size < 8) return false;
    if ((blob[0] == 'f' && blob[1] == 'i' && blob[2] == 'o' && blob[3] == 'q') ||
        (blob[0] == '2' && blob[1] == 'z' && blob[2] == 'o' && blob[3] == 'q')) {
        *w = blob[4] | (blob[5] << 8);
        *h = blob[6] | (blob[7] << 8);
    } else if (size >= 24 && blob[0] == 0x89 && blob[1] == 'P' &&
               blob[2] == 'N' && blob[3] == 'G') {
        uint32_t ww = ((uint32_t) blob[16] << 24) | ((uint32_t) blob[17] << 16) |
                      ((uint32_t) blob[18] << 8) | (uint32_t) blob[19];
        uint32_t hh = ((uint32_t) blob[20] << 24) | ((uint32_t) blob[21] << 16) |
                      ((uint32_t) blob[22] << 8) | (uint32_t) blob[23];
        *w = (int32_t) ww;
        *h = (int32_t) hh;
    } else {
        return false;
    }
    return *w > 0 && *h > 0;
}

// ===[ Texture disk cache ]===

static void swPutU32LE(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t) v;
    p[1] = (uint8_t) (v >> 8);
    p[2] = (uint8_t) (v >> 16);
    p[3] = (uint8_t) (v >> 24);
}

static uint32_t swGetU32LE(const uint8_t* p) {
    return (uint32_t) p[0] | ((uint32_t) p[1] << 8) |
           ((uint32_t) p[2] << 16) | ((uint32_t) p[3] << 24);
}

/* Reads in 64 KB pieces and tops up the audio queue between them: a whole
 * texture page is several MB, about a second from the iPod's disk, which
 * would otherwise drain the queue and break the music. */
static bool swReadFull(FILE* f, void* buf, size_t size) {
    uint8_t* p = (uint8_t*) buf;
    while (size > 0) {
        size_t piece = size < 65536u ? size : 65536u;
        size_t n = fread(p, 1, piece, f);
        if (n == 0) return false;
        p += n;
        size -= n;
        ut_audio_pump();
    }
    return true;
}

static bool swWriteFull(FILE* f, const void* buf, size_t size) {
    const uint8_t* p = (const uint8_t*) buf;
    while (size > 0) {
        size_t n = fwrite(p, 1, size, f);
        if (n == 0) return false;
        p += n;
        size -= n;
    }
    return true;
}

static bool swCachePath(SWRenderer* r, uint32_t pageId, const char* suffix,
                        char* path, size_t len) {
    int n;

    if (r->cacheDir[0] == '\0') return false;
    n = snprintf(path, len, "%s/txtr-%u.%s", r->cacheDir, (unsigned) pageId,
                 suffix);
    return n > 0 && (size_t) n < len;
}

static int32_t swStripWidth(uint32_t version, uint32_t fw) {
    return version == 1u ? (int32_t) fw : SW_TXTR_STRIP;
}

/* Bytes in one row of a strip ws texels wide, at 16, 8 or 1 bit a texel. */
static size_t swStripRowBytes(int32_t ws, int bits) {
    return bits == 1 ? ((size_t) ws + 7u) / 8u
                     : (size_t) ws * (size_t) (bits / 8);
}

static size_t swPlaneFileBytes(int32_t fw, int32_t fh, int32_t stripW,
                               int bits) {
    size_t total = 0;

    for (int32_t x0 = 0; x0 < fw; x0 += stripW) {
        int32_t ws = fw - x0 < stripW ? fw - x0 : stripW;

        total += swStripRowBytes(ws, bits) * (size_t) fh;
    }
    return total;
}

/* Copies columns [sx, sx + sw) of rows [sy, sy + sh) of the plane that starts
 * at base into dst, rows sw texels wide. A 1-bit dst must be zeroed. Reads
 * only go forward, and buf is needed unless the rect is the whole of a
 * one-strip page. */
static bool swReadPlaneRect(FILE* f, long base, int32_t fw, int32_t fh,
                            int32_t stripW, int bits,
                            int32_t sx, int32_t sy, int32_t sw, int32_t sh,
                            uint8_t* dst, uint8_t* buf, size_t bufBytes) {
    size_t stripBytes = swStripRowBytes(stripW, bits) * (size_t) fh;

    if (sx == 0 && sw == fw && stripW >= fw && (bits != 1 || fw % 8 == 0)) {
        size_t rowBytes = swStripRowBytes(fw, bits);

        return fseek(f, base + (long) sy * (long) rowBytes, SEEK_SET) == 0 &&
               swReadFull(f, dst, rowBytes * (size_t) sh);
    }
    if (!buf) return false;
    for (int32_t x0 = sx - sx % stripW; x0 < sx + sw; x0 += stripW) {
        int32_t ws = fw - x0 < stripW ? fw - x0 : stripW;
        size_t rowBytes = swStripRowBytes(ws, bits);
        int32_t cx0 = sx > x0 ? sx : x0;
        int32_t cx1 = sx + sw < x0 + ws ? sx + sw : x0 + ws;
        int32_t perRead = (int32_t) (bufBytes / rowBytes);
        long strip = base + (long) (x0 / stripW) * (long) stripBytes;

        if (perRead < 1 ||
            fseek(f, strip + (long) sy * (long) rowBytes, SEEK_SET) != 0)
            return false;
        for (int32_t y = 0; y < sh; y += perRead) {
            int32_t rows = sh - y < perRead ? sh - y : perRead;

            if (!swReadFull(f, buf, rowBytes * (size_t) rows)) return false;
            for (int32_t i = 0; i < rows; i++) {
                const uint8_t* src = buf + rowBytes * (size_t) i;
                size_t d = (size_t) (y + i) * (size_t) sw +
                           (size_t) (cx0 - sx);
                int32_t x = cx0;

                if (bits != 1) {
                    size_t bpp = (size_t) (bits / 8);

                    memcpy(dst + d * bpp, src + (size_t) (cx0 - x0) * bpp,
                           (size_t) (cx1 - cx0) * bpp);
                    continue;
                }
                /* Byte-aligned runs, as every row of a whole page is. */
                if (((cx0 - x0) & 7) == 0 && (d & 7u) == 0) {
                    size_t bytes = (size_t) (cx1 - cx0) / 8u;

                    memcpy(dst + d / 8u, src + (size_t) (cx0 - x0) / 8u,
                           bytes);
                    x += (int32_t) (bytes * 8u);
                    d += bytes * 8u;
                }
                for (; x < cx1; x++, d++) {
                    int32_t b = x - x0;

                    if (src[b >> 3] & (1u << (b & 7)))
                        dst[d >> 3] |= (uint8_t) (1u << (d & 7));
                }
            }
        }
    }
    return true;
}

/* Reads a cache file's header; false unless it is a page this build can read
 * for this data file. */
static bool swReadCacheHeader(FILE* f, const Texture* txtr, uint32_t pageId,
                              uint32_t* version, uint32_t* w, uint32_t* h,
                              uint32_t* kind) {
    uint8_t header[SW_TXTR_HEADER_BYTES];

    if (!swReadFull(f, header, sizeof(header))) return false;
    *version = swGetU32LE(header + 4);
    *w = swGetU32LE(header + 12);
    *h = swGetU32LE(header + 16);
    *kind = swGetU32LE(header + 20);
    return swGetU32LE(header + 0) == SW_TXTR_MAGIC &&
           (*version == 1u || *version == SW_TXTR_VERSION) &&
           swGetU32LE(header + 8) == pageId &&
           *w != 0 && *h != 0 &&
           *w <= SW_TXTR_MAX_DIM && *h <= SW_TXTR_MAX_DIM &&
           (*kind == SW_TXTR_ALPHA_MASK || *kind == SW_TXTR_ALPHA_8BIT) &&
           /* A version 1 mask packs its rows end to end. */
           !(*version == 1u && *kind == SW_TXTR_ALPHA_MASK && *w % 8u) &&
           swGetU32LE(header + 24) == txtr->blobOffset &&
           swGetU32LE(header + 28) == txtr->blobSize;
}

// Reads a converted page if the file exists and matches the data file. Any
// mismatch falls back to a decode; the caller never sees a partial page.
static bool swLoadCache(SWRenderer* r, uint32_t pageId, SWTexture* t) {
    DataWin* dw = r->base.dataWin;
    Texture* txtr = &dw->txtr.textures[pageId];
    char path[SW_TXTR_CACHE_PATH_BYTES];
    uint32_t version, w, h, kind;
    size_t count, rgbBytes, planeBytes, need, rgbFile, planeFile;
    int32_t stripW;
    int bits;
    uint16_t* rgb;
    uint8_t* plane;
    uint8_t* buf = nullptr;
    FILE* f;
    bool ok;

    if (txtr->blobOffset == 0 || txtr->blobSize == 0) return false;
    if (!swCachePath(r, pageId, "bin", path, sizeof(path))) return false;
    f = fopen(path, "rb");
    if (!f) return false;

    if (!swReadCacheHeader(f, txtr, pageId, &version, &w, &h, &kind))
        goto reject;

    count = (size_t) w * (size_t) h;
    rgbBytes = count * sizeof(uint16_t);
    planeBytes = kind == SW_TXTR_ALPHA_MASK ? (count + 7u) / 8u : count;
    need = rgbBytes + planeBytes;
    stripW = swStripWidth(version, w);
    bits = kind == SW_TXTR_ALPHA_MASK ? 1 : 8;

    // Both targets are little-endian, so the planes are read as written.
    swEvictFor(r, need, pageId);
    swEvictForTemp(r, need, pageId);
    rgb = (uint16_t*) swCacheMalloc(rgbBytes);
    plane = (uint8_t*) swCacheMalloc(planeBytes);
    if (!rgb || !plane) {
        free(rgb);
        free(plane);
        rgb = nullptr;
        plane = nullptr;
        for (;;) {
            if (!swEvictOldest(r, pageId, "cache read retry")) break;
            rgb = (uint16_t*) swCacheMalloc(rgbBytes);
            plane = (uint8_t*) swCacheMalloc(planeBytes);
            if (rgb && plane) break;
            free(rgb);
            free(plane);
            rgb = nullptr;
            plane = nullptr;
        }
        if (!rgb || !plane) {
            free(rgb);
            free(plane);
            goto reject;
        }
        ut_heap_clear_oom();
    }
    if (stripW < (int32_t) w) {
        buf = (uint8_t*) malloc(SW_TXTR_PAGE_IO);
        if (!buf) ut_heap_clear_oom();
    }
    if (bits == 1) memset(plane, 0, planeBytes);
    rgbFile = swPlaneFileBytes((int32_t) w, (int32_t) h, stripW, 16);
    planeFile = swPlaneFileBytes((int32_t) w, (int32_t) h, stripW, bits);
    ok = swReadPlaneRect(f, (long) SW_TXTR_HEADER_BYTES, (int32_t) w,
                         (int32_t) h, stripW, 16, 0, 0, (int32_t) w,
                         (int32_t) h, (uint8_t*) rgb, buf, SW_TXTR_PAGE_IO) &&
         swReadPlaneRect(f, (long) (SW_TXTR_HEADER_BYTES + rgbFile),
                         (int32_t) w, (int32_t) h, stripW, bits, 0, 0,
                         (int32_t) w, (int32_t) h, plane, buf,
                         SW_TXTR_PAGE_IO) &&
         fseek(f, (long) (SW_TXTR_HEADER_BYTES + rgbFile + planeFile),
               SEEK_SET) == 0 &&
         fgetc(f) == EOF;
    free(buf);
    if (!ok) {
        free(rgb);
        free(plane);
        goto reject;
    }
    fclose(f);

    t->rgb = rgb;
    t->alpha = kind == SW_TXTR_ALPHA_8BIT ? plane : NULL;
    t->mask = kind == SW_TXTR_ALPHA_MASK ? plane : NULL;
    t->w = (int32_t) w;
    t->h = (int32_t) h;
    t->cropX = 0;
    t->cropY = 0;
    t->loaded = true;
    t->gen = ++s_texGen;
    t->bytes = need;
    t->lastUse = ++r->useCounter;
    r->textureBytes += need;

    {
        size_t heapUsed = 0, heapPeak = 0;
        ut_heap_stats(&heapUsed, &heapPeak, NULL);
        logInfo("SW: Loaded TXTR page %u (%dx%d, %s, from cache, "
                "cache %.1f MB, heap %u peak %u MB)\n",
                (unsigned) pageId, (int) w, (int) h,
                kind == SW_TXTR_ALPHA_MASK ? "1-bit alpha" : "8-bit alpha",
                (double) r->textureBytes / (1024.0 * 1024.0),
                (unsigned) (heapUsed >> 20), (unsigned) (heapPeak >> 20));
    }
    return true;

reject:
    fclose(f);
    return false;
}

static bool swCacheDims(SWRenderer* r, uint32_t pageId, int32_t* outW, int32_t* outH)
{
    DataWin* dw = r->base.dataWin;
    Texture* txtr = &dw->txtr.textures[pageId];
    char path[SW_TXTR_CACHE_PATH_BYTES];
    uint32_t version, w, h, kind;
    FILE* f;
    bool ok;

    if (txtr->blobOffset == 0 || txtr->blobSize == 0) return false;
    if (!swCachePath(r, pageId, "bin", path, sizeof(path))) return false;
    f = fopen(path, "rb");
    if (!f) return false;
    ok = swReadCacheHeader(f, txtr, pageId, &version, &w, &h, &kind);
    fclose(f);
    if (!ok) return false;
    *outW = (int32_t) w;
    *outH = (int32_t) h;
    return true;
}

static bool swLoadCacheRect(SWRenderer* r, uint32_t pageId,
                            int32_t sx, int32_t sy, int32_t sw, int32_t sh,
                            SWTexture* t)
{
    DataWin* dw = r->base.dataWin;
    Texture* txtr = &dw->txtr.textures[pageId];
    char path[SW_TXTR_CACHE_PATH_BYTES];
    uint32_t version, fw, fh, kind;
    size_t count, rgbBytes, planeBytes, need, rgbFile, rowBytes, bufBytes;
    int32_t stripW;
    int bits;
    uint16_t* rgb = nullptr;
    uint8_t* plane = nullptr;
    uint8_t* buf = nullptr;
    FILE* f;
    bool ok = false;

    if (txtr->blobOffset == 0 || txtr->blobSize == 0) return false;
    if (!swCachePath(r, pageId, "bin", path, sizeof(path))) return false;
    f = fopen(path, "rb");
    if (!f) return false;
    if (!swReadCacheHeader(f, txtr, pageId, &version, &fw, &fh, &kind))
        goto done;

    if (sx < 0) { sw += sx; sx = 0; }
    if (sy < 0) { sh += sy; sy = 0; }
    if (sw <= 0 || sh <= 0) goto done;
    if ((uint32_t) (sx + sw) > fw) sw = (int32_t) fw - sx;
    if ((uint32_t) (sy + sh) > fh) sh = (int32_t) fh - sy;
    if (sw <= 0 || sh <= 0) goto done;

    /* A draw can sample the texel past its rect; keep one around it. */
    if (sx > 0) { sx--; sw++; }
    if (sy > 0) { sy--; sh++; }
    if ((uint32_t) (sx + sw) < fw) sw++;
    if ((uint32_t) (sy + sh) < fh) sh++;

    if (sx == 0 && sy == 0 && sw == (int32_t) fw && sh == (int32_t) fh)
        goto done;

    count = (size_t) sw * (size_t) sh;
    rgbBytes = count * sizeof(uint16_t);
    planeBytes = kind == SW_TXTR_ALPHA_MASK ? (count + 7u) / 8u : count;
    need = rgbBytes + planeBytes;
    swEvictFor(r, need, pageId);
    swEvictForTemp(r, need, pageId);
    rgb = (uint16_t*) swCacheMalloc(rgbBytes);
    plane = (uint8_t*) swCacheMalloc(planeBytes);
    if (!rgb || !plane) {
        free(rgb);
        free(plane);
        rgb = nullptr;
        plane = nullptr;
        for (;;) {
            if (!swEvictOldest(r, pageId, "rect read retry")) break;
            rgb = (uint16_t*) swCacheMalloc(rgbBytes);
            plane = (uint8_t*) swCacheMalloc(planeBytes);
            if (rgb && plane) break;
            free(rgb);
            free(plane);
            rgb = nullptr;
            plane = nullptr;
        }
        if (!rgb || !plane) goto done;
        ut_heap_clear_oom();
    }
    stripW = swStripWidth(version, fw);
    bits = kind == SW_TXTR_ALPHA_MASK ? 1 : 8;
    rowBytes = swStripRowBytes(stripW, 16);
    bufBytes = rowBytes * (size_t) sh;
    if (bufBytes > SW_TXTR_CROP_IO) bufBytes = SW_TXTR_CROP_IO;
    if (bufBytes < rowBytes) bufBytes = rowBytes;
    buf = (uint8_t*) malloc(bufBytes);
    if (!buf) {
        ut_heap_clear_oom();
        goto done;
    }
    rgbFile = swPlaneFileBytes((int32_t) fw, (int32_t) fh, stripW, 16);
    if (bits == 1) memset(plane, 0, planeBytes);
    if (!swReadPlaneRect(f, (long) SW_TXTR_HEADER_BYTES, (int32_t) fw,
                         (int32_t) fh, stripW, 16, sx, sy, sw, sh,
                         (uint8_t*) rgb, buf, bufBytes) ||
        !swReadPlaneRect(f, (long) (SW_TXTR_HEADER_BYTES + rgbFile),
                         (int32_t) fw, (int32_t) fh, stripW, bits,
                         sx, sy, sw, sh, plane, buf, bufBytes))
        goto done;

    t->rgb = rgb;
    t->alpha = kind == SW_TXTR_ALPHA_8BIT ? plane : NULL;
    t->mask = kind == SW_TXTR_ALPHA_MASK ? plane : NULL;
    t->w = sw;
    t->h = sh;
    t->cropX = sx;
    t->cropY = sy;
    t->loaded = true;
    t->gen = ++s_texGen;
    t->bytes = need;
    t->lastUse = ++r->useCounter;
    r->textureBytes += need;
    ok = true;

done:
    free(buf);
    if (!ok) {
        free(rgb);
        free(plane);
    }
    fclose(f);
    return ok;
}

/* Writes one plane in strips; bits is 16, 8 or 1 a texel. */
static bool swWritePlane(FILE* f, const uint8_t* src, int32_t w, int32_t h,
                         int bits, uint8_t* buf) {
    for (int32_t x0 = 0; x0 < w; x0 += SW_TXTR_STRIP) {
        int32_t ws = w - x0 < SW_TXTR_STRIP ? w - x0 : SW_TXTR_STRIP;
        size_t rowBytes = swStripRowBytes(ws, bits);
        size_t used = 0;

        for (int32_t y = 0; y < h; y++) {
            uint8_t* row = buf + used;

            if (bits == 1) {
                memset(row, 0, rowBytes);
                for (int32_t x = 0; x < ws; x++) {
                    size_t b = (size_t) y * (size_t) w + (size_t) (x0 + x);

                    if (src[b >> 3] & (1u << (b & 7)))
                        row[x >> 3] |= (uint8_t) (1u << (x & 7));
                }
            } else {
                size_t bpp = (size_t) (bits / 8);

                memcpy(row, src + ((size_t) y * (size_t) w + (size_t) x0) * bpp,
                       rowBytes);
            }
            used += rowBytes;
            if (used + rowBytes > SW_TXTR_PAGE_IO || y == h - 1) {
                if (!swWriteFull(f, buf, used)) return false;
                used = 0;
            }
        }
    }
    return true;
}

// Writes a decoded page through a temporary name, so a reset mid-write leaves
// no file the next run will accept.
static void swSaveCache(SWRenderer* r, uint32_t pageId, const SWTexture* t) {
    DataWin* dw = r->base.dataWin;
    Texture* txtr = &dw->txtr.textures[pageId];
    char path[SW_TXTR_CACHE_PATH_BYTES];
    char tmp[SW_TXTR_CACHE_PATH_BYTES];
    uint8_t header[SW_TXTR_HEADER_BYTES];
    size_t count = (size_t) t->w * (size_t) t->h;
    size_t rgbBytes = count * sizeof(uint16_t);
    size_t planeBytes = t->mask ? (count + 7u) / 8u : count;
    const uint8_t* plane = t->mask ? t->mask : t->alpha;
    uint8_t* buf;
    FILE* f;
    bool ok;

    if (r->cacheDir[0] == '\0' || r->cacheWriteFailed) return;
    if (txtr->blobOffset == 0 || txtr->blobSize == 0) return;
    if (!dir_exists(r->cacheDir) && mkdir(r->cacheDir) != 0 &&
        !dir_exists(r->cacheDir)) {
        r->cacheWriteFailed = true;
        logWarn("SW: Cannot create texture cache %s\n", r->cacheDir);
        return;
    }
    if (!swCachePath(r, pageId, "bin", path, sizeof(path))) return;
    if (!swCachePath(r, pageId, "tmp", tmp, sizeof(tmp))) return;

    swPutU32LE(header + 0, SW_TXTR_MAGIC);
    swPutU32LE(header + 4, SW_TXTR_VERSION);
    swPutU32LE(header + 8, pageId);
    swPutU32LE(header + 12, (uint32_t) t->w);
    swPutU32LE(header + 16, (uint32_t) t->h);
    swPutU32LE(header + 20, t->mask ? SW_TXTR_ALPHA_MASK : SW_TXTR_ALPHA_8BIT);
    swPutU32LE(header + 24, txtr->blobOffset);
    swPutU32LE(header + 28, txtr->blobSize);

    buf = (uint8_t*) malloc(SW_TXTR_PAGE_IO);
    if (!buf) {
        ut_heap_clear_oom();
        return;
    }
    f = fopen(tmp, "wb");
    if (!f) {
        free(buf);
        r->cacheWriteFailed = true;
        logWarn("SW: Cannot write texture cache %s\n", tmp);
        return;
    }
    ok = swWriteFull(f, header, sizeof(header)) &&
         swWritePlane(f, (const uint8_t*) t->rgb, t->w, t->h, 16, buf) &&
         plane != NULL &&
         swWritePlane(f, plane, t->w, t->h, t->mask ? 1 : 8, buf);
    free(buf);
    if (fclose(f) != 0) ok = false;

#ifdef _WIN32
    /* Windows' rename will not replace a file; the setup tool runs there. */
    if (ok) remove(path);
#endif
    if (ok && rename(tmp, path) == 0) {
        logInfo("SW: Cached TXTR page %u (%u KB)\n", (unsigned) pageId,
                (unsigned) ((SW_TXTR_HEADER_BYTES + rgbBytes + planeBytes) >> 10));
    } else {
        remove(tmp);
        r->cacheWriteFailed = true;
        logWarn("SW: Cannot write texture cache %s\n", path);
    }
}

static bool swEnsureTextureInto(SWRenderer* r, int32_t pageId, SWTexture* t,
                                SWTexture** outTexture) {
    *outTexture = nullptr;
    if (0 > pageId || (uint32_t) pageId >= r->textureCount) return false;

    SWTexturePage* p = &r->textures[pageId];
    if (t->loaded) {
        t->lastUse = ++r->useCounter;
        *outTexture = t;
        return true;
    }
    if (p->failed) return false;

    // A page load can outlast the audio queue.
    ut_audio_pump();
    if (swLoadCache(r, (uint32_t) pageId, t)) {
        *outTexture = t;
        return true;
    }

    DataWin* dw = r->base.dataWin;
    Texture* txtr = &dw->txtr.textures[pageId];
    if (txtr->blobData == nullptr && dw->mappedFile != nullptr && txtr->blobOffset != 0 && txtr->blobSize != 0) {
        // The parser left the blob in the mapped file. Decode straight from
        // it instead of copying the compressed page into the heap first.
        txtr->blobData = dw->mappedFile + txtr->blobOffset;
        txtr->mapped = true;
    } else {
        DataWin_loadTxtrIfNeeded(dw, pageId);
    }

    // The decoded RGBA buffer outlives the cache pages until conversion is
    // done, so free cache room for it and the converted page up front.
    if (txtr->blobData != nullptr && txtr->blobSize != 0) {
        int32_t blobW = 0, blobH = 0;
        if (swBlobDimensions(txtr->blobData, txtr->blobSize, &blobW, &blobH))
            swEvictForTemp(r, (size_t) blobW * (size_t) blobH * 8u, (uint32_t) pageId);
    }

    int w = 0, h = 0;
    bool gm2022_5 = DataWin_isVersionAtLeast(dw, 2022, 5, 0, 0);
    uint8_t* pixels = ImageDecoder_decodeToRgba(txtr->blobData, (size_t) txtr->blobSize, gm2022_5, &w, &h);
    // Free heap can be too fragmented for the decoder; an empty cache is not.
    if (pixels == nullptr && swEvictOldest(r, (uint32_t) pageId,
                                          "decode retry")) {
        while (swEvictOldest(r, (uint32_t) pageId, "decode retry")) {}
        pixels = ImageDecoder_decodeToRgba(txtr->blobData, (size_t) txtr->blobSize, gm2022_5, &w, &h);
        if (pixels != nullptr) ut_heap_clear_oom();
    }
    if (pixels == nullptr || w <= 0 || h <= 0) {
        free(pixels);
        p->failed = true;
        logWarn("SW: Failed to decode TXTR page %u\n", (uint32_t) pageId);
        return false;
    }

    if (txtr->mapped) {
        swDropMappedRange(txtr->blobData, txtr->blobSize);
    } else {
        free(txtr->blobData);
        txtr->blobData = nullptr;
    }

    size_t count = (size_t) w * (size_t) h;
    size_t maskBytes = (count + 7u) / 8u;
    size_t rgbBytes = count * sizeof(uint16_t);

    // Reserve room before allocating this page's converted buffers, so the
    // old cache and the new page do not both sit in memory at peak.
    swEvictForTemp(r, rgbBytes + count, (uint32_t) pageId);

    // Detect alpha content and build the RGB565 image. The mask path costs
    // 1/8th of an alpha plane, which is the common case for GameMaker pages.
    uint8_t* mask = (uint8_t*) swCacheMalloc(maskBytes);
    uint16_t* rgb = (uint16_t*) swCacheMalloc(rgbBytes);
    if (!rgb || !mask) {
        free(rgb);
        free(mask);
        free(pixels);
        p->failed = true;
        logWarn("SW: Out of memory decoding TXTR page %u\n", (uint32_t) pageId);
        return false;
    }
    memset(mask, 0, maskBytes);

    bool binary = true;
    for (size_t i = 0; i < count; i++) {
        const uint8_t* px = pixels + i * 4u;
        rgb[i] = swPack(px[0] >> 3, px[1] >> 2, px[2] >> 3);
        uint8_t a = px[3];
        if (a >= 128) mask[i >> 3] |= (uint8_t)(1u << (i & 7u));
        if (a != 0 && a != 255) binary = false;
    }

    uint8_t* alpha = nullptr;
    size_t need = rgbBytes + maskBytes;
    if (!binary) {
        free(mask);
        mask = nullptr;
        alpha = (uint8_t*) swCacheMalloc(count);
        if (!alpha) {
            free(rgb);
            free(pixels);
            p->failed = true;
            logWarn("SW: Out of memory decoding TXTR page %u alpha\n", (uint32_t) pageId);
            return false;
        }
        for (size_t i = 0; i < count; i++) alpha[i] = pixels[i * 4u + 3u];
        need = rgbBytes + count;
    }
    free(pixels);

    swEvictFor(r, need, (uint32_t) pageId);

    t->rgb = rgb;
    t->alpha = alpha;
    t->mask = mask;
    t->w = w;
    t->h = h;
    t->cropX = 0;
    t->cropY = 0;
    t->loaded = true;
    t->gen = ++s_texGen;
    t->bytes = need;
    t->lastUse = ++r->useCounter;
    r->textureBytes += need;

    swSaveCache(r, (uint32_t) pageId, t);

    size_t heapUsed = 0, heapPeak = 0;
    ut_heap_stats(&heapUsed, &heapPeak, NULL);
    logInfo("SW: Loaded TXTR page %u (%dx%d, %s, decoded, cache %.1f MB, heap %u peak %u MB)\n",
            (uint32_t) pageId, w, h, binary ? "1-bit alpha" : "8-bit alpha",
            (double) r->textureBytes / (1024.0 * 1024.0),
            (unsigned) (heapUsed >> 20), (unsigned) (heapPeak >> 20));

    *outTexture = t;
    r->stats.crop_loads++;
    return true;
}

// Loads a whole page into a fresh slot. Used for pages too small to crop and
// for the cache prebuild.
static bool swEnsureTexture(SWRenderer* r, int32_t pageId,
                            SWTexture** outTexture) {
    SWTexture* t;

    if (0 > pageId || (uint32_t) pageId >= r->textureCount) return false;
    t = swPageSlot(r, (uint32_t) pageId);
    return swEnsureTextureInto(r, pageId, t, outTexture);
}

static bool swEnsureTextureRect(SWRenderer* r, int32_t pageId,
                                int32_t sx, int32_t sy, int32_t sw, int32_t sh,
                                SWTexture** outTexture)
{
    *outTexture = nullptr;
    if (0 > pageId || (uint32_t) pageId >= r->textureCount) return false;

    SWTexturePage* p = &r->textures[pageId];

    for (int32_t i = 0; SW_PAGE_CROPS > i; i++) {
        SWTexture* t = &p->crop[i];
        if (!t->loaded) continue;
        if (sx >= t->cropX && sy >= t->cropY &&
            sx + sw <= t->cropX + t->w && sy + sh <= t->cropY + t->h) {
            t->lastUse = ++r->useCounter;
            *outTexture = t;
            return true;
        }
    }

    SWTexture* t = swPageSlot(r, (uint32_t) pageId);

    ut_audio_pump();
    int32_t fw = 0, fh = 0;
    if (sw > 0 && sh > 0 &&
        swCacheDims(r, (uint32_t) pageId, &fw, &fh) &&
        (size_t) fw * (size_t) fh >= 2u * 1024u * 1024u &&
        (size_t) sw * (size_t) sh <= (size_t) fw * (size_t) fh / 2u) {
        if (swLoadCacheRect(r, (uint32_t) pageId, sx, sy, sw, sh, t)) {
            r->stats.crop_loads++;
            *outTexture = t;
            return true;
        }
    }
    return swEnsureTextureInto(r, pageId, t, outTexture);
}

static bool swResolveTexture(SWRenderer* r, int32_t tpagIndex, TexturePageItem** outTpag, SWTexture** outTex) {
    *outTpag = nullptr;
    *outTex = nullptr;
    DataWin* dw = r->base.dataWin;
    if (0 > tpagIndex || (uint32_t) tpagIndex >= dw->tpag.count) return false;
    TexturePageItem* tpag = &dw->tpag.items[tpagIndex];
    if (0 > tpag->texturePageId || (uint32_t) tpag->texturePageId >= r->textureCount) return false;
    if (!swEnsureTextureRect(r, tpag->texturePageId, tpag->sourceX, tpag->sourceY,
                             tpag->sourceWidth, tpag->sourceHeight, outTex)) return false;
    *outTpag = tpag;
    return true;
}

// ===[ Blending ]===

/* Fills the tint tables a non-white draw blends its texels through. A white
 * draw never reads them (swBlendTexel skips the tables when cs->white), so it
 * returns without building them: with a few hundred sprite and glyph draws a
 * frame, the 128-entry fill was costing more than the small sprites it tints. */
static void swColorStateInit(SWColorState* cs, uint32_t color, uint8_t alpha) {
    uint32_t cr = BGR_R(color);
    uint32_t cg = BGR_G(color);
    uint32_t cb = BGR_B(color);

    /* The last colour's tables, since a line of text repeats one. */
    static SWColorState last;
    static uint32_t lastColor;
    static bool lastValid;

    cs->alpha = alpha;
    cs->white = (cr == 255 && cg == 255 && cb == 255);
    if (cs->white) return;
    color &= 0xFFFFFFu;
    if (!lastValid || color != lastColor) {
        for (int32_t i = 0; i < 32; i++) last.r[i] = (uint8_t)((i * cr + 127u) / 255u);
        for (int32_t i = 0; i < 64; i++) last.g[i] = (uint8_t)((i * cg + 127u) / 255u);
        for (int32_t i = 0; i < 32; i++) last.b[i] = (uint8_t)((i * cb + 127u) / 255u);
        lastColor = color;
        lastValid = true;
    }
    memcpy(cs->r, last.r, sizeof(cs->r));
    memcpy(cs->g, last.g, sizeof(cs->g));
    memcpy(cs->b, last.b, sizeof(cs->b));
}

static inline void swBlendRGB565(SWRenderer* r, SWTarget* t, int32_t idx, uint16_t src, uint8_t a, int32_t mode) {
    if (a == 0) return;

    uint16_t d = t->rgb[idx];
    int32_t dr = (d >> 11) & 31;
    int32_t dg = (d >> 5) & 63;
    int32_t db = d & 31;
    int32_t sr = (src >> 11) & 31;
    int32_t sg = (src >> 5) & 63;
    int32_t sb = src & 31;

    if (!r->blendEnabled) {
        if (r->colorWriteR) dr = sr;
        if (r->colorWriteG) dg = sg;
        if (r->colorWriteB) db = sb;
        t->rgb[idx] = swPack(dr, dg, db);
        if (t->alpha) t->alpha[idx] = a;
        return;
    }

    int32_t or_ = dr, og = dg, ob = db;
    uint32_t invA = 255u - a;

    switch (mode) {
        case bm_add:
            or_ = dr + (int32_t) swDiv255((uint32_t)(sr * a));
            og = dg + (int32_t) swDiv255((uint32_t)(sg * a));
            ob = db + (int32_t) swDiv255((uint32_t)(sb * a));
            if (or_ > 31) or_ = 31;
            if (og > 63) og = 63;
            if (ob > 31) ob = 31;
            break;
        case bm_max:
            or_ = dr > (int32_t) swDiv255((uint32_t)(sr * a)) ? dr : (int32_t) swDiv255((uint32_t)(sr * a));
            og = dg > (int32_t) swDiv255((uint32_t)(sg * a)) ? dg : (int32_t) swDiv255((uint32_t)(sg * a));
            ob = db > (int32_t) swDiv255((uint32_t)(sb * a)) ? db : (int32_t) swDiv255((uint32_t)(sb * a));
            break;
        case bm_min:
            or_ = dr < (int32_t) swDiv255((uint32_t)(sr * a)) ? dr : (int32_t) swDiv255((uint32_t)(sr * a));
            og = dg < (int32_t) swDiv255((uint32_t)(sg * a)) ? dg : (int32_t) swDiv255((uint32_t)(sg * a));
            ob = db < (int32_t) swDiv255((uint32_t)(sb * a)) ? db : (int32_t) swDiv255((uint32_t)(sb * a));
            break;
        case bm_subtract:
            or_ = dr - (int32_t) swDiv255((uint32_t)(sr * a));
            og = dg - (int32_t) swDiv255((uint32_t)(sg * a));
            ob = db - (int32_t) swDiv255((uint32_t)(sb * a));
            if (or_ < 0) or_ = 0;
            if (og < 0) og = 0;
            if (ob < 0) ob = 0;
            break;
        case bm_reverse_subtract:
            or_ = (int32_t) swDiv255((uint32_t)(sr * a)) - dr;
            og = (int32_t) swDiv255((uint32_t)(sg * a)) - dg;
            ob = (int32_t) swDiv255((uint32_t)(sb * a)) - db;
            if (or_ < 0) or_ = 0;
            if (og < 0) og = 0;
            if (ob < 0) ob = 0;
            break;
        case bm_normal:
        default:
            or_ = (int32_t) swDiv255((uint32_t)(sr * a + dr * invA));
            og = (int32_t) swDiv255((uint32_t)(sg * a + dg * invA));
            ob = (int32_t) swDiv255((uint32_t)(sb * a + db * invA));
            break;
    }

    if (r->colorWriteR) dr = or_;
    if (r->colorWriteG) dg = og;
    if (r->colorWriteB) db = ob;
    t->rgb[idx] = swPack(dr, dg, db);

    if (t->alpha) {
        int32_t da = t->alpha[idx];
        int32_t oa;
        if (!r->blendEnabled) {
            oa = a;
        } else if (mode == bm_add) {
            oa = da + a;
            if (oa > 255) oa = 255;
        } else {
            oa = a + (int32_t) swDiv255((uint32_t)(da * invA));
            if (oa > 255) oa = 255;
        }
        if (r->colorWriteA) t->alpha[idx] = (uint8_t) oa;
    }
}

static inline void swBlendTexel(SWRenderer* r, SWTarget* t, int32_t idx, uint16_t src, uint8_t texA, const SWColorState* cs) {
    if (texA == 0 || cs->alpha == 0) return;
    uint32_t a = cs->alpha == 255 ? texA : swDiv255((uint32_t) texA * cs->alpha);
    if (a == 0) return;
    if (r->alphaTestEnabled && a <= r->alphaTestRef) return;
    if (!cs->white) {
        src = swPack(cs->r[(src >> 11) & 31], cs->g[(src >> 5) & 63], cs->b[src & 31]);
    }
    if (r->fogEnabled) src = r->fogRGB;
    swBlendRGB565(r, t, idx, src, (uint8_t) a, r->blendMode);
}

static inline void swBlendColor(SWRenderer* r, SWTarget* t, int32_t idx, int32_t cr, int32_t cg, int32_t cb, uint8_t a) {
    if (a == 0) return;
    if (r->alphaTestEnabled && a <= r->alphaTestRef) return;
    if (cr < 0) cr = 0; else if (cr > 255) cr = 255;
    if (cg < 0) cg = 0; else if (cg > 255) cg = 255;
    if (cb < 0) cb = 0; else if (cb > 255) cb = 255;
    uint16_t src = swPack(cr >> 3, cg >> 2, cb >> 3);
    if (r->fogEnabled) src = r->fogRGB;
    swBlendRGB565(r, t, idx, src, a, r->blendMode);
}

// ===[ Textured quads ]===

static void swDrawTextureQuadAffine(SWRenderer* r, SWTarget* t, const SWTexture* tex,
                                    float u0, float v0, float u1, float v1,
                                    float p0x, float p0y, float p1x, float p1y,
                                    float p2x, float p2y, float p3x, float p3y,
                                    uint32_t c1, uint32_t c2, uint32_t c3, uint32_t c4,
                                    uint8_t alpha, bool multiColor);

/* The source rect of the quad being drawn, in texel coordinates of its
 * crop, so a sampler can stay inside the sprite. */
static struct {
    bool valid;
    int32_t x0, y0, x1, y1;
} s_srcRect;
static bool s_drawingText;

/* Small sprites drawn smaller than their source, as on the 640x480 battle
 * screen or a moth shrunk mid-flap: point sampling keeps one texel per
 * pixel, so a thin, dithered or shrunk bullet can lose most of them. A
 * pixel whose sampled texel shows is drawn as before; one whose texel is
 * clear averages the area it covers instead (at most a 4x4 grid of it):
 * alpha is the mean coverage and the colour the alpha-weighted mean. Text
 * keeps point sampling. */
#define SW_COVER_MAX_AREA 4096

static bool swCoverage(void) {
#ifdef SIMULATOR
    static int off = -1;

    if (off < 0) {
        const char* e = getenv("UNDERTALE_POINT_HALF");

        off = e != NULL && *e != '\0' && *e != '0';
    }
    return !off;
#else
    return true;
#endif
}

/* The texels a pixel at fixed-point coordinate c with step st covers,
 * clamped to [lo, hi]: up to four, evenly spaced. */
static inline __attribute__((always_inline)) int32_t swCoverTexels(
    int32_t c, int32_t st, int32_t lo, int32_t hi,
                             int32_t out[4]) {
    int32_t half = (st < 0 ? -st : st) / 2;
    int32_t first = (c - half) >> 16;
    int32_t last = (c + half - 1) >> 16;
    int32_t span;

    if (first < lo) first = lo;
    if (last > hi) last = hi;
    if (last < first) return 0;
    span = last - first;
    /* Up to three taps are the span's own texels; no division on the ARM. */
    out[0] = first;
    out[1] = first + 1;
    out[2] = first + 2;
    if (span < 3) return span + 1;
    out[1] = first + span / 3;
    out[2] = first + (span * 2) / 3;
    out[3] = last;
    return 4;
}

/* 65536 / n + 1: (x * it) >> 16 is x / n for every x a 4x4 window reaches. */
static const uint32_t s_coverRecip[17] = {
    0, 65537, 32769, 21846, 16385, 13108, 10923, 9363, 8193,
    7282, 6554, 5958, 5462, 5042, 4682, 4370, 4097
};

static uint32_t s_coverInvKey[64], s_coverInvVal[64];

/* A coverage draw's colours and coverages, by its source texels and sample
 * positions: a battle redraws the same half-size sprites every frame. A draw
 * is recorded the second time it is seen, so a moving sprite costs nothing.
 * Up to 256 draws of at most SW_COVER_MAX_AREA pixels, 3 MB, given back
 * first when the heap runs short. */
#define SW_COVER_MEMO 256
typedef struct {
    const SWTexture* tex;
    uint32_t gen;
    int32_t sx0, sy0, sx1, sy1, uStart, uStep, v, vStep, w, h;
    uint16_t* rgb;              /* w * h colours, then w * h coverages */
} SWCoverMemo;
static SWCoverMemo s_coverMemo[SW_COVER_MEMO];

/* The memo is forgotten, not freed, when the heap it lives in is new. */
static void swCoverMemoReset(bool release) {
    for (int32_t i = 0; release && i < SW_COVER_MEMO; i++)
        free(s_coverMemo[i].rgb);
    memset(s_coverMemo, 0, sizeof s_coverMemo);
}

static bool swCoverMemoRelease(void) {
    for (int32_t i = 0; i < SW_COVER_MEMO; i++) {
        if (s_coverMemo[i].rgb) {
            swCoverMemoReset(true);
            return true;
        }
    }
    return false;
}

static inline void swCoverPut(uint16_t* dstRgb, uint8_t* dstAlpha,
                              int32_t dstIdx, uint16_t s, uint32_t cover,
                              uint8_t drawA) {
    uint32_t a = drawA == 255 ? cover : swDiv255(cover * drawA);
    if (a == 0) return;
    if (a == 255) {
        dstRgb[dstIdx] = s;
        if (dstAlpha) dstAlpha[dstIdx] = 255;
        return;
    }
    uint16_t d = dstRgb[dstIdx];
    uint32_t invA = 255u - a;
    dstRgb[dstIdx] = swBlendFast(s, d, a);
    if (dstAlpha) {
        int32_t da = dstAlpha[dstIdx];
        int32_t oa = (int32_t) a + (int32_t) swDiv255((uint32_t) (da * invA));
        dstAlpha[dstIdx] = (uint8_t) (oa > 255 ? 255 : oa);
    }
}

/* The mean colour and coverage of the texels a pixel at u covers in the
 * texel rows given, for a pixel whose own texel is clear: 0 when it draws
 * nothing. */
static uint32_t __attribute__((noinline)) swCoverMean(
        const SWTexture* tex, const int32_t* rows, int32_t nrows, int32_t u,
        int32_t uStep, int32_t bx0, int32_t bx1, uint16_t* sOut) {
    const int32_t texW = tex->w;
    int32_t cols[4];
    int32_t ncols = swCoverTexels(u, uStep, bx0, bx1, cols);
    uint32_t sumA = 0, sumR = 0, sumG = 0, sumB = 0, n = 0;

    /* Most clear pixels cover only clear texels, and then draw nothing: one
     * pass of loads finds that. */
    if (tex->alpha != NULL) {
        uint32_t any = 0;

        for (int32_t j = 0; j < nrows; j++) {
            const uint8_t* ar = tex->alpha + rows[j] * texW;

            for (int32_t i = 0; i < ncols; i++) any |= ar[cols[i]];
        }
        if (any == 0) return 0;
    } else if (tex->mask != NULL) {
        uint32_t any = 0;

        for (int32_t j = 0; j < nrows; j++) {
            for (int32_t i = 0; i < ncols; i++) {
                int32_t idx = rows[j] * texW + cols[i];

                any |= (uint32_t) tex->mask[idx >> 3] >> (idx & 7);
            }
        }
        if ((any & 1u) == 0) return 0;
    }
    for (int32_t j = 0; j < nrows; j++) {
        for (int32_t i = 0; i < ncols; i++) {
            int32_t idx = rows[j] * texW + cols[i];
            uint32_t ta = swTextureAlpha(tex, idx);

            n++;
            if (ta == 0) continue;
            uint16_t c = tex->rgb[idx];
            sumA += ta;
            sumR += ((c >> 11) & 31) * ta;
            sumG += ((c >> 5) & 63) * ta;
            sumB += (c & 31) * ta;
        }
    }
    if (n == 0 || sumA == 0) return 0;
    /* x / sumA is (x * inv) >> 32, exact for every x and sumA a 4x4 window
     * reaches. Few sums recur, so the division is cached. */
    {
        uint32_t slot = sumA & 63u;

        if (s_coverInvKey[slot] != sumA) {
            s_coverInvKey[slot] = sumA;
            s_coverInvVal[slot] = 0xFFFFFFFFu / sumA;
        }
        uint64_t inv = (uint64_t) s_coverInvVal[slot] + 1u;

        *sOut = swPack((int32_t) (((sumR + sumA / 2) * inv) >> 32),
                       (int32_t) (((sumG + sumA / 2) * inv) >> 32),
                       (int32_t) (((sumB + sumA / 2) * inv) >> 32));
        return (sumA + n / 2) * s_coverRecip[n] >> 16;
    }
}

/* The sampling loop: draws each pixel, or with record stores its colour and
 * coverage instead. Built once each way, so the drawing loop carries no test
 * for it. */
static inline __attribute__((always_inline)) void swCoverLoop(
        SWTarget* t, const SWTexture* tex, int32_t ix0, int32_t ix1,
        int32_t iy0, int32_t iy1, int32_t uStart, int32_t uStep, int32_t v,
        int32_t vStep, uint8_t drawA, bool record, uint16_t* recRgb,
        uint8_t* recCover) {
    const int32_t texW = tex->w;
    const int32_t texH = tex->h;
    const int32_t dstW = t->w;
    uint16_t* dstRgb = t->rgb;
    uint8_t* dstAlpha = t->alpha;
    int32_t bx0 = s_srcRect.x0 < 0 ? 0 : s_srcRect.x0;
    int32_t bx1 = s_srcRect.x1 >= texW ? texW - 1 : s_srcRect.x1;
    int32_t by0 = s_srcRect.y0 < 0 ? 0 : s_srcRect.y0;
    int32_t by1 = s_srcRect.y1 >= texH ? texH - 1 : s_srcRect.y1;

    for (int32_t y = iy0; y < iy1; y++, v += vStep) {
        int32_t rows[4];
        int32_t nrows = swCoverTexels(v, vStep, by0, by1, rows);
        int32_t u = uStart;

        if (nrows == 0) continue;
        int32_t ty = v >> 16;

        if (ty < 0) ty = 0; else if (ty >= texH) ty = texH - 1;
        for (int32_t x = ix0; x < ix1; x++, u += uStep) {
            int32_t tx = u >> 16;

            if (tx < 0) tx = 0; else if (tx >= texW) tx = texW - 1;
            uint32_t cover;
            uint16_t s;
            {
                int32_t idx = ty * texW + tx;
                uint32_t ta = swTextureAlpha(tex, idx);

                /* A shown texel is its own mean: colour and coverage as is. */
                if (ta != 0) {
                    cover = ta;
                    s = tex->rgb[idx];
                } else {
                    cover = swCoverMean(tex, rows, nrows, u, uStep, bx0, bx1,
                                        &s);
                    if (cover == 0) continue;
                }
            }
            if (record) {
                int32_t k = (y - iy0) * (ix1 - ix0) + (x - ix0);

                recRgb[k] = s;
                recCover[k] = (uint8_t) cover;
            } else {
                swCoverPut(dstRgb, dstAlpha, y * dstW + x, s, cover, drawA);
            }
        }
    }
}

/* One row of swCoverLoop drawn onto a target without alpha, for one kind
 * of texture: the loop's state stays in registers. */
static inline __attribute__((always_inline)) void swCoverRowKind(
        uint16_t* dst, int32_t n, const SWTexture* tex, int32_t ty,
        const int32_t* rows, int32_t nrows, int32_t u, int32_t uStep,
        int32_t bx0, int32_t bx1, uint32_t drawA, bool alpha) {
    const int32_t texW = tex->w;
    const int32_t base = ty * texW;
    const uint16_t* srow = tex->rgb + base;
    const uint8_t* arow = alpha ? tex->alpha + base : NULL;
    const uint8_t* mask = tex->mask;

    for (uint16_t* end = dst + n; dst < end; dst++, u += uStep) {
        int32_t tx = u >> 16;
        uint32_t cover;
        uint16_t s;

        if (tx < 0) tx = 0; else if (tx >= texW) tx = texW - 1;
        if (alpha)
            cover = arow[tx];
        else
            cover = (mask[(base + tx) >> 3] >> ((base + tx) & 7)) & 1 ? 255
                                                                      : 0;
        if (cover != 0) {
            s = srow[tx];
        } else {
            cover = swCoverMean(tex, rows, nrows, u, uStep, bx0, bx1, &s);
            if (cover == 0) continue;
        }
        if (drawA != 255) {
            cover = swDiv255(cover * drawA);
            if (cover == 0) continue;
        }
        *dst = cover == 255 ? s : swBlendFast(s, *dst, cover);
    }
}

static void __attribute__((noinline)) swCoverRowA(
        uint16_t* dst, int32_t n, const SWTexture* tex, int32_t ty,
        const int32_t* rows, int32_t nrows, int32_t u, int32_t uStep,
        int32_t bx0, int32_t bx1, uint32_t drawA) {
    swCoverRowKind(dst, n, tex, ty, rows, nrows, u, uStep, bx0, bx1, drawA,
                   true);
}

static void __attribute__((noinline)) swCoverRowM(
        uint16_t* dst, int32_t n, const SWTexture* tex, int32_t ty,
        const int32_t* rows, int32_t nrows, int32_t u, int32_t uStep,
        int32_t bx0, int32_t bx1, uint32_t drawA) {
    swCoverRowKind(dst, n, tex, ty, rows, nrows, u, uStep, bx0, bx1, drawA,
                   false);
}

static void __attribute__((noinline)) swCoverDraw(
        SWTarget* t, const SWTexture* tex, int32_t ix0, int32_t ix1,
        int32_t iy0, int32_t iy1, int32_t uStart, int32_t uStep, int32_t v,
        int32_t vStep, uint8_t drawA) {
    if (t->alpha == NULL) {
        const int32_t texW = tex->w;
        const int32_t texH = tex->h;
        int32_t bx0 = s_srcRect.x0 < 0 ? 0 : s_srcRect.x0;
        int32_t bx1 = s_srcRect.x1 >= texW ? texW - 1 : s_srcRect.x1;
        int32_t by0 = s_srcRect.y0 < 0 ? 0 : s_srcRect.y0;
        int32_t by1 = s_srcRect.y1 >= texH ? texH - 1 : s_srcRect.y1;

        for (int32_t y = iy0; y < iy1; y++, v += vStep) {
            int32_t rows[4];
            int32_t nrows = swCoverTexels(v, vStep, by0, by1, rows);
            int32_t ty = v >> 16;
            uint16_t* dst = t->rgb + y * t->w + ix0;

            if (nrows == 0) continue;
            if (ty < 0) ty = 0; else if (ty >= texH) ty = texH - 1;
            if (tex->alpha)
                swCoverRowA(dst, ix1 - ix0, tex, ty, rows, nrows, uStart,
                            uStep, bx0, bx1, drawA);
            else
                swCoverRowM(dst, ix1 - ix0, tex, ty, rows, nrows, uStart,
                            uStep, bx0, bx1, drawA);
        }
        return;
    }
    swCoverLoop(t, tex, ix0, ix1, iy0, iy1, uStart, uStep, v, vStep, drawA,
                false, NULL, NULL);
}

static void __attribute__((noinline)) swCoverRecord(
        SWTarget* t, const SWTexture* tex, int32_t ix0, int32_t ix1,
        int32_t iy0, int32_t iy1, int32_t uStart, int32_t uStep, int32_t v,
        int32_t vStep, uint16_t* recRgb, uint8_t* recCover) {
    swCoverLoop(t, tex, ix0, ix1, iy0, iy1, uStart, uStep, v, vStep, 255,
                true, recRgb, recCover);
}

/* One row of a recorded coverage draw onto a target without alpha:
 * swCoverPut's result, with the loop's state in registers. */
static void __attribute__((noinline)) swCoverReplayRow(
        uint16_t* dst, const uint16_t* src, const uint8_t* cov, int32_t n,
        uint32_t drawA) {
    /* At full alpha a run of whole coverage is a copy. */
    if (drawA == 255) {
        const uint8_t* const end = cov + n;

        while (cov < end) {
            uint32_t a = *cov;

            if (a == 255) {
                const uint8_t* run = cov;
                int32_t len;

                do cov++; while (cov < end && *cov == 255);
                len = (int32_t) (cov - run);
                if (len >= 8) {
                    memcpy(dst, src, (size_t) len * sizeof(uint16_t));
                    dst += len;
                    src += len;
                } else {
                    for (; len > 0; len--) *dst++ = *src++;
                }
                continue;
            }
            if (a != 0) *dst = swBlendFast(*src, *dst, a);
            cov++;
            src++;
            dst++;
        }
        return;
    }
    for (const uint8_t* end = cov + n; cov < end; cov++, src++, dst++) {
        uint32_t a = *cov;

        if (a == 0) continue;
        if (drawA != 255) {
            a = swDiv255(a * drawA);
            if (a == 0) continue;
        }
        *dst = a == 255 ? *src : swBlendFast(*src, *dst, a);
    }
}

static void swDrawCoverage(SWTarget* t, const SWTexture* tex,
                           int32_t ix0, int32_t ix1, int32_t iy0, int32_t iy1,
                           int32_t uStart, int32_t uStep, int32_t v,
                           int32_t vStep, uint8_t drawA) {
    const int32_t dstW = t->w;
    uint16_t* dstRgb = t->rgb;
    uint8_t* dstAlpha = t->alpha;
    int32_t w = ix1 - ix0, h = iy1 - iy0;

    if (tex->loaded && w > 0 && h > 0) {
        uint32_t hash = (uint32_t) (uintptr_t) tex * 31u ^ tex->gen * 7u ^
                        (uint32_t) uStart * 13u ^ (uint32_t) v * 17u ^
                        (uint32_t) s_srcRect.x0 * 19u ^
                        (uint32_t) s_srcRect.y0 * 23u ^
                        (uint32_t) (w * 29 + h);
        SWCoverMemo* m = &s_coverMemo[(hash ^ hash >> 6 ^ hash >> 12) &
                                      (SW_COVER_MEMO - 1)];

        bool same = m->tex == tex && m->gen == tex->gen &&
            m->uStart == uStart && m->v == v && m->w == w && m->h == h &&
            m->uStep == uStep && m->vStep == vStep &&
            m->sx0 == s_srcRect.x0 && m->sy0 == s_srcRect.y0 &&
            m->sx1 == s_srcRect.x1 && m->sy1 == s_srcRect.y1;

        if (!same) {
            free(m->rgb);
            m->rgb = NULL;
            m->tex = tex;
            m->gen = tex->gen;
            m->sx0 = s_srcRect.x0;
            m->sy0 = s_srcRect.y0;
            m->sx1 = s_srcRect.x1;
            m->sy1 = s_srcRect.y1;
            m->uStart = uStart;
            m->uStep = uStep;
            m->v = v;
            m->vStep = vStep;
            m->w = w;
            m->h = h;
        } else if (!m->rgb) {
            m->rgb = (uint16_t*) swCacheMalloc((size_t) (w * h) * 3u);
            if (!m->rgb)
                ut_heap_clear_oom();
            else {
                memset(m->rgb + w * h, 0, (size_t) (w * h));
                swCoverRecord(t, tex, ix0, ix1, iy0, iy1, uStart, uStep, v,
                              vStep, m->rgb, (uint8_t*) (m->rgb + w * h));
            }
        }
        if (m->rgb && same) {
            const uint16_t* src = m->rgb;
            const uint8_t* cov = (const uint8_t*) (m->rgb + w * h);

            for (int32_t y = iy0; y < iy1; y++) {
                int32_t dstIdx = y * dstW + ix0;

                if (dstAlpha == NULL) {
                    swCoverReplayRow(dstRgb + dstIdx, src, cov, w, drawA);
                    src += w;
                    cov += w;
                    continue;
                }
                for (int32_t k = 0; k < w; k++, src++, cov++)
                    if (*cov)
                        swCoverPut(dstRgb, dstAlpha, dstIdx + k, *src, *cov,
                                   drawA);
            }
            return;
        }
    }
    swCoverDraw(t, tex, ix0, ix1, iy0, iy1, uStart, uStep, v, vStep, drawA);
}

/* Pixels that took the 1:1 row copy below rather than the sampling loop, so
 * the engine's ARM model can charge them what they cost. */
static uint32_t s_copy_pixels;

/* A large draw of a mostly clear alpha texture, as the battle's grid
 * background is (98% of its texels clear), reads only its runs of shown
 * texels. Smaller draws do not build the table. */
#define SW_SPAN_MIN_AREA 4096

/* Builds the nonzero-alpha runs of a loaded texture page once; false when
 * they are too many to help or there is no memory for them. A surface drawn
 * as a texture (not loaded) changes, so it has none. */
static bool swTextureSpans(SWTexture* t)
{
    const uint8_t* a = t->alpha;
    uint32_t count = 0, n = 0;
    uint16_t* spans;
    uint32_t* rows;

    if (t->spanRow) return true;
    if (t->spansTried || !t->loaded || !a || t->w <= 0 || t->h <= 0 ||
        t->w > 65535)
        return false;
    t->spansTried = true;
    for (int32_t y = 0; y < t->h; y++) {
        const uint8_t* row = a + (size_t) y * (size_t) t->w;
        bool in = false;

        for (int32_t x = 0; x < t->w; x++) {
            if (row[x] != 0 && !in) count++;
            in = row[x] != 0;
        }
    }
    if (count > (uint32_t) t->w * (uint32_t) t->h / 16u) return false;
    rows = (uint32_t*) swCacheMalloc(((size_t) t->h + 1) * sizeof(uint32_t));
    spans = (uint16_t*) swCacheMalloc((count ? count : 1) * 2 * sizeof(uint16_t));
    if (!rows || !spans) {
        free(rows);
        free(spans);
        ut_heap_clear_oom();
        return false;
    }
    for (int32_t y = 0; y < t->h; y++) {
        const uint8_t* row = a + (size_t) y * (size_t) t->w;
        int32_t x = 0;

        rows[y] = n;
        while (x < t->w) {
            int32_t x0;

            while (x < t->w && row[x] == 0) x++;
            if (x == t->w) break;
            x0 = x;
            while (x < t->w && row[x] != 0) x++;
            spans[2 * n] = (uint16_t) x0;
            spans[2 * n + 1] = (uint16_t) x;
            n++;
        }
    }
    rows[t->h] = n;
    t->spans = spans;
    t->spanRow = rows;
    return true;
}

/* What a large draw at one alpha needs once: the target alpha after each
 * value. */
#define SW_CONST_BLEND_MIN_AREA 4096
typedef struct {
    bool valid;
    uint8_t a;
    uint8_t la[256];            /* destination alpha after */
} SWConstBlend;

static const SWConstBlend* swConstBlend(uint32_t a) {
    static SWConstBlend cache[2];
    static int next;
    uint32_t invA = 255u - a;
    SWConstBlend* b;

    for (int32_t i = 0; i < 2; i++)
        if (cache[i].valid && cache[i].a == a) return &cache[i];
    b = &cache[next++ & 1];
    b->valid = true;
    b->a = (uint8_t) a;
    for (uint32_t d = 0; d < 256; d++) {
        uint32_t oa = a + swDiv255(d * invA);
        b->la[d] = (uint8_t) (oa > 255 ? 255 : oa);
    }
    return b;
}

static inline uint16_t swConstBlendPixel(const SWConstBlend* b, uint16_t s,
                                         uint16_t d) {
    return swBlendFast(s, d, b->a);
}

/* swBlendFast with a source fixed for the whole draw, which a darkness
 * sprite is: sk = s32 * k and nk = -k for k = (a + 4) >> 3, so the product
 * comes out of one multiply-accumulate, the same bits as swBlendFast's. */
static inline __attribute__((always_inline)) uint16_t swBlendSolid(
    uint16_t d, uint32_t sk, uint32_t nk) {
    uint32_t d32 = ((uint32_t) d | ((uint32_t) d << 16)) & 0x07E0F81Fu;
    uint32_t r = (d32 + ((d32 * nk + sk) >> 5)) & 0x07E0F81Fu;

    return (uint16_t) (r | (r >> 16));
}

static bool swTextureSolid(SWTexture* t, uint16_t* rgb) {
    if (t->solid == 0) {
        int32_t n = t->w * t->h;
        int32_t i = 0;
        uint16_t c = 0;

        t->solid = 1;
        while (i < n && t->mask && !(t->mask[i >> 3] & (1u << (i & 7))))
            i++;
        if (i < n && !t->alpha) {
            c = t->rgb[i];
            for (; i < n; i++)
                if (t->rgb[i] != c &&
                    (!t->mask || (t->mask[i >> 3] & (1u << (i & 7)))))
                    break;
            if (i == n) {
                t->solid = 2;
                t->solidRgb = c;
            }
        }
    }
    *rgb = t->solidRgb;
    return t->solid == 2;
}

/* One row a texel a pixel at one alpha. Its own function: inside the big
 * blit below the loop runs out of registers and takes twice the
 * instructions. mask and its bit index are those of src[0]; maskless
 * textures pass NULL. Each mix of mask and target alpha has its own copy,
 * the checks compiled out. */
static inline __attribute__((always_inline)) void swConstBlendRowImpl(
    uint16_t* dst, uint8_t* dstA, const uint16_t* src, const uint8_t* mask,
    uint32_t bit, int32_t n, const SWConstBlend* b, bool solid,
    uint32_t sk) {
    /* Read once: a byte store through dstA could be b->a, so the compiler
     * would otherwise reload it every pixel. */
    const uint32_t a = b->a;
    const uint32_t nk = 0u - ((a + 4u) >> 3);
    int32_t k = 0;
#define SW_CB_PIXEL(i)                                                      \
    do {                                                                    \
        dst[i] = solid ? swBlendSolid(dst[i], sk, nk)                       \
                       : swBlendFast(src[i], dst[i], a);                    \
        if (dstA) dstA[i] = b->la[dstA[i]];                                 \
    } while (0)

    /* A mask byte that is all shown or all hidden is eight pixels with no
     * bit tests. */
    if (mask) {
        for (; k < n && (bit & 7); k++, bit++) {
            if (!(mask[bit >> 3] & (1u << (bit & 7)))) continue;
            SW_CB_PIXEL(k);
        }
        for (; k + 8 <= n; k += 8, bit += 8) {
            uint32_t m = mask[bit >> 3];

            if (m == 0) continue;
            if (m == 0xFF) {
                SW_CB_PIXEL(k); SW_CB_PIXEL(k + 1);
                SW_CB_PIXEL(k + 2); SW_CB_PIXEL(k + 3);
                SW_CB_PIXEL(k + 4); SW_CB_PIXEL(k + 5);
                SW_CB_PIXEL(k + 6); SW_CB_PIXEL(k + 7);
                continue;
            }
            for (int32_t j = 0; j < 8; j++)
                if (m & (1u << j)) SW_CB_PIXEL(k + j);
        }
    }
    for (; k < n; k++, bit++) {
        if (mask && !(mask[bit >> 3] & (1u << (bit & 7)))) continue;
        SW_CB_PIXEL(k);
    }
#undef SW_CB_PIXEL
}

#define SW_CONST_BLEND_ROW(name, M, A, SOLID)                               \
    static __attribute__((noinline)) void name(                             \
        uint16_t* dst, uint8_t* dstA, const uint16_t* src,                  \
        const uint8_t* mask, uint32_t bit, int32_t n,                       \
        const SWConstBlend* b, uint32_t sk) {                               \
        (void) dstA; (void) mask; (void) sk;                                \
        swConstBlendRowImpl(dst, A, src, M, bit, n, b, SOLID, sk);          \
    }
SW_CONST_BLEND_ROW(swConstBlendRowPlain, NULL, NULL, false)

/* The masked case on its own: a light over a plain floor repeats one
 * source over one colour, so a pixel like the last takes its result. */
static __attribute__((noinline)) void swConstBlendRowMask(
    uint16_t* dst, uint8_t* dstA, const uint16_t* src, const uint8_t* mask,
    uint32_t bit, int32_t n, const SWConstBlend* b, uint32_t sk) {
    const uint32_t a = b->a;
    uint16_t* const end = dst + n;
    const uint8_t* mp;
    uint32_t ps = 0x10000u, pd = 0, pr = 0;

    (void) dstA; (void) sk;
#define SW_CB_MEMO(j)                                                       \
    do {                                                                    \
        uint32_t s_ = src[j], d_ = dst[j];                                  \
        if (s_ != ps || d_ != pd) {                                         \
            ps = s_;                                                        \
            pd = d_;                                                        \
            pr = swBlendFast((uint16_t) s_, (uint16_t) d_, a);              \
        }                                                                   \
        dst[j] = (uint16_t) pr;                                             \
    } while (0)
    for (; dst < end && (bit & 7); dst++, src++, bit++)
        if (mask[bit >> 3] & (1u << (bit & 7))) SW_CB_MEMO(0);
    for (mp = mask + (bit >> 3); end - dst >= 8; dst += 8, src += 8) {
        uint32_t m = *mp++;

        if (m == 0xFF) {
            SW_CB_MEMO(0); SW_CB_MEMO(1); SW_CB_MEMO(2); SW_CB_MEMO(3);
            SW_CB_MEMO(4); SW_CB_MEMO(5); SW_CB_MEMO(6); SW_CB_MEMO(7);
        } else if (m) {
            for (int32_t j = 0; j < 8; j++)
                if (m & (1u << j)) SW_CB_MEMO(j);
        }
    }
    for (bit = (uint32_t) (mp - mask) << 3; dst < end; dst++, src++, bit++)
        if (mask[bit >> 3] & (1u << (bit & 7))) SW_CB_MEMO(0);
#undef SW_CB_MEMO
}

/* The masked one-colour case on its own: a darkness over a dark room
 * repeats one colour beneath, so a pixel like the last takes its result. */
static __attribute__((noinline)) void swConstBlendRowMaskSolid(
    uint16_t* dst, uint8_t* dstA, const uint16_t* src, const uint8_t* mask,
    uint32_t bit, int32_t n, const SWConstBlend* b, uint32_t sk) {
    const uint32_t nk = 0u - ((b->a + 4u) >> 3);
    uint16_t* const end = dst + n;
    const uint8_t* mp;
    uint32_t pd = 0x10000u, pr = 0;

    (void) dstA; (void) src;
#define SW_CBS_MEMO(j)                                                      \
    do {                                                                    \
        uint32_t d_ = dst[j];                                               \
        if (d_ != pd) {                                                     \
            pd = d_;                                                        \
            pr = swBlendSolid((uint16_t) d_, sk, nk);                       \
        }                                                                   \
        dst[j] = (uint16_t) pr;                                             \
    } while (0)
    for (; dst < end && (bit & 7); dst++, bit++)
        if (mask[bit >> 3] & (1u << (bit & 7))) SW_CBS_MEMO(0);
    for (mp = mask + (bit >> 3); end - dst >= 8; dst += 8) {
        uint32_t m = *mp++;

        if (m == 0xFF) {
            SW_CBS_MEMO(0); SW_CBS_MEMO(1); SW_CBS_MEMO(2); SW_CBS_MEMO(3);
            SW_CBS_MEMO(4); SW_CBS_MEMO(5); SW_CBS_MEMO(6); SW_CBS_MEMO(7);
        } else if (m) {
            for (int32_t j = 0; j < 8; j++)
                if (m & (1u << j)) SW_CBS_MEMO(j);
        }
    }
    for (bit = (uint32_t) (mp - mask) << 3; dst < end; dst++, bit++)
        if (mask[bit >> 3] & (1u << (bit & 7))) SW_CBS_MEMO(0);
#undef SW_CBS_MEMO
}
SW_CONST_BLEND_ROW(swConstBlendRowAlphaOnly, NULL, dstA, false)
SW_CONST_BLEND_ROW(swConstBlendRowMaskAlpha, mask, dstA, false)

/* solid: a masked one-colour texture onto a target with no alpha, and sk
 * is then swBlendSolid's. */
static void swConstBlendRow(uint16_t* dst, uint8_t* dstA, const uint16_t* src,
                            const uint8_t* mask, uint32_t bit, int32_t n,
                            const SWConstBlend* b, bool solid, uint32_t sk) {
    if (mask)
        (dstA ? swConstBlendRowMaskAlpha
              : solid ? swConstBlendRowMaskSolid : swConstBlendRowMask)(
            dst, dstA, src, mask, bit, n, b, sk);
    else
        (dstA ? swConstBlendRowAlphaOnly : swConstBlendRowPlain)(
            dst, dstA, src, mask, bit, n, b, sk);
}

/* One row of a texture with an alpha channel at the draw's alpha, as the
 * general loop below draws it; on its own for the registers, as above. The
 * common case, every sample inside the texture and no target alpha, gets a
 * copy with those checks compiled out. */
static inline __attribute__((always_inline)) void swBlendRowAlphaImpl(
    uint16_t* dst, uint8_t* dstA, const uint16_t* srcRow,
    const uint8_t* alphaRow, int32_t u, int32_t uStep, int32_t n,
    int32_t texW, bool clamp, uint32_t drawA) {
    for (int32_t k = 0; k < n; k++, u += uStep) {
        int32_t tx = u >> 16;
        uint32_t ta, a;

        if (clamp) {
            if (tx < 0) tx = 0; else if (tx >= texW) tx = texW - 1;
        }
        ta = alphaRow[tx];
        if (ta == 0) continue;
        a = drawA == 255 ? ta : swDiv255(ta * drawA);
        if (a == 0) continue;
        if (a == 255) {
            dst[k] = srcRow[tx];
            if (dstA) dstA[k] = 255;
            continue;
        }
        dst[k] = swBlendFast(srcRow[tx], dst[k], a);
        if (dstA) {
            uint32_t oa = a + swDiv255(dstA[k] * (255u - a));
            dstA[k] = (uint8_t) (oa > 255 ? 255 : oa);
        }
    }
}

/* swBlendFast with its 32-step weight k given. k = 32 gives s exactly and
 * k = 0 gives d. */
static inline __attribute__((always_inline)) uint16_t swBlendFastK(
    uint16_t s, uint16_t d, uint32_t k) {
    uint32_t s32 = ((uint32_t) s | ((uint32_t) s << 16)) & 0x07E0F81Fu;
    uint32_t d32 = ((uint32_t) d | ((uint32_t) d << 16)) & 0x07E0F81Fu;
    uint32_t r = (d32 + (((s32 - d32) * k) >> 5)) & 0x07E0F81Fu;

    return (uint16_t) (r | (r >> 16));
}

/* swBlendRowAlphaImpl's common case, with no target alpha: each texel
 * alpha's weight at the draw's alpha comes from a table, so the divide and
 * both end tests are one load. */
static __attribute__((noinline)) void swBlendRowAlphaInside(
    uint16_t* dst, const uint16_t* srcRow, const uint8_t* alphaRow,
    int32_t u, int32_t uStep, int32_t n, uint32_t drawA) {
    static uint8_t kt[256];
    static uint32_t ktA = 256;

    if (ktA != drawA) {
        for (uint32_t ta = 0; ta < 256; ta++) {
            uint32_t a = drawA == 255 ? ta : swDiv255(ta * drawA);

            kt[ta] = (uint8_t) ((a + 4u) >> 3);
        }
        ktA = drawA;
    }
    if (uStep == 65536) {
        const uint16_t* src = srcRow + (u >> 16);
        const uint8_t* al = alphaRow + (u >> 16);

        for (int32_t k = 0; k < n; k++) {
            uint32_t w = kt[al[k]];

            if (w == 0) continue;
            if (w == 32) dst[k] = src[k];
            else dst[k] = swBlendFastK(src[k], dst[k], w);
        }
        return;
    }
    if (uStep == 32768) {
        /* Twice the width: each texel's weight and spread colour serve the
         * two pixels it covers. */
        int32_t k = 0, tx = u >> 16;

        if ((u & 0x8000) && n > 0) {
            uint32_t w = kt[alphaRow[tx]];

            if (w == 32) dst[0] = srcRow[tx];
            else if (w) dst[0] = swBlendFastK(srcRow[tx], dst[0], w);
            k = 1;
            tx++;
        }
        {
            uint16_t* dp = dst + k;
            uint16_t* de = dp + ((n - k) & ~1);
            const uint8_t* ap = alphaRow + tx;
            const uint16_t* sp = srcRow + tx;

            for (; dp < de; dp += 2) {
                uint32_t w = kt[*ap++];
                uint32_t sc = *sp++, d0, d1;

                if (w == 0) continue;
                if (w == 32) {
                    dp[0] = (uint16_t) sc;
                    dp[1] = (uint16_t) sc;
                    continue;
                }
                sc = (sc | (sc << 16)) & 0x07E0F81Fu;
                d0 = ((uint32_t) dp[0] | ((uint32_t) dp[0] << 16)) &
                     0x07E0F81Fu;
                d1 = ((uint32_t) dp[1] | ((uint32_t) dp[1] << 16)) &
                     0x07E0F81Fu;
                d0 = (d0 + (((sc - d0) * w) >> 5)) & 0x07E0F81Fu;
                d1 = (d1 + (((sc - d1) * w) >> 5)) & 0x07E0F81Fu;
                dp[0] = (uint16_t) (d0 | (d0 >> 16));
                dp[1] = (uint16_t) (d1 | (d1 >> 16));
            }
            tx += (int32_t) (ap - (alphaRow + tx));
            k = (int32_t) (dp - dst);
        }
        if (k < n) {
            uint32_t w = kt[alphaRow[tx]];

            if (w == 32) dst[k] = srcRow[tx];
            else if (w) dst[k] = swBlendFastK(srcRow[tx], dst[k], w);
        }
        return;
    }
    for (int32_t k = 0; k < n; k++, u += uStep) {
        int32_t tx = u >> 16;
        uint32_t w = kt[alphaRow[tx]];

        if (w == 0) continue;
        if (w == 32) dst[k] = srcRow[tx];
        else dst[k] = swBlendFastK(srcRow[tx], dst[k], w);
    }
}

static __attribute__((noinline)) void swBlendRowAlpha(
    uint16_t* dst, uint8_t* dstA, const uint16_t* srcRow,
    const uint8_t* alphaRow, int32_t u, int32_t uStep, int32_t n,
    int32_t texW, bool clamp, uint32_t drawA) {
    if (!dstA && !clamp) {
        swBlendRowAlphaInside(dst, srcRow, alphaRow, u, uStep, n, drawA);
        return;
    }
    swBlendRowAlphaImpl(dst, dstA, srcRow, alphaRow, u, uStep, n, texW, clamp,
                        drawA);
}

/* n texels to n pixels, alpha per texel: a stretch of solid texels is one
 * copy, and only the soft ones blend. */
static __attribute__((noinline)) void swCopyAlphaRow(
    uint16_t* dst, uint8_t* dstA, const uint16_t* src, const uint8_t* alpha,
    int32_t n) {
    int32_t k = 0;

    while (k < n) {
        uint32_t a = alpha[k];

        if (a == 255) {
            int32_t e = k + 1;

            /* The run's end, a word of four texels at a time. */
            while (e < n && ((uintptr_t) (alpha + e) & 3) && alpha[e] == 255)
                e++;
            if (!((uintptr_t) (alpha + e) & 3))
                while (e + 4 <= n &&
                       *(const SWWord*) (const void*) (alpha + e) ==
                           0xffffffffu)
                    e += 4;
            while (e < n && alpha[e] == 255) e++;
            if (e - k >= 16) {
                memcpy(dst + k, src + k, (size_t) (e - k) * sizeof(uint16_t));
                if (dstA) memset(dstA + k, 255, (size_t) (e - k));
            } else {
                for (int32_t j = k; j < e; j++) dst[j] = src[j];
                if (dstA)
                    for (int32_t j = k; j < e; j++) dstA[j] = 255;
            }
            k = e;
            continue;
        }
        if (a == 0) {
            /* Clear texels draw nothing: skip them a word at a time. */
            k++;
            while (k < n && ((uintptr_t) (alpha + k) & 3) && alpha[k] == 0)
                k++;
            if (!((uintptr_t) (alpha + k) & 3))
                while (k + 4 <= n &&
                       *(const SWWord*) (const void*) (alpha + k) == 0)
                    k += 4;
            continue;
        }
        dst[k] = swBlendFast(src[k], dst[k], a);
        if (dstA) {
            uint32_t oa = a + swDiv255(dstA[k] * (255u - a));
            dstA[k] = (uint8_t) (oa > 255 ? 255 : oa);
        }
        k++;
    }
}

/* The runs of shown texels in each row of a masked sprite's texel rect: a
 * 1:1 copy of it is then a memcpy a run. A rect's runs are found the second
 * time it is drawn, for up to SW_RUN_MEMO rects, and given back first when
 * the heap runs short. */
#define SW_RUN_MEMO 64
typedef struct {
    const SWTexture* tex;
    uint32_t gen;
    int32_t x0, y0, x1, y1;     /* inclusive */
    bool tried;
    /* y1 - y0 + 2 run indices, then the runs, start and end x - x0. */
    uint32_t* rows;
} SWRunMemo;
static SWRunMemo s_runMemo[SW_RUN_MEMO];

/* The memo is forgotten, not freed, when the heap it lives in is new. */
static void swRunMemoReset(bool release) {
    for (int32_t i = 0; release && i < SW_RUN_MEMO; i++)
        free(s_runMemo[i].rows);
    memset(s_runMemo, 0, sizeof s_runMemo);
}

static bool swRunMemoRelease(void) {
    for (int32_t i = 0; i < SW_RUN_MEMO; i++) {
        if (s_runMemo[i].rows) {
            swRunMemoReset(true);
            return true;
        }
    }
    return false;
}

static const uint32_t* swRunMemoGet(const SWTexture* tex, int32_t x0,
                                    int32_t y0, int32_t x1, int32_t y1) {
    static uint32_t next;
    uint32_t hash = (uint32_t) (uintptr_t) tex * 31u ^ (uint32_t) x0 * 7u ^
                    (uint32_t) y0 * 13u ^ (uint32_t) x1 * 17u ^
                    (uint32_t) y1 * 19u;
    /* Four slots a rect may use, so a frame's rects rarely push out one
     * another; a new rect takes them in turn. */
    SWRunMemo* set = &s_runMemo[((hash ^ hash >> 7 ^ hash >> 14) &
                                 (SW_RUN_MEMO / 4 - 1)) * 4];
    SWRunMemo* m = NULL;
    const int32_t texW = tex->w;
    const uint8_t* mask = tex->mask;
    uint32_t n = 0;
    uint16_t* runs;

    for (int32_t i = 0; i < 4; i++) {
        SWRunMemo* e = &set[i];

        if (e->tex == tex && e->gen == tex->gen && e->x0 == x0 &&
            e->y0 == y0 && e->x1 == x1 && e->y1 == y1) {
            m = e;
            break;
        }
    }
    if (m == NULL) {
        m = &set[next++ & 3];
        free(m->rows);
        m->rows = NULL;
        m->tex = tex;
        m->gen = tex->gen;
        m->x0 = x0;
        m->y0 = y0;
        m->x1 = x1;
        m->y1 = y1;
        m->tried = false;
        return NULL;
    }
    if (m->rows || m->tried) return m->rows;
    m->tried = true;
    for (int32_t y = y0; y <= y1; y++) {
        bool in = false;

        for (int32_t x = x0; x <= x1; x++) {
            int32_t idx = y * texW + x;
            bool on = (mask[idx >> 3] >> (idx & 7)) & 1;

            if (on && !in) n++;
            in = on;
        }
    }
    m->rows = (uint32_t*) swCacheMalloc((size_t) (y1 - y0 + 2) *
                                        sizeof(uint32_t) +
                                        (size_t) n * 2 * sizeof(uint16_t));
    if (!m->rows) {
        ut_heap_clear_oom();
        return NULL;
    }
    runs = (uint16_t*) (m->rows + (y1 - y0 + 2));
    n = 0;
    for (int32_t y = y0; y <= y1; y++) {
        int32_t x = x0;

        m->rows[y - y0] = n;
        while (x <= x1) {
            int32_t idx = y * texW + x;

            if (!((mask[idx >> 3] >> (idx & 7)) & 1)) {
                x++;
                continue;
            }
            runs[2 * n] = (uint16_t) (x - x0);
            do {
                x++;
                idx++;
            } while (x <= x1 && ((mask[idx >> 3] >> (idx & 7)) & 1));
            runs[2 * n + 1] = (uint16_t) (x - x0);
            n++;
        }
    }
    m->rows[y1 - y0 + 1] = n;
    return m->rows;
}

static void swDrawTextureQuadAxisWhite(SWTarget* t, const SWTexture* tex,
                                       int32_t ix0, int32_t ix1, int32_t iy0, int32_t iy1,
                                       int32_t uStart, int32_t uStep, int32_t v, int32_t vStep,
                                       uint8_t drawA) {
    const int32_t texW = tex->w;
    const int32_t texH = tex->h;
    const int32_t dstW = t->w;
    uint16_t* dstRgb = t->rgb;
    uint8_t* dstAlpha = t->alpha;
    const uint16_t* srcRgb = tex->rgb;

    if (s_srcRect.valid && (tex->alpha || tex->mask) &&
        (uStep >= 98304 || uStep <= -98304 ||
         vStep >= 98304 || vStep <= -98304) &&
        (ix1 - ix0) * (iy1 - iy0) <= SW_COVER_MAX_AREA && swCoverage()) {
        swDrawCoverage(t, tex, ix0, ix1, iy0, iy1, uStart, uStep, v, vStep,
                       drawA);
        return;
    }

    /* One texel stretched over the whole rect, as a room-change fade is:
     * every pixel blends the same source, so each channel's result depends
     * only on the destination and comes from a table built once. The
     * arithmetic is the loops' below. */
    if (ix1 > ix0 && iy1 > iy0) {
        int32_t tx0 = uStart >> 16;
        int32_t tx1 = (uStart + (ix1 - ix0 - 1) * uStep) >> 16;
        int32_t ty0 = v >> 16;
        int32_t ty1 = (v + (iy1 - iy0 - 1) * vStep) >> 16;

        if (tx0 < 0) tx0 = 0; else if (tx0 >= texW) tx0 = texW - 1;
        if (tx1 < 0) tx1 = 0; else if (tx1 >= texW) tx1 = texW - 1;
        if (ty0 < 0) ty0 = 0; else if (ty0 >= texH) ty0 = texH - 1;
        if (ty1 < 0) ty1 = 0; else if (ty1 >= texH) ty1 = texH - 1;
        {
            int32_t loX = tx0 < tx1 ? tx0 : tx1;
            int32_t hiX = tx0 < tx1 ? tx1 : tx0;
            int32_t loY = ty0 < ty1 ? ty0 : ty1;
            int32_t hiY = ty0 < ty1 ? ty1 : ty0;
            int32_t area = (ix1 - ix0) * (iy1 - iy0);

            /* A small source whose texels all carry the same colour and
             * coverage, as spr_pixwht's dust or a 4x4 fade does: every
             * sample blends the same colour, so the destination-only fill
             * and tables below apply exactly as they do for one texel. */
            if ((hiX - loX + 1) * (hiY - loY + 1) <= 64) {
                int32_t srcIdx = loY * texW + loX;
                uint16_t s = srcRgb[srcIdx];
                uint32_t ta = tex->alpha ? tex->alpha[srcIdx] : 255;
                bool uniform = true;

                for (int32_t ty = loY; uniform && hiY >= ty; ty++) {
                    for (int32_t tx = loX; hiX >= tx; tx++) {
                        int32_t idx = ty * texW + tx;

                        if (srcRgb[idx] != s ||
                            (tex->alpha && tex->alpha[idx] != ta)) {
                            uniform = false;
                            break;
                        }
                        if (tex->mask &&
                            !(tex->mask[idx >> 3] & (1u << (idx & 7)))) {
                            uniform = false;
                            break;
                        }
                    }
                }

                if (uniform && (drawA == 255 || area >= 256)) {
                    uint32_t a = tex->alpha
                                     ? (drawA == 255 ? ta
                                                     : swDiv255(ta * drawA))
                                     : drawA;

                    if (a == 0) return;
                    if (a == 255) {
                        for (int32_t y = iy0; y < iy1; y++) {
                            swFillRGB565Row(dstRgb + y * dstW + ix0,
                                            (size_t) (ix1 - ix0), s);
                            if (dstAlpha)
                                memset(dstAlpha + y * dstW + ix0, 255,
                                       (size_t) (ix1 - ix0));
                        }
                        return;
                    }
                    {
                        static SWBlendTables cache[4];
                        static int next;
                        uint32_t invA = 255u - a;
                        bool wantAlpha = dstAlpha != NULL;
                        SWBlendTables* bt = NULL;

                        for (int32_t i = 0; i < 4; i++) {
                            if (cache[i].valid && cache[i].s == s &&
                                cache[i].a == a &&
                                cache[i].withAlpha == wantAlpha) {
                                bt = &cache[i];
                                break;
                            }
                        }
                        if (bt == NULL) {
                            bt = &cache[next++ & 3];
                            bt->valid = true;
                            bt->s = s;
                            bt->a = (uint8_t) a;
                            bt->withAlpha = wantAlpha;
                            for (int32_t d = 0; d < 32; d++) {
                                bt->lr[d] = (uint16_t) (swDiv255(((s >> 11) & 31) * a +
                                                                 (uint32_t) d * invA) << 11);
                                bt->lb[d] = (uint16_t) swDiv255((s & 31) * a +
                                                                (uint32_t) d * invA);
                            }
                            for (int32_t d = 0; d < 64; d++)
                                bt->lg[d] = (uint16_t) (swDiv255(((s >> 5) & 63) * a +
                                                                 (uint32_t) d * invA) << 5);
                            if (wantAlpha) {
                                for (int32_t d = 0; d < 256; d++) {
                                    int32_t oa = (int32_t) a +
                                                 (int32_t) swDiv255((uint32_t) d * invA);
                                    bt->la[d] = (uint8_t) (oa > 255 ? 255 : oa);
                                }
                            }
                        }
                        /* A large one on a target without alpha: the
                         * blended fill's two-table loop. */
                        if (!dstAlpha && area >= 4096) {
                            static SWFillLut lut;

                            swApplyFillLut(t, ix0, iy0, ix1, iy1, &lut, bt);
                            return;
                        }
                        for (int32_t y = iy0; y < iy1; y++) {
                            uint16_t* dst = dstRgb + y * dstW + ix0;
                            uint16_t* end = dst + (ix1 - ix0);

                            for (; dst < end; dst++) {
                                uint16_t d = *dst;
                                *dst = bt->lr[(d >> 11) & 31] |
                                       bt->lg[(d >> 5) & 63] |
                                       bt->lb[d & 31];
                            }
                            if (dstAlpha) {
                                uint8_t* da = dstAlpha + y * dstW + ix0;
                                uint8_t* daEnd = da + (ix1 - ix0);

                                for (; da < daEnd; da++) *da = bt->la[*da];
                            }
                        }
                        return;
                    }
                }
            }
        }
    }

    if (tex->alpha) {
        const uint8_t* srcAlpha = tex->alpha;
        /* u is linear along a row, so when its first and last samples lie
         * inside the texture every sample does and the clamp can go. */
        int32_t uLast = uStart + (ix1 - ix0 - 1) * uStep;
        bool uInside = (uStart >> 16) >= 0 && (uStart >> 16) < texW &&
                       (uLast >> 16) >= 0 && (uLast >> 16) < texW;

        /* The loops below with each row's clear texels skipped by its runs:
         * a step that is a power of two finds a run's first and last
         * sample with shifts. */
        if (uInside && drawA == 255 && uStep >= 4096 &&
            (uStep & (uStep - 1)) == 0 &&
            (tex->spans != NULL ||
             (ix1 - ix0) * (iy1 - iy0) >= SW_SPAN_MIN_AREA ||
             texW * texH <= 65536) &&
            swTextureSpans((SWTexture*) tex)) {
            int32_t sh = 31 - __builtin_clz((uint32_t) uStep);
            int32_t w = ix1 - ix0;

            for (int32_t y = iy0; y < iy1; y++, v += vStep) {
                int32_t ty = v >> 16;
                if (ty < 0) ty = 0; else if (ty >= texH) ty = texH - 1;
                const uint16_t* srcRow = srcRgb + (size_t) ty * (size_t) texW;
                const uint8_t* alphaRow = srcAlpha + (size_t) ty * (size_t) texW;
                uint16_t* dstRow = dstRgb + y * dstW + ix0;
                uint8_t* dstARow = dstAlpha ? dstAlpha + y * dstW + ix0 : NULL;
                const uint16_t* sp = tex->spans + 2 * tex->spanRow[ty];
                const uint16_t* se = tex->spans + 2 * tex->spanRow[ty + 1];

                for (; sp < se; sp += 2) {
                    /* The first sample at or past each end of the run. */
                    int32_t k0 = ((int32_t) sp[0] << 16) - uStart;
                    int32_t k1 = ((int32_t) sp[1] << 16) - uStart;

                    k0 = k0 <= 0 ? 0 : (k0 + uStep - 1) >> sh;
                    if (k0 >= w) break;
                    k1 = k1 <= 0 ? 0 : (k1 + uStep - 1) >> sh;
                    if (k1 > w) k1 = w;
                    /* A texel a pixel: a stretch of solid texels is one
                     * copy, and only the soft ones blend. */
                    if (uStep == 65536) {
                        int32_t base = (uStart >> 16) + k0;

                        swCopyAlphaRow(dstRow + k0, dstARow ? dstARow + k0 : NULL,
                                       srcRow + base, alphaRow + base, k1 - k0);
                        continue;
                    }
                    for (int32_t k = k0, u = uStart + k0 * uStep; k < k1;
                         k++, u += uStep) {
                        int32_t tx = u >> 16;
                        uint32_t a = alphaRow[tx];
                        uint16_t s = srcRow[tx];
                        uint16_t* dst = dstRow + k;

                        if (a == 255) {
                            *dst = s;
                            if (dstARow) dstARow[k] = 255;
                            continue;
                        }
                        uint16_t d = *dst;
                        uint32_t invA = 255u - a;
                        *dst = swBlendFast(s, d, a);
                        if (dstARow) {
                            int32_t oa = (int32_t) a + (int32_t) swDiv255((uint32_t) (dstARow[k] * invA));
                            dstARow[k] = (uint8_t) (oa > 255 ? 255 : oa);
                        }
                    }
                }
            }
            return;
        }

        /* A texel a pixel over a wide row: runs of clear and solid texels go
         * a word at a time. */
        if (uInside && drawA == 255 && uStep == 65536 && ix1 - ix0 >= 64) {
            for (int32_t y = iy0; y < iy1; y++, v += vStep) {
                int32_t ty = v >> 16;
                if (ty < 0) ty = 0; else if (ty >= texH) ty = texH - 1;
                size_t row = (size_t) ty * (size_t) texW + (size_t) (uStart >> 16);
                int32_t dstIdx = y * dstW + ix0;

                swCopyAlphaRow(dstRgb + dstIdx,
                               dstAlpha ? dstAlpha + dstIdx : NULL,
                               srcRgb + row, srcAlpha + row, ix1 - ix0);
            }
            return;
        }
        if (uInside && drawA == 255 && !dstAlpha) {
            for (int32_t y = iy0; y < iy1; y++) {
                int32_t ty = v >> 16;
                if (ty < 0) ty = 0; else if (ty >= texH) ty = texH - 1;
                const uint16_t* srcRow = srcRgb + (size_t) ty * (size_t) texW;
                const uint8_t* alphaRow = srcAlpha + (size_t) ty * (size_t) texW;
                uint16_t* dst = dstRgb + y * dstW + ix0;
                int32_t u = uStart;
                for (int32_t x = ix0; x < ix1; x++, dst++, u += uStep) {
                    int32_t tx = u >> 16;
                    uint32_t a = alphaRow[tx];
                    if (a == 0) continue;
                    uint16_t s = srcRow[tx];
                    if (a == 255) {
                        *dst = s;
                        continue;
                    }
                    uint16_t d = *dst;
                    uint32_t invA = 255u - a;
                    *dst = swBlendFast(s, d, a);
                }
                v += vStep;
            }
            return;
        }
        /* The same with the target's alpha kept, as the application
         * surface has one; the general loop below writes the same values. */
        if (uInside && drawA == 255) {
            for (int32_t y = iy0; y < iy1; y++) {
                int32_t ty = v >> 16;
                if (ty < 0) ty = 0; else if (ty >= texH) ty = texH - 1;
                const uint16_t* srcRow = srcRgb + (size_t) ty * (size_t) texW;
                const uint8_t* alphaRow = srcAlpha + (size_t) ty * (size_t) texW;
                uint16_t* dst = dstRgb + y * dstW + ix0;
                uint8_t* dstA = dstAlpha + y * dstW + ix0;
                int32_t u = uStart;
                for (int32_t x = ix0; x < ix1; x++, dst++, dstA++, u += uStep) {
                    int32_t tx = u >> 16;
                    uint32_t a = alphaRow[tx];
                    if (a == 0) continue;
                    uint16_t s = srcRow[tx];
                    if (a == 255) {
                        *dst = s;
                        *dstA = 255;
                        continue;
                    }
                    uint16_t d = *dst;
                    uint32_t invA = 255u - a;
                    *dst = swBlendFast(s, d, a);
                    int32_t oa = (int32_t) a + (int32_t) swDiv255((uint32_t) (*dstA * invA));
                    *dstA = (uint8_t) (oa > 255 ? 255 : oa);
                }
                v += vStep;
            }
            return;
        }
        for (int32_t y = iy0; y < iy1; y++, v += vStep) {
            int32_t ty = v >> 16;
            if (ty < 0) ty = 0; else if (ty >= texH) ty = texH - 1;
            int32_t dstIdx = y * dstW + ix0;

            swBlendRowAlpha(dstRgb + dstIdx, dstAlpha ? dstAlpha + dstIdx : NULL,
                            srcRgb + (size_t) ty * (size_t) texW,
                            srcAlpha + (size_t) ty * (size_t) texW, uStart,
                            uStep, ix1 - ix0, texW, !uInside, drawA);
        }
        return;
    }

    const uint8_t* mask = tex->mask;
    if (drawA == 255) {
        /* A 1:1 copy of an opaque page samples every texel once, so a
         * destination row is a run of the texture. The room backgrounds,
         * which are a full screen and so most of a house room's frame, come
         * through here: the sampling loop costs about 22 cycles a pixel on
         * the player, a row copy about four. */
        int32_t w = ix1 - ix0;
        int32_t u0 = uStart >> 16;
        int32_t v0 = v >> 16;

        if (uStep == 65536 && vStep == 65536 && w > 0 && iy1 > iy0 &&
            u0 >= 0 && v0 >= 0 && u0 + w <= texW &&
            v0 + (iy1 - iy0) <= texH) {
            s_copy_pixels += (uint32_t) w * (uint32_t) (iy1 - iy0);
            if (mask == NULL) {
                if (u0 == 0 && ix0 == 0 && w == texW && w == dstW) {
                    size_t bytes = (size_t) w * (size_t) (iy1 - iy0)
                                   * sizeof(uint16_t);

                    memcpy(dstRgb + (size_t) iy0 * dstW,
                           srcRgb + (size_t) v0 * texW, bytes);
                    if (dstAlpha)
                        memset(dstAlpha + (size_t) iy0 * dstW, 255,
                               bytes >> 1);
                    return;
                }
                for (int32_t y = iy0; y < iy1; y++) {
                    memcpy(dstRgb + (size_t) y * dstW + ix0,
                           srcRgb + (size_t) (v0 + (y - iy0)) * texW + u0,
                           (size_t) w * sizeof(uint16_t));
                    if (dstAlpha)
                        memset(dstAlpha + (size_t) y * dstW + ix0, 255,
                               (size_t) w);
                }
                return;
            }

            /* A row of a small sprite, as a bullet is, takes its mask bits
             * in one word and copies each run of shown texels. */
            if (w <= 24) {
                for (int32_t y = iy0; y < iy1; y++) {
                    int32_t srcBase = (v0 + (y - iy0)) * texW + u0;
                    const uint8_t* mp = mask + (srcBase >> 3);
                    const uint16_t* src = srcRgb + srcBase;
                    uint16_t* dst = dstRgb + (size_t) y * dstW + ix0;
                    uint8_t* dstA = NULL;
                    int32_t bit = srcBase & 7;
                    int32_t nbytes = (bit + w + 7) >> 3;
                    uint32_t m = mp[0];

                    if (dstAlpha) dstA = dstAlpha + (size_t) y * dstW + ix0;
                    /* Only the bytes the row reaches: the last row of the
                     * page ends the mask. */
                    if (nbytes > 1) m |= (uint32_t) mp[1] << 8;
                    if (nbytes > 2) m |= (uint32_t) mp[2] << 16;
                    if (nbytes > 3) m |= (uint32_t) mp[3] << 24;
                    m = (m >> bit) & ((1u << w) - 1u);
                    while (m) {
                        int32_t skip = __builtin_ctz(m);
                        int32_t run;

                        m >>= skip;
                        dst += skip;
                        src += skip;
                        if (dstA) dstA += skip;
                        /* w <= 24 leaves the top bit clear, so ~m has a
                         * set bit. */
                        run = __builtin_ctz(~m);
                        m >>= run;
                        if (dstA) {
                            memset(dstA, 255, (size_t) run);
                            dstA += run;
                        }
                        for (const uint16_t* end = src + run; src < end;)
                            *dst++ = *src++;
                    }
                }
                return;
            }

            /* A sprite drawn whole and again: its rows' runs, remembered. */
            if (s_srcRect.valid && s_srcRect.x0 >= 0 && s_srcRect.y0 >= 0 &&
                s_srcRect.x1 < texW && s_srcRect.y1 < texH &&
                u0 >= s_srcRect.x0 && u0 + w - 1 <= s_srcRect.x1 &&
                v0 >= s_srcRect.y0 && v0 + (iy1 - iy0) - 1 <= s_srcRect.y1) {
                const int32_t sx0 = s_srcRect.x0, sy0 = s_srcRect.y0;
                const uint32_t* rows = swRunMemoGet(tex, sx0, sy0,
                                                    s_srcRect.x1,
                                                    s_srcRect.y1);

                if (rows) {
                    const uint16_t* runs = (const uint16_t*)
                        (rows + (s_srcRect.y1 - sy0 + 2));

                    for (int32_t y = iy0; y < iy1; y++) {
                        int32_t ty = v0 + (y - iy0);
                        const uint16_t* src = srcRgb + (size_t) ty * texW;
                        uint16_t* dst = dstRgb + (size_t) y * dstW + ix0 - u0;
                        uint8_t* dstA = dstAlpha
                            ? dstAlpha + (size_t) y * dstW + ix0 - u0 : NULL;

                        for (uint32_t k = rows[ty - sy0]; k < rows[ty - sy0 + 1];
                             k++) {
                            int32_t a = sx0 + runs[2 * k];
                            int32_t b = sx0 + runs[2 * k + 1];

                            if (a < u0) a = u0;
                            if (b > u0 + w) b = u0 + w;
                            if (a >= b) continue;
                            if (b - a >= 8)
                                memcpy(dst + a, src + a,
                                       (size_t) (b - a) * sizeof(uint16_t));
                            else
                                for (int32_t j = a; j < b; j++) dst[j] = src[j];
                            if (dstA) memset(dstA + a, 255, (size_t) (b - a));
                        }
                    }
                    return;
                }
            }

            /* A wider row is read 24 mask bits at a time: an empty window
             * is skipped, runs of set bits are copied, and consecutive full
             * windows are copied as one run. */
            for (int32_t y = iy0; y < iy1; y++) {
                int32_t srcBase = (v0 + (y - iy0)) * texW + u0;
                const uint16_t* src = srcRgb + srcBase;
                uint16_t* dst = dstRgb + (size_t) y * dstW + ix0;
                uint8_t* dstA = dstAlpha ? dstAlpha + (size_t) y * dstW + ix0
                                         : NULL;
                int32_t run = -1;
                int32_t n;

                for (int32_t i = 0; i < w; i += n) {
                    int32_t idx = srcBase + i;
                    int32_t sh = idx & 7;
                    const uint8_t* mp = mask + (idx >> 3);
                    int32_t bytes;
                    uint32_t bits, full;

                    n = w - i < 24 ? w - i : 24;
                    bytes = (sh + n + 7) >> 3;
                    bits = mp[0];
                    if (bytes > 1) bits |= (uint32_t) mp[1] << 8;
                    if (bytes > 2) bits |= (uint32_t) mp[2] << 16;
                    if (bytes > 3) bits |= (uint32_t) mp[3] << 24;
                    full = (1u << n) - 1u;
                    bits = (bits >> sh) & full;
                    if (bits == full) {
                        if (run < 0) run = i;
                        continue;
                    }
                    if (run >= 0) {
                        memcpy(dst + run, src + run,
                               (size_t) (i - run) * sizeof(uint16_t));
                        if (dstA) memset(dstA + run, 255, (size_t) (i - run));
                        run = -1;
                    }
                    while (bits != 0) {
                        int32_t k = __builtin_ctz(bits);
                        int32_t len = __builtin_ctz(~(bits >> k));
                        uint16_t* d = dst + i + k;
                        const uint16_t* sp = src + i + k;

                        if (len >= 8)
                            memcpy(d, sp, (size_t) len * sizeof(uint16_t));
                        else
                            for (int32_t j = 0; j < len; j++) d[j] = sp[j];
                        if (dstA) memset(dstA + i + k, 255, (size_t) len);
                        bits &= ~(((1u << len) - 1u) << k);
                    }
                }
                if (run >= 0) {
                    memcpy(dst + run, src + run,
                           (size_t) (w - run) * sizeof(uint16_t));
                    if (dstA) memset(dstA + run, 255, (size_t) (w - run));
                }
            }
            return;
        }
        /* The same mirrored, as a sprite flipped by a negative xscale is:
         * the texel index steps down a pixel at a time. */
        if (uStep == -65536 && vStep == 65536 && mask && w > 0 &&
            iy1 > iy0 && u0 < texW && u0 - (w - 1) >= 0 && v0 >= 0 &&
            v0 + (iy1 - iy0) <= texH) {
            /* A sprite drawn whole and again: its remembered runs, each
             * copied backwards. Pixel k shows texel u0 - k. */
            if (s_srcRect.valid && s_srcRect.x0 >= 0 && s_srcRect.y0 >= 0 &&
                s_srcRect.x1 < texW && s_srcRect.y1 < texH &&
                u0 - (w - 1) >= s_srcRect.x0 && u0 <= s_srcRect.x1 &&
                v0 >= s_srcRect.y0 && v0 + (iy1 - iy0) - 1 <= s_srcRect.y1) {
                const int32_t sx0 = s_srcRect.x0, sy0 = s_srcRect.y0;
                const uint32_t* rows = swRunMemoGet(tex, sx0, sy0,
                                                    s_srcRect.x1,
                                                    s_srcRect.y1);

                if (rows) {
                    const uint16_t* runs = (const uint16_t*)
                        (rows + (s_srcRect.y1 - sy0 + 2));

                    for (int32_t y = iy0; y < iy1; y++) {
                        int32_t ty = v0 + (y - iy0);
                        const uint16_t* src = srcRgb + (size_t) ty * texW;
                        uint16_t* dst = dstRgb + (size_t) y * dstW + ix0;
                        uint8_t* dstA = dstAlpha
                            ? dstAlpha + (size_t) y * dstW + ix0 : NULL;

                        for (uint32_t k = rows[ty - sy0]; k < rows[ty - sy0 + 1];
                             k++) {
                            int32_t a = sx0 + runs[2 * k];
                            int32_t b = sx0 + runs[2 * k + 1];
                            const uint16_t* sp;
                            uint16_t* d;
                            uint16_t* e;

                            if (a < u0 - (w - 1)) a = u0 - (w - 1);
                            if (b > u0 + 1) b = u0 + 1;
                            if (a >= b) continue;
                            sp = src + b - 1;
                            d = dst + (u0 - (b - 1));
                            for (e = d + (b - a); d < e;) *d++ = *sp--;
                            if (dstA) memset(dstA + (u0 - (b - 1)), 255,
                                             (size_t) (b - a));
                        }
                    }
                    return;
                }
            }
            for (int32_t y = iy0; y < iy1; y++) {
                int32_t idx = (v0 + (y - iy0)) * texW + u0;
                uint16_t* dst = dstRgb + (size_t) y * dstW + ix0;
                uint8_t* dstA = dstAlpha ? dstAlpha + (size_t) y * dstW + ix0
                                         : NULL;

                /* A mask byte at a time, its bits from idx's down: a clear
                 * byte is skipped whole. */
                for (int32_t k = 0; k < w;) {
                    uint32_t m = mask[idx >> 3];
                    int32_t n = (idx & 7) + 1;

                    if (n > w - k) n = w - k;
                    if (m == 0) {
                        k += n;
                        idx -= n;
                        continue;
                    }
                    for (; n > 0; n--, k++, idx--) {
                        if (!((m >> (idx & 7)) & 1)) continue;
                        dst[k] = srcRgb[idx];
                        if (dstA) dstA[k] = 255;
                    }
                }
            }
            return;
        }
        for (int32_t y = iy0; y < iy1; y++) {
            int32_t ty = v >> 16;
            if (ty < 0) ty = 0; else if (ty >= texH) ty = texH - 1;
            const uint16_t* srcRow = srcRgb + (size_t) ty * (size_t) texW;
            int32_t srcBase = ty * texW;
            int32_t u = uStart;
            int32_t dstIdx = y * dstW + ix0;
            for (int32_t x = ix0; x < ix1; x++) {
                int32_t tx = u >> 16;
                if (tx < 0) tx = 0; else if (tx >= texW) tx = texW - 1;
                int32_t srcIdx = srcBase + tx;
                if (!mask || (mask[srcIdx >> 3] & (1u << (srcIdx & 7)))) {
                    dstRgb[dstIdx] = srcRow[tx];
                    if (dstAlpha) dstAlpha[dstIdx] = 255;
                }
                u += uStep;
                dstIdx++;
            }
            v += vStep;
        }
        return;
    }

    uint32_t a = drawA;
    uint32_t invA = 255u - a;
    if ((ix1 - ix0) * (iy1 - iy0) >= SW_CONST_BLEND_MIN_AREA) {
        const SWConstBlend* b = swConstBlend(a);
        int32_t uLast = uStart + (ix1 - ix0 - 1) * uStep;
        uint16_t solidRgb;
        bool solid = false;
        uint32_t sk = 0;
        bool uInside = (uStart >> 16) >= 0 && (uStart >> 16) < texW &&
                       (uLast >> 16) >= 0 && (uLast >> 16) < texW;

        for (int32_t y = iy0; y < iy1; y++, v += vStep) {
            int32_t ty = v >> 16;
            if (ty < 0) ty = 0; else if (ty >= texH) ty = texH - 1;
            const uint16_t* srcRow = srcRgb + (size_t) ty * (size_t) texW;
            int32_t srcBase = ty * texW;
            int32_t u = uStart;
            uint16_t* dst = dstRgb + (size_t) y * dstW + ix0;
            uint8_t* dstA = dstAlpha ? dstAlpha + (size_t) y * dstW + ix0
                                     : NULL;

            if (uInside && uStep == 65536) {
                if (y == iy0 && mask && !dstAlpha &&
                    swTextureSolid((SWTexture*) tex, &solidRgb)) {
                    uint32_t s32 = ((uint32_t) solidRgb |
                                    ((uint32_t) solidRgb << 16)) &
                                   0x07E0F81Fu;

                    sk = s32 * ((a + 4u) >> 3);
                    solid = true;
                }
                swConstBlendRow(dst, dstA, srcRow + (uStart >> 16), mask,
                                (uint32_t) (srcBase + (uStart >> 16)),
                                ix1 - ix0, b, solid, sk);
                continue;
            }
            for (int32_t k = 0; k < ix1 - ix0; k++, u += uStep) {
                int32_t tx = u >> 16;
                if (!uInside) {
                    if (tx < 0) tx = 0; else if (tx >= texW) tx = texW - 1;
                }
                if (mask) {
                    int32_t srcIdx = srcBase + tx;
                    if (!(mask[srcIdx >> 3] & (1u << (srcIdx & 7))))
                        continue;
                }
                dst[k] = swConstBlendPixel(b, srcRow[tx], dst[k]);
                if (dstA) dstA[k] = b->la[dstA[k]];
            }
        }
        return;
    }
    for (int32_t y = iy0; y < iy1; y++) {
        int32_t ty = v >> 16;
        if (ty < 0) ty = 0; else if (ty >= texH) ty = texH - 1;
        const uint16_t* srcRow = srcRgb + (size_t) ty * (size_t) texW;
        int32_t srcBase = ty * texW;
        int32_t u = uStart;
        int32_t dstIdx = y * dstW + ix0;
        for (int32_t x = ix0; x < ix1; x++) {
            int32_t tx = u >> 16;
            if (tx < 0) tx = 0; else if (tx >= texW) tx = texW - 1;
            int32_t srcIdx = srcBase + tx;
            if (!mask || (mask[srcIdx >> 3] & (1u << (srcIdx & 7)))) {
                uint16_t s = srcRow[tx];
                uint16_t d = dstRgb[dstIdx];
                dstRgb[dstIdx] = swBlendFast(s, d, a);
                if (dstAlpha) {
                    int32_t da = dstAlpha[dstIdx];
                    int32_t oa = (int32_t) a + (int32_t) swDiv255((uint32_t) (da * invA));
                    if (oa > 255) oa = 255;
                    dstAlpha[dstIdx] = (uint8_t) oa;
                }
            }
            u += uStep;
            dstIdx++;
        }
        v += vStep;
    }
}

/* A masked texture of few colours, as Asriel's wings are, a byte a texel:
 * 0 where the mask hides it, 1 + its place in pal for the first
 * SW_PAL_MAX colours met, SW_PAL_OTHER for any other. One texture at a
 * time, taken on its second wide draw in a row so two textures drawn in
 * turn do not rebuild it each draw; a row is made the first time it is
 * drawn, and all are given back when the heap runs short. */
#define SW_PAL_MAX 15
#define SW_PAL_OTHER 255
static struct {
    const SWTexture* tex;
    uint32_t gen;
    const SWTexture* seen;
    uint32_t seenGen;
    int32_t n, h;
    bool other;                 /* a texel has been SW_PAL_OTHER */
    uint16_t pal[SW_PAL_MAX];
    uint8_t** rows;
} s_pal;

/* Counts palette resets: a colour's index means another colour after one. */
static uint32_t s_palEpoch;

static void swPalReset(bool release) {
    for (int32_t i = 0; release && s_pal.rows && i < s_pal.h; i++)
        free(s_pal.rows[i]);
    if (release) free(s_pal.rows);
    memset(&s_pal, 0, sizeof s_pal);
    s_palEpoch++;
}

static bool swPalRelease(void) {
    if (!s_pal.rows) return false;
    swPalReset(true);
    return true;
}

/* Whether a wide draw of t may use palette rows: from its second in a
 * row on, while the heap has room. */
static bool swPalTake(const SWTexture* t) {
    bool again;

    if (s_pal.rows && s_pal.tex == t && s_pal.gen == t->gen) return true;
    again = s_pal.seen == t && s_pal.seenGen == t->gen;
    swPalReset(true);
    s_pal.seen = t;
    s_pal.seenGen = t->gen;
    if (!again) return false;
    s_pal.rows = (uint8_t**) swCacheMalloc((size_t) t->h * sizeof(uint8_t*));
    if (!s_pal.rows) return false;
    memset(s_pal.rows, 0, (size_t) t->h * sizeof(uint8_t*));
    s_pal.tex = t;
    s_pal.gen = t->gen;
    s_pal.h = t->h;
    return true;
}

/* Row ty of the taken texture t as palette bytes, or NULL when the heap has
 * no room for it. */
static const uint8_t* swPalRow(const SWTexture* t, int32_t ty) {
    if (!s_pal.rows[ty]) {
        uint8_t* row = (uint8_t*) swCacheMalloc((size_t) t->w);
        int32_t base = ty * t->w, last = 0;

        if (!row) return NULL;
        for (int32_t x = 0; x < t->w; x++) {
            int32_t idx = base + x;
            uint16_t c = t->rgb[idx];
            int32_t k;

            if (!((t->mask[idx >> 3] >> (idx & 7)) & 1)) {
                row[x] = 0;
                continue;
            }
            if (last < s_pal.n && s_pal.pal[last] == c) {
                row[x] = (uint8_t) (last + 1);
                continue;
            }
            for (k = 0; k < s_pal.n && s_pal.pal[k] != c; k++) {}
            if (k == s_pal.n && k < SW_PAL_MAX) s_pal.pal[s_pal.n++] = c;
            if (k < s_pal.n) {
                row[x] = (uint8_t) (k + 1);
                last = k;
            } else {
                row[x] = SW_PAL_OTHER;
                s_pal.other = true;
            }
        }
        s_pal.rows[ty] = row;
    }
    return s_pal.rows[ty];
}

/* swMaskTintRow from palette bytes: each colour's three channel rows of the
 * tables are one 128-byte block of blk, red, green then blue, so a shown
 * texel is a byte and three lookups. An SW_PAL_OTHER texel, which only a
 * texture of more colours than the palette has, goes through the tables as
 * swMaskTintRow does; other is false when there is none. */
static inline __attribute__((always_inline)) void swPalTintRowImpl(
    uint16_t* dst, int32_t n, const uint8_t* cls, const uint16_t* src,
    int32_t step, const uint8_t* blk, const uint8_t* tr, const uint8_t* tg,
    const uint8_t* tb, bool other) {
    uint16_t* const end = dst + n;

    for (; dst < end; dst++, cls += step, src += step) {
        uint32_t c = *cls, d, sv;
        const uint8_t* b;

        if (c == 0) continue;
        d = *dst;
        if (other && c == SW_PAL_OTHER) {
            sv = *src;
            *dst = (uint16_t) ((uint32_t) tr[(sv >> 11) << 5 | (d >> 11)] << 11 |
                               (uint32_t) tg[((sv >> 5) & 63) << 6 |
                                             ((d >> 5) & 63)] << 5 |
                               tb[(sv & 31) << 5 | (d & 31)]);
            continue;
        }
        b = blk + (c << 7);
        *dst = (uint16_t) ((uint32_t) b[d >> 11] << 11 |
                           (uint32_t) b[32 + ((d >> 5) & 63)] << 5 |
                           b[96 + (d & 31)]);
    }
}

/* One texel of palette colour c over target pixel d, as swPalTintRowImpl
 * draws it. */
static inline __attribute__((always_inline)) uint32_t swPalPx(
    const uint8_t* blk, uint32_t c, uint32_t d) {
    const uint8_t* b = blk + (c << 7);

    return (uint32_t) b[d >> 11] << 11 |
           (uint32_t) b[32 + ((d >> 5) & 63)] << 5 | b[96 + (d & 31)];
}

/* swPalTintRowImpl without SW_PAL_OTHER texels, two pixels a test: one
 * test passes over two clear texels. step is a constant in the wings'
 * copies. */
static inline __attribute__((always_inline)) void swPalTintRowPairs(
    uint16_t* dst, int32_t n, const uint8_t* cls, int32_t step,
    const uint8_t* blk) {
    uint16_t* const end = dst + n;

    for (; dst + 1 < end; dst += 2, cls += 2 * step) {
        uint32_t c0 = cls[0], c1 = cls[step];

        if ((c0 | c1) == 0) continue;
        if (c0 != 0) dst[0] = (uint16_t) swPalPx(blk, c0, dst[0]);
        if (c1 != 0) dst[1] = (uint16_t) swPalPx(blk, c1, dst[1]);
    }
    if (dst < end && *cls != 0)
        *dst = (uint16_t) swPalPx(blk, *cls, *dst);
}

static __attribute__((noinline)) void swPalTintRow(
    uint16_t* dst, int32_t n, const uint8_t* cls, int32_t step,
    const uint8_t* blk) {
    if (step == 2)
        swPalTintRowPairs(dst, n, cls, 2, blk);
    else if (step == -2)
        swPalTintRowPairs(dst, n, cls, -2, blk);
    else
        swPalTintRowImpl(dst, n, cls, NULL, step, blk, NULL, NULL, NULL,
                         false);
}

static __attribute__((noinline)) void swPalTintRowOther(
    uint16_t* dst, int32_t n, const uint8_t* cls, const uint16_t* src,
    int32_t step, const uint8_t* blk, const uint8_t* tr, const uint8_t* tg,
    const uint8_t* tb) {
    swPalTintRowImpl(dst, n, cls, src, step, blk, tr, tg, tb, true);
}

/* One row of a masked texture, tinted and see-through, step texels a
 * pixel from texel idx: each shown texel's channels and the target's index
 * a table per channel. Its own function, so it stays in registers. */
static __attribute__((noinline)) void swMaskTintRow(
    uint16_t* dst, int32_t n, const uint16_t* src, const uint8_t* mask,
    int32_t idx, int32_t step, const uint8_t* tr, const uint8_t* tg,
    const uint8_t* tb) {
    uint16_t* const end = dst + n;

    for (; dst < end; dst++, idx += step) {
        uint32_t s, d;

        if (!((mask[idx >> 3] >> (idx & 7)) & 1)) continue;
        s = src[idx];
        d = *dst;
        *dst = (uint16_t) ((uint32_t) tr[(s >> 11) << 5 | (d >> 11)] << 11 |
                           (uint32_t) tg[((s >> 5) & 63) << 6 |
                                         ((d >> 5) & 63)] << 5 |
                           tb[(s & 31) << 5 | (d & 31)]);
    }
}

/* Each channel's result from a texel's and the target's, a table per
 * channel for one tint and alpha: 6 KB, built only when a draw needs whole
 * tables (Asriel's wings use their palette's rows of them). */
typedef struct {
    bool valid, built;
    uint32_t a, gen;
    uint8_t tr[32], tg[64], tb[32];
    uint8_t r[32 * 32], g[64 * 64], b[32 * 32];
} SWTintTables;
static SWTintTables s_tintTables;

static void swTintTablesBuild(SWTintTables* k) {
    const uint32_t a = k->a, ia = 255u - a;

    if (k->built) return;
    for (uint32_t sv = 0; sv < 32; sv++)
        for (uint32_t dv = 0; dv < 32; dv++) {
            k->r[sv << 5 | dv] = (uint8_t) swDiv255(k->tr[sv] * a + dv * ia);
            k->b[sv << 5 | dv] = (uint8_t) swDiv255(k->tb[sv] * a + dv * ia);
        }
    for (uint32_t sv = 0; sv < 64; sv++)
        for (uint32_t dv = 0; dv < 64; dv++)
            k->g[sv << 6 | dv] = (uint8_t) swDiv255(k->tg[sv] * a + dv * ia);
    k->built = true;
}

/* Palette colour c's block for swPalTintRow is s_blk[c]: the rows of the
 * tint tables its channels pick, made as the palette meets each colour and
 * kept while the tint, alpha and palette are. */
static uint8_t s_blk[SW_PAL_MAX + 1][128];
static int32_t s_blkN;
static uint32_t s_blkGen, s_blkEpoch;

static void swPalBlocks(const SWTintTables* k) {
    const uint32_t a = k->a, ia = 255u - a;

    if (s_blkGen != k->gen || s_blkEpoch != s_palEpoch) {
        s_blkGen = k->gen;
        s_blkEpoch = s_palEpoch;
        s_blkN = 0;
    }
    for (; s_blkN < s_pal.n; s_blkN++) {
        uint32_t sv = s_pal.pal[s_blkN];
        uint8_t* b = s_blk[s_blkN + 1];
        uint32_t sr = k->tr[sv >> 11] * a;
        uint32_t sg = k->tg[(sv >> 5) & 63] * a;
        uint32_t sb = k->tb[sv & 31] * a;

        for (uint32_t dv = 0; dv < 32; dv++) {
            b[dv] = (uint8_t) swDiv255(sr + dv * ia);
            b[96 + dv] = (uint8_t) swDiv255(sb + dv * ia);
        }
        for (uint32_t dv = 0; dv < 64; dv++)
            b[32 + dv] = (uint8_t) swDiv255(sg + dv * ia);
    }
}

/* What a sprite draw was asked for, and the state it was asked under. */
typedef struct {
    const SWTexture* tex;
    uint32_t gen;
    int32_t du;
    uint32_t v0, v1, x[8], c[4];
    uint32_t alpha, multi, flags;
    int32_t clip[4], target;
    Matrix4f m;
} SWQuadSig;
static SWQuadSig s_quadSig;

/* Asriel's wings: three images of one tint and alpha drawn over the same
 * rect each side. A whole-wing draw is held here and the next ones over
 * the same pixels join it, so each pixel is read and written once for all
 * of them; anything else that uses the pixels draws them first
 * (swFlushFill, swEvictOldestExcept). */
#define SW_WING_LAYERS 3
static struct {
    bool pending;
    SWQuadSig sig;
    SWTarget* t;
    const SWTexture* tex;
    uint32_t gen, tintGen;
    int32_t ix0, ix1, iy0, iy1, v, vStep, uStep;
    int32_t n;
    int32_t u[SW_WING_LAYERS];
} s_wing;

/* The wing layers over one row, one after another: the row stays in the
 * data cache for all of them, where whole layers one after another would
 * each read the rect from memory again. */
static void swPalTintLayers(uint16_t* dst, int32_t n, const uint8_t* cls,
                            const int32_t* u, int32_t layers, int32_t step,
                            const uint8_t* blk) {
    for (int32_t i = 0; i < layers; i++)
        swPalTintRow(dst, n, cls + (u[i] >> 16), step, blk);
}

/* Draws the pending wing layers, a row at a time: each row as the draws
 * would have drawn it, one after another. */
static void swWingFlush(SWRenderer* r) {
    SWTintTables* const kp = &s_tintTables;
    const SWTexture* tex = s_wing.tex;
    SWTarget* t = s_wing.t;
    int32_t v = s_wing.v, n = s_wing.ix1 - s_wing.ix0;
    int32_t st = s_wing.uStep >> 16;
    bool pal;

    if (!s_wing.pending) return;
    s_wing.pending = false;
    /* An eviction while the rows are built must not take this texture. */
    ((SWTexture*) tex)->lastUse = ++r->useCounter;
    pal = s_pal.rows != NULL && s_pal.tex == tex && s_pal.gen == tex->gen;
    for (int32_t y = s_wing.iy0; y < s_wing.iy1; y++, v += s_wing.vStep) {
        int32_t ty = v >> 16;
        if (ty < 0) ty = 0; else if (ty >= tex->h) ty = tex->h - 1;
        int32_t srcBase = ty * tex->w;
        uint16_t* dst = t->rgb + y * t->w + s_wing.ix0;
        const uint8_t* cls = pal ? swPalRow(tex, ty) : NULL;

        if (cls) {
            swPalBlocks(kp);
            if (s_pal.other) {
                swTintTablesBuild(kp);
                for (int32_t i = 0; i < s_wing.n; i++)
                    swPalTintRowOther(dst, n, cls + (s_wing.u[i] >> 16),
                                      tex->rgb + srcBase +
                                          (s_wing.u[i] >> 16),
                                      st, s_blk[0], kp->r, kp->g, kp->b);
            } else if (s_wing.n > 1) {
                swPalTintLayers(dst, n, cls, s_wing.u, s_wing.n, st,
                                s_blk[0]);
            } else {
                swPalTintRow(dst, n, cls + (s_wing.u[0] >> 16), st,
                             s_blk[0]);
            }
            continue;
        }
        swTintTablesBuild(kp);
        for (int32_t i = 0; i < s_wing.n; i++)
            swMaskTintRow(dst, n, tex->rgb, tex->mask,
                          srcBase + (s_wing.u[i] >> 16), st, kp->r, kp->g,
                          kp->b);
    }
}

/* One row of a tinted opaque masked draw. Out of line, so the loop keeps
 * its state in registers: most of a sprite's rect is clear texels. Sprites
 * are drawn in flat colours, so a texel repeating the one before reuses its
 * tinted colour; *last starts at 0x10000, which no texel is. */
static void __attribute__((noinline)) swTintMaskRow(
        uint16_t* dst, int32_t n, const uint16_t* srcRgb, const uint8_t* mask,
        int32_t srcBase, int32_t u, int32_t uStep, const uint8_t* tr,
        const uint8_t* tg, const uint8_t* tb, uint32_t* lastp,
        uint32_t* tintedp) {
    uint32_t last = *lastp, tinted = *tintedp;
    uint16_t* end = dst + n;

    for (; dst < end; dst++, u += uStep) {
        int32_t idx = srcBase + (u >> 16);
        uint32_t src;

        if (!((mask[idx >> 3] >> (idx & 7)) & 1)) continue;
        src = srcRgb[idx];
        if (src != last) {
            last = src;
            tinted = swPack(tr[src >> 11], tg[(src >> 5) & 63], tb[src & 31]);
        }
        *dst = (uint16_t) tinted;
    }
    *lastp = last;
    *tintedp = tinted;
}

static void swDrawTextureQuadAxisColorLoop(SWRenderer* r, SWTarget* t,
                                           const SWTexture* tex,
                                           int32_t ix0, int32_t ix1,
                                           int32_t iy0, int32_t iy1,
                                           int32_t uStart, int32_t uStep,
                                           int32_t v, int32_t vStep,
                                           const SWColorState* cs) {
    int32_t texW = tex->w;
    int32_t texH = tex->h;
    int32_t dstW = t->w;
    int32_t uLast = uStart + (ix1 - ix0 - 1) * uStep;

    /* A draw that cannot reach the wing route below draws after the
     * pending layers, so they go first. */
    if (r->wingHold &&
        !(cs->alpha != 255 && cs->alpha != 0 && !cs->white && !t->alpha &&
          r->blendEnabled && r->blendMode == bm_normal && !r->fogEnabled &&
          !r->alphaTestEnabled && r->colorWriteR && r->colorWriteG &&
          r->colorWriteB && r->colorWriteA &&
          (uStart >> 16) >= 0 && (uStart >> 16) < texW &&
          (uLast >> 16) >= 0 && (uLast >> 16) < texW &&
          tex->alpha == NULL && tex->mask != NULL)) {
        r->wingHold = false;
        swWingFlush(r);
    }

    /* A tinted opaque draw with the normal blend and every sample inside a
     * row, as coloured text is: an opaque texel blends to its tinted colour
     * exactly (swDiv255(s * 255) == s, alpha to 255), so it is stored, and
     * only partial coverage goes through swBlendRGB565. */
    if (cs->alpha == 255 && !cs->white && r->blendEnabled &&
        r->blendMode == bm_normal && !r->fogEnabled &&
        !r->alphaTestEnabled && r->colorWriteR && r->colorWriteG &&
        r->colorWriteB && r->colorWriteA &&
        (uStart >> 16) >= 0 && (uStart >> 16) < texW &&
        (uLast >> 16) >= 0 && (uLast >> 16) < texW) {
        const uint16_t* srcRgb = tex->rgb;
        const uint8_t* srcMask = tex->alpha ? NULL : tex->mask;
        const uint8_t* tr = cs->r;
        const uint8_t* tg = cs->g;
        const uint8_t* tb = cs->b;
        uint16_t* dstRgb = t->rgb;
        uint32_t last = 0x10000u, tinted = 0;
        /* A sprite drawn whole and again, as Asgore's trident is: only the
         * pixels over its remembered runs of shown texels are visited. */
        const uint32_t* rows = NULL;
        const uint16_t* runs = NULL;
        const int32_t sx0 = s_srcRect.x0, sy0 = s_srcRect.y0;

        if (srcMask && !t->alpha && uStep > 0 && s_srcRect.valid &&
            sx0 >= 0 && sy0 >= 0 && s_srcRect.x1 < texW &&
            s_srcRect.y1 < texH && (uStart >> 16) >= sx0 &&
            (uLast >> 16) <= s_srcRect.x1) {
            rows = swRunMemoGet(tex, sx0, sy0, s_srcRect.x1, s_srcRect.y1);
            if (rows) runs = (const uint16_t*) (rows + (s_srcRect.y1 - sy0 + 2));
        }

        for (int32_t y = iy0; y < iy1; y++) {
            int32_t ty = v >> 16;
            if (ty < 0) ty = 0; else if (ty >= texH) ty = texH - 1;
            int32_t srcBase = ty * texW;
            int32_t u = uStart;
            int32_t dstIdx = y * dstW + ix0;

            if (rows && ty >= sy0 && ty <= s_srcRect.y1) {
                const int32_t n = ix1 - ix0;

                /* Pixel k shows texel (u + k * uStep) >> 16: a run [a, b)
                 * covers pixels from the first k reaching a to the first
                 * reaching b. */
                for (uint32_t k = rows[ty - sy0]; k < rows[ty - sy0 + 1];
                     k++) {
                    int32_t ka = ((sx0 + runs[2 * k]) << 16) - u;
                    int32_t kb = ((sx0 + runs[2 * k + 1]) << 16) - u;

                    ka = ka <= 0 ? 0 : (ka + uStep - 1) / uStep;
                    kb = kb <= 0 ? 0 : (kb + uStep - 1) / uStep;
                    if (kb > n) kb = n;
                    if (ka < kb)
                        swTintMaskRow(dstRgb + dstIdx + ka, kb - ka, srcRgb,
                                      srcMask, srcBase, u + ka * uStep,
                                      uStep, tr, tg, tb, &last, &tinted);
                }
                v += vStep;
                continue;
            }
            if (srcMask && !t->alpha) {
                swTintMaskRow(dstRgb + dstIdx, ix1 - ix0, srcRgb, srcMask,
                              srcBase, u, uStep, tr, tg, tb, &last, &tinted);
                v += vStep;
                continue;
            }
            for (int32_t x = ix0; x < ix1; x++, u += uStep, dstIdx++) {
                int32_t idx = srcBase + (u >> 16);
                uint32_t ta = swTextureAlpha(tex, idx);
                uint16_t src;

                if (ta == 0) continue;
                src = srcRgb[idx];
                src = swPack(tr[(src >> 11) & 31], tg[(src >> 5) & 63],
                             tb[src & 31]);
                if (ta == 255) {
                    dstRgb[dstIdx] = src;
                    if (t->alpha) t->alpha[dstIdx] = 255;
                } else {
                    swBlendRGB565(r, t, dstIdx, src, (uint8_t) ta, bm_normal);
                }
            }
            v += vStep;
        }
        return;
    }

    /* The same tinted draw see-through, as a ghostly afterimage is, onto a
     * target without alpha: swBlendTexel's tint and swBlendRGB565's normal
     * blend, inline. */
    if (cs->alpha != 255 && cs->alpha != 0 && !cs->white && !t->alpha &&
        r->blendEnabled && r->blendMode == bm_normal && !r->fogEnabled &&
        !r->alphaTestEnabled && r->colorWriteR && r->colorWriteG &&
        r->colorWriteB && r->colorWriteA &&
        (uStart >> 16) >= 0 && (uStart >> 16) < texW &&
        (uLast >> 16) >= 0 && (uLast >> 16) < texW) {
        const uint16_t* srcRgb = tex->rgb;
        const uint8_t* srcA = tex->alpha;
        const uint8_t* srcMask = tex->mask;
        const uint8_t* tr = cs->r;
        const uint8_t* tg = cs->g;
        const uint8_t* tb = cs->b;
        const uint32_t drawA = cs->alpha;
        uint16_t* dstRgb = t->rgb;

        /* A masked texture, as Asriel's wings are: every shown texel
         * blends at the one alpha, and the texture kind is not asked per
         * pixel. */
        if (srcA == NULL && srcMask != NULL) {
            const uint32_t a = swDiv255(255u * drawA);
            SWTintTables* const kp = &s_tintTables;

            /* The tables below are the pending layers' until they draw. */
            if (!r->wingHold) swWingFlush(r);
            if (a == 0) return;
            if (!kp->valid || kp->a != a || memcmp(kp->tr, tr, 32) != 0 ||
                memcmp(kp->tg, tg, 64) != 0 || memcmp(kp->tb, tb, 32) != 0) {
                memcpy(kp->tr, tr, 32);
                memcpy(kp->tg, tg, 64);
                memcpy(kp->tb, tb, 32);
                kp->a = a;
                kp->valid = true;
                kp->built = false;
                kp->gen++;
            }
            const bool pal = ix1 - ix0 >= 64 && swPalTake(tex);

            /* Whole wings go to the pending layers (s_wing), the next
             * ones drawn over the same pixels joining them. */
            if (pal && !s_pal.other && (uStep & 0xFFFF) == 0 &&
                (uStart & 0xFFFF) == 0) {
                if (r->wingHold && s_wing.pending && s_wing.t == t &&
                    s_wing.tex == tex && s_wing.gen == tex->gen &&
                    s_wing.ix0 == ix0 && s_wing.ix1 == ix1 &&
                    s_wing.iy0 == iy0 && s_wing.iy1 == iy1 &&
                    s_wing.v == v && s_wing.vStep == vStep &&
                    s_wing.uStep == uStep && s_wing.tintGen == kp->gen &&
                    s_wing.n < SW_WING_LAYERS) {
                    s_wing.u[s_wing.n++] = uStart;
                    r->wingHold = false;
                    return;
                }
                r->wingHold = false;
                swWingFlush(r);
                s_wing.sig = s_quadSig;
                s_wing.pending = true;
                s_wing.t = t;
                s_wing.tex = tex;
                s_wing.gen = tex->gen;
                s_wing.ix0 = ix0;
                s_wing.ix1 = ix1;
                s_wing.iy0 = iy0;
                s_wing.iy1 = iy1;
                s_wing.v = v;
                s_wing.vStep = vStep;
                s_wing.uStep = uStep;
                s_wing.tintGen = kp->gen;
                s_wing.n = 1;
                s_wing.u[0] = uStart;
                return;
            }
            r->wingHold = false;
            swWingFlush(r);
            for (int32_t y = iy0; y < iy1; y++, v += vStep) {
                int32_t ty = v >> 16;
                if (ty < 0) ty = 0; else if (ty >= texH) ty = texH - 1;
                int32_t srcBase = ty * texW;
                int32_t u = uStart;
                uint16_t* dst = dstRgb + y * dstW + ix0;
                uint16_t* end = dst + (ix1 - ix0);

                /* A whole number of texels a pixel, as the wings' two: the
                 * texel and its mask bit step by it, no fraction to carry. */
                if ((uStep & 0xFFFF) == 0 && (u & 0xFFFF) == 0) {
                    const uint8_t* cls = pal ? swPalRow(tex, ty) : NULL;

                    if (cls) {
                        swPalBlocks(kp);
                        if (s_pal.other) {
                            swTintTablesBuild(kp);
                            swPalTintRowOther(dst, (int32_t) (end - dst),
                                              cls + (u >> 16),
                                              srcRgb + srcBase + (u >> 16),
                                              uStep >> 16, s_blk[0], kp->r,
                                              kp->g, kp->b);
                        } else
                            swPalTintRow(dst, (int32_t) (end - dst),
                                         cls + (u >> 16), uStep >> 16,
                                         s_blk[0]);
                        continue;
                    }
                    swTintTablesBuild(kp);
                    swMaskTintRow(dst, (int32_t) (end - dst), srcRgb,
                                  srcMask, srcBase + (u >> 16), uStep >> 16,
                                  kp->r, kp->g, kp->b);
                    continue;
                }
                swTintTablesBuild(kp);
                for (; dst < end; u += uStep, dst++) {
                    int32_t idx = srcBase + (u >> 16);
                    uint32_t s, d;

                    if (!((srcMask[idx >> 3] >> (idx & 7)) & 1)) continue;
                    s = srcRgb[idx];
                    d = *dst;
                    *dst = (uint16_t) ((uint32_t) kp->r[(s >> 11) << 5 |
                                                    (d >> 11)] << 11 |
                                       (uint32_t) kp->g[((s >> 5) & 63) << 6 |
                                                    ((d >> 5) & 63)] << 5 |
                                       kp->b[(s & 31) << 5 | (d & 31)]);
                }
            }
            return;
        }
        for (int32_t y = iy0; y < iy1; y++, v += vStep) {
            int32_t ty = v >> 16;
            if (ty < 0) ty = 0; else if (ty >= texH) ty = texH - 1;
            int32_t srcBase = ty * texW;
            int32_t u = uStart;
            uint16_t* dst = dstRgb + y * dstW + ix0;

            for (int32_t x = ix0; x < ix1; x++, u += uStep, dst++) {
                int32_t idx = srcBase + (u >> 16);
                uint32_t ta = srcA ? srcA[idx]
                            : srcMask ? ((srcMask[idx >> 3] >> (idx & 7)) & 1 ? 255u : 0u)
                            : 255u;
                uint32_t a, ia, s, d;

                if (ta == 0) continue;
                a = swDiv255(ta * drawA);
                if (a == 0) continue;
                ia = 255u - a;
                s = srcRgb[idx];
                d = *dst;
                *dst = swPack(
                    (int32_t) swDiv255(tr[(s >> 11) & 31] * a + ((d >> 11) & 31) * ia),
                    (int32_t) swDiv255(tg[(s >> 5) & 63] * a + ((d >> 5) & 63) * ia),
                    (int32_t) swDiv255(tb[s & 31] * a + (d & 31) * ia));
            }
        }
        return;
    }

    for (int32_t y = iy0; y < iy1; y++) {
        int32_t ty = v >> 16;
        if (ty < 0) ty = 0; else if (ty >= texH) ty = texH - 1;
        const uint16_t* srcRow = tex->rgb + (size_t) ty * (size_t) texW;
        int32_t srcBase = ty * texW;
        int32_t u = uStart;
        int32_t dstIdx = y * dstW + ix0;

        for (int32_t x = ix0; x < ix1; x++) {
            int32_t tx = u >> 16;
            if (tx < 0) tx = 0; else if (tx >= texW) tx = texW - 1;
            swBlendTexel(r, t, dstIdx, srcRow[tx], swTextureAlpha(tex, srcBase + tx), cs);
            u += uStep;
            dstIdx++;
        }
        v += vStep;
    }
}

static void swDrawTextureQuadAxis(SWRenderer* r, SWTarget* t, const SWTexture* tex,
                                  float u0, float v0, float u1, float v1,
                                  float p0x, float p0y, float p1x, float p1y,
                                  float p3x, float p3y,
                                  uint32_t color, uint8_t alpha) {
    (void) p1y;
    (void) p3x;
    if (!tex || !tex->rgb || tex->w <= 0 || tex->h <= 0) return;

    float dx = p1x - p0x;
    float dy = p3y - p0y;
    if (swAbsLess(dx, 1e-6f) || swAbsLess(dy, 1e-6f)) return;

    float minX = swFLt(p0x, p1x) ? p0x : p1x;
    float maxX = swFGt(p0x, p1x) ? p0x : p1x;
    float minY = swFLt(p0y, p3y) ? p0y : p3y;
    float maxY = swFGt(p0y, p3y) ? p0y : p3y;

    int32_t ix0 = (int32_t) ceilf(minX - 0.5f);
    int32_t ix1 = (int32_t) ceilf(maxX - 0.5f);
    int32_t iy0 = (int32_t) ceilf(minY - 0.5f);
    int32_t iy1 = (int32_t) ceilf(maxY - 0.5f);

    if (ix0 < r->clipX0) ix0 = r->clipX0;
    if (iy0 < r->clipY0) iy0 = r->clipY0;
    if (ix1 > r->clipX1) ix1 = r->clipX1;
    if (iy1 > r->clipY1) iy1 = r->clipY1;
    if (ix1 <= ix0 || iy1 <= iy0) return;

    r->stats.axis_generic_calls++;
    r->stats.axis_generic_pixels += (uint32_t)(ix1 - ix0) * (uint32_t)(iy1 - iy0);

    float uStepF = (u1 - u0) / dx;
    float vStepF = (v1 - v0) / dy;
    float uStartF = u0 + ((float) ix0 + 0.5f - p0x) * uStepF;
    float vStartF = v0 + ((float) iy0 + 0.5f - p0y) * vStepF;

    int32_t uStep = (int32_t)(uStepF * 65536.0f + (swFGe(uStepF, 0.0f) ? 0.5f : -0.5f));
    int32_t vStep = (int32_t)(vStepF * 65536.0f + (swFGe(vStepF, 0.0f) ? 0.5f : -0.5f));
    int32_t uStart = (int32_t)(uStartF * 65536.0f + (swFGe(uStartF, 0.0f) ? 0.5f : -0.5f));
    int32_t v = (int32_t)(vStartF * 65536.0f + (swFGe(vStartF, 0.0f) ? 0.5f : -0.5f));

    SWColorState cs;
    swColorStateInit(&cs, color, alpha);
    if (cs.alpha == 0) return;

    {
        uint32_t px = (uint32_t)(ix1 - ix0) * (uint32_t)(iy1 - iy0);

        if (swFastWhiteNormal(r, &cs) && !tex->alpha && cs.alpha == 255)
            r->stats.axis_opaque_pixels += px;
        else if (swFastWhiteNormal(r, &cs))
            r->stats.axis_alpha_pixels += px;
        else
            r->stats.axis_color_pixels += px;
        if (uStep != 65536 || vStep != 65536)
            r->stats.axis_scaled_pixels += px;
    }

    if (swFastWhiteNormal(r, &cs)) {
        swDrawTextureQuadAxisWhite(t, tex, ix0, ix1, iy0, iy1,
                                   uStart, uStep, v, vStep, cs.alpha);
        return;
    }

    swDrawTextureQuadAxisColorLoop(r, t, tex, ix0, ix1, iy0, iy1,
                                   uStart, uStep, v, vStep, &cs);
}

static void swDrawTextureQuadAffine(SWRenderer* r, SWTarget* t, const SWTexture* tex,
                                    float u0, float v0, float u1, float v1,
                                    float p0x, float p0y, float p1x, float p1y,
                                    float p2x, float p2y, float p3x, float p3y,
                                    uint32_t c1, uint32_t c2, uint32_t c3, uint32_t c4,
                                    uint8_t alpha, bool multiColor) {
    if (!tex || !tex->rgb || alpha == 0) return;

    float e1x = p1x - p0x;
    float e1y = p1y - p0y;
    float e2x = p3x - p0x;
    float e2y = p3y - p0y;
    float det = e1x * e2y - e1y * e2x;
    if (swAbsf(det) < 1e-6f) return;

    float minX = p0x, maxX = p0x, minY = p0y, maxY = p0y;
    if (p1x < minX) minX = p1x;
    if (p1x > maxX) maxX = p1x;
    if (p2x < minX) minX = p2x;
    if (p2x > maxX) maxX = p2x;
    if (p3x < minX) minX = p3x;
    if (p3x > maxX) maxX = p3x;
    if (p1y < minY) minY = p1y;
    if (p1y > maxY) maxY = p1y;
    if (p2y < minY) minY = p2y;
    if (p2y > maxY) maxY = p2y;
    if (p3y < minY) minY = p3y;
    if (p3y > maxY) maxY = p3y;

    int32_t ix0 = (int32_t) ceilf(minX - 0.5f);
    int32_t ix1 = (int32_t) ceilf(maxX - 0.5f);
    int32_t iy0 = (int32_t) ceilf(minY - 0.5f);
    int32_t iy1 = (int32_t) ceilf(maxY - 0.5f);

    if (ix0 < r->clipX0) ix0 = r->clipX0;
    if (iy0 < r->clipY0) iy0 = r->clipY0;
    if (ix1 > r->clipX1) ix1 = r->clipX1;
    if (iy1 > r->clipY1) iy1 = r->clipY1;
    if (ix1 <= ix0 || iy1 <= iy0) return;

    float sdxF = e2y / det;
    float sdyF = -e2x / det;
    float tdxF = -e1y / det;
    float tdyF = e1x / det;

    int32_t sdx = (int32_t)(sdxF * 65536.0f + (sdxF >= 0.0f ? 0.5f : -0.5f));
    int32_t sdy = (int32_t)(sdyF * 65536.0f + (sdyF >= 0.0f ? 0.5f : -0.5f));
    int32_t tdx = (int32_t)(tdxF * 65536.0f + (tdxF >= 0.0f ? 0.5f : -0.5f));
    int32_t tdy = (int32_t)(tdyF * 65536.0f + (tdyF >= 0.0f ? 0.5f : -0.5f));

    float sBaseF = ((float) ix0 + 0.5f - p0x) * sdxF + ((float) iy0 + 0.5f - p0y) * sdyF;
    float tBaseF = ((float) ix0 + 0.5f - p0x) * tdxF + ((float) iy0 + 0.5f - p0y) * tdyF;
    int32_t sRow = (int32_t)(sBaseF * 65536.0f + (sBaseF >= 0.0f ? 0.5f : -0.5f));
    int32_t tRow = (int32_t)(tBaseF * 65536.0f + (tBaseF >= 0.0f ? 0.5f : -0.5f));

    int32_t du = (int32_t)(u1 - u0 + ((u1 - u0) >= 0.0f ? 0.5f : -0.5f));
    int32_t dv = (int32_t)(v1 - v0 + ((v1 - v0) >= 0.0f ? 0.5f : -0.5f));
    int32_t u0_16 = (int32_t)(u0 * 65536.0f + (u0 >= 0.0f ? 0.5f : -0.5f));
    int32_t v0_16 = (int32_t)(v0 * 65536.0f + (v0 >= 0.0f ? 0.5f : -0.5f));

    int32_t c1r = (int32_t) BGR_R(c1), c1g = (int32_t) BGR_G(c1), c1b = (int32_t) BGR_B(c1);
    int32_t c2r = (int32_t) BGR_R(c2), c2g = (int32_t) BGR_G(c2), c2b = (int32_t) BGR_B(c2);
    int32_t c3r = (int32_t) BGR_R(c3), c3g = (int32_t) BGR_G(c3), c3b = (int32_t) BGR_B(c3);
    int32_t c4r = (int32_t) BGR_R(c4), c4g = (int32_t) BGR_G(c4), c4b = (int32_t) BGR_B(c4);

    r->stats.affine_calls++;
    r->stats.affine_pixels += (uint32_t)(ix1 - ix0) * (uint32_t)(iy1 - iy0);

    SWColorState cs;
    swColorStateInit(&cs, c1, alpha);

    int32_t texW = tex->w;
    int32_t texH = tex->h;
    int32_t dstW = t->w;

    for (int32_t y = iy0; y < iy1; y++) {
        int32_t s = sRow;
        int32_t tt = tRow;
        int32_t dstIdx = y * dstW + ix0;
        for (int32_t x = ix0; x < ix1; x++) {
            if ((uint32_t) s <= 65536u && (uint32_t) tt <= 65536u) {
                int32_t u = u0_16 + s * du;
                int32_t v = v0_16 + tt * dv;
                int32_t tx = u >> 16;
                int32_t ty = v >> 16;
                if (tx < 0) tx = 0; else if (tx >= texW) tx = texW - 1;
                if (ty < 0) ty = 0; else if (ty >= texH) ty = texH - 1;
                int32_t srcIdx = ty * texW + tx;
                uint8_t ta = swTextureAlpha(tex, srcIdx);
                if (ta != 0) {
                    uint32_t a = alpha == 255 ? ta : swDiv255((uint32_t) ta * alpha);
                    if (a != 0 && (!r->alphaTestEnabled || a > r->alphaTestRef)) {
                        if (multiColor) {
                            int32_t topR = c1r + (((c2r - c1r) * s) >> 16);
                            int32_t botR = c4r + (((c3r - c4r) * s) >> 16);
                            int32_t topG = c1g + (((c2g - c1g) * s) >> 16);
                            int32_t botG = c4g + (((c3g - c4g) * s) >> 16);
                            int32_t topB = c1b + (((c2b - c1b) * s) >> 16);
                            int32_t botB = c4b + (((c3b - c4b) * s) >> 16);
                            int32_t cr = topR + (((botR - topR) * tt) >> 16);
                            int32_t cg = topG + (((botG - topG) * tt) >> 16);
                            int32_t cb = topB + (((botB - topB) * tt) >> 16);
                            swBlendColor(r, t, dstIdx, cr, cg, cb, (uint8_t) a);
                        } else {
                            swBlendTexel(r, t, dstIdx, tex->rgb[srcIdx], ta, &cs);
                        }
                    }
                }
            }
            s += sdx;
            tt += tdx;
            dstIdx++;
        }
        sRow += sdy;
        tRow += tdy;
    }
}

static inline int32_t swFixedCeil(int32_t v)
{
    return (v + 65535) >> 16;
}

/* The rectangle the last axis-aligned blit wrote, and whether it drew its
 * texels unchanged, for SWRenderer_drawSpritePartRows. */
static struct {
    SWTarget* t;
    int32_t ix0, ix1, iy0, iy1;
    bool plain;
} s_lastBlit;

static bool swDrawTextureQuadAxisFastBlit(SWRenderer* r, SWTarget* t,
                                           const SWTexture* tex,
                                           int32_t ix0, int32_t ix1,
                                           int32_t iy0, int32_t iy1,
                                           int32_t uStart, int32_t uStep,
                                           int32_t vStart, int32_t vStep,
                                           uint32_t color, uint8_t alpha)
{
    bool white = r->blendEnabled && r->blendMode == bm_normal &&
                 !r->fogEnabled && !r->alphaTestEnabled &&
                 r->colorWriteR && r->colorWriteG &&
                 r->colorWriteB && r->colorWriteA &&
                 color == 0xFFFFFFu;

    s_lastBlit.t = t;
    s_lastBlit.ix0 = ix0;
    s_lastBlit.ix1 = ix1;
    s_lastBlit.iy0 = iy0;
    s_lastBlit.iy1 = iy1;
    s_lastBlit.plain = white && alpha == 255;

    {
        uint32_t px = (uint32_t)(ix1 - ix0) * (uint32_t)(iy1 - iy0);

        r->stats.axis_fast_calls++;
        r->stats.axis_fast_pixels += px;
        if (white && !tex->alpha && alpha == 255)
            r->stats.axis_opaque_pixels += px;
        else if (white)
            r->stats.axis_alpha_pixels += px;
        else
            r->stats.axis_color_pixels += px;
    }

    if (white) {
        swDrawTextureQuadAxisWhite(t, tex, ix0, ix1, iy0, iy1,
                                   uStart, uStep, vStart, vStep, alpha);
        return true;
    }

    {
        SWColorState cs;

        swColorStateInit(&cs, color, alpha);
        swDrawTextureQuadAxisColorLoop(r, t, tex, ix0, ix1, iy0, iy1,
                                       uStart, uStep, vStart, vStep, &cs);
    }
    return true;
}

/* Whether a source extent and its screen extent are an integer multiple or
 * divisor of each other, and the source step per screen pixel if so. */
static bool swAxisIntStep(float d, float dScreen, float* step)
{
    float ratio = dScreen / d;
    int32_t k;

    if (!swFloatNearInt(ratio, &k) &&
        (ratio == 0.0f || !swFloatNearInt(1.0f / ratio, &k)))
        return false;
    *step = d / dScreen;
    return true;
}

/* The exponent of a power-of-two float within 2^-8..2^8, else false. */
static inline bool swFloatPow2(float v, int32_t* e)
{
    uint32_t bits = swFloatBits(v);
    int32_t x = (int32_t) ((bits >> 23) & 0xffu) - 127;

    if ((bits & 0x7fffffu) != 0 || x < -8 || x > 8) return false;
    *e = x;
    return true;
}

/* *out = c + a * f as float code computes it, for a and c that hold floats
 * and |c| below 2^15. A compiler may or may not fuse that into one rounding
 * (the player's soft float does not, the host's does), so the answer is
 * given only when both agree; false otherwise, or when the sum is not a
 * whole number of 2^-32 or reaches 2^15. */
static bool swQ32MulAdd(int64_t c, int64_t a, float f, int64_t* out)
{
    uint32_t bits = swFloatBits(f);
    uint32_t exp = (bits >> 23) & 0xffu;
    uint64_t mag = a < 0 ? (uint64_t) -a : (uint64_t) a;
    uint64_t p, pr, cm = c < 0 ? (uint64_t) -c : (uint64_t) c;
    bool neg = (a < 0) != (bits >> 31);
    int64_t s1, s2, x;
    int32_t sh = 0, k;

    if (exp == 0xffu || (exp == 0 && (bits & 0x7fffffu) != 0)) return false;
    if (mag == 0 || exp == 0) {
        *out = c;
        return true;
    }
    if (mag >> 24) {
        uint32_t hi = (uint32_t) (mag >> 32);

        sh = (hi ? 63 - __builtin_clz(hi)
                 : 31 - __builtin_clz((uint32_t) mag)) - 23;
        mag >>= sh;
    }
    /* The product is p * 2^k in units of 2^-32. */
    p = (uint64_t) (uint32_t) mag * ((bits & 0x7fffffu) | 0x800000u);
    pr = swQ32RoundMag(p);
    k = sh + (int32_t) exp - 127 - 23;
    if (k >= 0) {
        if (k > 15 || (pr << k) >> 47) return false;
        x = (int64_t) (pr << k);
    } else {
        if (k < -48 || (pr & (((uint64_t) 1 << -k) - 1u)) != 0) return false;
        x = (int64_t) (pr >> -k);
    }
    s1 = swQ32Round(c + (neg ? -x : x));
    if (pr != p) {
        if (k >= 0) {
            x = (int64_t) (p << k);
            s2 = swQ32Round(c + (neg ? -x : x));
        } else {
            if (-k > 61 || (cm >> (61 + k)) != 0) return false;
            s2 = swQ32Round((int64_t) (cm << -k) * (c < 0 ? -1 : 1) +
                            (neg ? -(int64_t) p : (int64_t) p));
            if ((s2 & (((int64_t) 1 << -k) - 1)) != 0) return false;
            s2 >>= -k;
        }
        if (s1 != s2) return false;
    }
    if (s1 <= -(SW_Q32_ONE << 15) || s1 >= (SW_Q32_ONE << 15)) return false;
    *out = s1;
    return true;
}

/* *out = c + a * 2^e, rounded to a float, below 2^15. */
static inline bool swQ32AddPow2(int64_t c, int64_t a, int32_t e, bool neg,
                                int64_t* out)
{
    if (e > 0) {
        a <<= e;
    } else if (e < 0) {
        if (((uint32_t) a & ((1u << -e) - 1u)) != 0) return false;
        a >>= -e;
    }
    a = swQ32Round(c + (neg ? -a : a));
    if (a <= -(SW_Q32_ONE << 15) || a >= (SW_Q32_ONE << 15)) return false;
    *out = a;
    return true;
}

/* One axis's swAxisIntStep answer, in the forms the route uses. */
typedef struct {
    int32_t d;
    int64_t dScreen;
    bool ok, pow2, neg;
    int32_t exp;
    float stepF;
    int32_t step;
} SWAxisStep;

static const SWAxisStep* swAxisStepLookup(SWAxisStep* cache, int32_t d,
                                          int64_t dScreen)
{
    uint32_t h = (uint32_t) dScreen ^ (uint32_t) (dScreen >> 32) ^
                 (uint32_t) d;
    SWAxisStep* e = &cache[(h ^ (h >> 8) ^ (h >> 16)) & 127u];
    float stepF;

    if (e->d == d && e->dScreen == dScreen) return e;
    e->d = d;
    e->dScreen = dScreen;
    e->ok = swAxisIntStep((float) d,
                          (float) dScreen * (1.0f / 4294967296.0f), &stepF);
    if (e->ok) {
        e->stepF = stepF;
        e->pow2 = swFloatPow2(swAbsf(stepF), &e->exp);
        e->neg = stepF < 0.0f;
        e->step = (int32_t) (stepF * 65536.0f + (stepF >= 0.0f ? 0.5f : -0.5f));
    }
    return e;
}

#define SW_AXIS_INEXACT (-1)

/* swDrawTextureQuadAxisFastInt for integer texels under a power-of-two
 * axis scale, in 32.32 fixed point instead of software float: each float
 * sum and product there is the exact one here, rounded as a float would
 * round it. SW_AXIS_INEXACT hands a draw that fixed point cannot hold back
 * to the float code; otherwise it returns what that function would. */
static int swDrawTextureQuadAxisFixed(SWRenderer* r, const SWTexture* tex,
                                      int32_t iu0, int32_t iv0, int32_t iu1,
                                      int32_t iv1, float x0, float y0,
                                      float x1, float y3, uint32_t color,
                                      uint8_t alpha)
{
    /* An axis's step depends only on its two extents, and the bullets of a
     * storm cycle through a few of them as their positions round. Asgore's
     * ninety embers each keep a size of their own, so the cache holds that
     * many. */
    static SWAxisStep uSteps[128], vSteps[128];
    const SWAxisStep* us;
    const SWAxisStep* vs;
    const float* m = r->drawTransform.m;
    SWTarget* t = swCurrentTarget(r);
    int32_t du = iu1 - iu0, dv = iv1 - iv0;
    int32_t ex, ey;
    int64_t tx, ty, p0x, p1x, p0y, p3y, dx, dy, a, b;
    int32_t ix0, iy0, ix1, iy1, ix0c, iy0c, ix1c, iy1c;
    int32_t uStart, vStart;

    if (!t || !t->rgb) return false;
    if (du == 0 || dv == 0) return false;
    if ((uint32_t) (iu0 + 32768) >= 65536u ||
        (uint32_t) (iv0 + 32768) >= 65536u ||
        ((swFloatBits(m[1]) | swFloatBits(m[4])) & 0x7fffffffu) != 0 ||
        !swFloatPow2(m[0], &ex) || !swFloatPow2(m[5], &ey) ||
        !swFloatToQ32(m[12], 0, &tx) || !swFloatToQ32(m[13], 0, &ty) ||
        !swFloatToQ32(x0, ex, &p0x) || !swFloatToQ32(x1, ex, &p1x) ||
        !swFloatToQ32(y0, ey, &p0y) || !swFloatToQ32(y3, ey, &p3y))
        return SW_AXIS_INEXACT;
    if (tx != 0) {
        p0x = swQ32Round(p0x + tx);
        p1x = swQ32Round(p1x + tx);
    }
    if (ty != 0) {
        p0y = swQ32Round(p0y + ty);
        p3y = swQ32Round(p3y + ty);
    }
    dx = swQ32Round(p1x - p0x);
    dy = swQ32Round(p3y - p0y);
    if (dx == 0 || dy == 0) return false;

    us = swAxisStepLookup(uSteps, du, dx);
    vs = swAxisStepLookup(vSteps, dv, dy);
    if (!us->ok || !vs->ok) return false;

    ix0 = swQ32CeilHalf(p0x < p1x ? p0x : p1x);
    ix1 = swQ32CeilHalf(p0x > p1x ? p0x : p1x);
    iy0 = swQ32CeilHalf(p0y < p3y ? p0y : p3y);
    iy1 = swQ32CeilHalf(p0y > p3y ? p0y : p3y);

    ix0c = ix0 < r->clipX0 ? r->clipX0 : ix0;
    iy0c = iy0 < r->clipY0 ? r->clipY0 : iy0;
    ix1c = ix1 > r->clipX1 ? r->clipX1 : ix1;
    iy1c = iy1 > r->clipY1 ? r->clipY1 : iy1;
    if (ix1c <= ix0c || iy1c <= iy0c) return true;

    /* u0 + ((float) ix0c + 0.5f - p0x) * uStepF, and the same for v. */
    a = swQ32Round((int64_t) ix0c * SW_Q32_ONE + SW_Q32_HALF - p0x);
    b = swQ32Round((int64_t) iy0c * SW_Q32_ONE + SW_Q32_HALF - p0y);
    if (!(us->pow2 ? swQ32AddPow2((int64_t) iu0 * SW_Q32_ONE, a, us->exp,
                                  us->neg, &a)
                   : swQ32MulAdd((int64_t) iu0 * SW_Q32_ONE, a, us->stepF,
                                 &a)) ||
        !(vs->pow2 ? swQ32AddPow2((int64_t) iv0 * SW_Q32_ONE, b, vs->exp,
                                  vs->neg, &b)
                   : swQ32MulAdd((int64_t) iv0 * SW_Q32_ONE, b, vs->stepF,
                                 &b)))
        return SW_AXIS_INEXACT;
    uStart = swQ32ToFix16(a);
    vStart = swQ32ToFix16(b);

    return swDrawTextureQuadAxisFastBlit(r, t, tex, ix0c, ix1c, iy0c, iy1c,
                                          uStart, us->step, vStart, vs->step,
                                          color, alpha);
}

/* Axis-aligned sprites drawn at an integer scale: the source rect is an
 * integer multiple or divisor of the destination (2x, 3x, 1/2). The sampling
 * setup is the generic axis path's, so the pixels are identical; only the
 * fourth corner transform and the axis test are skipped. */
static bool swDrawTextureQuadAxisFastInt(SWRenderer* r, const SWTexture* tex,
                                         float u0, float v0, float u1,
                                         float v1, float x0, float y0,
                                         float x1, float y3, uint32_t color,
                                         uint8_t alpha)
{
    SWTarget* t = swCurrentTarget(r);
    float p0x, p0y, p1x, p1y, p3x, p3y;
    float dx, dy, du, dv;
    float minX, maxX, minY, maxY;
    float uStepF, vStepF, uStartF, vStartF;
    int32_t ix0, iy0, ix1, iy1;
    int32_t ix0c, iy0c, ix1c, iy1c;
    int32_t uStep, vStep, uStart, vStart;

    if (!t || !t->rgb) return false;
    du = u1 - u0;
    dv = v1 - v0;
    if (du == 0.0f || dv == 0.0f) return false;

    Matrix4f_transformPoint(&r->drawTransform, x0, y0, &p0x, &p0y);
    Matrix4f_transformPoint(&r->drawTransform, x1, y0, &p1x, &p1y);
    Matrix4f_transformPoint(&r->drawTransform, x0, y3, &p3x, &p3y);
    dx = p1x - p0x;
    dy = p3y - p0y;
    if (dx == 0.0f || dy == 0.0f) return false;

    /* The scale checks and the steps depend only on these four values, and
     * a run of bullets or glyphs repeats them: the last answer is kept,
     * keyed on their exact bits, which saves up to six software divides. */
    {
        static uint32_t keyDu, keyDv, keyDx, keyDy;
        static bool keyValid, keyOk;
        static float keyUStep, keyVStep;
        uint32_t bDu = swFloatBits(du), bDv = swFloatBits(dv);
        uint32_t bDx = swFloatBits(dx), bDy = swFloatBits(dy);

        if (!keyValid || bDu != keyDu || bDv != keyDv || bDx != keyDx ||
            bDy != keyDy) {
            keyValid = true;
            keyDu = bDu;
            keyDv = bDv;
            keyDx = bDx;
            keyDy = bDy;
            keyOk = swAxisIntStep(du, dx, &keyUStep) &&
                    swAxisIntStep(dv, dy, &keyVStep);
        }
        if (!keyOk) return false;
        uStepF = keyUStep;
        vStepF = keyVStep;
    }

    minX = p0x < p1x ? p0x : p1x;
    maxX = p0x > p1x ? p0x : p1x;
    minY = p0y < p3y ? p0y : p3y;
    maxY = p0y > p3y ? p0y : p3y;

    ix0 = (int32_t) ceilf(minX - 0.5f);
    ix1 = (int32_t) ceilf(maxX - 0.5f);
    iy0 = (int32_t) ceilf(minY - 0.5f);
    iy1 = (int32_t) ceilf(maxY - 0.5f);

    ix0c = ix0 < r->clipX0 ? r->clipX0 : ix0;
    iy0c = iy0 < r->clipY0 ? r->clipY0 : iy0;
    ix1c = ix1 > r->clipX1 ? r->clipX1 : ix1;
    iy1c = iy1 > r->clipY1 ? r->clipY1 : iy1;
    if (ix1c <= ix0c || iy1c <= iy0c) return true;

    uStartF = u0 + ((float) ix0c + 0.5f - p0x) * uStepF;
    vStartF = v0 + ((float) iy0c + 0.5f - p0y) * vStepF;
    uStep = (int32_t)(uStepF * 65536.0f + (uStepF >= 0.0f ? 0.5f : -0.5f));
    vStep = (int32_t)(vStepF * 65536.0f + (vStepF >= 0.0f ? 0.5f : -0.5f));
    uStart = (int32_t)(uStartF * 65536.0f + (uStartF >= 0.0f ? 0.5f : -0.5f));
    vStart = (int32_t)(vStartF * 65536.0f + (vStartF >= 0.0f ? 0.5f : -0.5f));

    return swDrawTextureQuadAxisFastBlit(r, t, tex, ix0c, ix1c, iy0c, iy1c,
                                          uStart, uStep, vStart, vStep,
                                          color, alpha);
}

/* swDrawTextureQuadAxisFastInt for integer texels: fixed point where that
 * is exact, the float code where it is not. */
static bool swDrawTextureQuadAxisIntTexels(SWRenderer* r, const SWTexture* tex,
                                           int32_t iu0, int32_t iv0,
                                           int32_t iu1, int32_t iv1,
                                           float x0, float y0, float x1,
                                           float y3, uint32_t color,
                                           uint8_t alpha)
{
    int res = swDrawTextureQuadAxisFixed(r, tex, iu0, iv0, iu1, iv1,
                                         x0, y0, x1, y3, color, alpha);

    if (res != SW_AXIS_INEXACT) return res != 0;
    return swDrawTextureQuadAxisFastInt(r, tex, (float) iu0, (float) iv0,
                                        (float) iu1, (float) iv1,
                                        x0, y0, x1, y3, color, alpha);
}

static bool swDrawTextureQuadAxisFastUnit(SWRenderer* r, SWTarget* t,
                                           const SWTexture* tex,
                                           int32_t iu0, int32_t iv0,
                                           int32_t iu1, int32_t iv1,
                                           int32_t ix0, int32_t iy0,
                                           int32_t ix1, int32_t iy1,
                                           uint32_t color, uint8_t alpha)
{
    int32_t dx = ix1 - ix0;
    int32_t dy = iy1 - iy0;
    int32_t du = iu1 - iu0;
    int32_t dv = iv1 - iv0;
    int32_t minX, maxX, minY, maxY;
    int32_t minDestX, minDestY;
    int32_t ix0c, iy0c, ix1c, iy1c;
    int32_t uStep, vStep, uStart, vStart;

    if (dx == 0 || dy == 0) return false;
    if ((dx != du && dx != -du) || (dy != dv && dy != -dv))
        return swDrawTextureQuadAxisIntTexels(r, tex, iu0, iv0, iu1, iv1,
                                              (float) ix0, (float) iy0,
                                              (float) ix1, (float) iy1,
                                              color, alpha);

    minX = ix0 < ix1 ? ix0 : ix1;
    maxX = ix0 > ix1 ? ix0 : ix1;
    minY = iy0 < iy1 ? iy0 : iy1;
    maxY = iy0 > iy1 ? iy0 : iy1;
    minDestX = minX + r->axisFastX;
    minDestY = minY + r->axisFastY;
    ix0c = minDestX < r->clipX0 ? r->clipX0 : minDestX;
    iy0c = minDestY < r->clipY0 ? r->clipY0 : minDestY;
    ix1c = maxX + r->axisFastX;
    iy1c = maxY + r->axisFastY;
    if (ix1c > r->clipX1) ix1c = r->clipX1;
    if (iy1c > r->clipY1) iy1c = r->clipY1;
    if (ix1c <= ix0c || iy1c <= iy0c) return true;

    uStep = ((dx ^ du) < 0) ? -65536 : 65536;
    vStep = ((dy ^ dv) < 0) ? -65536 : 65536;
    uStart = (dx > 0 ? iu0 : iu1) * 65536 + 32768 +
             (ix0c - minDestX) * uStep;
    vStart = (dy > 0 ? iv0 : iv1) * 65536 + 32768 +
             (iy0c - minDestY) * vStep;

    return swDrawTextureQuadAxisFastBlit(r, t, tex, ix0c, ix1c, iy0c, iy1c,
                                          uStart, uStep, vStart, vStep,
                                          color, alpha);
}

static bool swDrawTextureQuadAxisFastScaled(SWRenderer* r, SWTarget* t,
                                             const SWTexture* tex,
                                             int32_t iu0, int32_t iv0,
                                             int32_t iu1, int32_t iv1,
                                             int32_t ix0, int32_t iy0,
                                             int32_t ix1, int32_t iy1,
                                             uint32_t color, uint8_t alpha)
{
    int32_t mdx = ix1 - ix0;
    int32_t mdy = iy1 - iy0;
    int32_t du = iu1 - iu0;
    int32_t dv = iv1 - iv0;
    int32_t p0x, p1x, p0y, p3y;
    int32_t dxDest, dyDest;
    int32_t minX, maxX, minY, maxY;
    int32_t ix0c, iy0c, ix1c, iy1c;
    int32_t uStep, vStep, uStart, vStart;

    if (r->axisScaleXFix <= 0) return false;
    if (mdx == 0 || mdy == 0) return false;
    if (mdx != du && mdx != -du) return false;
    if (mdy != dv && mdy != -dv) return false;

    p0x = r->axisScaleXFix * ix0 + r->axisScaleTxFix;
    p1x = r->axisScaleXFix * ix1 + r->axisScaleTxFix;
    p0y = r->axisScaleYFix * iy0 + r->axisScaleTyFix;
    p3y = r->axisScaleYFix * iy1 + r->axisScaleTyFix;
    dxDest = p1x - p0x;
    dyDest = p3y - p0y;
    if (dxDest == 0 || dyDest == 0) return false;

    ix0 = swFixedCeil(p0x - 32768);
    ix1 = swFixedCeil(p1x - 32768);
    iy0 = swFixedCeil(p0y - 32768);
    iy1 = swFixedCeil(p3y - 32768);

    minX = ix0 < ix1 ? ix0 : ix1;
    maxX = ix0 > ix1 ? ix0 : ix1;
    minY = iy0 < iy1 ? iy0 : iy1;
    maxY = iy0 > iy1 ? iy0 : iy1;
    ix0c = minX < r->clipX0 ? r->clipX0 : minX;
    iy0c = minY < r->clipY0 ? r->clipY0 : minY;
    ix1c = maxX > r->clipX1 ? r->clipX1 : maxX;
    iy1c = maxY > r->clipY1 ? r->clipY1 : maxY;
    if (ix1c <= ix0c || iy1c <= iy0c) return true;

    uStep = r->axisUStep;
    vStep = r->axisVStep;
    if (mdx != du) uStep = -uStep;
    if (mdy != dv) vStep = -vStep;
    uStart = (dxDest > 0 ? iu0 : iu1) * 65536 + uStep / 2 +
             (ix0c - minX) * uStep;
    vStart = (dyDest > 0 ? iv0 : iv1) * 65536 + vStep / 2 +
             (iy0c - minY) * vStep;

    return swDrawTextureQuadAxisFastBlit(r, t, tex, ix0c, ix1c, iy0c, iy1c,
                                          uStart, uStep, vStart, vStep,
                                          color, alpha);
}

/* Returns true when the draw was handled, including when it was fully
 * clipped. Any transform the fixed-point paths do not describe falls through
 * to the float path, which remains the reference for rotation and skew. */
static bool swDrawTextureQuadAxisFast(SWRenderer* r, const SWTexture* tex,
                                      float u0, float v0, float u1, float v1,
                                      float x0, float y0, float x1, float y3,
                                      uint32_t color, uint8_t alpha,
                                      bool multiColor)
{
    int32_t iu0, iv0, iu1, iv1;
    int32_t ix0, iy0, ix1, iy1;
    SWTarget* t;

    if (alpha == 0) return false;
    if (multiColor) {
        r->stats.fast_miss[SW_FAST_MISS_COLOR]++;
        return false;
    }
    if (!r->axisFastValid) {
        /* An axis-aligned transform with a fractional offset or an inexact
         * scale still has an integer source-to-screen ratio per sprite. */
#ifdef SIMULATOR
        static int noRoute = -1;

        if (noRoute < 0) {
            const char* s = getenv("UNDERTALE_NO_ALIGNED_ROUTE");

            noRoute = s && *s && *s != '0';
        }
        if (noRoute) {
            r->stats.fast_miss[SW_FAST_MISS_TRANSFORM]++;
            return false;
        }
#endif
        if (r->axisAligned) {
            bool done;

            if (swFloatIsInt(u0, &iu0) && swFloatIsInt(v0, &iv0) &&
                swFloatIsInt(u1, &iu1) && swFloatIsInt(v1, &iv1))
                done = swDrawTextureQuadAxisIntTexels(r, tex,
                                                      iu0 - tex->cropX,
                                                      iv0 - tex->cropY,
                                                      iu1 - tex->cropX,
                                                      iv1 - tex->cropY,
                                                      x0, y0, x1, y3,
                                                      color, alpha);
            else
                done = swDrawTextureQuadAxisFastInt(r, tex,
                                                    u0 - (float) tex->cropX,
                                                    v0 - (float) tex->cropY,
                                                    u1 - (float) tex->cropX,
                                                    v1 - (float) tex->cropY,
                                                    x0, y0, x1, y3,
                                                    color, alpha);
            if (done) return true;
        }
        r->stats.fast_miss[SW_FAST_MISS_TRANSFORM]++;
        return false;
    }
    t = swCurrentTarget(r);
    if (!t || !t->rgb) {
        r->stats.fast_miss[SW_FAST_MISS_TARGET]++;
        return false;
    }
    if (!swFloatIsInt(u0, &iu0) || !swFloatIsInt(v0, &iv0) ||
        !swFloatIsInt(u1, &iu1) || !swFloatIsInt(v1, &iv1)) {
        r->stats.fast_miss[SW_FAST_MISS_UV]++;
        return false;
    }
    if (!swFloatIsInt(x0, &ix0) || !swFloatIsInt(y0, &iy0) ||
        !swFloatIsInt(x1, &ix1) || !swFloatIsInt(y3, &iy1))
    {
        /* A fractional position still has an integer scale. */
        if (swDrawTextureQuadAxisIntTexels(r, tex, iu0 - tex->cropX,
                                           iv0 - tex->cropY,
                                           iu1 - tex->cropX,
                                           iv1 - tex->cropY,
                                           x0, y0, x1, y3, color, alpha))
            return true;
        r->stats.fast_miss[SW_FAST_MISS_SCALE]++;
        return false;
    }

    iu0 -= tex->cropX;
    iu1 -= tex->cropX;
    iv0 -= tex->cropY;
    iv1 -= tex->cropY;

    if (r->axisFastScaled)
    {
        if (swDrawTextureQuadAxisFastScaled(r, t, tex, iu0, iv0, iu1, iv1,
                                             ix0, iy0, ix1, iy1,
                                             color, alpha))
            return true;
        if (swDrawTextureQuadAxisIntTexels(r, tex, iu0, iv0, iu1, iv1,
                                           x0, y0, x1, y3, color, alpha))
            return true;
        r->stats.fast_miss[SW_FAST_MISS_SCALE]++;
        return false;
    }
    return swDrawTextureQuadAxisFastUnit(r, t, tex, iu0, iv0, iu1, iv1,
                                         ix0, iy0, ix1, iy1, color, alpha);
}

static void swDrawTextureQuadBody(SWRenderer* r, const SWTexture* tex,
                              float u0, float v0, float u1, float v1,
                              float x0, float y0, float x1, float y1,
                              float x2, float y2, float x3, float y3,
                              uint32_t c1, uint32_t c2, uint32_t c3, uint32_t c4,
                              uint8_t alpha, bool multiColor) {
    int32_t iu0, iv0, iu1, iv1;

    if (!tex || !tex->rgb || !r->wvpValid) return;

    /* Text never takes the coverage route, the rect's only reader. A
     * sprite's texel rect is whole numbers, whose floor and ceiling are
     * themselves: no software float needed. */
    if (s_drawingText) {
        s_srcRect.valid = false;
    } else {
        if (swFloatIsInt(u0, &iu0) && swFloatIsInt(u1, &iu1) &&
            swFloatIsInt(v0, &iv0) && swFloatIsInt(v1, &iv1)) {
            s_srcRect.x0 = (iu0 < iu1 ? iu0 : iu1) - tex->cropX;
            s_srcRect.x1 = (iu0 < iu1 ? iu1 : iu0) - tex->cropX - 1;
            s_srcRect.y0 = (iv0 < iv1 ? iv0 : iv1) - tex->cropY;
            s_srcRect.y1 = (iv0 < iv1 ? iv1 : iv0) - tex->cropY - 1;
        } else {
            s_srcRect.x0 = (int32_t) floorf(u0 < u1 ? u0 : u1) - tex->cropX;
            s_srcRect.x1 = (int32_t) ceilf(u0 < u1 ? u1 : u0) - tex->cropX - 1;
            s_srcRect.y0 = (int32_t) floorf(v0 < v1 ? v0 : v1) - tex->cropY;
            s_srcRect.y1 = (int32_t) ceilf(v0 < v1 ? v1 : v0) - tex->cropY - 1;
        }
        s_srcRect.valid = s_srcRect.x1 >= s_srcRect.x0 &&
                          s_srcRect.y1 >= s_srcRect.y0;
    }
    if (swDrawTextureQuadAxisFast(r, tex, u0, v0, u1, v1,
                                  x0, y0, x1, y3,
                                  c1, alpha, multiColor)) {
        s_srcRect.valid = false;
        return;
    }

    u0 -= (float) tex->cropX;
    v0 -= (float) tex->cropY;
    u1 -= (float) tex->cropX;
    v1 -= (float) tex->cropY;

    SWTarget* t = swCurrentTarget(r);
    if (!t || !t->rgb) {
        s_srcRect.valid = false;
        return;
    }

    float p0x, p0y, p1x, p1y, p2x, p2y, p3x, p3y;
    Matrix4f_transformPoint(&r->drawTransform, x0, y0, &p0x, &p0y);
    Matrix4f_transformPoint(&r->drawTransform, x1, y1, &p1x, &p1y);
    Matrix4f_transformPoint(&r->drawTransform, x3, y3, &p3x, &p3y);

    /* |m| < 1e-4f from the bits (1e-4f is 0x38d1b717): a compare is a
     * software call. */
    bool axisAligned =
        (swFloatBits(r->drawTransform.m[1]) & 0x7fffffffu) < 0x38d1b717u &&
        (swFloatBits(r->drawTransform.m[4]) & 0x7fffffffu) < 0x38d1b717u;
    if (axisAligned && !multiColor) {
        swDrawTextureQuadAxis(r, t, tex, u0, v0, u1, v1, p0x, p0y, p1x, p1y, p3x, p3y, c1, alpha);
    } else {
        Matrix4f_transformPoint(&r->drawTransform, x2, y2, &p2x, &p2y);
        swDrawTextureQuadAffine(r, t, tex, u0, v0, u1, v1,
                                p0x, p0y, p1x, p1y, p2x, p2y, p3x, p3y,
                                c1, c2, c3, c4, alpha, multiColor);
    }
    s_srcRect.valid = false;
}

/* swDrawTextureQuadBody, with the call's signature kept for the wing
 * layers: a draw asked for exactly as the pending wing was, its source x
 * aside, may join it. */
static void swDrawTextureQuad(SWRenderer* r, const SWTexture* tex,
                              float u0, float v0, float u1, float v1,
                              float x0, float y0, float x1, float y1,
                              float x2, float y2, float x3, float y3,
                              uint32_t c1, uint32_t c2, uint32_t c3, uint32_t c4,
                              uint8_t alpha, bool multiColor) {
    SWQuadSig* g = &s_quadSig;
    int32_t iu0, iu1;

    /* Only a tinted see-through draw can be a wing layer. */
    g->tex = NULL;
    if (tex && alpha != 255 && alpha != 0 && !multiColor &&
        (c1 & 0xFFFFFFu) != 0xFFFFFFu && swFloatIsInt(u0, &iu0) &&
        swFloatIsInt(u1, &iu1)) {
        memset(g, 0, sizeof *g);
        g->tex = tex;
        g->gen = tex->gen;
        g->du = iu1 - iu0;
        g->v0 = swFloatBits(v0);
        g->v1 = swFloatBits(v1);
        g->x[0] = swFloatBits(x0);
        g->x[1] = swFloatBits(y0);
        g->x[2] = swFloatBits(x1);
        g->x[3] = swFloatBits(y1);
        g->x[4] = swFloatBits(x2);
        g->x[5] = swFloatBits(y2);
        g->x[6] = swFloatBits(x3);
        g->x[7] = swFloatBits(y3);
        g->c[0] = c1;
        g->c[1] = c2;
        g->c[2] = c3;
        g->c[3] = c4;
        g->alpha = alpha;
        g->multi = multiColor;
        g->flags = (uint32_t) r->blendEnabled | (uint32_t) r->fogEnabled << 1 |
                   (uint32_t) r->alphaTestEnabled << 2 |
                   (uint32_t) r->colorWriteR << 3 |
                   (uint32_t) r->colorWriteG << 4 |
                   (uint32_t) r->colorWriteB << 5 |
                   (uint32_t) r->colorWriteA << 6 |
                   (uint32_t) r->tileCacheOverride << 7 |
                   (uint32_t) s_drawingText << 8 |
                   (uint32_t) r->wvpValid << 9 |
                   (uint32_t) r->blendMode << 16;
        g->clip[0] = r->clipX0;
        g->clip[1] = r->clipY0;
        g->clip[2] = r->clipX1;
        g->clip[3] = r->clipY1;
        g->target = r->targetSurface;
        g->m = r->drawTransform;
        if (s_wing.pending && s_wing.sig.tex != NULL &&
            memcmp(g, &s_wing.sig, sizeof *g) == 0)
            r->wingHold = true;
    }
    swDrawTextureQuadBody(r, tex, u0, v0, u1, v1, x0, y0, x1, y1, x2, y2,
                          x3, y3, c1, c2, c3, c4, alpha, multiColor);
    r->wingHold = false;
    /* A wing drawn by any other route has no signature to join. */
    g->tex = NULL;
}

static void swDrawTextureTriangle(SWRenderer* r, const SWTexture* tex,
                                  float u0, float v0, float u1, float v1, float u2, float v2,
                                  float p0x, float p0y, float p1x, float p1y,
                                  float p2x, float p2y, uint8_t alpha) {
    if (!tex || !tex->rgb || alpha == 0) return;
    u0 -= (float) tex->cropX;
    v0 -= (float) tex->cropY;
    u1 -= (float) tex->cropX;
    v1 -= (float) tex->cropY;
    u2 -= (float) tex->cropX;
    v2 -= (float) tex->cropY;
    SWTarget* t = swCurrentTarget(r);
    if (!t || !t->rgb) return;

    float e1x = p1x - p0x;
    float e1y = p1y - p0y;
    float e2x = p2x - p0x;
    float e2y = p2y - p0y;
    float det = e1x * e2y - e1y * e2x;
    if (swAbsf(det) < 1e-6f) return;

    float minX = p0x, maxX = p0x, minY = p0y, maxY = p0y;
    if (p1x < minX) minX = p1x;
    if (p1x > maxX) maxX = p1x;
    if (p2x < minX) minX = p2x;
    if (p2x > maxX) maxX = p2x;
    if (p1y < minY) minY = p1y;
    if (p1y > maxY) maxY = p1y;
    if (p2y < minY) minY = p2y;
    if (p2y > maxY) maxY = p2y;

    int32_t ix0 = (int32_t) ceilf(minX - 0.5f);
    int32_t ix1 = (int32_t) ceilf(maxX - 0.5f);
    int32_t iy0 = (int32_t) ceilf(minY - 0.5f);
    int32_t iy1 = (int32_t) ceilf(maxY - 0.5f);
    if (ix0 < r->clipX0) ix0 = r->clipX0;
    if (iy0 < r->clipY0) iy0 = r->clipY0;
    if (ix1 > r->clipX1) ix1 = r->clipX1;
    if (iy1 > r->clipY1) iy1 = r->clipY1;
    if (ix1 <= ix0 || iy1 <= iy0) return;

    float sdxF = e2y / det;
    float sdyF = -e2x / det;
    float tdxF = -e1y / det;
    float tdyF = e1x / det;
    int32_t sdx = (int32_t)(sdxF * 65536.0f + (sdxF >= 0.0f ? 0.5f : -0.5f));
    int32_t sdy = (int32_t)(sdyF * 65536.0f + (sdyF >= 0.0f ? 0.5f : -0.5f));
    int32_t tdx = (int32_t)(tdxF * 65536.0f + (tdxF >= 0.0f ? 0.5f : -0.5f));
    int32_t tdy = (int32_t)(tdyF * 65536.0f + (tdyF >= 0.0f ? 0.5f : -0.5f));
    float sBaseF = ((float) ix0 + 0.5f - p0x) * sdxF + ((float) iy0 + 0.5f - p0y) * sdyF;
    float tBaseF = ((float) ix0 + 0.5f - p0x) * tdxF + ((float) iy0 + 0.5f - p0y) * tdyF;
    int32_t sRow = (int32_t)(sBaseF * 65536.0f + (sBaseF >= 0.0f ? 0.5f : -0.5f));
    int32_t tRow = (int32_t)(tBaseF * 65536.0f + (tBaseF >= 0.0f ? 0.5f : -0.5f));

    int32_t u0_16 = (int32_t)(u0 * 65536.0f + (u0 >= 0.0f ? 0.5f : -0.5f));
    int32_t v0_16 = (int32_t)(v0 * 65536.0f + (v0 >= 0.0f ? 0.5f : -0.5f));
    int32_t du1 = (int32_t)(u1 - u0 + ((u1 - u0) >= 0.0f ? 0.5f : -0.5f));
    int32_t dv1 = (int32_t)(v1 - v0 + ((v1 - v0) >= 0.0f ? 0.5f : -0.5f));
    int32_t du2 = (int32_t)(u2 - u0 + ((u2 - u0) >= 0.0f ? 0.5f : -0.5f));
    int32_t dv2 = (int32_t)(v2 - v0 + ((v2 - v0) >= 0.0f ? 0.5f : -0.5f));

    r->stats.triangle_calls++;
    r->stats.triangle_pixels += (uint32_t)(ix1 - ix0) * (uint32_t)(iy1 - iy0);

    SWColorState cs;
    swColorStateInit(&cs, 0xFFFFFFu, alpha);

    int32_t texW = tex->w, texH = tex->h;
    int32_t dstW = t->w;

    for (int32_t y = iy0; y < iy1; y++) {
        int32_t s = sRow;
        int32_t tt = tRow;
        int32_t dstIdx = y * dstW + ix0;
        for (int32_t x = ix0; x < ix1; x++) {
            if (s >= 0 && tt >= 0 && s + tt <= 65536) {
                int32_t u = u0_16 + s * du1 + tt * du2;
                int32_t v = v0_16 + s * dv1 + tt * dv2;
                int32_t tx = u >> 16;
                int32_t ty = v >> 16;
                if (tx < 0) tx = 0; else if (tx >= texW) tx = texW - 1;
                if (ty < 0) ty = 0; else if (ty >= texH) ty = texH - 1;
                int32_t srcIdx = ty * texW + tx;
                uint8_t ta = swTextureAlpha(tex, srcIdx);
                swBlendTexel(r, t, dstIdx, tex->rgb[srcIdx], ta, &cs);
            }
            s += sdx;
            tt += tdx;
            dstIdx++;
        }
        sRow += sdy;
        tRow += tdy;
    }
}

static void swDrawTextureRectRaw(SWRenderer* r, const SWTexture* tex,
                                 int32_t srcX, int32_t srcY, int32_t srcW, int32_t srcH,
                                 float x, float y, float w, float h,
                                 uint32_t color, float alpha) {
    if (srcW <= 0 || srcH <= 0 || w == 0.0f || h == 0.0f) return;
    float u0 = (float) srcX;
    float v0 = (float) srcY;
    float u1 = (float) (srcX + srcW);
    float v1 = (float) (srcY + srcH);
    swDrawTextureQuad(r, tex, u0, v0, u1, v1,
                      x, y, x + w, y, x + w, y + h, x, y + h,
                      color, color, color, color, swAlphaByte(alpha), false);
}

// ===[ Primitive rasterization ]===

static void swFillRectFb(SWRenderer* r, int32_t x0, int32_t y0, int32_t x1, int32_t y1,
                         uint32_t color, uint8_t alpha) {
    /* Not swCurrentTarget: that would apply a pending fill this one may
     * fold into. */
    SWTarget* t = swCurrentTargetInfo(r);
    if (t == &r->host) swHostWrite(r);
    else if (!r->tileCacheOverride) swSurfaceSettle(r, r->targetSurface);
    if (!t || !t->rgb || alpha == 0) return;
    if (x0 < r->clipX0) x0 = r->clipX0;
    if (y0 < r->clipY0) y0 = r->clipY0;
    if (x1 > r->clipX1) x1 = r->clipX1;
    if (y1 > r->clipY1) y1 = r->clipY1;
    if (x1 <= x0 || y1 <= y0) return;
    r->stats.fill_calls++;
    r->stats.fill_pixels += (uint32_t)(x1 - x0) * (uint32_t)(y1 - y0);

    uint16_t src = swRGB565FromBGR(color);
    if (r->fogEnabled) src = r->fogRGB;

    if (r->blendEnabled && r->blendMode == bm_normal && !r->fogEnabled &&
        r->colorWriteR && r->colorWriteG && r->colorWriteB && r->colorWriteA) {
        int32_t width = x1 - x0;
        if (alpha == 255) {
            swFlushFill(r);
            for (int32_t y = y0; y < y1; y++) {
                size_t idx = (size_t) y * (size_t) t->w + (size_t) x0;
                swFillRGB565Row(t->rgb + idx, (size_t) width, src);
                if (t->alpha) memset(t->alpha + idx, 255, (size_t) width);
            }
        } else {
            uint32_t a = alpha;
            uint32_t invA = 255u - a;
            /* The destination-only blend of one solid colour: with the source
             * fixed, each channel's result depends only on the destination
             * channel, so a table per channel replaces the divides. The
             * firestorm's three screen-sized overlays are most of a frame's
             * fill pixels, and each pixel was costing six multiplies. */
            SWBlendTables bt;

            for (int32_t d = 0; d < 32; d++)
                bt.lr[d] = (uint16_t) (swDiv255(((src >> 11) & 31) * a +
                                                (uint32_t) d * invA) << 11);
            for (int32_t d = 0; d < 64; d++)
                bt.lg[d] = (uint16_t) (swDiv255(((src >> 5) & 63) * a +
                                                (uint32_t) d * invA) << 5);
            for (int32_t d = 0; d < 32; d++)
                bt.lb[d] = (uint16_t) swDiv255((src & 31) * a +
                                               (uint32_t) d * invA);
            if (t->alpha) {
                for (int32_t d = 0; d < 256; d++) {
                    int32_t oa = (int32_t) a +
                                 (int32_t) swDiv255((uint32_t) d * invA);
                    bt.la[d] = (uint8_t) (oa > 255 ? 255 : oa);
                }
            }
            SWPendingFill* last = r->fillPending ? &r->fills[r->fillCount - 1]
                                                 : NULL;

            if (last && !r->fillHoled && r->fillTarget == t &&
                last->x0 == x0 && last->y0 == y0 && last->x1 == x1 &&
                last->y1 == y1) {
                /* Same rectangle, nothing drawn since: each channel of the
                 * result depends only on that channel of the pixel under it,
                 * so applying the pending tables and then these is one
                 * table, built here once instead of a second pass. */
                swComposeFill(&last->bt, &bt, t->alpha != NULL);
                return;
            }
            if (!last || r->fillTarget != t || r->fillCount == SW_FILL_LIST ||
                r->fillHoled)
                swFlushFill(r);
            last = &r->fills[r->fillCount++];
            r->fillPending = true;
            r->fillTarget = t;
            last->x0 = x0;
            last->y0 = y0;
            last->x1 = x1;
            last->y1 = y1;
            last->bt = bt;
        }
        return;
    }

    swFlushFill(r);
    if (!r->blendEnabled) swAlphaAttach(t);
    for (int32_t y = y0; y < y1; y++) {
        int32_t idx = y * t->w + x0;
        for (int32_t x = x0; x < x1; x++) {
            swBlendRGB565(r, t, idx, src, alpha, r->blendMode);
            idx++;
        }
    }
}

/* A transformed corner as the solid fill uses it: 28.4 fixed point, and
 * ceil(p - 0.5), the first pixel column or row at or past it. A triangle's
 * box from its corners' ceilings is the ceiling of its float box, since
 * ceilf only ever moves a value up. */
typedef struct {
    int32_t x, y, cx, cy;
} SWFillCorner;

/* The most pixel writes a cached circle's fan may record (swFillFan). */
#define SW_FAN_MAX_PIX 48

static void swFillCorner(float px, float py, SWFillCorner* c) {
    c->x = (int32_t)(px * 16.0f);
    c->y = (int32_t)(py * 16.0f);
    c->cx = (int32_t) ceilf(px - 0.5f);
    c->cy = (int32_t) ceilf(py - 0.5f);
}

static inline int32_t swIAbs(int32_t v) { return v < 0 ? -v : v; }

/* swBlendRGB565's plain blend of src at alpha as a table per channel, for
 * swApplyFillByteRow: red at 0, green at 32, blue at 96. The last one is
 * kept, since a shape's pixels share their colour and alpha. */
static const uint8_t* swSolidBlendTab(uint16_t src, uint8_t alpha) {
    static struct {
        bool valid;
        uint16_t src;
        uint8_t a;
        uint8_t tab[128];
    } k;

    if (!k.valid || k.src != src || k.a != alpha) {
        uint32_t invA = 255u - alpha;

        for (uint32_t d = 0; d < 32; d++) {
            k.tab[d] = (uint8_t) swDiv255(((src >> 11) & 31u) * alpha +
                                          d * invA);
            k.tab[96 + d] = (uint8_t) swDiv255((src & 31u) * alpha +
                                               d * invA);
        }
        for (uint32_t d = 0; d < 64; d++)
            k.tab[32 + d] = (uint8_t) swDiv255(((src >> 5) & 63u) * alpha +
                                               d * invA);
        k.valid = true;
        k.src = src;
        k.a = alpha;
    }
    return k.tab;
}

/* Whether a blend of one colour at alpha onto t is swBlendRGB565's plain
 * per-channel blend, which swSolidBlendTab tabulates. */
static inline bool swSolidBlendPlain(const SWRenderer* r, const SWTarget* t,
                                     uint8_t alpha) {
    return r->blendEnabled && r->blendMode == bm_normal && !t->alpha &&
           alpha != 0 && r->colorWriteR && r->colorWriteG && r->colorWriteB;
}

/* Whether pixel column x of the row at py (28.4, its centre) lies in a
 * triangle by the edge tests swFillTriangleSolidAt makes. */
static inline __attribute__((always_inline)) bool swTriInside(
    int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t x2, int32_t y2,
    int32_t x, int32_t py, bool positive) {
    int32_t px = (x << 4) + 8;
    int32_t w0 = (x1 - x2) * (py - y2) - (y1 - y2) * (px - x2);
    int32_t w1 = (x2 - x0) * (py - y0) - (y2 - y0) * (px - x0);
    int32_t w2 = (x0 - x1) * (py - y1) - (y0 - y1) * (px - x1);

    return positive ? (w0 <= 0 && w1 <= 0 && w2 <= 0)
                    : (w0 >= 0 && w1 >= 0 && w2 >= 0);
}

static void swFillTriangleSolidAt(SWRenderer* r, SWTarget* t, const SWFillCorner* c0,
                                  const SWFillCorner* c1, const SWFillCorner* c2,
                                  uint32_t color, uint8_t alpha) {
    int32_t x0 = c0->x, y0 = c0->y;
    int32_t x1 = c1->x, y1 = c1->y;
    int32_t x2 = c2->x, y2 = c2->y;
    int32_t area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (area == 0) return;

    int32_t ix0 = c0->cx < c1->cx ? c0->cx : c1->cx;
    if (c2->cx < ix0) ix0 = c2->cx;
    int32_t ix1 = c0->cx > c1->cx ? c0->cx : c1->cx;
    if (c2->cx > ix1) ix1 = c2->cx;
    int32_t iy0 = c0->cy < c1->cy ? c0->cy : c1->cy;
    if (c2->cy < iy0) iy0 = c2->cy;
    int32_t iy1 = c0->cy > c1->cy ? c0->cy : c1->cy;
    if (c2->cy > iy1) iy1 = c2->cy;
    if (ix0 < r->clipX0) ix0 = r->clipX0;
    if (iy0 < r->clipY0) iy0 = r->clipY0;
    if (ix1 > r->clipX1) ix1 = r->clipX1;
    if (iy1 > r->clipY1) iy1 = r->clipY1;
    if (ix1 <= ix0 || iy1 <= iy0) return;

    uint16_t src = swRGB565FromBGR(color);
    if (r->fogEnabled) src = r->fogRGB;
    bool positive = area > 0;

    /* A plain blend of one colour onto a target with no alpha: each row's
     * inside pixels are one run, found from the last row's by testing near
     * its ends, and each channel's result is a table's. The same pixels in
     * the same order, with the same values. Corners this far apart could
     * overflow the edge products; they go the long way. */
    if (swSolidBlendPlain(r, t, alpha) &&
        swIAbs(x1 - x0) < 16384 && swIAbs(x2 - x0) < 16384 &&
        swIAbs(x2 - x1) < 16384 && swIAbs(y1 - y0) < 16384 &&
        swIAbs(y2 - y0) < 16384 && swIAbs(y2 - y1) < 16384) {
        const uint8_t* tab = swSolidBlendTab(src, alpha);
        int32_t s0 = -1, e0 = -1;

#define SW_TRI_IN(x)                                                        \
        swTriInside(x0, y0, x1, y1, x2, y2, (x), py, positive)
        for (int32_t y = iy0; y < iy1; y++) {
            int32_t py = (y << 4) + 8;
            int32_t xs, xe;

            /* The run's first pixel, from the last row's start: back while
             * the one before is inside; else forward to the first inside
             * and, failing that, back to the run's last and then its first. */
            xs = s0 < 0 ? ix0 : s0;
            if (s0 >= 0 && SW_TRI_IN(xs)) {
                while (xs > ix0 && SW_TRI_IN(xs - 1)) xs--;
            } else {
                while (xs < ix1 && !SW_TRI_IN(xs)) xs++;
                if (xs >= ix1 && s0 > ix0) {
                    for (xs = s0 - 1; xs >= ix0 && !SW_TRI_IN(xs); xs--) {}
                    if (xs < ix0)
                        xs = ix1;
                    else
                        while (xs > ix0 && SW_TRI_IN(xs - 1)) xs--;
                }
            }
            if (xs >= ix1) {
                s0 = -1;
                continue;
            }
            xe = e0 > xs ? e0 : xs + 1;
            if (xe > ix1) xe = ix1;
            while (xe < ix1 && SW_TRI_IN(xe)) xe++;
            while (xe > xs + 1 && !SW_TRI_IN(xe - 1)) xe--;
            if (r->fanRec) {
                /* The writes a fan keeps, and the count past them. */
                int32_t idx = y * t->w + xs, left = xe - xs;

                for (; left > 0 && r->fanRecN < SW_FAN_MAX_PIX; left--)
                    r->fanRec[r->fanRecN++] = (uint32_t) idx++;
                r->fanRecN += left;
            }
            swApplyFillByteRow(t->rgb + (size_t) y * (size_t) t->w + xs,
                               xe - xs, tab);
            s0 = xs;
            e0 = xe;
        }
#undef SW_TRI_IN
        return;
    }

    for (int32_t y = iy0; y < iy1; y++) {
        int32_t py = (y << 4) + 8;
        int32_t idx = y * t->w + ix0;
        for (int32_t x = ix0; x < ix1; x++) {
            int32_t px = (x << 4) + 8;
            int32_t w0 = (x1 - x2) * (py - y2) - (y1 - y2) * (px - x2);
            int32_t w1 = (x2 - x0) * (py - y0) - (y2 - y0) * (px - x0);
            int32_t w2 = (x0 - x1) * (py - y1) - (y0 - y1) * (px - x1);
            bool inside = positive ? (w0 <= 0 && w1 <= 0 && w2 <= 0) : (w0 >= 0 && w1 >= 0 && w2 >= 0);
            if (inside) {
                if (r->fanRec) {
                    if (r->fanRecN < SW_FAN_MAX_PIX) r->fanRec[r->fanRecN] = (uint32_t) idx;
                    r->fanRecN++;
                }
                swBlendRGB565(r, t, idx, src, alpha, r->blendMode);
            }
            idx++;
        }
    }
}

static void swFillTriangleSolid(SWRenderer* r, float ax, float ay, float bx, float by, float cx, float cy,
                                uint32_t color, uint8_t alpha) {
    SWTarget* t = swCurrentTarget(r);
    if (!t || !t->rgb || alpha == 0) return;

    float p0x, p0y, p1x, p1y, p2x, p2y;
    Matrix4f_transformPoint(&r->drawTransform, ax, ay, &p0x, &p0y);
    Matrix4f_transformPoint(&r->drawTransform, bx, by, &p1x, &p1y);
    Matrix4f_transformPoint(&r->drawTransform, cx, cy, &p2x, &p2y);
    SWFillCorner c0, c1, c2;
    swFillCorner(p0x, p0y, &c0);
    swFillCorner(p1x, p1y, &c1);
    swFillCorner(p2x, p2y, &c2);
    swFillTriangleSolidAt(r, t, &c0, &c1, &c2, color, alpha);
}

/* A solid circle's fan as Renderer_drawEllipseColor would pass its
 * triangles to drawTriangle, with each corner transformed and converted
 * once rather than once per triangle. The corners of a circle depend only
 * on its centre, radii, segment count and the draw transform, so they are
 * kept for the next frame, and with them the pixel writes its triangles
 * made, which a later draw with the same clip and target size repeats in
 * the same order: the snow floor in room_tundra_snowpuzz draws the same
 * 400 circles every frame. A camera move changes only the translation;
 * then the corners are recomputed exactly in integers (swFanMove) and,
 * when they all moved by the same whole pixels, so do the writes. */
#define SW_FAN_CACHE_BITS 8         /* sets */
#define SW_FAN_CACHE_WAYS 4
#define SW_FAN_CACHE_SIZE ((1 << SW_FAN_CACHE_BITS) * SW_FAN_CACHE_WAYS)
#define SW_FAN_CACHE_MAX_N 24

/* A circle's corners under one transform, and the pixel writes its
 * triangles made, in order, for this clip and target size; pixCount -1
 * when not known. pixFree: the corners' box lay inside that clip, so the
 * writes hold for any clip around it. */
struct SWFanShape {
    SWFillCorner centre;
    SWFillCorner rim[SW_FAN_CACHE_MAX_N + 1];
    SWFillCorner lo, hi;            /* the corners' least and greatest */
    int32_t pixKey[6];
    int32_t pixCount;
    bool pixFree;
    uint32_t pix[SW_FAN_MAX_PIX];
};

/* Two shapes: the camera's translation alternates between whole numbers
 * and values just short of them, which round some corners a sixteenth of
 * a pixel apart, and each kind of move then finds its own shape. */
struct SWFanCacheEntry {
    uint32_t key[5];                /* cx, cy, rx, ry bits and n; 0: empty */
    Matrix4f transform;             /* that of shape[cur] */
    /* The room points, centre first, in 2^-17 (swFix17); vfix false when
     * one is not such a multiple. */
    int32_t vx[SW_FAN_CACHE_MAX_N + 2], vy[SW_FAN_CACHE_MAX_N + 2];
    bool vfix;
    struct SWFanShape shape[2];
    uint8_t cur;
    bool other;                     /* shape[!cur] holds corners */
};

static void swFanBounds(struct SWFanShape* f, int32_t n) {
    f->lo = f->hi = f->centre;
    for (int32_t i = 0; n >= i; i++) {
        const SWFillCorner* c = &f->rim[i];

        if (c->x < f->lo.x) f->lo.x = c->x;
        if (c->y < f->lo.y) f->lo.y = c->y;
        if (c->cx < f->lo.cx) f->lo.cx = c->cx;
        if (c->cy < f->lo.cy) f->lo.cy = c->cy;
        if (c->x > f->hi.x) f->hi.x = c->x;
        if (c->y > f->hi.y) f->hi.y = c->y;
        if (c->cx > f->hi.cx) f->hi.cx = c->cx;
        if (c->cy > f->hi.cy) f->hi.cy = c->cy;
    }
}

/* Whether every triangle's pixels, which lie in [lo, hi) of its corners,
 * are inside the clip. */
static bool swFanInside(const SWRenderer* r, const struct SWFanShape* f) {
    return f->lo.cx >= r->clipX0 && f->lo.cy >= r->clipY0 &&
           r->clipX1 >= f->hi.cx && r->clipY1 >= f->hi.cy;
}

/* v as a multiple of 2^-17 below 2^13 in size; false when it is not one. */
static bool swFix17(float v, int32_t* out) {
    uint32_t b, m;
    int32_t e;

    memcpy(&b, &v, 4);
    e = (int32_t) ((b >> 23) & 0xFF);
    if ((b & 0x7FFFFFFF) == 0) {
        *out = 0;
        return true;
    }
    if (e == 0 || e >= 140) return false;
    m = (b & 0x7FFFFF) | 0x800000;
    if (e >= 133) {
        *out = (int32_t) (m << (e - 133));
    } else {
        if (133 - e >= 24 || (m & ((1u << (133 - e)) - 1)) != 0) return false;
        *out = (int32_t) (m >> (133 - e));
    }
    if (b >> 31) *out = -*out;
    return true;
}

/* swFillCorner of each room point v (swFix17) plus the translation t, when
 * the transform is that translation: a corner is then the float sum v + t.
 * A sum is exact when it has at most 24 significant bits, and then so are
 * px * 16 and, from 0.5 on, px - 0.5. False when a sum would round, is
 * below 0.5 or is 512 or more. */
static bool swFix17Corners(const SWRenderer* r, const int32_t* vx, const int32_t* vy,
                           int32_t count, SWFillCorner* c) {
    const float* m = r->drawTransform.m;
    int32_t tx, ty;

    if (m[0] != 1.0f || m[1] != 0.0f || m[4] != 0.0f || m[5] != 1.0f ||
        !swFix17(m[12], &tx) || !swFix17(m[13], &ty))
        return false;
    for (int32_t i = 0; i < count; i++) {
        int32_t sx = vx[i] + tx, sy = vy[i] + ty;

        if (sx < 65536 || sy < 65536 || sx >= 1 << 26 || sy >= 1 << 26 ||
            (sx >= 1 << 24 && (sx & (sx >= 1 << 25 ? 3 : 1)) != 0) ||
            (sy >= 1 << 24 && (sy & (sy >= 1 << 25 ? 3 : 1)) != 0))
            return false;
        c[i].x = sx >> 13;
        c[i].y = sy >> 13;
        c[i].cx = (sx + 65535) >> 17;
        c[i].cy = (sy + 65535) >> 17;
    }
    return true;
}

/* Whether corners c (centre first) are f's moved by dx and dy pixels. */
static bool swFanShifted(const struct SWFanShape* f, const SWFillCorner* c, int32_t n,
                         int32_t* dx, int32_t* dy) {
    *dx = c[0].cx - f->centre.cx;
    *dy = c[0].cy - f->centre.cy;
    for (int32_t i = -1; n >= i; i++) {
        const SWFillCorner* o = i < 0 ? &f->centre : &f->rim[i];

        if (c[i + 1].x != o->x + 16 * *dx || c[i + 1].y != o->y + 16 * *dy ||
            c[i + 1].cx != o->cx + *dx || c[i + 1].cy != o->cy + *dy)
            return false;
    }
    return true;
}

/* Moves e to the current transform when that is a translation the
 * corners follow exactly (swFix17Corners). A shape whose corners all moved
 * by the same whole pixels moves with its pixel writes; otherwise the
 * corners replace the older shape, with no writes. False, with e
 * unchanged, when they cannot follow. */
static bool swFanMove(SWRenderer* r, struct SWFanCacheEntry* e, int32_t n) {
    SWFillCorner c[SW_FAN_CACHE_MAX_N + 2];
    int32_t dx, dy;

    if (!e->vfix || !swFix17Corners(r, e->vx, e->vy, n + 2, c))
        return false;
    e->transform = r->drawTransform;
    for (int32_t k = 0; k < 2; k++) {
        uint8_t v = (uint8_t) (k ? !e->cur : e->cur);
        struct SWFanShape* f = &e->shape[v];

        if ((k && !e->other) || !swFanShifted(f, c, n, &dx, &dy))
            continue;
        f->centre = c[0];
        memcpy(f->rim, &c[1], (size_t) (n + 1) * sizeof(SWFillCorner));
        f->lo.x += 16 * dx; f->lo.y += 16 * dy; f->lo.cx += dx; f->lo.cy += dy;
        f->hi.x += 16 * dx; f->hi.y += 16 * dy; f->hi.cx += dx; f->hi.cy += dy;
        if (f->pixCount >= 0 && f->pixFree) {
            uint32_t off = (uint32_t) (dy * f->pixKey[4] + dx);

            for (int32_t i = 0; i < f->pixCount; i++)
                f->pix[i] += off;
        } else {
            f->pixCount = -1;
        }
        e->cur = v;
        return true;
    }

    struct SWFanShape* f = &e->shape[!e->cur];

    f->centre = c[0];
    memcpy(f->rim, &c[1], (size_t) (n + 1) * sizeof(SWFillCorner));
    swFanBounds(f, n);
    f->pixCount = -1;
    e->cur = (uint8_t) !e->cur;
    e->other = true;
    return true;
}

/* Whether a fan centred on screen point (px, py) misses the clip. Its
 * corners lie within |m0| rx + |m4| ry across and |m1| rx + |m5| ry down of
 * the centre, and the float rounding of both, under 2^-20 of the largest
 * magnitude in the sums, stays within the pixel added to each. */
static bool swFanOutside(const SWRenderer* r, float px, float py, float cx, float cy,
                         float rx, float ry) {
    const float* m = r->drawTransform.m;
    float ax = fabsf(rx), ay = fabsf(ry);
    float span = fabsf(cx) + fabsf(cy) + ax + ay;
    float hx = fabsf(m[0]) * ax + fabsf(m[4]) * ay + 1.0f +
               ((fabsf(m[0]) + fabsf(m[4])) * span + fabsf(m[12])) * (1.0f / 1048576.0f);
    float hy = fabsf(m[1]) * ax + fabsf(m[5]) * ay + 1.0f +
               ((fabsf(m[1]) + fabsf(m[5])) * span + fabsf(m[13])) * (1.0f / 1048576.0f);

    return px + hx <= (float) r->clipX0 || px - hx >= (float) r->clipX1 ||
           py + hy <= (float) r->clipY0 || py - hy >= (float) r->clipY1;
}

/* Every such circle is a fan within the box's half-size plus r of the
 * box's centre, so the fan test of that larger ellipse covers them all. */
static bool swCirclesOffClip(Renderer* renderer, float x0, float y0, float x1, float y1,
                             float r) {
    SWRenderer* sw = swRenderer(renderer);
    float cx = (x0 + x1) * 0.5f, cy = (y0 + y1) * 0.5f, px, py;

    Matrix4f_transformPoint(&sw->drawTransform, cx, cy, &px, &py);
    return swFanOutside(sw, px, py, cx, cy, (x1 - x0) * 0.5f + r, (y1 - y0) * 0.5f + r);
}

/* Whether two transforms hold the same bits, word by word. */
static bool swSameTransform(const Matrix4f* a, const Matrix4f* b) {
    const uint32_t* p = (const uint32_t*) a->m;
    const uint32_t* q = (const uint32_t*) b->m;

    for (int32_t i = 0; i < 16; i++)
        if (p[i] != q[i]) return false;
    return true;
}

static void swFillFan(Renderer* renderer, float cx, float cy, float rx, float ry,
                      int32_t n, uint32_t color, float alpha) {
    SWRenderer* r = swRenderer(renderer);
    struct SWFanCacheEntry* e = NULL;
    struct SWFanCacheEntry* hit = NULL;
    struct SWFanShape* f = NULL;
    SWFillCorner centre, rimBuf[65];
    const SWFillCorner* rim = rimBuf;
    uint32_t key[5];

    uint32_t abits;
    uint8_t a;

    memcpy(&abits, &alpha, 4);
    if (abits != r->fanAlphaBits) {
        r->fanAlphaBits = abits;
        r->fanAlpha = swAlphaByte(alpha);
    }
    a = r->fanAlpha;
    if (a == 0) return;
    memcpy(&key[0], &cx, 4);
    memcpy(&key[1], &cy, 4);
    memcpy(&key[2], &rx, 4);
    memcpy(&key[3], &ry, 4);
    key[4] = (uint32_t) n;
    if (n <= SW_FAN_CACHE_MAX_N) {
        if (!r->fanCache)
            r->fanCache = calloc(SW_FAN_CACHE_SIZE, sizeof(*r->fanCache));
        if (r->fanCache) {
            /* Whole-number coordinates leave a float's low bits zero, so
             * the slot comes from the top of a multiplied hash. */
            uint32_t h = key[0] ^ (key[1] >> 9 | key[1] << 23) ^ key[2] ^
                         key[3] ^ key[4];
            struct SWFanCacheEntry* set = &r->fanCache[
                ((h * 0x9E3779B1u) >> (32 - SW_FAN_CACHE_BITS)) * SW_FAN_CACHE_WAYS];
            struct SWFanCacheEntry* same = NULL;

            for (int32_t w = 0; w < SW_FAN_CACHE_WAYS; w++) {
                if (memcmp(set[w].key, key, sizeof(key)) == 0) {
                    if (swSameTransform(&set[w].transform, &r->drawTransform)) {
                        hit = &set[w];
                        break;
                    }
                    if (!same) same = &set[w];
                }
                if (!e && set[w].key[4] == 0) e = &set[w];
            }
            if (!hit && same && swFanMove(r, same, n)) hit = same;
            if (!hit && !e) e = &set[r->fanVictim++ % SW_FAN_CACHE_WAYS];
        }
    }
    if (hit) {
        SWTarget* t = swCurrentTarget(r);
        if (!t || !t->rgb) return;
        int32_t pixKey[6] = { r->clipX0, r->clipY0, r->clipX1, r->clipY1, t->w, t->h };

        f = &hit->shape[hit->cur];
        if (f->hi.cx <= r->clipX0 || f->hi.cy <= r->clipY0 ||
            f->lo.cx >= r->clipX1 || f->lo.cy >= r->clipY1)
            return;
        if (f->pixCount >= 0 && f->pixKey[4] == t->w && f->pixKey[5] == t->h &&
            (f->pixFree ? swFanInside(r, f)
                        : memcmp(f->pixKey, pixKey, sizeof(pixKey)) == 0)) {
            uint16_t src = swRGB565FromBGR(color);
            if (r->fogEnabled) src = r->fogRGB;
            if (swSolidBlendPlain(r, t, a)) {
                const uint8_t* tab = swSolidBlendTab(src, a);
                uint16_t* rgb = t->rgb;

                for (int32_t i = 0; i < f->pixCount; i++) {
                    uint16_t* p = rgb + f->pix[i];
                    uint32_t d = *p;

                    *p = (uint16_t) ((uint32_t) tab[d >> 11] << 11 |
                                     (uint32_t) tab[32 + ((d >> 5) & 63)]
                                         << 5 |
                                     tab[96 + (d & 31)]);
                }
                return;
            }
            for (int32_t i = 0; i < f->pixCount; i++)
                swBlendRGB565(r, t, (int32_t) f->pix[i], src, a, r->blendMode);
            return;
        }
        centre = f->centre;
        rim = f->rim;
    } else {
        float px, py, x[65], y[65];
        int32_t vx[66], vy[66];
        SWFillCorner c[66];
        bool fix;

        Matrix4f_transformPoint(&r->drawTransform, cx, cy, &px, &py);
        if (swFanOutside(r, px, py, cx, cy, rx, ry)) return;
        fix = swFix17(cx, &vx[0]) && swFix17(cy, &vy[0]);
        if (key[2] != r->fanRimKey[0] || key[3] != r->fanRimKey[1] ||
            (uint32_t) n != r->fanRimKey[2]) {
            for (int32_t i = 1; n >= i; i++) {
                r->fanRimX[i] = rx * renderer->circleCos[i];
                r->fanRimY[i] = ry * renderer->circleSin[i];
            }
            r->fanRimKey[0] = key[2];
            r->fanRimKey[1] = key[3];
            r->fanRimKey[2] = (uint32_t) n;
        }
        for (int32_t i = 0; n >= i; i++) {
            x[i] = i ? cx + r->fanRimX[i] : cx + rx;
            y[i] = i ? cy + r->fanRimY[i] : cy;
            fix = fix && swFix17(x[i], &vx[i + 1]) && swFix17(y[i], &vy[i + 1]);
        }
        if (fix && swFix17Corners(r, vx, vy, n + 2, c)) {
            centre = c[0];
            memcpy(rimBuf, &c[1], (size_t) (n + 1) * sizeof(SWFillCorner));
        } else {
            swFillCorner(px, py, &centre);
            for (int32_t i = 0; n >= i; i++) {
                Matrix4f_transformPoint(&r->drawTransform, x[i], y[i], &px, &py);
                swFillCorner(px, py, &rimBuf[i]);
            }
        }
        if (e) {
            e->vfix = fix;
            if (fix) {
                memcpy(e->vx, vx, (size_t) (n + 2) * sizeof(int32_t));
                memcpy(e->vy, vy, (size_t) (n + 2) * sizeof(int32_t));
            }
            memcpy(e->key, key, sizeof(key));
            e->transform = r->drawTransform;
            e->cur = 0;
            e->other = false;
            f = &e->shape[0];
            f->centre = centre;
            memcpy(f->rim, rimBuf, (size_t) (n + 1) * sizeof(SWFillCorner));
            swFanBounds(f, n);
        }
    }

    SWTarget* t = NULL;

    if (f) {
        f->pixCount = -1;
        r->fanRec = f->pix;
        r->fanRecN = 0;
    }
    for (int32_t i = 1; n >= i; i++) {
        t = swCurrentTarget(r);
        if (!t || !t->rgb) break;
        swFillTriangleSolidAt(r, t, &centre, &rim[i - 1], &rim[i], color, a);
    }
    r->fanRec = NULL;
    if (f && t && t->rgb && r->fanRecN <= SW_FAN_MAX_PIX) {
        int32_t pixKey[6] = { r->clipX0, r->clipY0, r->clipX1, r->clipY1, t->w, t->h };

        memcpy(f->pixKey, pixKey, sizeof(pixKey));
        f->pixCount = r->fanRecN;
        f->pixFree = swFanInside(r, f);
    }
}

/* floor(n / m) for m > 0, as n steps by dn: the quotient and remainder
 * carried, no division after the first. */
typedef struct {
    int64_t q, r, dq, dr, m;
} SWFloorStep;

static void swFloorInit(SWFloorStep* s, int64_t n, int64_t m, int64_t dn) {
    s->m = m;
    s->q = n / m;
    s->r = n % m;
    if (s->r < 0) { s->r += m; s->q--; }
    s->dq = dn / m;
    s->dr = dn % m;
    if (s->dr < 0) { s->dr += m; s->dq--; }
}

static inline void swFloorStep(SWFloorStep* s) {
    s->q += s->dq;
    s->r += s->dr;
    if (s->r >= s->m) { s->r -= s->m; s->q++; }
}

/* C's truncating n / d, for d != 0, as n steps by dn: a floor step of
 * the same sign-adjusted quotient, rounded toward zero. */
typedef struct {
    SWFloorStep f;
    int64_t n, dn;
} SWTruncStep;

static void swTruncInit(SWTruncStep* s, int64_t n, int64_t dn, int64_t d) {
    if (d < 0) { n = -n; dn = -dn; d = -d; }
    s->n = n;
    s->dn = dn;
    swFloorInit(&s->f, n, d, dn);
}

static inline int64_t swTruncValue(const SWTruncStep* s) {
    return s->f.q + (s->n < 0 && s->f.r != 0 ? 1 : 0);
}

static inline void swTruncStep(SWTruncStep* s) {
    s->n += s->dn;
    swFloorStep(&s->f);
}

/* The same steps in 32 bits, half the work on the player, for a triangle
 * whose values fit, as they do for any on-screen size. With m > 0 a floor
 * quotient is negative exactly when its numerator is, so a truncating step
 * needs no numerator. */
typedef struct {
    int32_t q, r, dq, dr, m;
} SWFloorStep32;

#define SW_STEP32_LIMIT ((int64_t) 1 << 29)

static bool swFloorTo32(const SWFloorStep* s, int32_t rows, SWFloorStep32* o) {
    int64_t span = s->dq * (int64_t) rows;

    if (s->m >= SW_STEP32_LIMIT || s->q >= SW_STEP32_LIMIT ||
        -s->q >= SW_STEP32_LIMIT || span >= SW_STEP32_LIMIT ||
        -span >= SW_STEP32_LIMIT)
        return false;
    o->q = (int32_t) s->q;
    o->r = (int32_t) s->r;
    o->dq = (int32_t) s->dq;
    o->dr = (int32_t) s->dr;
    o->m = (int32_t) s->m;
    return true;
}

static inline void swFloorStep32(SWFloorStep32* s) {
    s->q += s->dq;
    s->r += s->dr;
    if (s->r >= s->m) { s->r -= s->m; s->q++; }
}

static inline int32_t swTrunc32(const SWFloorStep32* s) {
    return s->q + (s->q < 0 && s->r != 0 ? 1 : 0);
}

/* The gradient triangle's rows in 32 bits, each stepper in a local of its
 * own: from arrays, a row's few covered pixels cost several times their
 * steps in loads and stores. A flat edge (kind 0) steps q only and covers
 * nothing while q < 0. */
#define SW_GRAD_EDGE(k, q, r, dq, dr, m, xs, xe, none)                      \
    do {                                                                    \
        if ((k) > 0) { if ((q) + 1 < (xe)) (xe) = (q) + 1; }                \
        else if ((k) < 0) { if (-(q) > (xs)) (xs) = -(q); }                 \
        else if ((q) < 0) (none) = true;                                    \
    } while (0)
#define SW_GRAD_STEP(q, r, dq, dr, m)                                       \
    do {                                                                    \
        (q) += (dq);                                                        \
        (r) += (dr);                                                        \
        if ((r) >= (m)) { (r) -= (m); (q)++; }                              \
    } while (0)

/* A covered row's pixels, the colour steppers first brought down to row
 * y, which keeps them out of the row loop's registers. */
typedef struct {
    SWFloorStep32 c[3];
    int32_t y;
} SWGradColour;

/* Gradient triangles that repeat, as Muffet's web strands do every frame,
 * moved only by whole pixels as the view scrolls: each one's covered
 * pixels and colours are recorded once, relative to its first corner's
 * pixel, and blended from that list after. The key is everything the
 * rasterizer reads, relative to that pixel: the corners in 28.4 fixed
 * point, the corner's fraction, the pixel box and the colours. Only
 * triangles wholly inside the clip, at non-negative coordinates, are kept,
 * so clipping and truncation toward zero cannot tell two positions apart. */
#define SW_TRI_ENTRIES 96
#define SW_TRI_PIX 384
typedef struct {
    int32_t k[15];              /* k[14]: 0 relative key, 1 absolute */
    uint32_t c[3];
} SWTriKey;
typedef struct {
    SWTriKey key;
    uint32_t hash;
    int32_t count;              /* -1: unused; past SW_TRI_PIX: too big */
    int16_t dx[SW_TRI_PIX], dy[SW_TRI_PIX];
    uint16_t src[SW_TRI_PIX];
} SWTriEntry;
static SWTriEntry s_tri[SW_TRI_ENTRIES];
static int32_t s_triNext;
static bool s_triInit;
/* The entry being recorded and its anchor pixel; the rasterizer records
 * instead of blending while it is set. */
static SWTriEntry* s_triRec;
static int32_t s_triAx, s_triAy;

static uint32_t swTriHash(const SWTriKey* k) {
    uint32_t h = 2166136261u;

    for (int i = 0; i < 15; i++) h = (h ^ (uint32_t) k->k[i]) * 16777619u;
    for (int i = 0; i < 3; i++) h = (h ^ k->c[i]) * 16777619u;
    return h;
}

static void swTriRecord(int32_t x, int32_t y, int32_t cr, int32_t cg,
                        int32_t cb) {
    SWTriEntry* e = s_triRec;

    if (e->count < SW_TRI_PIX) {
        if (cr < 0) cr = 0; else if (cr > 255) cr = 255;
        if (cg < 0) cg = 0; else if (cg > 255) cg = 255;
        if (cb < 0) cb = 0; else if (cb > 255) cb = 255;
        e->dx[e->count] = (int16_t) (x - s_triAx);
        e->dy[e->count] = (int16_t) (y - s_triAy);
        e->src[e->count] = swPack(cr >> 3, cg >> 2, cb >> 3);
    }
    e->count++;
}

static __attribute__((noinline)) void swGradientSpan(
    SWRenderer* r, SWTarget* t, SWGradColour* col, int32_t y, int32_t xs,
    int32_t xe, int32_t ix0, int32_t crX, int32_t cgX, int32_t cbX,
    uint8_t alpha, bool plain) {
    int32_t k = y - col->y, idx = y * t->w + xs, rr, gg, bb;

    for (; k > 0; k--) {
        swFloorStep32(&col->c[0]);
        swFloorStep32(&col->c[1]);
        swFloorStep32(&col->c[2]);
    }
    col->y = y;
    /* The offset can pass 32 bits on a thin triangle; the colour it lands
     * on cannot. */
    rr = (int32_t) (swTrunc32(&col->c[0]) + (int64_t) crX * (xs - ix0));
    gg = (int32_t) (swTrunc32(&col->c[1]) + (int64_t) cgX * (xs - ix0));
    bb = (int32_t) (swTrunc32(&col->c[2]) + (int64_t) cbX * (xs - ix0));
    if (s_triRec != NULL) {
        for (int32_t x = xs; x < xe; x++) {
            swTriRecord(x, y, rr >> 16, gg >> 16, bb >> 16);
            rr += crX;
            gg += cgX;
            bb += cbX;
        }
        return;
    }
    if (plain) {
        /* swBlendColor's normal blend with its state checks made once
         * (swGradientPlain). */
        uint32_t a = alpha, invA = 255u - a;
        uint16_t* p = t->rgb + idx;
        uint8_t* pa = t->alpha ? t->alpha + idx : NULL;

        for (int32_t x = xs; x < xe; x++, p++) {
            int32_t cr = rr >> 16, cg = gg >> 16, cb = bb >> 16;
            uint16_t d = *p;

            if (cr < 0) cr = 0; else if (cr > 255) cr = 255;
            if (cg < 0) cg = 0; else if (cg > 255) cg = 255;
            if (cb < 0) cb = 0; else if (cb > 255) cb = 255;
            *p = swPack(
                (int32_t) swDiv255((uint32_t) (cr >> 3) * a +
                                   ((d >> 11) & 31) * invA),
                (int32_t) swDiv255((uint32_t) (cg >> 2) * a +
                                   ((d >> 5) & 63) * invA),
                (int32_t) swDiv255((uint32_t) (cb >> 3) * a +
                                   (d & 31) * invA));
            if (pa) {
                uint32_t oa = a + swDiv255((uint32_t) *pa * invA);

                *pa++ = (uint8_t) (oa > 255 ? 255 : oa);
            }
            rr += crX;
            gg += cgX;
            bb += cbX;
        }
        return;
    }
    for (int32_t x = xs; x < xe; x++) {
        swBlendColor(r, t, idx, rr >> 16, gg >> 16, bb >> 16, alpha);
        rr += crX;
        gg += cgX;
        bb += cbX;
        idx++;
    }
}

/* Whether swBlendColor at this alpha is the plain normal blend: blending
 * on in normal mode, every channel written, no fog or alpha test. */
static bool swGradientPlain(const SWRenderer* r, uint8_t alpha) {
    return alpha != 0 && r->blendEnabled && r->blendMode == bm_normal &&
           !r->fogEnabled && !r->alphaTestEnabled && r->colorWriteR &&
           r->colorWriteG && r->colorWriteB && r->colorWriteA;
}

static __attribute__((noinline)) void swGradientRows32(
    SWRenderer* r, SWTarget* t, int32_t iy0, int32_t iy1, int32_t ix0,
    int32_t ix1, const SWFloorStep32 l[3], const int8_t kind[3],
    const SWFloorStep32 c[3], int32_t crX, int32_t cgX, int32_t cbX,
    uint8_t alpha) {
    const int32_t k0 = kind[0], k1 = kind[1], k2 = kind[2];
    int32_t q0 = l[0].q, r0 = l[0].r, dq0 = l[0].dq, dr0 = l[0].dr, m0 = l[0].m;
    int32_t q1 = l[1].q, r1 = l[1].r, dq1 = l[1].dq, dr1 = l[1].dr, m1 = l[1].m;
    int32_t q2 = l[2].q, r2 = l[2].r, dq2 = l[2].dq, dr2 = l[2].dr, m2 = l[2].m;
    SWGradColour col;
    bool plain = swGradientPlain(r, alpha);

    col.c[0] = c[0];
    col.c[1] = c[1];
    col.c[2] = c[2];
    col.y = iy0;
    for (int32_t y = iy0; y < iy1; y++) {
        int32_t xs = ix0, xe = ix1;
        bool none = false;

        SW_GRAD_EDGE(k0, q0, r0, dq0, dr0, m0, xs, xe, none);
        SW_GRAD_EDGE(k1, q1, r1, dq1, dr1, m1, xs, xe, none);
        SW_GRAD_EDGE(k2, q2, r2, dq2, dr2, m2, xs, xe, none);
        if (!none && xs < xe)
            swGradientSpan(r, t, &col, y, xs, xe, ix0, crX, cgX, cbX, alpha,
                           plain);
        SW_GRAD_STEP(q0, r0, dq0, dr0, m0);
        SW_GRAD_STEP(q1, r1, dq1, dr1, m1);
        SW_GRAD_STEP(q2, r2, dq2, dr2, m2);
    }
}
#undef SW_GRAD_EDGE
#undef SW_GRAD_STEP

static void swFillTriangleGradientRaster(SWRenderer* r, SWTarget* t, float ax, float ay, float bx, float by, float cx, float cy,
                                         uint32_t c1, uint32_t c2, uint32_t c3, uint8_t alpha, bool cache) {

    float p0x, p0y, p1x, p1y, p2x, p2y;
    Matrix4f_transformPoint(&r->drawTransform, ax, ay, &p0x, &p0y);
    Matrix4f_transformPoint(&r->drawTransform, bx, by, &p1x, &p1y);
    Matrix4f_transformPoint(&r->drawTransform, cx, cy, &p2x, &p2y);

    int32_t x0 = (int32_t)(p0x * 16.0f), y0 = (int32_t)(p0y * 16.0f);
    int32_t x1 = (int32_t)(p1x * 16.0f), y1 = (int32_t)(p1y * 16.0f);
    int32_t x2 = (int32_t)(p2x * 16.0f), y2 = (int32_t)(p2y * 16.0f);
    int32_t area = (x1 - x0) * (y2 - y0) - (y1 - y0) * (x2 - x0);
    if (area == 0) return;

    float fminX = p0x < p1x ? p0x : p1x;
    if (p2x < fminX) fminX = p2x;
    float fmaxX = p0x > p1x ? p0x : p1x;
    if (p2x > fmaxX) fmaxX = p2x;
    float fminY = p0y < p1y ? p0y : p1y;
    if (p2y < fminY) fminY = p2y;
    float fmaxY = p0y > p1y ? p0y : p1y;
    if (p2y > fmaxY) fmaxY = p2y;

    int32_t ix0 = (int32_t) ceilf(fminX - 0.5f);
    int32_t ix1 = (int32_t) ceilf(fmaxX - 0.5f);
    int32_t iy0 = (int32_t) ceilf(fminY - 0.5f);
    int32_t iy1 = (int32_t) ceilf(fmaxY - 0.5f);
    if (cache && ix1 > r->clipX0 && iy1 > r->clipY0 && ix0 < r->clipX1 &&
        iy0 < r->clipY1 && ix1 > ix0 && iy1 > iy0) {
        SWTriKey key;
        uint32_t h;

        memset(&key, 0, sizeof(key));
        if (x0 >= 0 && y0 >= 0 && x1 >= 0 && y1 >= 0 && x2 >= 0 &&
            y2 >= 0 && ix0 >= r->clipX0 && iy0 >= r->clipY0 &&
            ix1 <= r->clipX1 && iy1 <= r->clipY1) {
            key.k[0] = x1 - x0; key.k[1] = y1 - y0;
            key.k[2] = x2 - x0; key.k[3] = y2 - y0;
            key.k[4] = x0 & 15; key.k[5] = y0 & 15;
            key.k[6] = ix0 - (x0 >> 4); key.k[7] = iy0 - (y0 >> 4);
            key.k[8] = ix1 - (x0 >> 4); key.k[9] = iy1 - (y0 >> 4);
            s_triAx = x0 >> 4;
            s_triAy = y0 >> 4;
        } else {
            /* Clipped, or past the left or top edge: kept where it is, so
             * it repeats only while the view holds still. */
            key.k[0] = x0; key.k[1] = y0; key.k[2] = x1; key.k[3] = y1;
            key.k[4] = x2; key.k[5] = y2;
            key.k[6] = ix0; key.k[7] = iy0; key.k[8] = ix1; key.k[9] = iy1;
            key.k[10] = r->clipX0; key.k[11] = r->clipY0;
            key.k[12] = r->clipX1; key.k[13] = r->clipY1;
            key.k[14] = 1;
            s_triAx = 0;
            s_triAy = 0;
        }
        key.c[0] = c1; key.c[1] = c2; key.c[2] = c3;
        h = swTriHash(&key);
        if (!s_triInit) {
            for (int i = 0; i < SW_TRI_ENTRIES; i++) s_tri[i].count = -1;
            s_triInit = true;
        }
        for (int i = 0; i < SW_TRI_ENTRIES; i++) {
            if (s_tri[i].count >= 0 && s_tri[i].hash == h &&
                memcmp(&s_tri[i].key, &key, sizeof(key)) == 0) {
                s_triRec = &s_tri[i];
                return;
            }
        }
        s_triRec = &s_tri[s_triNext];
        s_triNext = (s_triNext + 1) % SW_TRI_ENTRIES;
        s_triRec->key = key;
        s_triRec->hash = h;
        s_triRec->count = 0;
        /* Recorded below; the caller blends the list. */
    }
    if (ix0 < r->clipX0) ix0 = r->clipX0;
    if (iy0 < r->clipY0) iy0 = r->clipY0;
    if (ix1 > r->clipX1) ix1 = r->clipX1;
    if (iy1 > r->clipY1) iy1 = r->clipY1;
    if (ix1 <= ix0 || iy1 <= iy0) return;

    int32_t cr[3] = { (int32_t) BGR_R(c1), (int32_t) BGR_R(c2), (int32_t) BGR_R(c3) };
    int32_t cg[3] = { (int32_t) BGR_G(c1), (int32_t) BGR_G(c2), (int32_t) BGR_G(c3) };
    int32_t cb[3] = { (int32_t) BGR_B(c1), (int32_t) BGR_B(c2), (int32_t) BGR_B(c3) };

    // Gradients of the barycentric weights (see the edge functions below).
    float g0x = (float)(y1 - y2), g0y = (float)(x2 - x1);
    float g1x = (float)(y2 - y0), g1y = (float)(x0 - x2);
    float g2x = (float)(y0 - y1), g2y = (float)(x1 - x0);
    float invArea = 1.0f / (float) area;

    int32_t px = (ix0 << 4) + 8;
    int32_t py = (iy0 << 4) + 8;
    int32_t w0 = (x1 - x2) * (py - y2) - (y1 - y2) * (px - x2);
    int32_t w1 = (x2 - x0) * (py - y0) - (y2 - y0) * (px - x0);
    int32_t w2 = (x0 - x1) * (py - y1) - (y0 - y1) * (px - x1);

    int64_t crBase = ((int64_t) cr[0] * w0 + (int64_t) cr[1] * w1 + (int64_t) cr[2] * w2) * 65536 / area;
    int64_t cgBase = ((int64_t) cg[0] * w0 + (int64_t) cg[1] * w1 + (int64_t) cg[2] * w2) * 65536 / area;
    int64_t cbBase = ((int64_t) cb[0] * w0 + (int64_t) cb[1] * w1 + (int64_t) cb[2] * w2) * 65536 / area;
    /* Vertex i's weight is its edge function over -area (the edge function
     * is -area at its own vertex), so a pixel to the right adds 16 * g / area
     * of it: g per 28.4 unit, sixteen units a pixel. */
    int32_t crX = (int32_t)((cr[0] * g0x + cr[1] * g1x + cr[2] * g2x) * invArea * 1048576.0f);
    int32_t cgX = (int32_t)((cg[0] * g0x + cg[1] * g1x + cg[2] * g2x) * invArea * 1048576.0f);
    int32_t cbX = (int32_t)((cb[0] * g0x + cb[1] * g1x + cb[2] * g2x) * invArea * 1048576.0f);
    int32_t crY = (int32_t)((cr[0] * g0y + cr[1] * g1y + cr[2] * g2y) * invArea * 65536.0f);
    int32_t cgY = (int32_t)((cg[0] * g0y + cg[1] * g1y + cg[2] * g2y) * invArea * 65536.0f);
    int32_t cbY = (int32_t)((cb[0] * g0y + cb[1] * g1y + cb[2] * g2y) * invArea * 65536.0f);

    bool positive = area > 0;
    int32_t py2 = (iy0 << 4) + 8;
    (void) crBase; (void) cgBase; (void) cbBase;
    (void) crY; (void) cgY; (void) cbY;
    (void) w0; (void) w1; (void) w2;

    /* A row's covered pixels, from each edge's limit stepped down the rows
     * instead of each pixel of the box tested: a long thin line, as a web
     * strand is, covers a sliver of its box. Edge i at pixel centre pxx is
     * K - D * pxx; the limit is a floor division, stepped exactly. */
    SWFloorStep lim[3];
    int8_t limKind[3];          /* +1 upper bound, -1 lower bound, 0 none */
    int64_t flatK[3], flatDk[3];
    {
        const int32_t ex[3] = { x1 - x2, x2 - x0, x0 - x1 };
        const int32_t ey[3] = { y1 - y2, y2 - y0, y0 - y1 };
        const int32_t qx[3] = { x2, x0, x1 };
        const int32_t qy[3] = { y2, y0, y1 };

        for (int i = 0; i < 3; i++) {
            int64_t k = (int64_t) ex[i] * (py2 - qy[i]) + (int64_t) ey[i] * qx[i]
                        - 8 * (int64_t) ey[i];
            int64_t m = 16 * (int64_t) ey[i];
            int64_t dk = 16 * (int64_t) ex[i];

            /* Inside, each edge function has the opposite sign to the
             * area: covered where k - m * x >= 0 after this. */
            if (positive) { k = -k; m = -m; dk = -dk; }
            if (m > 0) {
                limKind[i] = 1;
                swFloorInit(&lim[i], k, m, dk);
            } else if (m < 0) {
                /* k + |m| x >= 0: x >= ceil(-k / |m|) = -floor(k / |m|) */
                limKind[i] = -1;
                swFloorInit(&lim[i], k, -m, dk);
            } else {
                limKind[i] = 0;
                flatK[i] = k;
                flatDk[i] = dk;
            }
        }
    }
    /* The colour at the row's first box pixel, a truncated division of a
     * numerator that steps by the same amount each row. */
    SWTruncStep colR, colG, colB;
    {
        int64_t ww0 = (int64_t) (x1 - x2) * (py2 - y2) - (int64_t) (y1 - y2) * (px - x2);
        int64_t ww1 = (int64_t) (x2 - x0) * (py2 - y0) - (int64_t) (y2 - y0) * (px - x0);
        int64_t ww2 = (int64_t) (x0 - x1) * (py2 - y1) - (int64_t) (y0 - y1) * (px - x1);
        int64_t d0 = 16 * (int64_t) (x1 - x2), d1 = 16 * (int64_t) (x2 - x0);
        int64_t d2 = 16 * (int64_t) (x0 - x1);

        swTruncInit(&colR, ((int64_t) cr[0] * ww0 + (int64_t) cr[1] * ww1 + (int64_t) cr[2] * ww2) * 65536,
                    ((int64_t) cr[0] * d0 + (int64_t) cr[1] * d1 + (int64_t) cr[2] * d2) * 65536, -(int64_t) area);
        swTruncInit(&colG, ((int64_t) cg[0] * ww0 + (int64_t) cg[1] * ww1 + (int64_t) cg[2] * ww2) * 65536,
                    ((int64_t) cg[0] * d0 + (int64_t) cg[1] * d1 + (int64_t) cg[2] * d2) * 65536, -(int64_t) area);
        swTruncInit(&colB, ((int64_t) cb[0] * ww0 + (int64_t) cb[1] * ww1 + (int64_t) cb[2] * ww2) * 65536,
                    ((int64_t) cb[0] * d0 + (int64_t) cb[1] * d1 + (int64_t) cb[2] * d2) * 65536, -(int64_t) area);
    }

    {
        SWFloorStep32 l32[3], c32[3];
        int32_t fk32[3] = { 0, 0, 0 }, fd32[3] = { 0, 0, 0 };
        int32_t rows = iy1 - iy0;
        bool small = swFloorTo32(&colR.f, rows, &c32[0]) &&
                     swFloorTo32(&colG.f, rows, &c32[1]) &&
                     swFloorTo32(&colB.f, rows, &c32[2]);

        for (int i = 0; small && i < 3; i++) {
            if (limKind[i] != 0) {
                small = swFloorTo32(&lim[i], rows, &l32[i]);
            } else {
                int64_t span = flatDk[i] * (int64_t) rows;

                small = flatK[i] < SW_STEP32_LIMIT && -flatK[i] < SW_STEP32_LIMIT &&
                        span < SW_STEP32_LIMIT && -span < SW_STEP32_LIMIT;
                fk32[i] = (int32_t) flatK[i];
                fd32[i] = (int32_t) flatDk[i];
                /* A flat edge as a stepper whose remainder never wraps. */
                l32[i].q = fk32[i];
                l32[i].dq = fd32[i];
                l32[i].r = 0;
                l32[i].dr = 0;
                l32[i].m = 1;
            }
        }
        if (small) {
            swGradientRows32(r, t, iy0, iy1, ix0, ix1, l32, limKind, c32,
                             crX, cgX, cbX, alpha);
            return;
        }
    }
    for (int32_t y = iy0; y < iy1; y++) {
        int32_t xs = ix0, xe = ix1;    /* covered: [xs, xe) */
        bool none = false;

        for (int i = 0; i < 3; i++) {
            if (limKind[i] > 0) {
                if (lim[i].q + 1 < xe) xe = (int32_t) (lim[i].q + 1);
            } else if (limKind[i] < 0) {
                if (-lim[i].q > xs) xs = (int32_t) -lim[i].q;
            } else if (flatK[i] < 0) {
                none = true;
            }
        }
        if (!none && xs < xe) {
            int32_t idx = y * t->w + xs;
            int64_t rr = swTruncValue(&colR) + (int64_t) crX * (xs - ix0);
            int64_t gg = swTruncValue(&colG) + (int64_t) cgX * (xs - ix0);
            int64_t bb = swTruncValue(&colB) + (int64_t) cbX * (xs - ix0);

            for (int32_t x = xs; x < xe; x++) {
                if (s_triRec != NULL)
                    swTriRecord(x, y, (int32_t) (rr >> 16), (int32_t) (gg >> 16),
                                (int32_t) (bb >> 16));
                else
                    swBlendColor(r, t, idx, (int32_t) (rr >> 16), (int32_t) (gg >> 16),
                                 (int32_t) (bb >> 16), alpha);
                rr += crX;
                gg += cgX;
                bb += cbX;
                idx++;
            }
        }
        for (int i = 0; i < 3; i++) {
            if (limKind[i] != 0) swFloorStep(&lim[i]);
            else flatK[i] += flatDk[i];
        }
        swTruncStep(&colR);
        swTruncStep(&colG);
        swTruncStep(&colB);
    }
}

/* Blends a recorded triangle at anchor (ax, ay): swGradientSpan's two
 * blends, in the order the rows were recorded. */
static void swTriBlend(SWRenderer* r, SWTarget* t, const SWTriEntry* e,
                       int32_t ax, int32_t ay, uint8_t alpha) {
    int32_t w = t->w;

    if (swGradientPlain(r, alpha)) {
        uint32_t a = alpha, invA = 255u - a;

        for (int32_t i = 0; i < e->count; i++) {
            int32_t idx = (ay + e->dy[i]) * w + ax + e->dx[i];
            uint16_t* p = t->rgb + idx;
            uint32_t sc = e->src[i];
            uint16_t d = *p;

            *p = swPack(
                (int32_t) swDiv255((sc >> 11) * a + ((d >> 11) & 31) * invA),
                (int32_t) swDiv255(((sc >> 5) & 63) * a +
                                   ((d >> 5) & 63) * invA),
                (int32_t) swDiv255((sc & 31) * a + (d & 31) * invA));
            if (t->alpha) {
                uint32_t oa = a + swDiv255((uint32_t) t->alpha[idx] * invA);

                t->alpha[idx] = (uint8_t) (oa > 255 ? 255 : oa);
            }
        }
        return;
    }
    if (r->alphaTestEnabled && alpha <= r->alphaTestRef) return;
    for (int32_t i = 0; i < e->count; i++) {
        int32_t idx = (ay + e->dy[i]) * w + ax + e->dx[i];

        swBlendRGB565(r, t, idx, r->fogEnabled ? r->fogRGB : e->src[i],
                      alpha, r->blendMode);
    }
}

static void swFillTriangleGradient(SWRenderer* r, float ax, float ay, float bx, float by, float cx, float cy,
                                   uint32_t c1, uint32_t c2, uint32_t c3, uint8_t alpha) {
    SWTarget* t = swCurrentTarget(r);
    SWTriEntry* e;

    if (!t || !t->rgb || alpha == 0) return;
    s_triRec = NULL;
    swFillTriangleGradientRaster(r, t, ax, ay, bx, by, cx, cy, c1, c2, c3,
                                 alpha, true);
    e = s_triRec;
    s_triRec = NULL;
    if (e == NULL) return;
    if (e->count > SW_TRI_PIX) {
        /* Too many pixels to keep: drawn directly, every time. */
        e->count = -1;
        swFillTriangleGradientRaster(r, t, ax, ay, bx, by, cx, cy, c1, c2,
                                     c3, alpha, false);
        return;
    }
#ifdef SIMULATOR
    {
        static int check = -1;

        if (check < 0) check = getenv("UNDERTALE_TRI_CHECK") != NULL;
        if (check) {
            static SWTriEntry fresh;
            int32_t ax0 = s_triAx, ay0 = s_triAy;

            fresh.key = e->key;
            fresh.count = 0;
            s_triRec = &fresh;
            swFillTriangleGradientRaster(r, t, ax, ay, bx, by, cx, cy, c1,
                                         c2, c3, alpha, false);
            s_triRec = NULL;
            if (fresh.count != e->count ||
                memcmp(fresh.dx, e->dx, (size_t) e->count * 2) != 0 ||
                memcmp(fresh.dy, e->dy, (size_t) e->count * 2) != 0 ||
                memcmp(fresh.src, e->src, (size_t) e->count * 2) != 0)
                fprintf(stderr, "UNDERTALE: tri cache MISMATCH %d vs %d\n",
                        (int) fresh.count, (int) e->count);
            s_triAx = ax0;
            s_triAy = ay0;
        }
    }
#endif
    swTriBlend(r, t, e, s_triAx, s_triAy, alpha);
}

static void swFillQuadColors(SWRenderer* r, float x0, float y0, float x1, float y1,
                             float x2, float y2, float x3, float y3,
                             uint32_t c0, uint32_t c1, uint32_t c2, uint32_t c3,
                             uint8_t alpha) {
    bool same = (c0 == c1 && c1 == c2 && c2 == c3);
    if (same) {
        if (swAbsf(r->drawTransform.m[1]) < 1e-4f && swAbsf(r->drawTransform.m[4]) < 1e-4f) {
            float p0x, p0y, p1x, p1y, p2x, p2y, p3x, p3y;
            Matrix4f_transformPoint(&r->drawTransform, x0, y0, &p0x, &p0y);
            Matrix4f_transformPoint(&r->drawTransform, x1, y1, &p1x, &p1y);
            Matrix4f_transformPoint(&r->drawTransform, x2, y2, &p2x, &p2y);
            Matrix4f_transformPoint(&r->drawTransform, x3, y3, &p3x, &p3y);
            float minX = p0x, maxX = p0x, minY = p0y, maxY = p0y;
            if (p1x < minX) minX = p1x;
            if (p1x > maxX) maxX = p1x;
            if (p2x < minX) minX = p2x;
            if (p2x > maxX) maxX = p2x;
            if (p3x < minX) minX = p3x;
            if (p3x > maxX) maxX = p3x;
            if (p1y < minY) minY = p1y;
            if (p1y > maxY) maxY = p1y;
            if (p2y < minY) minY = p2y;
            if (p2y > maxY) maxY = p2y;
            if (p3y < minY) minY = p3y;
            if (p3y > maxY) maxY = p3y;
            swFillRectFb(r,
                         (int32_t) ceilf(minX - 0.5f), (int32_t) ceilf(minY - 0.5f),
                         (int32_t) ceilf(maxX - 0.5f), (int32_t) ceilf(maxY - 0.5f),
                         c0, alpha);
            return;
        }
        swFillTriangleSolid(r, x0, y0, x1, y1, x2, y2, c0, alpha);
        swFillTriangleSolid(r, x0, y0, x2, y2, x3, y3, c0, alpha);
    } else {
        swFillTriangleGradient(r, x0, y0, x1, y1, x2, y2, c0, c1, c2, alpha);
        swFillTriangleGradient(r, x0, y0, x2, y2, x3, y3, c0, c2, c3, alpha);
    }
}

static void swFillWorldRect(SWRenderer* r, float x0, float y0, float x1, float y1,
                            uint32_t color, uint8_t alpha) {
    float ax = x0 < x1 ? x0 : x1;
    float bx = x0 < x1 ? x1 : x0;
    float ay = y0 < y1 ? y0 : y1;
    float by = y0 < y1 ? y1 : y0;
    swFillQuadColors(r, ax, ay, bx, ay, bx, by, ax, by, color, color, color, color, alpha);
}

// ===[ Sprite drawing ]===

static void swTransformLocal(const Matrix4f* transform, float lx, float ly, float* ox, float* oy) {
    Matrix4f_transformPoint(transform, lx, ly, ox, oy);
}

static void swSpriteTransform(float x, float y, float xscale, float yscale,
                              float c, float s, float lx, float ly,
                              float* ox, float* oy) {
    *ox = x + c * lx * xscale - s * ly * yscale;
    *oy = y + s * lx * xscale + c * ly * yscale;
}

static inline bool swFloatFinite(float v)
{
    return (swFloatBits(v) & 0x7f800000u) != 0x7f800000u;
}

/* v == 0.0f and v > 0.0f from the bits: a compare is a software call. */
static inline bool swFloatZero(float v)
{
    return (swFloatBits(v) & 0x7fffffffu) == 0;
}

static inline bool swFloatPositive(float v)
{
    uint32_t b = swFloatBits(v);

    return b != 0 && b <= 0x7f800000u;
}

/* x - (+-0): differs from x only as -0 - -0, which is +0. */
static inline float swSubZero(float x, uint32_t zeroNeg)
{
    return (swFloatBits(x) == 0x80000000u && zeroNeg) ? 0.0f : x;
}

/* swSpriteTransform's four corners, p[0..3] as x, y pairs, with c = 1 and
 * s = 0: x + lx * xscale - 0 * ly * yscale and
 * y + 0 * lx * xscale + ly * yscale, which share their products. For
 * finite inputs a zero term changes a result only as the sign of a zero,
 * applied here bit for bit. */
static void swSpriteCornersUnrotated(float x, float y, float xscale,
                                     float yscale, float lx0, float ly0,
                                     float lx1, float ly1, float p[8])
{
    uint32_t sx = swFloatBits(xscale) >> 31, sy = swFloatBits(yscale) >> 31;
    uint32_t zy0 = (swFloatBits(ly0) >> 31) ^ sy;
    uint32_t zy1 = (swFloatBits(ly1) >> 31) ^ sy;
    float ax0 = x + lx0 * xscale;
    float ax1 = x + lx1 * xscale;

    p[0] = swSubZero(ax0, zy0);
    p[2] = swSubZero(ax1, zy0);
    p[4] = swSubZero(ax1, zy1);
    p[6] = swSubZero(ax0, zy1);
    if (swFloatBits(y) != 0x80000000u) {
        p[1] = p[3] = y + ly0 * yscale;
        p[5] = p[7] = y + ly1 * yscale;
    } else {
        /* -0 + +0 is +0: a corner whose zero term is +0 adds to +0. */
        float ya = ((swFloatBits(lx0) >> 31) ^ sx) ? y : 0.0f;
        float yb = ((swFloatBits(lx1) >> 31) ^ sx) ? y : 0.0f;

        p[1] = ya + ly0 * yscale;
        p[3] = yb + ly0 * yscale;
        p[5] = yb + ly1 * yscale;
        p[7] = ya + ly1 * yscale;
    }
}

/* Battle screens are laid out at 640x480 and shown at half size, where the
 * enemies' speech-bubble text (fnt_plain) shrinks to about 4x7 pixels a
 * letter and its strokes break up. Text that starts inside a bubble is drawn
 * with swMiniFont instead, at the game's own letter positions. */
static bool swIsBubble(SWRenderer* r, DataWin* dw, int32_t tpagIndex) {
    if (!r->bubbleTpagsBuilt) {
        r->bubbleTpagsBuilt = true;
#ifdef SIMULATOR
        /* Test switch: the game's own bubble text, for exact comparisons. */
        if (getenv("UNDERTALE_GAME_BUBBLES") != NULL) return false;
#endif
        r->bubbleTpags = (uint8_t*) calloc(dw->tpag.count > 0 ? dw->tpag.count : 1, 1);
        if (r->bubbleTpags == nullptr) {
            ut_heap_clear_oom();
            return false;
        }
        for (uint32_t i = 0; i < dw->sprt.count; i++) {
            Sprite* sp = &dw->sprt.sprites[i];
            if (sp->name == nullptr || strncmp(sp->name, "spr_blcon", 9) != 0)
                continue;
            for (uint32_t f = 0; f < sp->textureCount; f++) {
                int32_t t = sp->tpagIndices[f];
                if (t >= 0 && (uint32_t) t < dw->tpag.count) r->bubbleTpags[t] = 1;
            }
        }
    }
    return r->bubbleTpags != nullptr && tpagIndex >= 0 &&
           (uint32_t) tpagIndex < dw->tpag.count && r->bubbleTpags[tpagIndex];
}

static bool swHalfScale(const SWRenderer* r) {
    const Matrix4f* m = &r->drawTransform;
    /* Asked for every sprite, of a transform that changes once a view:
     * the answer is kept by the four values' bits. */
    static uint32_t key[4];
    static bool known, half;
    uint32_t k[4] = { swFloatBits(m->m[0]), swFloatBits(m->m[5]),
                      swFloatBits(m->m[1]), swFloatBits(m->m[4]) };

    if (!known || memcmp(k, key, sizeof k) != 0) {
        memcpy(key, k, sizeof k);
        known = true;
        half = swAbsf(m->m[0] - 0.5f) < 1e-4f &&
               swAbsf(m->m[5] - 0.5f) < 1e-4f &&
               swAbsf(m->m[1]) < 1e-4f && swAbsf(m->m[4]) < 1e-4f;
    }
    return half;
}

/* A float's bits as an int in the same order, for comparing without
 * software float. Finite values only. */
static inline int32_t swFloatOrder(float f) {
    uint32_t b = swFloatBits(f);

    return (int32_t) (b ^ ((uint32_t) ((int32_t) b >> 31) & 0x7fffffffu));
}

/* Whether a sprite with opposite corners (ax, ay) and (bx, by) lies more
 * than a pixel outside the clip: nothing to draw, and most of a room's
 * sprites are out of view, each costing as much to clip further on as a
 * small one costs to draw. The clip in room coordinates is worked out once
 * per transform and clip. */
static bool swSpriteOutOfView(SWRenderer* r, float ax, float ay, float bx,
                              float by) {
    static struct {
        uint32_t key[8];
        bool ok;
        int32_t lo[2], hi[2];
    } v;
    const float* m = r->drawTransform.m;
    uint32_t key[8] = {
        swFloatBits(m[0]), swFloatBits(m[5]), swFloatBits(m[12]),
        swFloatBits(m[13]), (uint32_t) r->clipX0, (uint32_t) r->clipY0,
        (uint32_t) r->clipX1, (uint32_t) r->clipY1 };
    uint32_t diff = 0;
    int32_t a, b;

    if (!r->wvpValid || !r->axisAligned) return false;
    for (int32_t i = 0; i < 8; i++) diff |= key[i] ^ v.key[i];
    if (diff != 0) {
        memcpy(v.key, key, sizeof key);
        v.ok = m[0] != 0.0f && m[5] != 0.0f &&
               swFloatFinite(m[0]) && swFloatFinite(m[5]) &&
               swFloatFinite(m[12]) && swFloatFinite(m[13]);
        for (int32_t i = 0; v.ok && i < 2; i++) {
            float s = m[i * 5], o = m[12 + i];
            float e0 = ((float) ((i ? r->clipY0 : r->clipX0) - 1) - o) / s;
            float e1 = ((float) ((i ? r->clipY1 : r->clipX1) + 1) - o) / s;

            v.lo[i] = swFloatOrder(e0 < e1 ? e0 : e1);
            v.hi[i] = swFloatOrder(e0 < e1 ? e1 : e0);
        }
    }
    if (!v.ok) return false;
    a = swFloatOrder(ax);
    b = swFloatOrder(bx);
    if ((a > b ? a : b) < v.lo[0] || (a < b ? a : b) > v.hi[0]) return true;
    a = swFloatOrder(ay);
    b = swFloatOrder(by);
    return (a > b ? a : b) < v.lo[1] || (a < b ? a : b) > v.hi[1];
}

static void swDrawSprite(Renderer* renderer, int32_t tpagIndex, float x, float y,
                         float originX, float originY, float xscale, float yscale,
                         float angleDeg, uint32_t color, float alpha) {
    SWRenderer* r = swRenderer(renderer);
    TexturePageItem* tpag;
    SWTexture* tex;
    if (!swResolveTexture(r, tpagIndex, &tpag, &tex)) return;
    if (swFloatZero(xscale) || swFloatZero(yscale)) return;

    int32_t tw = tpag->targetWidth, th = tpag->targetHeight;
    if (tw <= 0) tw = tpag->sourceWidth;
    if (th <= 0) th = tpag->sourceHeight;
    float targetW = (float) tw;
    float targetH = (float) th;
    const bool unrotated = swFloatZero(angleDeg);

    float lx0 = (float) tpag->targetX - originX;
    float ly0 = (float) tpag->targetY - originY;
    float lx1 = lx0 + targetW;
    float ly1 = ly0 + targetH;

    if (unrotated && swFloatPositive(xscale) && swFloatPositive(yscale) &&
        r->bubbleCount < SW_MAX_BUBBLES && swHalfScale(r) &&
        swIsBubble(r, renderer->dataWin, tpagIndex)) {
        SWBubble* b = &r->bubbles[r->bubbleCount++];

        b->x0 = x + lx0 * xscale;
        b->y0 = y + ly0 * yscale;
        b->x1 = x + lx1 * xscale;
        b->y1 = y + ly1 * yscale;
    }

    // All four corners share the rotation, so take the trigonometry once.
    float c = 1.0f;
    float s = 0.0f;
    if (!unrotated) {
        float angleRad = -angleDeg * ((float) M_PI / 180.0f);
        c = cosf(angleRad);
        s = sinf(angleRad);
    }

    float p0x, p0y, p1x, p1y, p2x, p2y, p3x, p3y;
    if (unrotated && swFloatFinite(x) && swFloatFinite(y) &&
        swFloatFinite(xscale) && swFloatFinite(yscale) &&
        swFloatFinite(originX) && swFloatFinite(originY)) {
        float p[8];

        swSpriteCornersUnrotated(x, y, xscale, yscale, lx0, ly0, lx1, ly1, p);
        p0x = p[0]; p0y = p[1]; p1x = p[2]; p1y = p[3];
        p2x = p[4]; p2y = p[5]; p3x = p[6]; p3y = p[7];
        if (swSpriteOutOfView(r, p0x, p0y, p2x, p2y)) return;
    } else {
        swSpriteTransform(x, y, xscale, yscale, c, s, lx0, ly0, &p0x, &p0y);
        swSpriteTransform(x, y, xscale, yscale, c, s, lx1, ly0, &p1x, &p1y);
        swSpriteTransform(x, y, xscale, yscale, c, s, lx1, ly1, &p2x, &p2y);
        swSpriteTransform(x, y, xscale, yscale, c, s, lx0, ly1, &p3x, &p3y);
    }

    swDrawTextureQuad(r, tex,
                      (float) tpag->sourceX, (float) tpag->sourceY,
                      (float) (tpag->sourceX + tpag->sourceWidth),
                      (float) (tpag->sourceY + tpag->sourceHeight),
                      p0x, p0y, p1x, p1y, p2x, p2y, p3x, p3y,
                      color, color, color, color, swAlphaByte(alpha), false);
}

static void swDrawSpritePart(Renderer* renderer, int32_t tpagIndex,
                             int32_t srcOffX, int32_t srcOffY, int32_t srcW, int32_t srcH,
                             float x, float y, float xscale, float yscale, float angleDeg,
                             float pivotX, float pivotY, uint32_t color, float alpha) {
    SWRenderer* r = swRenderer(renderer);
    if (srcW <= 0 || srcH <= 0) return;
    TexturePageItem* tpag;
    SWTexture* tex;
    if (!swResolveTexture(r, tpagIndex, &tpag, &tex)) return;

    float p0x, p0y, p1x, p1y, p2x, p2y, p3x, p3y;
    if (angleDeg == 0.0f) {
        p0x = x; p0y = y;
        p1x = x + (float) srcW * xscale; p1y = y;
        p2x = p1x; p2y = y + (float) srcH * yscale;
        p3x = x; p3y = p2y;
        if (swFloatFinite(p0x) && swFloatFinite(p0y) &&
            swFloatFinite(p2x) && swFloatFinite(p2y) &&
            swSpriteOutOfView(r, p0x, p0y, p2x, p2y))
            return;
    } else {
        float angleRad = -angleDeg * ((float) M_PI / 180.0f);
        float c = cosf(angleRad);
        float s = sinf(angleRad);
        float qx[4] = { x, x + (float) srcW * xscale, x + (float) srcW * xscale, x };
        float qy[4] = { y, y, y + (float) srcH * yscale, y + (float) srcH * yscale };
        float* px[4] = { &p0x, &p1x, &p2x, &p3x };
        float* py[4] = { &p0y, &p1y, &p2y, &p3y };
        for (int32_t i = 0; i < 4; i++) {
            float dx = qx[i] - pivotX;
            float dy = qy[i] - pivotY;
            *px[i] = c * dx - s * dy + pivotX;
            *py[i] = s * dx + c * dy + pivotY;
        }
    }

    swDrawTextureQuad(r, tex,
                      (float) (tpag->sourceX + srcOffX), (float) (tpag->sourceY + srcOffY),
                      (float) (tpag->sourceX + srcOffX + srcW),
                      (float) (tpag->sourceY + srcOffY + srcH),
                      p0x, p0y, p1x, p1y, p2x, p2y, p3x, p3y,
                      color, color, color, color, swAlphaByte(alpha), false);
}

/* ===[ Room tile cache ]=== */

/* A room's tiles are drawn in depth order, interleaved with instance draws.
 * Every maximal run of tiles in that order is composed once into a room-space
 * buffer and copied back when the run is reached. Nothing can draw between the
 * tiles of a run, so the composed pixels are the ones the per-tile path would
 * produce; runs are blitted in draw order, so instances between them still
 * draw in between. A run that cannot be composed exactly falls back to the
 * per-tile path on its own, and the composed runs together may not exceed the
 * pixel budget. */

static void swTileCacheFreeBuffers(SWTileCache* c) {
    for (int32_t i = 0; c->runCount > i; i++) {
        free(c->runs[i].rgb);
        c->runs[i].rgb = nullptr;
        free(c->runs[i].spans);
        c->runs[i].spans = nullptr;
        free(c->runs[i].rowStart);
        c->runs[i].rowStart = nullptr;
        free(c->runs[i].alpha);
        c->runs[i].alpha = nullptr;
        c->runs[i].spanCount = 0;
        c->runs[i].built = false;
    }
    c->pixelsUsed = 0;
    c->built = false;
    /* A cache dropped for memory is rebuilt when the heap has room again. */
    c->contentTried = false;
}

static bool swTileCacheHasBuffers(const SWTileCache* c) {
    for (int32_t i = 0; c->runCount > i; i++) {
        if (c->runs[i].rgb != nullptr) return true;
    }
    return false;
}

static size_t swTileCacheBufferBytes(const SWTileCache* c) {
    size_t bytes = 0;

    for (int32_t i = 0; c->runCount > i; i++) {
        if (c->runs[i].rgb != nullptr)
            bytes += (size_t) c->runs[i].w * (size_t) c->runs[i].h *
                     sizeof(uint16_t);
        bytes += (size_t) c->runs[i].spanCount * sizeof(SWTileSpan);
        if (c->runs[i].rowStart != nullptr)
            bytes += (size_t) (c->runs[i].h + 1) * sizeof(int32_t);
        if (c->runs[i].alpha != nullptr)
            bytes += (size_t) c->runs[i].w * (size_t) c->runs[i].h;
    }
    return bytes;
}

static void swTileCacheReset(SWTileCache* c) {
    swTileCacheFreeBuffers(c);
    free(c->indices);
    c->indices = nullptr;
    free(c->tiles);
    c->tiles = nullptr;
    free(c->runs);
    c->runs = nullptr;
    c->count = 0;
    c->capacity = 0;
    c->runCount = 0;
    c->nextTile = 0;
    c->nextRun = 0;
    c->acceptedEnd = 0;
    c->haveSet = false;
    c->contentTried = false;
    c->tilesChecked = false;
    c->room = nullptr;
    c->diagnosedRoom = nullptr;
    c->splitDepth = false;
    c->recapture = false;
}

static void swTileCacheSetRoom(SWTileCache* c, Room* room) {
    if (c->room == room) return;
    swTileCacheReset(c);
    c->room = room;
}

/* Names the first condition that stopped the cache for a room, once, so a
 * room the cache never applies to says why. */
static void swTileCacheReject(SWTileCache* c, Room* room, const char* why) {
#ifdef SIMULATOR
    if (c->diagnosedRoom == room) return;
    c->diagnosedRoom = room;
    logInfo("SW: Tile cache off for %s: %s\n",
            room != nullptr && room->name != nullptr ? room->name : "?", why);
#else
    (void) c;
    (void) room;
    (void) why;
#endif
}

/* The renderer's tile path is exact only for an integer translation, either
 * unit scale or a positive power-of-two axis scale. Everything else falls
 * back to the per-tile path. */
static bool swTileCacheCurrentScale(SWRenderer* r, bool* scaled,
                                    int32_t* sx, int32_t* sy,
                                    int32_t* us, int32_t* vs) {
    if (!r->axisFastValid) return false;
    if (!r->axisFastScaled) {
        *scaled = false;
        *sx = 65536;
        *sy = 65536;
        *us = 65536;
        *vs = 65536;
        return true;
    }
    if (r->axisScaleXFix <= 0 || r->axisScaleYFix <= 0) return false;
    *scaled = true;
    *sx = r->axisScaleXFix;
    *sy = r->axisScaleYFix;
    *us = r->axisUStep;
    *vs = r->axisVStep;
    return true;
}

static bool swTileCacheScaleMatches(SWRenderer* r, const SWTileCache* c) {
    bool scaled;
    int32_t sx, sy, us, vs;

    if (!c->built) return false;
    if (!swTileCacheCurrentScale(r, &scaled, &sx, &sy, &us, &vs)) return false;
    if (scaled != c->scaled) return false;
    if (scaled && (sx != c->scaleXFix || sy != c->scaleYFix)) return false;
    return true;
}

static bool swTileCacheContentScaleMatches(SWRenderer* r,
                                           const SWTileCache* c) {
    bool scaled;
    int32_t sx, sy, us, vs;

    if (!c->contentTried) return true;
    if (!swTileCacheCurrentScale(r, &scaled, &sx, &sy, &us, &vs)) return false;
    if (scaled != c->contentScaled) return false;
    if (scaled && (sx != c->contentScaleXFix || sy != c->contentScaleYFix))
        return false;
    return true;
}

/* A tile whose layer was hidden or shifted is skipped or moved by the draw
 * loop, so it cannot come from a buffer composed at its room position. */
/* Visible, and its shift: a shifted layer is blitted shifted (see
 * swTileCacheTry). */
static bool swTileCacheLayerShift(Runner* runner, const RoomTile* tile,
                                  float* ox, float* oy) {
    ptrdiff_t layerIdx = hmgeti(runner->tileLayerMap, tile->tileDepth);

    *ox = 0.0f;
    *oy = 0.0f;
    if (layerIdx < 0) return true;
    if (!runner->tileLayerMap[layerIdx].value.visible) return false;
    *ox = runner->tileLayerMap[layerIdx].value.offsetX;
    *oy = runner->tileLayerMap[layerIdx].value.offsetY;
    return true;
}

static bool swSameRoomTile(const RoomTile* a, const RoomTile* b) {
    return a->x == b->x && a->y == b->y &&
           a->useSpriteDefinition == b->useSpriteDefinition &&
           a->backgroundDefinition == b->backgroundDefinition &&
           a->sourceX == b->sourceX && a->sourceY == b->sourceY &&
           a->width == b->width && a->height == b->height &&
           a->tileDepth == b->tileDepth && a->instanceID == b->instanceID &&
           a->scaleX == b->scaleX && a->scaleY == b->scaleY &&
           a->color == b->color && a->alpha == b->alpha;
}

/* Counts the tiles and the runs of consecutive tiles in the runner's draw
 * order, so the capture arrays can be sized exactly. */
static bool swTileCacheCount(Runner* runner, Room* room, bool splitDepth,
                             int32_t* tileCount, int32_t* runCount) {
    Drawable* drawables = runner->cachedDrawables;
    int32_t drawableCount = (int32_t) arrlen(drawables);
    bool inRun = false;
    int32_t tiles = 0, runs = 0, depth = 0;

    for (int32_t i = 0; drawableCount > i; i++) {
        Drawable* d = &drawables[i];

        if (d->type == DRAWABLE_TILE) {
            if (d->tileIndex < 0 || (uint32_t) d->tileIndex >= room->tileCount)
                return false;
            if (splitDepth && inRun &&
                room->tiles[d->tileIndex].tileDepth != depth)
                inRun = false;
            depth = room->tiles[d->tileIndex].tileDepth;
            if (!inRun) {
                runs++;
                inRun = true;
            }
            tiles++;
        } else if (d->type == DRAWABLE_INSTANCE) {
            if (d->instance == nullptr || !d->instance->active ||
                !d->instance->visible)
                continue;
            inRun = false;
        } else {
            break;
        }
    }

    *tileCount = tiles;
    *runCount = runs;
    return true;
}

static bool swTileCacheReserve(SWTileCache* c, int32_t count) {
    int32_t capacity;
    int32_t* indices;
    RoomTile* tiles;

    if (count <= c->capacity) return true;
    capacity = c->capacity > 0 ? c->capacity : 64;
    while (count > capacity) capacity *= 2;

    indices = (int32_t*) realloc(c->indices,
                                 (size_t) capacity * sizeof(int32_t));
    if (indices == nullptr) return false;
    c->indices = indices;

    tiles = (RoomTile*) realloc(c->tiles,
                                (size_t) capacity * sizeof(RoomTile));
    if (tiles == nullptr) return false;
    c->tiles = tiles;

    c->capacity = capacity;
    return true;
}

static bool swTileCacheCapture(SWRenderer* r, Runner* runner, Room* room) {
    SWTileCache* c = &r->tileCache;
    Drawable* drawables = runner->cachedDrawables;
    int32_t drawableCount = (int32_t) arrlen(drawables);
    int32_t tileCount, runCount;
    int32_t k = 0, run = 0, depth = 0;
    bool inRun = false;

    c->count = 0;
    c->runCount = 0;
    c->haveSet = true;
    c->contentTried = true;

    if (!swTileCacheCount(runner, room, c->splitDepth, &tileCount,
                          &runCount)) {
        swTileCacheReject(c, room, "drawable list has a bad tile index");
        return false;
    }
    if (tileCount == 0) {
        swTileCacheReject(c, room, "no tiles in the draw order");
        return false;
    }
    if (!swTileCacheReserve(c, tileCount)) {
        ut_heap_clear_oom();
        swTileCacheReject(c, room, "out of memory for the tile list");
        return false;
    }
    {
        SWTileCacheRun* runs = (SWTileCacheRun*) realloc(
            c->runs, (size_t) runCount * sizeof(SWTileCacheRun));

        if (runs == nullptr) {
            ut_heap_clear_oom();
            swTileCacheReject(c, room, "out of memory for the run list");
            return false;
        }
        c->runs = runs;
        memset(c->runs, 0, (size_t) runCount * sizeof(SWTileCacheRun));
    }

    for (int32_t i = 0; drawableCount > i; i++) {
        Drawable* d = &drawables[i];

        if (d->type == DRAWABLE_TILE) {
            if (c->splitDepth && inRun &&
                room->tiles[d->tileIndex].tileDepth != depth)
                inRun = false;
            depth = room->tiles[d->tileIndex].tileDepth;
            if (!inRun) {
                c->runs[run].firstTile = k;
                run++;
                inRun = true;
            }
            c->indices[k] = d->tileIndex;
            c->tiles[k] = room->tiles[d->tileIndex];
            c->runs[run - 1].tileCount++;
            k++;
        } else if (d->type == DRAWABLE_INSTANCE) {
            if (d->instance == nullptr || !d->instance->active ||
                !d->instance->visible)
                continue;
            inRun = false;
        } else {
            break;
        }
    }

    if (k != tileCount || run != runCount) {
        c->count = 0;
        c->runCount = 0;
        swTileCacheReject(c, room, "drawable list changed while capturing");
        return false;
    }

    c->count = tileCount;
    c->runCount = runCount;
    c->contentTried = false;
    return true;
}

/* A visible instance may only sit between runs, never inside one: a run is
 * blitted as a unit at its first tile. */
static bool swTileCacheIsBoundary(const SWTileCache* c, int32_t k) {
    if (k == 0 || k == c->count) return true;
    for (int32_t i = 0; c->runCount > i; i++) {
        if (c->runs[i].firstTile == k) return true;
    }
    return false;
}

/* Walks the draw order against the captured tile sequence. compareTiles also
 * checks each tile's content and its layer's visibility and offset. */
static bool swTileCacheWalkMatches(SWRenderer* r, Runner* runner, Room* room,
                                   bool compareTiles) {
    SWTileCache* c = &r->tileCache;
    Drawable* drawables = runner->cachedDrawables;
    int32_t drawableCount = (int32_t) arrlen(drawables);
    int32_t k = 0;
    int32_t run = 0;

    c->walkValid = false;
    c->insideCount = 0;
    if (!c->haveSet) return false;
    for (int32_t i = 0; drawableCount > i; i++) {
        Drawable* d = &drawables[i];

        if (d->type == DRAWABLE_TILE) {
            int32_t index = d->tileIndex;

            if (k >= c->count || index != c->indices[k] || index < 0 ||
                (uint32_t) index >= room->tileCount)
                return false;
            if (compareTiles &&
                !swSameRoomTile(&room->tiles[index], &c->tiles[k]))
                return false;
            k++;
            while (run < c->runCount &&
                   k >= c->runs[run].firstTile + c->runs[run].tileCount) {
                if (k == c->runs[run].firstTile + c->runs[run].tileCount)
                    c->runs[run].endDrawable = i + 1;
                run++;
            }
        } else if (d->type == DRAWABLE_INSTANCE) {
            if (d->instance == nullptr || swTileCacheIsBoundary(c, k))
                continue;
            if (d->instance->active && d->instance->visible) return false;
            if (c->insideCount < SW_TILE_CACHE_MAX_INSIDE)
                c->inside[c->insideCount] = d->instance;
            c->insideCount++;
        } else {
            break;
        }
    }

    if (k != c->count) return false;
    c->walkValid = c->insideCount <= SW_TILE_CACHE_MAX_INSIDE;
    c->walkVersion = runner->drawableListVersion;
    return true;
}

/* A run's check between full walks: the draw list is the one last walked,
 * and every instance inside a run is still hidden. */
static bool swTileCacheInsideStillHidden(const SWTileCache* c,
                                         const Runner* runner) {
    if (!c->walkValid || c->walkVersion != runner->drawableListVersion)
        return false;
    for (int32_t i = 0; c->insideCount > i; i++) {
        if (c->inside[i]->active && c->inside[i]->visible) return false;
    }
    return true;
}

/* A run's tiles come in depth order, so a layer is looked up once for each
 * depth rather than once for each tile. */
/* Every layer in the run visible and shifted alike, as one blit draws
 * them; the shift is (*ox, *oy). *mixed: the run's layers differ, in
 * visibility or shift, so a run per depth would do. */
static bool swTileCacheRunLayersUsable(Runner* runner, const SWTileCache* c,
                                       const SWTileCacheRun* run,
                                       float* ox, float* oy, bool* mixed) {
    bool known = false;
    int32_t depth = 0;

    *ox = 0.0f;
    *oy = 0.0f;
    *mixed = false;
    for (int32_t i = 0; run->tileCount > i; i++) {
        const RoomTile* tile = &c->tiles[run->firstTile + i];
        float lx, ly;

        if (known && tile->tileDepth == depth) continue;
        if (!swTileCacheLayerShift(runner, tile, &lx, &ly)) {
            *mixed = run->tileCount > 0 &&
                     c->tiles[run->firstTile].tileDepth !=
                         c->tiles[run->firstTile + run->tileCount - 1].tileDepth;
            return false;
        }
        if (!known) {
            *ox = lx;
            *oy = ly;
        } else if (lx != *ox || ly != *oy) {
            *mixed = true;
            return false;
        }
        known = true;
        depth = tile->tileDepth;
    }
    return true;
}

/* A layer shift in target pixels: the shift times the view's scale, to the
 * nearest pixel. A scrolling layer at half scale lands on a half pixel
 * every other frame, and the run then sits up to a pixel from where the
 * tile-by-tile path would round each tile. */
static bool swTileCacheShiftPixels(SWRenderer* r, float o, bool y,
                                   int32_t* out) {
    int32_t scale = !r->axisFastScaled ? 65536
                    : y ? r->axisScaleYFix : r->axisScaleXFix;
    float px = o * ((float) scale / 65536.0f);

    if (!(px > -100000.0f && px < 100000.0f)) return false;
    *out = (int32_t) (px >= 0.0f ? px + 0.5f : px - 0.5f);
    return true;
}

static void swTileCachePrepare(SWRenderer* r, Renderer* renderer) {
    Runner* runner = renderer->runner;
    Room* room = runner != nullptr ? runner->currentRoom : nullptr;
    SWTileCache* c = &r->tileCache;

    swTileCacheSetRoom(c, room);
    c->nextTile = 0;
    c->nextRun = 0;
    c->acceptedEnd = 0;
    if (room == nullptr || runner == nullptr) return;
    if (c->built && !swTileCacheScaleMatches(r, c)) swTileCacheFreeBuffers(c);
    if (c->contentTried && !swTileCacheContentScaleMatches(r, c))
        c->contentTried = false;
    /* Comparing every tile reads all the room's tile data, 4 ms a frame in
     * Snowdin town, so it is done only after something touched the tiles. */
    if (!c->recapture && c->tilesChecked &&
        c->tileVersion == runner->tileStateVersion &&
        swTileCacheInsideStillHidden(c, runner))
        return;
    /* A draw list that changed while the tiles did not, as particles
     * coming and going make it, needs only the order walked. */
    if (!c->recapture &&
        swTileCacheWalkMatches(r, runner, room,
                               !(c->tilesChecked &&
                                 c->tileVersion ==
                                     runner->tileStateVersion))) {
        c->tilesChecked = true;
        c->tileVersion = runner->tileStateVersion;
        return;
    }

    c->recapture = false;
    c->tilesChecked = false;
    swTileCacheFreeBuffers(c);
    c->contentTried = false;
    swTileCacheCapture(r, runner, room);
}

/* The default Renderer_drawTile body, kept here so the cached path can
 * compose tiles without calling back through the vtable. */
static bool swTileDrawResolve(DataWin* dw, RoomTile* tile, float offsetX,
                              float offsetY, SWTileDraw* out) {
    int32_t tpagIndex = Renderer_resolveObjectTPAGIndex(dw, tile);
    if (0 > tpagIndex) return false;

    TexturePageItem* tpag = &dw->tpag.items[tpagIndex];
    int32_t srcX = tile->sourceX;
    int32_t srcY = tile->sourceY;
    int32_t srcW = (int32_t) tile->width;
    int32_t srcH = (int32_t) tile->height;
    float drawX = (float) tile->x + offsetX;
    float drawY = (float) tile->y + offsetY;

    int32_t contentLeft = tpag->targetX;
    int32_t contentTop = tpag->targetY;
    if (contentLeft > srcX) {
        int32_t clip = contentLeft - srcX;
        drawX += (float) clip * tile->scaleX;
        srcW -= clip;
        srcX = contentLeft;
    }
    if (contentTop > srcY) {
        int32_t clip = contentTop - srcY;
        drawY += (float) clip * tile->scaleY;
        srcH -= clip;
        srcY = contentTop;
    }

    int32_t contentRight = tpag->targetX + tpag->sourceWidth;
    int32_t contentBottom = tpag->targetY + tpag->sourceHeight;
    if (srcX + srcW > contentRight) srcW = contentRight - srcX;
    if (srcY + srcH > contentBottom) srcH = contentBottom - srcY;
    if (0 >= srcW || 0 >= srcH) return false;

    out->tpagIndex = tpagIndex;
    out->atlasX = srcX - tpag->targetX;
    out->atlasY = srcY - tpag->targetY;
    out->srcW = srcW;
    out->srcH = srcH;
    out->drawX = drawX;
    out->drawY = drawY;
    out->bgr = tile->color & 0x00FFFFFFu;
    return true;
}

/* The physical destination rect of a tile, using the same fixed-point
 * rounding as swDrawTextureQuadAxisFastScaled. */
static void swTilePhysicalRect(const SWTileDraw* d, bool scaled,
                               int32_t sx, int32_t sy,
                               int32_t* x0, int32_t* y0,
                               int32_t* x1, int32_t* y1) {
    int32_t ix = (int32_t) d->drawX;
    int32_t iy = (int32_t) d->drawY;

    if (!scaled) {
        *x0 = ix;
        *y0 = iy;
        *x1 = ix + d->srcW;
        *y1 = iy + d->srcH;
        return;
    }
    *x0 = swFixedCeil(sx * ix - 32768);
    *x1 = swFixedCeil(sx * (ix + d->srcW) - 32768);
    *y0 = swFixedCeil(sy * iy - 32768);
    *y1 = swFixedCeil(sy * (iy + d->srcH) - 32768);
}

/* True when every texel in the source rect is either fully opaque or fully
 * transparent. Those are the only alphas a composed buffer reproduces: an
 * opaque texel replaces the destination and a transparent one leaves it, so
 * neither depends on what the tile is drawn over. */

static bool swTileSpanAdd(SWTileSpan** spans, int32_t* count, int32_t* capacity,
                          int32_t y, int32_t x0, int32_t x1) {
    if (*count >= *capacity) {
        int32_t next = *capacity * 2;

        if (next > SW_TILE_CACHE_MAX_SPANS) next = SW_TILE_CACHE_MAX_SPANS;
        if (next <= *capacity) return false;
        SWTileSpan* p = (SWTileSpan*) realloc(
            *spans, (size_t) next * sizeof(SWTileSpan));
        if (p == nullptr) return false;
        *spans = p;
        *capacity = next;
    }
    (*spans)[*count].y = y;
    (*spans)[*count].x0 = x0;
    (*spans)[*count].x1 = x1;
    (*count)++;
    return true;
}

static bool swTileCacheBuildRun(SWRenderer* r, Renderer* renderer, Room* room,
                                SWTileCacheRun* run) {
    SWTileCache* c = &r->tileCache;
    Runner* runner = renderer->runner;
    DataWin* dw = renderer->dataWin;
    int32_t minX = INT32_MAX, minY = INT32_MAX;
    int32_t maxX = INT32_MIN, maxY = INT32_MIN;
    bool scaled;
    int32_t sx, sy, us, vs;

    if (!swTileCacheCurrentScale(r, &scaled, &sx, &sy, &us, &vs)) {
        swTileCacheReject(c, room,
                          "view transform is not an integer translation");
        return false;
    }

    for (int32_t k = 0; run->tileCount > k; k++) {
        RoomTile* tile = &room->tiles[c->indices[run->firstTile + k]];
        SWTileDraw d;
        TexturePageItem* tpag;
        SWTexture* tex;

        if (tile->alpha != 1.0f || tile->scaleX != 1.0f ||
            tile->scaleY != 1.0f ||
            (tile->color & 0x00FFFFFFu) != 0x00FFFFFFu) {
            swTileCacheReject(c, room, "tile alpha, scale or colour is set");
            return false;
        }
        if (tile->width == 0 || tile->height == 0) {
            swTileCacheReject(c, room, "tile has no area");
            return false;
        }
        if (!swTileDrawResolve(dw, tile, 0.0f, 0.0f, &d)) {
            swTileCacheReject(c, room, "tile source rect is empty");
            return false;
        }
        if (!swResolveTexture(r, d.tpagIndex, &tpag, &tex)) {
            swTileCacheReject(c, room, "tile texture page unavailable");
            return false;
        }

        int32_t px0, py0, px1, py1;
        swTilePhysicalRect(&d, scaled, sx, sy, &px0, &py0, &px1, &py1);
        if (px0 < minX) minX = px0;
        if (py0 < minY) minY = py0;
        if (px1 > maxX) maxX = px1;
        if (py1 > maxY) maxY = py1;
    }

    int32_t w = maxX - minX;
    int32_t h = maxY - minY;
    if (w <= 0 || h <= 0) {
        swTileCacheReject(c, room, "run has no area");
        return false;
    }
    if ((int64_t) c->pixelsUsed + (int64_t) w * (int64_t) h >
        SW_TILE_CACHE_MAX_PIXELS) {
        swTileCacheReject(c, room, "cache pixel budget exhausted");
        return false;
    }

    size_t pixels = (size_t) w * (size_t) h;
    size_t heapUsed = 0, heapLimit = 0;

    /* Composing a cache must not cost a texture page: a build that would
     * leave the heap short is abandoned and the per-tile path draws. */
    ut_heap_stats(&heapUsed, NULL, &heapLimit);
    if (heapUsed + pixels * 3u + 128u * 1024u > heapLimit) {
        swTileCacheReject(c, room, "not enough free heap to compose it");
        return false;
    }

    /* Cleared, so a see-through tile composes premultiplied: over black at
     * no coverage. */
    uint16_t* rgb = (uint16_t*) calloc(pixels, sizeof(uint16_t));
    uint8_t* alpha = (uint8_t*) calloc(pixels, 1);
    if (rgb == nullptr || alpha == nullptr) {
        free(rgb);
        free(alpha);
        ut_heap_clear_oom();
        swTileCacheReject(c, room, "out of memory for the cache buffer");
        return false;
    }

    bool savedOverride = r->tileCacheOverride;
    int32_t savedClipX0 = r->clipX0, savedClipY0 = r->clipY0;
    int32_t savedClipX1 = r->clipX1, savedClipY1 = r->clipY1;
    bool savedAxisValid = r->axisFastValid;
    bool savedAxisScaled = r->axisFastScaled;
    int32_t savedAxisX = r->axisFastX, savedAxisY = r->axisFastY;
    int32_t savedScaleX = r->axisScaleXFix, savedScaleY = r->axisScaleYFix;
    int32_t savedScaleTx = r->axisScaleTxFix, savedScaleTy = r->axisScaleTyFix;
    int32_t savedUStep = r->axisUStep, savedVStep = r->axisVStep;
    Matrix4f savedTransform = r->drawTransform;

    memset(&r->tileCacheTarget, 0, sizeof(r->tileCacheTarget));
    r->tileCacheTarget.rgb = rgb;
    r->tileCacheTarget.alpha = alpha;
    r->tileCacheTarget.logicalW = w;
    r->tileCacheTarget.logicalH = h;
    r->tileCacheTarget.w = w;
    r->tileCacheTarget.h = h;
    r->tileCacheTarget.sx = 1.0f;
    r->tileCacheTarget.sy = 1.0f;
    r->tileCacheOverride = true;
    r->clipX0 = 0;
    r->clipY0 = 0;
    r->clipX1 = w;
    r->clipY1 = h;
    r->axisFastValid = true;
    r->axisFastScaled = scaled;
    if (scaled) {
        r->axisScaleXFix = sx;
        r->axisScaleYFix = sy;
        r->axisScaleTxFix = -minX * 65536;
        r->axisScaleTyFix = -minY * 65536;
        r->axisUStep = us;
        r->axisVStep = vs;
    } else {
        r->axisFastX = -minX;
        r->axisFastY = -minY;
    }
    Matrix4f_identity(&r->drawTransform);
    if (scaled) {
        r->drawTransform.m[0] = (float) sx / 65536.0f;
        r->drawTransform.m[5] = (float) sy / 65536.0f;
    }
    r->drawTransform.m[12] = (float) -minX;
    r->drawTransform.m[13] = (float) -minY;

    bool composed = true;
    for (int32_t k = 0; run->tileCount > k; k++) {
        RoomTile* tile = &room->tiles[c->indices[run->firstTile + k]];
        SWTileDraw d;

        if (!swTileDrawResolve(dw, tile, 0.0f, 0.0f, &d)) {
            composed = false;
            break;
        }
        swDrawSpritePart(renderer, d.tpagIndex, d.atlasX, d.atlasY,
                         d.srcW, d.srcH, d.drawX, d.drawY, 1.0f, 1.0f,
                         0.0f, 0.0f, 0.0f, d.bgr, tile->alpha);
        /* A long hallway composes for longer than the audio queue lasts. */
        if ((k & 127) == 127) ut_audio_pump();
    }

    /* Coverage between 0 and 255 is a see-through pixel: the run keeps its
     * coverage and its blit blends there. */
    bool partial = false;

    if (composed) {
        /* A word of all-0 or all-255 bytes needs no byte test; calloc's
         * buffer is word aligned. */
        const uint32_t* words = (const uint32_t*) alpha;
        size_t nwords = pixels / 4u;

        for (size_t i = 0; composed && nwords > i; i++) {
            uint32_t v = words[i];

            if (v == 0u || v == 0xFFFFFFFFu) continue;
            for (size_t b = i * 4u; i * 4u + 4u > b; b++) {
                if (alpha[b] != 0 && alpha[b] != 255) partial = true;
            }
            if (partial) break;
        }
        for (size_t i = nwords * 4u; !partial && pixels > i; i++) {
            if (alpha[i] != 0 && alpha[i] != 255) partial = true;
        }
    }

    r->tileCacheOverride = savedOverride;
    r->clipX0 = savedClipX0;
    r->clipY0 = savedClipY0;
    r->clipX1 = savedClipX1;
    r->clipY1 = savedClipY1;
    r->axisFastValid = savedAxisValid;
    r->axisFastScaled = savedAxisScaled;
    r->axisFastX = savedAxisX;
    r->axisFastY = savedAxisY;
    r->axisScaleXFix = savedScaleX;
    r->axisScaleYFix = savedScaleY;
    r->axisScaleTxFix = savedScaleTx;
    r->axisScaleTyFix = savedScaleTy;
    r->axisUStep = savedUStep;
    r->axisVStep = savedVStep;
    r->drawTransform = savedTransform;

    if (!composed) {
        free(rgb);
        free(alpha);
        swTileCacheReject(c, room, "tile composition is not opaque");
        return false;
    }

    int32_t capacity = h + run->tileCount + 16;
    int32_t spanCount = 0;
    SWTileSpan* spans = nullptr;
    bool spansOk = true;

    if (capacity > SW_TILE_CACHE_MAX_SPANS) capacity = SW_TILE_CACHE_MAX_SPANS;
    spans = (SWTileSpan*) malloc((size_t) capacity * sizeof(SWTileSpan));
    if (spans == nullptr) spansOk = false;

    for (int32_t y = 0; spansOk && h > y; y++) {
        int32_t x = 0;
        const uint8_t* row = alpha + (size_t) y * (size_t) w;

        while (w > x) {
            int32_t x0;

            while (w > x && row[x] == 0) {
                if (((uintptr_t) (row + x) & 3u) == 0 && w >= x + 4 &&
                    *(const uint32_t*) (row + x) == 0u)
                    x += 4;
                else
                    x++;
            }
            if (w <= x) break;
            x0 = x;
            while (w > x && row[x] != 0) {
                if (((uintptr_t) (row + x) & 3u) == 0 && w >= x + 4 &&
                    *(const uint32_t*) (row + x) == 0xFFFFFFFFu)
                    x += 4;
                else
                    x++;
            }
            if (!swTileSpanAdd(&spans, &spanCount, &capacity, y, x0, x))
                spansOk = false;
        }
    }

    if (!partial) {
        free(alpha);
        alpha = nullptr;
    }
    if (!spansOk) {
        free(rgb);
        free(alpha);
        free(spans);
        swTileCacheReject(c, room, "too many cache spans");
        return false;
    }

    run->rgb = rgb;
    run->alpha = alpha;
    run->spans = spans;
    run->spanCount = spanCount;
    /* Without the index the blit walks every span, which is only slower. */
    run->rowStart = (int32_t*) malloc((size_t) (h + 1) * sizeof(int32_t));
    if (run->rowStart != nullptr) {
        int32_t i = 0;

        for (int32_t y = 0; y <= h; y++) {
            while (i < spanCount && spans[i].y < y) i++;
            run->rowStart[y] = i;
        }
    }
    run->originX = minX;
    run->originY = minY;
    run->w = w;
    run->h = h;
    run->built = true;
    c->pixelsUsed += (int32_t) pixels;
    return true;
}

static void swTileCacheBuildAll(SWRenderer* r, Renderer* renderer) {
    SWTileCache* c = &r->tileCache;
    Runner* runner = renderer->runner;
    Room* room = runner != nullptr ? runner->currentRoom : nullptr;
    DataWin* dw = renderer->dataWin;
    bool scaled;
    int32_t sx, sy, us, vs;
    int32_t built = 0;

    if (room == nullptr) return;
    if (c->contentTried) return;
    if (c->runCount <= 0) {
        swTileCacheReject(c, room, "no tile runs");
        return;
    }
    if (r->tileCacheOverride) {
        swTileCacheReject(c, room, "already composing the cache");
        return;
    }
    if (!r->wvpValid) {
        swTileCacheReject(c, room, "no room projection");
        return;
    }
    if (ut_engine_draws_discarded(renderer)) {
        swTileCacheReject(c, room, "frame is not presented");
        return;
    }
    if (!r->blendEnabled) {
        swTileCacheReject(c, room, "alpha blending disabled");
        return;
    }
    if (r->blendMode != bm_normal) {
        swTileCacheReject(c, room, "blend mode is not normal");
        return;
    }
    if (r->fogEnabled) {
        swTileCacheReject(c, room, "fog enabled");
        return;
    }
    if (r->alphaTestEnabled) {
        swTileCacheReject(c, room, "alpha test enabled");
        return;
    }
    if (!r->colorWriteR || !r->colorWriteG || !r->colorWriteB ||
        !r->colorWriteA) {
        swTileCacheReject(c, room, "colour write mask set");
        return;
    }
    if (!swTileCacheCurrentScale(r, &scaled, &sx, &sy, &us, &vs)) {
        swTileCacheReject(c, room,
                          "view transform is not an integer translation");
        return;
    }

    c->contentTried = true;
    c->contentScaled = scaled;
    c->contentScaleXFix = sx;
    c->contentScaleYFix = sy;
    if (DataWin_isVersionAtLeast(dw, 2, 0, 0, 0)) {
        swTileCacheReject(c, room, "GMS2 tile layers");
        return;
    }

    r->tileCacheBusy = true;
    uint32_t buildStart = ut_usec();
    for (int32_t i = 0; c->runCount > i; i++) {
        if (swTileCacheBuildRun(r, renderer, room, &c->runs[i])) built++;
    }
    r->tileCacheBusy = false;
    if (built == 0) {
        swTileCacheReject(c, room, "no run could be composed");
        return;
    }

    c->scaled = scaled;
    c->scaleXFix = sx;
    c->scaleYFix = sy;
    c->uStep = us;
    c->vStep = vs;
    c->built = true;
    logInfo("SW: Tile cache %s: %d tiles in %d/%d runs, %u KB, %u ms\n",
            room->name != nullptr ? room->name : "?", (int) c->count,
            (int) built, (int) c->runCount,
            (unsigned) ((c->pixelsUsed * 3u) >> 10),
            (unsigned) ((ut_usec() - buildStart) / 1000u));
}

static bool swTileCacheCanBlit(SWRenderer* r) {
    if (!swTileCacheScaleMatches(r, &r->tileCache)) return false;
    if (!r->blendEnabled || r->blendMode != bm_normal) return false;
    if (r->fogEnabled || r->alphaTestEnabled) return false;
    return r->colorWriteR && r->colorWriteG &&
           r->colorWriteB && r->colorWriteA;
}

/* A run's row with see-through pixels: solid ones copied, a stretch at a
 * time, clear ones skipped, the others premultiplied over the target,
 * colour + target * (1 - coverage). */
static __attribute__((noinline)) void swPremulRow(uint16_t* dst, uint8_t* dstA,
                                                 const uint16_t* src,
                                                 const uint8_t* cov, int32_t n) {
    for (int32_t k = 0; k < n; k++) {
        uint32_t a = cov[k];
        uint16_t c, d;

        if (a == 0) {
            /* Clear texels, a word at a time once aligned. */
            while (k + 1 < n && ((uintptr_t) (cov + k + 1) & 3) &&
                   cov[k + 1] == 0)
                k++;
            if (!((uintptr_t) (cov + k + 1) & 3))
                while (k + 5 <= n &&
                       *(const SWWord*) (const void*) (cov + k + 1) == 0)
                    k += 4;
            continue;
        }
        if (a == 255) {
            int32_t e = k + 1;

            /* The run's end, a word of four texels at a time. */
            while (e < n && ((uintptr_t) (cov + e) & 3) && cov[e] == 255)
                e++;
            if (!((uintptr_t) (cov + e) & 3))
                while (e + 4 <= n &&
                       *(const SWWord*) (const void*) (cov + e) ==
                           0xffffffffu)
                    e += 4;
            while (e < n && cov[e] == 255) e++;
            if (e - k >= 16) {
                memcpy(dst + k, src + k, (size_t) (e - k) * sizeof(uint16_t));
            } else {
                for (int32_t j = k; j < e; j++) dst[j] = src[j];
            }
            if (dstA) memset(dstA + k, 255, (size_t) (e - k));
            k = e - 1;
            continue;
        }
        /* All three channels in one word, spread to 0x07E0F81F: each field
         * has room above it for the product and the carry, and a carry
         * fills its field (saturation). */
        c = src[k];
        d = dst[k];
        {
            uint32_t c32 = ((uint32_t) c | ((uint32_t) c << 16)) & 0x07E0F81Fu;
            uint32_t d32 = ((uint32_t) d | ((uint32_t) d << 16)) & 0x07E0F81Fu;
            uint32_t res = c32 + (((d32 * (32u - ((a + 4u) >> 3))) >> 5) &
                                  0x07E0F81Fu);
            /* The carry bits above each field; mostly none. */
            if (res & 0x08010020u)
                res |= (((res >> 5) & 0x00000801u) * 31u) |
                       (((res >> 6) & 0x00200000u) * 63u);
            res &= 0x07E0F81Fu;
            dst[k] = (uint16_t) (res | (res >> 16));
        }
        if (dstA) {
            uint32_t oa = a + swDiv255(dstA[k] * (255u - a));
            dstA[k] = (uint8_t) (oa > 255 ? 255 : oa);
        }
    }
}

/* An opaque run blitted over a large pending fill, as a room's floor over
 * its darkening is: the blit replaces the run's pixels, so they are marked
 * and the fill later skips them. False when the fill must be flushed as
 * usual first. */
static __attribute__((noinline)) bool
swFillHoleRun(SWRenderer* r, const SWTileCacheRun* run, int32_t offX,
              int32_t offY) {
    SWTarget* t = swCurrentTargetInfo(r);
    const SWPendingFill* f = &r->fills[0];
    int32_t y0 = r->clipY0 - run->originY - offY;
    int32_t y1 = r->clipY1 - run->originY - offY;
    int32_t xMin = r->clipX0 - run->originX - offX;
    int32_t xMax = r->clipX1 - run->originX - offX;
    uint16_t c;

    if (!r->fillPending || r->fillCount != 1 || r->fillTarget != t ||
        !r->blendEnabled || t->rgb == nullptr || t->alpha != nullptr ||
        t->w > SW_HOLE_W || t->h > SW_HOLE_H || run->alpha != nullptr ||
        run->rowStart == nullptr ||
        (f->x1 - f->x0) * (f->y1 - f->y0) < 4096)
        return false;
    if (!r->fillHoled) {
        /* Over one colour the fill is one cheap colour; flush it so. */
        if (swRectUniform(t, f->x0, f->y0, f->x1, f->y1, &c)) return false;
        memset(s_fillHoles[f->y0], 0,
               (size_t) (f->y1 - f->y0) * sizeof(s_fillHoles[0]));
        r->fillHoled = true;
    }
    if (y0 < f->y0 - run->originY - offY) y0 = f->y0 - run->originY - offY;
    if (y1 > f->y1 - run->originY - offY) y1 = f->y1 - run->originY - offY;
    if (y0 < 0) y0 = 0;
    if (y1 > run->h) y1 = run->h;
    for (int32_t y = y0; y < y1; y++) {
        uint32_t* bits = s_fillHoles[y + run->originY + offY];

        for (int32_t i = run->rowStart[y]; i < run->rowStart[y + 1]; i++) {
            const SWTileSpan* span = &run->spans[i];
            int32_t sx0 = span->x0 < xMin ? xMin : span->x0;
            int32_t sx1 = span->x1 > xMax ? xMax : span->x1;
            int32_t d0, d1;

            if (span->x0 >= xMax) break;
            if (sx1 <= sx0) continue;
            d0 = sx0 + run->originX + offX;
            d1 = sx1 + run->originX + offX;
            if (d0 < f->x0) d0 = f->x0;
            if (d1 > f->x1) d1 = f->x1;
            if (d0 < d1) {
                int32_t wa = d0 >> 5, wb = (d1 - 1) >> 5;
                uint32_t ma = ~0u << (d0 & 31);
                uint32_t mb = ~0u >> (31 - ((d1 - 1) & 31));

                if (wa == wb) {
                    bits[wa] |= ma & mb;
                } else {
                    bits[wa] |= ma;
                    for (int32_t w = wa + 1; w < wb; w++) bits[w] = ~0u;
                    bits[wb] |= mb;
                }
            }
        }
    }
    return true;
}

static void swTileCacheBlitRun(SWRenderer* r, const SWTileCacheRun* run) {
    SWTarget* t;
    int32_t offX, offY;

    if (r->axisFastScaled) {
        offX = r->axisScaleTxFix / 65536;
        offY = r->axisScaleTyFix / 65536;
    } else {
        offX = r->axisFastX;
        offY = r->axisFastY;
    }
    offX += r->tileCache.blitDx;
    offY += r->tileCache.blitDy;
    /* A holed fill stays pending: its target settled when it was queued. */
    if (swFillHoleRun(r, run, offX, offY)) t = swCurrentTargetInfo(r);
    else t = swCurrentTarget(r);
    if (t == nullptr || t->rgb == nullptr) return;
    /* Only the rows and spans in view: the rest of a wide room costs
     * nothing. Spans are in row order, and left to right within a row. */
    if (run->rowStart != nullptr) {
        int32_t y0 = r->clipY0 - run->originY - offY;
        int32_t y1 = r->clipY1 - run->originY - offY;
        int32_t xMin = r->clipX0 - run->originX - offX;
        int32_t xMax = r->clipX1 - run->originX - offX;

        if (y0 < 0) y0 = 0;
        if (y1 > run->h) y1 = run->h;
        for (int32_t y = y0; y < y1; y++) {
            int32_t i = run->rowStart[y], end = run->rowStart[y + 1];
            int32_t dy = y + run->originY + offY;

            for (; i < end; i++) {
                const SWTileSpan* span = &run->spans[i];
                int32_t sx0 = span->x0 < xMin ? xMin : span->x0;
                int32_t sx1 = span->x1 > xMax ? xMax : span->x1;

                if (span->x0 >= xMax) break;
                if (sx1 <= sx0) continue;
                if (run->alpha != nullptr) {
                    size_t di = (size_t) dy * (size_t) t->w +
                                (size_t) (sx0 + run->originX + offX);
                    size_t si = (size_t) y * (size_t) run->w + (size_t) sx0;

                    swPremulRow(t->rgb + di, t->alpha ? t->alpha + di : NULL,
                                run->rgb + si, run->alpha + si, sx1 - sx0);
                    continue;
                }
                memcpy(t->rgb + (size_t) dy * (size_t) t->w +
                           (size_t) (sx0 + run->originX + offX),
                       run->rgb + (size_t) y * (size_t) run->w + (size_t) sx0,
                       (size_t) (sx1 - sx0) * sizeof(uint16_t));
                if (t->alpha != nullptr)
                    memset(t->alpha + (size_t) dy * (size_t) t->w +
                               (size_t) (sx0 + run->originX + offX),
                           255, (size_t) (sx1 - sx0));
            }
        }
        return;
    }
    for (int32_t i = 0; run->spanCount > i; i++) {
        const SWTileSpan* span = &run->spans[i];
        int32_t dy = span->y + run->originY + offY;
        int32_t dx = span->x0 + run->originX + offX;
        int32_t x1 = span->x1 + run->originX + offX;
        int32_t srcX;

        if (dy < r->clipY0) continue;
        if (dy >= r->clipY1) break;
        if (dx < r->clipX0) dx = r->clipX0;
        if (x1 > r->clipX1) x1 = r->clipX1;
        if (x1 <= dx) continue;

        srcX = dx - (run->originX + offX);
        if (run->alpha != nullptr) {
            size_t di = (size_t) dy * (size_t) t->w + (size_t) dx;
            size_t si = (size_t) span->y * (size_t) run->w + (size_t) srcX;

            swPremulRow(t->rgb + di, t->alpha ? t->alpha + di : NULL,
                        run->rgb + si, run->alpha + si, x1 - dx);
            continue;
        }
        memcpy(t->rgb + (size_t) dy * (size_t) t->w + (size_t) dx,
               run->rgb + (size_t) span->y * (size_t) run->w + (size_t) srcX,
               (size_t) (x1 - dx) * sizeof(uint16_t));
        if (t->alpha != nullptr) {
            memset(t->alpha + (size_t) dy * (size_t) t->w + (size_t) dx,
                   255, (size_t) (x1 - dx));
        }
    }
}

static bool swTileCacheTry(SWRenderer* r, Renderer* renderer, RoomTile* tile,
                           float offsetX, float offsetY) {
    SWTileCache* c = &r->tileCache;
    Runner* runner = renderer->runner;
    Room* room = runner != nullptr ? runner->currentRoom : nullptr;
    SWTileCacheRun* run;
    int32_t k;

    if (!r->tileCacheViewDone) {
        r->tileCacheViewDone = true;
        r->tileCacheBuildTried = false;
        swTileCachePrepare(r, renderer);
    }

    if (!r->tileCacheBuildTried) {
        r->tileCacheBuildTried = true;
        swTileCacheBuildAll(r, renderer);
    }

    /* The rest of a run accepted at its first tile: the run's tiles are
     * consecutive drawables, so no code has run since those checks and they
     * still hold. Each tile was paying for them again, in software float on
     * the player: a 1200-tile room spent 10 ms a frame here. */
    if (c->nextTile < c->acceptedEnd && room != nullptr &&
        tile == &room->tiles[c->indices[c->nextTile]]) {
        c->nextTile++;
        return c->runs[c->nextRun].built;
    }
    if (!swTileCacheCanBlit(r)) {
        swTileCacheReject(c, room, "draw state changed after the build");
        return false;
    }
    if (room == nullptr || c->room != room || room->tiles == nullptr ||
        room->tileCount == 0) {
        swTileCacheReject(c, room, "room changed");
        return false;
    }
    if (0 > c->nextTile || c->nextTile >= c->count) return false;
    /* A hidden layer's run is skipped whole by the runner: carry on at the
     * run this tile starts. */
    if (tile != &room->tiles[c->indices[c->nextTile]]) {
        for (int32_t q = c->nextRun; q < c->runCount; q++) {
            if (c->runs[q].firstTile >= c->nextTile &&
                tile == &room->tiles[c->indices[c->runs[q].firstTile]]) {
                c->nextTile = c->runs[q].firstTile;
                c->nextRun = q;
                break;
            }
        }
    }
    if (tile != &room->tiles[c->indices[c->nextTile]]) {
        swTileCacheReject(c, room, "tiles drawn out of the cached order");
        c->nextTile = c->count;
        return false;
    }

    k = c->nextTile;
    while (c->nextRun < c->runCount &&
           k >= c->runs[c->nextRun].firstTile +
                c->runs[c->nextRun].tileCount)
        c->nextRun++;
    if (c->nextRun >= c->runCount || k < c->runs[c->nextRun].firstTile) {
        c->nextTile = c->count;
        return false;
    }
    run = &c->runs[c->nextRun];
    if (k == run->firstTile) {
        /* A draw event between runs may have put a drawable inside this run or
         * changed a tile layer; then the run cannot be blitted as a unit. */
        float ox, oy;
        bool mixed = false;

        if (!(swTileCacheInsideStillHidden(c, runner) ||
              swTileCacheWalkMatches(r, runner, room, false)) ||
            !swTileCacheRunLayersUsable(runner, c, run, &ox, &oy, &mixed)) {
            /* Layers that shift apart: from the next frame, a run per
             * depth, each blitted with its own layer's shift. */
            if (mixed && !c->splitDepth) {
                c->splitDepth = true;
                c->recapture = true;
            }
            c->nextTile = c->count;
            return false;
        }
        if (ox != offsetX || oy != offsetY ||
            !swTileCacheShiftPixels(r, ox, false, &c->blitDx) ||
            !swTileCacheShiftPixels(r, oy, true, &c->blitDy)) {
            swTileCacheReject(c, room, "tile layer shift is out of range");
            c->nextTile = c->count;
            return false;
        }
    }
    if (k == run->firstTile) c->acceptedEnd = run->firstTile + run->tileCount;
    c->nextTile++;
    if (!run->built) return false;
    /* A frame that will not be shown drops its screen draws, so the run is
     * not copied either: tile draws do not pass through the engine's own
     * discard check. */
    if (k == run->firstTile && !ut_engine_draws_discarded(renderer))
        swTileCacheBlitRun(r, run);
    return true;
}

static void swDrawTileDirect(Renderer* renderer, RoomTile* tile, float offsetX,
                             float offsetY) {
    SWTileDraw d;

    if (!swTileDrawResolve(renderer->dataWin, tile, offsetX, offsetY, &d))
        return;
    renderer->vtable->drawSpritePart(renderer, d.tpagIndex, d.atlasX, d.atlasY,
                                     d.srcW, d.srcH, d.drawX, d.drawY,
                                     tile->scaleX, tile->scaleY, 0.0f, 0.0f,
                                     0.0f, d.bgr, tile->alpha);
}

static void swDrawTile(Renderer* renderer, RoomTile* tile, float offsetX,
                       float offsetY) {
    SWRenderer* r = swRenderer(renderer);

    if (swTileCacheTry(r, renderer, tile, offsetX, offsetY)) return;
    swDrawTileDirect(renderer, tile, offsetX, offsetY);
}

/* The rest of a built run accepted at its first tile: its tiles are already
 * on the screen (or need not be), so the runner continues from the drawable
 * after the run, found by the walk that accepted it, instead of handing each
 * tile in. Walking a 1200-tile room tile by tile cost some 5 ms a frame on
 * the player. */
static int32_t swDrawTileRunRest(Renderer* renderer) {
    SWTileCache* c = &swRenderer(renderer)->tileCache;

    if (c->nextTile >= c->acceptedEnd || c->nextRun >= c->runCount ||
        !c->runs[c->nextRun].built)
        return -1;
    c->nextTile = c->acceptedEnd;
    return c->runs[c->nextRun].endDrawable;
}

static void swDrawSpritePos(Renderer* renderer, int32_t tpagIndex,
                            float x1, float y1, float x2, float y2,
                            float x3, float y3, float x4, float y4, float alpha) {
    SWRenderer* r = swRenderer(renderer);
    TexturePageItem* tpag;
    SWTexture* tex;
    if (!swResolveTexture(r, tpagIndex, &tpag, &tex)) return;

    float p0x, p0y, p1x, p1y, p2x, p2y, p3x, p3y;
    Matrix4f_transformPoint(&r->drawTransform, x1, y1, &p0x, &p0y);
    Matrix4f_transformPoint(&r->drawTransform, x2, y2, &p1x, &p1y);
    Matrix4f_transformPoint(&r->drawTransform, x3, y3, &p2x, &p2y);
    Matrix4f_transformPoint(&r->drawTransform, x4, y4, &p3x, &p3y);

    uint8_t a = swAlphaByte(alpha);
    float u0 = (float) tpag->sourceX;
    float v0 = (float) tpag->sourceY;
    float u1 = (float) (tpag->sourceX + tpag->sourceWidth);
    float v1 = (float) (tpag->sourceY + tpag->sourceHeight);

    // The arbitrary quad is split into two triangles, matching the GL batch's
    // 0,1,2 / 0,2,3 index order.
    swDrawTextureTriangle(r, tex, u0, v0, u1, v0, u1, v1, p0x, p0y, p1x, p1y, p2x, p2y, a);
    swDrawTextureTriangle(r, tex, u0, v0, u1, v1, u0, v1, p0x, p0y, p2x, p2y, p3x, p3y, a);
}

// ===[ Primitives ]===

static void swDrawRectangle(Renderer* renderer, float x1, float y1, float x2, float y2,
                            uint32_t color, float alpha, bool outline) {
    SWRenderer* r = swRenderer(renderer);
    uint8_t a = swAlphaByte(alpha);
    if (a == 0) return;
    if (outline) {
        swFillWorldRect(r, x1, y1, x2 + 1.0f, y1 + 1.0f, color, a);
        swFillWorldRect(r, x1, y2, x2 + 1.0f, y2 + 1.0f, color, a);
        swFillWorldRect(r, x1, y1 + 1.0f, x1 + 1.0f, y2, color, a);
        swFillWorldRect(r, x2, y1 + 1.0f, x2 + 1.0f, y2, color, a);
    } else {
        swFillWorldRect(r, x1, y1, x2 + 1.0f, y2 + 1.0f, color, a);
    }
}

static void swDrawRectangleColor(Renderer* renderer, float x1, float y1, float x2, float y2,
                                 uint32_t color1, uint32_t color2, uint32_t color3, uint32_t color4,
                                 float alpha, bool outline) {
    SWRenderer* r = swRenderer(renderer);
    uint8_t a = swAlphaByte(alpha);
    if (a == 0) return;

    if (outline) {
        swFillQuadColors(r, x1, y1, x2 + 1.0f, y1 + 1.0f, x2 + 1.0f, y1 + 1.0f, x1, y1 + 1.0f,
                         color1, color2, color2, color1, a);
        swFillQuadColors(r, x1, y2, x2 + 1.0f, y2, x2 + 1.0f, y2 + 1.0f, x1, y2 + 1.0f,
                         color4, color3, color3, color4, a);
        swFillQuadColors(r, x1, y1, x1 + 1.0f, y1, x1 + 1.0f, y2, x1, y2,
                         color1, color1, color4, color4, a);
        swFillQuadColors(r, x2, y1, x2 + 1.0f, y1, x2 + 1.0f, y2, x2, y2,
                         color2, color2, color3, color3, a);
    } else {
        swFillQuadColors(r, x1, y1, x2 + 1.0f, y1, x2 + 1.0f, y2 + 1.0f, x1, y2 + 1.0f,
                         color1, color2, color3, color4, a);
    }
}

static void swDrawLineColor(Renderer* renderer, float x1, float y1, float x2, float y2,
                            float width, uint32_t color1, uint32_t color2, float alpha) {
    SWRenderer* r = swRenderer(renderer);
    uint8_t a = swAlphaByte(alpha);
    if (a == 0 || width <= 0.0f) return;

    float dx = x2 - x1;
    float dy = y2 - y1;
    float len = sqrtf(dx * dx + dy * dy);
    if (len < 1e-6f) return;

    float px = -dy / len * width * 0.5f;
    float py = dx / len * width * 0.5f;

    swFillQuadColors(r,
                     x1 + px, y1 + py,
                     x1 - px, y1 - py,
                     x2 - px, y2 - py,
                     x2 + px, y2 + py,
                     color1, color1, color2, color2, a);
}

static void swDrawLine(Renderer* renderer, float x1, float y1, float x2, float y2,
                       float width, uint32_t color, float alpha) {
    swDrawLineColor(renderer, x1, y1, x2, y2, width, color, color, alpha);
}

static void swDrawTriangle(Renderer* renderer, float x1, float y1, float x2, float y2,
                           float x3, float y3, uint32_t color1, uint32_t color2, uint32_t color3,
                           float alpha, bool outline) {
    SWRenderer* r = swRenderer(renderer);
    uint8_t a = swAlphaByte(alpha);
    if (a == 0) return;

    if (outline) {
        swDrawLineColor(renderer, x1, y1, x2, y2, 1.0f, color1, color2, alpha);
        swDrawLineColor(renderer, x2, y2, x3, y3, 1.0f, color2, color3, alpha);
        swDrawLineColor(renderer, x3, y3, x1, y1, 1.0f, color3, color1, alpha);
        return;
    }

    if (color1 == color2 && color2 == color3) {
        swFillTriangleSolid(r, x1, y1, x2, y2, x3, y3, color1, a);
    } else {
        swFillTriangleGradient(r, x1, y1, x2, y2, x3, y3, color1, color2, color3, a);
    }
}

// ===[ Text ]===

static bool swResolveFontState(SWRenderer* r, Font* font, SWFontState* state) {
    DataWin* dw = r->base.dataWin;
    memset(state, 0, sizeof(*state));
    state->font = font;

    if (!font->isSpriteFont) {
        if (0 > font->tpagIndex || (uint32_t) font->tpagIndex >= dw->tpag.count) return false;
        state->fontTpag = &dw->tpag.items[font->tpagIndex];
    } else if (font->spriteIndex >= 0 && dw->sprt.count > (uint32_t) font->spriteIndex) {
        state->spriteFontSprite = &dw->sprt.sprites[font->spriteIndex];
    } else {
        return false;
    }
    return true;
}

static bool swResolveGlyph(SWRenderer* r, SWFontState* state, FontGlyph* glyph,
                           float cursorX, float cursorY,
                           SWTexture** outTex, TexturePageItem** outTpag,
                           float* outU0, float* outV0, float* outU1, float* outV1,
                           float* outLocalX0, float* outLocalY0) {
    DataWin* dw = r->base.dataWin;
    Font* font = state->font;

    if (font->isSpriteFont && state->spriteFontSprite) {
        Sprite* sprite = state->spriteFontSprite;
        int32_t glyphIndex = (int32_t)(glyph - font->glyphs);
        if (0 > glyphIndex || (uint32_t) glyphIndex >= sprite->textureCount) return false;
        int32_t tpagIdx = sprite->tpagIndices[glyphIndex];
        if (0 > tpagIdx || (uint32_t) tpagIdx >= dw->tpag.count) return false;
        TexturePageItem* tpag = &dw->tpag.items[tpagIdx];
        SWTexture* tex;
        if (!swEnsureTextureRect(r, tpag->texturePageId, tpag->sourceX, tpag->sourceY,
                                 glyph->sourceWidth, glyph->sourceHeight, &tex)) return false;

        *outTex = tex;
        *outTpag = tpag;
        *outU0 = (float) tpag->sourceX;
        *outV0 = (float) tpag->sourceY;
        *outU1 = (float) (tpag->sourceX + glyph->sourceWidth);
        *outV1 = (float) (tpag->sourceY + glyph->sourceHeight);
        *outLocalX0 = cursorX + (float) glyph->offset;
        *outLocalY0 = cursorY + (float) tpag->targetY - (float) font->spriteOriginYAdjust;
    } else {
        TexturePageItem* tpag = state->fontTpag;
        if (!tpag) return false;
        SWTexture* tex;
        if (!swEnsureTextureRect(r, tpag->texturePageId,
                                 tpag->sourceX + glyph->sourceX,
                                 tpag->sourceY + glyph->sourceY,
                                 glyph->sourceWidth, glyph->sourceHeight, &tex)) return false;

        *outTex = tex;
        *outTpag = tpag;
        *outU0 = (float) (tpag->sourceX + glyph->sourceX);
        *outV0 = (float) (tpag->sourceY + glyph->sourceY);
        *outU1 = (float) (tpag->sourceX + glyph->sourceX + glyph->sourceWidth);
        *outV1 = (float) (tpag->sourceY + glyph->sourceY + glyph->sourceHeight);
        *outLocalX0 = cursorX + (float) glyph->offset;
        *outLocalY0 = cursorY;
    }
    return true;
}

/* A 3x7 pixel font for ASCII 32-126, one row per byte with bit 2 the left
 * column. Capitals and digits use rows 0-4, lower case rows 1-4 with
 * ascenders in row 0 and descenders in rows 5-6. */
static const uint8_t swMiniFont[95][7] = {
    { 0, 0, 0, 0, 0, 0, 0 }, /* ' ' */
    { 2, 2, 2, 0, 2, 0, 0 }, /* '!' */
    { 5, 5, 0, 0, 0, 0, 0 }, /* '"' */
    { 5, 7, 5, 7, 5, 0, 0 }, /* '#' */
    { 3, 6, 2, 3, 6, 0, 0 }, /* '$' */
    { 4, 1, 2, 4, 1, 0, 0 }, /* '%' */
    { 2, 5, 2, 5, 3, 0, 0 }, /* '&' */
    { 2, 2, 0, 0, 0, 0, 0 }, /* "'" */
    { 1, 2, 2, 2, 1, 0, 0 }, /* '(' */
    { 4, 2, 2, 2, 4, 0, 0 }, /* ')' */
    { 0, 5, 2, 5, 0, 0, 0 }, /* '*' */
    { 0, 2, 7, 2, 0, 0, 0 }, /* '+' */
    { 0, 0, 0, 0, 2, 4, 0 }, /* ',' */
    { 0, 0, 7, 0, 0, 0, 0 }, /* '-' */
    { 0, 0, 0, 0, 2, 0, 0 }, /* '.' */
    { 1, 1, 2, 4, 4, 0, 0 }, /* '/' */
    { 7, 5, 5, 5, 7, 0, 0 }, /* '0' */
    { 2, 6, 2, 2, 7, 0, 0 }, /* '1' */
    { 6, 1, 2, 4, 7, 0, 0 }, /* '2' */
    { 6, 1, 2, 1, 6, 0, 0 }, /* '3' */
    { 5, 5, 7, 1, 1, 0, 0 }, /* '4' */
    { 7, 4, 6, 1, 6, 0, 0 }, /* '5' */
    { 3, 4, 7, 5, 7, 0, 0 }, /* '6' */
    { 7, 1, 2, 2, 2, 0, 0 }, /* '7' */
    { 7, 5, 7, 5, 7, 0, 0 }, /* '8' */
    { 7, 5, 7, 1, 6, 0, 0 }, /* '9' */
    { 0, 2, 0, 2, 0, 0, 0 }, /* ':' */
    { 0, 2, 0, 2, 4, 0, 0 }, /* ';' */
    { 1, 2, 4, 2, 1, 0, 0 }, /* '<' */
    { 0, 7, 0, 7, 0, 0, 0 }, /* '=' */
    { 4, 2, 1, 2, 4, 0, 0 }, /* '>' */
    { 6, 1, 2, 0, 2, 0, 0 }, /* '?' */
    { 2, 5, 7, 4, 3, 0, 0 }, /* '@' */
    { 2, 5, 7, 5, 5, 0, 0 }, /* 'A' */
    { 6, 5, 6, 5, 6, 0, 0 }, /* 'B' */
    { 3, 4, 4, 4, 3, 0, 0 }, /* 'C' */
    { 6, 5, 5, 5, 6, 0, 0 }, /* 'D' */
    { 7, 4, 6, 4, 7, 0, 0 }, /* 'E' */
    { 7, 4, 6, 4, 4, 0, 0 }, /* 'F' */
    { 3, 4, 5, 5, 3, 0, 0 }, /* 'G' */
    { 5, 5, 7, 5, 5, 0, 0 }, /* 'H' */
    { 7, 2, 2, 2, 7, 0, 0 }, /* 'I' */
    { 1, 1, 1, 5, 2, 0, 0 }, /* 'J' */
    { 5, 5, 6, 5, 5, 0, 0 }, /* 'K' */
    { 4, 4, 4, 4, 7, 0, 0 }, /* 'L' */
    { 5, 7, 7, 5, 5, 0, 0 }, /* 'M' */
    { 6, 5, 5, 5, 5, 0, 0 }, /* 'N' */
    { 2, 5, 5, 5, 2, 0, 0 }, /* 'O' */
    { 6, 5, 6, 4, 4, 0, 0 }, /* 'P' */
    { 2, 5, 5, 6, 3, 0, 0 }, /* 'Q' */
    { 6, 5, 6, 5, 5, 0, 0 }, /* 'R' */
    { 3, 4, 2, 1, 6, 0, 0 }, /* 'S' */
    { 7, 2, 2, 2, 2, 0, 0 }, /* 'T' */
    { 5, 5, 5, 5, 7, 0, 0 }, /* 'U' */
    { 5, 5, 5, 5, 2, 0, 0 }, /* 'V' */
    { 5, 5, 7, 7, 5, 0, 0 }, /* 'W' */
    { 5, 5, 2, 5, 5, 0, 0 }, /* 'X' */
    { 5, 5, 2, 2, 2, 0, 0 }, /* 'Y' */
    { 7, 1, 2, 4, 7, 0, 0 }, /* 'Z' */
    { 6, 4, 4, 4, 6, 0, 0 }, /* '[' */
    { 4, 4, 2, 1, 1, 0, 0 }, /* '\\' */
    { 3, 1, 1, 1, 3, 0, 0 }, /* ']' */
    { 2, 5, 0, 0, 0, 0, 0 }, /* '^' */
    { 0, 0, 0, 0, 7, 0, 0 }, /* '_' */
    { 4, 2, 0, 0, 0, 0, 0 }, /* '`' */
    { 0, 6, 3, 5, 7, 0, 0 }, /* 'a' */
    { 4, 4, 6, 5, 6, 0, 0 }, /* 'b' */
    { 0, 3, 4, 4, 3, 0, 0 }, /* 'c' */
    { 1, 1, 3, 5, 3, 0, 0 }, /* 'd' */
    { 0, 2, 7, 4, 3, 0, 0 }, /* 'e' */
    { 3, 4, 7, 4, 4, 0, 0 }, /* 'f' */
    { 0, 3, 5, 5, 3, 1, 6 }, /* 'g' */
    { 4, 4, 6, 5, 5, 0, 0 }, /* 'h' */
    { 2, 0, 6, 2, 7, 0, 0 }, /* 'i' */
    { 1, 0, 1, 1, 1, 5, 2 }, /* 'j' */
    { 4, 5, 6, 6, 5, 0, 0 }, /* 'k' */
    { 6, 2, 2, 2, 7, 0, 0 }, /* 'l' */
    { 0, 6, 7, 5, 5, 0, 0 }, /* 'm' */
    { 0, 6, 5, 5, 5, 0, 0 }, /* 'n' */
    { 0, 2, 5, 5, 2, 0, 0 }, /* 'o' */
    { 0, 6, 5, 5, 6, 4, 4 }, /* 'p' */
    { 0, 3, 5, 5, 3, 1, 1 }, /* 'q' */
    { 0, 5, 6, 4, 4, 0, 0 }, /* 'r' */
    { 0, 3, 4, 1, 6, 0, 0 }, /* 's' */
    { 2, 7, 2, 2, 1, 0, 0 }, /* 't' */
    { 0, 5, 5, 5, 3, 0, 0 }, /* 'u' */
    { 0, 5, 5, 5, 2, 0, 0 }, /* 'v' */
    { 0, 5, 5, 7, 5, 0, 0 }, /* 'w' */
    { 0, 5, 2, 2, 5, 0, 0 }, /* 'x' */
    { 0, 5, 5, 5, 3, 1, 6 }, /* 'y' */
    { 0, 7, 1, 2, 7, 0, 0 }, /* 'z' */
    { 3, 2, 6, 2, 3, 0, 0 }, /* '{' */
    { 2, 2, 2, 2, 2, 0, 0 }, /* '|' */
    { 6, 2, 3, 2, 6, 0, 0 }, /* '}' */
    { 0, 6, 3, 0, 0, 0, 0 }, /* '~' */
};

/* rowScale stretches the glyph's rows: 1 is the font as drawn, 2 doubles
 * every row, 1.5 doubles every other one. */
static void swDrawMiniGlyph(SWRenderer* r, uint16_t ch, float lx, float ly,
                            float rowScale, uint32_t color, uint8_t alpha) {
    const Matrix4f* m = &r->drawTransform;
    SWTarget* t = swCurrentTarget(r);
    SWColorState cs;
    int32_t ix = (int32_t) ceilf(m->m[0] * lx + m->m[12] - 0.5f);
    int32_t iy = (int32_t) ceilf(m->m[5] * ly + m->m[13] - 0.5f);

    if (!t || !t->rgb || ch < 32 || ch > 126) return;
    swColorStateInit(&cs, color, alpha);
    for (int32_t row = 0; row < 7; row++) {
        uint8_t bits = swMiniFont[ch - 32][row];
        int32_t y0 = iy + (int32_t) ((float) row * rowScale);
        int32_t y1 = iy + (int32_t) ((float) (row + 1) * rowScale);

        if (bits == 0) continue;
        for (int32_t y = y0; y < y1; y++) {
            if (y < r->clipY0 || y >= r->clipY1) continue;
            for (int32_t col = 0; col < 3; col++) {
                int32_t x = ix + col;

                if ((bits & (4 >> col)) && x >= r->clipX0 && x < r->clipX1)
                    swBlendTexel(r, t, y * t->w + x, 0xFFFF, 255, &cs);
            }
        }
    }
}

static void swDrawTextInternal(Renderer* renderer, const char* text, float x, float y,
                               float xscale, float yscale, float angleDeg, float lineSeparation,
                               uint32_t c1, uint32_t c2, uint32_t c3, uint32_t c4, float alpha) {
    SWRenderer* r = swRenderer(renderer);
    DataWin* dw = renderer->dataWin;
    int32_t fontIndex = renderer->drawFont;
    if (0 > fontIndex || dw->font.count <= (uint32_t) fontIndex) return;

    /* The bubble writer may draw its text taller than the game does, where
     * the bubble has room (ut_fastpath.c): the mini font's rows stretch.
     * Other fonts' bubble text at its own size on the half-size battle
     * screen (dense) is drawn four times over, so every texel row and
     * column reaches a pixel: point sampling alone keeps every other one,
     * and a font's one-texel strokes vanish. */
    bool inBubble = false, mini = false, dense = false;
    if (r->bubbleCount > 0 && angleDeg == 0.0f && swHalfScale(r)) {
        for (int32_t i = 0; i < r->bubbleCount; i++) {
            const SWBubble* b = &r->bubbles[i];
            if (x >= b->x0 && x < b->x1 && y >= b->y0 && y < b->y1)
                inBubble = true;
        }
    }
    if (inBubble && xscale == 1.0f &&
        (yscale == 1.0f || yscale == 1.5f || yscale == 2.0f) &&
        dw->font.fonts[fontIndex].name != nullptr &&
        strcmp(dw->font.fonts[fontIndex].name, "fnt_plain") == 0)
        mini = true;
    dense = inBubble && !mini && xscale == 1.0f && yscale == 1.0f;

    Font* font = &dw->font.fonts[fontIndex];
    SWFontState fontState;
    if (!swResolveFontState(r, font, &fontState)) return;

    int32_t textLen = (int32_t) strlen(text);
    if (textLen == 0) return;

    int32_t lineCount = TextUtils_countLines(text, textLen);
    float scaleX = font->scaleX != 0.0f ? font->scaleX : 1.0f;
    float scaleY = font->scaleY != 0.0f ? font->scaleY : 1.0f;
    float lineStride = (0.0f > lineSeparation) ? TextUtils_lineStride(font) : (lineSeparation / scaleY);

    float totalHeight = (float) lineCount * lineStride;
    float valignOffset = 0.0f;
    if (renderer->drawValign == 1) valignOffset = -totalHeight / 2.0f;
    else if (renderer->drawValign == 2) valignOffset = -totalHeight;

    float angleRad = -angleDeg * ((float) M_PI / 180.0f);
    bool straight = angleDeg == 0.0f;
    float sx = xscale * scaleX;
    float sy = yscale * scaleY;
    Matrix4f transform;
    if (!straight)
        Matrix4f_setTransform2D(&transform, x, y, sx, sy, angleRad);
    else
        Matrix4f_identity(&transform);

    float cursorY = valignOffset - (float) font->ascenderOffset;
    int32_t lineStart = 0;
    uint8_t alphaByte = swAlphaByte(alpha);

    bool needsLerp = c1 != c2 || c2 != c3 || c3 != c4;

    for (int32_t lineIdx = 0; lineIdx < lineCount; lineIdx++) {
        int32_t lineEnd = lineStart;
        while (textLen > lineEnd && !TextUtils_isNewlineChar(text[lineEnd])) lineEnd++;
        int32_t lineLen = lineEnd - lineStart;

        float lineWidth = 0.0f;
        if (renderer->drawHalign != 0 || needsLerp)
            lineWidth = TextUtils_measureLineWidth(font, text + lineStart, lineLen);
        float halignOffset = 0.0f;
        if (renderer->drawHalign == 1) halignOffset = -lineWidth / 2.0f;
        else if (renderer->drawHalign == 2) halignOffset = -lineWidth;

        float cursorX = halignOffset;
        float gradientX = 0.0f;
        int32_t pos = 0;
        uint16_t ch = 0;
        bool hasCh = false;
        if (lineLen > pos) {
            ch = TextUtils_decodeUtf8(text + lineStart, lineLen, &pos);
            hasCh = true;
        }

        while (hasCh) {
            FontGlyph* glyph = TextUtils_findGlyph(font, ch);
            uint16_t nextCh = 0;
            bool hasNext = lineLen > pos;
            if (hasNext) nextCh = TextUtils_decodeUtf8(text + lineStart, lineLen, &pos);

            if (glyph != nullptr) {
                uint32_t cc1 = c1, cc2 = c2, cc3 = c3, cc4 = c4;
                if (needsLerp) {
                    float advance = (float) glyph->shift;
                    float leftFrac = lineWidth > 0.0f ? gradientX / lineWidth : 0.0f;
                    float rightFrac = lineWidth > 0.0f ? (gradientX + advance) / lineWidth : 1.0f;

                    cc1 = (uint32_t) Color_lerp((int32_t) c1, (int32_t) c2, leftFrac);
                    cc2 = (uint32_t) Color_lerp((int32_t) c1, (int32_t) c2, rightFrac);
                    cc3 = (uint32_t) Color_lerp((int32_t) c4, (int32_t) c3, rightFrac);
                    cc4 = (uint32_t) Color_lerp((int32_t) c4, (int32_t) c3, leftFrac);
                }

                bool drew = false;
                if (mini && ch >= 32 && ch <= 126) {
                    swDrawMiniGlyph(r, ch, x + cursorX * sx,
                                    y + cursorY * sy, yscale, cc1, alphaByte);
                    drew = true;
                } else if (glyph->sourceWidth != 0 && glyph->sourceHeight != 0) {
                    SWTexture* tex;
                    TexturePageItem* tpag;
                    float u0, v0, u1, v1, localX0, localY0;
                    if (swResolveGlyph(r, &fontState, glyph, cursorX, cursorY,
                                       &tex, &tpag, &u0, &v0, &u1, &v1, &localX0, &localY0)) {
                        float localX1 = localX0 + (float) glyph->sourceWidth;
                        float localY1 = localY0 + (float) glyph->sourceHeight;
                        float p0x, p0y, p1x, p1y, p2x, p2y, p3x, p3y;
                        if (straight) {
                            p0x = x + localX0 * sx;
                            p0y = y + localY0 * sy;
                            p1x = x + localX1 * sx;
                            p1y = p0y;
                            p2x = p1x;
                            p2y = y + localY1 * sy;
                            p3x = p0x;
                            p3y = p2y;
                        } else {
                            swTransformLocal(&transform, localX0, localY0, &p0x, &p0y);
                            swTransformLocal(&transform, localX1, localY0, &p1x, &p1y);
                            swTransformLocal(&transform, localX1, localY1, &p2x, &p2y);
                            swTransformLocal(&transform, localX0, localY1, &p3x, &p3y);
                        }
                        s_drawingText = true;
                        swDrawTextureQuad(r, tex, u0, v0, u1, v1,
                                          p0x, p0y, p1x, p1y, p2x, p2y, p3x, p3y,
                                          cc1, cc2, cc3, cc4, alphaByte, needsLerp);
                        /* The copies start a texel into the glyph and a
                         * game pixel over, at the same scale: the screen's
                         * pixels then land on the texels the first draw
                         * stepped over, and nothing outside the glyph is
                         * read. */
                        for (int32_t k = 1; dense && straight && sx == 1.0f &&
                                            sy == 1.0f && k < 4; k++) {
                            float ox = (float) (k & 1), oy = (float) (k >> 1);

                            if (u1 - u0 <= ox || v1 - v0 <= oy) continue;
                            swDrawTextureQuad(r, tex, u0 + ox, v0 + oy, u1, v1,
                                              p0x + ox, p0y + oy, p1x, p1y + oy,
                                              p2x, p2y, p3x + ox, p3y,
                                              cc1, cc2, cc3, cc4, alphaByte, needsLerp);
                        }
                        s_drawingText = false;
                        drew = true;
                        r->stats.glyph_calls++;
                    }
                }

                cursorX += glyph->shift;
                gradientX += glyph->shift;
                if (drew && hasNext) {
                    float kern = TextUtils_getKerningOffset(glyph, nextCh);
                    cursorX += kern;
                    gradientX += kern;
                }
            }

            ch = nextCh;
            hasCh = hasNext;
        }

        cursorY += lineStride;
        if (textLen > lineEnd) lineStart = TextUtils_skipNewline(text, lineEnd, textLen);
        else lineStart = lineEnd;
    }
}

static void swDrawText(Renderer* renderer, const char* text, float x, float y,
                       float xscale, float yscale, float angleDeg, float lineSeparation) {
    swDrawTextInternal(renderer, text, x, y, xscale, yscale, angleDeg, lineSeparation,
                       renderer->drawColor, renderer->drawColor, renderer->drawColor, renderer->drawColor,
                       renderer->drawAlpha);
}

static void swDrawTextColor(Renderer* renderer, const char* text, float x, float y,
                            float xscale, float yscale, float angleDeg,
                            int32_t c1, int32_t c2, int32_t c3, int32_t c4,
                            float alpha, float lineSeparation) {
    swDrawTextInternal(renderer, text, x, y, xscale, yscale, angleDeg, lineSeparation,
                       (uint32_t) c1, (uint32_t) c2, (uint32_t) c3, (uint32_t) c4, alpha);
}

// ===[ Tiling ]===

static struct {
    SWTexture w;
    const SWTexture* src;
    const uint16_t* srcRgb;
    int32_t srcX0, srcW, n;
} s_wide[2];
static int s_wideNext;

/* Empties the wide textures: freed with the renderer that made them, and
 * only forgotten by a new one, whose heap is not the one they came from. */
static void swWideReset(bool release) {
    for (int32_t i = 0; release && i < 2; i++) {
        free(s_wide[i].w.rgb);
        free(s_wide[i].w.alpha);
        free(s_wide[i].w.spans);
        free(s_wide[i].w.spanRow);
    }
    memset(s_wide, 0, sizeof s_wide);
    s_wideNext = 0;
}

/* t's columns with the n tiles of a row laid side by side: the texels
 * before the tile's source, starting at page column srcX0 and srcW wide,
 * then the source n times, then the texels after it. A row of tiles drawn
 * from it is one draw with every pixel sampling the texel it would have.
 * Two are kept, rebuilt when the texture is reloaded; NULL for a mask
 * texture or no memory. */
static SWTexture* swWideTexture(const SWTexture* t, int32_t srcX0,
                                int32_t srcW, int32_t n) {
    int32_t lead = srcX0 - t->cropX;
    int32_t tail = t->w - lead - srcW;
    int32_t w = lead + n * srcW + tail;
    SWTexture* wt;

    if (t->mask || lead < 0 || tail < 0 || srcW <= 0) return NULL;
    for (int32_t i = 0; i < 2; i++) {
        if (s_wide[i].src == t && s_wide[i].srcRgb == t->rgb &&
            s_wide[i].srcX0 == srcX0 && s_wide[i].srcW == srcW &&
            s_wide[i].n >= n && s_wide[i].w.cropX == t->cropX &&
            s_wide[i].w.cropY == t->cropY && s_wide[i].w.h == t->h)
            return &s_wide[i].w;
    }
    wt = &s_wide[s_wideNext++ & 1].w;
    free(wt->rgb);
    free(wt->alpha);
    free(wt->spans);
    free(wt->spanRow);
    memset(&s_wide[(s_wideNext - 1) & 1], 0, sizeof s_wide[0]);
    wt->rgb = (uint16_t*) swCacheMalloc((size_t) w * (size_t) t->h * 2u);
    wt->alpha = t->alpha ? (uint8_t*) swCacheMalloc((size_t) w * (size_t) t->h)
                         : NULL;
    if (!wt->rgb || (t->alpha && !wt->alpha)) {
        free(wt->rgb);
        free(wt->alpha);
        wt->rgb = NULL;
        wt->alpha = NULL;
        ut_heap_clear_oom();
        return NULL;
    }
    for (int32_t y = 0; y < t->h; y++) {
        const uint16_t* sr = t->rgb + (size_t) y * (size_t) t->w;
        uint16_t* dr = wt->rgb + (size_t) y * (size_t) w;
        const uint8_t* sa = t->alpha ? t->alpha + (size_t) y * (size_t) t->w
                                     : NULL;
        uint8_t* da = wt->alpha ? wt->alpha + (size_t) y * (size_t) w : NULL;

        memcpy(dr, sr, (size_t) lead * 2u);
        if (sa) memcpy(da, sa, (size_t) lead);
        for (int32_t i = 0; i < n; i++) {
            memcpy(dr + lead + i * srcW, sr + lead, (size_t) srcW * 2u);
            if (sa) memcpy(da + lead + i * srcW, sa + lead, (size_t) srcW);
        }
        memcpy(dr + lead + n * srcW, sr + lead + srcW, (size_t) tail * 2u);
        if (sa) memcpy(da + lead + n * srcW, sa + lead + srcW, (size_t) tail);
    }
    wt->w = w;
    wt->h = t->h;
    wt->cropX = t->cropX;
    wt->cropY = t->cropY;
    wt->loaded = true;
    wt->gen = ++s_texGen;
    s_wide[(s_wideNext - 1) & 1].src = t;
    s_wide[(s_wideNext - 1) & 1].srcRgb = t->rgb;
    s_wide[(s_wideNext - 1) & 1].srcX0 = srcX0;
    s_wide[(s_wideNext - 1) & 1].srcW = srcW;
    s_wide[(s_wideNext - 1) & 1].n = n;
    return wt;
}

static void swDrawSpriteTiled(Renderer* renderer, int32_t tpagIndex,
                              float originX, float originY, float x, float y,
                              float xscale, float yscale, bool tileX, bool tileY,
                              float roomW, float roomH, uint32_t color, float alpha) {
    SWRenderer* r = swRenderer(renderer);
    TexturePageItem* tpag;
    SWTexture* tex;
    if (!swResolveTexture(r, tpagIndex, &tpag, &tex)) return;

    float ax = swAbsf(xscale);
    float ay = swAbsf(yscale);
    float tileW = (float) tpag->boundingWidth * ax;
    float tileH = (float) tpag->boundingHeight * ay;
    if (tileW <= 0.0f || tileH <= 0.0f) return;

    float startX, endX, startY, endY;
    if (tileX) {
        startX = fmodf(x - originX * ax, tileW);
        if (startX > 0.0f) startX -= tileW;
        endX = roomW;
    } else {
        startX = x - originX * ax;
        endX = startX + tileW;
    }
    if (tileY) {
        startY = fmodf(y - originY * ay, tileH);
        if (startY > 0.0f) startY -= tileH;
        endY = roomH;
    } else {
        startY = y - originY * ay;
        endY = startY + tileH;
    }
    if (startX >= endX || startY >= endY) return;

    float localX0 = (float) tpag->targetX - originX;
    float localY0 = (float) tpag->targetY - originY;
    float quadOffX = originX * ax + xscale * localX0;
    float quadOffY = originY * ay + yscale * localY0;
    float quadW = xscale * (float) tpag->targetWidth;
    float quadH = yscale * (float) tpag->targetHeight;

    float spanX = endX - startX;
    float spanY = endY - startY;
    if (spanX / tileW > 4096.0f || spanY / tileH > 4096.0f) {
        if (!r->warnedTiledLimit) {
            logWarn("SW: Tiled draw exceeds 4096 tiles, skipping\n");
            r->warnedTiledLimit = true;
        }
        return;
    }

    int32_t tilesX = (int32_t)(spanX / tileW) + 1;
    int32_t tilesY = (int32_t)(spanY / tileH) + 1;
    /* Narrow tiles that meet edge to edge a whole number of pixels apart on
     * screen: the ones in view, as one draw from a texture of them side by
     * side. A strip a few pixels wide otherwise costs a row's setup for
     * every few pixels. */
    const float* m = r->drawTransform.m;
    int32_t i0 = 0, n = 0, period;
    SWTexture* wide = NULL;

    if (tileX && xscale > 0.0f && r->axisAligned && m[0] > 0.0f &&
        tpag->targetX == 0 && tpag->targetWidth == tpag->boundingWidth &&
        tpag->sourceWidth <= 32 && swFloatIsInt(tileW * m[0], &period) &&
        period > 0) {
        float x0 = (startX + quadOffX) * m[0] + m[12];
        int32_t i1 = tilesX;

        while (i1 > 0 && startX + (float) (i1 - 1) * tileW >= endX) i1--;
        i0 = (int32_t) floorf(((float) r->clipX0 - x0) / (float) period);
        if (i0 < 0) i0 = 0;
        if ((int32_t) ((float) r->clipX1 - x0) / period + 1 < i1)
            i1 = (int32_t) ((float) r->clipX1 - x0) / period + 1;
        n = i1 - i0;
        if (n >= 2) wide = swWideTexture(tex, tpag->sourceX,
                                         tpag->sourceWidth, n);
    }

    for (int32_t iy = 0; iy < tilesY; iy++) {
        float dy = startY + (float) iy * tileH;
        if (dy >= endY) break;
        if (wide) {
            swDrawTextureRectRaw(r, wide, tpag->sourceX, tpag->sourceY,
                                 tpag->sourceWidth * n, tpag->sourceHeight,
                                 startX + (float) i0 * tileW + quadOffX,
                                 dy + quadOffY, quadW * (float) n, quadH,
                                 color, alpha);
            continue;
        }
        for (int32_t ix = 0; ix < tilesX; ix++) {
            float dx = startX + (float) ix * tileW;
            if (dx >= endX) break;
            float qx = dx + quadOffX;
            float qy = dy + quadOffY;
            swDrawTextureRectRaw(r, tex, tpag->sourceX, tpag->sourceY,
                                 tpag->sourceWidth, tpag->sourceHeight,
                                 qx, qy, quadW, quadH, color, alpha);
        }
    }
}

static void swDrawTiledPart(Renderer* renderer, int32_t tpagIndex,
                            int32_t srcX, int32_t srcY, int32_t srcW, int32_t srcH,
                            float dstX, float dstY, float dstW, float dstH,
                            uint32_t color, float alpha) {
    SWRenderer* r = swRenderer(renderer);
    TexturePageItem* tpag;
    SWTexture* tex;
    if (!swResolveTexture(r, tpagIndex, &tpag, &tex)) return;
    if (srcW <= 0 || srcH <= 0 || dstW <= 0.0f || dstH <= 0.0f) return;

    if (dstW / (float) srcW > 4096.0f || dstH / (float) srcH > 4096.0f) {
        if (!r->warnedTiledLimit) {
            logWarn("SW: Tiled part exceeds 4096 tiles, skipping\n");
            r->warnedTiledLimit = true;
        }
        return;
    }

    for (float oy = 0.0f; oy < dstH; oy += (float) srcH) {
        int32_t h = srcH;
        if (oy + (float) h > dstH) h = (int32_t)(dstH - oy);
        for (float ox = 0.0f; ox < dstW; ox += (float) srcW) {
            int32_t w = srcW;
            if (ox + (float) w > dstW) w = (int32_t)(dstW - ox);
            swDrawTextureRectRaw(r, tex, srcX, srcY, w, h,
                                 dstX + ox, dstY + oy, (float) w, (float) h, color, alpha);
        }
    }
}

// ===[ Surfaces ]===

static void swComputeSurfaceScale(int32_t logicalW, int32_t logicalH,
                                  int32_t* outW, int32_t* outH, float* outSx, float* outSy) {
    if (logicalW < 1) logicalW = 1;
    if (logicalH < 1) logicalH = 1;

    float s = 1.0f;
    if (logicalW > SW_RENDERER_WIDTH) s = (float) SW_RENDERER_WIDTH / (float) logicalW;
    if ((float) logicalH * s > (float) SW_RENDERER_HEIGHT) s = (float) SW_RENDERER_HEIGHT / (float) logicalH;

    int32_t w = (int32_t)((float) logicalW * s + 0.5f);
    int32_t h = (int32_t)((float) logicalH * s + 0.5f);
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    if (w > SW_RENDERER_WIDTH) w = SW_RENDERER_WIDTH;
    if (h > SW_RENDERER_HEIGHT) h = SW_RENDERER_HEIGHT;

    *outW = w;
    *outH = h;
    *outSx = (float) w / (float) logicalW;
    *outSy = (float) h / (float) logicalH;
}

static void swTargetAlloc(SWTarget* t, int32_t logicalW, int32_t logicalH) {
    int32_t w, h;
    float sx, sy;
    swComputeSurfaceScale(logicalW, logicalH, &w, &h, &sx, &sy);
    t->logicalW = logicalW;
    t->logicalH = logicalH;
    t->w = w;
    t->h = h;
    t->sx = sx;
    t->sy = sy;
    t->rgb = (uint16_t*) calloc((size_t) w * (size_t) h, sizeof(uint16_t));
    t->alpha = (uint8_t*) calloc((size_t) w * (size_t) h, 1);
}

static void swTargetFree(SWTarget* t) {
    free(t->rgb);
    free(t->alpha);
    free(t->alphaSpare);
    t->rgb = nullptr;
    t->alpha = nullptr;
    t->alphaSpare = nullptr;
    t->w = 0;
    t->h = 0;
}

static int32_t swCreateSurface(Renderer* renderer, int32_t width, int32_t height) {
    SWRenderer* r = swRenderer(renderer);
    if (width <= 0 || height <= 0) return -1;

    uint32_t id = UINT32_MAX;
    for (uint32_t i = 0; i < r->surfaceCount; i++) {
        if (!r->surfaces[i].used) { id = i; break; }
    }
    if (id == UINT32_MAX) {
        id = r->surfaceCount;
        r->surfaceCount++;
        r->surfaces = (SWSurface*) realloc(r->surfaces, r->surfaceCount * sizeof(SWSurface));
        memset(&r->surfaces[id], 0, sizeof(SWSurface));
    }

    SWSurface* s = &r->surfaces[id];
    s->used = true;
    swTargetAlloc(&s->target, width, height);
    logInfo("SW: Created surface %u (%dx%d logical, %dx%d physical)\n",
            id, width, height, s->target.w, s->target.h);
    return (int32_t) id;
}

static bool swSurfaceExists(Renderer* renderer, int32_t surfaceID) {
    SWRenderer* r = swRenderer(renderer);
    return surfaceID >= 0 && (uint32_t) surfaceID < r->surfaceCount && r->surfaces[surfaceID].used;
}

static int32_t swEnsureApplicationSurface(Renderer* renderer, int32_t width, int32_t height) {
    SWRenderer* r = swRenderer(renderer);
    int32_t id = renderer->runner->applicationSurfaceId;
    if (id < 0 || (uint32_t) id >= r->surfaceCount || !r->surfaces[id].used) {
        id = swCreateSurface(renderer, width, height);
        renderer->runner->applicationSurfaceId = id;
        return id;
    }
    if (r->surfaces[id].target.logicalW != width || r->surfaces[id].target.logicalH != height) {
        renderer->vtable->surfaceResize(renderer, id, width, height);
    }
    return id;
}

static void swSurfaceResize(Renderer* renderer, int32_t surfaceID, int32_t width, int32_t height) {
    swFlushFill(swRenderer(renderer));
    SWRenderer* r = swRenderer(renderer);
    if (!swSurfaceExists(renderer, surfaceID) || width <= 0 || height <= 0) return;
    SWSurface* s = &r->surfaces[surfaceID];
    if (s->target.logicalW == width && s->target.logicalH == height) return;

    if (r->swappedSurface == surfaceID) r->swappedSurface = -1;
    swTargetFree(&s->target);
    swTargetAlloc(&s->target, width, height);
    if (r->targetSurface == surfaceID) swSetClipFull(r, &s->target);
    logInfo("SW: Resized surface %d to %dx%d (%dx%d physical)\n",
            surfaceID, width, height, s->target.w, s->target.h);
}

static void swSurfaceFree(Renderer* renderer, int32_t surfaceID) {
    swFlushFill(swRenderer(renderer));
    SWRenderer* r = swRenderer(renderer);
    if (!swSurfaceExists(renderer, surfaceID)) return;
    if (surfaceID == renderer->runner->applicationSurfaceId) return;

    SWSurface* s = &r->surfaces[surfaceID];
    if (r->swappedSurface == surfaceID) r->swappedSurface = -1;
    swTargetFree(&s->target);
    s->used = false;
    if (r->targetSurface == surfaceID) {
        r->targetSurface = -1;
        swSetClipFull(r, &r->host);
    }
    logInfo("SW: Freed surface %d\n", surfaceID);
}

static float swGetSurfaceWidth(Renderer* renderer, int32_t surfaceID) {
    SWRenderer* r = swRenderer(renderer);
    if (!swSurfaceExists(renderer, surfaceID)) return 0.0f;
    return (float) r->surfaces[surfaceID].target.logicalW;
}

static float swGetSurfaceHeight(Renderer* renderer, int32_t surfaceID) {
    SWRenderer* r = swRenderer(renderer);
    if (!swSurfaceExists(renderer, surfaceID)) return 0.0f;
    return (float) r->surfaces[surfaceID].target.logicalH;
}

static bool swSetRenderTarget(Renderer* renderer, int32_t surfaceID, bool implicitApplicationSurface) {
    SWRenderer* r = swRenderer(renderer);
    if (!swSurfaceExists(renderer, surfaceID)) return false;

    int32_t viewCurrent = 0;
    if (renderer->runner->viewsEnabled) viewCurrent = renderer->runner->viewCurrent;
    RuntimeView* view = &renderer->runner->views[viewCurrent];
    renderer->cameraCurrent = view->cameraId;
    GMLCamera* camera = Runner_getCameraById(renderer->runner, renderer->cameraCurrent);
    if (!camera) return false;

    r->targetSurface = surfaceID;
    SWSurface* s = &r->surfaces[surfaceID];

    if (surfaceID == renderer->runner->applicationSurfaceId && implicitApplicationSurface) {
        r->base.CPortX = renderer->CPortX;
        r->base.CPortY = renderer->CPortY;
        r->base.CPortW = renderer->CPortW;
        r->base.CPortH = renderer->CPortH;
        r->tileCacheViewDone = false;
            r->tileCacheBuildTried = false;
        swApplyProjection((Renderer*) r, &camera->viewMatrix, &camera->projectionMatrix);
        swSetClipToPort(r, &s->target);
        return true;
    }

    if (surfaceID == view->surfaceId) {
        r->tileCacheViewDone = false;
            r->tileCacheBuildTried = false;
        r->base.CPortX = 0;
        r->base.CPortY = 0;
        r->base.CPortW = s->target.logicalW;
        r->base.CPortH = s->target.logicalH;
        swApplyProjection((Renderer*) r, &camera->viewMatrix, &camera->projectionMatrix);
        swSetClipFull(r, &s->target);
        return true;
    }

    renderer->cameraCurrent = SURFACE_CAMERA;
    GMLCamera* surfaceCam = &renderer->runner->surfaceCamera;
    surfaceCam->allocated = true;
    surfaceCam->viewX = 0.0f;
    surfaceCam->viewY = 0.0f;
    surfaceCam->viewWidth = (float) s->target.logicalW;
    surfaceCam->viewHeight = (float) s->target.logicalH;
    surfaceCam->borderX = 0;
    surfaceCam->borderY = 0;
    surfaceCam->speedX = 0;
    surfaceCam->speedY = 0;
    surfaceCam->objectId = -1;
    surfaceCam->viewAngle = 0;
    Runner_updateCameraViewSimple(surfaceCam);

    r->base.CPortX = 0;
    r->base.CPortY = 0;
    r->base.CPortW = s->target.logicalW;
    r->base.CPortH = s->target.logicalH;
    swApplyProjection((Renderer*) r, &surfaceCam->viewMatrix, &surfaceCam->projectionMatrix);
    swSetClipFull(r, &s->target);
    return true;
}

static void swDrawSurface(Renderer* renderer, int32_t surfaceID,
                          int32_t srcLeft, int32_t srcTop, int32_t srcWidth, int32_t srcHeight,
                          float x, float y, float xscale, float yscale, float angleDeg,
                          uint32_t color, float alpha) {
    swFlushFill(swRenderer(renderer));
    SWRenderer* r = swRenderer(renderer);
    if (!swSurfaceExists(renderer, surfaceID)) return;
    SWSurface* s = &r->surfaces[surfaceID];
    if (!s->target.rgb) return;
    swSurfaceSettle(r, surfaceID);

    if (srcWidth < 0) {
        srcLeft = 0;
        srcTop = 0;
        srcWidth = s->target.logicalW;
        srcHeight = s->target.logicalH;
    }
    if (srcWidth <= 0 || srcHeight <= 0) return;

    r->stats.surface_calls++;
    r->stats.surface_pixels += (uint32_t) srcWidth * (uint32_t) srcHeight;

    float u0 = (float) srcLeft * s->target.sx;
    float v0 = (float) srcTop * s->target.sy;
    float u1 = (float) (srcLeft + srcWidth) * s->target.sx;
    float v1 = (float) (srcTop + srcHeight) * s->target.sy;

    float localX1 = (float) srcWidth;
    float localY1 = (float) srcHeight;
    float angleRad = -angleDeg * ((float) M_PI / 180.0f);
    float c = cosf(angleRad);
    float sn = sinf(angleRad);

    float p0x = x;
    float p0y = y;
    float p1x = x + c * localX1 * xscale;
    float p1y = y + sn * localX1 * xscale;
    float p2x = x + c * localX1 * xscale - sn * localY1 * yscale;
    float p2y = y + sn * localX1 * xscale + c * localY1 * yscale;
    float p3x = x - sn * localY1 * yscale;
    float p3y = y + c * localY1 * yscale;

    SWTexture tex;
    memset(&tex, 0, sizeof(tex));
    tex.rgb = s->target.rgb;
    tex.alpha = s->target.alpha;
    tex.w = s->target.w;
    tex.h = s->target.h;

    swDrawTextureQuad(r, &tex, u0, v0, u1, v1,
                      p0x, p0y, p1x, p1y, p2x, p2y, p3x, p3y,
                      color, color, color, color, swAlphaByte(alpha), false);
}

static void swDrawSurfaceTiled(Renderer* renderer, int32_t surfaceID,
                               float x, float y, float xscale, float yscale,
                               float roomW, float roomH, uint32_t color, float alpha) {
    swFlushFill(swRenderer(renderer));
    SWRenderer* r = swRenderer(renderer);
    if (!swSurfaceExists(renderer, surfaceID)) return;
    SWSurface* s = &r->surfaces[surfaceID];
    if (!s->target.rgb) return;

    float tileW = (float) s->target.logicalW * swAbsf(xscale);
    float tileH = (float) s->target.logicalH * swAbsf(yscale);
    if (tileW <= 0.0f || tileH <= 0.0f) return;

    for (float dy = 0.0f; dy < roomH; dy += tileH) {
        for (float dx = 0.0f; dx < roomW; dx += tileW) {
            swDrawSurface(renderer, surfaceID, 0, 0, s->target.logicalW, s->target.logicalH,
                          x + dx, y + dy, xscale, yscale, 0.0f, color, alpha);
        }
    }
    (void) r;
}

static void swSurfaceCopy(Renderer* renderer, int32_t destSurfaceID, int32_t destX, int32_t destY,
                          int32_t srcSurfaceID, int32_t srcX, int32_t srcY,
                          int32_t srcW, int32_t srcH, bool part) {
    swFlushFill(swRenderer(renderer));
    if (!swSurfaceExists(renderer, destSurfaceID) || !swSurfaceExists(renderer, srcSurfaceID)) return;
    SWRenderer* r = swRenderer(renderer);
    SWSurface* dst = &r->surfaces[destSurfaceID];
    SWSurface* src = &r->surfaces[srcSurfaceID];
    if (!dst->target.rgb || !src->target.rgb) return;
    swSurfaceSettle(r, srcSurfaceID);
    swSurfaceSettle(r, destSurfaceID);
    swAlphaAttach(&dst->target);

    int32_t sx = part ? srcX : 0;
    int32_t sy = part ? srcY : 0;
    int32_t sw = part ? srcW : src->target.logicalW;
    int32_t sh = part ? srcH : src->target.logicalH;
    if (sw <= 0 || sh <= 0) return;

    for (int32_t oy = 0; oy < sh; oy++) {
        int32_t py = (int32_t)(((float)(sy + oy) + 0.5f) * src->target.sy);
        if (py < 0 || py >= src->target.h) continue;
        int32_t dy = (int32_t)(((float)(destY + oy) + 0.5f) * dst->target.sy);
        if (dy < 0 || dy >= dst->target.h) continue;
        for (int32_t ox = 0; ox < sw; ox++) {
            int32_t px = (int32_t)(((float)(sx + ox) + 0.5f) * src->target.sx);
            int32_t dx = (int32_t)(((float)(destX + ox) + 0.5f) * dst->target.sx);
            if (px < 0 || px >= src->target.w || dx < 0 || dx >= dst->target.w) continue;

            int32_t si = py * src->target.w + px;
            int32_t di = dy * dst->target.w + dx;
            dst->target.rgb[di] = src->target.rgb[si];
            if (dst->target.alpha) {
                dst->target.alpha[di] = src->target.alpha ? src->target.alpha[si] : 255;
            }
        }
    }
}

static bool swSurfaceGetPixels(Renderer* renderer, int32_t surfaceID, uint8_t* outRGBA) {
    swFlushFill(swRenderer(renderer));
    if (!swSurfaceExists(renderer, surfaceID) || !outRGBA) return false;
    SWRenderer* r = swRenderer(renderer);
    SWSurface* s = &r->surfaces[surfaceID];
    if (!s->target.rgb) {
        if (!r->warnedSurfacePixels) {
            logWarn("SW: surface_get_pixels is not supported for empty surfaces\n");
            r->warnedSurfacePixels = true;
        }
        return false;
    }
    swSurfaceSettle(r, surfaceID);

    int32_t outW = s->target.logicalW;
    int32_t outH = s->target.logicalH;
    for (int32_t y = 0; y < outH; y++) {
        int32_t py = (int32_t)(((float) y + 0.5f) * s->target.sy);
        if (py < 0) py = 0; else if (py >= s->target.h) py = s->target.h - 1;
        for (int32_t x = 0; x < outW; x++) {
            int32_t px = (int32_t)(((float) x + 0.5f) * s->target.sx);
            if (px < 0) px = 0; else if (px >= s->target.w) px = s->target.w - 1;
            int32_t idx = py * s->target.w + px;
            uint16_t c = s->target.rgb[idx];
            uint8_t a = s->target.alpha ? s->target.alpha[idx] : 255;
            uint8_t* p = outRGBA + ((size_t) y * (size_t) outW + (size_t) x) * 4u;
            p[0] = (uint8_t)((((c >> 11) & 31) * 255 + 15) / 31);
            p[1] = (uint8_t)((((c >> 5) & 63) * 255 + 31) / 63);
            p[2] = (uint8_t)(((c & 31) * 255 + 15) / 31);
            p[3] = a;
        }
    }
    return true;
}

// ===[ Frame / pass handling ]===

static void swBeginFrame(Renderer* renderer, int32_t gameW, int32_t gameH, int32_t windowW, int32_t windowH) {
    SWRenderer* r = swRenderer(renderer);
    if (!r->droppedMappedTextures && r->base.dataWin) {
        swDropAllTextureBlobs(r);
        r->droppedMappedTextures = true;
    }
    r->gameW = gameW > 0 ? gameW : SW_RENDERER_WIDTH;
    r->gameH = gameH > 0 ? gameH : SW_RENDERER_HEIGHT;
    r->windowW = windowW > 0 ? windowW : SW_RENDERER_WIDTH;
    r->windowH = windowH > 0 ? windowH : SW_RENDERER_HEIGHT;

    r->host.logicalW = r->gameW;
    r->host.logicalH = r->gameH;
    r->host.w = SW_RENDERER_WIDTH;
    r->host.h = SW_RENDERER_HEIGHT;
    r->host.sx = (float) SW_RENDERER_WIDTH / (float) r->gameW;
    r->host.sy = (float) SW_RENDERER_HEIGHT / (float) r->gameH;

    swTileCacheSetRoom(&r->tileCache,
                       renderer->runner != nullptr
                           ? renderer->runner->currentRoom : nullptr);
    r->tileCacheViewDone = false;
    r->tileCacheBuildTried = false;

    int32_t appId = renderer->runner->applicationSurfaceId;
    if (appId >= 0 && (uint32_t) appId < r->surfaceCount && r->surfaces[appId].used) {
        r->targetSurface = appId;
        SWTarget* t = &r->surfaces[appId].target;
        r->base.CPortX = 0;
        r->base.CPortY = 0;
        r->base.CPortW = t->logicalW;
        r->base.CPortH = t->logicalH;
        swSetClipToPort(r, t);
    } else {
        r->targetSurface = -1;
        r->base.CPortX = 0;
        r->base.CPortY = 0;
        r->base.CPortW = r->gameW;
        r->base.CPortH = r->gameH;
        swSetClipToPort(r, &r->host);
    }
}

static void swEndFrameInit(Renderer* renderer) {
    swFlushFill(swRenderer(renderer));
    SWRenderer* r = swRenderer(renderer);
    if (renderer->runner->usingAppSurface && !renderer->runner->appSurfaceAutoDraw) {
        r->targetSurface = -1;
        r->base.CPortX = 0;
        r->base.CPortY = 0;
        r->base.CPortW = r->windowW;
        r->base.CPortH = r->windowH;
        swSetClipFull(r, &r->host);
    }
}

static void swBlitSurfaceToHost(SWRenderer* r, int32_t id) {
    SWSurface* s = &r->surfaces[id];

    swFlushFill(r);
    if (!s->target.rgb) return;
    swSurfaceSettle(r, r->swappedSurface);

    int32_t logW = s->target.logicalW > 0 ? s->target.logicalW : r->gameW;
    int32_t logH = s->target.logicalH > 0 ? s->target.logicalH : r->gameH;

    int32_t effW, effH;
    if ((logW * SW_RENDERER_HEIGHT) / logH < SW_RENDERER_WIDTH) {
        effW = logW * SW_RENDERER_HEIGHT / logH;
        effH = SW_RENDERER_HEIGHT;
    } else {
        effW = SW_RENDERER_WIDTH;
        effH = logH * SW_RENDERER_WIDTH / logW;
    }
    if (effW < 1) effW = 1;
    if (effH < 1) effH = 1;
    int32_t startX = (SW_RENDERER_WIDTH - effW) / 2;
    int32_t startY = (SW_RENDERER_HEIGHT - effH) / 2;

    if (s->target.w == effW) {
        size_t rowBytes = (size_t) effW * sizeof(uint16_t);
        if (s->target.h == effH && startX == 0 && startY == 0 &&
            r->host.w == effW && r->host.h == effH) {
            /* Every host pixel and alpha byte is replaced here, so a pending
             * clear has nothing left to do. The buffers trade places instead
             * of being copied: a surface is usually cleared whole before it
             * is next read, and then the copy is never needed. */
            uint16_t* rgb = r->host.rgb;

            if (r->hostClearPending) {
                r->hostClearPending = false;
                r->stats.host_clears_skipped++;
            }
            r->host.rgb = s->target.rgb;
            s->target.rgb = rgb;
            r->swappedSurface = id;
            if (r->host.alpha) memset(r->host.alpha, 255, (size_t) effW * (size_t) effH);
            return;
        }
        swHostWrite(r);
        for (int32_t y = 0; y < effH; y++) {
            int32_t sy = y * s->target.h / effH;
            if (sy >= s->target.h) sy = s->target.h - 1;
            size_t di = (size_t) (startY + y) * (size_t) r->host.w + (size_t) startX;
            size_t si = (size_t) sy * (size_t) s->target.w;
            memcpy(r->host.rgb + di, s->target.rgb + si, rowBytes);
            if (r->host.alpha) memset(r->host.alpha + di, 255, (size_t) effW);
        }
        return;
    }

    swHostWrite(r);
    for (int32_t y = 0; y < effH; y++) {
        int32_t sy = y * s->target.h / effH;
        if (sy >= s->target.h) sy = s->target.h - 1;
        int32_t dy = startY + y;
        for (int32_t x = 0; x < effW; x++) {
            int32_t sx = x * s->target.w / effW;
            if (sx >= s->target.w) sx = s->target.w - 1;
            int32_t si = sy * s->target.w + sx;
            int32_t di = dy * r->host.w + startX + x;
            r->host.rgb[di] = s->target.rgb[si];
            if (r->host.alpha) r->host.alpha[di] = 255;
        }
    }
}

static void swEndFrameEnd(Renderer* renderer) {
    swFlushFill(swRenderer(renderer));
    SWRenderer* r = swRenderer(renderer);
    if (renderer->runner->usingAppSurface && !renderer->runner->appSurfaceAutoDraw) return;

    int32_t appId = renderer->runner->applicationSurfaceId;
    if (appId < 0 || (uint32_t) appId >= r->surfaceCount || !r->surfaces[appId].used) return;
    swBlitSurfaceToHost(r, appId);
}

static void swBeginView(Renderer* renderer, MAYBE_UNUSED int32_t viewX, MAYBE_UNUSED int32_t viewY,
                        MAYBE_UNUSED int32_t viewW, MAYBE_UNUSED int32_t viewH,
                        int32_t portX, int32_t portY, int32_t portW, int32_t portH,
                        MAYBE_UNUSED float viewAngle) {
    SWRenderer* r = swRenderer(renderer);
    r->tileCacheViewDone = false;
    r->tileCacheBuildTried = false;
    r->base.CPortX = portX;
    r->base.CPortY = portY;
    r->base.CPortW = portW;
    r->base.CPortH = portH;

    int32_t viewCurrent = 0;
    if (renderer->runner->viewsEnabled) viewCurrent = renderer->runner->viewCurrent;
    RuntimeView* view = &renderer->runner->views[viewCurrent];
    renderer->cameraCurrent = view->cameraId;
    GMLCamera* camera = Runner_getCameraById(renderer->runner, renderer->cameraCurrent);
    if (camera) swApplyProjection((Renderer*) r, &camera->viewMatrix, &camera->projectionMatrix);
    swSetClipToPort(r, swCurrentTargetInfo(r));
}

static void swEndView(Renderer* renderer) {
    SWRenderer* r = swRenderer(renderer);
    swSetClipFull(r, swCurrentTargetInfo(r));
}

static void swBeginGUI(Renderer* renderer, int32_t guiW, int32_t guiH,
                       int32_t portX, int32_t portY, int32_t portW, int32_t portH,
                       int32_t targetSurfaceId) {
    SWRenderer* r = swRenderer(renderer);
    if (targetSurfaceId == RENDER_TARGET_HOST_FRAMEBUFFER) {
        r->targetSurface = -1;
    } else if (swSurfaceExists(renderer, targetSurfaceId)) {
        r->targetSurface = targetSurfaceId;
    } else {
        r->targetSurface = -1;
    }

    r->base.CPortX = portX;
    r->base.CPortY = portY;
    r->base.CPortW = portW;
    r->base.CPortH = portH;
    swSetGuiProjectionInternal(r, guiW, guiH);
    swSetClipToPort(r, swCurrentTargetInfo(r));
}

static void swSetGuiProjection(Renderer* renderer, int32_t guiW, int32_t guiH,
                               MAYBE_UNUSED int32_t portW, MAYBE_UNUSED int32_t portH,
                               MAYBE_UNUSED bool renderingToUserSurface) {
    SWRenderer* r = swRenderer(renderer);
    // Surfaces are stored top-down in software, so unlike GL there is no flip
    // needed when rendering GUI coordinates into a user surface.
    swSetGuiProjectionInternal(r, guiW, guiH);
}

static void swEndGUI(Renderer* renderer) {
    SWRenderer* r = swRenderer(renderer);
    swSetClipFull(r, swCurrentTargetInfo(r));
}

static void swClearScreen(Renderer* renderer, uint32_t color, float alpha) {
    SWRenderer* r = swRenderer(renderer);
    /* Every pixel is replaced, so a swapped-out buffer needs no copy back. */
    if (!r->tileCacheOverride && r->targetSurface >= 0 &&
        r->targetSurface == r->swappedSurface)
        r->swappedSurface = -1;
    SWTarget* t = swCurrentTarget(r);
    if (!t || !t->rgb) return;

    r->stats.clear_calls++;
    r->stats.clear_pixels += (uint32_t) t->w * (uint32_t) t->h;

    uint16_t c = swRGB565FromBGR(color);
    uint8_t a = swAlphaByte(alpha);
    size_t count = (size_t) t->w * (size_t) t->h;
    swFillRGB565Row(t->rgb, count, c);
    if (a == 255 && (t->alpha || t->alphaSpare) && !r->tileCacheOverride) {
        if (t->alpha) {
            t->alphaSpare = t->alpha;
            t->alpha = NULL;
        }
        return;
    }
    swAlphaAttach(t);
    if (t->alpha) memset(t->alpha, a, count);
}

static void swFlush(Renderer* renderer) {
    (void) renderer;
}

// ===[ GPU state ]===

static BlendFactors swGpuGetBlendFactors(Renderer* renderer) {
    return renderer->blendFactors;
}

static int32_t swGpuGetBlendMode(Renderer* renderer) {
    return ((SWRenderer*) renderer)->blendMode;
}

static void swGpuSetBlendMode(Renderer* renderer, int32_t mode) {
    SWRenderer* r = swRenderer(renderer);
    r->blendMode = mode;
    switch (mode) {
        case bm_add:
            renderer->blendFactors.src = bm_src_alpha;
            renderer->blendFactors.dst = bm_one;
            break;
        case bm_max:
            renderer->blendFactors.src = bm_src_alpha;
            renderer->blendFactors.dst = bm_one;
            break;
        case bm_min:
            renderer->blendFactors.src = bm_src_alpha;
            renderer->blendFactors.dst = bm_one;
            break;
        default:
            renderer->blendFactors.src = bm_src_alpha;
            renderer->blendFactors.dst = bm_inv_src_alpha;
            break;
    }
    renderer->blendFactors.srcAlpha = renderer->blendFactors.src;
    renderer->blendFactors.dstAlpha = renderer->blendFactors.dst;
}

static void swGpuSetBlendModeExt(Renderer* renderer, int32_t sfactor, int32_t dfactor,
                                 int32_t sfactor_alpha, int32_t dfactor_alpha) {
    SWRenderer* r = swRenderer(renderer);
    renderer->blendFactors.src = sfactor;
    renderer->blendFactors.dst = dfactor;
    renderer->blendFactors.srcAlpha = sfactor_alpha;
    renderer->blendFactors.dstAlpha = dfactor_alpha;
    if (!r->warnedBlendExt) {
        logWarn("SW: Custom blend factors are approximated\n");
        r->warnedBlendExt = true;
    }
    r->blendMode = bm_complex;
}

static void swGpuSetBlendEnable(Renderer* renderer, bool enable) {
    ((SWRenderer*) renderer)->blendEnabled = enable;
}

static bool swGpuGetBlendEnable(Renderer* renderer) {
    return ((SWRenderer*) renderer)->blendEnabled;
}

static void swGpuSetAlphaTestEnable(Renderer* renderer, bool enable) {
    ((SWRenderer*) renderer)->alphaTestEnabled = enable;
}

static void swGpuSetAlphaTestRef(Renderer* renderer, uint8_t ref) {
    ((SWRenderer*) renderer)->alphaTestRef = ref;
}

static void swGpuSetColorWriteEnable(Renderer* renderer, bool red, bool green, bool blue, bool alpha) {
    SWRenderer* r = swRenderer(renderer);
    r->colorWriteR = red;
    r->colorWriteG = green;
    r->colorWriteB = blue;
    r->colorWriteA = alpha;
    if (!red && !green && !blue && !alpha && !r->warnedColorWrite) {
        logWarn("SW: Color writes disabled\n");
        r->warnedColorWrite = true;
    }
}

static void swGpuGetColorWriteEnable(Renderer* renderer, bool* red, bool* green, bool* blue, bool* alpha) {
    SWRenderer* r = swRenderer(renderer);
    *red = r->colorWriteR;
    *green = r->colorWriteG;
    *blue = r->colorWriteB;
    *alpha = r->colorWriteA;
}

static void swGpuSetFog(Renderer* renderer, bool enable, uint32_t color) {
    SWRenderer* r = swRenderer(renderer);
    r->fogEnabled = enable;
    r->fogColor = color;
    r->fogRGB = swRGB565FromBGR(color);
    if (enable && !r->warnedFog) {
        logWarn("SW: Fog replaces RGB output (approximated)\n");
        r->warnedFog = true;
    }
}

static void swGpuSetShader(Renderer* renderer, int32_t shaderIndex) {
    SWRenderer* r = swRenderer(renderer);
    if (!r->warnedShader) {
        logWarn("SW: Shaders are not supported; using fixed-function blending\n");
        r->warnedShader = true;
    }
    renderer->currentShader = shaderIndex;
}

static void swGpuResetShader(Renderer* renderer) {
    renderer->currentShader = -1;
}

static int32_t swShaderGetUniform(Renderer* renderer, int32_t shaderIndex, char* uniform) {
    (void) renderer; (void) shaderIndex; (void) uniform;
    return -1;
}

static int32_t swShaderGetSamplerIndex(Renderer* renderer, int32_t shaderIndex, char* uniform) {
    (void) renderer; (void) shaderIndex; (void) uniform;
    return -1;
}

static void swShaderSetUniformF(Renderer* renderer, int32_t handle, int32_t count,
                                float v1, float v2, float v3, float v4) {
    (void) renderer; (void) handle; (void) count; (void) v1; (void) v2; (void) v3; (void) v4;
}

static void swShaderSetUniformFArray(Renderer* renderer, int32_t handle, float* values, uint32_t count) {
    (void) renderer; (void) handle; (void) values; (void) count;
}

static void swShaderSetUniformI(Renderer* renderer, int32_t handle, int32_t count,
                                int32_t v1, int32_t v2, int32_t v3, int32_t v4) {
    (void) renderer; (void) handle; (void) count; (void) v1; (void) v2; (void) v3; (void) v4;
}

static bool swShaderIsCompiled(Renderer* renderer, int32_t shader) {
    (void) renderer; (void) shader;
    return false;
}

static bool swShadersSupported(void) {
    return false;
}

static uint32_t swSpriteGetTexture(Renderer* renderer, int32_t tpagIndex) {
    SWRenderer* r = swRenderer(renderer);
    if (!r->warnedTextureHandle) {
        logWarn("SW: Texture handles are not supported\n");
        r->warnedTextureHandle = true;
    }
    DataWin* dw = renderer->dataWin;
    if (0 > tpagIndex || (uint32_t) tpagIndex >= dw->tpag.count) return 0;
    return (uint32_t)(tpagIndex + 1);
}

static uint32_t swSurfaceGetTexture(Renderer* renderer, int32_t surfaceID) {
    SWRenderer* r = swRenderer(renderer);
    if (!r->warnedTextureHandle) {
        logWarn("SW: Surface texture handles are not supported\n");
        r->warnedTextureHandle = true;
    }
    (void) surfaceID;
    return 0;
}

static float swTextureGetTexelWidth(Renderer* renderer, uint32_t texID) {
    (void) renderer; (void) texID;
    return 1.0f;
}

static float swTextureGetTexelHeight(Renderer* renderer, uint32_t texID) {
    (void) renderer; (void) texID;
    return 1.0f;
}

static bool swTextureGetUVs(Renderer* renderer, uint32_t texID, float* outUVs) {
    (void) renderer; (void) texID; (void) outUVs;
    return false;
}

static void swTextureSetStage(Renderer* renderer, int32_t slot, uint32_t texID) {
    (void) renderer; (void) slot; (void) texID;
}

static void swSetMatrix(Renderer* renderer, int32_t matrixType, Matrix4f matrix) {
    SWRenderer* r = swRenderer(renderer);
    if (0 > matrixType || matrixType >= MATRICES_MAX) return;
    renderer->gmlMatrices[matrixType] = matrix;

    Matrix4f world = renderer->gmlMatrices[MATRIX_WORLD];
    Matrix4f view = renderer->gmlMatrices[MATRIX_VIEW];
    Matrix4f projection = renderer->gmlMatrices[MATRIX_PROJECTION];
    Matrix4f worldView;
    Matrix4f_multiply(&worldView, &view, &world);
    Matrix4f worldViewProjection;
    Matrix4f_multiply(&worldViewProjection, &projection, &worldView);
    renderer->gmlMatrices[MATRIX_WORLD_VIEW] = worldView;
    renderer->gmlMatrices[MATRIX_WORLD_VIEW_PROJECTION] = worldViewProjection;
    r->wvp = worldViewProjection;
    r->wvpValid = true;
    swRecomputeTransform(r);
}

// ===[ Unsupported ]===

static int32_t swCreateSpriteFromSurface(Renderer* renderer, int32_t surfaceID,
                                         int32_t x, int32_t y, int32_t w, int32_t h,
                                         bool removeback, bool smooth, int32_t xorig, int32_t yorig) {
    SWRenderer* r = swRenderer(renderer);
    if (!r->warnedCreateSprite) {
        logWarn("SW: sprite_create_from_surface is not supported\n");
        r->warnedCreateSprite = true;
    }
    (void) surfaceID; (void) x; (void) y; (void) w; (void) h;
    (void) removeback; (void) smooth; (void) xorig; (void) yorig;
    return -1;
}

static void swDeleteSprite(Renderer* renderer, int32_t spriteIndex) {
    (void) renderer;
    (void) spriteIndex;
}

// ===[ Init / destroy ]===

static void swInit(Renderer* renderer, DataWin* dataWin) {
    SWRenderer* r = swRenderer(renderer);
    renderer->dataWin = dataWin;

    // The renderer's matrix stack starts at identity; the projection pass
    // composes view/projection on top of the world matrix.
    for (int32_t i = 0; i < MATRICES_MAX; i++) Matrix4f_identity(&renderer->gmlMatrices[i]);
    Matrix4f_identity(&r->wvp);

    r->host.w = SW_RENDERER_WIDTH;
    r->host.h = SW_RENDERER_HEIGHT;
    r->host.logicalW = SW_RENDERER_WIDTH;
    r->host.logicalH = SW_RENDERER_HEIGHT;
    r->host.sx = 1.0f;
    r->host.sy = 1.0f;
    r->host.rgb = (uint16_t*) calloc((size_t) SW_RENDERER_WIDTH * SW_RENDERER_HEIGHT, sizeof(uint16_t));
    /* No alpha plane on the screen. A destination alpha never changes an RGB
     * value (the blend uses the source alpha), the platform takes only the
     * RGB565 buffer, and surfaces keep their own. Leaving it out saves a
     * byte of work per screen pixel in every fill, blend and clear: the
     * firestorm's overlays alone are a quarter of a million pixels a frame. */
    r->host.alpha = NULL;
    if (!r->host.rgb) {
        logError("SW: Failed to allocate the framebuffer\n");
    }

    r->textureCount = dataWin->txtr.count;
    r->textures = (SWTexturePage*) calloc(
        r->textureCount ? r->textureCount : 1u, sizeof(SWTexturePage));
    r->textureBytes = 0;
    r->useCounter = 0;
    if (r->textures) {
        s_cacheOwner = r;
        ut_heap_set_release_hook(swReleaseCachePage);
    }
    r->wvpValid = false;
    r->targetSurface = -1;
    r->swappedSurface = -1;
    r->clipX0 = 0;
    r->clipY0 = 0;
    r->clipX1 = SW_RENDERER_WIDTH;
    r->clipY1 = SW_RENDERER_HEIGHT;

    r->gameW = SW_RENDERER_WIDTH;
    r->gameH = SW_RENDERER_HEIGHT;
    r->windowW = SW_RENDERER_WIDTH;
    r->windowH = SW_RENDERER_HEIGHT;

    r->blendMode = bm_normal;
    r->blendEnabled = true;
    r->alphaTestEnabled = false;
    r->alphaTestRef = 0;
    r->colorWriteR = true;
    r->colorWriteG = true;
    r->colorWriteB = true;
    r->colorWriteA = true;
    r->fogEnabled = false;
    r->fogColor = 0;
    r->fogRGB = 0;

    logInfo("SW: Renderer initialized (%dx%d RGB565, %u texture pages)\n",
            SW_RENDERER_WIDTH, SW_RENDERER_HEIGHT, r->textureCount);
}

static void swDestroy(Renderer* renderer) {
    swFlushFill(swRenderer(renderer));
    SWRenderer* r = swRenderer(renderer);
    if (s_cacheOwner == r) {
        ut_heap_set_release_hook(nullptr);
        s_cacheOwner = nullptr;
    }
    if (r->textures) {
        for (uint32_t i = 0; i < r->textureCount; i++)
            swEvictPage(r, i, "renderer destroyed");
        free(r->textures);
    }
    if (r->surfaces) {
        for (uint32_t i = 0; i < r->surfaceCount; i++) {
            if (r->surfaces[i].used) swTargetFree(&r->surfaces[i].target);
        }
        free(r->surfaces);
    }
    swTileCacheReset(&r->tileCache);
    swWideReset(true);
    s_wing.pending = false;
    swCoverMemoReset(true);
    swPalReset(true);
    swRunMemoReset(true);
    free(r->fanCache);
    free(r->host.rgb);
    free(r->host.alpha);
    free(r->bubbleTpags);
    free(r);
}

// ===[ Vtable ]===

static RendererVtable swVtable;

Renderer* SWRenderer_create(void) {
    SWRenderer* r = (SWRenderer*) calloc(1, sizeof(SWRenderer));
    if (!r) return nullptr;

    swWideReset(false);
    swCoverMemoReset(false);
    swPalReset(false);
    s_wing.pending = false;
    swRunMemoReset(false);

    r->base.vtable = &swVtable;
    swVtable.init = swInit;
    swVtable.destroy = swDestroy;
    swVtable.beginFrame = swBeginFrame;
    swVtable.endFrameInit = swEndFrameInit;
    swVtable.endFrameEnd = swEndFrameEnd;
    swVtable.beginView = swBeginView;
    swVtable.endView = swEndView;
    swVtable.applyProjection = swApplyProjection;
    swVtable.beginGUI = swBeginGUI;
    swVtable.setGuiProjection = swSetGuiProjection;
    swVtable.endGUI = swEndGUI;
    swVtable.drawSprite = swDrawSprite;
    swVtable.drawSpritePart = swDrawSpritePart;
    swVtable.drawSpritePos = swDrawSpritePos;
    swVtable.drawRectangle = swDrawRectangle;
    swVtable.drawRectangleColor = swDrawRectangleColor;
    swVtable.drawLine = swDrawLine;
    swVtable.drawLineColor = swDrawLineColor;
    swVtable.drawTriangle = swDrawTriangle;
    swVtable.fillFan = swFillFan;
    swVtable.circlesOffClip = swCirclesOffClip;
    swVtable.drawText = swDrawText;
    swVtable.drawTextColor = swDrawTextColor;
    swVtable.flush = swFlush;
    swVtable.clearScreen = swClearScreen;
    swVtable.createSpriteFromSurface = swCreateSpriteFromSurface;
    swVtable.deleteSprite = swDeleteSprite;
    swVtable.gpuGetBlendFactors = swGpuGetBlendFactors;
    swVtable.gpuGetBlendMode = swGpuGetBlendMode;
    swVtable.gpuSetBlendMode = swGpuSetBlendMode;
    swVtable.gpuSetBlendModeExt = swGpuSetBlendModeExt;
    swVtable.gpuSetBlendEnable = swGpuSetBlendEnable;
    swVtable.gpuGetBlendEnable = swGpuGetBlendEnable;
    swVtable.gpuSetAlphaTestEnable = swGpuSetAlphaTestEnable;
    swVtable.gpuSetAlphaTestRef = swGpuSetAlphaTestRef;
    swVtable.gpuSetColorWriteEnable = swGpuSetColorWriteEnable;
    swVtable.gpuGetColorWriteEnable = swGpuGetColorWriteEnable;
    swVtable.gpuSetFog = swGpuSetFog;
    swVtable.drawTile = swDrawTile;
    swVtable.drawTileRunRest = swDrawTileRunRest;
    swVtable.drawSpriteTiled = swDrawSpriteTiled;
    swVtable.createSurface = swCreateSurface;
    swVtable.surfaceExists = swSurfaceExists;
    swVtable.setRenderTarget = swSetRenderTarget;
    swVtable.ensureApplicationSurface = swEnsureApplicationSurface;
    swVtable.surfaceCopy = swSurfaceCopy;
    swVtable.surfaceGetPixels = swSurfaceGetPixels;
    swVtable.getSurfaceWidth = swGetSurfaceWidth;
    swVtable.getSurfaceHeight = swGetSurfaceHeight;
    swVtable.drawSurface = swDrawSurface;
    swVtable.drawSurfaceTiled = swDrawSurfaceTiled;
    swVtable.surfaceResize = swSurfaceResize;
    swVtable.surfaceFree = swSurfaceFree;
    swVtable.drawTiledPart = swDrawTiledPart;
    swVtable.gpuSetShader = swGpuSetShader;
    swVtable.gpuResetShader = swGpuResetShader;
    swVtable.shaderGetUniform = swShaderGetUniform;
    swVtable.shaderGetSamplerIndex = swShaderGetSamplerIndex;
    swVtable.shaderSetUniformF = swShaderSetUniformF;
    swVtable.shaderSetUniformFArray = swShaderSetUniformFArray;
    swVtable.shaderSetUniformI = swShaderSetUniformI;
    swVtable.spriteGetTexture = swSpriteGetTexture;
    swVtable.surfaceGetTexture = swSurfaceGetTexture;
    swVtable.textureGetTexelWidth = swTextureGetTexelWidth;
    swVtable.textureGetTexelHeight = swTextureGetTexelHeight;
    swVtable.textureGetUVs = swTextureGetUVs;
    swVtable.textureSetStage = swTextureSetStage;
    swVtable.shaderIsCompiled = swShaderIsCompiled;
    swVtable.shadersSupported = swShadersSupported;
    swVtable.setMatrix = swSetMatrix;

    r->base.drawColor = 0xFFFFFF;
    r->base.drawAlpha = 1.0f;
    r->base.drawFont = -1;
    r->base.drawHalign = 0;
    r->base.drawValign = 0;
    r->base.circlePrecision = 24;
    r->base.currentShader = -1;
    r->base.cameraCurrent = 0;
    r->base.blendFactors.src = bm_src_alpha;
    r->base.blendFactors.dst = bm_inv_src_alpha;
    r->base.blendFactors.srcAlpha = bm_src_alpha;
    r->base.blendFactors.dstAlpha = bm_inv_src_alpha;
    return (Renderer*) r;
}

void SWRenderer_setGameDir(Renderer* renderer, const char* gameDir) {
    SWRenderer* r = swRenderer(renderer);
    int n;

    if (!r) return;
    r->cacheDir[0] = '\0';
    r->cacheWriteFailed = false;
    if (!gameDir || gameDir[0] == '\0') return;
    n = snprintf(r->cacheDir, sizeof(r->cacheDir), "%s/cache", gameDir);
    if (n < 0 || (size_t) n >= sizeof(r->cacheDir)) r->cacheDir[0] = '\0';
}

int SWRenderer_prebuildCache(Renderer* renderer) {
    SWRenderer* r = swRenderer(renderer);
    int pages = 0;

    if (!r || !r->textures || !r->base.dataWin) return 0;
    for (uint32_t i = 0; i < r->textureCount; i++) {
        SWTexture* t = NULL;

        if (swEnsureTexture(r, (int32_t) i, &t)) {
            /* Rewritten even when read from the cache, so an older
             * layout comes out in the current one. */
            swSaveCache(r, i, t);
            pages++;
        }
        /* The file is on disk, so a resident page only fragments the heap the
         * next decode needs. */
        while (swEvictOldest(r, UINT32_MAX, "cache prebuild")) {}
    }
    return pages;
}

void SWRenderer_clearFrameBuffer(Renderer* renderer, uint32_t color) {
    swFlushFill(swRenderer(renderer));
    SWRenderer* r = swRenderer(renderer);
    if (!r || !r->host.rgb) return;
    r->hostClearColor = swRGB565FromBGR(color);
    r->hostClearPending = true;
    r->bubbleCount = 0;
}

void SWRenderer_getDrawStats(Renderer* renderer, SWDrawStats* out) {
    if (!out) return;
    if (!renderer) {
        memset(out, 0, sizeof(*out));
        return;
    }
    *out = swRenderer(renderer)->stats;
    out->axis_copy_pixels = s_copy_pixels;
}

bool SWRenderer_drawSpritePartRow(Renderer* renderer, int32_t spriteIndex,
                                  int32_t subimg, int32_t top, int32_t width,
                                  int32_t height, float x, float y, int32_t n) {
    SWRenderer* r = swRenderer(renderer);
    DataWin* dw = renderer->dataWin;
    int32_t tpagIndex = Renderer_resolveTPAGIndex(dw, spriteIndex, subimg);
    const float* m = r->drawTransform.m;
    TexturePageItem* tpag;
    SWTexture* tex;
    SWTexture* wide;
    int32_t period;
    float x1, y1;

    if (0 > tpagIndex || n < 2) return false;
    tpag = &dw->tpag.items[tpagIndex];
    /* The copies meet edge to edge only when nothing is clipped from the
     * sides; then the rows are a whole number of pixels apart on screen. */
    if (tpag->targetX != 0 || width != tpag->sourceWidth ||
        tpag->targetWidth != tpag->sourceWidth ||
        tpag->boundingWidth != tpag->sourceWidth || !r->axisAligned ||
        !(m[0] > 0.0f) || !swFloatIsInt((float) width * m[0], &period) ||
        period <= 0)
        return false;
    /* Renderer_drawSpritePartExt's clip to the texture's rows. */
    if (tpag->targetY > top) {
        int32_t off = tpag->targetY - top;

        y += (float) off;
        height -= off;
        top = 0;
    } else {
        top -= tpag->targetY;
    }
    if (height > tpag->sourceHeight - top) height = tpag->sourceHeight - top;
    if (0 >= height) return true;
    if (!swResolveTexture(r, tpagIndex, &tpag, &tex)) return true;
    wide = swWideTexture(tex, tpag->sourceX, tpag->sourceWidth, n);
    if (!wide) return false;
    /* swDrawSpritePart, unrotated, at scale 1, over all n. */
    x1 = x + (float) (n * width);
    y1 = y + (float) height;
    if (swFloatFinite(x) && swFloatFinite(y) && swFloatFinite(x1) &&
        swFloatFinite(y1) && swSpriteOutOfView(r, x, y, x1, y1))
        return true;
    swDrawTextureQuad(r, wide, (float) tpag->sourceX,
                      (float) (tpag->sourceY + top),
                      (float) (tpag->sourceX + n * width),
                      (float) (tpag->sourceY + top + height),
                      x, y, x1, y, x1, y1, x, y1,
                      0xFFFFFFu, 0xFFFFFFu, 0xFFFFFFu, 0xFFFFFFu,
                      swAlphaByte(renderer->drawAlpha), false);
    return true;
}

bool SWRenderer_columnsSettled(Renderer* renderer, float x) {
    SWRenderer* r = swRenderer(renderer);
    const float* m = r->drawTransform.m;
    float px, f;

    if (!r->axisAligned || m[0] != 1.0f || !(x > -8192.0f && x < 8192.0f))
        return false;
    px = x + m[12] - 0.5f;
    if (!(px > -4096.0f && px < 4096.0f)) return false;
    f = px - floorf(px);
    return f > 1.0f / 256.0f && f < 1.0f - 1.0f / 256.0f;
}

/* Whether a sprite's rows top..top+height, width wide, are all opaque, so
 * a plain draw of them leaves no trace of what was under it. */
static bool swSpriteRowsOpaque(Renderer* renderer, int32_t spriteIndex,
                               int32_t subimg, int32_t top, int32_t width,
                               int32_t height) {
    SWRenderer* r = swRenderer(renderer);
    DataWin* dw = renderer->dataWin;
    int32_t tpagIndex = Renderer_resolveTPAGIndex(dw, spriteIndex, subimg);
    TexturePageItem* tpag;
    SWTexture* tex;

    if (0 > tpagIndex) return false;
    tpag = &dw->tpag.items[tpagIndex];
    if (tpag->targetY > top) {
        height -= tpag->targetY - top;
        top = 0;
    } else {
        top -= tpag->targetY;
    }
    if (height > tpag->sourceHeight - top) height = tpag->sourceHeight - top;
    if (0 >= height || width > tpag->sourceWidth) return false;
    if (!swResolveTexture(r, tpagIndex, &tpag, &tex) || tex->mask) return false;
    if (!tex->alpha) return true;
    for (int32_t y = 0; y < height; y++) {
        int32_t ty = tpag->sourceY + top + y - tex->cropY;
        int32_t tx = tpag->sourceX - tex->cropX;
        const uint8_t* a;

        if (ty < 0 || ty >= tex->h || tx < 0 || tx + width > tex->w)
            return false;
        a = tex->alpha + (size_t) ty * (size_t) tex->w + (size_t) tx;
        {
            int32_t x = 0;

            for (; x < width && ((uintptr_t) (a + x) & 3); x++)
                if (a[x] != 255) return false;
            for (; x + 4 <= width; x += 4)
                if (*(const SWWord*) (const void*) (a + x) != 0xffffffffu)
                    return false;
            for (; x < width; x++)
                if (a[x] != 255) return false;
        }
    }
    return true;
}

bool SWRenderer_drawSpritePartRows(Renderer* renderer, int32_t spriteIndex,
                                   int32_t subimg, int32_t top, int32_t width,
                                   int32_t height, float x, float y, int32_t n,
                                   int32_t count, float step) {
    SWRenderer* r = swRenderer(renderer);
    int32_t dy = 0, ref = -1;
    bool copy;
    float yy = y;

    /* A copy is the one before it moved down a whole number of pixels when
     * the transform is a shift by whole pixels and the step and rows are
     * whole: then once one copy lands whole on the target, the rest are its
     * rows, clipped as a draw would clip them. A moving view leaves float
     * noise in the shift (-313.00003), which lands every copy the same way,
     * so the fast path's test for a whole shift is the one used. */
    copy = r->axisFastValid && !r->axisFastScaled &&
           swFloatIsInt(step, &dy) && dy > 0 &&
           dy >= height &&
           swSpriteRowsOpaque(renderer, spriteIndex, subimg, top, width,
                              height);
    for (int32_t f = 0; f < count; f++) {
        int32_t k;

        if (f > 0) yy = yy + step;
        if (ref >= 0) {
            SWTarget* t = s_lastBlit.t;
            int32_t w = s_lastBlit.ix1 - s_lastBlit.ix0;

            for (int32_t row = s_lastBlit.iy0; row < s_lastBlit.iy1; row++) {
                int32_t to = row + (f - ref) * dy;

                if (to < r->clipY0 || to >= r->clipY1 || to >= t->h) continue;
                memcpy(t->rgb + (size_t) to * (size_t) t->w + s_lastBlit.ix0,
                       t->rgb + (size_t) row * (size_t) t->w + s_lastBlit.ix0,
                       (size_t) w * sizeof(uint16_t));
                if (t->alpha)
                    memset(t->alpha + (size_t) to * (size_t) t->w +
                           s_lastBlit.ix0, 255, (size_t) w);
            }
            continue;
        }
        s_lastBlit.t = NULL;
        if (!SWRenderer_drawSpritePartRow(renderer, spriteIndex, subimg, top,
                                          width, height, x, yy, n)) {
            if (f == 0) return false;
            continue;
        }
        if (copy && s_lastBlit.t == swCurrentTarget(r) && s_lastBlit.plain &&
            s_lastBlit.iy1 - s_lastBlit.iy0 == height &&
            s_lastBlit.ix1 > s_lastBlit.ix0 && swFloatIsInt(yy, &k))
            ref = f;
    }
    return true;
}

void SWRenderer_resetDrawStats(Renderer* renderer) {
    if (!renderer) return;
    memset(&swRenderer(renderer)->stats, 0, sizeof(swRenderer(renderer)->stats));
    s_copy_pixels = 0;
}

const uint16_t* SWRenderer_getFrameBuffer(Renderer* renderer, int32_t* outWidth, int32_t* outHeight) {
    swFlushFill(swRenderer(renderer));
    SWRenderer* r = swRenderer(renderer);
    if (!r || !r->host.rgb) return nullptr;
    swHostSettle(r);
    if (outWidth) *outWidth = SW_RENDERER_WIDTH;
    if (outHeight) *outHeight = SW_RENDERER_HEIGHT;
    return r->host.rgb;
}

int32_t SWRenderer_getTargetSurface(Renderer* renderer) {
    return swRenderer(renderer)->targetSurface;
}
