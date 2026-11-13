/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * The game's own screens: title, pause, inventory, crafting, settings,
 * help and death. They are drawn over a darkened copy of the last frame
 * and driven by the wheel like every list on the player: turn to move,
 * Select to choose, Menu to go back.
 *
 * Parts, in order:
 *   - input and drawing
 *   - lists
 *   - inventory
 *   - the screens
 ****************************************************************************/

#include <stdio.h>
#include <string.h>
#include "string-extra.h"
#include "config.h"
#include "lcd.h"
#include "font.h"
#include "kernel.h"
#include "button.h"
#include "system/shutdown.h"        /* default_event_handler_ex */
#include "games/craft/craft_game.h"
#include "games/craft/craft_world.h"
#include "games/craft/craft_block.h"
#include "games/craft/craft_recipe.h"
#include "games/craft/craft_logo.h"

enum
{
    K_NONE = 0,
    K_UP,
    K_DOWN,
    K_SELECT,
    K_BACK,
    K_LEFT,
    K_RIGHT,
    K_PLAY,
    K_USB,
};

#define UI_BACK     (-1)
#define UI_USB      (-2)
#define UI_LEFT     (-3)
#define UI_RIGHT    (-4)
#define UI_PLAY     (-5)

static uint16_t *backdrop;

/** input and drawing **/

static int ui_key(int timeout)
{
    long b = button_get_w_tmo(timeout);

    if (b == BUTTON_NONE)
        return K_NONE;
    if (IS_SYSEVENT(b))
    {
        if (default_event_handler_ex(b, craft_emergency_save, NULL)
            == SYS_USB_CONNECTED)
            return K_USB;
        return K_NONE;
    }
    if (b & BUTTON_REL)
        return K_NONE;

    switch (b & ~BUTTON_REPEAT)
    {
        case BUTTON_SCROLL_FWD:
            return K_DOWN;
        case BUTTON_SCROLL_BACK:
            return K_UP;
        case BUTTON_LEFT:
            return K_LEFT;
        case BUTTON_RIGHT:
            return K_RIGHT;
        case BUTTON_SELECT:
            return (b & BUTTON_REPEAT) ? K_NONE : K_SELECT;
        case BUTTON_MENU:
            return (b & BUTTON_REPEAT) ? K_NONE : K_BACK;
        case BUTTON_PLAY:
            return (b & BUTTON_REPEAT) ? K_NONE : K_PLAY;
        default:
            return K_NONE;
    }
}

/* Waits out a held button from the game, so its release or repeat does
 * not land in the menu as a press. */
static void ui_settle(void)
{
    long until = current_tick + HZ * 2;
    while (button_status() && TIME_BEFORE(current_tick, until))
        sleep(HZ / 50);
    button_clear_queue();
}

void ui_backdrop_take(uint16_t *store)
{
    int y, x;

    backdrop = store;
    for (y = 0; y < LCD_HEIGHT; y++)
    {
        fb_data *row = FBADDR(0, y);
        for (x = 0; x < LCD_WIDTH; x++)
            store[y * LCD_WIDTH + x] = cr_scale565(row[x], 12);
    }
}

static void draw_backdrop(void)
{
    int y;
    for (y = 0; y < LCD_HEIGHT; y++)
        memcpy(FBADDR(0, y), &backdrop[y * LCD_WIDTH],
               LCD_WIDTH * sizeof(fb_data));
}

/* A dirt wall, as Minecraft's menus have behind them. */
static void draw_dirt(void)
{
    const uint16_t *t = cart->tex[T_DIRT];
    int x, y;
    for (y = 0; y < LCD_HEIGHT; y++)
    {
        fb_data *row = FBADDR(0, y);
        for (x = 0; x < LCD_WIDTH; x++)
            row[x] = cr_scale565(t[((y >> 1) & 15) * 16 + ((x >> 1) & 15)], 9);
    }
}

static void title(const char *s, int y)
{
    int w = (int)strlen(s) * 12;
    hud_big_text((LCD_WIDTH - w) / 2 + 2, y + 2, s, 0, 2);
    hud_big_text((LCD_WIDTH - w) / 2, y, s, cr_rgb(255, 255, 255), 2);
}

