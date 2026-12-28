/* Window-local controls. No allocation, retained pointers or event loop. */
#ifndef DESK_CONTROLS_H
#define DESK_CONTROLS_H
#include "gfx.h"
#include "deskproto.h"

enum { UI_BUTTON, UI_CHECK, UI_RADIO, UI_POPUP, UI_LIST, UI_FIELD };
enum { UI_DISABLED = 1, UI_DEFAULT = 2, UI_BOLD = 4 /* the system font: now the default, kept for old callers */, UI_READONLY = 8 /* lists: scroll without selecting */,
       UI_CLASSIC = 16 /* as in a System 7 dialog: no focus ring; a list keeps its scroll bar when all fits */,
       UI_SMALL = 32 /* the small font for the title, items or rows; the system font (Chicago) otherwise */ };
typedef struct {
	int id, kind;                 /* unique positive id in this window */
	Rect r;
	const char *label;
	int value, flags;             /* checked (0/1) or selected index (-1 for none) */
	int group;                    /* adjacent radio buttons share a positive group */
	const char *const *items;     /* list or popup */
	int count;
	int *first;                   /* list only, caller-owned scroll offset */
	void (*row)(Surface *, Rect, int index, int selected); /* optional list painter */
	int rowh;                     /* list only: row height, 0 for the usual 20 */
	int inset;                    /* popup only: room left of its text (an icon the caller draws) */
	unsigned long long dim;       /* popup only: bit i set = item i is dimmed and cannot be chosen */
} UiControl;

/* Zero-initialize one per panel. focus is the active ID or 0. */
typedef struct {
	int focus, value;
	int pressed, inside, part, grab, popup, cursor, top;
} UiState;

/* Rebuild descriptors from current settings for draw and event. UI_FIELD
 * participates in focus traversal but leaves editing and painting to you.
 * UI_LIST has 20px rows (or rowh) and a 1px frame, r height = rows*20+2.
 * Draw after other panel contents so a popup may cover them. */
void ui_draw(Surface *s, const UiState *ui, const UiControl *controls, int n);
/* For a menu that stayed open over unchanged contents. Repaint only
 * the affected rows and return the rectangle to present. */
Rect ui_update_popup(Surface *s, const UiState *before, const UiState *ui, const UiControl *controls, int n);
/* Pass full surface bounds (also for positioning popup menus).
 * Returns 0 if unhandled, -1 if consumed (redraw), or activated control ID.
 * ui->value is the new boolean or zero-based selection for a positive return.
 * Tab/Shift-Tab change focus, radio arrows change the selected id,
 * Space activates, Return activates a focused button or default button.
 * Escape cancels an open menu, otherwise falls through. */
int ui_event(UiState *ui, const UiControl *controls, int n, Rect bounds, const struct desk_event *e);
#endif
