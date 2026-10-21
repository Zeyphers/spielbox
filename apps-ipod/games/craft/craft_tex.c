/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * The painter. Each texture has a small routine of its own; they share a
 * random stream per texture so that changing one never changes another.
 *
 * Parts, in order:
 *   - helpers
 *   - block textures
 *   - item icons
 *   - mob sprites
 *   - cracks and clouds
 ****************************************************************************/

#include <string.h>
#include "games/craft/craft_tex.h"
#include "games/craft/craft_block.h"
#include "games/craft/craft_math.h"

static uint32_t rs;
static uint16_t *cur;

/** helpers **/

static int rnd(int n)
{
    return cr_rand_n(&rs, n);
}

/* -v..v */
static int jit(int v)
{
    return rnd(2 * v + 1) - v;
}

static void begin(uint16_t *t, int seed)
{
    cur = t;
    rs = 0x9e3779b9u ^ (uint32_t)(seed * 2654435761u) ^ 1u;
    cr_rand(&rs);
}

static void put(int x, int y, uint16_t c)
{
    if (x >= 0 && y >= 0 && x < TEX_SIZE && y < TEX_SIZE)
        cur[y * TEX_SIZE + x] = c;
}

/* Base colour, each texel nudged by up to 'v' in brightness. */
static void noise(int r, int g, int b, int v)
{
    int i;
    for (i = 0; i < TEX_TEXELS; i++)
    {
        int d = jit(v);
        cur[i] = cr_rgb(r + d, g + d, b + d);
    }
}

static uint16_t shade(int r, int g, int b, int v)
{
    int d = jit(v);
    return cr_rgb(r + d, g + d, b + d);
}

static void clear(void)
{
    memset(cur, 0, TEX_TEXELS * sizeof(uint16_t));
}

static void rect(int x0, int y0, int x1, int y1, uint16_t c)
{
    int x, y;
    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++)
            put(x, y, c);
}

static void border(uint16_t c)
{
    int i;
    for (i = 0; i < TEX_SIZE; i++)
    {
        put(i, 0, c);
        put(i, TEX_SIZE - 1, c);
        put(0, i, c);
        put(TEX_SIZE - 1, i, c);
    }
}

static void spots(int count, int size, int r, int g, int b)
{
    while (count-- > 0)
    {
        int x = rnd(TEX_SIZE - 2) + 1, y = rnd(TEX_SIZE - 2) + 1, n;
        for (n = 0; n < size; n++)
        {
            put(x, y, shade(r, g, b, 15));
            x += rnd(3) - 1;
            y += rnd(3) - 1;
        }
    }
}

/* Irregular stones: each texel takes its nearest seed's shade, and texels
 * nearly as close to a second seed are the mortar between them. */
static void cells(int n, int r, int g, int b, int spread, int edge)
{
    int sx[12], sy[12], sv[12], i, x, y;

    for (i = 0; i < n; i++)
    {
        sx[i] = rnd(TEX_SIZE);
        sy[i] = rnd(TEX_SIZE);
        sv[i] = jit(spread);
    }
    for (y = 0; y < TEX_SIZE; y++)
        for (x = 0; x < TEX_SIZE; x++)
        {
            int best = 9999, second = 9999, bi = 0;
            for (i = 0; i < n; i++)
            {
                int dx = iabs(x - sx[i]), dy = iabs(y - sy[i]), d;
                if (dx > TEX_SIZE / 2) dx = TEX_SIZE - dx;
                if (dy > TEX_SIZE / 2) dy = TEX_SIZE - dy;
                d = dx * dx + dy * dy;
                if (d < best)
                {
                    second = best;
                    best = d;
                    bi = i;
                }
                else if (d < second)
                    second = d;
            }
            if (second - best < 3)
                put(x, y, shade(r - edge, g - edge, b - edge, 6));
            else
                put(x, y, shade(r + sv[bi], g + sv[bi], b + sv[bi], 7));
        }
}

/* Courses of bricks 'h' tall and 'w' long, every other course offset. */
static void bricks(int w, int h, int r, int g, int b, int mr, int mg, int mb)
{
    int x, y;
    for (y = 0; y < TEX_SIZE; y++)
        for (x = 0; x < TEX_SIZE; x++)
        {
            int course = y / h, off = (course & 1) ? w / 2 : 0;
            if (y % h == h - 1 || (x + off) % w == w - 1)
                put(x, y, shade(mr, mg, mb, 6));
            else
                put(x, y, shade(r, g, b, 10));
        }
}

