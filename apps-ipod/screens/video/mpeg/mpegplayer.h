/***************************************************************************
 * Original code from RockBox
 * was: apps/plugins/mpegplayer/mpegplayer.h
 *
 * PodBox core port: the plugin container is gone, so this header is the
 * umbrella the engine files include instead of plugin.h. It fixes the
 * memory allotments, carries the two playback flags the engine reads,
 * and declares the big-buffer hook the UI side provides (core_alloc
 * memory taken after music is stopped -- see video_play.c).
 ****************************************************************************/
#ifndef MPEGPLAYER_H
#define MPEGPLAYER_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "config.h"
#include "system.h"
#include "kernel.h"
#include "thread.h"
#include "file.h"
#include "lcd.h"
#include "font.h"
#include "button.h"
#include "sound.h"
#include "audio.h"
#include "storage.h"
#include "debug.h"
#include "pcm_mixer.h"
#include "misc.h"
#include "audio/pcmbuf.h"
#include "widgets/splash.h"
#include "string-extra.h"
#include "core_alloc.h"
#include "system/volume.h"
#include "audio/sound_feedback.h"
#include "dsp_core.h"
#include "tdspeed.h"

/* Both players are colour; the grey paths of the original are gone. */
#ifndef HAVE_LCD_COLOR
#error "mpegplayer port requires HAVE_LCD_COLOR"
#endif

/* thread.h already defines trigger_cpu_boost()/cancel_cpu_boost() as empty
 * where the boost API does not exist. */

/* Should be enough for now */
#define MPEGPLAYER_MAX_STREAMS 4

/* Memory allotments for various subsystems */
#define MIN_MEMMARGIN (4*1024)

/** Video thread **/
#define LIBMPEG2_ALLOC_SIZE (2*1024*1024)

/** MPEG audio buffer **/
#define AUDIOBUF_GUARD_SIZE (MPA_MAX_FRAME_SIZE + 2*MAD_BUFFER_GUARD)
#define AUDIOBUF_SIZE       (64*1024)
#define AUDIOBUF_ALLOC_SIZE (AUDIOBUF_SIZE+AUDIOBUF_GUARD_SIZE)

/** PCM buffer **/
#define CLOCK_RATE 44100 /* Our clock rate in ticks/second (samplerate) */

/* Define this as "1" to have a test tone instead of silence clip */
#define SILENCE_TEST_TONE 0

/* NOTE: Sizes make no frame header allowance when considering duration */
#define PCMOUT_BUFSIZE       (CLOCK_RATE/2*4) /* 1/2s */
#define PCMOUT_GUARD_SIZE    (PCMOUT_BUFSIZE) /* guarantee contiguous sizes */
#define PCMOUT_ALLOC_SIZE    (PCMOUT_BUFSIZE + PCMOUT_GUARD_SIZE)
                             /* Start pcm playback @ 25% full */
#define PCMOUT_PLAY_WM       (PCMOUT_BUFSIZE/4)
#define PCMOUT_LOW_WM        (0)

/** disk buffer **/
#define DISK_BUF_LOW_WATERMARK (1024*1024)
/* 65535+6 is required since each PES has a 6 byte header with a 16 bit
 * packet length field */
#define DISK_GUARDBUF_SIZE     ALIGN_UP(65535+6, 4)

/* Playback flags the engine reads. The old menus are gone; these stay at
 * their defaults and the UI in video_play.c owns everything else. */
struct mpeg_settings {
    int limitfps;   /* limit decoding to the stream frame rate */
    int skipframes; /* drop frames to keep audio in sync */
    int showfps;    /* unused; kept so engine references still compile */
};

extern struct mpeg_settings mpeg_settings;

/* Big buffer for the engine, provided by video_play.c. Valid between
 * video_engine_take() and video_engine_give_back(). */
void *video_engine_buffer(size_t *size_out);
bool video_engine_take(void);
void video_engine_give_back(void);

#include "libmpeg2/mpeg2.h"
#include "video_out.h"
#include "mpeg_stream.h"
#include "mpeg_misc.h"
#include "mpeg_alloc.h"
#include "stream_thread.h"
#include "parser.h"
#include "pcm_output.h"
#include "disk_buf.h"
#include "stream_mgr.h"

#define LCD_ENABLE_EVENT_0 MAKE_SYS_EVENT(SYS_EVENT_CLS_PRIVATE, 0)
#define LCD_ENABLE_EVENT_1 MAKE_SYS_EVENT(SYS_EVENT_CLS_PRIVATE, 1)

#endif /* MPEGPLAYER_H */
