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
 *   - the clipboard as a Mac has it, and less: it sets it only while its
 *     window is in front and the user has pressed a key or a button there,
 *     as plain text only, and reads it only then too (clip.c).
 *
 * Every other message is refused with DESK_ERROR, also those added to the
 * protocol later: the list below says what is allowed, not what is not.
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

#endif
