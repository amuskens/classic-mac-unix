/* Native System 7.5-style control panels backed by prefs.h. */
#ifndef DESK_PANELS_H
#define DESK_PANELS_H
#include "wm.h"
#include "prefs.h"

enum { PANEL_APPEARANCE, PANEL_GENERAL, PANEL_DATETIME, PANEL_KEYBOARD, PANEL_MOUSE,
       PANEL_LABELS, PANEL_VIEWS, PANEL_MEMORY, PANEL_ENERGY, PANEL_REGION, PANEL_APPLE_MENU,
       PANEL_SHARING, PANEL_PRINTERS, PANEL_COUNT };
extern const char *const panels_names[PANEL_COUNT];

/* Sharing: what the hooks report about the services in the repository. */
enum { SHARE_SSH = 1, SHARE_SCREEN = 2, SHARE_INPUT = 4, SHARE_REMOTE_INSTALLED = 8 };

typedef struct {
	int (*admin)(void);			/* may the session user change the system */
	int (*set_time)(time_t when);		/* 0 on success */
	void (*changed)(unsigned groups);	/* after wm_prefs_changed() */
	/* Administrators only; the server checks admin() and validates
	 * again. 0 on success. */
	int (*set_hostname)(const char *name);
	int (*write_printers)(const char *text);
	/* A file in the session user's home, read or written as that user.
	 * Read: length or -1. Write: 0 or -1 (atomic replace, mode 0600). */
	int (*user_file)(const char *name, char *text, int size, int write);
	/* Create the PDF folder as the user. 0 on success. */
	int (*user_mkdir)(const char *path);
	/* A connection to macprintd made with the user's credentials (the
	 * service reads SO_PEERCRED), with timeouts; -1 if not running. */
	int (*print_connect)(void);
	unsigned (*sharing)(void);		/* SHARE_* */
	void (*alert)(int sound);		/* play prefs_alert_names[sound] */
	const char *printers_conf;		/* NULL: PRINTERS_CONF (tests) */
	const char *home;			/* the user's home, for defaults */
} PanelHooks;

/* Load UID-prefs into desk_prefs and apply it. hooks may be NULL. */
void panels_init(unsigned uid, const PanelHooks *hooks);
void panels_open(int panel);
void panels_event(Win *w, const struct desk_event *event);
/* For tests: the open window of a panel or NULL. */
Win *panels_window(int panel);
/* Save one setting from a panel that is not in this file (Sound). */
int panels_set_pref(int slot, int value);
/* A computer name: 1-63 letters, digits and inner hyphens. */
int panels_hostname_ok(const char *name);
#endif