/* The PodCraft logo, centred, its top edge at y. */
static void logo(int y)
{
    const uint16_t *c = logo_rgb;
    const uint8_t *a = logo_alpha;
    int x0 = (LCD_WIDTH - LOGO_W) / 2, i, j;

    for (j = 0; j < LOGO_H; j++)
    {
        fb_data *row = FBADDR(x0, y + j);
        for (i = 0; i < LOGO_W; i++, c++, a++)
            if (*a)
                row[i] = *a >= 32 ? *c : cr_mix565(row[i], *c, *a);
    }
}

/** lists **/

struct ui_list
{
    const char *title;      /* NULL: the logo instead */
    int count;
    int sel;
    void (*text)(int i, char *buf, int len);
    int (*icon)(int i);
    bool (*enabled)(int i);
    void (*footer)(int sel, char *buf, int len);
};

static int list_run(struct ui_list *l)
{
    struct font *pf = font_get(FONT_UI);
    int rowh = pf->height + 6, top = 0, k;
    const int y0 = 40, panel_h = LCD_HEIGHT - y0 - 24;

    if (l->icon && rowh < 20)
        rowh = 20;

    for (;;)
    {
        int rows = panel_h / rowh, i;
        char buf[64];

        if (l->sel >= l->count)
            l->sel = l->count - 1;
        if (l->sel < 0)
            l->sel = 0;
        if (l->sel < top)
            top = l->sel;
        if (l->sel >= top + rows)
            top = l->sel - rows + 1;

        if (backdrop)
            draw_backdrop();
        else
            draw_dirt();
        if (l->title)
            title(l->title, 12);
        else
            logo(2);
        lcd_setfont(FONT_UI);

        for (i = top; i < l->count && i < top + rows; i++)
        {
            int y = y0 + (i - top) * rowh, tx = 30;
            bool on = !l->enabled || l->enabled(i);
            uint16_t col = on ? 0xffff : cr_rgb(130, 130, 130);

            if (i == l->sel)
                hud_fill(16, y, LCD_WIDTH - 32, rowh - 2, cr_rgb(70, 90, 160),
                         24);
            else
                hud_fill(16, y, LCD_WIDTH - 32, rowh - 2, 0, 12);
            if (l->icon)
            {
                hud_icon(22, y + (rowh - 2 - 16) / 2, l->icon(i), 1);
                tx = 44;
            }
            l->text(i, buf, sizeof(buf));
            hud_text(tx, y + (rowh - 2 - pf->height) / 2, buf, col);
        }
        if (l->count > rows)
        {
            /* where in the list we are */
            int h = panel_h * rows / l->count;
            int y = y0 + (panel_h - h) * top / (l->count - rows);
            hud_fill(LCD_WIDTH - 12, y0, 4, panel_h, 0, 16);
            hud_fill(LCD_WIDTH - 12, y, 4, h, 0xffff, 24);
        }
        if (l->footer)
        {
            lcd_setfont(FONT_SYSFIXED);
            l->footer(l->sel, buf, sizeof(buf));
            hud_text_center(LCD_HEIGHT - 16, buf, cr_rgb(230, 230, 160));
        }
        lcd_setfont(FONT_SYSFIXED);
        lcd_update();

        k = ui_key(HZ);
        switch (k)
        {
            case K_UP:
                l->sel = l->sel > 0 ? l->sel - 1 : l->count - 1;
                break;
            case K_DOWN:
                l->sel = l->sel < l->count - 1 ? l->sel + 1 : 0;
                break;
            case K_SELECT:
                return l->sel;
            case K_BACK:
                return UI_BACK;
            case K_USB:
                return UI_USB;
            case K_LEFT:
                return UI_LEFT;
            case K_RIGHT:
                return UI_RIGHT;
            case K_PLAY:
                return UI_PLAY;
        }
    }
}

/** inventory **/

#define ISLOT   24

static void slot_box(int x, int y, const struct cr_slot *s, bool cursor)
{
    hud_fill(x, y, ISLOT - 2, ISLOT - 2, cursor ? cr_rgb(200, 200, 220)
                                                : cr_rgb(70, 70, 70), 20);
    if (s && s->count)
    {
        hud_icon(x + 3, y + 3, s->id, 1);
        if (s->count > 1)
        {
            char buf[6];
            snprintf(buf, sizeof(buf), "%d", s->count);
            hud_big_text(x + ISLOT - 3 - (int)strlen(buf) * 6, y + ISLOT - 10,
                         buf, 0xffff, 1);
        }
    }
}

