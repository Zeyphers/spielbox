/***************************************************************************
 *             __________               __   ___.
 *   Open      \______   \ ____   ____ |  | _\_ |__   _______  ___
 *   Source     |       _//  _ \_/ ___\|  |/ /| __ \ /  _ \  \/  /
 *   Jukebox    |    |   (  <_> )  \___|    < | \_\ (  <_> > <  <
 *   Firmware   |____|_  /\____/ \___  >__|_ \|___  /\____/__/\_ \
 *                     \/            \/     \/    \/            \/
 *
 * Copyright (C) 2007 by Peter D'Hoye
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This software is distributed on an "AS IS" basis, WITHOUT WARRANTY OF ANY
 * KIND, either express or implied.
 *
 ****************************************************************************/

#include "games/rockbox/rbport.h"
#include "helper.h"

int talk_val(long n, int unit, bool enqueue)
{
    #define NODECIMALS 0
    return talk_value_decimal(n, unit, NODECIMALS, enqueue);
}

#ifdef HAVE_BACKLIGHT
/* Force the backlight on */
void backlight_force_on(void)
{
    backlight_set_timeout(0);
#if CONFIG_CHARGING
    backlight_set_timeout_plugged(0);
#endif /* CONFIG_CHARGING */
}

/* Turn off backlight timeout */
void backlight_ignore_timeout(void)
{
    if (global_settings.backlight_timeout > 0)
        backlight_set_timeout(0);
#if CONFIG_CHARGING
    if (global_settings.backlight_timeout_plugged > 0)
        backlight_set_timeout_plugged(0);
#endif /* CONFIG_CHARGING */
}

/*  Reset backlight operation to its settings */
void backlight_use_settings(void)
{
    backlight_set_timeout(global_settings.backlight_timeout);
#if CONFIG_CHARGING
    backlight_set_timeout_plugged(global_settings.
                                      backlight_timeout_plugged);
#endif /* CONFIG_CHARGING */
    backlight_set_on_button_hold(global_settings.backlight_on_button_hold);
}
#else /* HAVE_BACKLIGHT */
/* DUMMY FUNCTIONS */
void backlight_force_on(void){}
void backlight_ignore_timeout(void){}
void backlight_use_settings(void){}
#endif /* !HAVE_BACKLIGHT */

#ifdef HAVE_SW_POWEROFF
static bool original_sw_poweroff_state = true;

void sw_poweroff_disable(void)
{
    original_sw_poweroff_state = button_get_sw_poweroff_state();
    button_set_sw_poweroff_state(false);
}

void sw_poweroff_restore(void)
{
    button_set_sw_poweroff_state(original_sw_poweroff_state);
}
#else /* HAVE_SW_POWEROFF */
/* DUMMY FUNCTIONS */
void sw_poweroff_disable(void){}
void sw_poweroff_restore(void){}
#endif /* !HAVE_SW_POWEROFF */

#ifdef HAVE_REMOTE_LCD
/*  Force the backlight on */
void remote_backlight_force_on(void)
{
    remote_backlight_set_timeout(0);
#if CONFIG_CHARGING
    remote_backlight_set_timeout_plugged(0);
#endif /* CONFIG_CHARGING */
}

/* Turn off backlight timeout */
void remote_backlight_ignore_timeout(void)
{
    if (global_settings.remote_backlight_timeout > 0)
        remote_backlight_set_timeout(0);
#if CONFIG_CHARGING
    if (global_settings.remote_backlight_timeout_plugged > 0)
        remote_backlight_set_timeout_plugged(0);
#endif /* CONFIG_CHARGING */
}

/*  Reset backlight operation to its settings */
void remote_backlight_use_settings(void)
{
    remote_backlight_set_timeout(global_settings.
                                     remote_backlight_timeout);
#if CONFIG_CHARGING
    remote_backlight_set_timeout_plugged(global_settings. 
                                             remote_backlight_timeout_plugged);
#endif /* CONFIG_CHARGING */
#ifdef HAS_REMOTE_BUTTON_HOLD
    remote_backlight_set_on_button_hold(global_settings.remote_backlight_on_button_hold);
#endif
}
#else /* HAVE_REMOTE_LCD */
/* DUMMY FUNCTIONS */
void remote_backlight_force_on(void){}
void remote_backlight_ignore_timeout(void){}
void remote_backlight_use_settings(void){}
#endif /* !HAVE_REMOTE_LCD */

#ifdef HAVE_BUTTON_LIGHT
/*  Force the buttonlight on */
void buttonlight_force_on(void)
{
    buttonlight_set_timeout(0);
}

/*  Force the buttonlight off */
void buttonlight_force_off(void)
{
    buttonlight_set_timeout(-1);
}

/* Turn off backlight timeout */
void buttonlight_ignore_timeout(void)
{
    if (global_settings.buttonlight_timeout > 0)
        buttonlight_set_timeout(0);
}

/*  Reset buttonlight operation to its settings */
void buttonlight_use_settings(void)
{
    buttonlight_set_timeout(global_settings.buttonlight_timeout);
}
#else /* HAVE_BUTTON_LIGHT */
/* DUMMY FUNCTIONS */
void buttonlight_force_on(void){}
void buttonlight_force_off(void){}
void buttonlight_ignore_timeout(void){}
void buttonlight_use_settings(void){}
#endif /* !HAVE_BUTTON_LIGHT */

#ifdef HAVE_BACKLIGHT_BRIGHTNESS
void backlight_brightness_set(int brightness)
{
    backlight_set_brightness(brightness);
}

void backlight_brightness_use_setting(void)
{
    backlight_set_brightness(global_settings.brightness);
}
#else /* HAVE_BACKLIGHT_BRIGHTNESS */
/* DUMMY FUNCTIONS */
void backlight_brightness_set(int brightness)
{
    (void)brightness;
}
void backlight_brightness_use_setting(void){}

#endif /* !HAVE_BACKLIGHT_BRIGHTNESS */

#ifdef HAVE_BUTTONLIGHT_BRIGHTNESS
void buttonlight_brightness_set(int brightness)
{
    buttonlight_set_brightness(brightness);
}

void buttonlight_brightness_use_setting(void)
{
    buttonlight_set_brightness(global_settings.buttonlight_brightness);
}
#else /* HAVE_BUTTONLIGHT_BRIGHTNESS */
/* DUMMY FUNCTIONS */
void buttonlight_brightness_set(int brightness)
{
    (void)brightness;
}

void buttonlight_brightness_use_setting(void){}
#endif /* !HAVE_BUTTONLIGHT_BRIGHTNESS */
