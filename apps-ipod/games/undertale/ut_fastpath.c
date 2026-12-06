/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: native fast paths for hot events.
 *
 * obj_base_writer's Draw walks the visible part of the dialogue string once
 * per frame, drawing one transformed glyph per character. This file handles
 * the plain English text case directly and returns "not handled" before any
 * side effect for every other case, leaving the interpreter to run.
 *
 * obj_vaporized_new's Draw is an enemy turning to dust: each frame it reads
 * up to four rows of a run-length string and creates its particles. The
 * native version makes fewer, larger ones: one per 8-cell-wide column of
 * the rows it reads.
 *
 * obj_snowfloor's Draw is room_tundra_snowpuzz's 400 snow dots, drawn and
 * pushed natively.
 ****************************************************************************/

#include <stdlib.h>
#include <string.h>

#include "collision.h"
#include "instance.h"
#include "gml_array.h"
#include "stb_ds.h"
#include "math_compat.h"
#include "renderer.h"
#include "sw_renderer.h"
#include "runner.h"
#include "ut_engine.h"
#include "ut_fastpath.h"
#include "vm.h"
#include "vm_builtins.h"
#include "utils.h"

#if UT_FASTPATH

#define UT_FP_SCRIPT "gml_Object_obj_base_writer_Draw_0"
#define UT_FP_SCRIPT_LENGTH 9404u
#define UT_FP_MAX_CALLS 256

static bool s_enabled;
static int32_t s_code_index = -1;
#ifdef SIMULATOR
static bool s_disabled;
#endif

static int32_t s_var_originalstring = -1;
static int32_t s_var_stringpos = -1;
static int32_t s_var_myx = -1;
static int32_t s_var_myy = -1;
static int32_t s_var_halt = -1;
static int32_t s_var_myfont = -1;
static int32_t s_var_mycolor = -1;
static int32_t s_var_spacing = -1;
static int32_t s_var_htextscale = -1;
static int32_t s_var_vtextscale = -1;
static int32_t s_var_writingx = -1;
static int32_t s_var_writingy = -1;
static int32_t s_var_shake = -1;
static int32_t s_var_vtext = -1;
static int32_t s_var_language = -1;
static int32_t s_var_typer = -1;
static int32_t s_var_faceemotion = -1;
static int32_t s_var_flag = -1;
static int32_t s_var_facechoice = -1, s_var_facechange = -1;
static int32_t s_texttype_code = -1;
static BuiltinFunc s_fp_event_user;
static int32_t s_var_direction = -1;
static int32_t s_var_hspeed = -1;
static int32_t s_var_vspeed = -1;

static int32_t s_var_vspacing = -1;
/* Per sprite: whether it is a speech bubble (a spr_blcon* sprite). */
static uint8_t *s_bubble_sprite;
static uint32_t s_bubble_sprite_count;
static int32_t s_textsetup_code = -1;
static int32_t s_button_sprite_code = -1;

typedef struct
{
    int32_t kind; /* 1 text, 2 sprite, 3 coloured text */
    int32_t font;
    uint32_t color;
    int32_t c1, c2, c3, c4;
    char text[16];
    float x, y, xscale, yscale, angle, separation, alpha;
    int32_t tpag;
    float originx, originy;
} fp_call;

struct fp_state
{
    Instance *writer;
    Instance *global;
    const char *text;
    int32_t count;
    RValue writingx;
    RValue writingy;
    RValue mycolor;
    GMLReal spacing;
    GMLReal display_scale;
    GMLReal htextscale;
    GMLReal vtextscale;
    GMLReal shake;
    GMLReal direction;
    GMLReal hspeed;
    GMLReal vspeed;
    int32_t font;
    bool skip_english_kerning;
    /* Speech bubbles: the letters' vertical scale and its origin. */
    GMLReal bubble_k;
    GMLReal bubble_y0;
};

static bool s_shadow;
#ifdef SIMULATOR
static int s_capture_mode; /* 0 none, 1 native, 2 shadow */
static bool s_capture_overflow;
static fp_call s_calls[2][UT_FP_MAX_CALLS];
static int s_call_count[2];
#endif

static bool fp_is_number(RValue v)
{
    switch (v.type)
    {
        case RVALUE_REAL:
        case RVALUE_INT32:
        case RVALUE_INT64:
        case RVALUE_BOOL:
            return true;
        default:
            return false;
    }
}

static int32_t fp_var(VMContext *ctx, const char *name)
{
    return VM_getOrAllocateVarID(ctx, name);
}

#ifdef SIMULATOR
#define FP_REASON_MAX 16
static unsigned s_fp_handled;
static unsigned s_fp_fallback;
static unsigned s_fp_cmd[128];
static unsigned s_fp_esc[128];
static const char *s_fp_reason[FP_REASON_MAX];
static unsigned s_fp_reason_count[FP_REASON_MAX];
static char s_fp_text_reason[24];

static void fp_fail(const char *why)
{
    int i;

    for (i = 0; i < FP_REASON_MAX; i++)
    {
        if (s_fp_reason[i] == NULL)
        {
            s_fp_reason[i] = why;
            s_fp_reason_count[i] = 1;
            return;
        }
        if (strcmp(s_fp_reason[i], why) == 0)
        {
            s_fp_reason_count[i]++;
            return;
        }
    }
}

#define fp_skip(why) fp_fail(why)
#else
#define fp_skip(...) ((void) 0)
#endif
#define fp_debug_state(...) ((void) 0)

/* \T's letter as the typer the writer sets, -1 for one it does not set
 * (the half-size switches, or a letter it leaves alone). */
static int32_t fp_typer_code(char c)
{
    switch (c)
    {
        case 'T': return 4;
        case 't': return 48;
        case '0': return 5;
        case 'S': return 10;
        case 'F': return 16;
        case 's': return 17;
        case 'P': return 18;
        case 'M': return 27;
        case 'U': return 37;
        case 'A': return 47;
        case 'a': return 60;
        case 'R': return 76;
        default: return -1;
    }
}

static bool fp_safe_text(const char *text, int32_t count)
{
    int32_t i;

    for (i = 0; i < count; i++)
    {
        unsigned char c = (unsigned char) text[i];

        if (c < 0x20 || c > 0x7e)
        {
#ifdef SIMULATOR
            snprintf(s_fp_text_reason, sizeof(s_fp_text_reason),
                     "non-ASCII text");
#endif
            return false;
        }
        switch (c)
        {
            case '%': /* face page: creates/destroys state */
            case '>': /* choice screen */
            case '#':
                goto unsupported;
            case '\\':
                if (i + 1 >= count)
                    goto unsupported;
                c = (unsigned char) text[i + 1];
                if (c == 'E')
                {
                    if (i + 2 >= count)
                        goto unsupported;
                    i += 2;
                }
                else if (c == 'S' || c == 'M' || c == 'F')
                {
                    if (i + 2 >= count)
                        goto unsupported;
                    i += 2;
                }
                /* A typer at the very start, which fp_prepare applies. */
                else if (c == 'T' && i == 0 && fp_typer_code(text[1 + 1]) >= 0)
                    i += 2;
                else if (strchr("RGWYXBOLPpC", c) != NULL)
                    i++;
                else
                    goto unsupported;
                break;
            case '^':
                if (i + 1 >= count || text[i + 1] == '0')
                    goto unsupported;
                i++;
                break;
            case '&':
                break;
            case '/':
                /* The interpreter stops at '/', so later bytes are not
                 * commands from this node's point of view. */
                return true;
            case '*':
                /* A button whose sprite is -4 is drawn as the literal '*'. */
                break;
            default:
                break;
        }
        continue;
unsupported:
#ifdef SIMULATOR
        s_fp_cmd[c]++;
        if (c == '\\' && i + 1 < count)
        {
            s_fp_esc[(unsigned char) text[i + 1]]++;
            snprintf(s_fp_text_reason, sizeof(s_fp_text_reason),
                     "escape \\%c", text[i + 1]);
        }
        else
            snprintf(s_fp_text_reason, sizeof(s_fp_text_reason),
                     "command %c", c);
#endif
        return false;
    }
    return true;
}

/* Enemy speech bubbles hold black text in a font that loses half its rows
 * on the 320x240 screen, and most leave the lower half of the bubble empty.
 * The whole message is drawn as much taller as still fits the bubble, its
 * lines spaced to match: twice, where each font texel row lands on its own
 * screen row, or else one and a half. Only the drawing changes; the
 * writer's own position variables are left as the game set them. */
#define UT_BUBBLE_MARGIN 6.0

static GMLReal fp_bubble_scale(VMContext *ctx, const struct fp_state *st,
                               Instance *writer, RValue mycolor)
{
    Runner *runner = ctx->runner;
    DataWin *dw = ctx->dataWin;
    GMLReal wx = RValue_toReal(st->writingx);
    GMLReal wy = RValue_toReal(st->writingy);
    GMLReal pitch, glyph_h, height1;
    int32_t lines = 1;
    const char *c;
    size_t n, k;

    if (s_shadow || s_bubble_sprite == NULL || RValue_toColour(mycolor) != 0)
        return 1.0;
    if (st->font < 0 || (uint32_t) st->font >= dw->font.count)
        return 1.0;
    for (c = st->text; *c != '\0' && *c != '/'; c++)
    {
        if (*c == '&')
            lines++;
        else if (*c == '*')
            return 1.0;         /* button icons are not scaled */
    }
    pitch = RValue_toReal(Instance_getSelfVar(writer, s_var_vspacing));
    if (!(pitch > 0.0))
        return 1.0;
    glyph_h = (GMLReal) dw->font.fonts[st->font].maxGlyphHeight *
              st->vtextscale;
    height1 = (GMLReal) (lines - 1) * pitch + glyph_h;

    n = arrlenu(runner->instances);
    for (k = 0; k < n; k++)
    {
        Instance *b = runner->instances[k];
        const Sprite *spr;
        GMLReal x0, y0, x1, y1;

        if (!b->active || !b->visible || b->spriteIndex < 0 ||
            (uint32_t) b->spriteIndex >= s_bubble_sprite_count ||
            !s_bubble_sprite[b->spriteIndex])
            continue;
        spr = &dw->sprt.sprites[b->spriteIndex];
        x0 = b->x - spr->originX * b->imageXscale;
        x1 = x0 + spr->width * b->imageXscale;
        y0 = b->y - spr->originY * b->imageYscale;
        y1 = y0 + spr->height * b->imageYscale;
        if (x0 > x1) { GMLReal t = x0; x0 = x1; x1 = t; }
        if (y0 > y1) { GMLReal t = y0; y0 = y1; y1 = t; }
        if (wx < x0 || wx > x1 || wy < y0 || wy > y1)
            continue;
        if (wy + 2.0 * height1 <= y1 - UT_BUBBLE_MARGIN)
            return 2.0;
        if (wy + 1.5 * height1 <= y1 - UT_BUBBLE_MARGIN)
            return 1.5;
        return 1.0;
    }
    return 1.0;
}

static bool fp_prepare(VMContext *ctx, int32_t code_index, struct fp_state *st)
{
    Instance *writer;
    Instance *global;
    RValue text;
    RValue stringpos;
    RValue vtext;
    RValue shake;
    RValue language;
    RValue typer;
    RValue myfont;
    RValue spacing;
    RValue hscale;
    RValue vscale;
    GMLReal pos;
    int32_t count;
    int32_t app_width;
    int32_t view_width;

    if (!s_enabled || code_index != s_code_index || ctx == NULL)
        return false;
    if (ctx->runner == NULL || ctx->runner->renderer == NULL)
        return false;

    writer = ctx->currentInstance;
    global = ctx->globalScopeInstance;
    if (writer == NULL || global == NULL)
        return false;

    text = Instance_getSelfVar(writer, s_var_originalstring);
    stringpos = Instance_getSelfVar(writer, s_var_stringpos);
    vtext = Instance_getSelfVar(writer, s_var_vtext);
    shake = Instance_getSelfVar(writer, s_var_shake);
    language = Instance_getSelfVar(global, s_var_language);
    typer = Instance_getSelfVar(global, s_var_typer);
    myfont = Instance_getSelfVar(writer, s_var_myfont);
    spacing = Instance_getSelfVar(writer, s_var_spacing);
    hscale = Instance_getSelfVar(writer, s_var_htextscale);
    vscale = Instance_getSelfVar(writer, s_var_vtextscale);

    if (text.type != RVALUE_STRING || text.string == NULL)
        return false;
    if (language.type != RVALUE_STRING || language.string == NULL ||
        strcmp(language.string, "en") != 0)
    {
        fp_skip("language is not en");
        return false;
    }
#define FP_REQUIRE_NUMBER(name, value) \
    do { if (!fp_is_number(value)) { fp_skip(name); return false; } } while (0)
    FP_REQUIRE_NUMBER("stringpos", stringpos);
    FP_REQUIRE_NUMBER("vtext", vtext);
    FP_REQUIRE_NUMBER("shake", shake);
    FP_REQUIRE_NUMBER("typer", typer);
    FP_REQUIRE_NUMBER("myfont", myfont);
    FP_REQUIRE_NUMBER("spacing", spacing);
    FP_REQUIRE_NUMBER("htextscale", hscale);
    FP_REQUIRE_NUMBER("vtextscale", vscale);
    FP_REQUIRE_NUMBER("writingx",
                      Instance_getSelfVar(writer, s_var_writingx));
    FP_REQUIRE_NUMBER("writingy",
                      Instance_getSelfVar(writer, s_var_writingy));
#undef FP_REQUIRE_NUMBER
    if (RValue_toReal(vtext) != 0.0)
    {
        fp_skip("vertical text");
        return false;
    }
    if (RValue_toReal(shake) < 0.0)
    {
        fp_skip("shake");
        return false;
    }

    pos = RValue_toReal(stringpos);
    if (pos < 0.0 || pos > (GMLReal) strlen(text.string) ||
        pos != (GMLReal) (int32_t) pos)
    {
        fp_skip("string position");
        return false;
    }
    count = (int32_t) pos;
    fp_debug_state(text.string, count, RValue_toInt32(myfont), shake, vtext);
    if (!fp_safe_text(text.string, count))
    {
#ifdef SIMULATOR
        fp_fail(s_fp_text_reason);
#endif
        return false;
    }

    /* The event divides the application-surface width by view_wview. The
     * one-to-one case leaves finalx/finaly exactly at letterx/myy. */
    app_width = ctx->runner->applicationWidth > 0
                    ? ctx->runner->applicationWidth
                    : (int32_t) ctx->dataWin->gen8.defaultWindowWidth;
    view_width = 0;
    if (ctx->runner->viewCurrent >= 0 && ctx->runner->viewCurrent < MAX_VIEWS)
    {
        GMLCamera *camera = Runner_getCameraForView(ctx->runner,
                                                     ctx->runner->viewCurrent);

        if (camera != NULL)
            view_width = camera->viewWidth;
    }
    if (view_width <= 0)
    {
        fp_skip("view width");
        return false;
    }
    st->display_scale = (GMLReal) app_width / (GMLReal) view_width;
    /* The event takes myx and myy from writingx and writingy before its
     * loop reaches a leading \T, whose setup moves them; everything else
     * it reads after. */
    st->writingx = Instance_getSelfVar(writer, s_var_writingx);
    st->writingy = Instance_getSelfVar(writer, s_var_writingy);
    if (count >= 1 && text.string[0] == '\\' && text.string[1] == 'T')
    {
        RValue arg = RValue_makeInt32(fp_typer_code(text.string[2])), r;

        if (s_texttype_code < 0)
            return false;
        Instance_setSelfVar(global, s_var_typer, arg);
        r = VM_callCodeIndex(ctx, s_texttype_code, &arg, 1);
        RValue_free(&r);
        Instance_setSelfVar(global, s_var_facechange, RValue_makeInt32(1));
        typer = Instance_getSelfVar(global, s_var_typer);
        myfont = Instance_getSelfVar(writer, s_var_myfont);
        spacing = Instance_getSelfVar(writer, s_var_spacing);
        hscale = Instance_getSelfVar(writer, s_var_htextscale);
        vscale = Instance_getSelfVar(writer, s_var_vtextscale);
        vtext = Instance_getSelfVar(writer, s_var_vtext);
        shake = Instance_getSelfVar(writer, s_var_shake);
        if (!fp_is_number(typer) || !fp_is_number(myfont) ||
            !fp_is_number(spacing) || !fp_is_number(hscale) ||
            !fp_is_number(vscale) || !fp_is_number(vtext) ||
            !fp_is_number(shake) || RValue_toReal(vtext) != 0.0 ||
            RValue_toReal(shake) < 0.0)
        {
            fp_skip("typer");
            return false;
        }
    }

    st->writer = writer;
    st->global = global;
    st->text = text.string;
    st->count = count;
    st->mycolor = Instance_getSelfVar(writer, s_var_mycolor);
    st->spacing = RValue_toReal(spacing);
    st->htextscale = RValue_toReal(hscale);
    st->vtextscale = RValue_toReal(vscale);
    st->font = RValue_toInt32(myfont);
    st->skip_english_kerning = RValue_toInt32(typer) != 18;
    st->shake = RValue_toReal(shake);
    st->direction = RValue_toReal(Instance_getSelfVar(writer,
                                                      s_var_direction));
    st->hspeed = RValue_toReal(Instance_getSelfVar(writer, s_var_hspeed));
    st->vspeed = RValue_toReal(Instance_getSelfVar(writer, s_var_vspeed));
    st->bubble_y0 = RValue_toReal(st->writingy);
    st->bubble_k = fp_bubble_scale(ctx, st, writer, st->mycolor);

    return true;
}

/* The writer's three letter-spacing tables, as its Draw applies them. The
 * typer table moves the letter being drawn; the font tables move every
 * letter after it, applied once the spacing has been added. */
static void fp_kerning_typer18(int32_t ch, GMLReal *letterx)
{
    switch (ch)
    {
        case 'l': case 'i': case 'I': case '!': case '.': case '?':
            *letterx += 2.0;
            break;
        case 'S': case 'D': case 'A': case '\'':
            *letterx += 1.0;
            break;
        default:
            break;
    }
}

/* Font 8 is Sans's, font 9 Papyrus's. */
static void fp_kerning_font(int32_t font, int32_t ch, GMLReal *letterx)
{
    int32_t d = 0;

    if (font == 8)
    {
        switch (ch)
        {
            case 'w': case 'm': d = 2; break;
            case 'i': case 'l': d = -2; break;
            case 's': case 'j': d = -1; break;
            default: break;
        }
    }
    else if (font == 9)
    {
        switch (ch)
        {
            case 'Q': d = 3; break;
            case 'O': case 'W': d = 2; break;
            case 'D': case 'M': case 'C': case 'A': case 'H': case 'B':
            case 'G':
                d = 1;
                break;
            case 'L': case 'K': case 'T': case 'F': case 'J': d = -1; break;
            case 'P': case 'R': d = -2; break;
            case '.': case '!': case '?': d = -3; break;
            case 'I': case '\'': d = -6; break;
            default: break;
        }
    }
    *letterx += (GMLReal) d;
}

static bool fp_button_icon(VMContext *ctx, const struct fp_state *st,
                           int32_t ch, GMLReal *myx, GMLReal *myy)
{
    Renderer *renderer = ctx->runner->renderer;
    RValue args[2];
    RValue sprite_rv;
    int32_t icontype = (st->font == 9 || st->font == 16) ? 1 : 0;
    int32_t sprite;
    int32_t icon_scale = 1;
    GMLReal spritex;
    GMLReal spritey;

    args[0] = RValue_makeInt32(icontype);
    args[1] = RValue_makeInt32(ch);
    sprite_rv = VM_callCodeIndex(ctx, s_button_sprite_code, args, 2);
    sprite = RValue_toInt32(sprite_rv);
    if (sprite == -4)
        return false;

    if (st->font == 1 || st->font == 13)
        icon_scale = 2;

    spritex = *myx;
    spritey = *myy;
    if (st->font == 1 || st->font == 2)
        spritey += icon_scale;
    if (st->font == 16)
        spritex -= 1.0;
    if (st->font == 9 && icontype == 1)
    {
        int32_t height = 0;

        if (sprite >= 0 && (uint32_t) sprite < ctx->dataWin->sprt.count)
            height = (int32_t) ctx->dataWin->sprt.sprites[sprite].height;
        spritey += GMLReal_floor((height - 16) / 2.0);
    }

    /* The event calls random(shake) twice before drawing the icon. */
    (void) rand();
    (void) rand();
    Renderer_drawSpriteExt(renderer, sprite, 0, (float) spritex,
                           (float) spritey, (float) icon_scale,
                           (float) icon_scale, 0.0f, 0xffffff, 1.0f);

    if (sprite >= 0 && (uint32_t) sprite < ctx->dataWin->sprt.count)
        *myx += (ctx->dataWin->sprt.sprites[sprite].width + 1) * icon_scale;
    Instance_setSelfVar(st->writer, s_var_myx, RValue_makeReal(*myx));
    return true;
}

static bool fp_native(VMContext *ctx, const struct fp_state *st,
                      RValue *result)
{
    Renderer *renderer = ctx->runner->renderer;
    GMLReal myx = RValue_toReal(st->writingx);
    GMLReal myy = RValue_toReal(st->writingy);
    GMLReal letterx = myx;
    GMLReal direction = st->direction;
    bool skip_kerning = st->skip_english_kerning;
    uint32_t color = RValue_toColour(st->mycolor);
    GMLReal scale = st->display_scale;
    int32_t i;

    /* The event always starts from writingx/writingy and draws through
     * stringpos, which is the reveal length rather than an offset. */
    Instance_setSelfVar(st->writer, s_var_myx, st->writingx);
    Instance_setSelfVar(st->writer, s_var_myy, st->writingy);

    for (i = 0; i < st->count; )
    {
        char glyph[2];
        int32_t ch = (unsigned char) st->text[i];

        if (ch == '\\')
        {
            int32_t esc = (unsigned char) st->text[i + 1];

            if (esc == 'E')
            {
                Instance_setSelfVar(st->global, s_var_faceemotion,
                                    RValue_makeReal((GMLReal)
                                        (st->text[i + 2] - '0')));
                i += 3;
                continue;
            }
            if (esc == 'S')
            {
                i += 3;
                continue;
            }
            /* \C: the writer's user event 1, which opens the choice box
             * once. */
            if (esc == 'C')
            {
                RValue arg = RValue_makeInt32(1), r;

                if (s_fp_event_user == NULL)
                    return false;
                r = s_fp_event_user(ctx, &arg, 1);
                RValue_free(&r);
                i += 2;
                continue;
            }
            /* A leading \T was applied by fp_prepare. */
            if (esc == 'T')
            {
                i += 3;
                continue;
            }
            /* \Fn: the face to show. */
            if (esc == 'F')
            {
                char d = st->text[i + 2];

                if (d < '0' || d > '9')
                    return false;
                Instance_setSelfVar(st->global, s_var_facechoice,
                                    RValue_makeReal((GMLReal) (d - '0')));
                Instance_setSelfVar(st->global, s_var_facechange,
                                    RValue_makeInt32(1));
                i += 3;
                continue;
            }
            /* \Mn: global.flag[20] = real(n), a speaker's animation. */
            if (esc == 'M')
            {
                RValue fl = Instance_getSelfVar(st->global, s_var_flag);
                RValue *slot;
                char d = st->text[i + 2];

                if (d < '0' || d > '9' || fl.type != RVALUE_ARRAY ||
                    fl.array == NULL || fl.array->refCount != 1 ||
                    (slot = GMLArray_slot(fl.array, 20)) == NULL)
                    return false;
                RValue_free(slot);
                *slot = RValue_makeReal((GMLReal) (d - '0'));
                i += 3;
                continue;
            }
            switch (esc)
            {
                case 'R': color = 255; break;
                case 'G': color = 65280; break;
                case 'W': color = 16777215; break;
                case 'Y': color = 65535; break;
                case 'X': color = 0; break;
                case 'B': color = 16711680; break;
                case 'O': color = 4235519; break;
                case 'L': color = 16629774; break;
                case 'P': color = 16711935; break;
                case 'p': color = 13941759; break;
                default: return false;
            }
            Instance_setSelfVar(st->writer, s_var_mycolor,
                                RValue_makeReal((GMLReal) color));
            i += 2;
            continue;
        }
        if (ch == '^')
        {
            if (i + 1 >= st->count)
                return false;
            i += 2;
            continue;
        }
        if (ch == '&')
        {
            (void) VM_callCodeIndex(ctx, s_textsetup_code, NULL, 0);
            myx = RValue_toReal(Instance_getSelfVar(st->writer, s_var_myx));
            myy = RValue_toReal(Instance_getSelfVar(st->writer, s_var_myy));
            letterx = myx;
            skip_kerning = RValue_toInt32(
                Instance_getSelfVar(st->global, s_var_typer)) != 18;
            i++;
            continue;
        }
        if (ch == '/')
        {
            int32_t halt = 1;

            if (i + 1 < st->count)
            {
                int32_t next = (unsigned char) st->text[i + 1];

                if (next == '%')
                    halt = 2;
                else if (next == '^' && i + 2 < st->count &&
                         st->text[i + 2] != '0')
                    halt = 4;
                else if (next == '*')
                    halt = 6;
            }
            Instance_setSelfVar(st->writer, s_var_halt,
                                RValue_makeReal((GMLReal) halt));
            break;
        }
        if (ch == '*' && i + 1 < st->count)
        {
            if (fp_button_icon(ctx, st, (unsigned char) st->text[i + 1],
                               &myx, &myy))
            {
                i += 2;
                continue;
            }
            /* sprite -4: the star is drawn literally and the next
             * character is processed normally. */
        }

        glyph[0] = (char) ch;
        glyph[1] = '\0';
        {
            GMLReal offsetx = 0.0;
            GMLReal offsety = 0.0;
            GMLReal shake = st->shake;
            int32_t n = i + 1;

            if (shake > 38.0)
            {
                if (shake == 39.0)
                {
                    direction += 10.0;
                    offsetx += st->hspeed;
                    offsety += st->vspeed;
                }
                else if (shake == 40.0)
                {
                    offsetx += st->hspeed;
                    offsety += st->vspeed;
                }
                else if (shake == 41.0)
                {
                    direction += 10.0 * n;
                    offsetx += st->hspeed;
                    offsety += st->vspeed;
                    direction -= 10.0 * n;
                }
                else if (shake == 42.0)
                {
                    direction += 20.0 * n;
                    offsetx += st->hspeed;
                    offsety += st->vspeed;
                    direction -= 20.0 * n;
                }
                else if (shake == 43.0)
                {
                    direction += 30.0 * n;
                    offsetx += 0.7 * st->hspeed + 10.0;
                    offsety += 0.7 * st->vspeed;
                    direction -= 30.0 * n;
                }
            }
            else
            {
                offsetx += ((GMLReal) rand() / (GMLReal) RAND_MAX) * shake -
                           shake / 2.0;
                offsety += ((GMLReal) rand() / (GMLReal) RAND_MAX) * shake -
                           shake / 2.0;
            }

            if (!skip_kerning)
                fp_kerning_typer18(ch, &letterx);
            renderer->drawFont = st->font;
            renderer->drawColor = color;
            renderer->vtable->drawText(
                renderer, glyph,
                (float) (GMLReal_bankersRound((letterx + offsetx) * scale) /
                         scale),
                (float) (GMLReal_bankersRound(
                             (st->bubble_y0 + (myy + offsety - st->bubble_y0) *
                              st->bubble_k) * scale) / scale),
                (float) st->htextscale,
                (float) (st->vtextscale * st->bubble_k), 0.0f, -1.0f);
            if (st->shake > 38.0)
                Instance_setSelfVar(st->writer, s_var_direction,
                                    RValue_makeReal(direction));
        }

        letterx += st->spacing;
        fp_kerning_font(st->font, ch, &letterx);

        myx = letterx;
        Instance_setSelfVar(st->writer, s_var_myx, RValue_makeReal(myx));
        i++;
    }

    /* WAD 16 scripts fall through with 0, not undefined. */
    *result = RValue_makeReal(0.0);
    return true;
}

/* ---- obj_vaporized_new Draw ---------------------------------------- */

