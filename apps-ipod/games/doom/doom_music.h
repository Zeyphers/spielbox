/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * MUS music through the DOSBox DBOPL core. This half is engine-side and
 * has no Rockbox dependencies, so the headless host build uses it too.
 ****************************************************************************/

#ifndef DOOM_MUSIC_H
#define DOOM_MUSIC_H

#include <stdint.h>

void MUS_Init(void);
void MUS_Shutdown(void);
int MUS_Register(const void *data);
void MUS_Unregister(void);
void MUS_Play(int looping);
void MUS_Stop(void);
void MUS_Pause(int paused);
void MUS_SetVolume(int volume);
void MUS_Render(int32_t *out, int frames);
int MUS_IsPlaying(void);

#endif /* DOOM_MUSIC_H */
