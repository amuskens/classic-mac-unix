/* Native System 7.5-style control panels backed by prefs.h. */
#ifndef DESK_PANELS_H
#define DESK_PANELS_H
#include "wm.h"
#include "prefs.h"

enum { PANEL_APPEARANCE, PANEL_GENERAL, PANEL_DATETIME, PANEL_KEYBOARD, PANEL_MOUSE,
       PANEL_LABELS, PANEL_VIEWS, PANEL_MEMORY, PANEL_COUNT };
extern const char *const panels_names[PANEL_COUNT];

typedef struct {
	int (*admin)(void);			/* may the session user set the clock */
	int (*set_time)(time_t when);		/* 0 on success */
	void (*changed)(unsigned groups);	/* after wm_prefs_changed() */
} PanelHooks;

/* Load UID-prefs into desk_prefs and apply it. hooks may be NULL. */
void panels_init(unsigned uid, const PanelHooks *hooks);
void panels_open(int panel);
void panels_event(Win *w, const struct desk_event *event);
/* For tests: the open window of a panel or NULL. */
Win *panels_window(int panel);
#endif
