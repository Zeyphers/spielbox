// Emacs style mode select   -*- C++ -*- 
//-----------------------------------------------------------------------------
//
// $Id:$
//
// Copyright (C) 1993-1996 by id Software, Inc.
//
// This source is available for distribution and/or modification
// only under the terms of the DOOM Source Code License as
// published by id Software. All rights reserved.
//
// The source is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// FITNESS FOR A PARTICULAR PURPOSE. See the DOOM Source Code License
// for more details.
//
//
// $Log:$
//
// DESCRIPTION:
//	Main loop menu stuff.
//	Default Config File.
//	PCX Screenshots.
//
//-----------------------------------------------------------------------------

static const char
rcsid[] = "$Id: m_misc.c,v 1.6 1997/02/03 22:45:10 b1 Exp $";

#include <stdlib.h>

#include <ctype.h>


#include "doomdef.h"

#include "z_zone.h"

#include "m_swap.h"
#include "m_argv.h"

#include "w_wad.h"

#include "i_system.h"
#include "i_video.h"
#include "v_video.h"

#include "hu_stuff.h"

// State.
#include "doomstat.h"

// Data.
#include "dstrings.h"

#include "m_misc.h"

//
// M_DrawText
// Returns the final X coordinate
// HU_Init must have been called to init the font
//
extern patch_t*		hu_font[HU_FONTSIZE];

int
M_DrawText
( int		x,
  int		y,
  boolean	direct,
  char*		string )
{
    int 	c;
    int		w;

    while (*string)
    {
	c = toupper(*string) - HU_FONTSTART;
	string++;
	if (c < 0 || c> HU_FONTSIZE)
	{
	    x += 4;
	    continue;
	}
		
	w = SHORT (hu_font[c]->width);
	if (x+w > SCREENWIDTH)
	    break;
	if (direct)
	    V_DrawPatchDirect(x, y, 0, hu_font[c]);
	else
	    V_DrawPatch(x, y, 0, hu_font[c]);
	x+=w;
    }

    return x;
}




//
// M_WriteFile
//
#ifndef O_BINARY
#define O_BINARY 0
#endif

boolean
M_WriteFile
( char const*	name,
  void*		source,
  int		length )
{
    int		handle;
    int		count;
	
    handle = I_FileOpen ( name, I_MODE_WRITE );

    if (handle == -1)
	return false;

    count = I_FileWrite (handle, source, length);
    I_FileClose (handle);
	
    if (count < length)
	return false;
		
    return true;
}


//
// M_ReadFile
//
int
M_ReadFile
( char const*	name,
  byte**	buffer )
{
    int	handle, count, length;
    byte		*buf;
	
    handle = I_FileOpen (name, I_MODE_READ);
    if (handle == -1)
	I_Error ("Couldn't read file %s", name);
    length = I_FileLength (handle);
    buf = Z_Malloc (length, PU_STATIC, NULL);
    count = I_FileRead (handle, buf, length);
    I_FileClose (handle);
	
    if (count < length)
	I_Error ("Couldn't read file %s", name);
		
    *buffer = buf;
    return length;
}


//
// DEFAULTS
//
int		usemouse;
int		usejoystick;

extern int	key_right;
extern int	key_left;
extern int	key_up;
extern int	key_down;

extern int	key_strafeleft;
extern int	key_straferight;

extern int	key_fire;
extern int	key_use;
extern int	key_strafe;
extern int	key_speed;

extern int	mousebfire;
extern int	mousebstrafe;
extern int	mousebforward;

extern int	joybfire;
extern int	joybstrafe;
extern int	joybuse;
extern int	joybspeed;

extern int	viewwidth;
extern int	viewheight;

extern int	mouseSensitivity;
extern int	showMessages;

extern int	detailLevel;

extern int	screenblocks;
extern int	autorun;

extern int	showMessages;

// machine-independent sound params
extern	int	numChannels;


// UNIX hack, to be removed.
#ifdef SNDSERV
extern char*	sndserver_filename;
extern int	mb_used;
#endif

#ifdef LINUX
char*		mousetype;
char*		mousedev;
#endif

extern char*	chat_macros[];



typedef struct
{
    char*	name;
    int*	location;		// non-NULL for integer settings
    char**	strlocation;		// non-NULL for string settings
    int		defaultvalue;
    char*	defaultstring;
    int		scantranslate;		// PC scan code hack
    int		untranslated;		// lousy hack
} default_t;

