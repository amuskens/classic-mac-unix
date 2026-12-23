/*
 * deskc.h - client side of the desktop protocol (deskproto.h).
 */
#ifndef DESK_CLIENT_H
#define DESK_CLIENT_H

#include <stddef.h>
#include "gfx.h"
#include "deskproto.h"

typedef struct {
	int fd;
	int screen_w, screen_h, menubar_h;
} DeskConn;

typedef struct {
	DeskConn *conn;
	uint32_t id;
	Surface s;		/* the shared buffer */
	size_t size;
	unsigned edit_mask;
} DeskWin;

/* deskc.c keeps desk_prefs (prefs.h) current and recolours gfx. Set this
 * to also receive DESK_EV_APPEARANCE (h.win 0, code = changed groups). */
extern int desk_appearance_events;
int desk_get_clip(DeskConn *c, void *buf, int size);
void desk_edit(DeskWin *w, unsigned mask);
int desk_copy_mac(DeskWin *w, const char *text, size_t n);
int desk_copy_text(DeskWin *w, const char *text, size_t n);
int desk_connect(DeskConn *c, const char *name);	/* 0 or -1 */
/* Give up, for good, all but one framed window and the clipboard while it
 * is in front (restrict.h): for a program that reads what strangers send,
 * before it opens its window. 0 or -1. */
int desk_restrict(DeskConn *c);
DeskWin *desk_window(DeskConn *c, int w, int h, int x, int y, const char *title, int flags);
void desk_damage(DeskWin *w, Rect r);
void desk_set_title(DeskWin *w, const char *title);
/* Wait up to timeout_ms (-1 forever) for an event. 1 = event, 0 = timeout,
 * -1 = the desktop went away, 2 = one of desk_extra_fd is readable
 * (Finder: an index change, a search child's pipe, Quick Look's child;
 * -1 unused). */
extern int desk_extra_fd[3];
int desk_next_event(DeskConn *c, struct desk_event *ev, int timeout_ms);

#endif
