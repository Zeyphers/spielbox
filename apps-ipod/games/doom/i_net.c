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
//	Single player network backend. No sockets are opened; the engine
//	still uses the doomcom tic plumbing for its local player.
//
//-----------------------------------------------------------------------------

#include <stdlib.h>
#include <string.h>

#include "doomdef.h"
#include "doomstat.h"
#include "i_system.h"
#include "d_net.h"
#include "i_net.h"


void I_InitNetwork (void)
{
    doomcom = malloc (sizeof(*doomcom));
    if (!doomcom)
	I_Error ("I_InitNetwork: couldn't allocate doomcom");
    memset (doomcom, 0, sizeof(*doomcom));

    doomcom->id = DOOMCOM_ID;
    doomcom->ticdup = 1;
    doomcom->extratics = 0;
    doomcom->numplayers = 1;
    doomcom->numnodes = 1;
    doomcom->consoleplayer = 0;
    doomcom->deathmatch = 0;

    netgame = false;
}


void I_NetCmd (void)
{
    I_Error ("I_NetCmd: network play is not available in this build");
}