#define UT_VAP_SCRIPT "gml_Object_obj_vaporized_new_Draw_0"
#define UT_VAP_SCRIPT_LENGTH 1304u
#define UT_VAP_PARTICLE 192 /* obj_whtpxlgrav */

static int32_t fp_find_code(VMContext *ctx, const char *name);

/* The instance-scope variable of this name. A name used in several scopes
 * has a VARI entry for each, and the VM's name map keeps the first. */
static int32_t vap_var(VMContext *ctx, const char *name)
{
    uint32_t i;

    for (i = 0; i < ctx->dataWin->vari.variableCount; i++)
    {
        const Variable *v = &ctx->dataWin->vari.variables[i];

        if (v->instanceType == INSTANCE_SELF && v->varID >= 0 &&
            v->name != NULL && strcmp(v->name, name) == 0)
            return v->varID;
    }
    return fp_var(ctx, name);
}

static int32_t s_vap_code = -1;
static int32_t s_vv_dn, s_vv_ht_a, s_vv_ht_b, s_vv_ht_c;
static int32_t s_vv_finishedreading, s_vv_ww, s_vv_mychar, s_vv_myread;
static int32_t s_vv_mydata, s_vv_i, s_vv_wd, s_vv_spec, s_vv_blk;
static int32_t s_vv_line, s_vv_myvapor;
static BuiltinFunc s_b_draw_part, s_b_create, s_b_event_user, s_b_destroy;

static GMLReal vap_get(VMContext *ctx, Instance *self, int16_t id,
                       const char *name)
{
    RValue v = VMBuiltins_getVariable(ctx, self, id, name, -1);
    GMLReal r = RValue_toReal(v);

    RValue_free(&v);
    return r;
}

static GMLReal vap_self(Instance *self, int32_t var)
{
    return RValue_toReal(Instance_getSelfVar(self, var));
}

static RValue vap_call(VMContext *ctx, BuiltinFunc fn, RValue *args,
                       int32_t count)
{
    RValue r = fn(ctx, args, count);
    int32_t i;

    for (i = 0; i < count; i++)
        RValue_free(&args[i]);
    return r;
}

static void vap_create(VMContext *ctx, GMLReal x, GMLReal y, RValue *out)
{
    RValue args[3];
    RValue r;

    args[0] = RValue_makeReal(x);
    args[1] = RValue_makeReal(y);
    args[2] = RValue_makeInt32(UT_VAP_PARTICLE);
    r = vap_call(ctx, s_b_create, args, 3);
    if (out != NULL)
        *out = r;
    else
        RValue_free(&r);
}

/* The dust of one frame's rows: a block per UT_VAP_TILE-cell-wide column
 * of them, sized to the cells it covers. A cell is one 2 px particle of
 * the game's own table. */
#define UT_VAP_TILE 8
#define UT_VAP_TILES 32 /* 256 cells, wider than any vapor table */

struct vap_tile
{
    int16_t x0, x1, y0, y1; /* cells and lines; empty while x1 < x0 */
};

static void vap_tile_add(struct vap_tile *t, int32_t cell, int32_t n,
                         int32_t line)
{
    int32_t end = cell + n - 1;

    while (cell <= end && cell / UT_VAP_TILE < UT_VAP_TILES)
    {
        struct vap_tile *b = &t[cell / UT_VAP_TILE];
        int32_t next = (cell / UT_VAP_TILE + 1) * UT_VAP_TILE;
        int32_t last = next - 1 < end ? next - 1 : end;

        if (b->x1 < b->x0)
        {
            b->x0 = cell;
            b->y0 = line;
        }
        else if (cell < b->x0)
            b->x0 = cell;
        if (last > b->x1)
            b->x1 = last;
        b->y1 = line;
        cell = next;
    }
}

/* Creates the tiles' blocks, as the game creates its own run blocks:
 * obj_whtpxlgrav scaled to cover them, then its user event 0. */
static void vap_tile_emit(VMContext *ctx, Instance *self, GMLReal x,
                          GMLReal y, struct vap_tile *t)
{
    int32_t i;

    for (i = 0; i < UT_VAP_TILES; i++)
    {
        RValue blk;
        Instance *b;

        if (t[i].x1 < t[i].x0)
            continue;
        vap_create(ctx, x + t[i].x0 * 2, y + t[i].y0 * 2, &blk);
        Instance_setSelfVar(self, s_vv_blk, blk);
        b = VM_findInstanceByTarget(ctx, RValue_toInt32(blk));
        if (b != NULL && b->active)
        {
            Instance *saved = ctx->currentInstance;
            Instance *saved_other = ctx->otherInstance;
            RValue arg = RValue_makeInt32(0);
            RValue r;

            VMBuiltins_setVariable(ctx, b, BUILTIN_VAR_IMAGE_XSCALE,
                                   "image_xscale",
                                   RValue_makeReal(t[i].x1 - t[i].x0 + 1),
                                   -1);
            VMBuiltins_setVariable(ctx, b, BUILTIN_VAR_IMAGE_YSCALE,
                                   "image_yscale",
                                   RValue_makeReal(t[i].y1 - t[i].y0 + 1),
                                   -1);
            ctx->otherInstance = saved;
            Instance_syncSpeed(b);
            ctx->currentInstance = b;
            r = vap_call(ctx, s_b_event_user, &arg, 1);
            RValue_free(&r);
            ctx->currentInstance = saved;
            ctx->otherInstance = saved_other;
        }
        t[i].x0 = 0;
        t[i].x1 = -1;
    }
}

/* The rows this frame reads, checked without side effects: ASCII, and
 * each row ends ('}' or '~') before the string does. */
static bool vap_rows_valid(const char *data, int32_t read)
{
    int32_t len = (int32_t) strlen(data);
    int32_t row, p = read;

    for (row = 0; row < 4; row++)
    {
        for (;;)
        {
            unsigned char c;

            if (p < 0 || p >= len)
                return false;
            c = (unsigned char) data[p++];
            if (c >= 0x80)
                return false;
            if (c == '~')
                return true;
            if (c == '}')
                break;
        }
    }
    return true;
}

static bool vap_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    Renderer *renderer;
    RValue data;
    const char *mydata;
    GMLReal x, y, line, wd, spec, myread;
    int32_t row;
    char mychar = '0';
    struct vap_tile tiles[UT_VAP_TILES];

    if (self == NULL || ctx->runner == NULL || ctx->runner->renderer == NULL)
        return false;
    renderer = ctx->runner->renderer;
    data = Instance_getSelfVar(self, s_vv_mydata);
    if (data.type != RVALUE_STRING || data.string == NULL)
        return false;
    if (!fp_is_number(Instance_getSelfVar(self, s_vv_line)) ||
        !fp_is_number(Instance_getSelfVar(self, s_vv_wd)) ||
        !fp_is_number(Instance_getSelfVar(self, s_vv_myread)) ||
        !fp_is_number(Instance_getSelfVar(self, s_vv_finishedreading)))
        return false;
    mydata = data.string;
    myread = vap_self(self, s_vv_myread);
    if (vap_self(self, s_vv_finishedreading) == 0.0 &&
        !vap_rows_valid(mydata, (int32_t) myread))
        return false;

    line = vap_self(self, s_vv_line);
    wd = vap_self(self, s_vv_wd);
    x = vap_get(ctx, self, BUILTIN_VAR_X, "x");
    y = vap_get(ctx, self, BUILTIN_VAR_Y, "y");

    Instance_setSelfVar(self, s_vv_dn, RValue_makeInt32(1));
    {
        GMLReal sh = vap_get(ctx, self, BUILTIN_VAR_SPRITE_HEIGHT,
                             "sprite_height");
        RValue args[12];

        Instance_setSelfVar(self, s_vv_ht_a, RValue_makeReal(sh - line * 2));
        Instance_setSelfVar(self, s_vv_ht_b, RValue_makeReal(y + line * 2));
        Instance_setSelfVar(self, s_vv_ht_c, RValue_makeReal(line * 2));
        args[0] = VMBuiltins_getVariable(ctx, self, BUILTIN_VAR_SPRITE_INDEX,
                                         "sprite_index", -1);
        args[1] = VMBuiltins_getVariable(ctx, self, BUILTIN_VAR_IMAGE_INDEX,
                                         "image_index", -1);
        args[2] = RValue_makeInt32(0);
        args[3] = RValue_makeReal(line * 2);
        args[4] = RValue_makeReal(wd);
        args[5] = RValue_makeReal(sh - line * 2);
        args[6] = RValue_makeReal(x);
        args[7] = RValue_makeReal(y + line * 2);
        args[8] = VMBuiltins_getVariable(ctx, self, BUILTIN_VAR_IMAGE_XSCALE,
                                         "image_xscale", -1);
        args[9] = VMBuiltins_getVariable(ctx, self, BUILTIN_VAR_IMAGE_YSCALE,
                                         "image_yscale", -1);
        args[10] = RValue_makeInt32(16777215);
        args[11] = RValue_makeInt32(1);
        {
            RValue r = vap_call(ctx, s_b_draw_part, args, 12);
            RValue_free(&r);
        }
    }

    *result = RValue_makeReal(0.0);
    if (vap_self(self, s_vv_finishedreading) != 0.0)
        return true;

    spec = vap_self(self, s_vv_spec);
    for (int32_t i = 0; i < UT_VAP_TILES; i++)
    {
        tiles[i].x0 = 0;
        tiles[i].x1 = -1;
    }
    for (row = 0; row < 4; row++)
    {
        GMLReal ww = 0.0;
        char buf[2];

        mychar = '0';
        while (mychar != '}' && mychar != '~')
        {
            int32_t c;

            mychar = mydata[(int32_t) myread];
            c = (unsigned char) mychar;
            renderer->drawColor = 0;
            if (c >= 84 && c <= 121)
            {
                int32_t i;

                for (i = 0; i < c - 85; i++)
                    ww += 2;
                Instance_setSelfVar(self, s_vv_i, RValue_makeReal(
                    c - 85 > 0 ? c - 85 : 0));
            }
            renderer->drawColor = 0xFFFFFF;
            if (c >= 39 && c <= 82)
            {
                if (spec == 0)
                {
                    vap_tile_add(tiles, (int32_t) ww / 2, c - 40,
                                 (int32_t) line);
                    ww += (GMLReal) (c - 40) * 2;
                }
                else
                {
                    int32_t i;

                    for (i = 0; i < c - 40; i++)
                    {
                        vap_create(ctx, x + ww, y + line * 2 + 2, NULL);
                        ww += 2;
                    }
                    Instance_setSelfVar(self, s_vv_i, RValue_makeReal(
                        c - 40 > 0 ? c - 40 : 0));
                }
            }
            myread += 1;
        }
        buf[0] = mychar;
        buf[1] = '\0';
        Instance_setSelfVar(self, s_vv_mychar,
                            RValue_makeOwnedString(safeStrdup(buf)));
        Instance_setSelfVar(self, s_vv_myread, RValue_makeReal(myread));
        Instance_setSelfVar(self, s_vv_ww, RValue_makeInt32(0));
        line += 1;
        Instance_setSelfVar(self, s_vv_line, RValue_makeReal(line));
        if (mychar == '~')
        {
            RValue r;

            vap_tile_emit(ctx, self, x, y, tiles);
            Instance_setSelfVar(self, s_vv_finishedreading,
                                RValue_makeInt32(1));
            r = vap_call(ctx, s_b_destroy, NULL, 0);
            RValue_free(&r);
            return true;
        }
        VMBuiltins_setVariable(ctx, self, BUILTIN_VAR_ALARM, "alarm",
            RValue_makeReal(1 + vap_self(self, s_vv_myvapor)), 0);
    }
    vap_tile_emit(ctx, self, x, y, tiles);
    return true;
}

#ifdef SIMULATOR
/* Bench-only: give a spawned vapor object the same table the death code
 * builds, using the fastpath's own variable slots. */
void ut_fastpath_dust_table(Runner *runner, Instance *self, int32_t rows,
                            int32_t cols, int32_t wd)
{
    size_t len = (size_t) rows * ((size_t) cols + 1) + 2;
    char *data = malloc(len);
    char *p = data;
    int32_t r, c;

    if (data == NULL || runner == NULL || runner->vmContext == NULL)
        return;
    for (r = 0; r < rows; r++)
    {
        for (c = 0; c < cols; c++)
            *p++ = (char) ('0' + (c % 10));
        *p++ = '}';
    }
    *p++ = '~';
    *p = '\0';
    if (s_vv_mydata >= 0)
        Instance_setSelfVar(self, s_vv_mydata, RValue_makeOwnedString(data));
    else
        free(data);
    if (s_vv_line >= 0) Instance_setSelfVar(self, s_vv_line, RValue_makeInt32(0));
    if (s_vv_myread >= 0) Instance_setSelfVar(self, s_vv_myread, RValue_makeInt32(0));
    if (s_vv_wd >= 0) Instance_setSelfVar(self, s_vv_wd, RValue_makeInt32(wd));
    if (s_vv_spec >= 0) Instance_setSelfVar(self, s_vv_spec, RValue_makeInt32(0));
    if (s_vv_myvapor >= 0) Instance_setSelfVar(self, s_vv_myvapor, RValue_makeInt32(2));
    if (s_vv_finishedreading >= 0)
        Instance_setSelfVar(self, s_vv_finishedreading, RValue_makeInt32(0));
    if (s_vv_dn >= 0) Instance_setSelfVar(self, s_vv_dn, RValue_makeInt32(0));
}
#endif

static void vap_init(VMContext *ctx)
{
    int32_t code = fp_find_code(ctx, UT_VAP_SCRIPT);

    s_vap_code = -1;
    if (code < 0 ||
        ctx->dataWin->code.entries[code].length != UT_VAP_SCRIPT_LENGTH ||
        ctx->dataWin->objt.count <= UT_VAP_PARTICLE ||
        ctx->dataWin->objt.objects[UT_VAP_PARTICLE].name == NULL ||
        strcmp(ctx->dataWin->objt.objects[UT_VAP_PARTICLE].name,
               "obj_whtpxlgrav") != 0)
        return;
    s_b_draw_part = VM_findBuiltin(ctx, "draw_sprite_part_ext");
    s_b_create = VM_findBuiltin(ctx, "instance_create");
    s_b_event_user = VM_findBuiltin(ctx, "event_user");
    s_b_destroy = VM_findBuiltin(ctx, "instance_destroy");
    if (!s_b_draw_part || !s_b_create || !s_b_event_user || !s_b_destroy)
        return;
    s_vv_dn = vap_var(ctx, "dn");
    s_vv_ht_a = vap_var(ctx, "ht_a");
    s_vv_ht_b = vap_var(ctx, "ht_b");
    s_vv_ht_c = vap_var(ctx, "ht_c");
    s_vv_finishedreading = vap_var(ctx, "finishedreading");
    s_vv_ww = vap_var(ctx, "ww");
    s_vv_mychar = vap_var(ctx, "mychar");
    s_vv_myread = vap_var(ctx, "myread");
    s_vv_mydata = vap_var(ctx, "mydata");
    s_vv_i = vap_var(ctx, "i");
    s_vv_wd = vap_var(ctx, "wd");
    s_vv_spec = vap_var(ctx, "spec");
    s_vv_blk = vap_var(ctx, "blk");
    s_vv_line = vap_var(ctx, "line");
    s_vv_myvapor = vap_var(ctx, "myvapor");
    s_vap_code = code;
    ut_log("UNDERTALE: fastpath %s (native)\n", UT_VAP_SCRIPT);
}

/* ---- obj_snowfloor Draw -------------------------------------------- */

/* room_tundra_snowpuzz's snow floor: 16 instances, each a 5x5 grid of dots.
 * For each dot in turn the event draws it as a circle, asks
 * collision_circle whether the player touches it (if so moveme becomes
 * floor(random(4)) + 2), and while moveme > 1 pushes it out of the moving
 * player's box, jiggles it by two random() calls and counts moveme down.
 * The native version does the same in the same order, with the VM's own
 * arithmetic: int32 with int32 stays int32, anything else is a float, and
 * numbers compare within GML_MATH_EPSILON. It leaves to the interpreter
 * only the push that would first set global.flag[64] in this room, and
 * values that are not numbers. collision_circle is not asked about a dot
 * no player is near, and draw_circle not called when the renderer says
 * none of the grid's circles can reach the screen. */
#define UT_SNOW_SCRIPT "gml_Object_obj_snowfloor_Draw_0"
#define UT_SNOW_SCRIPT_LENGTH 2204u
#define UT_SNOW_PLAYER 1576 /* obj_mainchara */
#define UT_SNOW_ROOM 57     /* room_tundra_snowpuzz */

static int32_t s_snow_code = -1;
static int32_t s_sv_xx, s_sv_yy, s_sv_dodraw, s_sv_snowx, s_sv_snowy;
static int32_t s_sv_moveme, s_sv_moving, s_sv_flag;
static BuiltinFunc s_b_collision_circle, s_b_draw_circle, s_b_draw_set_color;
static BuiltinFunc s_b_random, s_b_floor;

/* The players' boxes, grown by 4: collision_circle with radius 2 cannot
 * touch a player whose grown box misses the dot, compatibility rounding
 * moving its circle by at most a pixel. */
#define UT_SNOW_MAX_PLAYERS 4
static InstanceBBox s_snow_box[UT_SNOW_MAX_PLAYERS];
static int32_t s_snow_nbox;

static void snow_player_boxes(VMContext *ctx)
{
    Instance **list = ctx->runner->instancesByObject[UT_SNOW_PLAYER];
    int32_t i, n = (int32_t) arrlen(list);

    s_snow_nbox = 0;
    for (i = 0; i < n; i++)
    {
        InstanceBBox b = Collision_computeBBox(ctx->runner, list[i]);

        if (!b.valid)
            continue;
        if (s_snow_nbox == UT_SNOW_MAX_PLAYERS)
        {
            s_snow_nbox = -1;   /* too many: every dot is near */
            return;
        }
        b.left -= 4;
        b.top -= 4;
        b.right += 4;
        b.bottom += 4;
        s_snow_box[s_snow_nbox++] = b;
    }
}

/* Whether a player's grown box meets [x0, x1] x [y0, y1]. */
static bool snow_player_near(GMLReal x0, GMLReal y0, GMLReal x1, GMLReal y1)
{
    int32_t i;

    if (s_snow_nbox < 0)
        return true;
    for (i = 0; i < s_snow_nbox; i++)
        if (s_snow_box[i].left <= x1 && x0 <= s_snow_box[i].right &&
            s_snow_box[i].top <= y1 && y0 <= s_snow_box[i].bottom)
            return true;
    return false;
}

/* draw_circle(x, y, 2.8, 0) as the builtin would make it: the renderer's
 * fillFan with the same float centre, radius, segments, colour and alpha,
 * when its circle table is ready for those segments; else the builtin. */
static RValue snow_draw_circle(VMContext *ctx, RValue *args)
{
    Renderer *rd = ctx->runner->renderer;
    int32_t seg;
    float x, y;

    if (rd == NULL || rd->vtable->fillFan == NULL)
        return s_b_draw_circle(ctx, args, 4);
    seg = Renderer_normalizeCirclePrecision(rd->circlePrecision);
    if (seg < 4)
        seg = 4;
    if (rd->circleTrigSegments != seg)
        return s_b_draw_circle(ctx, args, 4);
    x = (float) RValue_toReal(args[0]);
    y = (float) RValue_toReal(args[1]);
    if (ctx->runner->applyOffsetForPrimitives)
    {
        x += 1.0f;
        y += 1.0f;
    }
    rd->vtable->fillFan(rd, x, y, (float) RValue_toReal(args[2]),
                        (float) RValue_toReal(args[2]), seg, rd->drawColor,
                        rd->drawAlpha);
    return RValue_makeUndefined();
}

/* A float's bits as an int32 in the float's order (-0 just below +0). */
static int32_t snow_order(GMLReal v)
{
    uint32_t b;

    memcpy(&b, &v, 4);
    return (int32_t) (b ^ ((uint32_t) ((int32_t) b >> 31) >> 1));
}

/* The VM's Add, Sub and Div of two numbers, and its Cmp as -1, 0 or 1. */
static RValue snow_add(RValue a, RValue b)
{
    if (a.type == RVALUE_INT32 && b.type == RVALUE_INT32)
        return RValue_makeInt32((int32_t) ((uint32_t) a.int32 +
                                           (uint32_t) b.int32));
    return RValue_makeReal(RValue_toReal(a) + RValue_toReal(b));
}

static RValue snow_sub(RValue a, RValue b)
{
    if (a.type == RVALUE_INT32 && b.type == RVALUE_INT32)
        return RValue_makeInt32((int32_t) ((uint32_t) a.int32 -
                                           (uint32_t) b.int32));
    return RValue_makeReal(RValue_toReal(a) - RValue_toReal(b));
}

static RValue snow_half(RValue a)
{
    return RValue_makeReal(RValue_toReal(a) / (GMLReal) 2.0);
}

/* A number that is a whole number below 2^23 in size, as an int32. */
static bool snow_whole(RValue a, int32_t *out)
{
    if (a.type == RVALUE_INT32)
        *out = a.int32;
    else if (!VM_realToInt32(a.real, out))
        return false;
    return *out > -(1 << 23) && *out < 1 << 23;
}

/* For whole numbers below 2^23 the float difference is exact, so it is
 * within the epsilon only when they are equal. */
static int snow_cmp(RValue a, RValue b)
{
    GMLReal d;
    int32_t p, q;

    if (a.type == RVALUE_INT32 && b.type == RVALUE_INT32)
        return a.int32 < b.int32 ? -1 : a.int32 > b.int32;
    if (snow_whole(a, &p) && snow_whole(b, &q))
        return p < q ? -1 : p > q;
    d = RValue_toReal(a) - RValue_toReal(b);
    if (GMLReal_fabs(d) <= GML_MATH_EPSILON)
        return 0;
    return d < 0 ? -1 : 1;
}

static RValue snow_call1(VMContext *ctx, BuiltinFunc f, RValue a)
{
    return f(ctx, &a, 1);
}

static bool snow_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    Instance *player;
    RValue dodraw, snowx, snowy, moveme, args[6], r, one = RValue_makeInt32(1);
    RValue box[4];
    GMLReal x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    int32_t kx, ky, kx0 = 0, ky0 = 0, kx1 = 0, ky1 = 0;
    bool is_near, push = false, draw;
    int32_t xx, yy, i;

    *result = RValue_makeUndefined();
    if (self == NULL)
        return false;
    dodraw = Instance_getSelfVar(self, s_sv_dodraw);
    snowx = Instance_getSelfVar(self, s_sv_snowx);
    snowy = Instance_getSelfVar(self, s_sv_snowy);
    moveme = Instance_getSelfVar(self, s_sv_moveme);
    if (dodraw.type != RVALUE_ARRAY || snowx.type != RVALUE_ARRAY ||
        snowy.type != RVALUE_ARRAY || moveme.type != RVALUE_ARRAY)
        return false;

    /* Only int32 and float dots, so the arithmetic above is the VM's. */
    for (yy = 0; yy < 5; yy++)
    {
        for (xx = 0; xx < 5; xx++)
        {
            RValue d, x, y, m;
            GMLReal px, py;

            i = xx * GML_LEGACY_ARRAY_STRIDE + yy;
            d = GMLArray_get(dodraw.array, i);
            x = GMLArray_get(snowx.array, i);
            y = GMLArray_get(snowy.array, i);
            m = GMLArray_get(moveme.array, i);
            if ((d.type != RVALUE_INT32 && d.type != RVALUE_REAL) ||
                (x.type != RVALUE_INT32 && x.type != RVALUE_REAL) ||
                (y.type != RVALUE_INT32 && y.type != RVALUE_REAL) ||
                (m.type != RVALUE_INT32 && m.type != RVALUE_REAL))
                return false;
            if (snow_cmp(m, one) > 0)
                push = true;
            px = RValue_toReal(x);
            py = RValue_toReal(y);
            kx = snow_order(px);
            ky = snow_order(py);
            if ((xx | yy) == 0 || kx < kx0) { kx0 = kx; x0 = px; }
            if ((xx | yy) == 0 || kx > kx1) { kx1 = kx; x1 = px; }
            if ((xx | yy) == 0 || ky < ky0) { ky0 = ky; y0 = py; }
            if ((xx | yy) == 0 || ky > ky1) { ky1 = ky; y1 = py; }
        }
    }
    snow_player_boxes(ctx);
    is_near = snow_player_near(x0, y0, x1, y1);

    /* A dot can be pushed only if one is moving already or the player can
     * touch one. Then the player's moving and box must be numbers, and the
     * first push in this room, which sets global.flag[64], is the
     * interpreter's. */
    player = VM_findInstanceByTarget(ctx, UT_SNOW_PLAYER);
    if (push || is_near)
    {
        RValue moving, flag;

        if (player == NULL)
            return false;
        moving = Instance_getSelfVar(player, s_sv_moving);
        if (moving.type != RVALUE_INT32 && moving.type != RVALUE_REAL)
            return false;
        push = snow_cmp(moving, one) == 0;
        if (push && ctx->runner->currentRoomIndex == UT_SNOW_ROOM)
        {
            flag = Instance_getSelfVar(ctx->globalScopeInstance, s_sv_flag);
            if (flag.type != RVALUE_ARRAY)
                return false;
            flag = GMLArray_get(flag.array, 64);
            if (flag.type != RVALUE_INT32 && flag.type != RVALUE_REAL)
                return false;
            if (snow_cmp(flag, RValue_makeInt32(0)) == 0)
                return false;
        }
        if (push)
        {
            box[0] = VMBuiltins_getVariable(ctx, player, BUILTIN_VAR_BBOX_LEFT,
                                            "bbox_left", -1);
            box[1] = VMBuiltins_getVariable(ctx, player, BUILTIN_VAR_BBOX_RIGHT,
                                            "bbox_right", -1);
            box[2] = VMBuiltins_getVariable(ctx, player, BUILTIN_VAR_BBOX_TOP,
                                            "bbox_top", -1);
            box[3] = VMBuiltins_getVariable(ctx, player,
                                            BUILTIN_VAR_BBOX_BOTTOM,
                                            "bbox_bottom", -1);
        }
    }

    /* draw_circle(x, y, 2.8) may add a pixel to x and y. */
    draw = ctx->runner->renderer == NULL ||
           ctx->runner->renderer->vtable->circlesOffClip == NULL ||
           !ctx->runner->renderer->vtable->circlesOffClip(
               ctx->runner->renderer, x0, y0, x1, y1, 2.8f + 1.0f);

    r = snow_call1(ctx, s_b_draw_set_color, RValue_makeInt32(16777215));
    RValue_free(&r);
    for (yy = 0; yy < 5; yy++)
    {
        for (xx = 0; xx < 5; xx++)
        {
            RValue x, y, m;

            i = xx * GML_LEGACY_ARRAY_STRIDE + yy;
            if (draw && snow_cmp(GMLArray_get(dodraw.array, i), one) == 0)
            {
                args[0] = GMLArray_get(snowx.array, i);
                args[1] = GMLArray_get(snowy.array, i);
                args[2] = RValue_makeReal(2.8);
                args[3] = RValue_makeInt32(0);
                r = snow_draw_circle(ctx, args);
                RValue_free(&r);
            }
            x = GMLArray_get(snowx.array, i);
            y = GMLArray_get(snowy.array, i);
            if (is_near && snow_player_near(RValue_toReal(x), RValue_toReal(y),
                                         RValue_toReal(x), RValue_toReal(y)))
            {
                args[0] = x;
                args[1] = y;
                args[2] = RValue_makeInt32(2);
                args[3] = RValue_makeInt32(UT_SNOW_PLAYER);
                args[4] = RValue_makeInt32(0);
                args[5] = RValue_makeInt32(1);
                r = s_b_collision_circle(ctx, args, 6);
                if (snow_cmp(r, RValue_makeInt32(-4)) != 0)
                {
                    RValue f, g = snow_call1(ctx, s_b_random,
                                             RValue_makeInt32(4));

                    f = snow_call1(ctx, s_b_floor, g);
                    GMLArray_set(moveme.array, i,
                                 snow_add(f, RValue_makeInt32(2)));
                }
                RValue_free(&r);
            }
            m = GMLArray_get(moveme.array, i);
            if (snow_cmp(m, one) <= 0)
                continue;
            if (push)
            {
                x = GMLArray_get(snowx.array, i);
                if (snow_cmp(box[0], x) > 0)
                    x = snow_sub(x, m);
                if (snow_cmp(box[1], x) < 0)
                    x = snow_add(x, m);
                y = GMLArray_get(snowy.array, i);
                if (snow_cmp(box[2], y) > 0)
                    y = snow_sub(y, m);
                if (snow_cmp(box[3], y) < 0)
                    y = snow_add(y, m);
                r = snow_call1(ctx, s_b_random, m);
                x = snow_add(x, RValue_makeReal(RValue_toReal(
                                 snow_sub(r, snow_half(m))) / (GMLReal) 2.0));
                r = snow_call1(ctx, s_b_random, m);
                y = snow_add(y, RValue_makeReal(RValue_toReal(
                                 snow_sub(r, snow_half(m))) / (GMLReal) 2.0));
                GMLArray_set(snowx.array, i, x);
                GMLArray_set(snowy.array, i, y);
            }
            GMLArray_set(moveme.array, i, snow_sub(m, one));
        }
    }
    Instance_setSelfVar(self, s_sv_xx, RValue_makeInt32(0));
    Instance_setSelfVar(self, s_sv_yy, RValue_makeInt32(5));
    return true;
}

