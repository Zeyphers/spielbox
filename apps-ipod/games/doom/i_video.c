// Emacs style mode select   -*- C++ -*- 
//-----------------------------------------------------------------------------
//
// Copyright (C) 1993-1996 by id Software, Inc.
//
// This source is available for distribution and/or modification
// only under the terms of the DOOM Source Code License as
// published by id Software. All rights reserved.
//
// DESCRIPTION:
//	Headless video backend. Keeps the 8-bit framebuffer and the
//	current palette, and hands each finished frame to a sink the
//	platform layer installs. No X11, no SDL, no floating point.
//
//-----------------------------------------------------------------------------

#include <string.h>

#include "doomdef.h"
#include "v_video.h"
#include "i_video.h"


static byte		palette[768];
static void		(*frame_sink)(const byte *fb, const byte *pal);
static void		(*palette_sink)(const byte *pal);


void I_SetFrameSink (void (*sink)(const byte *fb, const byte *pal))
{
    frame_sink = sink;
}


void I_SetPaletteSink (void (*sink)(const byte *pal))
{
    palette_sink = sink;
}


void I_InitGraphics (void)
{
}


void I_ShutdownGraphics (void)
{
}


void I_SetPalette (byte *pal)
{
    memcpy (palette, pal, sizeof(palette));
    if (palette_sink)
	palette_sink (palette);
}


void I_UpdateNoBlit (void)
{
}


void I_FinishUpdate (void)
{
    if (frame_sink)
	frame_sink (screens[0], palette);
}


void I_WaitVBL (int count)
{
    (void)count;
}


void I_ReadScreen (byte *scr)
{
    memcpy (scr, screens[0], SCREENWIDTH*SCREENHEIGHT);
}


void I_BeginRead (void)
{
}


void I_EndRead (void)
{
}