static void ore(int r, int g, int b)
{
    noise(125, 125, 125, 12);
    spots(5, 4, r, g, b);
}

static void wool(int r, int g, int b)
{
    int x, y;
    for (y = 0; y < TEX_SIZE; y++)
        for (x = 0; x < TEX_SIZE; x++)
        {
            int d = ((x + y) & 3) == 0 ? -10 : 0;
            put(x, y, shade(r + d, g + d, b + d, 6));
        }
}

static void metal(int r, int g, int b)
{
    noise(r, g, b, 4);
    border(cr_rgb(r - 50, g - 50, b - 50));
    rect(2, 2, 13, 2, cr_rgb(r + 30, g + 30, b + 30));
    rect(2, 2, 2, 13, cr_rgb(r + 30, g + 30, b + 30));
}

static void leaves(int r, int g, int b)
{
    int i;
    noise(r, g, b, 22);
    for (i = 0; i < TEX_TEXELS; i++)
        if (rnd(100) < 22)
            cur[i] = TEX_CLEAR;
}

/* A plant: blades or a stem rising from the bottom row. */
static void stem(int x, int top, uint16_t c)
{
    int y;
    for (y = top; y < TEX_SIZE; y++)
        put(x, y, c);
}

static void flower(int r, int g, int b)
{
    uint16_t green = cr_rgb(40, 120, 30);
    clear();
    stem(7, 7, green);
    put(6, 11, green);
    put(5, 10, green);
    put(8, 12, green);
    put(9, 11, green);
    rect(6, 3, 8, 6, cr_rgb(r, g, b));
    put(7, 2, cr_rgb(r, g, b));
    put(5, 4, cr_rgb(r, g, b));
    put(9, 5, cr_rgb(r, g, b));
    put(7, 4, cr_rgb(r / 2 + 100, g / 2 + 100, 40));
}

/** block textures **/

