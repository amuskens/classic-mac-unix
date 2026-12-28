/*
 *  sf_layout.h - an application's customised Open or Save dialog, as data:
 *  where Standard File's own items are and what the application added.
 *
 *  sf_proxy.cpp makes one from the application's resources and its live
 *  dialog; a file picker draws it. The Linux desktop's picker is
 *  desktop/src/filedialog.c. This file is plain C without other includes
 *  of ours, so that a picker in another language can import it (Swift
 *  does; tools/sfprobe/layout.swift shows how and is the test of it):
 *  fixed-size fields, no pointers inside, no bit fields or unions, and a
 *  function for everything that would need pointer arithmetic.
 *
 *  A layout comes from the Mac, whose code is not trusted. A picker calls
 *  sfl_ok (can the dialog be drawn like this at all?) and sfl_clean (drop
 *  what cannot be drawn) before it uses one. After sfl_clean every string
 *  ends and every index is in range.
 *
 *  Numbers are in the byte order of the machine. Coordinates are pixels in
 *  the Mac's dialog, the origin at its top left, y down. Text is what the
 *  host's text function makes (sf_proxy.h): ASCII for the Linux desktop,
 *  UTF-8 for a host that shows more.
 *
 *  (C) 2026 apple-linux project, GPL v2 or later (same as Basilisk II).
 */

#ifndef SF_LAYOUT_H
#define SF_LAYOUT_H

#include <stdint.h>
#include <string.h>

#define SFL_ITEMS 12		/* the application's own items, at most */
#define SFL_MENU 1024		/* bytes for all pop-up menus' texts */
#define SFL_MENU_ITEMS 64	/* in one pop-up menu */

/* Standard File's items, by number (Inside Macintosh: Files). 9 to 12 are
 * in Save dialogs; 3 (balloon help) is never in a layout. */
enum {
	SFL_OK = 1, SFL_CANCEL = 2, SFL_VOLUME = 4, SFL_EJECT = 5, SFL_DESKTOP = 6,
	SFL_LIST = 7, SFL_POPUP_FOLDER = 8, SFL_DIVIDER = 9, SFL_NAME = 10, SFL_PROMPT = 11,
	SFL_NEW_FOLDER = 12
};

/* sfl_item.kind */
enum { SFL_CHECK = 1, SFL_RADIO = 2, SFL_POPUP = 3, SFL_TEXT = 4, SFL_LINE = 5 };
/* sfl_item.flags */
enum { SFL_DISABLED = 1 };

struct sfl_rect { int16_t top, left, bottom, right; };

struct sfl_item {
	uint8_t kind, flags;
	uint16_t number;	/* the item's number in the Mac dialog: what a hit names */
	struct sfl_rect r;	/* POPUP: with its title, which is on the left */
	int16_t value;		/* CHECK, RADIO: 0 or 1; POPUP: the chosen menu item, from 1 */
	uint16_t menu, nmenu;	/* POPUP: its items (sfl_menu_text) */
	uint32_t dim;		/* POPUP: bit k set = menu item k (from 1) is disabled */
	char text[48];		/* the label or title (sfl_item_text) */
};

struct sfl_layout {
	int16_t width, height;	/* the dialog's content */
	struct sfl_rect std[12];	/* Standard File's items 1 to 12 (sfl_std) */
	uint16_t nitems;
	struct sfl_item items[SFL_ITEMS];
	char menu[SFL_MENU];
};

/* Standard File's item NUMBER. All 0: the dialog does not have it. */
static inline struct sfl_rect sfl_std(const struct sfl_layout *l, int number)
{
	struct sfl_rect none = { 0, 0, 0, 0 };
	return number >= 1 && number <= 12 ? l->std[number - 1] : none;
}

static inline int sfl_empty(struct sfl_rect r)
{
	return r.bottom <= r.top || r.right <= r.left;
}

static inline int sfl_inside(const struct sfl_layout *l, struct sfl_rect r)
{
	return !sfl_empty(r) && r.top >= 0 && r.left >= 0 && r.bottom <= l->height && r.right <= l->width;
}

