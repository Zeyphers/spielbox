/* Runs a Rockbox plugin game linked into the core: plugin_crt0.c's exit()
 * and atexit(), plugin.c's buffer, and the screen handed over and back. */
#include <setjmp.h>
#include "games/rockbox/rbport.h"
#include "games/rockbox/lib/pluginlib_exit.h"

#define EXIT_MAGIC 0x0CDEBABE

static jmp_buf exit_env;
static void (*atexit_handler)(void);
static int buf_handle;
static int audio_handle;
static int big_handles[8];
static int big_count;
static char cur_file[MAX_PATH];

int rb_atexit(void (*fn)(void))
{
    if (atexit_handler)
        return -1;
    atexit_handler = fn;
    return 0;
}

void rbport_exit(int status)
{
    longjmp(exit_env, status != 0 ? status : EXIT_MAGIC);
    __builtin_unreachable();
}

void rbport__exit(int status)
{
    atexit_handler = NULL;
    rbport_exit(status);
}

static void cleanup_wrapper(void *param)
{
    (void)param;
    if (atexit_handler)
        atexit_handler();
}

void exit_on_usb(int button)
{
    long result = default_event_handler_ex(button, cleanup_wrapper, NULL);
    if (result == SYS_USB_CONNECTED)
        rbport__exit(PLUGIN_USB_CONNECTED);
    else if (result == SYS_POWEROFF || result == SYS_REBOOT)
        rbport__exit(PLUGIN_POWEROFF);
}

void *plugin_get_buffer(size_t *buffer_size)
{
    if (buf_handle <= 0)
    {
        buf_handle = core_alloc(PLUGIN_BUFFER_SIZE);
        if (buf_handle <= 0)
        {
            *buffer_size = 0;
            return NULL;
        }
        core_pin(buf_handle);
    }
    *buffer_size = PLUGIN_BUFFER_SIZE;
    return core_get_data(buf_handle);
}

void *plugin_get_audio_buffer(size_t *buffer_size)
{
    static size_t size;

    if (audio_handle <= 0)
    {
        audio_stop();
        audio_handle = core_alloc_maximum(&size, NULL);
        if (audio_handle <= 0)
        {
            if (buffer_size)
                *buffer_size = 0;
            return NULL;
        }
        core_pin(audio_handle);
    }
    if (buffer_size)
        *buffer_size = size;
    return core_get_data(audio_handle);
}

void plugin_release_audio_buffer(void)
{
    if (audio_handle > 0)
    {
        core_unpin(audio_handle);
        audio_handle = core_free(audio_handle);
    }
}

void *rbport_calloc(size_t size)
{
    int handle;

    if (big_count == (int)ARRAYLEN(big_handles)
        || (handle = core_alloc(size)) <= 0)
    {
        splash(HZ * 2, "Not enough memory for this game");
        rbport__exit(PLUGIN_ERROR);
    }
    core_pin(handle);
    big_handles[big_count++] = handle;
    return memset(core_get_data(handle), 0, size);
}

const char *plugin_get_current_filename(void)
{
    return cur_file;
}

static void screen_take(bool on)
{
    static struct viewport vp;
    if (on)
    {
        viewportmanager_theme_enable(SCREEN_MAIN, false, &vp);
        lcd_set_backdrop(NULL);
        lcd_set_viewport(NULL);
    }
    else
    {
        lcd_set_viewport(NULL);
        lcd_set_drawmode(DRMODE_SOLID);
        lcd_setfont(FONT_UI);
        lcd_set_foreground(global_settings.fg_color);
        lcd_set_background(global_settings.bg_color);
        backlight_set_timeout(global_settings.backlight_timeout);
        viewportmanager_theme_undo(SCREEN_MAIN, true);
    }
}

int rbport_run(enum plugin_status (*start)(const void *), const char *name,
               const char *param)
{
    enum plugin_status ret;
    int exit_ret;

    snprintf(cur_file, sizeof(cur_file), PLUGIN_GAMES_DIR "/%s.rock", name);
    atexit_handler = NULL;
    push_current_activity(ACTIVITY_PLUGIN);
    screen_take(true);

    exit_ret = setjmp(exit_env);
    if (exit_ret == 0)
        ret = start(param);
    else if (exit_ret == EXIT_MAGIC)
        ret = PLUGIN_OK;
    else if (exit_ret < INTERNAL_PLUGIN_RETVAL_START)
        ret = PLUGIN_ERROR;
    else
        ret = (enum plugin_status)exit_ret;

    if (atexit_handler)
        atexit_handler();
    atexit_handler = NULL;

    if (buf_handle > 0)
    {
        core_unpin(buf_handle);
        buf_handle = core_free(buf_handle);
    }
    plugin_release_audio_buffer();
    while (big_count > 0)
    {
        int handle = big_handles[--big_count];
        core_unpin(handle);
        core_free(handle);
    }
    screen_take(false);
    pop_current_activity();

    return ret == PLUGIN_USB_CONNECTED ? GO_TO_ROOT : GO_TO_PREVIOUS;
}