static void paint_tex(struct cr_art *art)
{
    int x, y, i;

    begin(art->tex[T_STONE], T_STONE);
    noise(125, 125, 125, 10);
    spots(6, 3, 105, 105, 105);

    begin(art->tex[T_DIRT], T_DIRT);
    noise(134, 96, 67, 14);
    spots(6, 2, 105, 75, 50);

    begin(art->tex[T_GRASS_TOP], T_GRASS_TOP);
    noise(96, 158, 58, 18);

    begin(art->tex[T_GRASS_SIDE], T_GRASS_SIDE);
    noise(134, 96, 67, 14);
    spots(6, 2, 105, 75, 50);
    for (x = 0; x < TEX_SIZE; x++)
    {
        int h = 3 + rnd(3);
        for (y = 0; y < h; y++)
            put(x, y, shade(96, 158, 58, 16));
    }

    begin(art->tex[T_COBBLE], T_COBBLE);
    cells(9, 120, 120, 120, 22, 55);

    begin(art->tex[T_PLANKS], T_PLANKS);
    for (y = 0; y < TEX_SIZE; y++)
    {
        int board = y / 4, seam = (board * 7 + 3) % TEX_SIZE;
        for (x = 0; x < TEX_SIZE; x++)
        {
            if (y % 4 == 3 || x == seam)
                put(x, y, shade(110, 85, 50, 4));
            else
                put(x, y, shade(165, 132, 80, 8 + (x * 5 + board) % 7));
        }
    }

    begin(art->tex[T_BEDROCK], T_BEDROCK);
    for (i = 0; i < TEX_TEXELS; i++)
    {
        int v = rnd(3) == 0 ? 40 : rnd(2) ? 85 : 130;
        cur[i] = shade(v, v, v, 10);
    }

    begin(art->tex[T_SAND], T_SAND);
    noise(219, 207, 160, 9);

    begin(art->tex[T_GRAVEL], T_GRAVEL);
    cells(12, 130, 122, 118, 30, 40);

    begin(art->tex[T_LOG_SIDE], T_LOG_SIDE);
    for (x = 0; x < TEX_SIZE; x++)
    {
        int col = jit(12) - ((x % 4 == 0) ? 22 : 0);
        for (y = 0; y < TEX_SIZE; y++)
            put(x, y, shade(104 + col, 81 + col, 50 + col, 6));
    }

    begin(art->tex[T_LOG_TOP], T_LOG_TOP);
    for (y = 0; y < TEX_SIZE; y++)
        for (x = 0; x < TEX_SIZE; x++)
        {
            int dx = 2 * x - 15, dy = 2 * y - 15;
            int d = cr_sqrt(INT2FIX(dx * dx + dy * dy)) >> FIX_SHIFT;
            if (x == 0 || y == 0 || x == 15 || y == 15)
                put(x, y, shade(104, 81, 50, 8));
            else if ((d / 3) & 1)
                put(x, y, shade(150, 118, 70, 6));
            else
                put(x, y, shade(185, 150, 95, 6));
        }

    begin(art->tex[T_LEAVES], T_LEAVES);
    leaves(58, 128, 38);

    begin(art->tex[T_GLASS], T_GLASS);
    clear();
    border(cr_rgb(200, 230, 235));
    for (i = 3; i < 7; i++)
        put(i, 9 - i, cr_rgb(235, 250, 250));
    for (i = 9; i < 12; i++)
        put(i, 19 - i, cr_rgb(235, 250, 250));

    begin(art->tex[T_COAL_ORE], T_COAL_ORE);
    ore(35, 35, 35);
    begin(art->tex[T_IRON_ORE], T_IRON_ORE);
    ore(216, 172, 140);
    begin(art->tex[T_GOLD_ORE], T_GOLD_ORE);
    ore(250, 230, 70);
    begin(art->tex[T_DIAMOND_ORE], T_DIAMOND_ORE);
    ore(90, 235, 240);

    begin(art->tex[T_WATER], T_WATER);
    for (y = 0; y < TEX_SIZE; y++)
        for (x = 0; x < TEX_SIZE; x++)
        {
            int w = ((x + 2 * y) % 8 < 2) ? 18 : 0;
            put(x, y, shade(45 + w, 80 + w, 215 + w / 2, 8));
        }

    begin(art->tex[T_SNOW], T_SNOW);
    noise(240, 248, 250, 5);

    begin(art->tex[T_SNOW_SIDE], T_SNOW_SIDE);
    noise(134, 96, 67, 14);
    for (x = 0; x < TEX_SIZE; x++)
    {
        int h = 3 + rnd(3);
        for (y = 0; y < h; y++)
            put(x, y, shade(240, 248, 250, 5));
    }

    begin(art->tex[T_CACTUS_SIDE], T_CACTUS_SIDE);
    for (y = 0; y < TEX_SIZE; y++)
        for (x = 0; x < TEX_SIZE; x++)
        {
            if (x % 5 == 2)
                put(x, y, shade(40, 140, 55, 8));
            else
                put(x, y, shade(15, 100, 30, 8));
        }
    for (i = 0; i < 10; i++)
        put(rnd(16), rnd(16), cr_rgb(20, 20, 20));

    begin(art->tex[T_CACTUS_TOP], T_CACTUS_TOP);
    noise(25, 115, 40, 8);
    border(cr_rgb(15, 90, 25));
    rect(6, 6, 9, 9, cr_rgb(70, 160, 70));

    begin(art->tex[T_BRICK], T_BRICK);
    bricks(8, 4, 150, 64, 50, 175, 165, 150);

    begin(art->tex[T_BOOKSHELF], T_BOOKSHELF);
    noise(165, 132, 80, 6);
    for (y = 1; y < 15; y++)
    {
        if (y == 7 || y == 8)
            continue;
        for (x = 1; x < 15; x++)
        {
            int book = x / 2 + (y > 8 ? 3 : 0);
            static const uint8_t pal[6][3] = {
                {140, 30, 30}, {40, 60, 140}, {40, 110, 40},
                {150, 120, 40}, {90, 40, 90}, {60, 60, 60} };
            const uint8_t *p = pal[book % 6];
            put(x, y, shade(p[0], p[1], p[2], (y == 1 || y == 9) ? 0 : 6));
        }
    }

    begin(art->tex[T_TABLE_TOP], T_TABLE_TOP);
    noise(165, 132, 80, 8);
    border(cr_rgb(90, 65, 40));
    for (i = 1; i < 15; i++)
    {
        put(5, i, cr_rgb(110, 85, 50));
        put(10, i, cr_rgb(110, 85, 50));
        put(i, 5, cr_rgb(110, 85, 50));
        put(i, 10, cr_rgb(110, 85, 50));
    }

    begin(art->tex[T_TABLE_SIDE], T_TABLE_SIDE);
    noise(150, 118, 72, 8);
    rect(0, 0, 15, 2, cr_rgb(110, 85, 50));
    rect(3, 5, 5, 12, cr_rgb(130, 130, 130));      /* saw */
    rect(10, 5, 12, 7, cr_rgb(100, 100, 100));     /* hammer */
    rect(11, 8, 11, 12, cr_rgb(90, 65, 40));

    begin(art->tex[T_FURNACE_TOP], T_FURNACE_TOP);
    noise(115, 115, 115, 8);
    border(cr_rgb(80, 80, 80));

    begin(art->tex[T_FURNACE_FRONT], T_FURNACE_FRONT);
    cells(9, 118, 118, 118, 18, 45);
    rect(3, 8, 12, 13, cr_rgb(25, 25, 25));
    rect(4, 11, 11, 12, cr_rgb(200, 90, 20));
    rect(3, 3, 12, 4, cr_rgb(70, 70, 70));

    begin(art->tex[T_TORCH], T_TORCH);
    clear();
    rect(7, 6, 8, 15, cr_rgb(120, 90, 50));
    rect(7, 3, 8, 5, cr_rgb(255, 210, 60));
    put(7, 2, cr_rgb(255, 250, 200));
    put(8, 4, cr_rgb(255, 140, 30));

    begin(art->tex[T_RED_FLOWER], T_RED_FLOWER);
    flower(220, 30, 30);
    begin(art->tex[T_YELLOW_FLOWER], T_YELLOW_FLOWER);
    flower(250, 230, 40);

    begin(art->tex[T_TALL_GRASS], T_TALL_GRASS);
    clear();
    for (i = 0; i < 7; i++)
    {
        int bx = 1 + rnd(14), top = 3 + rnd(8);
        for (y = top; y < TEX_SIZE; y++)
            put(bx + (y < top + 3 ? (i & 1) : 0), y, shade(80, 150, 50, 20));
    }

    begin(art->tex[T_SAPLING], T_SAPLING);
    clear();
    stem(7, 7, cr_rgb(100, 75, 40));
    for (y = 2; y < 10; y++)
        for (x = 3; x < 13; x++)
            if (iabs(x - 7) + iabs(y - 5) < 5 && rnd(4))
                put(x, y, shade(50, 130, 40, 20));

    begin(art->tex[T_WOOL], T_WOOL);
    wool(232, 232, 232);
    begin(art->tex[T_RED_WOOL], T_RED_WOOL);
    wool(170, 45, 40);
    begin(art->tex[T_BLUE_WOOL], T_BLUE_WOOL);
    wool(50, 65, 160);
    begin(art->tex[T_GREEN_WOOL], T_GREEN_WOOL);
    wool(70, 110, 35);
    begin(art->tex[T_YELLOW_WOOL], T_YELLOW_WOOL);
    wool(225, 200, 50);
    begin(art->tex[T_BLACK_WOOL], T_BLACK_WOOL);
    wool(30, 30, 35);

    begin(art->tex[T_GLOWSTONE], T_GLOWSTONE);
    cells(8, 215, 165, 90, 25, 60);
    spots(5, 2, 255, 240, 190);

    begin(art->tex[T_TNT_SIDE], T_TNT_SIDE);
    for (y = 0; y < TEX_SIZE; y++)
        for (x = 0; x < TEX_SIZE; x++)
            put(x, y, (x % 4 == 0) ? shade(150, 35, 25, 5)
                                   : shade(200, 50, 35, 8));
    rect(0, 5, 15, 10, cr_rgb(230, 230, 225));
    {
        /* T N T in a 3x4 face */
        static const char *const glyph[4] = {
            "###.#..#.###",
            ".#..##.#..#.",
            ".#..#.##..#.",
            ".#..#..#..#.",
        };
        for (y = 0; y < 4; y++)
            for (x = 0; x < 12; x++)
                if (glyph[y][x] == '#')
                    put(x + 2, y + 6, cr_rgb(20, 20, 20));
    }

    begin(art->tex[T_TNT_TOP], T_TNT_TOP);
    noise(190, 50, 35, 8);
    rect(6, 6, 9, 9, cr_rgb(90, 90, 90));
    rect(7, 7, 8, 8, cr_rgb(40, 40, 40));

    begin(art->tex[T_STONE_BRICK], T_STONE_BRICK);
    bricks(16, 8, 122, 122, 122, 80, 80, 80);

    begin(art->tex[T_BIRCH_SIDE], T_BIRCH_SIDE);
    noise(215, 215, 205, 8);
    for (i = 0; i < 7; i++)
    {
        int bx = rnd(13), by = rnd(16), len = 2 + rnd(3);
        rect(bx, by, bx + len, by, cr_rgb(40, 40, 35));
    }

    begin(art->tex[T_BIRCH_LEAVES], T_BIRCH_LEAVES);
    leaves(110, 160, 75);

    begin(art->tex[T_SANDSTONE], T_SANDSTONE);
    for (y = 0; y < TEX_SIZE; y++)
    {
        int band = (y < 3) ? 12 : (y > 12) ? -12 : (y % 3 == 0 ? -6 : 0);
        for (x = 0; x < TEX_SIZE; x++)
            put(x, y, shade(216 + band, 202 + band, 154 + band, 5));
    }

    begin(art->tex[T_SANDSTONE_TOP], T_SANDSTONE_TOP);
    noise(220, 207, 160, 5);

    begin(art->tex[T_LAVA], T_LAVA);
    for (y = 0; y < TEX_SIZE; y++)
        for (x = 0; x < TEX_SIZE; x++)
        {
            int h = (x * 3 + y * 5 + rnd(6)) % 11;
            put(x, y, h < 3 ? cr_rgb(255, 200, 60)
                    : h < 7 ? cr_rgb(235, 120, 20)
                            : cr_rgb(200, 70, 15));
        }

    begin(art->tex[T_OBSIDIAN], T_OBSIDIAN);
    noise(22, 18, 34, 6);
    spots(6, 3, 65, 45, 95);

    begin(art->tex[T_MOSSY], T_MOSSY);
    cells(9, 120, 120, 120, 22, 55);
    spots(8, 4, 70, 120, 55);

    begin(art->tex[T_IRON_BLOCK], T_IRON_BLOCK);
    metal(215, 215, 215);
    begin(art->tex[T_GOLD_BLOCK], T_GOLD_BLOCK);
    metal(245, 210, 60);
    begin(art->tex[T_DIAMOND_BLOCK], T_DIAMOND_BLOCK);
    metal(110, 225, 220);

    begin(art->tex[T_PUMPKIN_SIDE], T_PUMPKIN_SIDE);
    for (y = 0; y < TEX_SIZE; y++)
        for (x = 0; x < TEX_SIZE; x++)
            put(x, y, (x % 5 == 0) ? shade(165, 95, 15, 5)
                                   : shade(205, 125, 25, 8));

    memcpy(art->tex[T_PUMPKIN_FACE], art->tex[T_PUMPKIN_SIDE],
           sizeof(art->tex[0]));
    begin(art->tex[T_PUMPKIN_FACE], T_PUMPKIN_FACE);
    rect(3, 4, 5, 6, cr_rgb(40, 20, 5));
    rect(10, 4, 12, 6, cr_rgb(40, 20, 5));
    rect(3, 10, 12, 11, cr_rgb(40, 20, 5));
    rect(5, 12, 10, 12, cr_rgb(40, 20, 5));

    begin(art->tex[T_PUMPKIN_TOP], T_PUMPKIN_TOP);
    noise(200, 120, 25, 8);
    rect(7, 7, 8, 8, cr_rgb(90, 70, 30));
}