/* Display order: three rows of the backpack, then the hotbar, then the
 * bin. */
static struct cr_slot *display_slot(int d)
{
    if (d < 27)
        return &cg.pl.inv[9 + d];
    if (d < 36)
        return &cg.pl.inv[d - 27];
    return NULL;
}

static bool ui_inventory_survival(void)
{
    const int x0 = (LCD_WIDTH - 9 * ISLOT - ISLOT - 6) / 2, y0 = 52;
    struct cr_slot held = { 0, 0, 0 };
    int cur = 27 + cg.pl.sel, k;

    ui_settle();
    for (;;)
    {
        int d;
        char buf[48];
        const struct cr_slot *under;

        draw_backdrop();
        title("INVENTORY", 12);
        for (d = 0; d <= 36; d++)
        {
            int x = x0 + (d < 36 ? (d % 9) * ISLOT : 9 * ISLOT + 6);
            int y = y0 + (d < 27 ? (d / 9) * ISLOT : 3 * ISLOT + 8);
            slot_box(x, y, display_slot(d), d == cur);
            if (d == 36)
                hud_big_text(x + 5, y + 7, "X", cr_rgb(220, 60, 60), 2);
            if (d == cur && held.count)
            {
                hud_icon(x + 8, y - 10, held.id, 1);
                if (held.count > 1)
                {
                    snprintf(buf, sizeof(buf), "%d", held.count);
                    hud_big_text(x + 20, y - 4, buf, 0xffff, 1);
                }
            }
        }

        lcd_setfont(FONT_UI);
        under = display_slot(cur);
        if (cur == 36)
            strlcpy(buf, "Bin: Select throws away", sizeof(buf));
        else if (held.count)
            snprintf(buf, sizeof(buf), "Holding %s", cr_item_name(held.id));
        else if (under && under->count)
            snprintf(buf, sizeof(buf), "%s", cr_item_name(under->id));
        else
            buf[0] = '\0';
        hud_text_center(y0 + 4 * ISLOT + 20, buf, 0xffff);
        lcd_setfont(FONT_SYSFIXED);
        hud_text_center(LCD_HEIGHT - 26,
                        "Select: pick up / put down   Play: half / one",
                        cr_rgb(200, 200, 160));
        hud_text_center(LCD_HEIGHT - 14, "Left/Right: row   Menu: done",
                        cr_rgb(200, 200, 160));
        lcd_update();

        k = ui_key(HZ);
        if (k == K_USB)
            return false;
        if (k == K_UP)
            cur = cur > 0 ? cur - 1 : 36;
        else if (k == K_DOWN)
            cur = cur < 36 ? cur + 1 : 0;
        else if (k == K_LEFT)
            cur = cur >= 9 ? cur - 9 : cur + 27;
        else if (k == K_RIGHT)
            cur = cur + 9 <= 36 ? cur + 9 : cur % 9;
        else if (k == K_BACK)
        {
            if (held.count)
                cr_inv_add(&cg.pl, held.id, held.count);
            return true;
        }
        else if (k == K_SELECT || k == K_PLAY)
        {
            struct cr_slot *s = display_slot(cur);
            if (!s)
            {
                held.count = 0;
                continue;
            }
            if (k == K_SELECT)
            {
                if (held.count && s->count && s->id == held.id
                    && !cr_is_tool(s->id))
                {
                    int room = cr_item_stack(s->id) - s->count;
                    if (room > held.count)
                        room = held.count;
                    s->count = (uint8_t)(s->count + room);
                    held.count = (uint8_t)(held.count - room);
                }
                else
                {
                    struct cr_slot t = *s;
                    *s = held;
                    held = t;
                }
            }
            else if (!held.count && s->count)
            {
                held = *s;
                held.count = (uint8_t)((s->count + 1) / 2);
                s->count = (uint8_t)(s->count - held.count);
            }
            else if (held.count && (!s->count || (s->id == held.id
                     && s->count < cr_item_stack(s->id))))
            {
                if (!s->count)
                {
                    *s = held;
                    s->count = 0;
                }
                s->count++;
                held.count--;
            }
            if (!held.count)
                held.id = 0;
        }
    }
}

static int palette_count(void)
{
    return cr_creative_count + (I_ITEM_END - I_STICK)
           + (I_TOOL_END - I_TOOL_FIRST);
}

