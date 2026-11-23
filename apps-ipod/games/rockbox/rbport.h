/* What a Rockbox plugin game expects of plugin.h, for one linked into the
 * core. The games' rb->foo calls are plain calls to the core's foo, and
 * plugin_start is renamed per game and run by rbport_run(). */
#ifndef RBPORT_H
#define RBPORT_H

#include <stdbool.h>
#include <inttypes.h>
#include <sys/types.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include "string-extra.h"
#include "gcc_extensions.h"
#include "config.h"
#include "system.h"
#include "file.h"
#include "dir.h"
#include "general.h"
#include "kernel.h"
#include "thread.h"
#include "button.h"
#include "usb.h"
#include "font.h"
#include "lcd.h"
#include "backlight.h"
#include "sound.h"
#include "audio.h"
#include "pcm_mixer.h"
#include "rbpaths.h"
#include "core_alloc.h"
#include "timefuncs.h"
#include "rbunicode.h"
#include "lang.h"
#include "root_menu.h"
#include "input/action.h"
#include "speech/talk.h"
#include "api/misc.h"
#include "api/screens.h"
#include "settings/settings.h"
#include "draw/screen_access.h"
#include "draw/viewport.h"
#include "draw/scrollbar.h"
#include "draw/bmp.h"
#include "widgets/menu.h"
#include "widgets/list.h"
#include "widgets/splash.h"
#include "widgets/yesno.h"
#include "widgets/keyboard.h"
#include "widgets/option_select.h"
#include "system/activity.h"
#include "system/shutdown.h"
#include "playlist/playlist.h"
#include "audio/pcmbuf.h"
#include "screens/browse/browser.h"

#define DEBUGF(...) do { } while (0)
#define LDEBUGF(...) do { } while (0)
#define LOGF(...) do { } while (0)

#define INTERNAL_PLUGIN_RETVAL_START 0x100
enum plugin_status {
    PLUGIN_OK = 0,
    PLUGIN_USB_CONNECTED = INTERNAL_PLUGIN_RETVAL_START,
    PLUGIN_POWEROFF,
    PLUGIN_GOTO_WPS,
    PLUGIN_GOTO_PLUGIN,
    PLUGIN_GOTO_ROOT,
    PLUGIN_ERROR = -1,
};

/* The game's buffer: one core_alloc() per launch, freed by rbport_run(). */
void *plugin_get_buffer(size_t *buffer_size);
/* Everything the core can spare, with playback stopped; freed the same way. */
void *plugin_get_audio_buffer(size_t *buffer_size);
void plugin_release_audio_buffer(void);
/* A game's big arrays, zeroed, for this launch only: taken when it starts
 * rather than held in the firmware's RAM all the time. Leaves the game with
 * a splash when the memory is not there. */
void *rbport_calloc(size_t size);
/* The path upstream's game had, which names its .cfg and .score files. */
const char *plugin_get_current_filename(void);

/* Menu and Select held leaves the game the way exit() does, at its next
 * read of the buttons (see games/game_quit.h). The emulators handle the
 * chord themselves, through their own Quit, so their saves are written. */
#ifndef RBPORT_OWN_QUIT
long rbport_button_get(bool block);
long rbport_button_get_w_tmo(int ticks);
int rbport_button_status(void);
int rbport_get_action(int context, int timeout);
int rbport_get_custom_action(int context, int timeout,
        const struct button_mapping *(*get_context_map)(int));
#define button_get(b) rbport_button_get(b)
#define button_get_w_tmo(t) rbport_button_get_w_tmo(t)
#define button_status() rbport_button_status()
#define get_action(c, t) rbport_get_action(c, t)
#define get_custom_action(c, t, m) rbport_get_custom_action(c, t, m)
int rbport_do_menu(const struct menu_item_ex *menu, int *start_selected,
                   struct viewport parent[NB_SCREENS], bool hide_theme);
#define do_menu(m, s, p, h) rbport_do_menu(m, s, p, h)
#endif

/* Run a game's plugin_start, by name (rockblox -> "rockblox"), with the
 * theme off and the screen its own; an emulator's param is the ROM's path.
 * Returns a GO_TO_* for the menu. */
int rbport_run(enum plugin_status (*start)(const void *), const char *name,
               const char *param);

#endif