/** item icons **/

/* A block's icon is a small isometric cube: the top in full light, the
 * left face at four fifths and the right at three fifths, which is the
 * lighting the world gives them. */
static uint16_t dim565(uint16_t c, int num, int den)
{
    int r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
    uint16_t o;
    r = r * num / den;
    g = g * num / den;
    b = b * num / den;
    o = (uint16_t)((r << 11) | (g << 5) | b);
    return o == TEX_CLEAR ? 0x0821 : o;
}

static void iso_cube(uint16_t *dst, const uint16_t *top, const uint16_t *side)
{
    int px, py;

    for (py = 0; py < TEX_SIZE; py++)
        for (px = 0; px < TEX_SIZE; px++)
        {
            uint16_t c = TEX_CLEAR;
            /* top rhombus centred on (8,4), 8 across and 4 down */
            int tx2 = 2 * px - 15, ty2 = 4 * py - 14;   /* in sixteenths */
            if (iabs(tx2) + iabs(ty2) <= 16)
            {
                int u = (tx2 + ty2 + 16) * 15 / 32;
                int v = (ty2 - tx2 + 16) * 15 / 32;
                c = top[clampi(v, 0, 15) * TEX_SIZE + clampi(u, 0, 15)];
            }
            else if (px < 8)
            {
                int y0 = 4 + px / 2;
                if (py >= y0 && py < y0 + 8)
                {
                    int u = px * 2, v = (py - y0) * 2;
                    c = side[v * TEX_SIZE + u];
                    if (c != TEX_CLEAR)
                        c = dim565(c, 4, 5);
                }
            }
            else
            {
                int y0 = 8 - (px - 8) / 2;
                if (py >= y0 && py < y0 + 8)
                {
                    int u = (px - 8) * 2, v = (py - y0) * 2;
                    c = side[v * TEX_SIZE + u];
                    if (c != TEX_CLEAR)
                        c = dim565(c, 3, 5);
                }
            }
            dst[py * TEX_SIZE + px] = c;
        }
}