static int palette_item(int i)
{
    if (i < cr_creative_count)
        return cr_creative_list[i];
    i -= cr_creative_count;
    if (i < I_ITEM_END - I_STICK)
        return I_STICK + i;
    return I_TOOL_FIRST + i - (I_ITEM_END - I_STICK);
}

static bool ui_inventory_creative(void)
{
    const int cols = 11, rows = 5, x0 = (LCD_WIDTH - cols * ISLOT) / 2;
    const int y0 = 40, n = palette_count();
    int cur = 0, top = 0, k;

    ui_settle();
    for (;;)
    {
        int i;
        char buf[48];

        if (cur / cols < top)
            top = cur / cols;
        if (cur / cols >= top + rows)
            top = cur / cols - rows + 1;

        draw_backdrop();
        title("BLOCKS", 12);
        for (i = top * cols; i < n && i < (top + rows) * cols; i++)
        {
            struct cr_slot s = { (uint8_t)palette_item(i), 1, 0 };
            slot_box(x0 + (i % cols) * ISLOT, y0 + (i / cols - top) * ISLOT,
                     &s, i == cur);
        }
        for (i = 0; i < HOTBAR; i++)
            slot_box((LCD_WIDTH - HOTBAR * ISLOT) / 2 + i * ISLOT,
                     y0 + rows * ISLOT + 30, &cg.pl.inv[i], i == cg.pl.sel);

        lcd_setfont(FONT_UI);
        hud_text_center(y0 + rows * ISLOT + 4,
                        cr_item_name(palette_item(cur)), 0xffff);
        lcd_setfont(FONT_SYSFIXED);
        snprintf(buf, sizeof(buf), "Select: put in slot %d   Left/Right: slot",
                 cg.pl.sel + 1);
        hud_text_center(LCD_HEIGHT - 14, buf, cr_rgb(200, 200, 160));
        lcd_update();

        k = ui_key(HZ);
        if (k == K_USB)
            return false;
        if (k == K_BACK)
            return true;
        if (k == K_UP)
            cur = cur > 0 ? cur - 1 : n - 1;
        else if (k == K_DOWN)
            cur = cur < n - 1 ? cur + 1 : 0;
        else if (k == K_LEFT)
            cg.pl.sel = (cg.pl.sel + HOTBAR - 1) % HOTBAR;
        else if (k == K_RIGHT)
            cg.pl.sel = (cg.pl.sel + 1) % HOTBAR;
        else if (k == K_SELECT)
        {
            int id = palette_item(cur);
            struct cr_slot *s = &cg.pl.inv[cg.pl.sel];
            s->id = (uint8_t)id;
            s->count = (uint8_t)cr_item_stack(id);
            s->wear = 0;
            cg.pl.sel = (cg.pl.sel + 1) % HOTBAR;
        }
        else if (k == K_PLAY)
            cg.pl.inv[cg.pl.sel].count = 0;
    }
}

bool ui_inventory(void)
{
    return cg.creative ? ui_inventory_creative() : ui_inventory_survival();
}

/** the screens **/

/* crafting */

static int craft_rows[64];
static int craft_n;
static bool near_table, near_furnace;

static void craft_text(int i, char *buf, int len)
{
    const struct cr_recipe *r = &cr_recipes[craft_rows[i]];
    if (r->count > 1)
        snprintf(buf, len, "%d %s", r->count, cr_item_name(r->out));
    else
        snprintf(buf, len, "%s", cr_item_name(r->out));
}

static int craft_icon(int i)
{
    return cr_recipes[craft_rows[i]].out;
}

static bool craft_enabled(int i)
{
    return cr_can_make(&cg.pl, &cr_recipes[craft_rows[i]], near_table,
                       near_furnace, cg.fuel);
}

static void craft_footer(int sel, char *buf, int len)
{
    const struct cr_recipe *r = &cr_recipes[craft_rows[sel]];
    char need[48];
    cr_recipe_text(r, need, sizeof(need));
    snprintf(buf, len, "%s%s", need,
             r->station == AT_TABLE ? " - table"
             : r->station == AT_FURNACE ? " - furnace" : "");
}