static void snow_init(VMContext *ctx)
{
    int32_t code = fp_find_code(ctx, UT_SNOW_SCRIPT);

    s_snow_code = -1;
    if (code < 0 ||
        ctx->dataWin->code.entries[code].length != UT_SNOW_SCRIPT_LENGTH ||
        ctx->dataWin->objt.count <= UT_SNOW_PLAYER ||
        ctx->dataWin->objt.objects[UT_SNOW_PLAYER].name == NULL ||
        strcmp(ctx->dataWin->objt.objects[UT_SNOW_PLAYER].name,
               "obj_mainchara") != 0)
        return;
    s_b_collision_circle = VM_findBuiltin(ctx, "collision_circle");
    s_b_draw_circle = VM_findBuiltin(ctx, "draw_circle");
    s_b_draw_set_color = VM_findBuiltin(ctx, "draw_set_color");
    s_b_random = VM_findBuiltin(ctx, "random");
    s_b_floor = VM_findBuiltin(ctx, "floor");
    if (!s_b_collision_circle || !s_b_draw_circle || !s_b_draw_set_color ||
        !s_b_random || !s_b_floor)
        return;
    s_sv_xx = vap_var(ctx, "xx");
    s_sv_yy = vap_var(ctx, "yy");
    s_sv_dodraw = vap_var(ctx, "dodraw");
    s_sv_snowx = vap_var(ctx, "snowx");
    s_sv_snowy = vap_var(ctx, "snowy");
    s_sv_moveme = vap_var(ctx, "moveme");
    s_sv_moving = vap_var(ctx, "moving");
    s_sv_flag = vap_var(ctx, "flag");
    s_snow_code = code;
    ut_log("UNDERTALE: fastpath %s (native)\n", UT_SNOW_SCRIPT);
}

/* ---- projectile Steps ------------------------------------------------ */

/* Every projectile a battle spawns runs a Step of its own, so the
 * interpreter's per-call cost is paid once per bullet per frame. These two
 * are the firestorm's: obj_genericfire's Step is a rectangle test against
 * the heart and a speed decrement, and its parent's Step is one comparison
 * that destroys the bullet when the enemy turn ends. Both are reimplemented
 * with the same builtin calls in the same order. */

#define UT_BUL_SCRIPT "gml_Object_obj_asgorebulparent_Step_2"
#define UT_BUL_SCRIPT_LENGTH 32u
/* Every bullet that inherits from blt_parent runs the same end-of-turn
 * Step, so the same native code covers it. */
#define UT_BLT_SCRIPT "gml_Object_blt_parent_Step_2"
#define UT_BLT_SCRIPT_LENGTH 32u
#define UT_FIRE_SCRIPT "gml_Object_obj_genericfire_Step_0"
#define UT_FIRE_SCRIPT_LENGTH 120u
#define UT_FIRE_TARGET 744 /* the heart, as the script's collision_rectangle names it */

static int32_t s_bul_code = -1;
static int32_t s_blt_code = -1;
static int32_t s_fire_code = -1;
static int32_t s_bul_turntimer = -1;
static int32_t s_fire_speed = -1;
static int32_t s_fire_negaspeed = -1;
static BuiltinFunc s_pj_collision_rect;
static BuiltinFunc s_pj_event_user;
static BuiltinFunc s_pj_destroy;

/* gml_Object_obj_asgorebulparent_Step_2:
 *     if (global.turntimer < 0) instance_destroy(); */
static bool bul_native(VMContext *ctx, RValue *result)
{
    Instance *global = ctx->globalScopeInstance;

    *result = RValue_makeUndefined();
    if (global == NULL || ctx->currentInstance == NULL ||
        ctx->runner == NULL || s_pj_destroy == NULL)
        return false;
    if (realNegative(RValue_toReal(Instance_getSelfVar(global, s_bul_turntimer))))
    {
        RValue r = s_pj_destroy(ctx, NULL, 0);
        RValue_free(&r);
    }
    return true;
}

/* The farthest the collision box reaches from the instance position, along
 * each axis, summed: the box is offset from the origin, so its nearest and
 * farthest corners are not half its size. A corner is at (ax, ay) with
 * sqrt(ax^2 + ay^2) <= ax + ay, so a circle of this radius holds the whole
 * rotated box and two instances farther apart than the sum cannot collide.
 * Cached per sprite and scale; a firestorm draws one kind of bullet hundreds
 * of times a frame. */
static uint32_t fp_bits(float v)
{
    union
    {
        float f;
        uint32_t u;
    } b = { v };

    return b.u;
}

static float fp_abs(float v)
{
    union
    {
        float f;
        uint32_t u;
    } b = { v };

    b.u &= 0x7FFFFFFFu;
    return b.f;
}

static bool fp_radius(VMContext *ctx, Instance *inst, GMLReal *out)
{
    static struct {
        const Sprite *spr;
        GMLReal sx, sy, r;
    } cache[8];
    static int next;
    Sprite *spr = Collision_getSprite(ctx->dataWin, inst);
    GMLReal marginL, marginR, marginT, marginB;
    GMLReal ox, oy, l, rgt, t, b, ax, ay, r;

    if (spr == NULL)
        return false;
    /* Keyed on the scales' bits, not float equality: no software compare,
     * and a scale that equals a key without matching its bits (a signed
     * zero) gives the same radius either way. */
    for (int32_t i = 0; i < 8; i++)
    {
        if (cache[i].spr == spr &&
            fp_bits(cache[i].sx) == fp_bits(inst->imageXscale) &&
            fp_bits(cache[i].sy) == fp_bits(inst->imageYscale))
        {
            *out = cache[i].r;
            return true;
        }
    }
    /* The same box Collision_computeBBox builds, before rotation. */
    marginL = (spr->bboxMode == 1) ? 0.0f : (GMLReal) spr->marginLeft;
    marginR = (spr->bboxMode == 1) ? (GMLReal) spr->width
                                   : (GMLReal) (spr->marginRight + 1);
    marginT = (spr->bboxMode == 1) ? 0.0f : (GMLReal) spr->marginTop;
    marginB = (spr->bboxMode == 1) ? (GMLReal) spr->height
                                   : (GMLReal) (spr->marginBottom + 1);
    ox = (GMLReal) spr->originX;
    oy = (GMLReal) spr->originY;
    l = (marginL - ox) * inst->imageXscale;
    rgt = (marginR - ox) * inst->imageXscale;
    t = (marginT - oy) * inst->imageYscale;
    b = (marginB - oy) * inst->imageYscale;
    if (l < 0.0f) l = -l;
    if (rgt < 0.0f) rgt = -rgt;
    if (t < 0.0f) t = -t;
    if (b < 0.0f) b = -b;
    ax = l > rgt ? l : rgt;
    ay = t > b ? t : b;
    r = ax + ay;
    {
        int32_t slot = next++ & 7;

        cache[slot].spr = spr;
        cache[slot].sx = inst->imageXscale;
        cache[slot].sy = inst->imageYscale;
        cache[slot].r = r;
    }
    *out = r;
    return true;
}

/* Whether a collision with the heart is possible at all. Most of a firestorm's
 * bullets orbit far from it, and the exact test costs a rotated bbox and a
 * collision query; this costs two distances. */
static bool fire_may_hit(VMContext *ctx, Instance *self)
{
    Instance **bucket = ctx->runner->instancesByObject[UT_FIRE_TARGET];
    int32_t n = (int32_t) arrlen(bucket);
    GMLReal rSelf;

    if (n <= 0)
        return false;
    if (!fp_radius(ctx, self, &rSelf))
        return true;
    for (int32_t i = 0; i < n; i++)
    {
        Instance *h = bucket[i];
        GMLReal rHeart, dx, dy, reach;

        if (h == NULL || !h->active || h == self)
            continue;
        if (!fp_radius(ctx, h, &rHeart))
            return true;
        /* The sign bit cleared: the same comparisons below as negating a
         * negative difference. */
        dx = fp_abs(self->x - h->x);
        dy = fp_abs(self->y - h->y);
        reach = rSelf + rHeart;
        if (realLessOrEqual(dx, reach) && realLessOrEqual(dy, reach))
            return true;
    }
    return false;
}

/* gml_Object_obj_genericfire_Step_0:
 *     if (collision_rectangle(bbox_left, bbox_top, bbox_right, bbox_bottom,
 *                             744, 0, 1))
 *         event_user(0);
 *     speed = speed - negaspeed; */
static bool fire_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    RValue args[7];
    RValue hit;
    bool struck;
    GMLReal speed, negaspeed;
    InstanceBBox bbox;

    *result = RValue_makeUndefined();
    if (self == NULL || ctx->runner == NULL || s_pj_collision_rect == NULL ||
        s_pj_event_user == NULL)
        return false;

    if (fire_may_hit(ctx, self))
    {
        /* The four bbox_* reads each recompute the box, and for a rotated
         * fireball that is four corners through sin and cos. One box serves
         * all four edges; the compatibility-mode and invalid-sprite results
         * are the ones the getters return. */
        bbox = Collision_computeBBox(ctx->runner, self);
        if (bbox.valid)
        {
            args[0] = RValue_makeReal(bbox.left);
            args[1] = RValue_makeReal(bbox.top);
            args[2] = RValue_makeReal(ctx->runner->collisionCompatibilityMode
                                          ? bbox.right - 1
                                          : bbox.right);
            args[3] = RValue_makeReal(ctx->runner->collisionCompatibilityMode
                                          ? bbox.bottom - 1
                                          : bbox.bottom);
        }
        else
        {
            args[0] = RValue_makeReal(self->x);
            args[1] = RValue_makeReal(self->y);
            args[2] = RValue_makeReal(self->x);
            args[3] = RValue_makeReal(self->y);
        }
        args[4] = RValue_makeInt32(UT_FIRE_TARGET);
        args[5] = RValue_makeInt32(0);
        args[6] = RValue_makeInt32(1);
        hit = vap_call(ctx, s_pj_collision_rect, args, 7);
        /* Conv.v.b, which is what the compiled script does with the result. */
        struck = RValue_toBool(hit);
        RValue_free(&hit);
        if (struck)
        {
            RValue ev;

            args[0] = RValue_makeInt32(0);
            ev = vap_call(ctx, s_pj_event_user, args, 1);
            RValue_free(&ev);
        }
    }

    /* speed is an instance builtin, not a self var: it has to be read and
     * written through the builtin table or the motion the engine steps never
     * sees the new value. A zero decrement leaves the value alone, so the
     * read, the trig in the setter and the write are all skipped. */
    negaspeed = vap_self(self, s_fire_negaspeed);
    if (realNonzero(negaspeed))
    {
        RValue cur = VMBuiltins_getVariable(ctx, self,
                                            (int16_t) s_fire_speed, "speed", -1);

        speed = RValue_toReal(cur) - negaspeed;
        RValue_free(&cur);
        VMBuiltins_setVariable(ctx, self, (int16_t) s_fire_speed, "speed",
                               RValue_makeReal(speed), -1);
    }
    return true;
}

/* gml_Object_obj_sinefire_asghelix_Step_0, Asgore's spiralling fire,
 * hundreds at once:
 *     s += 1; x += sin(s / sv) * sf;
 *     if (y > room_height + 100) instance_destroy();
 *     if (collision_rectangle(bbox_left, bbox_top, bbox_right, bbox_bottom,
 *                             744, 0, 1)) event_user(0);
 * The collision is asked only of a fireball that can reach the heart, as
 * the firestorm's are. */
#define UT_HELIX_SCRIPT "gml_Object_obj_sinefire_asghelix_Step_0"
#define UT_HELIX_LENGTH 220u

/* x and y's builtin ids, from wf_init below. */
static int16_t s_wf_x, s_wf_y, s_wf_xscale, s_wf_yscale;
static int fp_cmp(GMLReal a, GMLReal b);

static int32_t s_helix_code = -1, s_helix_s, s_helix_sv, s_helix_sf;
static int16_t s_helix_rh;

static bool helix_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    RValue sv, sf, sn, args[7], r;
    GMLReal x;

    *result = RValue_makeUndefined();
    if (self == NULL || ctx->runner == NULL)
        return false;
    sn = Instance_getSelfVar(self, s_helix_s);
    sv = Instance_getSelfVar(self, s_helix_sv);
    sf = Instance_getSelfVar(self, s_helix_sf);
    if (!fp_is_number(sn) || !fp_is_number(sv) || !fp_is_number(sf))
        return false;
    sn = snow_add(sn, RValue_makeInt32(1));
    Instance_setSelfVar(self, s_helix_s, sn);
    x = vap_get(ctx, self, s_wf_x, "x");
    x = x + GMLReal_sin(RValue_toReal(sn) / RValue_toReal(sv)) *
            RValue_toReal(sf);
    VMBuiltins_setVariable(ctx, self, s_wf_x, "x", RValue_makeReal(x), -1);
    if (fp_cmp(vap_get(ctx, self, s_wf_y, "y"),
               vap_get(ctx, self, s_helix_rh, "room_height") +
                   (GMLReal) 100) > 0)
    {
        r = s_pj_destroy(ctx, NULL, 0);
        RValue_free(&r);
    }
    if (fire_may_hit(ctx, self))
    {
        InstanceBBox bbox = Collision_computeBBox(ctx->runner, self);

        if (bbox.valid)
        {
            args[0] = RValue_makeReal(bbox.left);
            args[1] = RValue_makeReal(bbox.top);
            args[2] = RValue_makeReal(ctx->runner->collisionCompatibilityMode
                                          ? bbox.right - 1 : bbox.right);
            args[3] = RValue_makeReal(ctx->runner->collisionCompatibilityMode
                                          ? bbox.bottom - 1 : bbox.bottom);
        }
        else
        {
            args[0] = RValue_makeReal(self->x);
            args[1] = RValue_makeReal(self->y);
            args[2] = RValue_makeReal(self->x);
            args[3] = RValue_makeReal(self->y);
        }
        args[4] = RValue_makeInt32(UT_FIRE_TARGET);
        args[5] = RValue_makeInt32(0);
        args[6] = RValue_makeInt32(1);
        r = vap_call(ctx, s_pj_collision_rect, args, 7);
        if (RValue_toBool(r))
        {
            RValue ev;

            args[0] = RValue_makeInt32(0);
            ev = vap_call(ctx, s_pj_event_user, args, 1);
            RValue_free(&ev);
        }
        RValue_free(&r);
    }
    return true;
}

/* gml_Object_obj_orangeparticle_Step_0, the embers around Asgore:
 *     if (goalsize > size + 0.1) size += 0.03;
 *     if (goalsize < size - 0.1) size -= 0.03;
 *     image_xscale = size; image_yscale = size;
 *     image_alpha -= 0.01; if (image_alpha < 0.01) instance_destroy();
 *     siner += 1; x += sin(siner / gg) * rr; y += cos(siner / gg) * vv; */
#define UT_EMBER_SCRIPT "gml_Object_obj_orangeparticle_Step_0"
#define UT_EMBER_LENGTH 392u

static int32_t s_ember_code = -1, s_ember_goal, s_ember_size, s_ember_siner;
static int32_t s_ember_gg, s_ember_rr, s_ember_vv;
static int16_t s_ember_alpha;

static bool ember_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    RValue goal, size, siner, gg, rr, vv, r;
    GMLReal a, x, y, t;
    float st, ct;

    *result = RValue_makeUndefined();
    if (self == NULL)
        return false;
    goal = Instance_getSelfVar(self, s_ember_goal);
    size = Instance_getSelfVar(self, s_ember_size);
    siner = Instance_getSelfVar(self, s_ember_siner);
    gg = Instance_getSelfVar(self, s_ember_gg);
    rr = Instance_getSelfVar(self, s_ember_rr);
    vv = Instance_getSelfVar(self, s_ember_vv);
    if (!fp_is_number(goal) || !fp_is_number(size) || !fp_is_number(siner) ||
        !fp_is_number(gg) || !fp_is_number(rr) || !fp_is_number(vv))
        return false;
    if (fp_cmp(RValue_toReal(goal),
               RValue_toReal(size) + (GMLReal) 0.1) > 0)
    {
        size = RValue_makeReal(RValue_toReal(size) + (GMLReal) 0.03);
        Instance_setSelfVar(self, s_ember_size, size);
    }
    if (fp_cmp(RValue_toReal(goal),
               RValue_toReal(size) - (GMLReal) 0.1) < 0)
    {
        size = RValue_makeReal(RValue_toReal(size) - (GMLReal) 0.03);
        Instance_setSelfVar(self, s_ember_size, size);
    }
    VMBuiltins_setVariable(ctx, self, s_wf_xscale, "image_xscale", size, -1);
    VMBuiltins_setVariable(ctx, self, s_wf_yscale, "image_yscale", size, -1);
    a = vap_get(ctx, self, s_ember_alpha, "image_alpha") - (GMLReal) 0.01;
    VMBuiltins_setVariable(ctx, self, s_ember_alpha, "image_alpha",
                           RValue_makeReal(a), -1);
    if (fp_cmp(vap_get(ctx, self, s_ember_alpha, "image_alpha"),
               (GMLReal) 0.01) < 0)
    {
        r = s_pj_destroy(ctx, NULL, 0);
        RValue_free(&r);
    }
    siner = snow_add(siner, RValue_makeInt32(1));
    Instance_setSelfVar(self, s_ember_siner, siner);
    t = RValue_toReal(siner) / RValue_toReal(gg);
    ut_sincosf(t, &st, &ct);
    x = vap_get(ctx, self, s_wf_x, "x") + st * RValue_toReal(rr);
    VMBuiltins_setVariable(ctx, self, s_wf_x, "x", RValue_makeReal(x), -1);
    y = vap_get(ctx, self, s_wf_y, "y") + ct * RValue_toReal(vv);
    VMBuiltins_setVariable(ctx, self, s_wf_y, "y", RValue_makeReal(y), -1);
    return true;
}

static void helix_init(VMContext *ctx)
{
    int32_t ecode = fp_find_code(ctx, UT_EMBER_SCRIPT);

    s_ember_code = -1;
    s_ember_goal = vap_var(ctx, "goalsize");
    s_ember_size = vap_var(ctx, "size");
    s_ember_siner = vap_var(ctx, "siner");
    s_ember_gg = vap_var(ctx, "gg");
    s_ember_rr = vap_var(ctx, "rr");
    s_ember_vv = vap_var(ctx, "vv");
    s_ember_alpha = (int16_t) VMBuiltins_resolveBuiltinVarId("image_alpha");
    if (ecode >= 0 && ctx->dataWin->code.entries[ecode].length == UT_EMBER_LENGTH &&
        s_pj_destroy != NULL && s_ember_alpha != BUILTIN_VAR_UNKNOWN &&
        s_wf_xscale != BUILTIN_VAR_UNKNOWN)
    {
        s_ember_code = ecode;
        ut_log("UNDERTALE: fastpath Asgore's embers (native)\n");
    }

    int32_t code = fp_find_code(ctx, UT_HELIX_SCRIPT);

    s_helix_code = -1;
    s_helix_s = vap_var(ctx, "s");
    s_helix_sv = vap_var(ctx, "sv");
    s_helix_sf = vap_var(ctx, "sf");
    s_helix_rh = (int16_t) VMBuiltins_resolveBuiltinVarId("room_height");
    if (code < 0 || ctx->dataWin->code.entries[code].length != UT_HELIX_LENGTH ||
        s_fire_code < 0 || s_pj_destroy == NULL ||
        s_helix_rh == BUILTIN_VAR_UNKNOWN || s_wf_x == BUILTIN_VAR_UNKNOWN)
        return;
    s_helix_code = code;
    ut_log("UNDERTALE: fastpath Asgore's helix fire (native)\n");
}

static void proj_init(VMContext *ctx)
{
    int32_t bul = fp_find_code(ctx, UT_BUL_SCRIPT);
    int32_t blt = fp_find_code(ctx, UT_BLT_SCRIPT);
    int32_t fire = fp_find_code(ctx, UT_FIRE_SCRIPT);

    s_bul_code = -1;
    s_blt_code = -1;
    s_fire_code = -1;
    if ((bul >= 0 &&
         ctx->dataWin->code.entries[bul].length == UT_BUL_SCRIPT_LENGTH &&
         ctx->dataWin->code.entries[bul].argumentsCount == 0) ||
        (blt >= 0 &&
         ctx->dataWin->code.entries[blt].length == UT_BLT_SCRIPT_LENGTH &&
         ctx->dataWin->code.entries[blt].argumentsCount == 0))
    {
        s_pj_destroy = VM_findBuiltin(ctx, "instance_destroy");
        s_bul_turntimer = fp_var(ctx, "turntimer");
        if (s_pj_destroy != NULL)
        {
            s_bul_code = bul;
            s_blt_code = blt;
        }
    }
    if (fire >= 0 &&
        ctx->dataWin->code.entries[fire].length == UT_FIRE_SCRIPT_LENGTH &&
        ctx->dataWin->code.entries[fire].argumentsCount == 0)
    {
        s_pj_collision_rect = VM_findBuiltin(ctx, "collision_rectangle");
        s_pj_event_user = VM_findBuiltin(ctx, "event_user");
        s_fire_speed = VMBuiltins_resolveBuiltinVarId("speed");
        s_fire_negaspeed = vap_var(ctx, "negaspeed");
        if (s_pj_collision_rect != NULL && s_pj_event_user != NULL &&
            s_fire_speed != BUILTIN_VAR_UNKNOWN)
            s_fire_code = fire;
    }
    if (s_bul_code >= 0 || s_blt_code >= 0 || s_fire_code >= 0)
        ut_log("UNDERTALE: fastpath projectile steps (native)\n");
}

/* ---- obj_waterdivot_test Step ---------------------------------------- */

/* The ripples on Snowdin's and Waterfall's water, dozens to a room:
 *     x += sin(siner / 6) * sinerfactor; siner += 1;
 *     if (x > room_width) { x = -10; if (room == 68) x = 2300; }
 * and in room 82 (room_water1) a turn upward at three points and a reset at
 * the top, with the same reads, float arithmetic and epsilon compares as
 * the compiled script. */
#define UT_DIV_SCRIPT "gml_Object_obj_waterdivot_test_Step_0"
#define UT_DIV_SCRIPT_LENGTH 600u
#define UT_DIV_STEER_ROOM 82
#define UT_DIV_WRAP_ROOM 68

static int32_t s_div_code = -1;
static int32_t s_div_siner, s_div_sinerfactor;
static int32_t s_div_moved;
static int16_t s_div_x, s_div_room, s_div_room_width;
static int16_t s_div_y, s_div_hspeed, s_div_vspeed, s_div_ystart;

/* The interpreter's numeric Cmp: equal within GML_MATH_EPSILON. */
static int fp_cmp(GMLReal a, GMLReal b)
{
    GMLReal diff = a - b;

    if (GMLReal_fabs(diff) <= GML_MATH_EPSILON)
        return 0;
    return diff < 0 ? -1 : 1;
}

static bool div_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    RValue siner, factor;
    GMLReal room, x;

    *result = RValue_makeUndefined();
    if (self == NULL)
        return false;
    room = vap_get(ctx, self, s_div_room, "room");
    siner = Instance_getSelfVar(self, s_div_siner);
    factor = Instance_getSelfVar(self, s_div_sinerfactor);
    if (!fp_is_number(siner) || !fp_is_number(factor))
        return false;

    x = vap_get(ctx, self, s_div_x, "x") +
        GMLReal_sin(RValue_toReal(siner) / (GMLReal) 6) * RValue_toReal(factor);
    VMBuiltins_setVariable(ctx, self, s_div_x, "x", RValue_makeReal(x), -1);
    Instance_setSelfVar(self, s_div_siner,
                        RValue_makeReal(RValue_toReal(siner) + (GMLReal) 1));
    if (fp_cmp(vap_get(ctx, self, s_div_x, "x"),
               vap_get(ctx, self, s_div_room_width, "room_width")) > 0)
    {
        VMBuiltins_setVariable(ctx, self, s_div_x, "x", RValue_makeInt32(-10),
                               -1);
        if (fp_cmp(room, (GMLReal) UT_DIV_WRAP_ROOM) == 0)
            VMBuiltins_setVariable(ctx, self, s_div_x, "x",
                                   RValue_makeInt32(2300), -1);
    }
    if (fp_cmp(room, (GMLReal) UT_DIV_STEER_ROOM) == 0)
    {
        static const int16_t turn_y[3] = { 50, 70, 90 };
        static const int16_t turn_x[3] = { 460, 480, 500 };

        for (int i = 0; i < 3; i++)
        {
            if (fp_cmp(vap_get(ctx, self, s_div_y, "y"), turn_y[i]) <= 0 &&
                fp_cmp(vap_get(ctx, self, s_div_x, "x"), turn_x[i]) >= 0 &&
                fp_cmp(RValue_toReal(Instance_getSelfVar(self, s_div_moved)),
                       0) == 0)
            {
                VMBuiltins_setVariable(
                    ctx, self, s_div_vspeed, "vspeed",
                    RValue_makeReal(-vap_get(ctx, self, s_div_hspeed, "hspeed")),
                    -1);
                VMBuiltins_setVariable(ctx, self, s_div_hspeed, "hspeed",
                                       RValue_makeInt32(0), -1);
                Instance_setSelfVar(self, s_div_moved, RValue_makeInt32(1));
            }
        }
        if (fp_cmp(vap_get(ctx, self, s_div_y, "y"), -15) <= 0)
        {
            Instance_setSelfVar(self, s_div_moved, RValue_makeInt32(0));
            VMBuiltins_setVariable(ctx, self, s_div_x, "x",
                                   RValue_makeInt32(-10), -1);
            VMBuiltins_setVariable(ctx, self, s_div_hspeed, "hspeed",
                                   RValue_makeReal((GMLReal) 1.5), -1);
            VMBuiltins_setVariable(
                ctx, self, s_div_y, "y",
                RValue_makeReal(vap_get(ctx, self, s_div_ystart, "ystart")), -1);
            VMBuiltins_setVariable(ctx, self, s_div_vspeed, "vspeed",
                                   RValue_makeInt32(0), -1);
        }
    }
    return true;
}

