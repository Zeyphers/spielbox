// Emacs style mode select   -*- C++ -*- 
//-----------------------------------------------------------------------------
//
// DESCRIPTION:
//	stdio for the three builds of the engine. The host and the simulator
//	use the real one. Rockbox on the player has no FILE streams, so the
//	debug prints and the DOS-era stream calls become no-ops; all file
//	access goes through I_File* there.
//
//-----------------------------------------------------------------------------

#ifndef __DOOM_STDIO__
#define __DOOM_STDIO__

#include <stdio.h>

#if defined(ROCKBOX) && !defined(SIMULATOR)

typedef void FILE;

#define stdout ((FILE *)0)
#define stderr ((FILE *)0)

#define printf(...) ((void)0)
#define fprintf(...) ((void)0)
#define vfprintf(...) ((void)0)
#define fopen(...) ((FILE *)0)
#define fclose(...) 0
#define fread(...) 0
#define fwrite(...) 0
#define fseek(...) 0
#define ftell(...) 0
#define fflush(...) 0
#define setbuf(...) ((void)0)
#define getchar() (-1)
#define getenv(name) ((char *)0)

#endif /* ROCKBOX && !SIMULATOR */

#endif /* __DOOM_STDIO__ */
