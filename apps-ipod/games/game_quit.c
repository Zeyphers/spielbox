#include "config.h"
#include "kernel.h"
#include "button.h"
#include "games/game_quit.h"
#ifdef SIMULATOR
#include <stdlib.h>
#endif

#define CHORD     (BUTTON_MENU | BUTTON_SELECT)
#define HOLD_TICKS HZ

static int held;
static volatile bool requested;
static bool nudge;
static int nudged;
#ifdef SIMULATOR
/* GAME_QUIT_AFTER=<ticks>: the chord, that long after a game starts. The
 * harness's presses are queue events, which button_status() never sees. */
static long sim_at;
#endif

static void watch(void)
{
    if ((button_status() & CHORD) == CHORD)
    {
        if (++held >= HOLD_TICKS)
            requested = true;
    }
    else
        held = 0;
    /* Menu, now and then, backs a game out of any standard menu it is in,
     * to where it reads the buttons and sees the request. */
    if (requested && nudge && (nudged++ % (HZ / 2)) == 0)
    {
        button_queue_post(BUTTON_MENU, 0);
        button_queue_post(BUTTON_MENU | BUTTON_REL, 0);
    }
#ifdef SIMULATOR
    if (sim_at && TIME_AFTER(current_tick, sim_at))
        requested = true;
#endif
}

void game_quit_arm(void)
{
    held = 0;
    requested = false;
    nudge = false;
    nudged = 0;
#ifdef SIMULATOR
    sim_at = getenv("GAME_QUIT_AFTER") ?
             current_tick + atoi(getenv("GAME_QUIT_AFTER")) : 0;
#endif
    tick_add_task(watch);
}

void game_quit_disarm(void)
{
    tick_remove_task(watch);
    if (requested)
    {
        while (button_status() & CHORD)
            sleep(HZ / 20);
        button_clear_queue();
    }
    requested = false;
}

void game_quit_force(void)
{
    requested = true;
}

void game_quit_nudge_menus(void)
{
    nudge = true;
}

bool game_quit_requested(void)
{
    return requested;
}