default_t	defaults[] =
{
    {"mouse_sensitivity",&mouseSensitivity, NULL, 5, NULL},
    {"sfx_volume",&snd_SfxVolume, NULL, 8, NULL},
    {"music_volume",&snd_MusicVolume, NULL, 8, NULL},
    {"show_messages",&showMessages, NULL, 1, NULL},
    
    {"key_right",&key_right, NULL, KEY_RIGHTARROW, NULL},
    {"key_left",&key_left, NULL, KEY_LEFTARROW, NULL},
    {"key_up",&key_up, NULL, KEY_UPARROW, NULL},
    {"key_down",&key_down, NULL, KEY_DOWNARROW, NULL},
    {"key_strafeleft",&key_strafeleft, NULL, ',', NULL},
    {"key_straferight",&key_straferight, NULL, '.', NULL},

    {"key_fire",&key_fire, NULL, KEY_RCTRL, NULL},
    {"key_use",&key_use, NULL, ' ', NULL},
    {"key_strafe",&key_strafe, NULL, KEY_RALT, NULL},
    {"key_speed",&key_speed, NULL, KEY_RSHIFT, NULL},

// UNIX hack, to be removed. 
#ifdef SNDSERV
    {"sndserver", NULL, &sndserver_filename, 0, "sndserver"},
    {"mb_used",&mb_used, NULL, 2, NULL},
#endif

    {"use_mouse",&usemouse, NULL, 1, NULL},
    {"mouseb_fire",&mousebfire, NULL, 0, NULL},
    {"mouseb_strafe",&mousebstrafe, NULL, 1, NULL},
    {"mouseb_forward",&mousebforward, NULL, 2, NULL},

    {"use_joystick",&usejoystick, NULL, 0, NULL},
    {"joyb_fire",&joybfire, NULL, 0, NULL},
    {"joyb_strafe",&joybstrafe, NULL, 1, NULL},
    {"joyb_use",&joybuse, NULL, 3, NULL},
    {"joyb_speed",&joybspeed, NULL, 2, NULL},

    {"autorun",&autorun, NULL, 1, NULL},
    {"screenblocks",&screenblocks, NULL, 10, NULL},
    {"detaillevel",&detailLevel, NULL, 0, NULL},

    {"snd_channels",&numChannels, NULL, 8, NULL},



    {"usegamma",&usegamma, NULL, 0, NULL},

    {"chatmacro0", NULL, &chat_macros[0], 0, HUSTR_CHATMACRO0 },
    {"chatmacro1", NULL, &chat_macros[1], 0, HUSTR_CHATMACRO1 },
    {"chatmacro2", NULL, &chat_macros[2], 0, HUSTR_CHATMACRO2 },
    {"chatmacro3", NULL, &chat_macros[3], 0, HUSTR_CHATMACRO3 },
    {"chatmacro4", NULL, &chat_macros[4], 0, HUSTR_CHATMACRO4 },
    {"chatmacro5", NULL, &chat_macros[5], 0, HUSTR_CHATMACRO5 },
    {"chatmacro6", NULL, &chat_macros[6], 0, HUSTR_CHATMACRO6 },
    {"chatmacro7", NULL, &chat_macros[7], 0, HUSTR_CHATMACRO7 },
    {"chatmacro8", NULL, &chat_macros[8], 0, HUSTR_CHATMACRO8 },
    {"chatmacro9", NULL, &chat_macros[9], 0, HUSTR_CHATMACRO9 }

};

int	numdefaults;
char*	defaultfile;


//
// M_SaveDefaults
//
void M_SaveDefaults (void)
{
    int		i;
    int		v;
    int		handle;
    int		len;
    char	line[256];
	
    handle = I_FileOpen (defaultfile, I_MODE_WRITE);
    if (handle == -1)
	return; // can't write the file, but don't complain
		
    for (i=0 ; i<numdefaults ; i++)
    {
	if (defaults[i].location)
	{
	    v = *defaults[i].location;
	    len = snprintf (line, sizeof(line), "%s\t\t%i\n",
			    defaults[i].name, v);
	}
	else
	    len = snprintf (line, sizeof(line), "%s\t\t\"%s\"\n",
			    defaults[i].name, *defaults[i].strlocation);
	if (len > 0)
	    I_FileWrite (handle, line, len);
    }
	
    I_FileClose (handle);
}


//
// M_LoadDefaults
//
extern byte	scantokey[128];