static void div_init(VMContext *ctx)
{
    int32_t code = fp_find_code(ctx, UT_DIV_SCRIPT);

    s_div_code = -1;
    if (code < 0 ||
        ctx->dataWin->code.entries[code].length != UT_DIV_SCRIPT_LENGTH ||
        ctx->dataWin->code.entries[code].argumentsCount != 0)
        return;
    s_div_siner = vap_var(ctx, "siner");
    s_div_sinerfactor = vap_var(ctx, "sinerfactor");
    s_div_x = (int16_t) VMBuiltins_resolveBuiltinVarId("x");
    s_div_room = (int16_t) VMBuiltins_resolveBuiltinVarId("room");
    s_div_room_width = (int16_t) VMBuiltins_resolveBuiltinVarId("room_width");
    s_div_moved = vap_var(ctx, "moved");
    s_div_y = (int16_t) VMBuiltins_resolveBuiltinVarId("y");
    s_div_hspeed = (int16_t) VMBuiltins_resolveBuiltinVarId("hspeed");
    s_div_vspeed = (int16_t) VMBuiltins_resolveBuiltinVarId("vspeed");
    s_div_ystart = (int16_t) VMBuiltins_resolveBuiltinVarId("ystart");
    if (s_div_x == BUILTIN_VAR_UNKNOWN || s_div_room == BUILTIN_VAR_UNKNOWN ||
        s_div_room_width == BUILTIN_VAR_UNKNOWN ||
        s_div_y == BUILTIN_VAR_UNKNOWN || s_div_hspeed == BUILTIN_VAR_UNKNOWN ||
        s_div_vspeed == BUILTIN_VAR_UNKNOWN ||
        s_div_ystart == BUILTIN_VAR_UNKNOWN)
        return;
    s_div_code = code;
    ut_log("UNDERTALE: fastpath water divot step (native)\n");
}

/* ---- Waterfall's waterfalls, Draw ------------------------------------ */

/* obj_waterfall_waterfall and obj_brightwaterfall draw a grid of 20x20
 * pieces, image_xscale by image_yscale: corners, edges and middle, each
 * a draw_sprite at subimage siner / 5. The two scripts are the same code
 * with different sprites. obj_foreground_waterfall draws twenty faded
 * strips over the room and follows the view. All three make the same
 * builtin calls with the same arguments, float arithmetic and self-variable
 * writes (i, j, anim, myview) as the compiled scripts; the interpreter's
 * share of a call was most of its cost. */
#define UT_WF_LENGTH 1532u
#define UT_FG_SCRIPT "gml_Object_obj_foreground_waterfall_Draw_0"
#define UT_FG_LENGTH 520u

enum { WF_ONE, WF_TOP, WF_TOP_MID, WF_TOP_END, WF_COL, WF_LEFT, WF_LEFT_END,
       WF_RIGHT, WF_MID, WF_END_RIGHT, WF_END_MID, WF_SLOTS };

static const struct
{
    const char *name;
    int16_t sprite[WF_SLOTS];
} s_wf_kinds[2] = {
    { "gml_Object_obj_waterfall_waterfall_Draw_0",
      { 1034, 1033, 1032, 1035, 1030, 1029, 1026, 1031, 1030, 1028, 1027 } },
    { "gml_Object_obj_brightwaterfall_Draw_0",
      { 1034, 1038, 1036, 1037, 1041, 1039, 1044, 1040, 1041, 1043, 1042 } },
};

static int32_t s_wf_code[2] = { -1, -1 };
static int32_t s_fg_code = -1;
static int32_t s_wf_siner, s_wf_i, s_wf_j, s_fg_anim, s_fg_myview;
static int16_t s_wf_x, s_wf_y, s_wf_xscale, s_wf_yscale, s_fg_sprite;
static int16_t s_fg_xstart, s_fg_xview, s_fg_wview, s_fg_room_width;
static BuiltinFunc s_wf_draw_sprite, s_fg_draw_sprite_ext;

/* Element idx of a builtin array, as Push.v self.<name> [Array] reads it. */
static RValue fg_get_at(VMContext *ctx, Instance *self, int16_t id,
                        const char *name, int32_t idx)
{
    return VMBuiltins_getVariable(ctx, self, id, name, idx);
}

static void wf_draw(VMContext *ctx, int32_t sprite, GMLReal sub, GMLReal x,
                    GMLReal y)
{
    RValue args[4], r;

    args[0] = RValue_makeInt32(sprite);
    args[1] = RValue_makeReal(sub);
    args[2] = RValue_makeReal(x);
    args[3] = RValue_makeReal(y);
    r = vap_call(ctx, s_wf_draw_sprite, args, 4);
    RValue_free(&r);
}

/* A self variable the scripts count with: the int it starts as, then the
 * reals Add.i.v makes. */
static GMLReal wf_counter(Instance *self, int32_t var, bool first, GMLReal v)
{
    Instance_setSelfVar(self, var, first ? RValue_makeInt32((int32_t) v)
                                         : RValue_makeReal(v));
    return v;
}

static bool wf_native(VMContext *ctx, int kind, RValue *result)
{
    const int16_t *spr = s_wf_kinds[kind].sprite;
    Instance *self = ctx->currentInstance;
    RValue siner;
    GMLReal sub, x, y, xs, ys, i, j;

    *result = RValue_makeUndefined();
    if (self == NULL)
        return false;
    siner = Instance_getSelfVar(self, s_wf_siner);
    if (!fp_is_number(siner))
        return false;
    sub = RValue_toReal(siner) + (GMLReal) 1;
    Instance_setSelfVar(self, s_wf_siner, RValue_makeReal(sub));
    sub = sub / (GMLReal) 5;
    x = vap_get(ctx, self, s_wf_x, "x");
    y = vap_get(ctx, self, s_wf_y, "y");
    xs = vap_get(ctx, self, s_wf_xscale, "image_xscale");
    ys = vap_get(ctx, self, s_wf_yscale, "image_yscale");

    if (fp_cmp(xs, 1) == 0)
        wf_draw(ctx, spr[WF_ONE], sub, x, y);
    if (fp_cmp(xs, 1) > 0)
    {
        wf_draw(ctx, spr[WF_TOP], sub, x, y);
        for (i = wf_counter(self, s_wf_i, true, 1);
             fp_cmp(i, xs + (GMLReal) 1) < 0;
             i = wf_counter(self, s_wf_i, false, i + (GMLReal) 1))
        {
            if (fp_cmp(i, xs) < 0)
            {
                wf_draw(ctx, spr[WF_TOP_MID], sub, x + i * (GMLReal) 20, y);
            }
            else
            {
                wf_draw(ctx, spr[WF_TOP_END], sub,
                        x + i * (GMLReal) 20 - (GMLReal) 20, y);
                break;
            }
        }
    }
    if (fp_cmp(ys, 1) > 0 && fp_cmp(xs, 1) == 0)
    {
        for (i = wf_counter(self, s_wf_i, true, 1); fp_cmp(i, ys) <= 0;
             i = wf_counter(self, s_wf_i, false, i + (GMLReal) 1))
            wf_draw(ctx, spr[WF_COL], sub, x, y + i * (GMLReal) 20);
    }
    if (fp_cmp(ys, 1) > 0 && fp_cmp(xs, 1) > 0)
    {
        for (j = wf_counter(self, s_wf_j, true, 1); fp_cmp(j, ys) <= 0;
             j = wf_counter(self, s_wf_j, false, j + (GMLReal) 1))
        {
            GMLReal row = y + j * (GMLReal) 20;
            bool last = fp_cmp(j, ys) == 0;

            if (fp_cmp(j, ys) < 0)
                wf_draw(ctx, spr[WF_LEFT], sub, x, row);
            if (last)
                wf_draw(ctx, spr[WF_LEFT_END], sub, x, row - (GMLReal) 20);
            for (i = wf_counter(self, s_wf_i, true, 1); fp_cmp(i, xs) <= 0;
                 i = wf_counter(self, s_wf_i, false, i + (GMLReal) 1))
            {
                GMLReal col = x + i * (GMLReal) 20;
                bool edge = fp_cmp(i, xs) == 0;

                if (fp_cmp(j, ys) < 0)
                    wf_draw(ctx, edge ? spr[WF_RIGHT] : spr[WF_MID], sub,
                            edge ? col - (GMLReal) 20 : col, row);
                if (last)
                    wf_draw(ctx, edge ? spr[WF_END_RIGHT] : spr[WF_END_MID],
                            sub, edge ? col - (GMLReal) 20 : col,
                            row - (GMLReal) 20);
            }
        }
    }
    return true;
}

static bool fg_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    RValue anim, sprite;
    GMLReal a, y, x, i, xview, edge, myview;

    *result = RValue_makeUndefined();
    if (self == NULL)
        return false;
    anim = Instance_getSelfVar(self, s_fg_anim);
    if (!fp_is_number(anim))
        return false;
    a = RValue_toReal(anim) + (GMLReal) 3;
    Instance_setSelfVar(self, s_fg_anim, RValue_makeReal(a));
    y = vap_get(ctx, self, s_wf_y, "y");
    x = vap_get(ctx, self, s_wf_x, "x");
    for (i = wf_counter(self, s_wf_i, true, 0); fp_cmp(i, 20) < 0;
         i = wf_counter(self, s_wf_i, false, i + (GMLReal) 1))
    {
        RValue args[9], r;

        sprite = VMBuiltins_getVariable(ctx, self, s_fg_sprite,
                                        "sprite_index", -1);
        args[0] = sprite;
        args[1] = RValue_makeInt32(0);
        args[2] = RValue_makeReal(x);
        args[3] = RValue_makeReal(((GMLReal) -210 + y) + i * (GMLReal) 30 + a);
        args[4] = RValue_makeInt32(2);
        args[5] = RValue_makeInt32(2);
        args[6] = RValue_makeInt32(0);
        args[7] = RValue_makeInt32(16777215);
        args[8] = RValue_makeReal((GMLReal) 0.2);
        r = vap_call(ctx, s_fg_draw_sprite_ext, args, 9);
        RValue_free(&r);
    }
    if (fp_cmp(a, 180) > 0)
        Instance_setSelfVar(self, s_fg_anim,
                            RValue_makeReal(a - (GMLReal) 180));
    Instance_setSelfVar(self, s_fg_myview, RValue_makeInt32(0));
    myview = 0;
    {
        RValue xv = fg_get_at(ctx, self, s_fg_xview, "view_xview", 0);
        RValue wv = fg_get_at(ctx, self, s_fg_wview, "view_wview", 0);

        xview = RValue_toReal(xv);
        edge = vap_get(ctx, self, s_fg_room_width, "room_width") -
               RValue_toReal(wv);
        RValue_free(&wv);
        if (fp_cmp(xview, 0) > 0 && fp_cmp(xview, edge) < 0)
        {
            myview = xview;
            Instance_setSelfVar(self, s_fg_myview, xv);
        }
        else
        {
            RValue_free(&xv);
        }
    }
    if (fp_cmp(xview, edge) >= 0)
    {
        myview = edge;
        Instance_setSelfVar(self, s_fg_myview, RValue_makeReal(myview));
    }
    VMBuiltins_setVariable(
        ctx, self, s_wf_x, "x",
        RValue_makeReal(vap_get(ctx, self, s_fg_xstart, "xstart") -
                        myview * (GMLReal) 0.5),
        -1);
    return true;
}

/* ---- obj_waterstar_bg user event 0 ----------------------------------- */

/* Waterfall's star backdrop, forty to a room, each run from the player's
 * End Step:
 *     if (f_test == 1) {
 *       myview = view_xview[0]; myview_b = view_xview[0];
 *       if (g_heart < 4 && obj_mainchara.x > room_width - 160)
 *         myview -= 140;
 *       g_heart += 1; gg = room_width - view_wview[0];
 *       if (myview < 0) myview = 0;
 *       if (x < myview - 20 && myview < gg) { x += 350; xhome += 350; }
 *       if (x > myview + 340) { x -= 350; xhome -= 350; }
 *       if (view_xview[0] >= 0)
 *         x = xhome + round(view_xview[0] - view_xview[0] * scrollspeed);
 *       if (view_xview[0] >= gg) x = xhome + round(gg - gg * scrollspeed); }
 * with the VM's int and real arithmetic, so every variable keeps its type. */
#define UT_STAR_SCRIPT "gml_Object_obj_waterstar_bg_Other_10"
#define UT_STAR_LENGTH 632u

static int32_t s_star_code = -1, s_star_ftest, s_star_myview, s_star_myview_b;
static int32_t s_star_gheart, s_star_gg, s_star_xhome, s_star_speed;
static int16_t s_star_x, s_star_rw, s_star_xview, s_star_wview;
static BuiltinFunc s_star_round;

static RValue star_mul(RValue a, RValue b)
{
    if (a.type == RVALUE_INT32 && b.type == RVALUE_INT32)
        return RValue_makeInt32((int32_t) ((uint32_t) a.int32 *
                                           (uint32_t) b.int32));
    return RValue_makeReal(RValue_toReal(a) * RValue_toReal(b));
}

static RValue star_get(VMContext *ctx, Instance *self, int16_t id,
                       const char *name, int32_t idx)
{
    return VMBuiltins_getVariable(ctx, self, id, name, idx);
}

/* x = xhome + round(v - v * scrollspeed) */
static void star_place(VMContext *ctx, Instance *self, RValue v)
{
    RValue d = snow_sub(v, star_mul(v, Instance_getSelfVar(self,
                                                           s_star_speed)));
    RValue r = s_star_round(ctx, &d, 1);

    VMBuiltins_setVariable(
        ctx, self, s_star_x, "x",
        snow_add(Instance_getSelfVar(self, s_star_xhome), r), -1);
}

static bool star_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    Instance *player = NULL;
    RValue gheart, xhome, speed, xview, wview, rw, myview, gg, x;

    *result = RValue_makeUndefined();
    if (self == NULL)
        return false;
    {
        RValue ftest = Instance_getSelfVar(self, s_star_ftest);

        if (!fp_is_number(ftest))
            return false;
        if (snow_cmp(ftest, RValue_makeInt32(1)) != 0)
            return true;
    }
    gheart = Instance_getSelfVar(self, s_star_gheart);
    xhome = Instance_getSelfVar(self, s_star_xhome);
    speed = Instance_getSelfVar(self, s_star_speed);
    xview = star_get(ctx, self, s_star_xview, "view_xview", 0);
    wview = star_get(ctx, self, s_star_wview, "view_wview", 0);
    rw = star_get(ctx, self, s_star_rw, "room_width", -1);
    if (!fp_is_number(gheart) || !fp_is_number(xhome) ||
        !fp_is_number(speed) || !fp_is_number(xview) ||
        !fp_is_number(wview) || !fp_is_number(rw))
        return false;
    if (snow_cmp(gheart, RValue_makeInt32(4)) < 0)
    {
        player = VM_findInstanceByTarget(ctx, UT_SNOW_PLAYER);
        if (player == NULL)
            return false;
    }

    Instance_setSelfVar(self, s_star_myview, xview);
    Instance_setSelfVar(self, s_star_myview_b, xview);
    myview = xview;
    if (player != NULL)
    {
        RValue px = star_get(ctx, player, s_star_x, "x", -1);

        if (snow_cmp(px, snow_sub(rw, RValue_makeInt32(160))) > 0)
        {
            myview = snow_sub(myview, RValue_makeInt32(140));
            Instance_setSelfVar(self, s_star_myview, myview);
        }
    }
    Instance_setSelfVar(self, s_star_gheart,
                        snow_add(gheart, RValue_makeInt32(1)));
    gg = snow_sub(rw, wview);
    Instance_setSelfVar(self, s_star_gg, gg);
    if (snow_cmp(myview, RValue_makeInt32(0)) < 0)
    {
        myview = RValue_makeInt32(0);
        Instance_setSelfVar(self, s_star_myview, myview);
    }
    x = star_get(ctx, self, s_star_x, "x", -1);
    if (snow_cmp(x, snow_sub(myview, RValue_makeInt32(20))) < 0 &&
        snow_cmp(myview, gg) < 0)
    {
        VMBuiltins_setVariable(ctx, self, s_star_x, "x",
                               snow_add(x, RValue_makeInt32(350)), -1);
        Instance_setSelfVar(self, s_star_xhome,
                            snow_add(Instance_getSelfVar(self, s_star_xhome),
                                     RValue_makeInt32(350)));
    }
    x = star_get(ctx, self, s_star_x, "x", -1);
    if (snow_cmp(x, snow_add(myview, RValue_makeInt32(340))) > 0)
    {
        VMBuiltins_setVariable(ctx, self, s_star_x, "x",
                               snow_sub(x, RValue_makeInt32(350)), -1);
        Instance_setSelfVar(self, s_star_xhome,
                            snow_sub(Instance_getSelfVar(self, s_star_xhome),
                                     RValue_makeInt32(350)));
    }
    if (snow_cmp(xview, RValue_makeInt32(0)) >= 0)
        star_place(ctx, self, xview);
    if (snow_cmp(xview, gg) >= 0)
        star_place(ctx, self, gg);
    return true;
}

static void star_init(VMContext *ctx)
{
    int32_t code = fp_find_code(ctx, UT_STAR_SCRIPT);

    s_star_code = -1;
    if (code < 0 || ctx->dataWin->code.entries[code].length != UT_STAR_LENGTH ||
        ctx->dataWin->code.entries[code].argumentsCount != 0 ||
        ctx->dataWin->objt.count <= UT_SNOW_PLAYER ||
        ctx->dataWin->objt.objects[UT_SNOW_PLAYER].name == NULL ||
        strcmp(ctx->dataWin->objt.objects[UT_SNOW_PLAYER].name,
               "obj_mainchara") != 0)
        return;
    s_star_round = VM_findBuiltin(ctx, "round");
    s_star_ftest = vap_var(ctx, "f_test");
    s_star_myview = vap_var(ctx, "myview");
    s_star_myview_b = vap_var(ctx, "myview_b");
    s_star_gheart = vap_var(ctx, "g_heart");
    s_star_gg = vap_var(ctx, "gg");
    s_star_xhome = vap_var(ctx, "xhome");
    s_star_speed = vap_var(ctx, "scrollspeed");
    s_star_x = (int16_t) VMBuiltins_resolveBuiltinVarId("x");
    s_star_rw = (int16_t) VMBuiltins_resolveBuiltinVarId("room_width");
    s_star_xview = (int16_t) VMBuiltins_resolveBuiltinVarId("view_xview");
    s_star_wview = (int16_t) VMBuiltins_resolveBuiltinVarId("view_wview");
    if (s_star_round == NULL || s_star_x == BUILTIN_VAR_UNKNOWN ||
        s_star_rw == BUILTIN_VAR_UNKNOWN ||
        s_star_xview == BUILTIN_VAR_UNKNOWN ||
        s_star_wview == BUILTIN_VAR_UNKNOWN)
        return;
    s_star_code = code;
    ut_log("UNDERTALE: fastpath star backdrop (native)\n");
}

/* ---- scr_gettext ----------------------------------------------------- */

/* Every on-screen string, dozens a frame on a menu: text_data_en[id], the
 * Japanese map's entry instead when the language is "ja", then each
 * "\[X]" replaced by a name, the gold or an argument. The script finds
 * those by copying out every two-character substring. A string without
 * "\[" (UTF-8 never puts those bytes inside a character) comes back as
 * the map holds it; any other case runs the script. */
#define UT_GT_SCRIPT "gml_Script_scr_gettext"
#define UT_GT_LENGTH 1520u

static int32_t s_gt_code = -1, s_gt_language, s_gt_en;
static BuiltinFunc s_gt_find;

static bool gt_native(VMContext *ctx, RValue *result)
{
    Instance *global = ctx->globalScopeInstance;
    RValue lang, map, args[2], text;

    *result = RValue_makeUndefined();
    if (global == NULL || ctx->scriptArgCount < 1 || ctx->scriptArgs == NULL)
        return false;
    lang = Instance_getSelfVar(global, s_gt_language);
    map = Instance_getSelfVar(global, s_gt_en);
    if (lang.type != RVALUE_STRING || lang.string == NULL ||
        strcmp(lang.string, "ja") == 0 || !fp_is_number(map))
        return false;
    args[0] = map;
    args[1] = ctx->scriptArgs[0];
    text = s_gt_find(ctx, args, 2);
    if (text.type == RVALUE_UNDEFINED)
    {
        *result = RValue_makeOwnedString(safeStrdup(""));
        return true;
    }
    if (text.type != RVALUE_STRING || text.string == NULL ||
        strstr(text.string, "\\[") != NULL)
    {
        RValue_free(&text);
        return false;
    }
    *result = text;
    return true;
}

static void gt_init(VMContext *ctx)
{
    int32_t code = fp_find_code(ctx, UT_GT_SCRIPT);

    s_gt_code = -1;
    if (code < 0 || ctx->dataWin->code.entries[code].length != UT_GT_LENGTH)
        return;
    s_gt_find = VM_findBuiltin(ctx, "ds_map_find_value");
    if (s_gt_find == NULL)
        return;
    s_gt_language = fp_var(ctx, "language");
    s_gt_en = fp_var(ctx, "text_data_en");
    s_gt_code = code;
    ut_log("UNDERTALE: fastpath gettext (native)\n");
}

/* ---- obj_glowparticle_1 Step ----------------------------------------- */

/* Waterfall's glowing specks, a hundred to a room:
 *     if (ap == 0) image_alpha += 0.25;
 *     if (image_alpha > 0.6) ap = 1;
 *     direction += random(6) - 3; speed += random(0.04) - 0.02;
 *     image_alpha -= 0.01; if (image_alpha < 0.02) instance_destroy();
 * The two random() calls go through the builtin, so the generator advances
 * as it does in the script. */
#define UT_GLOW_SCRIPT "gml_Object_obj_glowparticle_1_Step_0"
#define UT_GLOW_LENGTH 268u

static int32_t s_glow_code = -1, s_glow_ap;
static int16_t s_glow_alpha, s_glow_dir, s_glow_speed;
static BuiltinFunc s_glow_random, s_glow_destroy;

static GMLReal glow_random(VMContext *ctx, RValue arg)
{
    RValue r = vap_call(ctx, s_glow_random, &arg, 1);
    GMLReal v = RValue_toReal(r);

    RValue_free(&r);
    return v;
}

static bool glow_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    RValue ap;
    GMLReal alpha, v;

    *result = RValue_makeUndefined();
    if (self == NULL)
        return false;
    ap = Instance_getSelfVar(self, s_glow_ap);
    if (!fp_is_number(ap))
        return false;
    if (fp_cmp(RValue_toReal(ap), 0) == 0)
        VMBuiltins_setVariable(
            ctx, self, s_glow_alpha, "image_alpha",
            RValue_makeReal(vap_get(ctx, self, s_glow_alpha, "image_alpha") +
                            (GMLReal) 0.25),
            -1);
    if (fp_cmp(vap_get(ctx, self, s_glow_alpha, "image_alpha"),
               (GMLReal) 0.6) > 0)
        Instance_setSelfVar(self, s_glow_ap, RValue_makeInt32(1));
    v = vap_get(ctx, self, s_glow_dir, "direction");
    v = v + (glow_random(ctx, RValue_makeInt32(6)) - (GMLReal) 3);
    VMBuiltins_setVariable(ctx, self, s_glow_dir, "direction",
                           RValue_makeReal(v), -1);
    v = vap_get(ctx, self, s_glow_speed, "speed");
    v = v + (glow_random(ctx, RValue_makeReal((GMLReal) 0.04)) -
             (GMLReal) 0.02);
    VMBuiltins_setVariable(ctx, self, s_glow_speed, "speed",
                           RValue_makeReal(v), -1);
    alpha = vap_get(ctx, self, s_glow_alpha, "image_alpha") - (GMLReal) 0.01;
    VMBuiltins_setVariable(ctx, self, s_glow_alpha, "image_alpha",
                           RValue_makeReal(alpha), -1);
    if (fp_cmp(vap_get(ctx, self, s_glow_alpha, "image_alpha"),
               (GMLReal) 0.02) < 0)
    {
        RValue r = s_glow_destroy(ctx, NULL, 0);

        RValue_free(&r);
    }
    return true;
}

static void glow_init(VMContext *ctx)
{
    int32_t code = fp_find_code(ctx, UT_GLOW_SCRIPT);

    s_glow_code = -1;
    if (code < 0 || ctx->dataWin->code.entries[code].length != UT_GLOW_LENGTH ||
        ctx->dataWin->code.entries[code].argumentsCount != 0)
        return;
    s_glow_random = VM_findBuiltin(ctx, "random");
    s_glow_destroy = VM_findBuiltin(ctx, "instance_destroy");
    s_glow_ap = vap_var(ctx, "ap");
    s_glow_alpha = (int16_t) VMBuiltins_resolveBuiltinVarId("image_alpha");
    s_glow_dir = (int16_t) VMBuiltins_resolveBuiltinVarId("direction");
    s_glow_speed = (int16_t) VMBuiltins_resolveBuiltinVarId("speed");
    if (s_glow_random == NULL || s_glow_destroy == NULL ||
        s_glow_alpha == BUILTIN_VAR_UNKNOWN ||
        s_glow_dir == BUILTIN_VAR_UNKNOWN || s_glow_speed == BUILTIN_VAR_UNKNOWN)
        return;
    s_glow_code = code;
    ut_log("UNDERTALE: fastpath glow particle step (native)\n");
}

/* ---- scr_true_lavawaver ---------------------------------------------- */

/* Hotland's lava surface: forty two-pixel rows of the sprite, each row
 * shifted by a sine, drawn in a 4 x 8 grid, 640 draw_sprite_part calls a
 * frame. The native script makes the same calls with the same arguments
 * and float arithmetic, and leaves self.a as the script does:
 *     b = argument0; c = argument1; a += 3;
 *     for (i = 0; i < 40; i += 2) { a += 1; xx = x + sin(a / b) * c;
 *       repeat 4 { yy = y + i; repeat 8 { draw_sprite_part(sprite_index,
 *         image_index, 0, i, sprite_width, 2, xx, yy); yy += 40 }
 *       xx += 100 } } */
#define UT_LAVA_SCRIPT "gml_Script_scr_true_lavawaver"
#define UT_LAVA_LENGTH 472u

static int32_t s_lava_code = -1, s_lava_a;
static int16_t s_lava_arg0, s_lava_arg1, s_lava_spr, s_lava_img, s_lava_sw;
static BuiltinFunc s_lava_part;

/* The view's variable ids, from plava_init below. */
static int32_t s_plava_code;
static int16_t s_plava_vx, s_plava_vy, s_plava_vw, s_plava_vh;

/* draw_sprite_part's own conversions, then the renderer: the builtin
 * without its argument handling. */
static void lava_part(VMContext *ctx, int32_t spr, int32_t img, int32_t top,
                      int32_t width, GMLReal x, GMLReal y)
{
    if (0 > img && ctx->currentInstance != NULL)
        img = (int32_t) ctx->currentInstance->imageIndex;
    Renderer_drawSpritePart(ctx->runner->renderer, spr, img, 0, top, width, 2,
                            (float) x, (float) y);
}

