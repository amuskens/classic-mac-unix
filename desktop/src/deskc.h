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
	uint32_t menu_sent[DESK_MENUS];	/* what desk_menu last sent, hashed */
} DeskWin;

/* One item of an application menu (docs/sdk.md). label is UTF-8; "-" is a
 * separator line. cmd is yours, 0 to DESK_MENU_APP - 1. key is a letter
 * or digit for Command-key, or 0. flags: DESK_MI_ENABLED, DESK_MI_CHECKED,
 * DESK_MI_ABOUT (shown at the top of the Apple menu). A menu titled "File"
 * joins the desktop's File menu (docs/sdk.md, "Menus"). */
typedef struct { const char *label; int cmd; char key; int flags; } DeskMenuItem;
/* Show menu INDEX (0 to DESK_MENUS - 1) after Edit while w is in front.
 * Call it again whenever an item changes; it sends only what changed.
 * n = 0 removes the menu. 0, or -1 if the desktop went away. */
int desk_menu(DeskWin *w, int index, const char *title, const DeskMenuItem *items, int n);
/* The cmd of an application menu pick, or -1 for any other event. */
static inline int desk_menu_cmd(const struct desk_event *e)
{
	return e->kind == DESK_EV_MENU && e->code >= DESK_MENU_APP ? e->code - DESK_MENU_APP : -1;
}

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
