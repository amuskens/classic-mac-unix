/*
 * restrict.h - what a connection may still ask of the desktop once its
 * client has sent DESK_RESTRICT (docs/desktop.md, "Restricted clients").
 *
 * A program that reads what strangers send (Expedition, web_app.c)
 * confines itself, but it keeps its connection to the desktop, and the
 * desktop is root and takes every client of the session's user at its
 * word: it starts programs for Finder, gives a Mac frameless windows and
 * raw keys, and shows any Linux program the clipboard. So such a program
 * gives those up as well, before it reads anything, with a message that
 * cannot be taken back. After it the connection has:
 *
 *   - one window, with a frame and a title bar, drawn by damage messages
 *     (no raw input, no polling, no shape, not the desktop's or Finder's);
 *   - its title, its Edit menu state, and closing it;
 *   - menus of its own (DESK_MENU), with the same checks as any client's
 *     (wm_set_menu: bounded, the desktop's keys taken out). They are shown
 *     only while its window is in front, a pick goes back to it alone,
 *     and a File menu or an About item only moves its own items into the
 *     desktop's File or Apple menu (docs/sdk.md): nothing a taken-over
 *     page could not already do in its window. File > New Window of
 *     Expedition's window is the desktop's: the client cannot ask for it;
 *   - the clipboard as a Mac has it, and less: it sets it only while its
 *     window is in front and the user has pressed a key or a button there,
 *     as plain text only, and reads it only then too (clip.c).
 *
 * Every other message is refused with DESK_ERROR, also those added to the
 * protocol later: the list below says what is allowed, not what is not.
 * The client's own code sends none of them, so one that does has been
 * taken over: after a few the desktop closes its connection, and its
 * window with it (desk_restrict_drop).
 * Platform-free, for the host test (test_clip.c).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef DESK_RESTRICT_H
#define DESK_RESTRICT_H

#include "deskproto.h"

/* The window flags a restricted client may ask for: a window that takes
 * DESK_EV_RESIZE, with a resize box, and one of two roles that say only
 * which Dock tile the window belongs to (workspace.h). Expedition asks for
 * ZOOM, GROW and BROWSER; without BROWSER its window would get a tile by
 * its title, which is the page's, and the Dock's Expedition tile would
 * start a second Expedition instead of showing this one. The server keeps
 * a role only on a window wm_zoom_flags() accepts (wm.h): one role, with
 * ZOOM. */
#define DESK_RESTRICT_FLAGS (DESK_WF_ZOOM | DESK_WF_GROW | DESK_WF_TERMINAL | DESK_WF_BROWSER)

/* May a restricted connection send a message of this type at all? */
static inline int desk_restrict_may(unsigned type)
{
	switch (type) {
	case DESK_NEW_WINDOW:	/* see desk_restrict_window() */
	case DESK_DAMAGE:
	case DESK_TITLE:
	case DESK_DESTROY:
	case DESK_EDIT:
	case DESK_MENU:		/* checked in wm_set_menu() */
	case DESK_CLIP_SET:	/* see clip_set() */
	case DESK_CLIP_GET:	/* see clip_may_read() */
	case DESK_RESTRICT:	/* again: nothing changes */
		return 1;
	}
	return 0;
}

/* May it open a window with these flags, having nwins already? */
static inline int desk_restrict_window(unsigned flags, int nwins)
{
	return nwins == 0 && !(flags & ~(unsigned)DESK_RESTRICT_FLAGS);
}

/* How many messages it may not send (or windows it may not have) the
 * desktop refuses before it closes the connection. Each refusal is a line
 * in the desktop's log, which is kept in memory: without an end to them a
 * client that was taken over could fill it. Expedition itself sends none
 * (tools/expedition/qemu-test.py checks the log for that). */
#define DESK_RESTRICT_REFUSALS 8

/* Has it been refused once too often? */
static inline int desk_restrict_drop(unsigned refused)
{
	return refused >= DESK_RESTRICT_REFUSALS;
}

/* The clipboard is refused by timing (the window was not in front, the
 * user had not used it, too many sets in a second), which can happen to a
 * client that does nothing wrong: those refusals do not close the
 * connection. Is the n-th of them worth a line in the log? The first
 * five, then the 100th, the 1000th and so on: thirteen lines at most. */
static inline int desk_restrict_logs(unsigned n)
{
	if (n <= 5) return 1;
	for (unsigned k = 100;; k *= 10) {
		if (n <= k) return n == k;
		if (k > 0xffffffffu / 10) return 0;
	}
}

#endif