static bool lava_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    RValue av, spr, img, sw, xv, yv, wv, hv;
    GMLReal b, c, x, y, i, g, f, xx, yy, vx, vy, vw, vh;
    int32_t ispr, iimg, isw;
    bool cull;

    *result = RValue_makeUndefined();
    if (self == NULL || ctx->runner == NULL || ctx->runner->renderer == NULL)
        return false;
    av = Instance_getSelfVar(self, s_lava_a);
    if (!fp_is_number(av))
        return false;
    b = vap_get(ctx, self, s_lava_arg0, "argument0");
    c = vap_get(ctx, self, s_lava_arg1, "argument1");
    /* self.a stays an int while it starts as one, as Add.i.v keeps it. */
    av = snow_add(av, RValue_makeInt32(3));
    x = vap_get(ctx, self, s_wf_x, "x");
    y = vap_get(ctx, self, s_wf_y, "y");
    spr = VMBuiltins_getVariable(ctx, self, s_lava_spr, "sprite_index", -1);
    img = VMBuiltins_getVariable(ctx, self, s_lava_img, "image_index", -1);
    sw = VMBuiltins_getVariable(ctx, self, s_lava_sw, "sprite_width", -1);
    ispr = RValue_toInt32(spr);
    iimg = RValue_toInt32(img);
    isw = RValue_toInt32(sw);
    xv = fg_get_at(ctx, self, s_plava_vx, "view_xview", 0);
    yv = fg_get_at(ctx, self, s_plava_vy, "view_yview", 0);
    wv = fg_get_at(ctx, self, s_plava_vw, "view_wview", 0);
    hv = fg_get_at(ctx, self, s_plava_vh, "view_hview", 0);
    vx = RValue_toReal(xv);
    vy = RValue_toReal(yv);
    vw = RValue_toReal(wv);
    vh = RValue_toReal(hv);
    RValue_free(&xv);
    RValue_free(&yv);
    RValue_free(&wv);
    RValue_free(&hv);
    cull = vw > 0 && vh > 0 && isw >= 0;
    for (i = 0; fp_cmp(i, 40) < 0; i = i + (GMLReal) 2)
    {
        av = snow_add(av, RValue_makeInt32(1));
        xx = x + GMLReal_sin(RValue_toReal(av) / b) * c;
        /* The four columns are one sprite width apart, so a row of them is
         * one draw; they do not overlap, so their order does not matter. */
        yy = y + i;
        if (isw == 100 && iimg >= 0 &&
            SWRenderer_drawSpritePartRows(ctx->runner->renderer, ispr, iimg,
                                          (int32_t) i, isw, 2, (float) xx,
                                          (float) yy, 4, 8, 40.0f))
            continue;
        for (g = 0; fp_cmp(g, 4) < 0; g = g + (GMLReal) 1)
        {
            yy = y + i;
            for (f = 0; fp_cmp(f, 8) < 0; f = f + (GMLReal) 1)
            {
                /* A strip outside the view by a pixel's margin draws
                 * nothing. */
                if (!cull ||
                    !(xx + (GMLReal) isw < vx - 2 || xx > vx + vw + 2 ||
                      yy + 2 < vy - 2 || yy > vy + vh + 2))
                    lava_part(ctx, ispr, iimg, (int32_t) i, isw, xx, yy);
                yy = yy + (GMLReal) 40;
            }
            xx = xx + (GMLReal) 100;
        }
    }
    RValue_free(&spr);
    RValue_free(&img);
    RValue_free(&sw);
    Instance_setSelfVar(self, s_lava_a, av);
    return true;
}

static void lava_init(VMContext *ctx)
{
    int32_t code = fp_find_code(ctx, UT_LAVA_SCRIPT);

    s_lava_code = -1;
    if (code < 0 || ctx->dataWin->code.entries[code].length != UT_LAVA_LENGTH)
        return;
    s_lava_part = VM_findBuiltin(ctx, "draw_sprite_part");
    s_lava_a = vap_var(ctx, "a");
    s_lava_arg0 = (int16_t) VMBuiltins_resolveBuiltinVarId("argument0");
    s_lava_arg1 = (int16_t) VMBuiltins_resolveBuiltinVarId("argument1");
    s_lava_spr = (int16_t) VMBuiltins_resolveBuiltinVarId("sprite_index");
    s_lava_img = (int16_t) VMBuiltins_resolveBuiltinVarId("image_index");
    s_lava_sw = (int16_t) VMBuiltins_resolveBuiltinVarId("sprite_width");
    if (s_lava_part == NULL || s_plava_code < 0 ||
        s_lava_arg0 == BUILTIN_VAR_UNKNOWN ||
        s_lava_arg1 == BUILTIN_VAR_UNKNOWN || s_lava_spr == BUILTIN_VAR_UNKNOWN ||
        s_lava_img == BUILTIN_VAR_UNKNOWN || s_lava_sw == BUILTIN_VAR_UNKNOWN ||
        s_wf_x == BUILTIN_VAR_UNKNOWN || s_wf_y == BUILTIN_VAR_UNKNOWN)
        return;
    s_lava_code = code;
    ut_log("UNDERTALE: fastpath lava waver (native)\n");
}

/* ---- ossafe_fill_rectangle, obj_true_antiwaver Draw ------------------- */

/* The game's filled rectangle, used for boxes everywhere: the corners
 * ordered, a pixel added on two console platforms, then draw_rectangle.
 * The native script passes the same values through. obj_true_antiwaver
 * shades Hotland's lava edges with eight such rectangles at falling alpha. */
#define UT_OFR_SCRIPT "gml_Script_ossafe_fill_rectangle"
#define UT_OFR_LENGTH 356u
#define UT_ANTI_SCRIPT "gml_Object_obj_true_antiwaver_Draw_0"
#define UT_ANTI_LENGTH 348u

static int32_t s_ofr_code = -1, s_anti_code = -1;
static int16_t s_ofr_arg[4], s_ofr_os;
static BuiltinFunc s_ofr_rect, s_anti_alpha, s_anti_color;

static void ofr_draw(VMContext *ctx, Instance *self, RValue x1, RValue y1,
                     RValue x2, RValue y2)
{
    RValue args[5], r, tmp;
    GMLReal os;

    if (fp_cmp(RValue_toReal(x1), RValue_toReal(x2)) > 0)
    {
        tmp = x1; x1 = x2; x2 = tmp;
    }
    if (fp_cmp(RValue_toReal(y1), RValue_toReal(y2)) > 0)
    {
        tmp = y1; y1 = y2; y2 = tmp;
    }
    os = vap_get(ctx, self, s_ofr_os, "os_type");
    if (fp_cmp(os, 14) == 0 || fp_cmp(os, 12) == 0)
    {
        x2 = RValue_makeReal(RValue_toReal(x2) + (GMLReal) 1);
        y2 = RValue_makeReal(RValue_toReal(y2) + (GMLReal) 1);
    }
    args[0] = x1;
    args[1] = y1;
    args[2] = x2;
    args[3] = y2;
    args[4] = RValue_makeInt32(0);
    r = vap_call(ctx, s_ofr_rect, args, 5);
    RValue_free(&r);
}

static bool ofr_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    RValue a[4];

    *result = RValue_makeUndefined();
    for (int i = 0; i < 4; i++)
    {
        a[i] = VMBuiltins_getVariable(ctx, self, s_ofr_arg[i], "argument", -1);
        if (!fp_is_number(a[i]))
        {
            for (int j = 0; j <= i; j++)
                RValue_free(&a[j]);
            return false;
        }
    }
    ofr_draw(ctx, self, a[0], a[1], a[2], a[3]);
    return true;
}

static void anti_call1(VMContext *ctx, BuiltinFunc fn, RValue v)
{
    RValue r = vap_call(ctx, fn, &v, 1);

    RValue_free(&r);
}

static bool anti_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    RValue siner, xv, yv, wv, hv;
    GMLReal sn, x, y, xs, i, vx, vy, vw, vh, x0, x1, wave;
    bool cull, ran = false, drew = false;

    *result = RValue_makeUndefined();
    if (self == NULL)
        return false;
    siner = Instance_getSelfVar(self, s_wf_siner);
    if (!fp_is_number(siner))
        return false;
    sn = RValue_toReal(siner) + (GMLReal) 1;
    Instance_setSelfVar(self, s_wf_siner, RValue_makeReal(sn));
    x = vap_get(ctx, self, s_wf_x, "x");
    y = vap_get(ctx, self, s_wf_y, "y");
    xs = vap_get(ctx, self, s_wf_xscale, "image_xscale");
    xv = fg_get_at(ctx, self, s_plava_vx, "view_xview", 0);
    yv = fg_get_at(ctx, self, s_plava_vy, "view_yview", 0);
    wv = fg_get_at(ctx, self, s_plava_vw, "view_wview", 0);
    hv = fg_get_at(ctx, self, s_plava_vh, "view_hview", 0);
    vx = RValue_toReal(xv);
    vy = RValue_toReal(yv);
    vw = RValue_toReal(wv);
    vh = RValue_toReal(hv);
    RValue_free(&xv);
    RValue_free(&yv);
    RValue_free(&wv);
    RValue_free(&hv);
    x0 = x < x + (GMLReal) 20 * xs ? x : x + (GMLReal) 20 * xs;
    x1 = x < x + (GMLReal) 20 * xs ? x + (GMLReal) 20 * xs : x;
    cull = vw > 0 && vh > 0;
    /* A column outside the view draws none of its eight: only the
     * counter and the state the loop leaves remain. */
    if (cull && (x1 + 2 < vx || x0 - 2 > vx + vw))
    {
        wf_counter(self, s_wf_i, true, 0);
        wf_counter(self, s_wf_i, false, 8);
        anti_call1(ctx, s_anti_color, RValue_makeInt32(0));
        anti_call1(ctx, s_anti_alpha, RValue_makeInt32(1));
        return true;
    }
    wave = GMLReal_sin(sn / (GMLReal) 12) * (GMLReal) 0.5 + (GMLReal) 0.5;
    for (i = wf_counter(self, s_wf_i, true, 0); fp_cmp(i, 8) < 0;
         i = wf_counter(self, s_wf_i, false, i + (GMLReal) 1))
    {
        GMLReal top = (y + (GMLReal) 16) - i * (GMLReal) 5;

        ran = true;
        /* A rectangle outside the view by two pixels draws nothing, and
         * the alpha and colour it sets are set again before the next
         * draw, so it skips them. */
        if (cull && (x1 + 2 < vx || x0 - 2 > vx + vw ||
                     top + 6 < vy || top - 2 > vy + vh))
            continue;
        anti_call1(ctx, s_anti_alpha,
                   RValue_makeReal(wave * ((GMLReal) 1 - i / (GMLReal) 8)));
        anti_call1(ctx, s_anti_color, RValue_makeInt32(0));
        ofr_draw(ctx, self, RValue_makeReal(x),
                 RValue_makeReal((y + (GMLReal) 16) - i * (GMLReal) 5),
                 RValue_makeReal(x + (GMLReal) 20 * xs),
                 RValue_makeReal((y + (GMLReal) 20) - i * (GMLReal) 5));
        anti_call1(ctx, s_anti_alpha, RValue_makeInt32(1));
        drew = true;
    }
    /* The state the skipped rectangles would have left. */
    if (ran && !drew)
    {
        anti_call1(ctx, s_anti_color, RValue_makeInt32(0));
        anti_call1(ctx, s_anti_alpha, RValue_makeInt32(1));
    }
    return true;
}

static void ofr_init(VMContext *ctx)
{
    static const char *names[4] = { "argument0", "argument1", "argument2",
                                    "argument3" };
    int32_t code = fp_find_code(ctx, UT_OFR_SCRIPT);

    s_ofr_code = s_anti_code = -1;
    s_ofr_rect = VM_findBuiltin(ctx, "draw_rectangle");
    s_anti_alpha = VM_findBuiltin(ctx, "draw_set_alpha");
    s_anti_color = VM_findBuiltin(ctx, "draw_set_color");
    s_ofr_os = (int16_t) VMBuiltins_resolveBuiltinVarId("os_type");
    for (int i = 0; i < 4; i++)
    {
        s_ofr_arg[i] = (int16_t) VMBuiltins_resolveBuiltinVarId(names[i]);
        if (s_ofr_arg[i] == BUILTIN_VAR_UNKNOWN)
            return;
    }
    if (code < 0 || ctx->dataWin->code.entries[code].length != UT_OFR_LENGTH ||
        s_ofr_rect == NULL || s_ofr_os == BUILTIN_VAR_UNKNOWN)
        return;
    s_ofr_code = code;
    code = fp_find_code(ctx, UT_ANTI_SCRIPT);
    if (code >= 0 && ctx->dataWin->code.entries[code].length == UT_ANTI_LENGTH &&
        s_anti_alpha != NULL && s_anti_color != NULL &&
        s_wf_x != BUILTIN_VAR_UNKNOWN && s_wf_y != BUILTIN_VAR_UNKNOWN &&
        s_wf_xscale != BUILTIN_VAR_UNKNOWN)
        s_anti_code = code;
    ut_log("UNDERTALE: fastpath fill rectangle (native)\n");
}

/* ---- obj_ultimatrail Draw --------------------------------------------- */

/* The final battle's trails, a dozen at a time: each moves its last 12
 * positions along, stores its own, and joins four of them with lines of
 * widths 2 to 8:
 *     for (i = 12; i > 0; i -= 1) { xprev[i] = xprev[i - 1];
 *                                   yprev[i] = yprev[i - 1]; }
 *     xprev[0] = x; yprev[0] = y; draw_set_color(image_blend);
 *     draw_line_width(xprev[10], yprev[10], xprev[12], yprev[12], 2); ...
 *     draw_line_width(x, y, xprev[4], yprev[4], 8);
 * The native Draw makes the same moves and calls, when both arrays are an
 * instance's own (one reference, an owner, as a write would leave them)
 * and already hold 13 numbers; anything else goes to the interpreter. */
#define UT_TRAIL_SCRIPT "gml_Object_obj_ultimatrail_Draw_0"
#define UT_TRAIL_LENGTH 560u

static int32_t s_trail_code = -1, s_trail_x, s_trail_y;
static int16_t s_trail_blend;
static BuiltinFunc s_trail_line;

/* The array of an instance variable, if the native may write it in place. */
static GMLArray *trail_array(Instance *self, int32_t var)
{
    RValue v = Instance_getSelfVar(self, var);
    GMLArray *arr;

    if (v.type != RVALUE_ARRAY || v.array == NULL)
        return NULL;
    arr = v.array;
    if (arr->refCount != 1 || arr->owner == NULL ||
        GMLArray_slot(arr, 12) == NULL)
        return NULL;
    for (int32_t i = 0; i < 12; i++)
        if (!fp_is_number(*GMLArray_slot(arr, i)))
            return NULL;
    return arr;
}

static void trail_line(VMContext *ctx, GMLArray *xa, GMLArray *ya, RValue x1,
                       RValue y1, int32_t b, int32_t w)
{
    RValue args[5], r;

    args[0] = x1;
    args[1] = y1;
    args[2] = *GMLArray_slot(xa, b);
    args[3] = *GMLArray_slot(ya, b);
    args[4] = RValue_makeInt32(w);
    r = vap_call(ctx, s_trail_line, args, 5);
    RValue_free(&r);
}

static bool trail_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    GMLArray *xa, *ya;
    RValue x, y, blend, r;

    *result = RValue_makeUndefined();
    if (self == NULL)
        return false;
    xa = trail_array(self, s_trail_x);
    ya = trail_array(self, s_trail_y);
    if (xa == NULL || ya == NULL || xa == ya)
        return false;
    x = VMBuiltins_getVariable(ctx, self, s_wf_x, "x", -1);
    y = VMBuiltins_getVariable(ctx, self, s_wf_y, "y", -1);
    if (!fp_is_number(x) || !fp_is_number(y))
    {
        RValue_free(&x);
        RValue_free(&y);
        return false;
    }
    for (int32_t i = 12; i > 0; i--)
    {
        RValue_free(GMLArray_slot(xa, i));
        *GMLArray_slot(xa, i) = *GMLArray_slot(xa, i - 1);
        RValue_free(GMLArray_slot(ya, i));
        *GMLArray_slot(ya, i) = *GMLArray_slot(ya, i - 1);
    }
    *GMLArray_slot(xa, 0) = x;
    *GMLArray_slot(ya, 0) = y;
    blend = VMBuiltins_getVariable(ctx, self, s_trail_blend, "image_blend",
                                   -1);
    r = vap_call(ctx, s_anti_color, &blend, 1);
    RValue_free(&r);
    trail_line(ctx, xa, ya, *GMLArray_slot(xa, 10), *GMLArray_slot(ya, 10),
               12, 2);
    trail_line(ctx, xa, ya, *GMLArray_slot(xa, 8), *GMLArray_slot(ya, 8),
               10, 4);
    trail_line(ctx, xa, ya, *GMLArray_slot(xa, 4), *GMLArray_slot(ya, 4),
               8, 6);
    trail_line(ctx, xa, ya, x, y, 4, 8);
    return true;
}

static void trail_init(VMContext *ctx)
{
    int32_t code = fp_find_code(ctx, UT_TRAIL_SCRIPT);

    s_trail_code = -1;
    s_trail_line = VM_findBuiltin(ctx, "draw_line_width");
    s_trail_x = vap_var(ctx, "xprev");
    s_trail_y = vap_var(ctx, "yprev");
    s_trail_blend = (int16_t) VMBuiltins_resolveBuiltinVarId("image_blend");
    if (code < 0 || ctx->dataWin->code.entries[code].length != UT_TRAIL_LENGTH ||
        s_trail_line == NULL || s_anti_color == NULL || s_trail_x < 0 ||
        s_trail_y < 0 || s_trail_blend == BUILTIN_VAR_UNKNOWN ||
        s_wf_x == BUILTIN_VAR_UNKNOWN || s_wf_y == BUILTIN_VAR_UNKNOWN)
        return;
    s_trail_code = code;
    ut_log("UNDERTALE: fastpath Asriel's trails (native)\n");
}

/* ---- draw_self_border_true ----------------------------------------- */

/* A battle monster drawn clipped to the bullet board, as many monsters'
 * Draw does each frame:
 *     l = 0; t = 0; w = sprite_width; h = sprite_height;
 *     offx = argument0; offy = argument1;
 *     ll = obj_lborder.x - x + 1 - offx;
 *     tt = global.idealborder[2] - y + 1 - offy;
 *     ww = x + w - obj_rborder.x - 1; hh = y + h - global.idealborder[3] - 1;
 *     if (ll > 0) l += ll; if (tt > 0) t += tt;
 *     if (ww > 0) w -= ww; if (hh > 0) h -= hh;
 *     w = round(w); h = round(h); l = round(l); t = round(t);
 *     if (w + offx > 0 && h + offy > 0 && l < w && t < h)
 *         draw_sprite_part(sprite_index, image_index, l, t, w - l + offx,
 *                          h - t + offy, x + l - offx, y + t - offy);
 * The native script does the same with the VM's own arithmetic and leaves
 * the ten variables as the script does; values that are not numbers, or a
 * missing border, go to the interpreter. */
#define UT_BORDER_SCRIPT "gml_Script_draw_self_border_true"
#define UT_BORDER_LENGTH 884u

static int32_t s_border_code = -1, s_border_lobj, s_border_robj;
static int32_t s_border_ideal, s_bv[10];
static int16_t s_border_sw, s_border_sh, s_border_spr, s_border_img;
static BuiltinFunc s_border_round, s_border_part;

static RValue border_round(VMContext *ctx, RValue v)
{
    return vap_call(ctx, s_border_round, &v, 1);
}

static bool border_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance, *lb, *rb;
    Instance *global = ctx->globalScopeInstance;
    RValue ideal, *i2, *i3, v[6], l, t, w, h, offx, offy, ll, tt, ww, hh;
    const RValue zero = RValue_makeInt32(0), one = RValue_makeInt32(1);

    *result = RValue_makeUndefined();
    if (self == NULL || global == NULL || ctx->scriptArgCount < 2 ||
        ctx->scriptArgs == NULL || !fp_is_number(ctx->scriptArgs[0]) ||
        !fp_is_number(ctx->scriptArgs[1]))
        return false;
    lb = VM_findInstanceByTarget(ctx, s_border_lobj);
    rb = VM_findInstanceByTarget(ctx, s_border_robj);
    ideal = Instance_getSelfVar(global, s_border_ideal);
    if (lb == NULL || rb == NULL || ideal.type != RVALUE_ARRAY ||
        ideal.array == NULL)
        return false;
    i2 = GMLArray_slot(ideal.array, 2);
    i3 = GMLArray_slot(ideal.array, 3);
    if (i2 == NULL || i3 == NULL || !fp_is_number(*i2) || !fp_is_number(*i3))
        return false;
    v[0] = VMBuiltins_getVariable(ctx, self, s_border_sw, "sprite_width", -1);
    v[1] = VMBuiltins_getVariable(ctx, self, s_border_sh, "sprite_height", -1);
    v[2] = VMBuiltins_getVariable(ctx, self, s_wf_x, "x", -1);
    v[3] = VMBuiltins_getVariable(ctx, self, s_wf_y, "y", -1);
    v[4] = VMBuiltins_getVariable(ctx, lb, s_wf_x, "x", -1);
    v[5] = VMBuiltins_getVariable(ctx, rb, s_wf_x, "x", -1);
    for (int i = 0; i < 6; i++)
        if (!fp_is_number(v[i]))
        {
            for (int j = 0; j < 6; j++)
                RValue_free(&v[j]);
            return false;
        }
    l = zero;
    t = zero;
    w = v[0];
    h = v[1];
    offx = ctx->scriptArgs[0];
    offy = ctx->scriptArgs[1];
    ll = snow_sub(snow_add(snow_sub(v[4], v[2]), one), offx);
    tt = snow_sub(snow_add(snow_sub(*i2, v[3]), one), offy);
    ww = snow_sub(snow_sub(snow_add(v[2], w), v[5]), one);
    hh = snow_sub(snow_sub(snow_add(v[3], h), *i3), one);
    if (snow_cmp(ll, zero) > 0) l = snow_add(l, ll);
    if (snow_cmp(tt, zero) > 0) t = snow_add(t, tt);
    if (snow_cmp(ww, zero) > 0) w = snow_sub(w, ww);
    if (snow_cmp(hh, zero) > 0) h = snow_sub(h, hh);
    w = border_round(ctx, w);
    h = border_round(ctx, h);
    l = border_round(ctx, l);
    t = border_round(ctx, t);
    Instance_setSelfVar(self, s_bv[0], l);
    Instance_setSelfVar(self, s_bv[1], t);
    Instance_setSelfVar(self, s_bv[2], w);
    Instance_setSelfVar(self, s_bv[3], h);
    Instance_setSelfVar(self, s_bv[4], offx);
    Instance_setSelfVar(self, s_bv[5], offy);
    Instance_setSelfVar(self, s_bv[6], ll);
    Instance_setSelfVar(self, s_bv[7], tt);
    Instance_setSelfVar(self, s_bv[8], ww);
    Instance_setSelfVar(self, s_bv[9], hh);
    if (snow_cmp(snow_add(w, offx), zero) > 0 &&
        snow_cmp(snow_add(h, offy), zero) > 0 && snow_cmp(l, w) < 0 &&
        snow_cmp(t, h) < 0)
    {
        RValue args[8], r;

        args[0] = VMBuiltins_getVariable(ctx, self, s_border_spr,
                                         "sprite_index", -1);
        args[1] = VMBuiltins_getVariable(ctx, self, s_border_img,
                                         "image_index", -1);
        args[2] = l;
        args[3] = t;
        args[4] = snow_add(snow_sub(w, l), offx);
        args[5] = snow_add(snow_sub(h, t), offy);
        args[6] = snow_sub(snow_add(v[2], l), offx);
        args[7] = snow_sub(snow_add(v[3], t), offy);
        r = vap_call(ctx, s_border_part, args, 8);
        RValue_free(&r);
    }
    return true;
}

static int32_t border_object(VMContext *ctx, const char *name)
{
    for (uint32_t i = 0; i < ctx->dataWin->objt.count; i++)
        if (ctx->dataWin->objt.objects[i].name != NULL &&
            strcmp(ctx->dataWin->objt.objects[i].name, name) == 0)
            return (int32_t) i;
    return -1;
}

static void border_init(VMContext *ctx)
{
    static const char *names[10] = { "l", "t", "w", "h", "offx", "offy",
                                      "ll", "tt", "ww", "hh" };
    int32_t code = fp_find_code(ctx, UT_BORDER_SCRIPT);

    s_border_code = -1;
    if (code < 0 || ctx->dataWin->code.entries[code].length != UT_BORDER_LENGTH)
        return;
    for (int i = 0; i < 10; i++)
        if ((s_bv[i] = vap_var(ctx, names[i])) < 0)
            return;
    s_border_lobj = border_object(ctx, "obj_lborder");
    s_border_robj = border_object(ctx, "obj_rborder");
    s_border_ideal = fp_var(ctx, "idealborder");
    s_border_sw = (int16_t) VMBuiltins_resolveBuiltinVarId("sprite_width");
    s_border_sh = (int16_t) VMBuiltins_resolveBuiltinVarId("sprite_height");
    s_border_spr = (int16_t) VMBuiltins_resolveBuiltinVarId("sprite_index");
    s_border_img = (int16_t) VMBuiltins_resolveBuiltinVarId("image_index");
    s_border_round = VM_findBuiltin(ctx, "round");
    s_border_part = VM_findBuiltin(ctx, "draw_sprite_part");
    if (s_border_lobj < 0 || s_border_robj < 0 || s_border_ideal < 0 ||
        s_border_sw == BUILTIN_VAR_UNKNOWN || s_border_sh == BUILTIN_VAR_UNKNOWN ||
        s_border_spr == BUILTIN_VAR_UNKNOWN ||
        s_border_img == BUILTIN_VAR_UNKNOWN || s_border_round == NULL ||
        s_border_part == NULL || s_wf_x == BUILTIN_VAR_UNKNOWN ||
        s_wf_y == BUILTIN_VAR_UNKNOWN)
        return;
    s_border_code = code;
    ut_log("UNDERTALE: fastpath battle-board border draw (native)\n");
}

/* ---- obj_iceteeth Draw ---------------------------------------------- */

/* Snowdin's ice teeth, a column every 5 px across the board, each frame:
 *     draw_set_color(c_white);
 *     for (i = 0; global.idealborder[0] + i * 5 < global.idealborder[1];
 *          i += 1) {
 *         toothyy[i] = y + sin(seed + i * factor) * 30;
 *         toothxx[i] += toothspeed;
 *         if (toothxx[i] > b[1]) toothxx[i] = b[0];
 *         if (toothxx[i] < b[0]) toothxx[i] = b[0];
 *         if (toothyy[i] > b[2])
 *             draw_line(toothxx[i], b[2], toothxx[i], toothyy[i]);
 *         if (toothyy[i] + toothdist < b[3])
 *             draw_line(toothxx[i], b[3], toothxx[i], toothyy[i] + toothdist);
 *         if (collision_line(toothxx[i], b[2], toothxx[i], toothyy[i] - 3,
 *                            obj_heart, 0, 1)) event_user(1);
 *         if (collision_line(toothxx[i], b[3], toothxx[i],
 *                            toothyy[i] + toothdist + 3, obj_heart, 0, 1))
 *             event_user(1);
 *     }
 *     toothdist -= vspeed * 2.15;
 *     if (toothspeed < 2.4) toothspeed += 0.08;
 * (b is global.idealborder.) About 250 interpreted ops a tooth, 13 ms a
 * frame on the iPod. The native makes the same calls with the VM's
 * arithmetic when both arrays are the instance's own and already hold a
 * number for every tooth; anything else goes to the interpreter. User
 * event 1 hurts the player and touches none of these values. */
#define UT_ICE_SCRIPT "gml_Object_obj_iceteeth_Draw_0"
#define UT_ICE_LENGTH 1180u
#define UT_ICE_MAX 1024

static int32_t s_ice_code = -1, s_ice_ideal, s_ice_i, s_ice_seed;
static int32_t s_ice_factor, s_ice_xx, s_ice_yy, s_ice_speed, s_ice_dist;
static int16_t s_ice_vspeed;
static BuiltinFunc s_ice_color, s_ice_sin, s_ice_line, s_ice_coll;
static BuiltinFunc s_ice_event;

/* The VM's Mul of two numbers. */
static RValue ice_mul(RValue a, RValue b)
{
    if (a.type == RVALUE_INT32 && b.type == RVALUE_INT32)
        return RValue_makeInt32((int32_t) ((uint32_t) a.int32 *
                                           (uint32_t) b.int32));
    return RValue_makeReal(RValue_toReal(a) * RValue_toReal(b));
}

/* An instance array the native may write in place, with a number in each
 * of its first n slots. */
static GMLArray *ice_array(Instance *self, int32_t var, int32_t n)
{
    RValue v = Instance_getSelfVar(self, var);
    GMLArray *arr;

    if (v.type != RVALUE_ARRAY || v.array == NULL)
        return NULL;
    arr = v.array;
    if (arr->refCount != 1 || arr->owner == NULL)
        return NULL;
    for (int32_t i = 0; i < n; i++)
    {
        RValue *slot = GMLArray_slot(arr, i);

        if (slot == NULL || !fp_is_number(*slot))
            return NULL;
    }
    return arr;
}