/* A tool, a stick and the rest are drawn on the diagonal Minecraft draws
 * them on: handle from bottom left, business end top right. */
static void handle(int len)
{
    int i;
    for (i = 0; i < len; i++)
    {
        put(2 + i, 13 - i, cr_rgb(120, 88, 48));
        put(3 + i, 13 - i, cr_rgb(85, 60, 30));
    }
}

static void tool_icon(uint16_t *dst, int kind, int tier)
{
    static const uint8_t mat[4][3] = {
        {165, 132, 80}, {135, 135, 135}, {225, 225, 225}, {95, 235, 225} };
    uint16_t c = cr_rgb(mat[tier][0], mat[tier][1], mat[tier][2]);
    uint16_t d = cr_rgb(mat[tier][0] * 2 / 3, mat[tier][1] * 2 / 3,
                        mat[tier][2] * 2 / 3);
    int i;

    begin(dst, 500 + kind * 4 + tier);
    clear();

    switch (kind)
    {
        case TOOL_PICK:
            handle(9);
            for (i = -5; i <= 5; i++)
            {
                int bend = (iabs(i) > 3) ? 1 : 0;
                put(10 + i + bend, 5 + i - bend, c);
                put(11 + i + bend, 5 + i - bend, d);
            }
            put(11, 4, c);
            break;
        case TOOL_SHOVEL:
            handle(8);
            rect(10, 2, 13, 5, c);
            rect(11, 3, 12, 4, d);
            put(9, 6, d);
            break;
        case TOOL_AXE:
            handle(9);
            rect(8, 1, 11, 4, c);
            rect(7, 2, 8, 5, c);
            rect(9, 2, 10, 3, d);
            break;
        case TOOL_SWORD:
            for (i = 0; i < 9; i++)
            {
                put(5 + i, 10 - i, c);
                put(6 + i, 10 - i, d);
            }
            rect(3, 9, 4, 10, cr_rgb(85, 60, 30));
            for (i = -2; i <= 2; i++)
                put(5 + i, 10 + i, cr_rgb(70, 70, 70));
            put(2, 12, cr_rgb(120, 88, 48));
            put(3, 11, cr_rgb(120, 88, 48));
            put(1, 13, cr_rgb(70, 70, 70));
            break;
    }
}