void M_LoadDefaults (void)
{
    int		i;
    int		len;
    int		handle;
    int		length;
    char	*buf, *p, *end, *nl;
    char	def[80];
    char	strparm[100];
    char*	newstring;
    int		parm;
    boolean	isstring;
    
    // set everything to base values
    numdefaults = sizeof(defaults)/sizeof(defaults[0]);
    for (i=0 ; i<numdefaults ; i++)
    {
	if (defaults[i].location)
	    *defaults[i].location = defaults[i].defaultvalue;
	else
	    *defaults[i].strlocation = defaults[i].defaultstring;
    }
    
    // check for a custom default file
    i = M_CheckParm ("-config");
    if (i && i<myargc-1)
    {
	defaultfile = myargv[i+1];
	printf ("	default file: %s\n",defaultfile);
    }
    else
	defaultfile = basedefault;
    
    // read the file in, overriding any set defaults
    handle = I_FileOpen (defaultfile, I_MODE_READ);
    if (handle == -1)
	return;

    length = I_FileLength (handle);
    if (length <= 0)
    {
	I_FileClose (handle);
	return;
    }

    buf = malloc (length + 1);
    if (!buf || I_FileRead (handle, buf, length) != length)
    {
	free (buf);
	I_FileClose (handle);
	return;
    }
    I_FileClose (handle);
    buf[length] = 0;
    end = buf + length;

    for (p = buf; p < end; p = nl + 1)
    {
	nl = strchr (p, '\n');
	if (!nl)
	    nl = end;
	else
	    *nl = 0;

	len = strlen (p);
	while (len > 0 && p[len-1] == '\r')
	    p[--len] = 0;

	isstring = false;
	newstring = NULL;
	if (sscanf (p, "%79s %[^\n]", def, strparm) == 2)
	{
	    len = strlen (strparm);
	    if (len >= 2 && strparm[0] == '"' && strparm[len-1] == '"')
	    {
		isstring = true;
		newstring = malloc (len - 1);
		if (newstring)
		{
		    memcpy (newstring, strparm + 1, len - 2);
		    newstring[len-2] = 0;
		}
	    }
	    else if (strparm[0] == '0' && strparm[1] == 'x')
		sscanf (strparm+2, "%x", &parm);
	    else
		sscanf (strparm, "%i", &parm);

	    for (i=0 ; i<numdefaults ; i++)
		if (!strcmp(def, defaults[i].name))
		{
		    if (!isstring)
		    {
			if (defaults[i].location)
			    *defaults[i].location = parm;
		    }
		    else if (defaults[i].strlocation)
			*defaults[i].strlocation = newstring;
		    break;
		}
	}
	if (newstring && i == numdefaults)
	    free (newstring);

	if (nl == end)
	    break;
    }

    free (buf);
}


//
// SCREEN SHOTS
//


typedef struct
{
    char		manufacturer;
    char		version;
    char		encoding;
    char		bits_per_pixel;

    unsigned short	xmin;
    unsigned short	ymin;
    unsigned short	xmax;
    unsigned short	ymax;
    
    unsigned short	hres;
    unsigned short	vres;

    unsigned char	palette[48];
    
    char		reserved;
    char		color_planes;
    unsigned short	bytes_per_line;
    unsigned short	palette_type;
    
    char		filler[58];
    unsigned char	data;		// unbounded
} pcx_t;


//
// WritePCXfile
//
void
WritePCXfile
( char*		filename,
  byte*		data,
  int		width,
  int		height,
  byte*		palette )
{
    int		i;
    int		length;
    pcx_t*	pcx;
    byte*	pack;
	
    pcx = Z_Malloc (width*height*2+1000, PU_STATIC, NULL);

    pcx->manufacturer = 0x0a;		// PCX id
    pcx->version = 5;			// 256 color
    pcx->encoding = 1;			// uncompressed
    pcx->bits_per_pixel = 8;		// 256 color
    pcx->xmin = 0;
    pcx->ymin = 0;
    pcx->xmax = SHORT(width-1);
    pcx->ymax = SHORT(height-1);
    pcx->hres = SHORT(width);
    pcx->vres = SHORT(height);
    memset (pcx->palette,0,sizeof(pcx->palette));
    pcx->color_planes = 1;		// chunky image
    pcx->bytes_per_line = SHORT(width);
    pcx->palette_type = SHORT(2);	// not a grey scale
    memset (pcx->filler,0,sizeof(pcx->filler));


    // pack the image
    pack = &pcx->data;
	
    for (i=0 ; i<width*height ; i++)
    {
	if ( (*data & 0xc0) != 0xc0)
	    *pack++ = *data++;
	else
	{
	    *pack++ = 0xc1;
	    *pack++ = *data++;
	}
    }
    
    // write the palette
    *pack++ = 0x0c;	// palette ID byte
    for (i=0 ; i<768 ; i++)
	*pack++ = *palette++;
    
    // write output file
    length = pack - (byte *)pcx;
    M_WriteFile (filename, pcx, length);

    Z_Free (pcx);
}


//
// M_ScreenShot
//
void M_ScreenShot (void)
{
    int		i;
    byte*	linear;
    char	lbmname[12];
    
    // munge planar buffer to linear
    linear = screens[2];
    I_ReadScreen (linear);
    
    // find a file name to save it to
    strcpy(lbmname,"DOOM00.pcx");
		
    for (i=0 ; i<=99 ; i++)
    {
	lbmname[4] = i/10 + '0';
	lbmname[5] = i%10 + '0';
	if (!I_FileExists(lbmname))
	    break;	// file doesn't exist
    }
    if (i==100)
	I_Error ("M_ScreenShot: Couldn't create a PCX");
    
    // save the pcx file
    WritePCXfile (lbmname, linear,
		  SCREENWIDTH, SCREENHEIGHT,
		  W_CacheLumpName ("PLAYPAL",PU_CACHE));
	
    players[consoleplayer].message = "screen shot";
}