static void ice_line(VMContext *ctx, BuiltinFunc fn, RValue x0, RValue y0,
                     RValue x1, RValue y1, int32_t extra)
{
    RValue args[7], r;

    args[0] = x0;
    args[1] = y0;
    args[2] = x1;
    args[3] = y1;
    if (extra)
    {
        args[4] = RValue_makeInt32(744);
        args[5] = RValue_makeInt32(0);
        args[6] = RValue_makeInt32(1);
    }
    r = vap_call(ctx, fn, args, extra ? 7 : 4);
    if (extra && RValue_toBool(r))
    {
        RValue arg = RValue_makeInt32(1), e;

        e = vap_call(ctx, s_ice_event, &arg, 1);
        RValue_free(&e);
    }
    RValue_free(&r);
}

static bool ice_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    Instance *global = ctx->globalScopeInstance;
    RValue ideal, b[4], y, seed, factor, speed, dist, vspeed, i, r;
    GMLArray *xa, *ya;
    int32_t n = 0;

    *result = RValue_makeUndefined();
    if (self == NULL || global == NULL)
        return false;
    ideal = Instance_getSelfVar(global, s_ice_ideal);
    if (ideal.type != RVALUE_ARRAY || ideal.array == NULL)
        return false;
    for (int32_t k = 0; k < 4; k++)
    {
        RValue *slot = GMLArray_slot(ideal.array, k);

        if (slot == NULL || !fp_is_number(*slot))
            return false;
        b[k] = *slot;
    }
    seed = Instance_getSelfVar(self, s_ice_seed);
    factor = Instance_getSelfVar(self, s_ice_factor);
    speed = Instance_getSelfVar(self, s_ice_speed);
    dist = Instance_getSelfVar(self, s_ice_dist);
    if (!fp_is_number(seed) || !fp_is_number(factor) ||
        !fp_is_number(speed) || !fp_is_number(dist))
        return false;
    i = RValue_makeInt32(0);
    while (snow_cmp(snow_add(b[0], ice_mul(i, RValue_makeInt32(5))), b[1]) < 0)
    {
        if (++n > UT_ICE_MAX)
            return false;
        i = snow_add(i, RValue_makeInt32(1));
    }
    xa = ice_array(self, s_ice_xx, n);
    ya = ice_array(self, s_ice_yy, n);
    if (xa == NULL || ya == NULL || xa == ya)
        return false;
    y = VMBuiltins_getVariable(ctx, self, s_wf_y, "y", -1);
    if (!fp_is_number(y))
    {
        RValue_free(&y);
        return false;
    }

    r = RValue_makeInt32(16777215);
    r = vap_call(ctx, s_ice_color, &r, 1);
    RValue_free(&r);
    i = RValue_makeInt32(0);
    for (int32_t k = 0; k < n; k++)
    {
        RValue *xx = GMLArray_slot(xa, k), *yy = GMLArray_slot(ya, k);
        RValue s;

        Instance_setSelfVar(self, s_ice_i, i);
        s = snow_add(seed, ice_mul(i, factor));
        s = vap_call(ctx, s_ice_sin, &s, 1);
        RValue_free(yy);
        *yy = snow_add(y, ice_mul(s, RValue_makeInt32(30)));
        RValue_free(&s);
        *xx = snow_add(*xx, speed);
        if (snow_cmp(*xx, b[1]) > 0)
            *xx = b[0];
        if (snow_cmp(*xx, b[0]) < 0)
            *xx = b[0];
        if (snow_cmp(*yy, b[2]) > 0)
            ice_line(ctx, s_ice_line, *xx, b[2], *xx, *yy, 0);
        if (snow_cmp(snow_add(*yy, dist), b[3]) < 0)
            ice_line(ctx, s_ice_line, *xx, b[3], *xx, snow_add(*yy, dist), 0);
        ice_line(ctx, s_ice_coll, *xx, b[2], *xx,
                 snow_sub(*yy, RValue_makeInt32(3)), 1);
        ice_line(ctx, s_ice_coll, *xx, b[3], *xx,
                 snow_add(snow_add(*yy, dist), RValue_makeInt32(3)), 1);
        i = snow_add(i, RValue_makeInt32(1));
    }
    Instance_setSelfVar(self, s_ice_i, i);
    RValue_free(&y);

    vspeed = VMBuiltins_getVariable(ctx, self, s_ice_vspeed, "vspeed", -1);
    Instance_setSelfVar(self, s_ice_dist,
                        snow_sub(Instance_getSelfVar(self, s_ice_dist),
                                 ice_mul(vspeed,
                                         RValue_makeReal((GMLReal) 2.15))));
    RValue_free(&vspeed);
    speed = Instance_getSelfVar(self, s_ice_speed);
    if (snow_cmp(speed, RValue_makeReal((GMLReal) 2.4)) < 0)
        Instance_setSelfVar(self, s_ice_speed,
                            snow_add(speed, RValue_makeReal((GMLReal) 0.08)));
    return true;
}

static void ice_init(VMContext *ctx)
{
    int32_t code = fp_find_code(ctx, UT_ICE_SCRIPT);

    s_ice_code = -1;
    s_ice_ideal = fp_var(ctx, "idealborder");
    s_ice_i = vap_var(ctx, "i");
    s_ice_seed = vap_var(ctx, "seed");
    s_ice_factor = vap_var(ctx, "factor");
    s_ice_xx = vap_var(ctx, "toothxx");
    s_ice_yy = vap_var(ctx, "toothyy");
    s_ice_speed = vap_var(ctx, "toothspeed");
    s_ice_dist = vap_var(ctx, "toothdist");
    s_ice_vspeed = (int16_t) VMBuiltins_resolveBuiltinVarId("vspeed");
    s_ice_color = VM_findBuiltin(ctx, "draw_set_color");
    s_ice_sin = VM_findBuiltin(ctx, "sin");
    s_ice_line = VM_findBuiltin(ctx, "draw_line");
    s_ice_coll = VM_findBuiltin(ctx, "collision_line");
    s_ice_event = VM_findBuiltin(ctx, "event_user");
    if (code < 0 || ctx->dataWin->code.entries[code].length != UT_ICE_LENGTH ||
        s_ice_ideal < 0 || s_ice_i < 0 || s_ice_seed < 0 ||
        s_ice_factor < 0 || s_ice_xx < 0 || s_ice_yy < 0 ||
        s_ice_speed < 0 || s_ice_dist < 0 ||
        s_ice_vspeed == BUILTIN_VAR_UNKNOWN || s_ice_color == NULL ||
        s_ice_sin == NULL || s_ice_line == NULL || s_ice_coll == NULL ||
        s_ice_event == NULL || s_wf_y == BUILTIN_VAR_UNKNOWN)
        return;
    s_ice_code = code;
    ut_log("UNDERTALE: fastpath ice teeth (native)\n");
}

/* ---- control_update ------------------------------------------------- */

/* The game's three buttons, every frame from obj_time's Begin Step:
 *     for each of Z/Enter, X/Shift, C/Ctrl (b = 0, 1, 2):
 *         s = keyboard_check(k1) || keyboard_check(k2);
 *         if (global.osflavor >= 4)
 *             s = s || gamepad_button_check(0, global.button<b>);
 *         else if (obj_time.j_ch > 0)
 *             s = s || joystick_check_button(obj_time.j_ch, global.button<b>);
 *         global.control_new_state[b] = s;
 *     for (i = 0; i <= 2; i++) {
 *         global.control_pressed[i] = !control_state[i] && control_new_state[i];
 *         global.control_state[i] = control_new_state[i]; }
 * An || that is decided early leaves the int 1 and otherwise the last
 * check's bool, as the bytecode does, and the checks run in its order.
 * The native script writes the three arrays in place only when each is
 * the global's own (one reference, an owner) with slots 0 to 2, as a write
 * would leave them; anything else goes to the interpreter. */
#define UT_CTRL_SCRIPT "gml_Script_control_update"
#define UT_CTRL_LENGTH 948u

static int32_t s_ctrl_code = -1, s_ctrl_os, s_ctrl_btn[3], s_ctrl_new;
static int32_t s_ctrl_state, s_ctrl_pressed, s_ctrl_jch, s_ctrl_time;
static BuiltinFunc s_ctrl_kb, s_ctrl_pad, s_ctrl_joy;

static GMLArray *ctrl_array(Instance *global, int32_t var)
{
    RValue v = Instance_getSelfVar(global, var);

    if (v.type != RVALUE_ARRAY || v.array == NULL || v.array->refCount != 1 ||
        v.array->owner == NULL || GMLArray_slot(v.array, 2) == NULL)
        return NULL;
    return v.array;
}

/* A builtin's answer as the bytecode's Conv.v.b leaves it. */
static RValue ctrl_check(VMContext *ctx, BuiltinFunc fn, RValue a, RValue b,
                         int32_t count)
{
    RValue args[2] = { a, b }, r = vap_call(ctx, fn, args, count);
    bool on = RValue_toBool(r);

    RValue_free(&r);
    return RValue_makeBool(on);
}

static bool ctrl_native(VMContext *ctx, RValue *result)
{
    static const int32_t keys[3][2] = { { 90, 13 }, { 88, 16 }, { 67, 17 } };
    Instance *global = ctx->globalScopeInstance, *time = NULL;
    GMLArray *ns, *st, *pr;
    RValue os, jch = RValue_makeInt32(0), btn[3];

    *result = RValue_makeUndefined();
    if (global == NULL)
        return false;
    ns = ctrl_array(global, s_ctrl_new);
    st = ctrl_array(global, s_ctrl_state);
    pr = ctrl_array(global, s_ctrl_pressed);
    os = Instance_getSelfVar(global, s_ctrl_os);
    if (ns == NULL || st == NULL || pr == NULL || ns == st || ns == pr ||
        st == pr || !fp_is_number(os))
        return false;
    for (int b = 0; b < 3; b++)
    {
        btn[b] = Instance_getSelfVar(global, s_ctrl_btn[b]);
        if (!fp_is_number(btn[b]))
            return false;
    }
    if (snow_cmp(os, RValue_makeInt32(4)) < 0)
    {
        time = VM_findInstanceByTarget(ctx, s_ctrl_time);
        if (time == NULL)
            return false;
        jch = Instance_getSelfVar(time, s_ctrl_jch);
        if (!fp_is_number(jch))
            return false;
    }
    for (int b = 0; b < 3; b++)
    {
        RValue r = vap_call(ctx, s_ctrl_kb,
                            (RValue[]) { RValue_makeInt32(keys[b][0]) }, 1);
        RValue on;
        bool first = RValue_toBool(r);

        RValue_free(&r);
        on = first ? RValue_makeInt32(1)
                   : ctrl_check(ctx, s_ctrl_kb, RValue_makeInt32(keys[b][1]),
                                RValue_makeUndefined(), 1);
        if (time == NULL)
            on = RValue_toBool(on) ? RValue_makeInt32(1)
                                   : ctrl_check(ctx, s_ctrl_pad,
                                                RValue_makeInt32(0), btn[b], 2);
        else if (snow_cmp(jch, RValue_makeInt32(0)) > 0)
            on = RValue_toBool(on) ? RValue_makeInt32(1)
                                   : ctrl_check(ctx, s_ctrl_joy, jch, btn[b],
                                                2);
        RValue_free(GMLArray_slot(ns, b));
        *GMLArray_slot(ns, b) = on;
    }
    for (int i = 0; i < 3; i++)
    {
        RValue *s0 = GMLArray_slot(st, i), *n0 = GMLArray_slot(ns, i);

        RValue_free(GMLArray_slot(pr, i));
        *GMLArray_slot(pr, i) =
            !RValue_toBool(*s0) ? RValue_makeBool(RValue_toBool(*n0))
                                : RValue_makeInt32(0);
        RValue_free(s0);
        *s0 = *n0;
    }
    return true;
}

static void ctrl_init(VMContext *ctx)
{
    int32_t code = fp_find_code(ctx, UT_CTRL_SCRIPT);

    s_ctrl_code = -1;
    if (code < 0 || ctx->dataWin->code.entries[code].length != UT_CTRL_LENGTH)
        return;
    s_ctrl_kb = VM_findBuiltin(ctx, "keyboard_check");
    s_ctrl_pad = VM_findBuiltin(ctx, "gamepad_button_check");
    s_ctrl_joy = VM_findBuiltin(ctx, "joystick_check_button");
    s_ctrl_os = fp_var(ctx, "osflavor");
    s_ctrl_btn[0] = fp_var(ctx, "button0");
    s_ctrl_btn[1] = fp_var(ctx, "button1");
    s_ctrl_btn[2] = fp_var(ctx, "button2");
    s_ctrl_new = fp_var(ctx, "control_new_state");
    s_ctrl_state = fp_var(ctx, "control_state");
    s_ctrl_pressed = fp_var(ctx, "control_pressed");
    s_ctrl_jch = vap_var(ctx, "j_ch");
    s_ctrl_time = border_object(ctx, "obj_time");
    if (s_ctrl_kb == NULL || s_ctrl_pad == NULL || s_ctrl_joy == NULL ||
        s_ctrl_jch < 0 || s_ctrl_time < 0)
        return;
    s_ctrl_code = code;
    ut_log("UNDERTALE: fastpath control_update (native)\n");
}

/* ---- obj_hotlandsign Draw -------------------------------------------- */

/* The scrolling sign before Hotland: a box, the text strip, a 60 x 5 grid
 * of LED dots (300 draw_sprite calls) and three green borders. Same calls,
 * arguments and self-variable writes (i, g) as the compiled script. */
#define UT_SIGN_SCRIPT "gml_Object_obj_hotlandsign_Draw_0"
#define UT_SIGN_LENGTH 1064u

static int32_t s_sign_code = -1;
static int32_t s_sign_inactive, s_sign_xaround, s_sign_green, s_sign_g;
static BuiltinFunc s_sign_part_ext, s_sign_roundrect;

static void sign_border(VMContext *ctx, GMLReal x, GMLReal y, GMLReal green,
                        int lit, int k)
{
    RValue args[5], r;

    anti_call1(ctx, s_anti_color, RValue_makeInt32(32768));
    if (fp_cmp(green, lit) == 0)
        anti_call1(ctx, s_anti_color, RValue_makeInt32(65280));
    args[0] = RValue_makeReal(x - (GMLReal) (10 + k));
    args[1] = RValue_makeReal(y - (GMLReal) (10 + k));
    args[2] = RValue_makeReal(x + (GMLReal) (490 + k));
    args[3] = RValue_makeReal(y + (GMLReal) (50 + k));
    args[4] = RValue_makeInt32(1);
    /* The engine has no draw_roundrect, and the interpreter makes an
     * unknown function a no-op. */
    if (s_sign_roundrect == NULL)
        return;
    r = vap_call(ctx, s_sign_roundrect, args, 5);
    RValue_free(&r);
}

static bool sign_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    RValue inactive, xa, green;
    GMLReal x, y, i, g;

    *result = RValue_makeUndefined();
    if (self == NULL)
        return false;
    inactive = Instance_getSelfVar(self, s_sign_inactive);
    xa = Instance_getSelfVar(self, s_sign_xaround);
    green = Instance_getSelfVar(self, s_sign_green);
    if (!fp_is_number(inactive) || !fp_is_number(xa) || !fp_is_number(green))
        return false;
    x = vap_get(ctx, self, s_wf_x, "x");
    y = vap_get(ctx, self, s_wf_y, "y");

    anti_call1(ctx, s_anti_color, RValue_makeInt32(0));
    ofr_draw(ctx, self, RValue_makeReal(x - (GMLReal) 12),
             RValue_makeReal(y - (GMLReal) 12),
             RValue_makeReal(x + (GMLReal) 493),
             RValue_makeReal(y + (GMLReal) 52));
    for (int pass = 0; pass < 2; pass++)
    {
        RValue args[12], r;

        if (fp_cmp(RValue_toReal(inactive), pass) != 0)
            continue;
        args[0] = RValue_makeInt32(1963);
        args[1] = VMBuiltins_getVariable(ctx, self, s_lava_img, "image_index",
                                         -1);
        args[2] = RValue_makeReal((GMLReal) 0 - RValue_toReal(xa));
        args[3] = RValue_makeInt32(0);
        args[4] = RValue_makeInt32(60);
        args[5] = RValue_makeInt32(5);
        args[6] = RValue_makeReal(x);
        args[7] = RValue_makeReal(y);
        args[8] = RValue_makeInt32(8);
        args[9] = RValue_makeInt32(8);
        args[10] = RValue_makeInt32(255);
        args[11] = pass == 0 ? RValue_makeInt32(1)
                             : RValue_makeReal((GMLReal) 0.5);
        r = vap_call(ctx, s_sign_part_ext, args, 12);
        RValue_free(&r);
    }
    for (i = wf_counter(self, s_wf_i, true, 0); fp_cmp(i, 60) < 0;
         i = wf_counter(self, s_wf_i, false, i + (GMLReal) 1))
    {
        g = wf_counter(self, s_sign_g, true, 0);
        for (int n = 0; n < 5; n++)
        {
            wf_draw(ctx, 1964, 0, x + i * (GMLReal) 8, y + g * (GMLReal) 8);
            g = wf_counter(self, s_sign_g, false, g + (GMLReal) 1);
        }
    }
    sign_border(ctx, x, y, RValue_toReal(green), 1, 0);
    sign_border(ctx, x, y, RValue_toReal(green), 3, 1);
    sign_border(ctx, x, y, RValue_toReal(green), 5, 2);
    return true;
}

static void sign_init(VMContext *ctx)
{
    int32_t code = fp_find_code(ctx, UT_SIGN_SCRIPT);

    s_sign_code = -1;
    s_sign_part_ext = VM_findBuiltin(ctx, "draw_sprite_part_ext");
    s_sign_roundrect = VM_findBuiltin(ctx, "draw_roundrect");
    s_sign_inactive = vap_var(ctx, "inactive");
    s_sign_xaround = vap_var(ctx, "xaround");
    s_sign_green = vap_var(ctx, "greenbright");
    s_sign_g = vap_var(ctx, "g");
    if (code < 0 || ctx->dataWin->code.entries[code].length != UT_SIGN_LENGTH ||
        s_sign_part_ext == NULL || s_wf_draw_sprite == NULL || s_ofr_code < 0 || s_anti_color == NULL ||
        s_lava_img == BUILTIN_VAR_UNKNOWN)
        return;
    s_sign_code = code;
    ut_log("UNDERTALE: fastpath Hotland sign (native)\n");
}

/* ---- obj_hotlandparalava Draw ---------------------------------------- */

/* Hotland's lava floor: five rows of one sprite across the whole room,
 * each sliding at its own speed (the self array xx), the back two faded.
 * A wide room draws most of them outside the view; the native Draw makes
 * the same calls with the same arguments for the ones that can reach the
 * view and skips the rest, which draw nothing. xx, i and lastx end as the
 * script leaves them. */
#define UT_PLAVA_SCRIPT "gml_Object_obj_hotlandparalava_Draw_0"
#define UT_PLAVA_LENGTH 1644u
#define UT_PLAVA_SPRITE 1966

static int32_t s_plava_code = -1, s_plava_xx, s_plava_max, s_plava_lastx;
static int16_t s_plava_rw, s_plava_rh, s_plava_vx, s_plava_vy, s_plava_vw,
    s_plava_vh;
static BuiltinFunc s_plava_ext;

static bool plava_native(VMContext *ctx, RValue *result)
{
    static const GMLReal speed[5] = { 1.0f, 0.9f, 0.8f, 0.5f, 0.25f };
    static const int16_t lift[5] = { 20, 38, 54, 68, 80 };
    Instance *self = ctx->currentInstance;
    RValue xxv, xv, yv, wv, hv;
    RValue *slot[5];
    GMLArray *arr;
    const Sprite *spr;
    GMLReal maximum, rh, vx, vy, vw, vh, i = 0, lastx = 0;
    bool cull;

    *result = RValue_makeUndefined();
    if (self == NULL ||
        (uint32_t) UT_PLAVA_SPRITE >= ctx->dataWin->sprt.count)
        return false;
    xxv = Instance_getSelfVar(self, s_plava_xx);
    if (xxv.type != RVALUE_ARRAY || xxv.array == NULL ||
        xxv.array->refCount != 1)
        return false;
    arr = xxv.array;
    for (int k = 0; k < 5; k++)
    {
        slot[k] = GMLArray_slot(arr, k);
        if (slot[k] == NULL || !fp_is_number(*slot[k]))
            return false;
    }
    spr = &ctx->dataWin->sprt.sprites[UT_PLAVA_SPRITE];
    maximum = vap_get(ctx, self, s_plava_rw, "room_width") / (GMLReal) 20;
    Instance_setSelfVar(self, s_plava_max, RValue_makeReal(maximum));
    rh = vap_get(ctx, self, s_plava_rh, "room_height");
    xv = fg_get_at(ctx, self, s_plava_vx, "view_xview", 0);
    yv = fg_get_at(ctx, self, s_plava_vy, "view_yview", 0);
    wv = fg_get_at(ctx, self, s_plava_vw, "view_wview", 0);
    hv = fg_get_at(ctx, self, s_plava_vh, "view_hview", 0);
    vx = RValue_toReal(xv);
    vy = RValue_toReal(yv);
    vw = RValue_toReal(wv);
    vh = RValue_toReal(hv);
    RValue_free(&xv);
    RValue_free(&yv);
    RValue_free(&wv);
    RValue_free(&hv);
    cull = vw > 0 && vh > 0;

    for (int k = 4; k >= 0; k--)
    {
        GMLReal xx = RValue_toReal(*slot[k]) + speed[k];
        GMLReal y = rh - (GMLReal) lift[k];

        GMLReal first = 0;
        int32_t shown = 0;
        bool row = cull && spr->width == 20 && spr->originX == 0 &&
                   spr->originY == 0, ended = false;

        RValue_free(slot[k]);
        *slot[k] = RValue_makeReal(xx);
        /* The copies a row shows, when they are one unbroken run: they meet
         * edge to edge, so the run is one wide draw, the same pixels when
         * every copy rounds to the columns the first one does. */
        for (i = -1; row && fp_cmp(i, maximum + (GMLReal) 1) < 0;
             i = i + (GMLReal) 1)
        {
            GMLReal x = i * (GMLReal) 20 + xx;

            lastx = x;
            if (x + spr->width < vx - 2 || x > vx + vw + 2 ||
                y + spr->height < vy - 2 || y > vy + vh + 2)
            {
                ended = shown > 0;
                continue;
            }
            if (ended) row = false;
            if (shown++ == 0) first = x;
        }
        if (row && shown >= 2 &&
            SWRenderer_columnsSettled(ctx->runner->renderer, (float) first))
        {
            Renderer *rd = ctx->runner->renderer;
            float alpha = rd->drawAlpha;
            bool drew;

            if (k >= 3)
                rd->drawAlpha = (float) (k == 4 ? (GMLReal) 0.5
                                                : (GMLReal) 0.75);
            drew = SWRenderer_drawSpritePartRow(rd, UT_PLAVA_SPRITE, 0, 0, 20,
                                                20, (float) first, (float) y,
                                                shown);
            rd->drawAlpha = alpha;
            if (drew)
            {
                if (fp_cmp(xx, 20) >= 0)
                {
                    RValue_free(slot[k]);
                    *slot[k] = RValue_makeReal(xx - (GMLReal) 20);
                }
                continue;
            }
        }
        for (i = -1; fp_cmp(i, maximum + (GMLReal) 1) < 0; i = i + (GMLReal) 1)
        {
            GMLReal x = i * (GMLReal) 20 + xx;

            lastx = x;
            /* Outside the view by a pixel's margin: nothing to draw. */
            if (cull &&
                (x - spr->originX + spr->width < vx - 2 ||
                 x - spr->originX > vx + vw + 2 ||
                 y - spr->originY + spr->height < vy - 2 ||
                 y - spr->originY > vy + vh + 2))
                continue;
            if (k >= 3)
            {
                RValue args[9], r;

                args[0] = RValue_makeInt32(UT_PLAVA_SPRITE);
                args[1] = RValue_makeInt32(0);
                args[2] = RValue_makeReal(x);
                args[3] = RValue_makeReal(y);
                args[4] = RValue_makeInt32(1);
                args[5] = RValue_makeInt32(1);
                args[6] = RValue_makeInt32(0);
                args[7] = RValue_makeInt32(16777215);
                args[8] = RValue_makeReal(k == 4 ? (GMLReal) 0.5
                                                 : (GMLReal) 0.75);
                r = vap_call(ctx, s_plava_ext, args, 9);
                RValue_free(&r);
            }
            else
            {
                wf_draw(ctx, UT_PLAVA_SPRITE, 0, x, y);
            }
        }
        if (fp_cmp(xx, 20) >= 0)
        {
            RValue_free(slot[k]);
            *slot[k] = RValue_makeReal(xx - (GMLReal) 20);
        }
    }
    Instance_setSelfVar(self, s_wf_i, RValue_makeReal(i));
    Instance_setSelfVar(self, s_plava_lastx, RValue_makeReal(lastx));
    return true;
}

static void plava_init(VMContext *ctx)
{
    int32_t code = fp_find_code(ctx, UT_PLAVA_SCRIPT);

    s_plava_code = -1;
    s_plava_ext = VM_findBuiltin(ctx, "draw_sprite_ext");
    s_plava_xx = vap_var(ctx, "xx");
    s_plava_max = vap_var(ctx, "maximum");
    s_plava_lastx = vap_var(ctx, "lastx");
    s_plava_rw = (int16_t) VMBuiltins_resolveBuiltinVarId("room_width");
    s_plava_rh = (int16_t) VMBuiltins_resolveBuiltinVarId("room_height");
    s_plava_vx = (int16_t) VMBuiltins_resolveBuiltinVarId("view_xview");
    s_plava_vy = (int16_t) VMBuiltins_resolveBuiltinVarId("view_yview");
    s_plava_vw = (int16_t) VMBuiltins_resolveBuiltinVarId("view_wview");
    s_plava_vh = (int16_t) VMBuiltins_resolveBuiltinVarId("view_hview");
    if (code < 0 || ctx->dataWin->code.entries[code].length != UT_PLAVA_LENGTH ||
        s_plava_ext == NULL || s_wf_draw_sprite == NULL ||
        s_plava_rw == BUILTIN_VAR_UNKNOWN || s_plava_rh == BUILTIN_VAR_UNKNOWN ||
        s_plava_vx == BUILTIN_VAR_UNKNOWN || s_plava_vy == BUILTIN_VAR_UNKNOWN ||
        s_plava_vw == BUILTIN_VAR_UNKNOWN || s_plava_vh == BUILTIN_VAR_UNKNOWN)
        return;
    s_plava_code = code;
    ut_log("UNDERTALE: fastpath Hotland lava floor (native)\n");
}

/* ---- obj_pollener Draw ---------------------------------------------- */

/* Waterfall's drifting pollen: a hundred specks in self arrays, each
 * fading in and out as it drifts, drawn as a circle, and respawned with
 * five random() calls when it has faded. The native Draw does the same
 * arithmetic and calls in the same order, and skips the alpha and circle
 * of a speck outside the view, which draws nothing. */
#define UT_POLLEN_SCRIPT "gml_Object_obj_pollener_Draw_0"
#define UT_POLLEN_LENGTH 940u
#define UT_POLLEN_COUNT 100

enum { PL_ALPHA, PL_TRUE, PL_X, PL_Y, PL_SIZE, PL_HS, PL_VS, PL_N };
static const char *const s_pollen_names[PL_N] = {
    "pollenalpha", "truepollenalpha", "pollenx", "polleny", "pollensize",
    "pollenhspeed", "pollenvspeed" };
static int32_t s_pollen_code = -1, s_pollen_var[PL_N];
static BuiltinFunc s_pollen_prec, s_pollen_alpha;

static void pollen_call1(VMContext *ctx, BuiltinFunc f, RValue a)
{
    RValue r = vap_call(ctx, f, &a, 1);

    RValue_free(&r);
}

static void pollen_set(RValue *slot, RValue v)
{
    RValue_free(slot);
    *slot = v;
}

