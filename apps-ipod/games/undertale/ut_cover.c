/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: the Games-menu cover. /Undertale/cover.jpg wins;
 * otherwise the title logo is decoded out of the game's own texture pages.
 * False means no cover is available and the menu keeps its own art.
 ****************************************************************************/

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "config.h"
#include "lcd.h"
#include "core_alloc.h"
#include "file.h"
#include "draw/bmp.h"
#include "draw/jpeg_load.h"

#include "data_win.h"
#include "image_decoder.h"

#include "ut_engine.h"
#include "undertale.h"

#define UT_COVER_MAX (24 * 1024 * 1024)
#define UT_COVER_MIN (10 * 1024 * 1024)
#define UT_COVER_RESERVE (512 * 1024)

static int ut_find_sprite(DataWin *dw, const char *name)
{
    uint32_t i;

    for (i = 0; i < dw->sprt.count; i++)
    {
        Sprite *s = &dw->sprt.sprites[i];

        if (s->present && s->name && !strcmp(s->name, name))
            return (int)i;
    }
    return -1;
}

static bool ut_cover_draw_sprite(DataWin *dw, int index, int size,
                                 fb_data *cover)
{
    Sprite *spr = &dw->sprt.sprites[index];
    int32_t tpag_index;
    TexturePageItem *tpag;
    Texture *txtr;
    uint8_t *rgba;
    int tw = 0, th = 0;
    int sw, sh, dw_w, dw_h, ox, oy;
    int dy, dx;

    if (!spr->tpagIndices || spr->textureCount == 0)
        return false;
    tpag_index = spr->tpagIndices[0];
    if (tpag_index < 0 || (uint32_t)tpag_index >= dw->tpag.count)
        return false;

    tpag = &dw->tpag.items[tpag_index];
    if (tpag->texturePageId < 0 ||
        (uint32_t)tpag->texturePageId >= dw->txtr.count)
        return false;

    DataWin_loadTxtrIfNeeded(dw, (uint32_t)tpag->texturePageId);
    txtr = &dw->txtr.textures[tpag->texturePageId];
    if (!txtr->blobData || txtr->blobSize == 0)
        return false;

    rgba = ImageDecoder_decodeToRgba(txtr->blobData, txtr->blobSize, false,
                                     &tw, &th);
    if (!rgba || tw <= 0 || th <= 0)
    {
        free(rgba);
        return false;
    }

    sw = tpag->sourceWidth;
    sh = tpag->sourceHeight;
    if (tpag->sourceX + sw > tw)
        sw = tw - tpag->sourceX;
    if (tpag->sourceY + sh > th)
        sh = th - tpag->sourceY;
    if (sw <= 0 || sh <= 0)
    {
        free(rgba);
        return false;
    }

    dw_w = size;
    dw_h = size * sh / sw;
    if (dw_h > size)
    {
        dw_h = size;
        dw_w = size * sw / sh;
    }
    if (dw_w <= 0 || dw_h <= 0)
    {
        free(rgba);
        return false;
    }
    ox = (size - dw_w) / 2;
    oy = (size - dw_h) / 2;

    for (dy = 0; dy < dw_h; dy++)
    {
        int sy = tpag->sourceY + dy * sh / dw_h;

        for (dx = 0; dx < dw_w; dx++)
        {
            int sx = tpag->sourceX + dx * sw / dw_w;
            uint8_t *p = rgba + ((size_t)sy * tw + sx) * 4;
            unsigned a = p[3];
            unsigned r = p[0] * a / 255;
            unsigned g = p[1] * a / 255;
            unsigned b = p[2] * a / 255;

            cover[(oy + dy) * size + ox + dx] =
                LCD_RGBPACK(r, g, b);
        }
    }
    free(rgba);
    return true;
}

