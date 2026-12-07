/***************************************************************************
 * GNU General Public License (version 2+)
 *
 * What setup says and asks, in a window or in a terminal. The window is a
 * web view (WebKit, WebView2 or WebKitGTK) showing setup.html; the work runs
 * on its own thread and every call below is safe from it. Without a window
 * the same calls print and read lines.
 ****************************************************************************/

#ifndef SPIELBOX_UI_H
#define SPIELBOX_UI_H

#include <stdbool.h>
#include <stddef.h>

/* A task the window starts: "install", "undertale", "videos", "wikipedia",
 * "games" or "saves". Returns 0 on success. */
typedef int (*ui_task)(const char *name);

/* The iPods plugged in, one path a line, for the window to show. */
typedef void (*ui_list)(char *out, size_t len);

/* Opens the window and runs until it closes. False when this system cannot
 * show one, so the caller falls back to the terminal. */
bool ui_window(ui_task task, ui_list list);
bool ui_in_window(void);
#ifdef _WIN32
/* Setup is a windowed program on Windows: a terminal run attaches to the
 * terminal it came from, and `own` opens one of its own instead. */
void ui_console(bool own);
#endif

/* A new step of the task, and lines and progress under it. frac < 0 is
 * progress without a known end. */
void ui_step(const char *fmt, ...);
void ui_say(const char *fmt, ...);
/* A line like ui_say's that marks its step as failed. */
void ui_fail(const char *fmt, ...);
void ui_progress(double frac, const char *fmt, ...);

/* A question with buttons; the index of the one chosen, or -1 when the
 * window closed. The first choice is the default. A blank line splits a
 * bold title from smaller text, and a leading "[hold: menu center]" shows
 * the click wheel with those buttons lit (menu, next, prev, play, center). */
int ui_choose(const char *question, const char *const *choices, int n);
/* A question answered by typing a path; false when cancelled. */
bool ui_text(const char *question, char *out, size_t len);

/* The window's own file picker, for a folder or for files (and folders)
 * to convert: how many were handed to `add`, or -1 where it has none. Only
 * the macOS window has one; the caller runs the system's picker instead. */
int ui_pick(bool folder, const char *prompt,
            void (*add)(const char *path, void *arg), void *arg);

/* The task's last word: success or not, a headline and what to do next. */
void ui_done(bool ok, const char *title, const char *fmt, ...);

#endif
