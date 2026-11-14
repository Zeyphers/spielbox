/***************************************************************************
 * Original code from RockBox
 * was: apps/gui/usb_screen.h
 * Copyright (C) 2002 Björn Stenberg
 * GNU General Public License (version 2+)
 *
 * Interface to usb_screen.c.
 ****************************************************************************/
#ifndef _USB_SCREEN_H_
#define _USB_SCREEN_H_

#include <stdint.h>

extern void gui_usb_screen_run(bool early_usb, intptr_t seqnum);
/* For the next run only: when the host ejects the drive, leave USB mode as
 * if the cable had been pulled. Undertale's test builds use it; no other
 * build has it. */
#ifdef UNDERTALE_DEVTEST
void gui_usb_screen_leave_on_eject(bool leave);
#else
static inline void gui_usb_screen_leave_on_eject(bool leave)
{
    (void)leave;
}
#endif

#endif