static bool pollen_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    GMLArray *arr[PL_N];
    RValue xv, yv, wv, hv, rw, rh, args[4], r;
    GMLReal vx, vy, vw, vh;
    bool cull;

    *result = RValue_makeUndefined();
    if (self == NULL)
        return false;
    for (int k = 0; k < PL_N; k++)
    {
        RValue v = Instance_getSelfVar(self, s_pollen_var[k]);

        if (v.type != RVALUE_ARRAY || v.array == NULL ||
            v.array->refCount != 1)
            return false;
        arr[k] = v.array;
        for (int32_t i = 0; i < UT_POLLEN_COUNT; i++)
        {
            RValue *slot = GMLArray_slot(arr[k], i);

            if (slot == NULL || (k != PL_TRUE && !fp_is_number(*slot)))
                return false;
        }
    }
    pollen_call1(ctx, s_pollen_prec, RValue_makeInt32(0));
    pollen_call1(ctx, s_b_draw_set_color, RValue_makeInt32(65535));
    xv = fg_get_at(ctx, self, s_plava_vx, "view_xview", 0);
    yv = fg_get_at(ctx, self, s_plava_vy, "view_yview", 0);
    wv = fg_get_at(ctx, self, s_plava_vw, "view_wview", 0);
    hv = fg_get_at(ctx, self, s_plava_vh, "view_hview", 0);
    vx = RValue_toReal(xv);
    vy = RValue_toReal(yv);
    vw = RValue_toReal(wv);
    vh = RValue_toReal(hv);
    RValue_free(&xv);
    RValue_free(&yv);
    RValue_free(&wv);
    RValue_free(&hv);
    cull = vw > 0 && vh > 0;

    for (int32_t i = 0; i < UT_POLLEN_COUNT; i++)
    {
        RValue *a = GMLArray_slot(arr[PL_ALPHA], i);
        RValue *t = GMLArray_slot(arr[PL_TRUE], i);
        RValue *x = GMLArray_slot(arr[PL_X], i);
        RValue *y = GMLArray_slot(arr[PL_Y], i);
        RValue *sz = GMLArray_slot(arr[PL_SIZE], i);
        RValue *hs = GMLArray_slot(arr[PL_HS], i);
        RValue *vs = GMLArray_slot(arr[PL_VS], i);
        GMLReal av = RValue_toReal(*a) + (GMLReal) 0.03;
        GMLReal tv, cx, cy, cr;

        pollen_set(a, RValue_makeReal(av));
        tv = av;
        if (fp_cmp(av, 2) >= 0)
            tv = (GMLReal) 4 - av;
        pollen_set(t, RValue_makeReal(tv));
        pollen_set(x, RValue_makeReal(RValue_toReal(*x) +
                                      RValue_toReal(*hs) * tv / (GMLReal) 4));
        pollen_set(y, RValue_makeReal(RValue_toReal(*y) +
                                      RValue_toReal(*vs) * tv / (GMLReal) 4));
        if (fp_cmp(tv, 0) <= 0)
        {
            rw = VMBuiltins_getVariable(ctx, self, s_plava_rw, "room_width", -1);
            pollen_set(x, vap_call(ctx, s_b_random, &rw, 1));
            RValue_free(&rw);
            rh = VMBuiltins_getVariable(ctx, self, s_plava_rh, "room_height", -1);
            pollen_set(y, vap_call(ctx, s_b_random, &rh, 1));
            RValue_free(&rh);
            r = snow_call1(ctx, s_b_random, RValue_makeInt32(3));
            pollen_set(sz, snow_add(r, RValue_makeInt32(1)));
            RValue_free(&r);
            r = snow_call1(ctx, s_b_random, RValue_makeInt32(2));
            pollen_set(hs, snow_sub(r, RValue_makeInt32(1)));
            RValue_free(&r);
            r = snow_call1(ctx, s_b_random, RValue_makeInt32(2));
            pollen_set(vs, snow_sub(r, RValue_makeInt32(1)));
            RValue_free(&r);
            pollen_set(a, RValue_makeInt32(0));
        }
        cx = RValue_toReal(*x);
        cy = RValue_toReal(*y);
        cr = RValue_toReal(*sz);
        /* Outside the view by more than the radius and a pixel's offset. */
        if (cull && cr >= 0 && cr <= 8 &&
            (cx + cr + 2 < vx || cx - cr - 2 > vx + vw ||
             cy + cr + 2 < vy || cy - cr - 2 > vy + vh))
            continue;
        pollen_call1(ctx, s_pollen_alpha, *t);
        args[0] = *x;
        args[1] = *y;
        args[2] = *sz;
        args[3] = RValue_makeInt32(0);
        r = snow_draw_circle(ctx, args);
        RValue_free(&r);
    }
    Instance_setSelfVar(self, s_wf_i, RValue_makeInt32(UT_POLLEN_COUNT));
    pollen_call1(ctx, s_pollen_alpha, RValue_makeInt32(1));
    return true;
}

static void pollen_init(VMContext *ctx)
{
    int32_t code = fp_find_code(ctx, UT_POLLEN_SCRIPT);

    s_pollen_code = -1;
    s_pollen_prec = VM_findBuiltin(ctx, "draw_set_circle_precision");
    s_pollen_alpha = VM_findBuiltin(ctx, "draw_set_alpha");
    for (int k = 0; k < PL_N; k++)
        s_pollen_var[k] = vap_var(ctx, s_pollen_names[k]);
    if (code < 0 ||
        ctx->dataWin->code.entries[code].length != UT_POLLEN_LENGTH ||
        s_pollen_prec == NULL || s_pollen_alpha == NULL ||
        s_b_draw_circle == NULL || s_b_draw_set_color == NULL ||
        s_b_random == NULL || s_plava_code < 0)
        return;
    s_pollen_code = code;
    ut_log("UNDERTALE: fastpath pollen (native)\n");
}

/* ---- obj_conveyor_parent Draw ---------------------------------------- */

/* Hotland's conveyor belts: each draws its sprite on a grid of 20-pixel
 * cells, image_xscale across and image_yscale down, and a room has dozens
 * of them, most out of view. The native Draw makes the same
 * draw_sprite_ext calls with the same arguments for the cells that can
 * reach the view and skips the rest, which draw nothing. */
#define UT_CONV_SCRIPT "gml_Object_obj_conveyor_parent_Draw_0"
#define UT_CONV_LENGTH 256u

static int32_t s_conv_code = -1;
static int16_t s_conv_alpha, s_conv_spr, s_conv_img;

static bool conv_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    RValue spr, img, alpha, xv, yv, wv, hv;
    GMLReal xs, ys, x, y, vx, vy, vw, vh, ox = 0, oy = 0, sw = 0, sh = 0;
    int32_t ispr;
    bool cull;

    *result = RValue_makeUndefined();
    if (self == NULL)
        return false;
    spr = VMBuiltins_getVariable(ctx, self, s_conv_spr, "sprite_index", -1);
    ispr = RValue_toInt32(spr);
    xv = fg_get_at(ctx, self, s_plava_vx, "view_xview", 0);
    yv = fg_get_at(ctx, self, s_plava_vy, "view_yview", 0);
    wv = fg_get_at(ctx, self, s_plava_vw, "view_wview", 0);
    hv = fg_get_at(ctx, self, s_plava_vh, "view_hview", 0);
    vx = RValue_toReal(xv);
    vy = RValue_toReal(yv);
    vw = RValue_toReal(wv);
    vh = RValue_toReal(hv);
    RValue_free(&xv);
    RValue_free(&yv);
    RValue_free(&wv);
    RValue_free(&hv);
    cull = vw > 0 && vh > 0 && ispr >= 0 &&
           (uint32_t) ispr < ctx->dataWin->sprt.count;
    if (cull)
    {
        const Sprite *sp = &ctx->dataWin->sprt.sprites[ispr];

        ox = (GMLReal) sp->originX;
        oy = (GMLReal) sp->originY;
        sw = (GMLReal) sp->width;
        sh = (GMLReal) sp->height;
    }
    img = VMBuiltins_getVariable(ctx, self, s_conv_img, "image_index", -1);
    alpha = VMBuiltins_getVariable(ctx, self, s_conv_alpha, "image_alpha", -1);
    xs = vap_get(ctx, self, s_wf_xscale, "image_xscale");
    ys = vap_get(ctx, self, s_wf_yscale, "image_yscale");
    x = vap_get(ctx, self, s_wf_x, "x");
    y = vap_get(ctx, self, s_wf_y, "y");
    for (int32_t i = 0; fp_cmp((GMLReal) i, ys) < 0; i++)
    {
        GMLReal dy = y + (GMLReal) (i * 20);

        for (int32_t j = 0; fp_cmp((GMLReal) j, xs) < 0; j++)
        {
            GMLReal dx = x + (GMLReal) (j * 20);
            RValue args[9], r;

            if (cull && (dx - ox + sw < vx - 2 || dx - ox > vx + vw + 2 ||
                         dy - oy + sh < vy - 2 || dy - oy > vy + vh + 2))
                continue;
            args[0] = spr;
            args[1] = img;
            args[2] = RValue_makeReal(dx);
            args[3] = RValue_makeReal(dy);
            args[4] = RValue_makeInt32(1);
            args[5] = RValue_makeInt32(1);
            args[6] = RValue_makeInt32(0);
            args[7] = RValue_makeInt32(16777215);
            args[8] = alpha;
            r = s_fg_draw_sprite_ext(ctx, args, 9);
            RValue_free(&r);
        }
    }
    RValue_free(&spr);
    RValue_free(&img);
    RValue_free(&alpha);
    return true;
}

static void conv_init(VMContext *ctx)
{
    int32_t code = fp_find_code(ctx, UT_CONV_SCRIPT);

    s_conv_code = -1;
    s_conv_alpha = (int16_t) VMBuiltins_resolveBuiltinVarId("image_alpha");
    s_conv_spr = (int16_t) VMBuiltins_resolveBuiltinVarId("sprite_index");
    s_conv_img = (int16_t) VMBuiltins_resolveBuiltinVarId("image_index");
    if (code < 0 || ctx->dataWin->code.entries[code].length != UT_CONV_LENGTH ||
        s_fg_draw_sprite_ext == NULL || s_plava_code < 0 ||
        s_conv_alpha == BUILTIN_VAR_UNKNOWN ||
        s_conv_spr == BUILTIN_VAR_UNKNOWN || s_conv_img == BUILTIN_VAR_UNKNOWN)
        return;
    s_conv_code = code;
    ut_log("UNDERTALE: fastpath conveyor belts (native)\n");
}

/* ---- obj_cogsmall Draw ---------------------------------------------- */

/* Hotland's small cogs: each turns its siner, then draws a ring of circles
 * and a sprite. A cog wholly outside the view draws nothing, so for one
 * the native Draw does only the rest, the same: siner, the circle
 * precision, the colour and the counter i as the loop leaves them. A cog
 * that can reach the view goes to the interpreter. */
#define UT_COG_SCRIPT "gml_Object_obj_cogsmall_Draw_0"
#define UT_COG_LENGTH 1068u
#define UT_COG_BIG_SPRITE 976

static int32_t s_cog_code = -1, s_cog_ck, s_cog_cogno, s_cog_offx, s_cog_offy;
static int32_t s_cog_siner_var;
static BuiltinFunc s_cog_prec;

/* The box a sprite covers drawn at (x, y) at scale (sx, sy). */
static void cog_sprite_box(VMContext *ctx, int32_t spr, GMLReal x, GMLReal y,
                           GMLReal sx, GMLReal sy, GMLReal box[4], bool *ok)
{
    const Sprite *sp;
    GMLReal a, b;

    if (spr < 0 || (uint32_t) spr >= ctx->dataWin->sprt.count)
    {
        *ok = false;
        return;
    }
    sp = &ctx->dataWin->sprt.sprites[spr];
    a = x - (GMLReal) sp->originX * sx;
    b = a + (GMLReal) sp->width * sx;
    box[0] = a < b ? a : b;
    box[2] = a < b ? b : a;
    a = y - (GMLReal) sp->originY * sy;
    b = a + (GMLReal) sp->height * sy;
    box[1] = a < b ? a : b;
    box[3] = a < b ? b : a;
}

static bool cog_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    RValue ck, siner, cogno, offx, offy, spr, xv, yv, wv, hv, r;
    GMLReal x, y, xs, ys, vx, vy, vw, vh, rx, ry, box[4];
    bool ok = true;
    int32_t n;

    *result = RValue_makeUndefined();
    if (self == NULL)
        return false;
    ck = Instance_getSelfVar(self, s_cog_ck);
    siner = Instance_getSelfVar(self, s_cog_siner_var);
    cogno = Instance_getSelfVar(self, s_cog_cogno);
    offx = Instance_getSelfVar(self, s_cog_offx);
    offy = Instance_getSelfVar(self, s_cog_offy);
    if (!fp_is_number(ck) || !fp_is_number(siner) || !fp_is_number(cogno) ||
        !fp_is_number(offx) || !fp_is_number(offy))
        return false;
    xv = fg_get_at(ctx, self, s_plava_vx, "view_xview", 0);
    yv = fg_get_at(ctx, self, s_plava_vy, "view_yview", 0);
    wv = fg_get_at(ctx, self, s_plava_vw, "view_wview", 0);
    hv = fg_get_at(ctx, self, s_plava_vh, "view_hview", 0);
    vx = RValue_toReal(xv);
    vy = RValue_toReal(yv);
    vw = RValue_toReal(wv);
    vh = RValue_toReal(hv);
    RValue_free(&xv);
    RValue_free(&yv);
    RValue_free(&wv);
    RValue_free(&hv);
    if (!(vw > 0 && vh > 0))
        return false;
    x = vap_get(ctx, self, s_wf_x, "x");
    y = vap_get(ctx, self, s_wf_y, "y");
    xs = vap_get(ctx, self, s_wf_xscale, "image_xscale");
    ys = vap_get(ctx, self, s_wf_yscale, "image_yscale");
    /* The circles: within 0.4 + 8 of the centre on each axis, at its
     * scale, with a radius of 2 * xscale. */
    rx = (GMLReal) 10.4 * GMLReal_fabs(xs) + 1;
    ry = (GMLReal) 8.4 * GMLReal_fabs(ys) + (GMLReal) 2 * GMLReal_fabs(xs) + 1;
    if (!(x + rx < vx - 2 || x - rx > vx + vw + 2 ||
          y + ry < vy - 2 || y - ry > vy + vh + 2))
        return false;
    spr = VMBuiltins_getVariable(ctx, self, s_conv_spr, "sprite_index", -1);
    if (fp_cmp(xs, 2) < 0)
        cog_sprite_box(ctx, RValue_toInt32(spr), x + RValue_toReal(offx),
                       y + RValue_toReal(offy), xs, ys, box, &ok);
    else
        cog_sprite_box(ctx, UT_COG_BIG_SPRITE, x + RValue_toReal(offx),
                       y + RValue_toReal(offy), xs / (GMLReal) 2,
                       ys / (GMLReal) 2, box, &ok);
    RValue_free(&spr);
    if (!ok || !(box[2] < vx - 2 || box[0] > vx + vw + 2 ||
                 box[3] < vy - 2 || box[1] > vy + vh + 2))
        return false;

    if (fp_cmp(RValue_toReal(ck), 0) == 0)
        Instance_setSelfVar(self, s_cog_siner_var,
                            snow_add(siner, RValue_makeInt32(6)));
    else if (fp_cmp(RValue_toReal(ck), 1) == 0)
        Instance_setSelfVar(self, s_cog_siner_var,
                            snow_sub(siner, RValue_makeInt32(6)));
    r = snow_call1(ctx, s_cog_prec,
                   RValue_makeInt32(fp_cmp(xs, 2) >= 0 ? 8 : 4));
    RValue_free(&r);
    for (n = 0; fp_cmp((GMLReal) n, RValue_toReal(cogno)) < 0; n++)
        if (n == 0)
        {
            r = snow_call1(ctx, s_b_draw_set_color, RValue_makeInt32(128));
            RValue_free(&r);
        }
    Instance_setSelfVar(self, s_wf_i, RValue_makeInt32(n));
    return true;
}

static void cog_init(VMContext *ctx)
{
    int32_t code = fp_find_code(ctx, UT_COG_SCRIPT);

    s_cog_code = -1;
    s_cog_prec = VM_findBuiltin(ctx, "draw_set_circle_precision");
    s_cog_ck = vap_var(ctx, "ck");
    s_cog_siner_var = vap_var(ctx, "siner");
    s_cog_cogno = vap_var(ctx, "cogno");
    s_cog_offx = vap_var(ctx, "offx");
    s_cog_offy = vap_var(ctx, "offy");
    if (code < 0 || ctx->dataWin->code.entries[code].length != UT_COG_LENGTH ||
        s_conv_code < 0 || s_cog_prec == NULL || s_b_draw_set_color == NULL ||
        ctx->dataWin->sprt.count <= UT_COG_BIG_SPRITE)
        return;
    s_cog_code = code;
    ut_log("UNDERTALE: fastpath small cogs out of view (native)\n");
}

/* ---- obj_hotland_bottomedge, obj_hotland_rededge Draw --------------- */

/* Hotland's ledge edges: each draws a row (bottom) or a column (red) of
 * edge sprites, and a room has dozens. The bottom edge's Draw is native,
 * the same draw_sprite calls with the same arguments, those out of view
 * left out. For a red edge wholly outside the view, which draws nothing,
 * the native Draw does only the rest the same way, siner and the counter
 * i; one that can reach the view goes to the interpreter. */
#define UT_BEDGE_SCRIPT "gml_Object_obj_hotland_bottomedge_Draw_0"
#define UT_BEDGE_LENGTH 740u
#define UT_BEDGE_ROOM 171
#define UT_BEDGE_STRIP 978
#define UT_REDGE_SCRIPT "gml_Object_obj_hotland_rededge_Draw_0"
#define UT_REDGE_LENGTH 400u
#define UT_REDGE_SPRITE 982

static int32_t s_bedge_code = -1, s_redge_code = -1;
static int16_t s_edge_room;
static GMLReal s_bedge_reach;

/* How far a sprite drawn at a point at scale 1 can reach from it. */
static bool edge_reach(VMContext *ctx, int32_t spr, GMLReal *out)
{
    const Sprite *sp;
    int32_t a, b;

    if (spr < 0 || (uint32_t) spr >= ctx->dataWin->sprt.count)
        return false;
    sp = &ctx->dataWin->sprt.sprites[spr];
    a = (sp->originX < 0 ? -sp->originX : sp->originX) + (int32_t) sp->width;
    b = (sp->originY < 0 ? -sp->originY : sp->originY) + (int32_t) sp->height;
    *out = (GMLReal) (a > b ? a : b) + 2;
    return true;
}

static bool edge_view(VMContext *ctx, Instance *self, GMLReal v[4])
{
    RValue r[4];

    r[0] = fg_get_at(ctx, self, s_plava_vx, "view_xview", 0);
    r[1] = fg_get_at(ctx, self, s_plava_vy, "view_yview", 0);
    r[2] = fg_get_at(ctx, self, s_plava_vw, "view_wview", 0);
    r[3] = fg_get_at(ctx, self, s_plava_vh, "view_hview", 0);
    for (int k = 0; k < 4; k++)
    {
        v[k] = RValue_toReal(r[k]);
        RValue_free(&r[k]);
    }
    return v[2] > 0 && v[3] > 0;
}

/* Whether [x0, x1] x [y0, y1] lies outside the view v. */
static bool edge_outside(const GMLReal v[4], GMLReal x0, GMLReal y0,
                         GMLReal x1, GMLReal y1)
{
    return x1 < v[0] || x0 > v[0] + v[2] || y1 < v[1] || y0 > v[1] + v[3];
}

/* draw_sprite(spr, sub, x, y) unless it is out of view by its reach. */
static void bedge_draw(VMContext *ctx, const GMLReal v[4], int32_t spr,
                       GMLReal sub, GMLReal x, GMLReal y)
{
    if (edge_outside(v, x - s_bedge_reach, y - s_bedge_reach,
                     x + s_bedge_reach, y + s_bedge_reach))
        return;
    wf_draw(ctx, spr, sub, x, y);
}

/* The bottom edge's whole Draw: the same draw_sprite calls with the same
 * arguments, those out of view left out. */
static bool bedge_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    RValue siner;
    GMLReal v[4], x, y, xs, sub;
    int32_t n;

    *result = RValue_makeUndefined();
    if (self == NULL)
        return false;
    siner = Instance_getSelfVar(self, s_cog_siner_var);
    if (!fp_is_number(siner) || !edge_view(ctx, self, v))
        return false;
    x = vap_get(ctx, self, s_wf_x, "x");
    y = vap_get(ctx, self, s_wf_y, "y");
    xs = vap_get(ctx, self, s_wf_xscale, "image_xscale");
    siner = snow_add(siner, RValue_makeInt32(1));
    Instance_setSelfVar(self, s_cog_siner_var, siner);
    sub = RValue_toReal(siner) / (GMLReal) 2;
    if (fp_cmp(xs, 0) >= 0)
    {
        RValue r;

        for (n = 0; fp_cmp((GMLReal) n, xs) < 0; n++)
        {
            Instance_setSelfVar(self, s_wf_i, RValue_makeInt32(n));
            if (n == 0)
                bedge_draw(ctx, v, 980, sub, x, y);
            else if (fp_cmp((GMLReal) n, xs - (GMLReal) 1) == 0)
                bedge_draw(ctx, v, 983, sub, x + (GMLReal) (n * 20), y);
            else
                bedge_draw(ctx, v, 979, sub, x + (GMLReal) (n * 20), y);
        }
        Instance_setSelfVar(self, s_wf_i, RValue_makeInt32(n));
        r = snow_call1(ctx, s_b_draw_set_color, RValue_makeInt32(0));
        RValue_free(&r);
        /* One room stretches a strip under its edges. */
        if (fp_cmp(vap_get(ctx, self, s_edge_room, "room"), UT_BEDGE_ROOM) == 0)
        {
            RValue args[9];

            args[0] = RValue_makeInt32(UT_BEDGE_STRIP);
            args[1] = RValue_makeInt32(0);
            args[2] = RValue_makeReal(x);
            args[3] = RValue_makeReal(y + (GMLReal) 19);
            args[4] = RValue_makeReal((GMLReal) 20 * xs);
            args[5] = RValue_makeInt32(1);
            args[6] = RValue_makeInt32(0);
            args[7] = RValue_makeInt32(16777215);
            args[8] = RValue_makeInt32(1);
            r = vap_call(ctx, s_fg_draw_sprite_ext, args, 9);
            RValue_free(&r);
        }
    }
    else
    {
        bedge_draw(ctx, v, 983, sub, x - (GMLReal) 20, y);
        for (n = 1; fp_cmp((GMLReal) n, -xs) < 0; n++)
        {
            Instance_setSelfVar(self, s_wf_i, RValue_makeInt32(n));
            bedge_draw(ctx, v, 979, sub, (x - (GMLReal) (n * 20)) - (GMLReal) 20,
                       y);
        }
        Instance_setSelfVar(self, s_wf_i, RValue_makeInt32(n));
    }
    return true;
}

static bool redge_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    RValue siner, spr;
    GMLReal v[4], x, y, ys, reach, own;
    int32_t n;

    *result = RValue_makeUndefined();
    if (self == NULL)
        return false;
    siner = Instance_getSelfVar(self, s_cog_siner_var);
    if (!fp_is_number(siner) || !edge_view(ctx, self, v) ||
        !edge_reach(ctx, UT_REDGE_SPRITE, &reach))
        return false;
    spr = VMBuiltins_getVariable(ctx, self, s_conv_spr, "sprite_index", -1);
    n = RValue_toInt32(spr);
    RValue_free(&spr);
    if (!edge_reach(ctx, n, &own))
        return false;
    if (own > reach)
        reach = own;
    x = vap_get(ctx, self, s_wf_x, "x");
    y = vap_get(ctx, self, s_wf_y, "y");
    ys = vap_get(ctx, self, s_wf_yscale, "image_yscale");
    if (!edge_outside(v, x - reach, y - reach, x + reach,
                      y + (GMLReal) 40 * GMLReal_fabs(ys) + reach))
        return false;
    Instance_setSelfVar(self, s_cog_siner_var,
                        snow_add(siner, RValue_makeInt32(1)));
    for (n = 0; fp_cmp((GMLReal) n, ys) < 0; n++)
        ;
    Instance_setSelfVar(self, s_wf_i, RValue_makeInt32(n));
    return true;
}

static void edge_init(VMContext *ctx)
{
    int32_t bcode = fp_find_code(ctx, UT_BEDGE_SCRIPT);
    int32_t rcode = fp_find_code(ctx, UT_REDGE_SCRIPT);
    static const int32_t bspr[3] = { 979, 980, 983 };
    GMLReal reach;

    s_bedge_code = s_redge_code = -1;
    s_edge_room = (int16_t) VMBuiltins_resolveBuiltinVarId("room");
    if (s_cog_code < 0 || s_edge_room == BUILTIN_VAR_UNKNOWN)
        return;
    s_bedge_reach = 0;
    for (int k = 0; k < 3; k++)
    {
        if (!edge_reach(ctx, bspr[k], &reach))
            return;
        if (reach > s_bedge_reach)
            s_bedge_reach = reach;
    }
    if (bcode >= 0 && ctx->dataWin->code.entries[bcode].length == UT_BEDGE_LENGTH)
        s_bedge_code = bcode;
    if (rcode >= 0 && ctx->dataWin->code.entries[rcode].length == UT_REDGE_LENGTH)
        s_redge_code = rcode;
    ut_log("UNDERTALE: fastpath Hotland edges out of view (native)\n");
}

/* ---- scr_waver_height_bg ------------------------------------------- */

/* CORE's backgrounds: the room background drawn a row at a time, each row
 * shifted by a sine whose size c shrinks by 0.1 a row, so after ten rows it
 * is all but nothing and the rows land at the same x. The native script
 * does the same arithmetic and leaves a, b, c and i as the script does; it
 * draws rows that land at the same x one after another as one draw of the
 * same part, which samples the same texels, and leaves out those out of
 * view. Rows do not overlap, so their order does not matter. */
#define UT_WAVER_SCRIPT "gml_Script_scr_waver_height_bg"
#define UT_WAVER_LENGTH 432u

static int32_t s_waver_code = -1, s_waver_a, s_waver_b, s_waver_c;
static int16_t s_waver_bh, s_waver_bw, s_waver_bi;

struct waver_rows
{
    VMContext *ctx;
    int32_t tpag, width, top, count;
    float x, y, alpha;
    GMLReal v[4];
    bool cull;
};

static void waver_flush(struct waver_rows *w)
{
    Renderer *rd = w->ctx->runner->renderer;
    float y = w->y + (float) w->top;

    if (w->count > 0 &&
        !(w->cull && ((GMLReal) y + (GMLReal) w->count < w->v[1] - 2 ||
                      (GMLReal) y > w->v[1] + w->v[3] + 2 ||
                      (GMLReal) w->x + (GMLReal) w->width < w->v[0] - 2 ||
                      (GMLReal) w->x > w->v[0] + w->v[2] + 2)))
        rd->vtable->drawSpritePart(rd, w->tpag, 0, w->top, w->width, w->count,
                                   w->x, y, 1.0f, 1.0f, 0.0f, 0.0f, 0.0f,
                                   0xFFFFFFu, w->alpha);
    w->count = 0;
}