bool ui_crafting(bool furnace_only)
{
    struct ui_list l;
    int i, k;

    cr_stations_near(FIX2INT(cg.pl.body.x), FIX2INT(cg.pl.body.y),
                     FIX2INT(cg.pl.body.z), &near_table, &near_furnace);

    /* What can be made comes first, then the rest of the book. */
    craft_n = 0;
    for (k = 0; k < 2; k++)
        for (i = 0; i < cr_recipe_count && craft_n < 64; i++)
        {
            const struct cr_recipe *r = &cr_recipes[i];
            bool can = cr_can_make(&cg.pl, r, near_table, near_furnace,
                                   cg.fuel);
            if (furnace_only && r->station != AT_FURNACE)
                continue;
            if (can == (k == 0))
                craft_rows[craft_n++] = i;
        }

    memset(&l, 0, sizeof(l));
    l.title = furnace_only ? "FURNACE" : "CRAFTING";
    l.count = craft_n;
    l.text = craft_text;
    l.icon = craft_icon;
    l.enabled = craft_enabled;
    l.footer = craft_footer;

    ui_settle();
    for (;;)
    {
        int r = list_run(&l);
        if (r == UI_USB)
            return false;
        if (r == UI_BACK)
            return true;
        if (r >= 0)
        {
            const struct cr_recipe *rc = &cr_recipes[craft_rows[r]];
            if (cr_make(&cg.pl, rc, near_table, near_furnace, &cg.fuel))
            {
                char msg[40];
                snprintf(msg, sizeof(msg), "+%d %s", rc->count,
                         cr_item_name(rc->out));
                hud_toast(msg);
            }
        }
    }
}

/* settings */

static const char *const detail_names[] = { "High", "Medium", "Low" };

static void set_text(int i, char *buf, int len)
{
    switch (i)
    {
        case 0:
            snprintf(buf, len, "Detail: %s", detail_names[crs.detail]);
            break;
        case 1:
            snprintf(buf, len, "View distance: %d", cr_distances[crs.distance]);
            break;
        case 2:
            snprintf(buf, len, "Turn speed: %d", crs.turn);
            break;
        case 3:
            snprintf(buf, len, "Invert look: %s", crs.invert ? "On" : "Off");
            break;
        case 4:
            snprintf(buf, len, "Auto-jump: %s", crs.autojump ? "On" : "Off");
            break;
        case 5:
            snprintf(buf, len, "Monsters: %s", crs.mobs ? "On" : "Off");
            break;
        default:
            snprintf(buf, len, "Show FPS: %s", crs.fps ? "On" : "Off");
            break;
    }
}

static void set_footer(int sel, char *buf, int len)
{
    static const char *const help[] = {
        "Lower detail draws faster",
        "Farther costs frame rate",
        "How far one turn of the wheel turns you",
        "Swap which way the wheel tilts",
        "Walk into a block to climb onto it",
        "Zombies and creepers at night",
        "Frame rate and position",
    };
    strlcpy(buf, help[sel], len);
}

static void set_change(int i, int d)
{
    switch (i)
    {
        case 0: crs.detail = (uint8_t)((crs.detail + 3 + d) % 3); break;
        case 1: crs.distance = (uint8_t)((crs.distance + 4 + d) % 4); break;
        case 2: crs.turn = (uint8_t)((crs.turn + 4 + d) % 5 + 1); break;
        case 3: crs.invert = !crs.invert; break;
        case 4: crs.autojump = !crs.autojump; break;
        case 5: crs.mobs = !crs.mobs; break;
        default: crs.fps = !crs.fps; break;
    }
}

bool ui_settings(void)
{
    struct ui_list l;

    memset(&l, 0, sizeof(l));
    l.title = "SETTINGS";
    l.count = 7;
    l.text = set_text;
    l.footer = set_footer;

    ui_settle();
    for (;;)
    {
        int r = list_run(&l);
        if (r == UI_USB)
            return false;
        if (r == UI_BACK)
            return true;
        if (r >= 0 || r == UI_RIGHT)
            set_change(l.sel, 1);
        else if (r == UI_LEFT)
            set_change(l.sel, -1);
    }
}

/* help */

static const char *const help_lines[] =
{
    "WHEEL  turn left and right",
    "PLAY   swap wheel to look up/down",
    "hold PLAY   this menu",
    "MENU   tap: walk on/off",
    "hold MENU   walk while held",
    "SELECT tap: place block / use",
    "hold SELECT mine / attack",
    "SELECT at nothing: jump",
    "LEFT/RIGHT tap: change slot",
    "hold LEFT/RIGHT step sideways",
    "HOLD switch: pause",
    "",
    "Walk into a step to climb it.",
    "Look down and place to pillar up.",
    "Tap a table or furnace to craft.",
    "Eat: hold food, tap SELECT.",
    "TNT: tap it to light it.",
};

