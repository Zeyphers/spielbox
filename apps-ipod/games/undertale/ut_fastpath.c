/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Undertale on PodBox: native fast path for obj_base_writer's Draw event.
 *
 * The interpreted event walks the visible part of the dialogue string once
 * per frame, drawing one transformed glyph per character. This file handles
 * the plain English text case directly and returns "not handled" before any
 * side effect for every other case, leaving the interpreter to run.
 ****************************************************************************/

#include <stdlib.h>
#include <string.h>

#include "instance.h"
#include "math_compat.h"
#include "renderer.h"
#include "runner.h"
#include "ut_engine.h"
#include "ut_fastpath.h"
#include "vm.h"
#include "vm_builtins.h"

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
static int32_t s_var_direction = -1;
static int32_t s_var_hspeed = -1;
static int32_t s_var_vspeed = -1;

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
            case '"':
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
                else if (c == 'S')
                {
                    if (i + 2 >= count)
                        goto unsupported;
                    i += 2;
                }
                else if (strchr("RGWYXBOLPp", c) != NULL)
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
    if (RValue_toInt32(myfont) == 8)
    {
        fp_skip("font 8 has a second kerning table");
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

    st->writer = writer;
    st->global = global;
    st->text = text.string;
    st->count = count;
    st->writingx = Instance_getSelfVar(writer, s_var_writingx);
    st->writingy = Instance_getSelfVar(writer, s_var_writingy);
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

    return true;
}

static void fp_kerning(int32_t ch, GMLReal *letterx)
{
    switch (ch)
    {
        case 'l':
        case 'i':
        case 'I':
        case '!':
        case '.':
        case '?':
            *letterx += 2.0;
            break;
        case 'S':
        case 'D':
        case 'A':
        case '\'':
            *letterx += 1.0;
            break;
        default:
            break;
    }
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

            renderer->drawFont = st->font;
            renderer->drawColor = color;
            renderer->vtable->drawText(
                renderer, glyph,
                (float) (GMLReal_bankersRound((letterx + offsetx) * scale) /
                         scale),
                (float) (GMLReal_bankersRound((myy + offsety) * scale) /
                         scale),
                (float) st->htextscale, (float) st->vtextscale, 0.0f, -1.0f);
            if (st->shake > 38.0)
                Instance_setSelfVar(st->writer, s_var_direction,
                                    RValue_makeReal(direction));
        }

        letterx += st->spacing;
        if (!skip_kerning)
            fp_kerning(ch, &letterx);

        myx = letterx;
        Instance_setSelfVar(st->writer, s_var_myx, RValue_makeReal(myx));
        i++;
    }

    /* WAD 16 scripts fall through with 0, not undefined. */
    *result = RValue_makeReal(0.0);
    return true;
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
    s_var_direction = fp_var(ctx, "direction");
    s_var_hspeed = fp_var(ctx, "hspeed");
    s_var_vspeed = fp_var(ctx, "vspeed");
    s_textsetup_code = -1;
    if (ctx->dataWin->scpt.count > 153)
        s_textsetup_code = ctx->dataWin->scpt.scripts[153].codeId;
    s_button_sprite_code = fp_find_code(ctx, "gml_Script_scr_getbuttonsprite");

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

bool ut_fastpath_try_execute(VMContext *ctx, int32_t code_index,
                             RValue *result)
{
    struct fp_state st;

#ifdef SIMULATOR
    if (s_disabled)
        return false;
#endif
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