static bool waver_native(VMContext *ctx, RValue *result)
{
    Instance *self = ctx->currentInstance;
    RValue av, bv, cv, iv, bh, bw, bi, al;
    GMLReal x, y;
    struct waver_rows w;

    *result = RValue_makeUndefined();
    if (self == NULL || ctx->runner == NULL || ctx->runner->renderer == NULL)
        return false;
    av = Instance_getSelfVar(self, s_waver_a);
    bv = VMBuiltins_getVariable(ctx, self, s_lava_arg0, "argument0", -1);
    cv = VMBuiltins_getVariable(ctx, self, s_lava_arg1, "argument1", -1);
    bh = fg_get_at(ctx, self, s_waver_bh, "background_height", 0);
    bw = fg_get_at(ctx, self, s_waver_bw, "background_width", 0);
    bi = fg_get_at(ctx, self, s_waver_bi, "background_index", 0);
    if (!fp_is_number(av) || !fp_is_number(bv) || !fp_is_number(cv) ||
        !fp_is_number(bh) || !fp_is_number(bw) || !fp_is_number(bi))
    {
        RValue_free(&bv);
        RValue_free(&cv);
        RValue_free(&bh);
        RValue_free(&bw);
        RValue_free(&bi);
        return false;
    }
    w.ctx = ctx;
    w.tpag = Renderer_resolveBackgroundTPAGIndex(ctx->dataWin,
                                                 RValue_toInt32(bi));
    w.width = RValue_toInt32(bw);
    w.count = 0;
    al = VMBuiltins_getVariable(ctx, self, s_conv_alpha, "image_alpha", -1);
    w.alpha = (float) RValue_toReal(al);
    RValue_free(&al);
    x = vap_get(ctx, self, s_wf_x, "x");
    y = vap_get(ctx, self, s_wf_y, "y");
    w.y = (float) y;
    w.cull = edge_view(ctx, self, w.v);
    av = snow_add(av, RValue_makeInt32(1));
    iv = bh;
    while (fp_cmp(RValue_toReal(iv), 0) > 0)
    {
        GMLReal xx;
        int32_t top = RValue_toInt32(iv);

        av = snow_add(av, RValue_makeInt32(1));
        if (fp_cmp(RValue_toReal(cv), 0) > 0)
            cv = RValue_makeReal(RValue_toReal(cv) - (GMLReal) 0.1);
        if (fp_cmp(RValue_toReal(cv), 0) < 0)
            cv = RValue_makeReal(RValue_toReal(cv) - (GMLReal) 0.1);
        xx = x + GMLReal_sin(RValue_toReal(av) / RValue_toReal(bv)) *
                 RValue_toReal(cv);
        if (0 <= w.tpag)
        {
            /* Whole rows only, as each draw's top and the y it lands on
             * are then whole steps apart. */
            if (w.count > 0 && ((float) xx != w.x || top != w.top - 1 ||
                                (GMLReal) top != RValue_toReal(iv)))
                waver_flush(&w);
            if (w.count == 0)
                w.x = (float) xx;
            if ((GMLReal) top != RValue_toReal(iv))
            {
                w.top = top;
                w.count = 1;
                waver_flush(&w);
            }
            else
            {
                w.top = top;
                w.count++;
            }
        }
        iv = snow_sub(iv, RValue_makeInt32(1));
    }
    if (0 <= w.tpag)
        waver_flush(&w);
    Instance_setSelfVar(self, s_waver_a, av);
    Instance_setSelfVar(self, s_waver_b, bv);
    Instance_setSelfVar(self, s_waver_c, cv);
    Instance_setSelfVar(self, s_wf_i, iv);
    RValue_free(&bw);
    RValue_free(&bi);
    return true;
}

static void waver_init(VMContext *ctx)
{
    int32_t code = fp_find_code(ctx, UT_WAVER_SCRIPT);

    s_waver_code = -1;
    s_waver_a = vap_var(ctx, "a");
    s_waver_b = vap_var(ctx, "b");
    s_waver_c = vap_var(ctx, "c");
    s_waver_bh = (int16_t) VMBuiltins_resolveBuiltinVarId("background_height");
    s_waver_bw = (int16_t) VMBuiltins_resolveBuiltinVarId("background_width");
    s_waver_bi = (int16_t) VMBuiltins_resolveBuiltinVarId("background_index");
    if (code < 0 || ctx->dataWin->code.entries[code].length != UT_WAVER_LENGTH ||
        s_lava_code < 0 || s_conv_code < 0 || s_bedge_code < 0 ||
        s_waver_bh == BUILTIN_VAR_UNKNOWN || s_waver_bw == BUILTIN_VAR_UNKNOWN ||
        s_waver_bi == BUILTIN_VAR_UNKNOWN)
        return;
    s_waver_code = code;
    ut_log("UNDERTALE: fastpath background waver (native)\n");
}

static void wf_init(VMContext *ctx)
{
    s_wf_code[0] = s_wf_code[1] = -1;
    s_fg_code = -1;
    s_wf_draw_sprite = VM_findBuiltin(ctx, "draw_sprite");
    s_fg_draw_sprite_ext = VM_findBuiltin(ctx, "draw_sprite_ext");
    s_wf_siner = vap_var(ctx, "siner");
    s_wf_i = vap_var(ctx, "i");
    s_wf_j = vap_var(ctx, "j");
    s_fg_anim = vap_var(ctx, "anim");
    s_fg_myview = vap_var(ctx, "myview");
    s_wf_x = (int16_t) VMBuiltins_resolveBuiltinVarId("x");
    s_wf_y = (int16_t) VMBuiltins_resolveBuiltinVarId("y");
    s_wf_xscale = (int16_t) VMBuiltins_resolveBuiltinVarId("image_xscale");
    s_wf_yscale = (int16_t) VMBuiltins_resolveBuiltinVarId("image_yscale");
    s_fg_sprite = (int16_t) VMBuiltins_resolveBuiltinVarId("sprite_index");
    s_fg_xstart = (int16_t) VMBuiltins_resolveBuiltinVarId("xstart");
    s_fg_xview = (int16_t) VMBuiltins_resolveBuiltinVarId("view_xview");
    s_fg_wview = (int16_t) VMBuiltins_resolveBuiltinVarId("view_wview");
    s_fg_room_width = (int16_t) VMBuiltins_resolveBuiltinVarId("room_width");
    if (s_wf_x == BUILTIN_VAR_UNKNOWN || s_wf_y == BUILTIN_VAR_UNKNOWN ||
        s_wf_xscale == BUILTIN_VAR_UNKNOWN ||
        s_wf_yscale == BUILTIN_VAR_UNKNOWN)
        return;
    if (s_wf_draw_sprite != NULL)
    {
        for (int k = 0; k < 2; k++)
        {
            int32_t code = fp_find_code(ctx, s_wf_kinds[k].name);

            if (code >= 0 &&
                ctx->dataWin->code.entries[code].length == UT_WF_LENGTH &&
                ctx->dataWin->code.entries[code].argumentsCount == 0)
                s_wf_code[k] = code;
        }
    }
    if (s_fg_draw_sprite_ext != NULL &&
        s_fg_sprite != BUILTIN_VAR_UNKNOWN &&
        s_fg_xstart != BUILTIN_VAR_UNKNOWN &&
        s_fg_xview != BUILTIN_VAR_UNKNOWN &&
        s_fg_wview != BUILTIN_VAR_UNKNOWN &&
        s_fg_room_width != BUILTIN_VAR_UNKNOWN)
    {
        int32_t code = fp_find_code(ctx, UT_FG_SCRIPT);

        if (code >= 0 && ctx->dataWin->code.entries[code].length == UT_FG_LENGTH &&
            ctx->dataWin->code.entries[code].argumentsCount == 0)
            s_fg_code = code;
    }
    if (s_wf_code[0] >= 0 || s_wf_code[1] >= 0 || s_fg_code >= 0)
        ut_log("UNDERTALE: fastpath waterfall draws (native)\n");
}

#ifdef SIMULATOR
bool ut_fastpath_capture_active(void)
{
    return s_capture_mode != 0;
}

bool ut_fastpath_capture_swallow(void)
{
    return s_capture_mode == 2;
}

void ut_fastpath_record_text(Renderer *renderer, const char *text, float x,
                             float y, float xscale, float yscale, float angle,
                             float separation)
{
    fp_call *call;

    if (s_capture_mode == 0)
        return;
    if (s_capture_overflow)
        return;
    if (s_call_count[s_capture_mode - 1] >= UT_FP_MAX_CALLS ||
        text == NULL || strlen(text) >= sizeof(call->text))
    {
        s_capture_overflow = true;
        return;
    }

    call = &s_calls[s_capture_mode - 1][s_call_count[s_capture_mode - 1]++];
    memset(call, 0, sizeof(*call));
    call->kind = 1;
    call->font = renderer->drawFont;
    call->color = renderer->drawColor;
    strcpy(call->text, text);
    call->x = x;
    call->y = y;
    call->xscale = xscale;
    call->yscale = yscale;
    call->angle = angle;
    call->separation = separation;
}

void ut_fastpath_record_text_color(Renderer *renderer, const char *text,
                                   float x, float y, float xscale,
                                   float yscale, float angle, int32_t c1,
                                   int32_t c2, int32_t c3, int32_t c4,
                                   float alpha, float separation)
{
    fp_call *call;

    if (s_capture_mode == 0 || s_capture_overflow)
        return;
    if (s_call_count[s_capture_mode - 1] >= UT_FP_MAX_CALLS ||
        text == NULL || strlen(text) >= sizeof(call->text))
    {
        s_capture_overflow = true;
        return;
    }

    call = &s_calls[s_capture_mode - 1][s_call_count[s_capture_mode - 1]++];
    memset(call, 0, sizeof(*call));
    call->kind = 3;
    call->font = renderer->drawFont;
    call->c1 = c1;
    call->c2 = c2;
    call->c3 = c3;
    call->c4 = c4;
    strcpy(call->text, text);
    call->x = x;
    call->y = y;
    call->xscale = xscale;
    call->yscale = yscale;
    call->angle = angle;
    call->alpha = alpha;
    call->separation = separation;
}

void ut_fastpath_record_sprite(Renderer *renderer, int32_t tpag, float x,
                               float y, float originx, float originy,
                               float xscale, float yscale, float angle,
                               uint32_t color, float alpha)
{
    fp_call *call;

    (void) renderer;
    if (s_capture_mode == 0 || s_capture_overflow)
        return;
    if (s_call_count[s_capture_mode - 1] >= UT_FP_MAX_CALLS)
    {
        s_capture_overflow = true;
        return;
    }

    call = &s_calls[s_capture_mode - 1][s_call_count[s_capture_mode - 1]++];
    memset(call, 0, sizeof(*call));
    call->kind = 2;
    call->tpag = tpag;
    call->x = x;
    call->y = y;
    call->originx = originx;
    call->originy = originy;
    call->xscale = xscale;
    call->yscale = yscale;
    call->angle = angle;
    call->color = color;
    call->alpha = alpha;
}

static bool fp_rvalue_equal(RValue a, RValue b)
{
    if (a.type != b.type)
        return false;
    switch (a.type)
    {
        case RVALUE_STRING:
            return (a.string == NULL && b.string == NULL) ||
                   (a.string != NULL && b.string != NULL &&
                    strcmp(a.string, b.string) == 0);
        case RVALUE_REAL:
            return a.real == b.real;
        case RVALUE_INT32:
        case RVALUE_BOOL:
            return a.int32 == b.int32;
#ifndef NO_RVALUE_INT64
        case RVALUE_INT64:
            return a.int64 == b.int64;
#endif
        case RVALUE_ARRAY:
            return a.array == b.array;
        case RVALUE_METHOD:
#if IS_WAD17_OR_HIGHER_ENABLED
            return a.method == b.method;
#else
            return false;
#endif
        case RVALUE_STRUCT:
            return a.structInst == b.structInst;
        case RVALUE_ASSETREF:
            return a.int32 == b.int32;
        default:
            return true;
    }
}

static bool fp_selfvars_equal(Instance *a, Instance *b,
                              int32_t *out_key, RValue *out_a, RValue *out_b)
{
    uint32_t i;

    if (a->selfVars.count != b->selfVars.count)
        return false;
    for (i = 0; i < a->selfVars.capacity; i++)
    {
        IntRValueEntry *entry = &a->selfVars.entries[i];
        RValue other;

        if (entry->key == INT_RVALUE_HASHMAP_EMPTY_KEY)
            continue;
        other = IntRValueHashMap_get(&b->selfVars, entry->key);
        if (!fp_rvalue_equal(entry->value, other))
        {
            *out_key = entry->key;
            *out_a = entry->value;
            *out_b = other;
            return false;
        }
    }
    return true;
}

static void fp_abort_mismatch(VMContext *ctx, const char *what,
                              int32_t call_index, int32_t key,
                              RValue a, RValue b)
{
    ut_log("UNDERTALE: SHADOW MISMATCH %s frame %d call %d",
           UT_FP_SCRIPT, ctx->runner ? ctx->runner->frameCount : -1,
           (int) call_index);
    if (key >= 0)
    {
        char *name = VM_getVariableNameByVarId(ctx, key);
        char *as = RValue_toString(a);
        char *bs = RValue_toString(b);

        ut_log(" variable %s: \"%s\" != \"%s\"", name ? name : "?",
               as ? as : "?", bs ? bs : "?");
        free(as);
        free(bs);
    }
    ut_log(" (%s)\n", what);
    abort();
}

static bool fp_compare(VMContext *ctx, Instance *native_writer,
                       Instance *native_global, Instance *shadow_writer,
                       Instance *shadow_global, RValue native_result,
                       RValue shadow_result)
{
    int32_t key = -1;
    RValue a = RValue_makeUndefined();
    RValue b = RValue_makeUndefined();
    int32_t i;

    if (s_capture_overflow)
        fp_abort_mismatch(ctx, "too many renderer calls", -1, -1, a, b);
    if (s_call_count[0] != s_call_count[1])
    {
        int j;

        ut_log("UNDERTALE: shadow calls native %d shadow %d at pos %.3f\n",
               s_call_count[0], s_call_count[1],
               (double) RValue_toReal(Instance_getSelfVar(
                   native_writer, s_var_stringpos)));
        for (j = 0; j < UT_FP_MAX_CALLS; j++)
        {
            if (j < s_call_count[0])
                ut_log("  N%d k%d \"%s\" %.2f,%.2f\n", j,
                       s_calls[0][j].kind, s_calls[0][j].text,
                       (double) s_calls[0][j].x,
                       (double) s_calls[0][j].y);
            if (j < s_call_count[1])
                ut_log("  S%d k%d \"%s\" %.2f,%.2f\n", j,
                       s_calls[1][j].kind, s_calls[1][j].text,
                       (double) s_calls[1][j].x,
                       (double) s_calls[1][j].y);
        }
        fp_abort_mismatch(ctx, "renderer call count", s_call_count[0], -1,
                          a, b);
    }

    for (i = 0; i < s_call_count[0]; i++)
    {
        fp_call *n = &s_calls[0][i];
        fp_call *s = &s_calls[1][i];

        if (n->kind != s->kind)
        {
            ut_log("UNDERTALE: shadow call %d native kind %d shadow %d\n",
                   i, n->kind, s->kind);
            fp_abort_mismatch(ctx, "renderer call kind", i, -1, a, b);
        }
        if (n->kind == 1)
        {
            if (n->font != s->font || n->color != s->color ||
                strcmp(n->text, s->text) != 0 || n->x != s->x ||
                n->y != s->y || n->xscale != s->xscale ||
                n->yscale != s->yscale || n->angle != s->angle ||
                n->separation != s->separation)
                fp_abort_mismatch(ctx, "text call arguments", i, -1, a, b);
        }
        else if (n->kind == 3)
        {
            if (n->font != s->font || strcmp(n->text, s->text) != 0 ||
                n->x != s->x || n->y != s->y ||
                n->xscale != s->xscale || n->yscale != s->yscale ||
                n->angle != s->angle || n->separation != s->separation ||
                n->c1 != s->c1 || n->c2 != s->c2 || n->c3 != s->c3 ||
                n->c4 != s->c4 || n->alpha != s->alpha)
                fp_abort_mismatch(ctx, "coloured text call arguments", i,
                                  -1, a, b);
        }
        else if (n->tpag != s->tpag || n->x != s->x || n->y != s->y ||
                 n->originx != s->originx || n->originy != s->originy ||
                 n->xscale != s->xscale || n->yscale != s->yscale ||
                 n->angle != s->angle || n->color != s->color ||
                 n->alpha != s->alpha)
            fp_abort_mismatch(ctx, "sprite call arguments", i, -1, a, b);
    }

    if (!fp_selfvars_equal(native_writer, shadow_writer, &key, &a, &b))
    {
        ut_log("UNDERTALE: shadow self count %u != %u\n",
               (unsigned) native_writer->selfVars.count,
               (unsigned) shadow_writer->selfVars.count);
        fp_abort_mismatch(ctx, "self variables", -1, key, a, b);
    }
    if (!fp_selfvars_equal(native_global, shadow_global, &key, &a, &b))
        fp_abort_mismatch(ctx, "global variables", -1, key, a, b);
    if (!fp_rvalue_equal(native_result, shadow_result))
        fp_abort_mismatch(ctx, "return value", -1, -1, native_result,
                          shadow_result);
    return true;
}

static bool fp_try_shadow(VMContext *ctx, int32_t code_index,
                          struct fp_state *st, RValue *result)
{
    Instance *shadow_writer;
    Instance *shadow_global;
    Instance *saved_writer;
    Instance *saved_global;
    RValue native_result = RValue_makeUndefined();
    RValue shadow_result = RValue_makeUndefined();
    bool native_ok;

    shadow_writer = Instance_create(st->writer->instanceId,
                                    st->writer->objectIndex, st->writer->x,
                                    st->writer->y);
    shadow_global = Instance_create(st->global->instanceId,
                                    st->global->objectIndex, st->global->x,
                                    st->global->y);
    if (shadow_writer == NULL || shadow_global == NULL)
    {
        Instance_free(shadow_writer);
        Instance_free(shadow_global);
        return false;
    }
    Instance_copyFields(st->writer, shadow_writer);
    Instance_copyFields(st->global, shadow_global);

    s_capture_overflow = false;
    s_call_count[0] = 0;
    s_call_count[1] = 0;
    s_capture_mode = 1;
    native_ok = fp_native(ctx, st, &native_result);
    s_capture_mode = 0;
    if (!native_ok)
    {
        Instance_free(shadow_writer);
        Instance_free(shadow_global);
        return false;
    }

    saved_writer = ctx->currentInstance;
    saved_global = ctx->globalScopeInstance;
    ctx->currentInstance = shadow_writer;
    ctx->globalScopeInstance = shadow_global;
    s_capture_mode = 2;
    shadow_result = VM_callCodeIndex(ctx, code_index, NULL, 0);
    s_capture_mode = 0;
    ctx->currentInstance = saved_writer;
    ctx->globalScopeInstance = saved_global;

    fp_compare(ctx, st->writer, st->global, shadow_writer, shadow_global,
               native_result, shadow_result);

    Instance_free(shadow_writer);
    Instance_free(shadow_global);
    *result = native_result;
    return true;
}
#endif

static int32_t fp_find_code(VMContext *ctx, const char *name)
{
    uint32_t i;

    for (i = 0; i < ctx->dataWin->code.count; i++)
    {
        if (ctx->dataWin->code.entries[i].name != NULL &&
            strcmp(ctx->dataWin->code.entries[i].name, name) == 0)
            return (int32_t) i;
    }
    return -1;
}

void ut_fastpath_init(VMContext *ctx)
{
    uint32_t i;

    s_enabled = false;
    s_code_index = -1;
    s_shadow = false;
#ifdef SIMULATOR
    {
        const char *off = getenv("UNDERTALE_NO_FASTPATH");

        s_disabled = off && *off && *off != '0';
        if (s_disabled)
            ut_log("UNDERTALE: fastpath disabled\n");
    }
#endif
    if (ctx == NULL || ctx->dataWin == NULL)
        return;
    if (ctx->dataWin->gen8.wadVersion != 16)
        return;
    vap_init(ctx);
    snow_init(ctx);
    proj_init(ctx);
    div_init(ctx);
    wf_init(ctx);
    star_init(ctx);
    gt_init(ctx);
    glow_init(ctx);
    ofr_init(ctx);
    sign_init(ctx);
    plava_init(ctx);
    lava_init(ctx);
    conv_init(ctx);
    cog_init(ctx);
    edge_init(ctx);
    waver_init(ctx);
    helix_init(ctx);
    pollen_init(ctx);
    trail_init(ctx);
    border_init(ctx);
    ice_init(ctx);
    ctrl_init(ctx);

    for (i = 0; i < ctx->dataWin->code.count; i++)
    {
        CodeEntry *code = &ctx->dataWin->code.entries[i];

        if (code->name != NULL && strcmp(code->name, UT_FP_SCRIPT) == 0)
        {
            if (code->length != UT_FP_SCRIPT_LENGTH ||
                code->argumentsCount != 0)
                return;
            s_code_index = (int32_t) i;
            break;
        }
    }
    if (s_code_index < 0)
        return;

    s_var_originalstring = fp_var(ctx, "originalstring");
    s_var_stringpos = fp_var(ctx, "stringpos");
    s_var_myx = fp_var(ctx, "myx");
    s_var_myy = fp_var(ctx, "myy");
    s_var_halt = fp_var(ctx, "halt");
    s_var_myfont = fp_var(ctx, "myfont");
    s_var_mycolor = fp_var(ctx, "mycolor");
    s_var_spacing = fp_var(ctx, "spacing");
    s_var_htextscale = fp_var(ctx, "htextscale");
    s_var_vtextscale = fp_var(ctx, "vtextscale");
    s_var_writingx = fp_var(ctx, "writingx");
    s_var_writingy = fp_var(ctx, "writingy");
    s_var_shake = fp_var(ctx, "shake");
    s_var_vtext = fp_var(ctx, "vtext");
    s_var_language = fp_var(ctx, "language");
    s_var_typer = fp_var(ctx, "typer");
    s_var_faceemotion = fp_var(ctx, "faceemotion");
    s_var_flag = fp_var(ctx, "flag");
    s_var_facechoice = fp_var(ctx, "facechoice");
    s_var_facechange = fp_var(ctx, "facechange");
    s_var_direction = fp_var(ctx, "direction");
    s_var_hspeed = fp_var(ctx, "hspeed");
    s_var_vspeed = fp_var(ctx, "vspeed");
    s_var_vspacing = fp_var(ctx, "vspacing");
    s_bubble_sprite = NULL;
    s_bubble_sprite_count = ctx->dataWin->sprt.count;
    s_bubble_sprite = (uint8_t *) calloc(s_bubble_sprite_count, 1);
    if (s_bubble_sprite != NULL)
    {
        for (i = 0; i < s_bubble_sprite_count; i++)
        {
            const char *name = ctx->dataWin->sprt.sprites[i].name;

            s_bubble_sprite[i] = name != NULL &&
                                 strncmp(name, "spr_blcon", 9) == 0;
        }
    }
    s_textsetup_code = -1;
    if (ctx->dataWin->scpt.count > 153)
        s_textsetup_code = ctx->dataWin->scpt.scripts[153].codeId;
    s_button_sprite_code = fp_find_code(ctx, "gml_Script_scr_getbuttonsprite");
    s_texttype_code = fp_find_code(ctx, "gml_Script_SCR_TEXTTYPE");
    s_fp_event_user = VM_findBuiltin(ctx, "event_user");

    s_enabled = true;
#ifdef SIMULATOR
    {
        const char *shadow = getenv("UNDERTALE_SHADOW");

        s_shadow = shadow != NULL && *shadow != '\0' && *shadow != '0';
    }
#endif
    ut_log("UNDERTALE: fastpath %s (%s)\n", UT_FP_SCRIPT,
           s_shadow ? "shadow" : "native");
}

bool ut_fastpath_is_native_step(int32_t code_index)
{
    return code_index >= 0 &&
           (code_index == s_bul_code || code_index == s_blt_code ||
            code_index == s_fire_code || code_index == s_div_code ||
            code_index == s_glow_code);
}

bool ut_fastpath_try_execute(VMContext *ctx, int32_t code_index,
                             RValue *result)
{
    struct fp_state st;

#ifdef SIMULATOR
    if (s_disabled)
        return false;
#endif
    if (code_index == s_vap_code && s_vap_code >= 0)
        return vap_native(ctx, result);
    if (code_index == s_snow_code && s_snow_code >= 0)
        return snow_native(ctx, result);
    if ((code_index == s_bul_code && s_bul_code >= 0) ||
        (code_index == s_blt_code && s_blt_code >= 0))
        return bul_native(ctx, result);
    if (code_index == s_fire_code && s_fire_code >= 0)
        return fire_native(ctx, result);
    if (code_index == s_div_code && s_div_code >= 0)
        return div_native(ctx, result);
    if (code_index >= 0 && code_index == s_wf_code[0])
        return wf_native(ctx, 0, result);
    if (code_index >= 0 && code_index == s_wf_code[1])
        return wf_native(ctx, 1, result);
    if (code_index >= 0 && code_index == s_fg_code)
        return fg_native(ctx, result);
    if (code_index >= 0 && code_index == s_gt_code)
        return gt_native(ctx, result);
    if (code_index >= 0 && code_index == s_star_code)
        return star_native(ctx, result);
    if (code_index >= 0 && code_index == s_glow_code)
        return glow_native(ctx, result);
    if (code_index >= 0 && code_index == s_lava_code)
        return lava_native(ctx, result);
    if (code_index >= 0 && code_index == s_ofr_code)
        return ofr_native(ctx, result);
    if (code_index >= 0 && code_index == s_anti_code)
        return anti_native(ctx, result);
    if (code_index >= 0 && code_index == s_sign_code)
        return sign_native(ctx, result);
    if (code_index >= 0 && code_index == s_plava_code)
        return plava_native(ctx, result);
    if (code_index >= 0 && code_index == s_trail_code)
        return trail_native(ctx, result);
    if (code_index >= 0 && code_index == s_border_code)
        return border_native(ctx, result);
    if (code_index >= 0 && code_index == s_ice_code)
        return ice_native(ctx, result);
    if (code_index >= 0 && code_index == s_ctrl_code)
        return ctrl_native(ctx, result);
    if (code_index >= 0 && code_index == s_pollen_code)
        return pollen_native(ctx, result);
    if (code_index >= 0 && code_index == s_conv_code)
        return conv_native(ctx, result);
    if (code_index >= 0 && code_index == s_cog_code)
        return cog_native(ctx, result);
    if (code_index >= 0 && code_index == s_bedge_code)
        return bedge_native(ctx, result);
    if (code_index >= 0 && code_index == s_redge_code)
        return redge_native(ctx, result);
    if (code_index >= 0 && code_index == s_waver_code)
        return waver_native(ctx, result);
    if (code_index >= 0 && code_index == s_helix_code)
        return helix_native(ctx, result);
    if (code_index >= 0 && code_index == s_ember_code)
        return ember_native(ctx, result);
    if (!s_enabled || code_index != s_code_index)
        return false;
    if (fp_prepare(ctx, code_index, &st))
    {
#ifdef SIMULATOR
        s_fp_handled++;
        if (s_shadow)
            return fp_try_shadow(ctx, code_index, &st, result);
#endif
        return fp_native(ctx, &st, result);
    }
#ifdef SIMULATOR
    s_fp_fallback++;
#endif
    return false;
}

#ifdef SIMULATOR
void ut_fastpath_report(void)
{
    int i;

    ut_log("UNDERTALE: fastpath writer handled=%u fallback=%u\n",
           s_fp_handled, s_fp_fallback);
    for (i = 0; i < FP_REASON_MAX; i++)
    {
        if (s_fp_reason[i] != NULL)
            ut_log("UNDERTALE: fastpath fallback %s=%u\n",
                   s_fp_reason[i], s_fp_reason_count[i]);
    }
    for (i = 0; i < 128; i++)
    {
        if (s_fp_cmd[i] != 0)
            ut_log("UNDERTALE: fastpath command %c=%u\n", i, s_fp_cmd[i]);
        if (s_fp_esc[i] != 0)
            ut_log("UNDERTALE: fastpath escape \\%c=%u\n", i, s_fp_esc[i]);
    }
}
#endif

void ut_fastpath_after_execute(VMContext *ctx, int32_t code_index,
                               RValue result)
{
    (void) ctx;
    (void) code_index;
    (void) result;
}

#else

void ut_fastpath_init(VMContext *ctx)
{
    (void) ctx;
}

bool ut_fastpath_is_native_step(int32_t code_index)
{
    (void) code_index;
    return false;
}

bool ut_fastpath_try_execute(VMContext *ctx, int32_t code_index,
                             RValue *result)
{
    (void) ctx;
    (void) code_index;
    (void) result;
    return false;
}

void ut_fastpath_after_execute(VMContext *ctx, int32_t code_index,
                               RValue result)
{
    (void) ctx;
    (void) code_index;
    (void) result;
}

#endif