static void help_text(int i, char *buf, int len)
{
    strlcpy(buf, help_lines[i], len);
}

bool ui_help(void)
{
    struct ui_list l;

    memset(&l, 0, sizeof(l));
    l.title = "HOW TO PLAY";
    l.count = sizeof(help_lines) / sizeof(help_lines[0]);
    l.text = help_text;

    ui_settle();
    for (;;)
    {
        int r = list_run(&l);
        if (r == UI_USB)
            return false;
        if (r == UI_BACK || r >= 0)
            return true;
    }
}

/* pause */

enum
{
    P_RESUME, P_INVENTORY, P_CRAFT, P_MODE, P_FLY, P_TIME, P_SETTINGS,
    P_HELP, P_SAVE, P_NEW, P_QUIT, P_QUIT_NOSAVE,
};

static int pause_rows[16];
static int pause_n;

static void pause_text(int i, char *buf, int len)
{
    static const char *const names[] = {
        "Resume", "Inventory", "Crafting", NULL, NULL, "Time: make it",
        "Settings", "How to play", "Save world", "New world",
        "Save and quit", "Quit without saving",
    };
    int row = pause_rows[i];

    if (row == P_MODE)
        snprintf(buf, len, "Mode: %s", cg.creative ? "Creative" : "Survival");
    else if (row == P_FLY)
        snprintf(buf, len, "Flying: %s", cg.pl.flying ? "On" : "Off");
    else if (row == P_TIME)
    {
        bool night = cr_sky_level(cw.ticks) < 10;
        snprintf(buf, len, "Time: make it %s", night ? "day" : "night");
    }
    else
        strlcpy(buf, names[row], len);
}

static void pause_build(void)
{
    pause_n = 0;
    pause_rows[pause_n++] = P_RESUME;
    pause_rows[pause_n++] = P_INVENTORY;
    if (!cg.creative)
        pause_rows[pause_n++] = P_CRAFT;
    pause_rows[pause_n++] = P_MODE;
    if (cg.creative)
    {
        pause_rows[pause_n++] = P_FLY;
        pause_rows[pause_n++] = P_TIME;
    }
    pause_rows[pause_n++] = P_SETTINGS;
    pause_rows[pause_n++] = P_HELP;
    pause_rows[pause_n++] = P_SAVE;
    pause_rows[pause_n++] = P_NEW;
    pause_rows[pause_n++] = P_QUIT;
    pause_rows[pause_n++] = P_QUIT_NOSAVE;
}

int ui_pause(void)
{
    struct ui_list l;

    memset(&l, 0, sizeof(l));
    l.title = "PAUSED";
    l.text = pause_text;

    ui_settle();
    for (;;)
    {
        int r;

        pause_build();
        l.count = pause_n;
        r = list_run(&l);
        if (r == UI_USB)
            return PAUSE_USB;
        if (r == UI_BACK || r == UI_PLAY)
            return PAUSE_RESUME;
        if (r < 0)
            continue;

        switch (pause_rows[r])
        {
            case P_RESUME:
                return PAUSE_RESUME;
            case P_INVENTORY:
                if (!ui_inventory())
                    return PAUSE_USB;
                return PAUSE_RESUME;
            case P_CRAFT:
                if (!ui_crafting(false))
                    return PAUSE_USB;
                break;
            case P_MODE:
                cg.creative = !cg.creative;
                if (!cg.creative)
                    cg.pl.flying = false;
                break;
            case P_FLY:
                cg.pl.flying = !cg.pl.flying;
                cg.pl.body.vy = 0;
                break;
            case P_TIME:
                if (cr_sky_level(cw.ticks) < 10)
                    cw.ticks = (cw.ticks / CW_DAY + 1) * CW_DAY + CW_DAY / 50;
                else
                    cw.ticks = (cw.ticks / CW_DAY) * CW_DAY + CW_DAY * 6 / 10;
                break;
            case P_SETTINGS:
                if (!ui_settings())
                    return PAUSE_USB;
                break;
            case P_HELP:
                if (!ui_help())
                    return PAUSE_USB;
                break;
            case P_SAVE:
                ui_progress("Saving", 0);
                hud_toast(craft_save() ? "World saved" : "Could not save!");
                return PAUSE_RESUME;
            case P_NEW:
                return PAUSE_NEW_WORLD;
            case P_QUIT:
                return PAUSE_QUIT;
            case P_QUIT_NOSAVE:
                return PAUSE_QUIT_NOSAVE;
        }
    }
}