static void blob(int cx, int cy, int rx, int ry, int r, int g, int b, int v)
{
    int x, y;
    for (y = cy - ry; y <= cy + ry; y++)
        for (x = cx - rx; x <= cx + rx; x++)
        {
            int dx = (x - cx) * 16 / (rx ? rx : 1);
            int dy = (y - cy) * 16 / (ry ? ry : 1);
            if (dx * dx + dy * dy <= 256 + 64)
                put(x, y, shade(r, g, b, v));
        }
}

static void paint_icons(struct cr_art *art)
{
    int id, i;

    for (id = 1; id < 64; id++)
    {
        const struct cr_block_def *d = &cr_blocks[id];
        if (!d->name || d->render == RK_END || d->render == RK_AIR)
            continue;
        if (d->render == RK_CROSS)
            memcpy(art->icon[id], art->tex[d->tex_side],
                   sizeof(art->icon[0]));
        else
            iso_cube(art->icon[id], art->tex[d->tex_top],
                     art->tex[d->tex_side]);
    }

    begin(art->icon[I_STICK], I_STICK);
    clear();
    handle(11);

    begin(art->icon[I_COAL], I_COAL);
    clear();
    blob(8, 8, 5, 4, 40, 40, 45, 12);

    begin(art->icon[I_IRON], I_IRON);
    clear();
    for (i = 0; i < 4; i++)
        rect(3 + i, 6 + i, 12 - i, 6 + i, cr_rgb(215 - i * 20, 215 - i * 20,
                                                 215 - i * 20));
    rect(2, 10, 13, 11, cr_rgb(150, 150, 150));

    begin(art->icon[I_GOLD], I_GOLD);
    clear();
    for (i = 0; i < 4; i++)
        rect(3 + i, 6 + i, 12 - i, 6 + i, cr_rgb(250 - i * 15, 220 - i * 20,
                                                 70));
    rect(2, 10, 13, 11, cr_rgb(200, 160, 30));

    begin(art->icon[I_DIAMOND], I_DIAMOND);
    clear();
    for (i = 0; i < 5; i++)
    {
        rect(6 - i, 3 + i, 9 + i, 3 + i, cr_rgb(120, 240, 235));
        rect(2 + i, 8 + i, 13 - i, 8 + i, cr_rgb(60, 200, 200 - i * 10));
    }
    put(6, 5, cr_rgb(240, 255, 255));

    begin(art->icon[I_APPLE], I_APPLE);
    clear();
    blob(8, 9, 5, 5, 210, 25, 30, 12);
    rect(8, 2, 8, 4, cr_rgb(90, 60, 30));
    put(9, 3, cr_rgb(50, 140, 40));
    put(10, 3, cr_rgb(50, 140, 40));
    put(6, 7, cr_rgb(255, 160, 160));

    begin(art->icon[I_PORK], I_PORK);
    clear();
    blob(8, 8, 6, 4, 235, 140, 140, 12);
    rect(4, 7, 11, 7, cr_rgb(250, 220, 220));

    begin(art->icon[I_COOKED_PORK], I_COOKED_PORK);
    clear();
    blob(8, 8, 6, 4, 160, 95, 50, 12);
    rect(4, 7, 11, 7, cr_rgb(220, 170, 120));

    begin(art->icon[I_FLESH], I_FLESH);
    clear();
    blob(8, 8, 5, 4, 125, 100, 60, 25);
    spots(3, 2, 80, 110, 50);

    begin(art->icon[I_GUNPOWDER], I_GUNPOWDER);
    clear();
    for (i = 0; i < 40; i++)
    {
        int x = 3 + rnd(10), y = 6 + rnd(8);
        put(x, y, shade(90, 90, 90, 30));
    }

    for (id = I_TOOL_FIRST; id < I_TOOL_END; id++)
        tool_icon(art->icon[id], cr_tool_kind(id), cr_tool_tier(id) - 1);
}