/* The application's item I, from 0; NULL past the last */
static inline const struct sfl_item *sfl_item_at(const struct sfl_layout *l, int i)
{
	return i >= 0 && i < l->nitems && i < SFL_ITEMS ? &l->items[i] : NULL;
}

static inline const char *sfl_item_text(const struct sfl_item *x) { return x->text; }

/* The text of item K (from 1) of the pop-up menu X, "" if there is none */
static inline const char *sfl_menu_text(const struct sfl_layout *l, const struct sfl_item *x, int k)
{
	uint32_t at = x->menu;
	if (x->kind != SFL_POPUP || k < 1 || k > x->nmenu)
		return "";
	while (--k > 0 && at < SFL_MENU)
		at += (uint32_t)strnlen(l->menu + at, SFL_MENU - at) + 1;
	return at < SFL_MENU ? l->menu + at : "";
}

/* A line between menu items, never chosen */
static inline int sfl_menu_divider(const struct sfl_layout *l, const struct sfl_item *x, int k)
{
	return sfl_menu_text(l, x, k)[0] == '-';
}

static inline int sfl_menu_enabled(const struct sfl_layout *l, const struct sfl_item *x, int k)
{
	return k >= 1 && k <= x->nmenu && !(k < 32 && (x->dim >> k & 1)) && !sfl_menu_divider(l, x, k);
}

/* Can a dialog be laid out like this? The buttons, the list, the folder
 * menu and (SAVE) the name must be there and big enough to use. A picker
 * that keeps its own arrangement (a system panel with the application's
 * items below it) does not need this one. */
static inline int sfl_ok(const struct sfl_layout *l, int save)
{
	int i;
	if (l->width < 200 || l->width > 640 || l->height < 120 || l->height > 440)
		return 0;
	for (i = 1; i <= 12; i++) {
		struct sfl_rect r = sfl_std(l, i);
		int must = i == SFL_OK || i == SFL_CANCEL || i == SFL_LIST || i == SFL_POPUP_FOLDER ||
			   (save && i == SFL_NAME);
		if (!must && !r.top && !r.left && !r.bottom && !r.right)
			continue;
		if (!sfl_inside(l, r))
			return 0;
	}
	/* a list of at least three 16-pixel rows */
	if (l->std[SFL_LIST - 1].bottom - l->std[SFL_LIST - 1].top < 3 * 16 + 2 ||
	    l->std[SFL_LIST - 1].right - l->std[SFL_LIST - 1].left < 100)
		return 0;
	if (l->std[SFL_OK - 1].right - l->std[SFL_OK - 1].left < 40 ||
	    l->std[SFL_CANCEL - 1].right - l->std[SFL_CANCEL - 1].left < 40)
		return 0;
	return l->nitems <= SFL_ITEMS;
}

/* Leave out the application's items that cannot be drawn (outside the
 * dialog, of no known kind), end every string and bring every number into
 * range */
static inline void sfl_clean(struct sfl_layout *l)
{
	int i, n = 0, count = l->nitems < SFL_ITEMS ? l->nitems : SFL_ITEMS;
	l->menu[SFL_MENU - 1] = 0;
	for (i = 0; i < count; i++) {
		struct sfl_item x = l->items[i];
		char *c;
		x.text[sizeof x.text - 1] = 0;
		for (c = x.text; *c; c++)
			if ((unsigned char)*c < 32) *c = ' ';
		if (x.kind < SFL_CHECK || x.kind > SFL_LINE || !x.number || !sfl_inside(l, x.r))
			continue;
		if (x.kind == SFL_POPUP) {
			uint32_t at = x.menu;
			int k = 0;
			if (x.nmenu > SFL_MENU_ITEMS || x.menu >= SFL_MENU)
				continue;
			for (; k < x.nmenu && at < SFL_MENU - 1; k++)
				at += (uint32_t)strlen(l->menu + at) + 1;
			x.nmenu = k;
			if (x.value < 1 || x.value > k)
				x.value = k ? 1 : 0;
		} else {
			x.menu = x.nmenu = 0;
			x.dim = 0;
		}
		l->items[n++] = x;
	}
	l->nitems = n;
}

#endif