static bool ut_cover_from_data(const char *path, int x, int y, int size)
{
    void *pool = NULL;
    int handle = -1;
    size_t want;
    size_t avail;
    DataWinParserOptions options = {0};
    DataWin *dw;
    int sprite;
    fb_data *cover;

    avail = core_allocatable();
    if (avail <= UT_COVER_RESERVE)
        return false;
    want = avail - UT_COVER_RESERVE;
    if (want > UT_COVER_MAX)
        want = UT_COVER_MAX;
    if (want < UT_COVER_MIN)
        return false;

    handle = core_alloc(want);
    if (handle <= 0)
    {
        if (want == UT_COVER_MIN)
            return false;
        want = UT_COVER_MIN;
        handle = core_alloc(want);
        if (handle <= 0)
            return false;
    }
    pool = core_get_data_pinned(handle);
    if (!ut_heap_init(pool, want))
    {
        core_put_data_pinned(pool);
        core_free(handle);
        return false;
    }

    options.parseGen8 = true;
    options.parseSprt = true;
    options.parseTpag = true;
    options.parseStrg = true;
    options.parseTxtr = true;
    options.loadType = DATAWINLOADTYPE_LOAD_PER_CHUNK;
    options.lazyLoadTextures = true;
    options.skipLoadingPreciseMasksForNonPreciseSprites = true;

    dw = DataWin_parse(path, options);
    sprite = dw ? ut_find_sprite(dw, "spr_undertaletitle") : -1;
    if (sprite < 0 && dw)
        sprite = ut_find_sprite(dw, "spr_heart");
    if (sprite < 0)
    {
        if (dw)
            DataWin_free(dw);
        ut_heap_deinit();
        core_put_data_pinned(pool);
        core_free(handle);
        return false;
    }

    cover = malloc((size_t)size * size * sizeof(fb_data));
    if (!cover)
    {
        DataWin_free(dw);
        ut_heap_deinit();
        core_put_data_pinned(pool);
        core_free(handle);
        return false;
    }
    memset(cover, 0, (size_t)size * size * sizeof(fb_data));
    if (!ut_cover_draw_sprite(dw, sprite, size, cover))
    {
        free(cover);
        DataWin_free(dw);
        ut_heap_deinit();
        core_put_data_pinned(pool);
        core_free(handle);
        return false;
    }
    lcd_bitmap(cover, x, y, size, size);
    free(cover);

    DataWin_free(dw);
    ut_heap_deinit();
    core_put_data_pinned(pool);
    core_free(handle);
    return true;
}

static bool ut_cover_from_jpeg(int x, int y, int size)
{
    struct bitmap bm;
    unsigned char *buf;
    int maxsize = BM_SCALED_SIZE(size, size, FORMAT_NATIVE, false);
    int handle;
    bool ok = false;

    handle = core_alloc(maxsize);
    if (handle <= 0)
        return false;
    buf = core_get_data_pinned(handle);
    if (buf)
    {
        memset(&bm, 0, sizeof(bm));
        bm.width = size;
        bm.height = size;
        bm.data = buf;
        if (read_jpeg_file("/Undertale/cover.jpg", &bm, maxsize,
                           FORMAT_NATIVE | FORMAT_RESIZE | FORMAT_DITHER,
                           NULL) > 0)
        {
            lcd_bitmap((fb_data *)buf, x + (size - bm.width) / 2,
                       y + (size - bm.height) / 2, bm.width, bm.height);
            ok = true;
        }
    }
    core_unpin(handle);
    core_free(handle);
    return ok;
}

bool undertale_cover_draw(int x, int y, int size)
{
    char path[64];

    if (size < 8)
        return false;
    if (size > 160)
        size = 160;

    if (file_exists("/Undertale/cover.jpg"))
        return ut_cover_from_jpeg(x, y, size);

    snprintf(path, sizeof(path), "/Undertale/game.ios");
    if (!file_exists(path))
        snprintf(path, sizeof(path), "/Undertale/data.win");
    if (!file_exists(path))
        return false;

    return ut_cover_from_data(path, x, y, size);
}