/** mob sprites **/

static uint16_t *spr;

static void sput(int x, int y, uint16_t c)
{
    if (x >= 0 && y >= 0 && x < SPR_W && y < SPR_H)
        spr[y * SPR_W + x] = c;
}

static void srect(int x0, int y0, int x1, int y1, int r, int g, int b, int v)
{
    int x, y;
    for (y = y0; y <= y1; y++)
        for (x = x0; x <= x1; x++)
            sput(x, y, shade(r, g, b, v));
}

static void paint_sprites(struct cr_art *art)
{
    memset(art->sprite, 0, sizeof(art->sprite));

    /* Pig, from the side: 16 wide, the bottom eleven rows. */
    spr = art->sprite[SPR_PIG];
    rs = 777;
    srect(2, 22, 13, 28, 240, 160, 160, 8);
    srect(0, 21, 4, 26, 245, 170, 170, 6);
    srect(0, 24, 1, 25, 220, 110, 120, 0);
    sput(2, 22, cr_rgb(20, 20, 20));
    srect(3, 29, 4, 31, 225, 140, 140, 4);
    srect(11, 29, 12, 31, 225, 140, 140, 4);
    sput(14, 23, cr_rgb(230, 150, 150));

    /* Zombie, from the front. */
    spr = art->sprite[SPR_ZOMBIE];
    srect(4, 0, 11, 7, 80, 150, 70, 12);
    sput(5, 4, cr_rgb(20, 40, 20));
    sput(6, 4, cr_rgb(20, 40, 20));
    sput(9, 4, cr_rgb(20, 40, 20));
    sput(10, 4, cr_rgb(20, 40, 20));
    srect(6, 6, 9, 6, 50, 90, 45, 0);
    srect(4, 8, 11, 19, 40, 160, 170, 10);
    srect(0, 8, 3, 19, 80, 150, 70, 10);
    srect(12, 8, 15, 19, 80, 150, 70, 10);
    srect(4, 20, 11, 31, 70, 60, 150, 10);
    srect(7, 24, 8, 31, 50, 45, 110, 0);

    /* Creeper, from the front. */
    spr = art->sprite[SPR_CREEPER];
    srect(4, 4, 11, 11, 80, 175, 70, 30);
    srect(5, 6, 6, 7, 10, 10, 10, 0);
    srect(9, 6, 10, 7, 10, 10, 10, 0);
    srect(7, 8, 8, 9, 10, 10, 10, 0);
    srect(6, 9, 6, 11, 10, 10, 10, 0);
    srect(9, 9, 9, 11, 10, 10, 10, 0);
    srect(5, 12, 10, 25, 75, 165, 65, 30);
    srect(3, 26, 6, 31, 70, 150, 60, 25);
    srect(9, 26, 12, 31, 70, 150, 60, 25);
}

