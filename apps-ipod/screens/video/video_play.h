/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * Video playback: the screen that plays one clip. Play pauses and
 * resumes, Left/Right click through 2x/4x/16x rewind/forward by stepping
 * through keyframes, Select shows a status bar that hides itself after
 * three seconds, the wheel turns the volume, and Menu stops and goes
 * back to the list. The position is remembered per file.
 ****************************************************************************/
#ifndef VIDEO_PLAY_H
#define VIDEO_PLAY_H

/* Plays the file. Returns a root menu code for the list to act on. */
int video_play(const char *path);

#endif /* VIDEO_PLAY_H */