/* death */

bool ui_death(void)
{
    int k;

    ui_settle();
    for (;;)
    {
        draw_backdrop();
        hud_fill(0, 0, LCD_WIDTH, LCD_HEIGHT, cr_rgb(120, 0, 0), 10);
        title("YOU DIED!", 80);
        lcd_setfont(FONT_UI);
        hud_text_center(130, "Select: respawn", 0xffff);
        lcd_setfont(FONT_SYSFIXED);
        lcd_update();
        k = ui_key(HZ);
        if (k == K_USB)
            return false;
        if (k == K_SELECT)
            return true;
    }
}

/* title and new world */

static bool title_continue, title_large;
static int title_rows[5], title_n;

static void title_text(int i, char *buf, int len)
{
    static const char *const names[] = {
        "Continue", "New world", "Settings", "How to play", "Quit",
    };
    strlcpy(buf, names[title_rows[i]], len);
}

static void title_footer(int sel, char *buf, int len)
{
    (void)sel;
    strlcpy(buf, "Music keeps playing while you play", len);
}

int ui_new_world(bool large_ok)
{
    static const char *const sizes[] = { "Small world (128x128)",
                                         "Large world (256x256)" };
    int k, sel = large_ok ? 1 : 0;

    ui_settle();
    for (;;)
    {
        int i;
        draw_dirt();
        title("NEW WORLD", 30);
        lcd_setfont(FONT_UI);
        for (i = 0; i < (large_ok ? 2 : 1); i++)
        {
            int y = 90 + i * 34;
            hud_fill(30, y, LCD_WIDTH - 60, 28, i == sel ? cr_rgb(70, 90, 160)
                                                         : 0, 20);
            hud_text_center(y + 6, sizes[i], 0xffff);
        }
        lcd_setfont(FONT_SYSFIXED);
        hud_text_center(LCD_HEIGHT - 30, "This replaces the saved world",
                        cr_rgb(255, 200, 120));
        lcd_update();

        k = ui_key(HZ);
        if (k == K_USB)
            return -1;
        if (k == K_BACK)
            return 0;
        if ((k == K_UP || k == K_DOWN) && large_ok)
            sel ^= 1;
        if (k == K_SELECT)
            return sel ? 8 : 7;
    }
}

int ui_title(bool can_continue, bool large_ok)
{
    struct ui_list l;

    title_continue = can_continue;
    title_large = large_ok;
    title_n = 0;
    if (can_continue)
        title_rows[title_n++] = 0;
    title_rows[title_n++] = 1;
    title_rows[title_n++] = 2;
    title_rows[title_n++] = 3;
    title_rows[title_n++] = 4;

    memset(&l, 0, sizeof(l));
    l.count = title_n;
    l.text = title_text;
    l.footer = title_footer;

    backdrop = NULL;
    for (;;)
    {
        int r = list_run(&l), w;
        if (r == UI_USB)
            return -2;
        if (r == UI_BACK)
            return -1;
        if (r < 0)
            continue;
        switch (title_rows[r])
        {
            case 0:
                return 0;
            case 1:
                w = ui_new_world(title_large);
                if (w < 0)
                    return -2;
                if (w)
                    return w == 8 ? 2 : 1;
                break;
            case 2:
                if (!ui_settings())
                    return -2;
                break;
            case 3:
                if (!ui_help())
                    return -2;
                break;
            default:
                return -1;
        }
    }
}

void ui_progress(const char *what, int pct)
{
    char buf[32];
    int w = 200, x = (LCD_WIDTH - w) / 2, y = 130;

    draw_dirt();
    logo(50);
    lcd_setfont(FONT_UI);
    snprintf(buf, sizeof(buf), "%s...", what);
    hud_text_center(100, buf, 0xffff);
    lcd_setfont(FONT_SYSFIXED);
    hud_fill(x, y, w, 8, cr_rgb(40, 40, 40), 32);
    hud_fill(x, y, w * clampi(pct, 0, 100) / 100, 8, cr_rgb(110, 200, 90), 32);
    lcd_update();
}