/** cracks and clouds **/

static void paint_cracks(struct cr_art *art)
{
    int w, s;

    memset(art->crack, 10, sizeof(art->crack));
    rs = 4242;
    for (w = 0; w < 7; w++)
    {
        int x = 7 + rnd(2), y = 7 + rnd(2);
        int dx = rnd(3) - 1, dy = rnd(3) - 1;
        if (!dx && !dy)
            dx = 1;
        for (s = 0; s < 11; s++)
        {
            int stage = 1 + s * 9 / 11;
            if (x < 0 || y < 0 || x > 15 || y > 15)
                break;
            if (art->crack[y * 16 + x] > stage)
                art->crack[y * 16 + x] = stage;
            if (rnd(3) == 0)
                dx = clampi(dx + rnd(3) - 1, -1, 1);
            if (rnd(3) == 0)
                dy = clampi(dy + rnd(3) - 1, -1, 1);
            if (!dx && !dy)
                dy = 1;
            x += dx;
            y += dy;
        }
    }
}

static void paint_clouds(struct cr_art *art)
{
    int x, z;

    memset(art->cloud, 0, sizeof(art->cloud));
    for (z = 0; z < 64; z++)
        for (x = 0; x < 64; x++)
        {
            /* Wrapped at 64 so the sky tiles: the noise is sampled on a
             * torus by folding both coordinates. */
            fix n = cr_noise2(x, z, 8, 991) + cr_noise2(x, z, 4, 992) / 2;
            if (x >= 56)
                n = (n * (64 - x) + (cr_noise2(x - 64, z, 8, 991)
                     + cr_noise2(x - 64, z, 4, 992) / 2) * (x - 56)) / 8;
            if (n > FIX_ONE / 4)
                art->cloud[(z * 64 + x) >> 3] |= 1 << (x & 7);
        }
}

void cr_tex_build(struct cr_art *art)
{
    memset(art->icon, 0, sizeof(art->icon));
    paint_tex(art);
    paint_icons(art);
    paint_sprites(art);
    paint_cracks(art);
    paint_clouds(art);
}
