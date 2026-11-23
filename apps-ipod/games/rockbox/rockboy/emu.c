#include "rockmacros.h"
#include "defs.h"
#include "regs.h"
#include "hw.h"
#include "cpu-gb.h"
#include "mem.h"
#include "lcd-gb.h"
#include "sound.h"
#include "rtc-gb.h"
#include "pcm.h"
#include "fb.h"
#include "games/games_test.h"

/* Device tests only: where each two seconds went, in the test log. */
#if defined(UNDERTALE_DEVTEST) && !defined(SIMULATOR)
#define PERF 1
#define NOW() ((unsigned long)USEC_TIMER)
static unsigned long perf_cpu, perf_snd, perf_wait, perf_t0;
static int perf_frames, perf_drawn;
#define PERF_ADD(v, t) ((v) += NOW() - (t))
#else
#define PERF 0
#define NOW() 0UL
#define PERF_ADD(v, t) ((void)(t))
#endif
#include "emu.h"

/*
 * emu_reset is called to initialize the state of the emulated
 * system. It should set cpu registers, hardware registers, etc. to
 * their appropriate values at powerup time.
 */

void emu_reset(void)
{
    hw_reset();
    lcd_reset();
    cpu_reset();
    mbc_reset();
    sound_reset();
}

static void emu_step(void)
{
    cpu_emulate(cpu.lcdc);
}

/* This mess needs to be moved to another module; it's just here to
 * make things work in the mean time. */
void emu_run(void)
{
    int framesin=0,frames=0,timeten=current_tick, timehun=current_tick;

    setvidmode();
    vid_begin();
    lcd_begin();
#ifdef HAVE_ADJUSTABLE_CPU_FREQ
    cpu_boost(true);
#endif
#ifdef HAVE_LCD_COLOR
    set_pal();
#endif

#if PERF
    perf_t0 = NOW();
#endif
    while(!shut)
    {
        unsigned long t = NOW();

        cpu_emulate(2280);
        while (R_LY > 0 && R_LY < 144)
            emu_step();
        PERF_ADD(perf_cpu, t);

        rtc_tick();

        if (options.sound || !plugbuf)
		{
            t = NOW();
            sound_mix();
            PERF_ADD(perf_snd, t);
            t = NOW();
            rockboy_pcm_submit();
            PERF_ADD(perf_wait, t);
		}

        doevents();
        vid_begin();

        if (!(R_LCDC & 0x80))
            cpu_emulate(32832);
        
        while (R_LY > 0) /* wait for next frame */
        {
            emu_step();
            yield();
        }

        frames++;
        framesin++;
#if PERF
        perf_frames++;
        if (fb.enabled)
            perf_drawn++;
        if (NOW() - perf_t0 >= 2000000)
        {
            unsigned long all = NOW() - perf_t0;

            extern unsigned long perf_render, perf_scale, perf_blit;

            games_test_log("rockboy fps %d drawn %d skip %d cpu %lu%% "
                           "(render %lu%% scale %lu%% blit %lu%%) "
                           "sound %lu%% wait %lu%%\n",
                           perf_frames / 2, perf_drawn / 2, options.frameskip,
                           perf_cpu / (all / 100), perf_render / (all / 100),
                           perf_scale / (all / 100), perf_blit / (all / 100),
                           perf_snd / (all / 100), perf_wait / (all / 100));
            perf_render = perf_scale = perf_blit = 0;
            perf_frames = perf_drawn = 0;
            perf_cpu = perf_snd = perf_wait = 0;
            perf_t0 = NOW();
        }
#endif

        if(current_tick-timeten>=10)
        {
            timeten=current_tick;
            if(framesin<6) options.frameskip++;
            if(framesin>6) options.frameskip--;
            if(options.frameskip>options.maxskip) options.frameskip=options.maxskip;
            /* Every other frame at most: drawing a frame on this LCD costs
             * about as much as emulating one, and at full speed the sound
             * keeps its buffer fed. */
            if(options.frameskip<1) options.frameskip=1;
            framesin=0;
        }

        if(options.showstats)
            if(current_tick-timehun>=100)
            {
                options.fps=frames;
                frames=0;
                timehun=current_tick;
            }
    }

#ifdef HAVE_ADJUSTABLE_CPU_FREQ
    cpu_boost(false);
#endif
}
