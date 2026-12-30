/*
 * wm.c - menu bar, windows, painting and input tracking.
 *
 * Painting works like the classic Window Manager's visible regions: a damaged
 * rectangle is split front to back (open menu, menu bar, windows, desktop) so
 * every screen pixel is drawn exactly once, straight into the frame buffer.
 * There is no back buffer (it would cost 192-300 KB, too much for a 10 MB
 * LC II) and nothing flickers. Windows are moved Mac-style: a dotted outline
 * follows the pointer and the window moves when the button is released.
 */
#include <stdarg.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <limits.h>
#include <string.h>
#include "wm.h"
#include "display.h"
#include "controls.h"
#include "deskdirty.h"
#include "sync_row.h"
#include "launch_progress.h"
#include "bluebox_login.h"

Win *wm_wins[MAX_WINDOWS];
int wm_nwins;
Surface *wm_screen;
int wm_ptr_x, wm_ptr_y;
static int next_id = 1;

/* ------------------------------------------------------------- artwork */
static const char *const emblem[] = {
	"......k......",
	"....kkakk....",
	"..kkaaaaakk..",
	"kkaaaaaaaaakk",
	"kbkkaaaaakkck",
	"kbbbkkakkccck",
	"kbbbbbkccccck",
	"kbbbbbkccccck",
	"kbbbbbkccccck",
	"kbbbbbkccccck",
	"kkbbbbkcccckk",
	"..kkbbkcckk..",
	"....kkkkk....",
};
#define EMBLEM_W 13
#define EMBLEM_H 13

/* The first black pixel is the hotspot. A white rim keeps the arrow
 * visible against dark backgrounds, including a one-bit display. */
static const char *const arrow[] = {
	"WW..........",
	"WBW.........",
	"WBBW........",
	"WBBBW.......",
	"WBBBBW......",
	"WBBBBBW.....",
	"WBBBBBBW....",
	"WBBBBBBBW...",
	"WBBBBBBBBW..",
	"WBBBBBBBBBW.",
	"WBBBBBWWWWW.",
	"WBBWBBW.....",
	"WBW.WBBW....",
	"WW..WBBW....",
	".....WBBW...",
	".....WBBW...",
	"......WW....",
};
#define CURSOR_W 12
#define CURSOR_H 17

/* The same box as a wrist watch: a short hand at three o'clock and a long
 * one that turns, drawn into the face by watch_frame. */
static char watch[CURSOR_H][CURSOR_W + 1] = {
	"..WBBBBBW...",
	"..WBBBBBW...",
	"..WBBBBBW...",
	".WBBBBBBBW..",
	"WBBWWWWWBBW.",
	"WBWWWWWWWBW.",
	"WBWWWWWWWBW.",
	"WBWWWWWWWBW.",
	"WBWWWWWWWBW.",
	"WBWWWWWWWBW.",
	"WBWWWWWWWBW.",
	"WBWWWWWWWBW.",
	"WBBWWWWWBBW.",
	".WBBBBBBBW..",
	"..WBBBBBW...",
	"..WBBBBBW...",
	"..WBBBBBW...",
};
enum { WATCH_MS = 125 };

static void watch_frame(int n)
{
	static const signed char dir[8][2] = {{0,-1}, {1,-1}, {1,0}, {1,1}, {0,1}, {-1,1}, {-1,0}, {-1,-1}};
	int dx = dir[n & 7][0], dy = dir[n & 7][1], len = dx && dy ? 2 : 3;
	for (int y = 5; y < 12; y++) memset(watch[y] + 2, 'W', 7);
	watch[8][6] = watch[8][7] = 'B';
	for (int i = 0; i <= len; i++) watch[8 + i*dy][5 + i*dx] = 'B';
}

static const char WINDOWS_MENU[] = "";
static const uint8_t desk_pat[8] = { 0x80, 0x00, 0x08, 0x00, 0x80, 0x00, 0x08, 0x00 };

/* --------------------------------------------------------------- menus */

/* The window list: two overlapping windows, at the right end of the bar
 * (where System 7 has its Application menu) */
static const char *const winicon[] = {
	"kkkkkkkkk....",
	"kwwwwwwwk....",
	"kkkkkkkkk....",
	"kwwwwwwwk....",
	"kwwkkkkkkkkkk",
	"kwwkwwwwwwwwk",
	"kwwkkkkkkkkkk",
	"kkkkwwwwwwwwk",
	"...kwwwwwwwwk",
	"...kwwwwwwwwk",
	"...kwwwwwwwwk",
	"...kkkkkkkkkk",
};
#define WINICON_W 13
#define WINICON_H 12

#define MAX_ITEMS (MAX_WINDOWS + 10) /* room for the Dock commands above the window list */
typedef struct { const char *label; int cmd; int enabled; } MenuItem;
typedef struct {
	const char *title;	/* NULL: the emblem; WINDOWS_MENU: the window list */
	MenuItem items[MAX_ITEMS];
	int n;
	Rect trect;		/* title in the bar (set by layout_menus) */
	Rect box;		/* pulled-down box, without shadow */
	int first, rows;	/* visible items, excluding the paging arrows */
	int hit;		/* full item index, page arrow, or -1 */
} Menu;

#include "finder.h"
#include "panels.h"
/* Allow direct opens from the mounted System Folder without publishing
 * guest settings in the native Apple menu. */
static char panel_names[MAX_ITEMS][32];
static int n_panel;
static Menu panels;
static int submenu, sub_cmd;	/* the submenu's parent: Control Panels or a Recent list */
static int is_sub(int cmd) { return cmd == CMD_CONTROLS || cmd == CMD_RECENT_APPS || cmd == CMD_RECENT_DOCS; }

/* Apple Menu Options: the Finder's recent items (kind 0 documents, 1
 * applications). A pick goes back to the Finder by kind and index; the
 * generation drops picks from a list that has changed meanwhile. */
#define RECENT_ITEMS 30
static struct { char name[2][RECENT_ITEMS][32]; int n[2]; uint16_t generation; } recent;
void wm_recent_item(const struct desk_recent_item *m)
{
	if (m->kind == DESK_RECENT_CLEAR) {
		recent.n[0] = recent.n[1] = 0;
		recent.generation = m->generation;
		return;
	}
	int k = m->kind == DESK_RECENT_APP;
	if (m->generation != recent.generation || recent.n[k] >= RECENT_ITEMS) return;
	char *out = recent.name[k][recent.n[k]++];
	size_t n = strnlen(m->name, DESK_TITLE_LEN - 1);
	if (n < 32) {
		memcpy(out, m->name, n);
		out[n] = 0;
	} else
		snprintf(out, 32, "%.28s...", m->name);
	for (char *c = out; *c; c++) if ((unsigned char)*c < 32) *c = '?';
}

static int tcp_name(const char *s)
{
	return !strcasecmp(s, "MacTCP") || !strcasecmp(s, "TCP/IP") || !strcasecmp(s, "TCP:IP");
}

void wm_open_panel(const char *name)
{
	if (!strcasecmp(name, "Dock")) {
		plat_command(CMD_DOCK);
		return;
	}
	if (!strcasecmp(name, "Mission Control")) {
		plat_command(CMD_MISSION);
		return;
	}
	if (!strcasecmp(name, "Startup Disk")) {
		plat_command(CMD_STARTUP_DISK);
		return;
	}
	for (int k = 0; k < n_panel; k++)
		if (!strcmp(panel_names[k], name)) {
			if (tcp_name(name)) plat_command(CMD_TCPIP);
			else plat_panel_open(name);
			return;
		}
	/* Native panels without a guest namesake, such as Appearance. */
	for (int k = 0; k < PANEL_COUNT; k++)
		if (!strcasecmp(panels_names[k], name)) {
			plat_command(CMD_PREFS + k);
			return;
		}
}

void wm_panel_item(const struct desk_apple_item *item)
{
	if (n_panel < MAX_ITEMS && strlen(item->name) < sizeof panel_names[0])
		strcpy(panel_names[n_panel++], item->name);
}

static int finder, raw;
/* One dispatch table for menu picks and Command keys (Linux input codes).
 * Clear has no key equivalent. Delete belongs to the active editor. */
static const struct { int cmd, key; unsigned flag; } edits[] = {
	{ F_UNDO, 44, DESK_EDIT_UNDO }, { F_CUT, 45, DESK_EDIT_CUT },
	{ F_COPY, 46, DESK_EDIT_COPY }, { F_PASTE, 47, DESK_EDIT_PASTE },
	{ F_CLEAR, 0, DESK_EDIT_CLEAR }, { F_ALL, 30, DESK_EDIT_ALL }
};
#define NEDITS (int)(sizeof edits / sizeof edits[0])

static int edit_enabled(Win *w, int cmd)
{
	if (!w || w->shaded || (w->flags & (DESK_WF_RAW | DESK_WF_FINDER))) return 0;
	for (int i = 0; i < NEDITS; i++)
		if (edits[i].cmd == cmd && (w->edit_mask & edits[i].flag)) {
			size_t n;
			return cmd != F_PASTE || (plat_paste_text(&n) && n);
		}
	return 0;
}

static void native_edit(Win *w, int cmd)
{
	if (edit_enabled(w, cmd)) {
		struct desk_event ev = {.kind=DESK_EV_MENU, .code=cmd};
		plat_event(w, &ev);
	}
}

/* Send an application command if the window still offers it, enabled:
 * a menu can change between the click and the end of the flash. */
static void app_pick(Win *w, int cmd)
{
	if (!w || w->shaded || (w->flags & (DESK_WF_RAW | DESK_WF_FINDER))) return;
	for (int k = 0; k < DESK_MENUS; k++)
		for (int i = 0; w->app_menu[k] && i < w->app_menu[k]->n; i++) {
			const struct desk_menu_item *it = &w->app_menu[k]->items[i];
			if (it->cmd == cmd && (it->flags & DESK_MI_ENABLED) && strcmp(it->label, "-")) {
				struct desk_event ev = {.kind = DESK_EV_MENU, .code = DESK_MENU_APP + cmd,
				                        .value = k << 8 | i};
				plat_event(w, &ev);
				return;
			}
		}
}

/* The item with this Command key, enabled or not. */
static const struct desk_menu_item *app_key_item(Win *w, int ch)
{
	if (ch >= 'a' && ch <= 'z') ch -= 32;
	if (!ch || (w->flags & (DESK_WF_RAW | DESK_WF_FINDER))) return NULL;
	for (int k = 0; k < DESK_MENUS; k++)
		for (int i = 0; w->app_menu[k] && i < w->app_menu[k]->n; i++)
			if (w->app_menu[k]->items[i].key == ch) return &w->app_menu[k]->items[i];
	return NULL;
}

static Menu alternate[] = {
    {"File",
     {
	 {"New Finder Window", F_NEW_WINDOW, 1},
	 {"New Folder", F_NEW, 1},
	 {"New Folder with Selection", F_NEW_WITH, 1},
	 {"Open", F_OPEN, 1},
	 {"Open in Bluebox", F_OPEN_BLUEBOX, 1},
	 {"Open in Own MacBox", F_OPEN_PRIVATE, 1},
	 {"Close Window", CMD_CLOSE, 1},
	 {"-", 0, 0},
	 {"Get Info", F_INFO, 1},
	 {"Rename...", F_RENAME, 1},
	 {"Duplicate", F_DUP, 1},
	 {"Make Alias", F_ALIAS, 1},
	 {"Show Original", F_ORIGINAL, 1},
	 {"Quick Look", F_LOOK, 1},
	 {"-", 0, 0},
	 {"Find...", F_FIND, 1},
	 {"Move to Trash", F_TRASH, 1},
	 {"Put Away", F_PUTBACK, 1},
	 {"Eject", F_EJECT, 1},
	 {"MacBox Settings...", F_MEMORY, 1},
	 {"Sharing...", F_SHARING, 1},
     },
     21},
    {"Edit",
     {
	 {"Undo", F_UNDO, 1},
	 {"-", 0, 0},
	 {"Cut", F_CUT, 1},
	 {"Copy", F_COPY, 1},
	 {"Paste", F_PASTE, 1},
	 {"Move Item Here", F_MOVE_HERE, 1},
	 {"Select All", F_ALL, 1},
	 {"Copy Pathname", F_PATH, 1},
	 {"-", 0, 0},
	 {"Show Clipboard", CMD_SHOWCLIP, 1},
	 {"Finder Preferences...", F_PREFS, 1},
     },
     11},
    {"View",
     {
	 {"as Icons", F_ICONS, 1},
	 {"as Small Icons", F_SMALL, 1},
	 {"as List", F_NAME, 1},
	 {"-", 0, 0},
	 {"by Name", F_NAME, 1},
	 {"by Size", F_SIZE, 1},
	 {"by Kind", F_KIND, 1},
	 {"by Date", F_DATE, 1},
	 {"by Label", F_LABEL, 1},
	 {"-", 0, 0},
	 {"Show / Hide Toolbar", F_TOOLBAR, 1},
	 {"Show / Hide Sidebar", F_SIDEBAR, 1},
	 {"Show / Hide Status Bar", F_STATUS, 1},
	 {"Show / Hide Path Bar", F_BAR, 1},
	 {"Show / Hide Unix Files", F_UNIX, 1},
	 {"Show View Options...", F_OPTIONS, 1},
     },
     16},
    {"Label",
     {
	 {"None", F_LABEL0 + 0, 1},
	 {"Essential", F_LABEL0 + 1, 1},
	 {"Hot", F_LABEL0 + 2, 1},
	 {"In Progress", F_LABEL0 + 3, 1},
	 {"Cool", F_LABEL0 + 4, 1},
	 {"Personal", F_LABEL0 + 5, 1},
	 {"Project 1", F_LABEL0 + 6, 1},
	 {"Project 2", F_LABEL0 + 7, 1},
     },
     8},
    {"Go",
     {
	 {"Back", F_BACK, 1},
	 {"Forward", F_FORWARD, 1},
	 {"Enclosing Folder", F_PARENT, 1},
	 {"-", 0, 0},
	 {"Recents", F_RECENTS, 1},
	 {"Everything", F_HD, 1},
	 {"Applications", F_APPS, 1},
	 {"Home", F_HOME, 1},
	 {"Desktop", F_DESKTOP, 1},
	 {"Documents", F_DOCS, 1},
	 {"Downloads", F_DOWNLOADS, 1},
	 {"Mac Share", F_SHARE, 1},
	 {"Classic Mac HD", F_CLASSIC, 1},
	 {"Network", F_NETWORK, 1},
	 {"Connect to Server...", F_CONNECT, 1},
	 {"-", 0, 0},
	 {"Go to Folder...", F_GO, 1},
	 {"Quick Search...", F_SEARCH, 1},
	 {"Open in Terminal", F_TERM, 1},
     },
     19},
    {"Special",
     {
	 {"Clean Up", F_CLEAN, 1},
	 {"Empty Trash...", F_EMPTY, 1},
	 {"Refresh", F_REFRESH, 1},
	 {"Keyboard Shortcuts", F_HELP, 1},
	 {"-", 0, 0},
	 {"Lock Screen", CMD_LOCK, 1},
	 {"Switch User...", CMD_SWITCH_USER, 1},
	 {"Log Out...", CMD_LOGOUT, 1},
	 {"-", 0, 0},
	 {"Restart", CMD_RESTART, 1},
	 {"Shut Down", CMD_SHUTDOWN, 1},
     },
     11},
};
static Menu menus[] = {
	{ NULL, { { "About This Computer...", CMD_ABOUT, 1 }, { "-", 0, 0 },
		  { "Control Panels", CMD_CONTROLS, 1 }, { "-", 0, 0 },
		  { "Terminal", CMD_TERMINAL, 1 }, { "Expedition", CMD_BROWSER, 1 }, { "Clock", CMD_CLOCK, 1 },
		  { "Read Me", CMD_README, 1 }, { "Bluebox", CMD_MACOS, 1 }, { "System Profiler...", CMD_PROFILER, 1 } }, 10 },
	{ "File", { { "Close Window", CMD_CLOSE, 1 }, { "-", 0, 0 }, { "Quit", CMD_QUIT, 1 } }, 3 },
	{ "Edit", { { "Undo", F_UNDO, 0 }, { "-", 0, 0 },
		    { "Cut", F_CUT, 0 }, { "Copy", F_COPY, 0 }, { "Paste", F_PASTE, 0 },
		    { "Clear", F_CLEAR, 0 }, { "Select All", F_ALL, 0 },
		    { "-", 0, 0 }, { "Show Clipboard", CMD_SHOWCLIP, 1 } }, 9 },
	{ "Special", { { "Clean Up Windows", CMD_CLEANUP, 1 }, { "-", 0, 0 },
		       { "Restart", CMD_RESTART, 1 }, { "Shut Down", CMD_SHUTDOWN, 1 } }, 4 },
	{ "" }, { "" }, { "" }, /* space for Finder menus */
	{ WINDOWS_MENU, { { 0 } }, 0 },	/* filled when it opens (windows_menu_fill) */
};
#define NMENUS (int)(sizeof menus / sizeof menus[0])
#define WINMENU (NMENUS - 1)

/* A native window's own menus (DESK_MENU) take the three Finder slots
 * after Edit. menus[] points at these copies, made from the front window
 * whenever it or its menus change, so a window that goes away leaves
 * nothing dangling. Two rules (docs/sdk.md, "Menus"): a menu titled
 * "File" takes no slot but goes at the top of the desktop's File menu
 * (native_file_fill), and an item marked DESK_MI_ABOUT goes at the top of
 * the Apple menu (apple_menu) instead of in its own. Both are only shown
 * while the window is in front, and a pick goes back to that window
 * alone, as for any other item of its menus. */
#define APP_SLOT 4
#define APP_ITEMS (DESK_MENUS * DESK_MENU_ITEMS)
static char app_title[DESK_MENUS][DESK_MENU_TITLE];
static char app_label[DESK_MENUS][DESK_MENU_ITEMS][DESK_MENU_LABEL];
static char app_key[DESK_MENUS][DESK_MENU_ITEMS][2];
static uint16_t app_cmd[DESK_MENUS][DESK_MENU_ITEMS];
static uint8_t app_checked[DESK_MENUS][DESK_MENU_ITEMS];
static uint8_t app_enabled[DESK_MENUS][DESK_MENU_ITEMS], app_is_about[DESK_MENUS][DESK_MENU_ITEMS];
static int app_n[DESK_MENUS];
static int app_file = -1, app_browser;	/* the menu titled "File"; an Expedition window */
#define APP_ABOUT 2
static int app_about[APP_ABOUT], app_nabout;	/* CMD_APP + ... of the About items */
static int app_owner, app_stale;
static unsigned app_gen, app_filled_gen;
static int is_app(int cmd) { return cmd >= CMD_APP && cmd < CMD_APP + APP_ITEMS; }
/* the window list's items: a copy of each title, and the window's id */
static char winmenu_label[MAX_ITEMS][DESK_TITLE_LEN];
static int winmenu_id[MAX_ITEMS], winmenu_front = -1;
#define ITEM_H 16
enum { PAGE_UP = -2, PAGE_DOWN = -3, PAGE_MS = 350 };
static struct { int held, turned; uint32_t due; } page;

static int open_menu = -1, menu_front_id;

/* The Application menu's title at the right end of the bar. As in
 * System 7 it shows only an icon: the menu itself names the running
 * applications and checks the front one, and 640-pixel screens need the
 * width for the front application's own menus. */
static char appmenu_name[DESK_TITLE_LEN];
static char clock_text[6];
static uint32_t clock_next;
#define CLOCK_WIDTH 48
#define EXPAND_WIDTH 19 /* 13-pixel menu bar control, shadow and margins */
static int menus_x1;			/* right end of the left-hand menu titles */
static Rect appmenu_trect(void)
{
	return (Rect){ wm_screen->w - WINICON_W - 18, 0, wm_screen->w - 6, MENUBAR_H - 1 };
}

/* -------------------------------------------------------------- state */

enum { TR_NONE, TR_MENU, TR_DRAG, TR_CLOSE, TR_CONTENT, TR_DOCK, TR_EXPAND };
static int tracking = TR_NONE;
static Win *track_win;
static int content_button;
static int drag_dx, drag_dy, drag_moved, growing;
static Rect drag_outline;
/* Event 0 is idle. Two off/on pulses precede the spring-open request.
 * Send at most one phase per tick so a slow machine still shows the flash. */
static const struct { int code, delay; } spring_events[] = {
	{DESK_DRAG_LEAVE, 0}, {DESK_DRAG_OVER, 250}, {DESK_DRAG_RAISE, 175},
	{DESK_DRAG_BLINK, 95}, {DESK_DRAG_OVER, 95},
	{DESK_DRAG_BLINK, 95}, {DESK_DRAG_OVER, 95}, {DESK_DRAG_OPEN, 0}
};
enum { SPRING_DONE = sizeof spring_events / sizeof spring_events[0] };
static int spring_stage, spring_x, spring_y, spring_trash, finder_scroll;
#define DRAG_SCROLL_MS 100
static uint32_t drag_scroll_due;
static uint32_t spring_due;
/* A spring-loaded Finder window changes focus without ending the source
 * drag. All other focus changes still balance the old client's input. */
static int finder_capture(Win *old, Win *next)
{
	return tracking == TR_CONTENT && old == track_win && old->button_down &&
	       (old->flags & DESK_WF_FINDER) && (next->flags & DESK_WF_FINDER) && old->cl == next->cl;
}
static int close_pressed;
static void clamp_origin(Win *w, int *x, int *y);
MissionSettings wm_mission = MISSION_DEFAULTS;
int wm_effects = 1;
int wm_dock_slide = 1;
int wm_space_outline;
enum { ZOOM_STEPS = 7, TRAIL = 3, FRAME_MS = 21, FLASH_MS = 42 };
static struct {
	Rect from, to;
	int step, reveal_id, expand_id;
	uint32_t next;	/* when the step after this one is due */
	uint32_t wake;	/* when to draw again: next, or later on a slow display */
} motion;
/* A zoom on a slow display (docs/performance-030.md, "The minimised start").
 * One step of the outlines (three rectangles off, three on) costs about
 * 0.1 s on a 16 MHz 68030 with a 1-bit screen, five frame times, so the
 * animation took the whole processor for its 0.2 s and more. With pacing,
 * the steps are drawn no closer together than ZOOM_SHARE times what the
 * last one cost, measured with the clock: drawing gets a quarter of the
 * time at most and the frames in between are skipped. The zoom still ends
 * on time. When not even a second step would fit, it starts as one
 * picture of the middle of the zoom and stays until the end. Nothing here
 * names a machine or a depth: a fast display draws every frame as before.
 * 0 (DESK_NO_ZOOM_PACING, /etc/desk/no-zoom-pacing) gives the old zoom
 * and the old order of a minimise. */
int wm_zoom_pacing = 1;
enum { ZOOM_SHARE = 4, ZOOM_ALL_MS = (ZOOM_STEPS + TRAIL - 1) * FRAME_MS };
static uint32_t zoom_cost_us;	/* the latest step: outlines off and on */
static int paint_hold;		/* a paint of the whole screen follows */
static struct {
	int left, row, panel, cmd;
	uint32_t next;
} flash;
static struct {
	Menu menu;
	uint32_t deadline;
	int visible, tile, id, pin, cancel, sticky;
	unsigned generation;
	char name[DESK_TITLE_LEN];
} popup;
static struct {
	int id, released;
	uint32_t time, flags;
} context;
static void dock_track(uint32_t now);
static void dock_dismiss(void);
static void motion_finish(void);
static int zoom_paced(void);
static void motion_begin(Rect from, Rect to, int reveal_id, int expand_id);
static void motion_start(Rect from, Rect to, int reveal_id);
static int ol_drawn;
static Rect ol_rect;
static int ol_drawn_any(Rect r);
static void outline_hide(void);
static void outline_show(Rect r);
static void outline_redraw(void);
static void appmenu_update(void);

/* cursor */
static int startup, desktop_ready, private_panel, magnified;
static uint32_t event_now;	/* the clock of the latest input or tick */
static int force_active;
static void force_event(int kind, int code, int value, int mods);
static void force_draw(Surface *s);
/* Full-screen Macs retain the sealed client buffer. Only the server
 * accesses VRAM, so switching away, locking and remote viewing still work. */
int wm_direct_fb;
int wm_quiet_front = 1;
/* How long after the last input a busy front Mac may be polled quietly.
 * It was 2 s; the key or click that starts a computation is input too,
 * so a 6 s Speedometer CPU test spent its first third under interactive
 * polls, and a visible window scored 5% below a minimised one on the
 * Quadra 610 (docs/quadra-speed.md). The Mac only counts as busy after
 * half a second without an idle point, typing in an application that
 * idles never makes it busy, and any input still polls at once. */
#define QUIET_FRONT_AFTER_INPUT 700
/* A computing Mac also reaches idle points: Speedometer's CPU test does
 * every second or two to show its progress. Each one ended the quiet
 * polls, and desk then polled at the interactive rate until the Mac had
 * been busy for another half second: bursts of 30-45% of a Quadra 610
 * inside the test. The idle point still brings one poll forward at once
 * (wm_mac_busy), so the result shows; for QUIET_FRONT_HOLD after it the
 * polls stay quiet unless there is input or a large change. */
#define QUIET_FRONT_HOLD 1500
int wm_display_share = WM_DISPLAY_SHARE;
int wm_write_only = 1;
static Win *fullscreen;
static Rect saved_content;
int wm_fullscreen(const Win *w) { return w && w == fullscreen; }
/* Direct drawing: the window that draws straight into the frame buffer
 * (always the full-screen one), and when wm.c last drew on the screen. */
static Win *direct_win;
static uint32_t direct_quiet;
static Win *direct_repaint;	/* shows raw guest indices: translate it again */
int wm_direct_on = 1;
static void direct_end(void);
static void leave_fullscreen(void);
static void send_mouse(Win *w, int kind, int button, uint32_t now);
static void clamp_pointer(int *px, int *py);
static uint32_t startup_time;
static int cur_drawn, cur_hidden;	/* hidden: over a raw (Mac) window */
static Rect cur_rect;
static uint8_t cur_save[CURSOR_W * CURSOR_H];
/* Most of the pointer rectangle is transparent. Trim off empty margins
 * before reading from or writing to slow framebuffer memory. */
static uint8_t cur_left[CURSOR_H], cur_right[CURSOR_H];
static const char *cur_shape[CURSOR_H];	/* arrow or watch */
static struct { int on, frame; uint32_t next; } waiting;
static struct { char name[32]; int on, frame; uint32_t next; } welcome;
enum { WELCOME_MS = 100 };
/* The Bluebox at login (bluebox_login.h): the startup picture waits for
 * it. skip_down: Skip is held; startup_cut: end the picture now (Skip, or
 * the wait failed); note: the failure, said once the desktop is up. */
static BlueboxLogin bluebox;
static int bluebox_skip_down, startup_cut, bluebox_drawn;
/* the wait has ended (wm_bluebox_ended); had: with a Bluebox window up */
static int bluebox_over, bluebox_over_had;
static char bluebox_note[BL_WHY];
static int bluebox_shown(void) { return startup && bl_active(&bluebox); }
static int screen_nest, cur_need_redraw;

static Rect screen_rect(void) { return rect_make(0, 0, wm_screen->w, wm_screen->h); }

/* A Mac application's Open or Save dialog (filedialog.c) is a System 7
 * modal dialog box: no title bar, no shadow, not moved. It draws its own
 * double border; the frame is the one black line around it. */
static int plain(const Win *w) { return w->kind == WK_FILE; }

static Rect win_frame(Win *w)
{
	if (w->flags & DESK_WF_APP) return w->content;
	if (plain(w)) return rect_inset(w->content, -1);
	return (Rect){ w->content.x0 - 1, w->content.y0 - TITLE_H, w->content.x1 + 1, (w->shaded ? w->content.y0 : w->content.y1) + 1 };
}

static Rect win_bounds(Win *w)	/* frame plus shadow */
{
	Rect f = win_frame(w);
	if (plain(w)) return f;
	f.x1++;
	f.y1++;
	return f;
}

static int closable(Win *w)
{
	return (w->flags & WM_BOOT_MAC) || !(w->flags & DESK_WF_NOCLOSE);
}

static Rect zoom_box(Win *w)
{
	Rect f = win_frame(w);
	return rect_make(f.x1 - 19, f.y0 + 4, 11, 11);
}

static Win *desktop_window(void);

static Rect minimize_box(Win *w)
{
	return rect_offset(zoom_box(w), -16, 0);
}

static Rect close_box(Win *w)
{
	Rect f = win_frame(w);
	return rect_make(f.x0 + 8, f.y0 + 4, 11, 11);
}

/* A Mac started at desktop size can't resize its QuickDraw buffer on
 * return. Keep both host bars fixed and page between the two edges. Only
 * pan rows that are always clipped, even at the highest legal origin. */
static int pan_range(Win *w)
{
	if (!w || !(w->flags & DESK_WF_SPACE) || w->exclusive || w->shaded || w == fullscreen) return 0;
	int extra = MENUBAR_H + TITLE_H + w->bh - wm_screen->h;
	return extra > 0 ? extra : 0;
}

static int image_top(Win *w)
{
	return w->content.y0 - w->pan_y;
}

/* Empty Spaces cost no memory. The windows are the only records we need
 * to renumber when removing a Space. Never strand a guest without a home. */
static int space, space_count = 4;

static Win *space_owner(int j)
{
	for (int i = 0; i < wm_nwins; i++)
		if (wm_wins[i]->exclusive && wm_wins[i]->space == j) return wm_wins[i];
	return NULL;
}

static int ordinary_space(void)
{
	Win *owner = space_owner(space);
	return owner ? owner->home_space : space;
}

static int space_removable(int j)
{
	if (j < 0 || j >= space_count) return 0;
	if (space_owner(j)) return 1;
	int ordinary = space_count;
	for (int i = 0; i < wm_nwins; i++) {
		Win *w = wm_wins[i];
		if (w->exclusive) ordinary--;
		if (w->space == j && !(w->flags & DESK_WF_DESKTOP) &&
		    (w->phase == WM_VISIBLE || w->phase == WM_STARTING)) return 0;
	}
	return ordinary > 1;
}
static int here(Win *w) { return !w->minimized && (w->space == space || (w->flags & DESK_WF_DESKTOP)); }
Win *wm_front(void)
{
	for (int i = 0; i < wm_nwins; i++)
		if (!wm_wins[i]->phase && here(wm_wins[i]))
			return wm_wins[i];
	return NULL;
}

Win *wm_find(int id)
{
	for (int i = 0; i < wm_nwins; i++)
		if (wm_wins[i]->id == id)
			return wm_wins[i];
	return NULL;
}

/* -------------------------------------------------------------- cursor */

static void cursor_erase(void)
{
	if (!cur_drawn)
		return;
	Rect r = rect_isect(cur_rect, screen_rect());
	for (int y = r.y0; y < r.y1; y++) {
		int row = y - cur_rect.y0;
		int l = cur_rect.x0 + cur_left[row], end = cur_rect.x0 + cur_right[row];
		if (l < r.x0) l = r.x0;
		if (end > r.x1) end = r.x1;
		if (end > l) memcpy(wm_screen->pix + y * wm_screen->stride + l,
		                    cur_save + row * CURSOR_W + (l - cur_rect.x0), end - l);
	}
	cur_drawn = 0;
}

static void cursor_draw(void)
{
	if ((startup && !bluebox_shown()) || magnified || cur_drawn || cur_hidden)
		return;
	cur_rect = rect_make(wm_ptr_x - 1, wm_ptr_y - 1, CURSOR_W, CURSOR_H);
	Rect r = rect_isect(cur_rect, screen_rect());
	/* Save and draw in one pass. Avoid a string lookup and clipping
	 * call per pixel on the hot pointer path. */
	for (int y = r.y0; y < r.y1; y++) {
		int row = y - cur_rect.y0;
		int l = cur_rect.x0 + cur_left[row], end = cur_rect.x0 + cur_right[row];
		if (l < r.x0) l = r.x0;
		if (end > r.x1) end = r.x1;
		if (end <= l) continue;
		uint8_t *dst = wm_screen->pix + y * wm_screen->stride + l;
		int offset = l - cur_rect.x0;
		memcpy(cur_save + row * CURSOR_W + offset, dst, end - l);
		const char *src = cur_shape[row] + offset;
		for (int i = 0; i < end - l; i++)
			if (src[i] != '.') dst[i] = src[i] == 'B' ? C_BLACK : C_WHITE;
	}
	cur_drawn = 1;
}

/* Bracket every screen drawing: the cursor is taken off where it is in the
 * way and put back afterwards, and the platform is told what changed. */
static void screen_begin(Rect r)
{
	/* Nothing is drawn over a Mac that owns the frame buffer. */
	if (direct_win) direct_end();
	direct_quiet = event_now;
	if (screen_nest++ == 0)
		cur_need_redraw = 0;
	if (cur_drawn && !rect_empty(rect_isect(r, cur_rect))) {
		cursor_erase();
		cur_need_redraw = 1;
	}
}

static void present_cursor_move(Rect old)
{
	Rect both = rect_union(old, cur_rect);
	if ((both.x1-both.x0) * (both.y1-both.y0) <= 2 * CURSOR_W * CURSOR_H)
		plat_present(both);
	else {
		plat_present(old);
		plat_present(cur_rect);
	}
}

/* Removing and replacing the cursor in the shadow at the same location
 * leaves everything outside the damage unchanged. Never expand a small
 * repaint to span the distance to the pointer. */
static void finish_cursor(void)
{
	if (!cur_need_redraw) return;
	Rect old = cur_rect;
	cursor_draw();
	if (!cur_drawn) plat_present(old);
	else if (old.x0 != cur_rect.x0 || old.y0 != cur_rect.y0)
		present_cursor_move(old);
}

static void screen_end(Rect r)
{
	if (--screen_nest > 0) return;
	finish_cursor();
	if (!rect_empty(r)) plat_present(r);
}

static void cursor_update(void)
{
	if (cur_drawn && cur_rect.x0 == wm_ptr_x-1 && cur_rect.y0 == wm_ptr_y-1)
		return;
	Rect old = cur_rect;
	int was = cur_drawn;
	cursor_erase();
	cursor_draw();
	if (was && cur_drawn) present_cursor_move(old);
	else if (was) plat_present(old);
	else if (cur_drawn) plat_present(cur_rect);
}

/* ------------------------------------------------------------ painting */

static void draw_desktop(Rect clip)
{
	gfx_set_clip(wm_screen, clip);
	for (int i = 0; i < wm_nwins; i++) {
		Win *w = wm_wins[i];
		if (w->flags & DESK_WF_DESKTOP) {
			gfx_blit(wm_screen, 0, MENUBAR_H, w->buf, w->stride, w->bw, w->bh, NULL);
			return;
		}
	}
	if (gfx_screen_bits == 1) {
		static const uint8_t checker[] = {170,85,170,85,170,85,170,85};
		gfx_pattern(wm_screen, clip, checker, C_BLACK, C_WHITE);
	} else
		gfx_pattern(wm_screen, clip, desk_pat, C_DESK_FG, C_DESK_BG);
}

/* Chicago includes the original Command key symbol. */
static const char *shortcut(int cmd)
{
	/* macOS Finder equivalents (docs/finder-spec.md section 3.2). */
	static const struct { int cmd; const char *key; } keys[] = {
	    {F_NEW_WINDOW, "N"},	{F_NEW, "Shift+N"},	   {F_NEW_WITH, "Opt+N"},  {F_OPEN, "O"}, {F_OPEN_BLUEBOX, "Opt+O"},
	    {F_INFO, "I"},		{F_DUP, "D"},		   {F_ALIAS, "L"},	   {F_ORIGINAL, "R"},
	    {F_LOOK, "Y"},		{F_FIND, "F"},		   {F_TRASH, "Delete"},	   {F_EJECT, "E"},
	    {F_COPY, "C"},		{F_PASTE, "V"},		   {F_MOVE_HERE, "Opt+V"}, {F_ALL, "A"},
	    {F_PATH, "Opt+C"},		{F_PREFS, ","},		   {F_ICONS, "1"},	   {F_NAME, "2"},
	    {F_TOOLBAR, "Opt+T"},	   {F_SIDEBAR, "Opt+S"},   {F_STATUS, "/"},
	    {F_BAR, "Opt+P"},		{F_UNIX, "Shift+."},	   {F_OPTIONS, "J"},	   {F_BACK, "["},
	    {F_FORWARD, "]"},		{F_PARENT, "Up"},	   {F_RECENTS, "Shift+F"}, {F_HD, "Shift+C"},
	    {F_APPS, "Shift+A"},	{F_HOME, "Shift+H"},	   {F_DESKTOP, "Shift+D"}, {F_DOCS, "Shift+O"},
	    {F_DOWNLOADS, "Opt+L"},	{F_NETWORK, "Shift+K"},	   {F_CONNECT, "K"},	   {F_GO, "Shift+G"},
	    {F_SEARCH, "Space"},	{F_TERM, "Shift+T"},	   {F_EMPTY, "Shift+Del"}, {F_REFRESH, "Opt+R"},
	    {F_HELP, "Shift+?"},
	};
	if (is_app(cmd)) {
		const char *k = app_key[(cmd - CMD_APP) / DESK_MENU_ITEMS][(cmd - CMD_APP) % DESK_MENU_ITEMS];
		return *k ? k : NULL;
	}
	if (cmd == CMD_NEW_BROWSER) return "N";
	if (!raw && cmd == CMD_CLOSE) return "W";
	if (cmd == CMD_QUIT) return "Q";
	if (cmd == F_UNDO) return "Z";
	if (cmd == F_CUT) return "X";
	if (cmd == F_PUTBACK) return NULL;
	for (unsigned k = 0; k < sizeof keys / sizeof keys[0]; k++)
		if (keys[k].cmd == cmd) return keys[k].key;
	return NULL;
}

/* Keep a full row at each end of a long menu for the page arrows. The
 * box stays put on the last page, even if it overlaps the previous one. */
static void place_menu(Menu *m, int x, int y, int width, int bottom)
{
	int slots = (bottom - (MENUBAR_H - 1) - 2) / ITEM_H;
	if (slots < 3) slots = 3;
	m->first = 0;
	m->hit = -1;
	m->rows = m->n <= slots ? m->n : slots - 2;
	int height = (m->n <= slots ? m->n : slots) * ITEM_H + 2;
	if (width > wm_screen->w - 4) width = wm_screen->w - 4;
	if (x + width + 2 > wm_screen->w) x = wm_screen->w - width - 2;
	if (x < 1) x = 1;
	if (y + height > bottom) y = bottom - height;
	m->box = rect_make(x, y, width, height);
}

/* The desktop's File menu while a native window is in front: New Window
 * for an Expedition window (the desktop starts another; a confined
 * Expedition cannot), the window's own File items, then Close Window and
 * Quit. A Mac's has Close Window alone. */
static void native_file_fill(void)
{
	Menu *m = &menus[1];
	int n = 0;
	if (!raw) {
		if (app_browser) m->items[n++] = (MenuItem){"New Window", CMD_NEW_BROWSER, 1};
		if (app_owner && app_file >= 0) {
			int k = app_file;
			for (int i = 0; i < app_n[k]; i++) {
				int line = !strcmp(app_label[k][i], "-");
				if (app_is_about[k][i] || (line && (!n || !strcmp(m->items[n - 1].label, "-"))))
					continue;
				m->items[n++] = (MenuItem){app_label[k][i], CMD_APP + k * DESK_MENU_ITEMS + i, app_enabled[k][i]};
			}
		}
		if (n && strcmp(m->items[n - 1].label, "-")) m->items[n++] = (MenuItem){"-", 0, 0};
	}
	m->items[n++] = (MenuItem){"Close Window", CMD_CLOSE, 1};
	if (!raw) {
		m->items[n++] = (MenuItem){"-", 0, 0};
		m->items[n++] = (MenuItem){"Quit", CMD_QUIT, 1};
	}
	m->n = n;
}

/* Copy the front window's own menus into the bar. Returns 1 if the bar
 * changed. The Finder's menus hold these slots while it is in front. */
static int app_menus_fill(Win *f)
{
	if (finder) return 0;
	int owner = f && !raw ? f->id : 0;
	if (owner == app_owner && app_gen == app_filled_gen) return 0;
	app_owner = owner;
	app_filled_gen = app_gen;
	app_browser = owner && (f->flags & DESK_WF_BROWSER);
	app_file = -1;
	app_nabout = 0;
	for (int k = 0; k < DESK_MENUS; k++) {
		Menu *m = &menus[APP_SLOT + k];
		const struct desk_menu *src = owner ? f->app_menu[k] : NULL;
		m->title = "";
		m->n = app_n[k] = 0;
		if (!src) continue;
		app_n[k] = src->n;
		memcpy(app_title[k], src->title, DESK_MENU_TITLE);
		int file = app_file < 0 && !strcmp(src->title, "File");
		if (file) app_file = k;
		else m->title = app_title[k];
		for (int i = 0; i < src->n; i++) {
			const struct desk_menu_item *it = &src->items[i];
			int cmd = CMD_APP + k * DESK_MENU_ITEMS + i;
			memcpy(app_label[k][i], it->label, DESK_MENU_LABEL);
			app_key[k][i][0] = it->key;
			app_key[k][i][1] = 0;
			app_cmd[k][i] = it->cmd;
			app_checked[k][i] = (it->flags & DESK_MI_CHECKED) != 0;
			app_enabled[k][i] = (it->flags & DESK_MI_ENABLED) != 0;
			app_is_about[k][i] = (it->flags & DESK_MI_ABOUT) && strcmp(it->label, "-");
			if (app_is_about[k][i]) {
				/* in the Apple menu only, or nowhere past the first few */
				if (app_nabout < APP_ABOUT) app_about[app_nabout++] = cmd;
				continue;
			}
			if (!file) m->items[m->n++] = (MenuItem){app_label[k][i], cmd, app_enabled[k][i]};
		}
		/* only About items, or a File menu: no title of its own */
		if (!m->n) m->title = "";
	}
	native_file_fill();
	return 1;
}

static void layout_menus(void)
{
	int x = 10;
	for (int i = 0; i < NMENUS; i++) {
		Menu *m = &menus[i];
		/* Only show commands supplied by the active application. */
		if (!finder && ((i == 2 && raw) || (i == 3 && !raw))) {
			m->trect = (Rect){0};
			continue;
		}
		if (i < WINMENU && m->title && !*m->title) { m->trect = (Rect){0}; continue; }
		if (m->title == WINDOWS_MENU) {
			m->trect = appmenu_trect();
		} else {
			int tw = m->title ? gfx_text_width(m->title, 1) : EMBLEM_W;
			m->trect = (Rect){ x - 8 + (m->title ? 0 : 2), 0, x + tw + 8 - (m->title ? 0 : 2), MENUBAR_H - 1 };
			x += tw + 16 - (m->title ? 0 : 4);
			menus_x1 = m->trect.x1;
		}
		int bw = 0;
		for (int k = 0; k < m->n; k++) {
			int iw = gfx_text_width(m->items[k].label, 1);
			const char *key = shortcut(m->items[k].cmd);
			if (key)
				iw += 20 + gfx_text_width(gfx_rom_fonts() ? "\021" : "Cmd+", 1) +
				      gfx_text_width(key, 1);
			if (iw > bw)
				bw = iw;
		}
		place_menu(m, m->trect.x0, MENUBAR_H - 1, bw + 32, wm_screen->h - 1);
	}
}

/* An integrated Mac supplies the left part of the bar. The clock, expand
 * button and switcher stay together at the right, even for narrow Macs. */
static int app_bar_end(Win *w)
{
	if (!w || !(w->flags & DESK_WF_APP) || w->bh < MENUBAR_H) return 0;
	int end = menus[WINMENU].trect.x0 - EXPAND_WIDTH - CLOCK_WIDTH;
	return end < w->bw ? end : w->bw;
}

static int expandable(Win *w)
{
	return w && !w->phase && (w->flags & DESK_WF_RAW) && (w->flags & DESK_WF_POLL) &&
	       w->bw <= wm_screen->w && w->bh <= wm_screen->h;
}

/* Seamless Macs own the pixels in every guest title bar. */
static Rect expand_box(Win *w)
{
	if (w->flags & DESK_WF_APP) return rect_make(menus[WINMENU].trect.x0-EXPAND_WIDTH+2, 3, 13, 13);
	return rect_offset(close_box(w), closable(w) ? 16 : 0, 0);
}

static void draw_expand(Win *w)
{
	Rect b = expand_box(w);
	int down = tracking == TR_EXPAND && track_win == w && close_pressed;
	Surface *s = wm_screen;
	uint8_t ink = down ? C_WHITE : C_BLACK;
	if (b.x1 - b.x0 > 11) {
		/* Menu bar button: a raised box with arrows to opposite corners. */
		Rect f = rect_make(b.x0, b.y0, 12, 12);
		if (!down) {
			gfx_hline(s, f.x0+1, f.x1+1, f.y1, C_BLACK);
			gfx_fill(s, rect_make(f.x1, f.y0+1, 1, 12), C_BLACK);
		} else f = rect_offset(f, 1, 1);
		gfx_fill(s, f, down ? C_BLACK : C_WHITE);
		gfx_frame(s, f, C_BLACK);
		for (int i = 0; i < 4; i++) {
			gfx_hline(s, f.x0+2, f.x0+6-i, f.y1-3-i, ink);
			gfx_hline(s, f.x1-6+i, f.x1-2, f.y0+2+i, ink);
		}
		gfx_line(s, f.x0+3, f.y1-4, f.x1-4, f.y0+3, ink);	/* shaft */
		return;
	}
	gfx_fill(s, b, down ? C_BLACK : C_WHITE);
	gfx_frame(s, b, C_BLACK);
	for (int i = 0; i < 4; i++) {
		gfx_hline(s, b.x0+2, b.x0+6-i, b.y1-3-i, ink);
		gfx_hline(s, b.x1-6+i, b.x1-2, b.y0+2+i, ink);
	}
}

static int app_contains(Win *w, int x, int y)
{
	if (w->phase) return 0;
	if (y < MENUBAR_H) return w == wm_front() && x < app_bar_end(w);
	for (int i = 0; i < w->nrects; i++)
		if (rect_contains(w->rects[i], x, y)) return 1;
	return 0;
}

int wm_truecolor;
uint32_t *wm_rgb;
uint16_t *wm_rgb16;
static int direct_plane_failed;

/* The same conversion for exposure and for polling shared Mac pixels.
 * Low-depth hardware uses the desktop color cube and neutral ramp. */
static uint32_t direct_pixel(Win *w, const uint8_t *row, int i)
{
	if (w->flags & DESK_WF_RGB32)
		return ((const volatile uint32_t *)row)[i] & 0xffffff;
	return wm_rgb555_to_rgb(((const volatile uint16_t *)row)[i]);
}
static uint8_t indexed_color(uint32_t v)
{
	int r = v >> 16, g = (v >> 8) & 255, b = v & 255;
	int k = (5 - (r + 25) / 51) * 36 + (5 - (g + 25) / 51) * 6 + 5 - (b + 25) / 51;
	if (k == 215)
		k = 255;
	if (r == g && g == b) {
		int level = (255 - r + 8) / 17;
		if (level % 3)
			k = 244 + level - level / 3;
	}
	return k;
}

/* A screen-sized plane costs 2 or 4 bytes a pixel (3.9 MB at 1152x870 in
 * Millions), which an 8-20 MB Mac misses while no Mac draws in direct
 * colour. Without the memory, direct windows use the colour cube. */
static int direct_plane(void)
{
	if (wm_rgb || wm_rgb16) return 1;
	if (!wm_truecolor || direct_plane_failed || !wm_screen) return 0;
	size_t n = (size_t)wm_screen->w * wm_screen->h;
	if (wm_truecolor == 16) wm_rgb16 = calloc(n, sizeof *wm_rgb16);
	else wm_rgb = calloc(n, sizeof *wm_rgb);
	if (wm_rgb || wm_rgb16) return 1;
	direct_plane_failed = 1;
	fprintf(stderr, "desk: no memory for direct colour (%zu KB): using 256 colours\n",
	        n * (wm_truecolor == 16 ? 2 : 4) / 1024);
	return 0;
}

/* After the last direct-colour window has gone and been painted over. */
static void direct_plane_release(void)
{
	if (!wm_truecolor) return;	/* (tests set wm_rgb themselves) */
	for (int i = 0; i < wm_nwins; i++)
		if (wm_wins[i]->flags & (DESK_WF_RGB16 | DESK_WF_RGB32)) return;
	free(wm_rgb);
	free(wm_rgb16);
	wm_rgb = NULL;
	wm_rgb16 = NULL;
	direct_plane_failed = 0;
}

static int direct_row(Win *w, int y, int x0, int x1)
{
	const uint8_t *row = w->buf + (y - image_top(w)) * w->stride;
	uint8_t *dst = wm_screen->pix + y * wm_screen->stride;
	int changed = 0;
	direct_plane();
	if (wm_rgb16) {
		/* RGB555 kept as it is: a 16-bit Mac's pixels reach a 16-bit
		 * screen unchanged (test_display) */
		uint16_t *rgb = wm_rgb16 + y * wm_screen->w;
		int rgb32 = w->flags & DESK_WF_RGB32;
		for (int x = x0; x < x1; x++) {
			int i = x - w->content.x0;
			uint16_t v = 0x8000 | (rgb32 ? display_rgb555(((const volatile uint32_t *)row)[i])
			                             : ((const volatile uint16_t *)row)[i] & 0x7fff);
			if (rgb[x] == v && dst[x] == WM_DIRECT)
				continue;
			rgb[x] = v;
			dst[x] = WM_DIRECT;
			changed = 1;
		}
		return changed;
	}
	uint32_t *rgb = wm_rgb ? wm_rgb + y * wm_screen->w : NULL;
	for (int x = x0; x < x1; x++) {
		int i = x - w->content.x0;
		uint32_t v = direct_pixel(w, row, i);
		if (rgb) {
			v |= 0x1000000;
			if (rgb[x] == v && dst[x] == WM_DIRECT)
				continue;
			rgb[x] = v;
			dst[x] = WM_DIRECT;
		} else {
			int k = indexed_color(v);
			if (dst[x] == k) continue;
			dst[x] = k;
		}
		changed = 1;
	}
	return changed;
}

static void app_pixels(Win *w, Rect clip)
{
	gfx_set_clip(wm_screen, clip);
	if (w->flags & (DESK_WF_RGB16 | DESK_WF_RGB32)) {
		for (int y = clip.y0; y < clip.y1; y++) direct_row(w, y, clip.x0, clip.x1);
		return;
	}
	gfx_blit(wm_screen, w->content.x0, image_top(w), w->buf, w->stride, w->bw, w->bh,
	         w->lut_identity ? NULL : w->lut);
}

static const int corner_width[4] = {4, 2, 1, 1};
static int platinum(void) { return gfx_platinum && gfx_screen_bits > 1; }

static void draw_menubar(Rect clip)
{
	Surface *s = wm_screen;
	gfx_set_clip(s, clip);
	Rect bar = { 0, 0, s->w, MENUBAR_H - 1 };
	gfx_fill(s, bar, platinum() ? C_GRAY2 : C_WHITE);
	if (platinum()) gfx_bevel(s, bar, 0);
	gfx_hline(s, 0, s->w, MENUBAR_H - 1, C_BLACK);
	int end = app_bar_end(wm_front());
	if (end > 0) {
		app_pixels(wm_front(), rect_isect(clip, rect_make(0, 0, end, MENUBAR_H)));
		gfx_set_clip(s, clip);
		if (expandable(wm_front())) draw_expand(wm_front());
	}
	for (int i = end > 0 ? WINMENU : 0; i < NMENUS; i++) {
		Menu *m = &menus[i];
		if (rect_empty(m->trect)) continue;
		int on = (i == open_menu);
		if (on)
			gfx_fill(s, m->trect, platinum() ? C_HILITE : C_BLACK);
		if (m->title == WINDOWS_MENU) {
			uint8_t c[2] = { on ? C_WHITE : C_BLACK, on ? C_BLACK : C_WHITE };
			gfx_picture(s, m->trect.x0 + 6, 4, winicon, WINICON_H, "kw", c);
		} else if (m->title) {
			gfx_text(s, m->trect.x0 + 8, 14, m->title, on ? C_WHITE : C_BLACK, 1);
		} else {
			static const char keys[] = "kabc";
			uint8_t c[4] = { on ? C_WHITE : C_BLACK, C_FACE1, C_FACE2, C_FACE3 };
			if (gfx_rom_fonts())
				gfx_text(s, m->trect.x0 + 7, 15, "\024", c[0], 1);
			else
				gfx_picture(s, m->trect.x0 + 6, 3, emblem, EMBLEM_H, keys, c);
		}
	}
	/* A cold launch takes several seconds. Keep the existing desktop
	 * usable and acknowledge the request in unused menu-bar space. */
	if (!end) {
		for (int i = wm_nwins - 1; i >= 0; i--) {
			if (wm_wins[i]->phase != WM_STARTING) continue;
			char label[DESK_TITLE_LEN + 16];
			snprintf(label, sizeof label, "Opening %s...", wm_wins[i]->title);
			int x = menus[WINMENU].trect.x0 - CLOCK_WIDTH - gfx_text_width(label, 0) - 16;
			if (x > menus_x1 + 8) gfx_text(s, x, 14, label, C_GRAY5, 0);
			break;
		}
	}
	int cx = menus[WINMENU].trect.x0 - CLOCK_WIDTH - (end > 0 ? EXPAND_WIDTH : 0);
	if (cx >= (end > 0 ? end : menus_x1))
		gfx_text(s, cx + 5, 14, clock_text, C_BLACK, 1);
	/* rounded top corners of the screen */
	for (int y = 0; y < 4; y++) {
		gfx_hline(s, 0, corner_width[y], y, C_BLACK);
		gfx_hline(s, s->w - corner_width[y], s->w, y, C_BLACK);
	}
}

static Rect item_rect(Menu *m, int k)
{
	int slot = k == PAGE_UP ? 0 : k == PAGE_DOWN ? m->rows + 1 : k - m->first + (m->rows < m->n);
	return rect_make(m->box.x0 + 1, m->box.y0 + 1 + slot * ITEM_H, m->box.x1 - m->box.x0 - 2, ITEM_H);
}

static int can_page(Menu *m, int k)
{
	return k == PAGE_UP ? m->first > 0 : k == PAGE_DOWN && m->first + m->rows < m->n;
}

static void draw_page_arrow(Menu *m, int k)
{
	Rect r = item_rect(m, k);
	int enabled = can_page(m, k), on = enabled && m->hit == k;
	if (on) gfx_fill(wm_screen, r, platinum() ? C_HILITE : C_BLACK);
	int x = (r.x0 + r.x1) / 2;
	for (int i = 0; i < 6; i++)
		gfx_hline(wm_screen, x-i, x+i+1, r.y0 + (k == PAGE_UP ? 5+i : 10-i),
		          !enabled ? C_GRAY3 : on ? C_WHITE : C_BLACK);
}

#include "panel_icons.h"

static void draw_menu(Rect clip, Menu *m)
{
	Surface *s = wm_screen;
	gfx_set_clip(s, clip);
	gfx_fill(s, m->box, platinum() ? C_GRAY2 : C_WHITE);
	gfx_frame(s, m->box, C_BLACK);
	gfx_set_clip(s, rect_isect(clip, rect_inset(m->box, 1)));
	if (m->rows < m->n) {
		draw_page_arrow(m, PAGE_UP);
		draw_page_arrow(m, PAGE_DOWN);
	}
	for (int k = m->first; k < m->first + m->rows; k++) {
		Rect ir = item_rect(m, k);
		if (rect_empty(rect_isect(clip, ir))) continue;
		MenuItem *it = &m->items[k];
		if (!strcmp(it->label, "-")) {
			for (int x = ir.x0; x < ir.x1; x += 2)
				gfx_fill(s, rect_make(x, ir.y0 + ITEM_H / 2 - 1, 1, 1), C_GRAY3);
			continue;
		}
		int on = (k == m->hit);
		if (on)
			gfx_fill(s, ir, platinum() ? C_HILITE : C_BLACK);
		int left = ir.x0 + 14;
		if (is_sub(it->cmd)) {
			for (int j = 0; j < 5; j++)
				gfx_vline(s, ir.x1 - 11 + j, ir.y0 + 4 + j, ir.y0 + 13 - j, on ? C_WHITE : C_BLACK);
		}
		if (m == &panels && sub_cmd == CMD_CONTROLS) {
			panel_icon(s, it->cmd, ir.x0 + 4, ir.y0, on);
			left = ir.x0 + 26;
		}
		gfx_text(s, left, ir.y0 + 12, it->label,
			 !it->enabled ? C_GRAY3 : on ? C_WHITE : C_BLACK, 1);
		const char *key = m == &popup.menu && popup.tile >= 0 ? NULL : shortcut(it->cmd);
		if (key) {
			const char *prefix = gfx_rom_fonts() ? "\021" : "Cmd+";
			int x = ir.x1 - 10 - gfx_text_width(key, 1) - gfx_text_width(prefix, 1);
			int ink = !it->enabled ? C_GRAY3 : on ? C_WHITE : C_BLACK;
			x = gfx_text(s, x, ir.y0 + 12, prefix, ink, 1);
			gfx_text(s, x, ir.y0 + 12, key, ink, 1);
		}
		if ((m == &menus[WINMENU] && k == winmenu_front) ||	/* check mark: the front window */
		    (is_app(it->cmd) && app_checked[(it->cmd - CMD_APP) / DESK_MENU_ITEMS][(it->cmd - CMD_APP) % DESK_MENU_ITEMS])) {
			uint8_t c = on ? C_WHITE : C_BLACK;
			gfx_line(s, ir.x0 + 3, ir.y0 + 8, ir.x0 + 5, ir.y0 + 11, c);
			gfx_line(s, ir.x0 + 5, ir.y0 + 11, ir.x0 + 10, ir.y0 + 4, c);
			gfx_line(s, ir.x0 + 4, ir.y0 + 8, ir.x0 + 6, ir.y0 + 11, c);
		}
	}
}

static void draw_shadow(Rect clip)
{
	gfx_set_clip(wm_screen, clip);
	gfx_fill(wm_screen, clip, C_BLACK);
}

static void title_control(Surface *s, Rect r)
{
	gfx_fill(s, r, platinum() ? C_GRAY2 : C_WHITE);
	gfx_frame(s, r, C_BLACK);
	if (platinum()) gfx_bevel(s, rect_inset(r, 1), 0);
}

static void draw_window(Win *w, Rect clip)
{
	Surface *s = wm_screen;
	Rect f = win_frame(w);
	int active = (w == wm_front());
	uint8_t title = gfx_screen_bits == 1 ? C_WHITE : platinum() ? C_GRAY2 : C_TITLE_BG;
	gfx_set_clip(s, clip);
	Rect tb = { f.x0 + 1, f.y0 + 1, f.x1 - 1, w->content.y0 - 1 };
	if (!plain(w) && !rect_empty(rect_isect(clip, (Rect){ f.x0, f.y0, f.x1, w->content.y0 }))) {
		gfx_frame(s, f, C_BLACK);
		gfx_hline(s, f.x0, f.x1, w->content.y0 - 1, C_BLACK);
		gfx_fill(s, tb, active ? title : platinum() ? C_GRAY1 : C_WHITE);
		int tw = gfx_text_width(w->title, 1);
		int tx = (f.x0 + f.x1 - tw) / 2;
		if (active) {
			for (int i = 0; i < 6; i++) {
				int y = f.y0 + 4 + 2 * i;
				if (platinum()) gfx_hline(s, tb.x0+2, tb.x1-2, y-1, C_WHITE);
				gfx_hline(s, tb.x0+1, tb.x1-1, y, gfx_screen_bits == 1 ? C_BLACK : C_TITLE_LINE);
			}
			gfx_fill(s, (Rect){ tx - 7, tb.y0, tx + tw + 6, tb.y1 }, title);
			if (w->flags & DESK_WF_ZOOM) {
				if (desktop_window()) {
					Rect m = minimize_box(w);
					gfx_fill(s, rect_inset(m, -2), title);
					title_control(s, m);
					gfx_hline(s, m.x0 + 2, m.x1 - 2, m.y1 - 3, C_BLACK);
				}
				Rect z = zoom_box(w);
				gfx_fill(s, rect_inset(z, -2), title);
				title_control(s, z);
				gfx_frame(s, rect_make(z.x0, z.y0, w->zoomed ? 8 : 6, w->zoomed ? 8 : 6), C_BLACK);
			} else if (pan_range(w)) {
				Rect b = zoom_box(w);
				gfx_fill(s, rect_inset(b, -2), title);
				gfx_fill(s, b, C_WHITE);
				gfx_frame(s, b, C_BLACK);
				for (int i = 0; i < 4; i++)
					gfx_hline(s, b.x0+5-i, b.x0+6+i, b.y0+(w->pan_y ? 3+i : 7-i), C_BLACK);
			}
			if (expandable(w)) {
				gfx_fill(s, rect_inset(expand_box(w), -2), title);
				draw_expand(w);
			}
			if (closable(w)) {
				Rect cb = close_box(w);
				gfx_fill(s, rect_inset(cb, -2), title);
				title_control(s, cb);
				if (tracking == TR_CLOSE && track_win == w && close_pressed) {
					gfx_line(s, cb.x0 + 2, cb.y0 + 2, cb.x1 - 3, cb.y1 - 3, C_BLACK);
					gfx_line(s, cb.x1 - 3, cb.y0 + 2, cb.x0 + 2, cb.y1 - 3, C_BLACK);
					gfx_hline(s, cb.x0 + 2, cb.x1 - 2, (cb.y0 + cb.y1) / 2, C_BLACK);
					gfx_vline(s, (cb.x0 + cb.x1) / 2, cb.y0 + 2, cb.y1 - 2, C_BLACK);
				}
			}
		}
		if (platinum()) gfx_bevel(s, tb, 0);
		int left = expandable(w) && closable(w) ? 38 : 22;
		gfx_set_clip(s, rect_isect(clip, (Rect){f.x0 + left, f.y0, f.x1 - ((w->flags & DESK_WF_ZOOM) && desktop_window() ? 38 : 22), f.y0 + TITLE_H}));
		gfx_text(s, tx, f.y0 + 14, w->title, active ? C_BLACK : C_GRAY4, 1);
	}
	gfx_set_clip(s, clip);
	gfx_frame(s, f, C_BLACK);
	if (w->shaded) return;
	Rect cr = rect_isect(clip, w->content);
	if (!rect_empty(cr) && w->buf) {
		app_pixels(w, cr);
	}
}

/* MacBox launch animation and optional application splash. */
/* Two hops and a pause. Each entry supplies both the new height and
 * the union of the old and new icon bounds, relative to its resting slot. */
#define HOP(a,b) {b, (a) > (b) ? (a) : (b), (a) > (b) ? (a)-(b) : (b)-(a)}
static const struct { uint8_t rise, upper, travel; } bounce[] = {
	HOP(0,0), HOP(0,6), HOP(6,12), HOP(12,15), HOP(15,17), HOP(17,18),
	HOP(18,17), HOP(17,15), HOP(15,12), HOP(12,6), HOP(6,0),
	HOP(0,4), HOP(4,8), HOP(8,9), HOP(9,8), HOP(8,4), HOP(4,0),
	HOP(0,0), HOP(0,0), HOP(0,0)
};
#undef HOP
static unsigned animation;
static uint32_t next_frame, launch_t0;
static int launch_id;	/* the launch whose bounce started at launch_t0 */
static unsigned launch_frames;	/* frames since the launch began, for the dialog's stripes */
static int launch_period(void);
static Win *starting(void)
{
	for (int i = wm_nwins - 1; i >= 0; i--)
		if (wm_wins[i]->phase == WM_STARTING) return wm_wins[i];
	return NULL;
}

/* Every launch shows the Opening dialog (launch_progress.h) at the
 * bottom centre, above the Dock's place, from the click until the Mac's
 * first window: the stage, a bar, and the reason if it fails. */
static LaunchList launches = {.drawn_token = -1};
static uint32_t launch_next, launch_expired;
static uint32_t launch_now;	/* the time it is drawn for: the last tick's or message's */
static int launch_dirty;	/* a message or a click changed it: look again */
static int launch_dialog(void);
static Rect launch_rect(void);
static int launch_contains(int x, int y)
{
	Win *w = starting();
	return (w && w->nrects && rect_contains(w->rects[0], x, y)) ||
	       (launch_dialog() && rect_contains(launch_rect(), x, y));
}

static int frame_delay(uint32_t now)
{
	int delay = (int)(next_frame - now);
	return delay > 0 && delay <= launch_period() ? delay : 0;
}

/* A MacBox may have several disjoint windows and a transparent desktop. */
static Rect window_area(Win *w)
{
	if (!(w->flags & DESK_WF_APP)) return win_frame(w);
	Rect r = {0};
	for (int i = 0; i < w->nrects; i++) r = rect_union(r, w->rects[i]);
	return r;
}

#include "workspace.h"

/* With the Dock off there is no bounce: launch_frames only times the
 * splash refresh. The dialog has its own clock (lp_due). */
static int launch_period(void) { return autohide == DOCK_OFF ? 500 : wm_effects ? 65 : 500; }
static int launch_dialog(void) { return lp_front(&launches) && !fullscreen && !overview; }
static Rect launch_rect(void)
{
	return lp_rect(wm_screen->w, wm_screen->h - (autohide == DOCK_OFF ? 0 : 47));
}

static void draw_launch(Rect clip)
{
	Launch *l = lp_front(&launches);
	if (!l) return;
	gfx_set_clip(wm_screen, clip);
	Rect r = launch_rect();
	uint32_t now = launch_now;
	/* A whole picture: what lp_changed compares the next one with */
	if (clip.x0 <= r.x0 && clip.y0 <= r.y0 && clip.x1 >= r.x1 && clip.y1 >= r.y1) {
		int bar_only;
		lp_changed(&launches, now, &bar_only);
	}
	/* The pole's and a creeping bar's steps: only the inside of the bar */
	Rect in = rect_inset(lp_bar(r), 1);
	if (l->stage != LP_FAILED && clip.x0 >= in.x0 && clip.x1 <= in.x1 && clip.y0 >= in.y0 && clip.y1 <= in.y1) {
		lp_draw_bar(wm_screen, r, l, now);
		return;
	}
	uint8_t icon[32*32];
	if (!lp_icon(l, icon)) {
		/* The Dock's art for this name: its pin's icon, else a plain one */
		Tile t = {NULL, -1, l->title};
		for (int j = 0; j < npins; j++)
			if (!strcmp(pinned[j].name, l->title)) { t.pin = j; break; }
		tile_art(icon, &t, TILE_APP, C_WHITE);
	}
	lp_draw(wm_screen, r, l, now, icon, 0);
}

static Rect icon_area(Win *w)
{
	/* Without a Dock, a minimized window goes to the Application menu,
	 * which lists it. */
	if (w->minimized && autohide == DOCK_OFF)
		return menus[WINMENU].trect;
	if (w->minimized && desktop_window()) {
		Dock d;
		dock_layout(&d);
		for (int i = d.divider; i < d.n; i++)
			if (d.items[i].win == w)
				return rect_make(tile_center(&d, i) - 16, d.box.y0 + 6, 32, 32);
	}
	return rect_make(wm_ptr_x - 16, wm_ptr_y - 16, 32, 32);
}

typedef struct { Rect r; int what; Win *w; } Piece;	/* what: 0 menu, 1 bar, 2 shadow, 3 window */

static int layer_pieces(Piece *p, int max, Dock *dock)
{
	/* Overview owns the entire display, including the menu bar and clock. */
	if (overview) {
		p[0] = (Piece){screen_rect(), 8, NULL};
		return 1;
	}
	int n = 0;
	if (popup.visible) {
		Rect b = popup.menu.box;
		p[n++] = (Piece){b, 9, NULL};
		p[n++] = (Piece){{b.x1, b.y0+2, b.x1+1, b.y1+1}, 2, NULL};
		p[n++] = (Piece){{b.x0+2, b.y1, b.x1, b.y1+1}, 2, NULL};
	}
	for (int sub = submenu; sub >= 0 && open_menu >= 0; sub--) {
		Rect b = sub ? panels.box : menus[open_menu].box;
		p[n++] = (Piece){ b, sub ? 5 : 0, NULL };
		p[n++] = (Piece){ { b.x1, b.y0 + 2, b.x1 + 1, b.y1 + 1 }, 2, NULL };
		p[n++] = (Piece){ { b.x0 + 2, b.y1, b.x1, b.y1 + 1 }, 2, NULL };
	}
	p[n++] = (Piece){ { 0, 0, wm_screen->w, MENUBAR_H }, 1, NULL };
	if (dock) {
		p[n++] = (Piece){dock->box, 7, NULL};
		if (!rect_empty(dock->lift))
			p[n++] = (Piece){dock->lift, 7, NULL};
		if (!rect_empty(dock->tip))
			p[n++] = (Piece){dock->tip, 7, NULL};
	}
	Win *launch = starting();
	if (launch_dialog()) p[n++] = (Piece){ launch_rect(), 6, NULL };
	if (launch && launch->nrects) p[n++] = (Piece){ launch->rects[0], 4, launch };
	for (int i = 0; i < wm_nwins && n + 3 <= max; i++) {
		Win *w = wm_wins[i];
		if (w->id == motion.reveal_id || !here(w) || w->phase || (w->flags & DESK_WF_DESKTOP))
			continue;
		if (w->flags & DESK_WF_APP) {
			for (int k = 0; k < w->nrects && n < max; k++)
				p[n++] = (Piece){ w->rects[k], 4, w };
			continue;
		}
		Rect f = win_frame(w);
		p[n++] = (Piece){ f, 3, w };
		p[n++] = (Piece){ { f.x1, f.y0 + 2, f.x1 + 1, f.y1 + 1 }, 2, NULL };
		p[n++] = (Piece){ { f.x0 + 2, f.y1, f.x1, f.y1 + 1 }, 2, NULL };
	}
	return n;
}

static void clear_direct(Rect r)
{
	if (wm_rgb)
		for (int y = r.y0; y < r.y1; y++)
			memset(wm_rgb + y * wm_screen->w + r.x0, 0, (r.x1 - r.x0) * sizeof *wm_rgb);
	if (wm_rgb16)
		for (int y = r.y0; y < r.y1; y++)
			memset(wm_rgb16 + y * wm_screen->w + r.x0, 0, (r.x1 - r.x0) * sizeof *wm_rgb16);
}

static void draw_piece(Piece *p, Rect clip, Dock *dock)
{
	switch (p->what) {
	case 0: draw_menu(clip, &menus[open_menu]); break;
	case 9: draw_menu(clip, &popup.menu); break;
	case 8:
		draw_overview(clip);
		break;
	case 7:
		draw_dock(dock,clip);
		break;
	case 5: draw_menu(clip, &panels); break;
	case 1: draw_menubar(clip); break;
	case 2: draw_shadow(clip); break;
	case 3: draw_window(p->w, clip); break;
	case 4: app_pixels(p->w, clip); break;
	case 6: draw_launch(clip); break;
	}
}

/* One layout serves every clipped piece of a paint, including the part
 * of a bouncing icon that extends above the Dock. */
static void paint_layers(Rect r, Dock *dock)
{
	if (private_panel || startup || fullscreen) return;
	static Region rem;
	static Piece pieces[DESK_RECTS * MAX_WINDOWS + 12];
	r = rect_isect(r, screen_rect());
	if (rect_empty(r))
		return;
	screen_begin(r);
	Rect ol = ol_rect;
	int had_outline = ol_drawn_any(r);
	if (had_outline)
		outline_hide();
	clear_direct(r);
	int n = layer_pieces(pieces, sizeof pieces / sizeof pieces[0], dock);
	region_set(&rem, r);
	for (int i = 0; i < n && rem.n; i++) {
		for (int k = 0; k < rem.n; k++) {
			Rect x = rect_isect(rem.r[k], pieces[i].r);
			if (!rect_empty(x))
				draw_piece(&pieces[i], x, dock);
		}
		region_subtract(&rem, pieces[i].r);
		if (rem.overflow)
			break;
	}
	if (rem.overflow) {
		/* too fragmented: paint back to front instead (correct, may flicker) */
		clear_direct(r);
		draw_desktop(r);
		for (int i = n - 1; i >= 0; i--) {
			Rect x = rect_isect(r, pieces[i].r);
			if (!rect_empty(x)) clear_direct(x);
			if (!rect_empty(x))
				draw_piece(&pieces[i], x, dock);
		}
	} else {
		for (int k = 0; k < rem.n; k++)
			draw_desktop(rem.r[k]);
	}
	wm_screen->clip = screen_rect();
	if (had_outline) {
		ol_rect = ol;
		outline_redraw();
	}
	screen_end(r);
}

static void paint(Rect r)
{
	if (private_panel || startup || fullscreen || paint_hold) return;
	if (!rect_empty(rect_isect(r,dock_area())) && show_dock()) {
		Dock d;
		dock_layout(&d);
		paint_layers(r,&d);
	} else paint_layers(r,NULL);
}

static void full_paint(Rect r)
{
	r = rect_isect(r, screen_rect());
	if (rect_empty(r)) return;
	screen_begin(r);
	clear_direct(r);
	if (fullscreen->bw != wm_screen->w || fullscreen->bh != wm_screen->h)
		gfx_fill(wm_screen, r, C_BLACK);
	Rect clip = rect_isect(r, fullscreen->content);
	if (!rect_empty(clip)) app_pixels(fullscreen, clip);
	wm_screen->clip = screen_rect();
	screen_end(r);
}

void wm_redraw_all(void)
{
	if (fullscreen) full_paint(screen_rect());
	else paint(screen_rect());
}

static int area(Rect r) { return (r.x1-r.x0) * (r.y1-r.y0); }

/* A small move used to draw most of the window twice, directly into
 * VRAM on 8-bit Macs. Combine nearby updates, but never pay to paint
 * a wide gap after a large jump. Compare only the on-screen portions. */
static void paint_pair(Rect a, Rect b)
{
	a = rect_isect(a, screen_rect());
	b = rect_isect(b, screen_rect());
	if (rect_empty(a)) { paint(b); return; }
	if (rect_empty(b)) { paint(a); return; }
	Rect both = rect_union(a, b);
	if (area(both) <= area(a) + area(b)) paint(both);
	else { paint(a); paint(b); }
}

/* ------------------------------------------------------------- windows */

/* An uncapped emulator can run several guest seconds per host second.
 * Preserve the ordinary hardware defaults unless explicitly configured. */
unsigned wm_click_ms(unsigned normal)
{
	const char *s = getenv("DESK_DOUBLE_CLICK_MS");
	if (!s) return prefs_click_ms(normal);
	char *end;
	long ms = strtol(s, &end, 10);
	return !*end && ms >= 100 && ms <= 5000 ? (unsigned)ms : normal;
}

/* Energy Saver (docs/control-panels.md): after no input for the chosen
 * time the platform dims the screen, then turns it off. While it is off
 * nothing is painted or polled and wm_timeout() asks for no wakeup. */
static struct { uint32_t input; int level, swallow_button, swallow_key; } energy;
static uint32_t energy_after(int level)
{
	if (!desk_prefs.h.type) return 0;
	int k = desk_prefs.v[level == 1 ? P_DIM : P_BLANK];
	return (k < 6 ? (level == 1 ? prefs_dim_minutes : prefs_blank_minutes)[k] : 0) * 60000u;
}
/* ms until the next level is due (its number in *level), or -1. */
static int energy_due(uint32_t now, int *level)
{
	uint32_t dim = energy_after(1), off = energy_after(2);
	if (off && dim >= off) dim = 0;
	int next = energy.level < 1 && dim ? 1 : energy.level < 2 && off ? 2 : 0;
	if (!next) return -1;
	*level = next;
	int32_t d = (int32_t)(energy.input + (next == 1 ? dim : off) - now);
	return d < 0 ? 0 : d;
}
static void energy_set(int level)
{
	if (level == energy.level) return;
	if (direct_win) direct_end();
	int was = energy.level;
	energy.level = level;
	plat_energy(level);
	if (level || !wm_screen) return;
	/* Back on: show what was painted meanwhile and poll every Mac now. */
	if (was == 2)
		for (int i = 0; i < wm_nwins; i++) wm_wins[i]->next_poll = 0;
	plat_present(screen_rect());
}
/* Any input restarts the timer. Returns 1 if the screen was off. */
static int energy_wake(void)
{
	energy.input = plat_now_ms();
	int was = energy.level;
	if (was) energy_set(0);
	return was == 2;
}
int wm_energy_level(void) { return energy.level; }

/* Since when the window in front has had its picture on the screen, for a
 * question that must have been seen before it is answered (filedialog.c).
 * A window's picture is not there while its outline still zooms open,
 * under the overview, a private panel or the startup picture, on a dark
 * screen, or when another window is in front of it. No event tells a
 * window that it is back from most of these, so the state is looked at
 * instead: before each input event and each tick is acted on, after a
 * tick's animations, and when wm_shown_since asks. Input, ticks and
 * clients' requests are what change it, and the server's loop ticks after
 * it has handled those, so a change is noticed in the turn of the loop
 * that made it, and never counts from earlier than it happened. */
static struct { int id; uint32_t since; } shown;
static void shown_track(void)
{
	Win *w = wm_front();
	int id = w && !w->shaded && w->id != motion.reveal_id && !overview && !private_panel && !startup &&
		 energy.level < 2 ? w->id : 0;
	if (id == shown.id) return;
	shown.id = id;
	shown.since = plat_now_ms();
}
int wm_shown_since(const Win *w, uint32_t *since)
{
	shown_track();
	if (!w || shown.id != w->id) return 0;
	*since = shown.since;
	return 1;
}

static int update_menu_clock(uint32_t now);
void wm_prefs_changed(unsigned groups)
{
	if (groups & DESK_PREFS_ENERGY) energy.input = plat_now_ms();
	if (groups & DESK_PREFS_LABELS)
		for (int i = 0; i < (int)(sizeof menus / sizeof menus[0]); i++)
			if (menus[i].title && !strcmp(menus[i].title, "Label"))
				for (int k = 1; k <= DESK_LABELS && k < menus[i].n; k++)
					menus[i].items[k].label = prefs_label_name(k);
	if (groups & DESK_PREFS_CLOCK) clock_text[0] = 0, clock_next = 0;
	if (wm_screen && (groups & (DESK_PREFS_APPEARANCE | DESK_PREFS_CLOCK | DESK_PREFS_LABELS))) {
		if (groups & DESK_PREFS_CLOCK) update_menu_clock(plat_now_ms());
		wm_redraw_all();
	}
}

static void cursor_use(int is_watch)
{
	for (int y = 0; y < CURSOR_H; y++) {
		const char *p = cur_shape[y] = is_watch ? watch[y] : arrow[y];
		int l = 0, r = CURSOR_W;
		while (l < r && p[l] == '.') l++;
		while (r > l && p[r - 1] == '.') r--;
		cur_left[y] = l;
		cur_right[y] = r;
	}
}

static void wait_show(void)
{
	int was = cur_drawn;
	cursor_erase();		/* with the old shape's edges */
	if (waiting.on) watch_frame(waiting.frame);
	cursor_use(waiting.on);
	if (!was) return;
	cursor_draw();
	plat_present(cur_rect);
}

void wm_wait_cursor(int on)
{
	if (waiting.on == on) return;
	waiting.on = on;
	waiting.frame = 0;
	waiting.next = plat_now_ms() + WATCH_MS;
	wait_show();
}

void wm_welcome(const char *name)
{
	snprintf(welcome.name, sizeof welcome.name, "%.31s", name);
	welcome.on = 1;
}

void wm_init(Surface *screen)
{
	wm_screen = screen;
	energy.input = plat_now_ms();
	cursor_use(0);
	wm_ptr_x = screen->w / 2;
	wm_ptr_y = screen->h / 2;
	layout_menus();
	if (startup) return;
	wm_redraw_all();
	cursor_draw();
	plat_present(cur_rect);
}

/* ------------------------------------------------- the Bluebox at login */

/* (desk.log's format, server.c logf_: the uptime, for timing a boot) */
static void bluebox_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void bluebox_log(const char *fmt, ...)
{
	va_list ap;
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	fprintf(stderr, "desk %5ld.%03ld: bluebox: ", (long)ts.tv_sec, ts.tv_nsec / 1000000);
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
	fputc('\n', stderr);
}

static Rect bluebox_rect(void)
{
	int top, bottom;
	startup_art_rows(wm_screen, &top, &bottom);
	return bl_rect(wm_screen->w, wm_screen->h, top, bottom);
}

/* The panel, if it looks different (bl_changed); everything after a step */
static void bluebox_paint(uint32_t now)
{
	int bar_only;
	if (!startup || !bl_changed(&bluebox, now, &bar_only)) return;
	if (!bluebox_drawn) bar_only = 0;
	Rect r = bluebox_rect(), d = bar_only ? rect_inset(bl_bar(r), 1) : r;
	Rect clip = wm_screen->clip;
	gfx_set_clip(wm_screen, screen_rect());
	screen_begin(d);
	if (bar_only) bl_draw_bar(wm_screen, r, &bluebox, now);
	else bl_draw(wm_screen, r, &bluebox, now, bluebox_skip_down);
	screen_end(d);
	wm_screen->clip = clip;
	bluebox_drawn = 1;
}

/* The wait is over: the desktop comes now (skipped: the Bluebox goes on
 * starting, hidden), or once the picture's own time is up (ready). */
static void bluebox_end_wait(int skipped)
{
	if (skipped) {
		bl_skip(&bluebox);
		bluebox_log("skipped at login after %u s; it goes on starting",
		    (unsigned)((plat_now_ms() - bluebox.t_begin) / 1000));
	}
	if (bluebox.state == BL_FAILED) {
		bluebox_log("%s", bluebox.why);
		snprintf(bluebox_note, sizeof bluebox_note, "%s", bluebox.why);
	}
	bluebox_over = 1;
	bluebox_over_had = bluebox.win != 0;
	if (bluebox.state != BL_READY) startup_cut = 1;
	else bluebox_log("ready %u s after login", (unsigned)((plat_now_ms() - bluebox.t_begin) / 1000));
	bluebox_skip_down = 0;
	cursor_erase();
}

/* After a step, or the end of the wait (ready, failed, cancelled) */
static void bluebox_changed(void)
{
	if (bl_active(&bluebox)) {
		bluebox_paint(plat_now_ms());
		return;
	}
	if (bluebox.state == BL_OFF) return;
	bluebox_paint(plat_now_ms());
	bluebox_end_wait(0);
	bluebox.state = BL_OFF;
}

static void bluebox_click(int down)
{
	Rect skip = rect_inset(bl_skip_rect(bluebox_rect()), -2);
	int in = rect_contains(skip, wm_ptr_x, wm_ptr_y);
	if (down) {
		if (!in) return;
		bluebox_skip_down = 1;
		bluebox.drawn_state = -1;
		bluebox_paint(plat_now_ms());
		return;
	}
	if (!bluebox_skip_down) return;
	bluebox_skip_down = 0;
	if (in) bluebox_end_wait(1);
	else {
		bluebox.drawn_state = -1;
		bluebox_paint(plat_now_ms());
	}
}

void wm_bluebox_begin(uint32_t now, uint32_t stall_ms, int waiting_old)
{
	if (!startup) return;	/* (no startup picture: nothing to hold) */
	bl_begin(&bluebox, now, stall_ms, waiting_old);
	bluebox_drawn = 0;
	bluebox_log("waiting for it at login (no progress for %u s ends the wait)", (unsigned)(stall_ms / 1000));
	bluebox_paint(now);
	cursor_draw();
	plat_present(cur_rect);
}

void wm_bluebox_spawned(uint32_t now)
{
	if (bluebox.state != BL_WAIT_OLD) return;
	bl_spawned(&bluebox, now);
	bluebox_changed();
}

int wm_bluebox_waiting(void) { return bl_active(&bluebox); }

int wm_bluebox_ended(int *had_window)
{
	if (!bluebox_over) return 0;
	bluebox_over = 0;
	*had_window = bluebox_over_had;
	return 1;
}

void wm_bluebox_window(Win *w)
{
	if (w && bl_window(&bluebox, w->id, plat_now_ms())) bluebox_changed();
}

void wm_bluebox_launch(Win *w, const struct desk_launch *m)
{
	if (w && bl_message(&bluebox, w->id, m, plat_now_ms())) bluebox_changed();
}

void wm_bluebox_exited(int exited, int code, int sig)
{
	if (bl_exited(&bluebox, exited, code, sig)) bluebox_changed();
}

void wm_bluebox_cancel(void)
{
	if (!bl_active(&bluebox)) return;
	bluebox.state = BL_SKIPPED;
	bluebox_changed();
}

/* Let Finder start while the artwork is on screen. The timeout keeps
 * the desktop usable even if Finder fails to connect. */
void wm_startup(Surface *screen, uint32_t now, int painted)
{
	startup = 1;
	desktop_ready = 0;
	startup_time = now;
	wm_init(screen);
	if (!painted || welcome.on) {
		startup_draw(screen);
		if (welcome.on) {
			startup_welcome(screen, welcome.name, 0);
			welcome.next = now + WELCOME_MS;
		}
		plat_present(screen_rect());
	}
}

static int startup_left(uint32_t now)
{
	if (startup_cut) return 0;
	if (bl_active(&bluebox)) {
		int d = bl_due(&bluebox, now);
		return d <= 0 ? 1 : d;
	}
	uint32_t elapsed = now - startup_time;
	unsigned limit = desktop_ready ? welcome.on ? 2500 : 1500 : 8000;
	return elapsed < limit ? limit - elapsed : 0;
}

static int guest_cursor(Win *f);
static void sync_app_pointer(Win *w, int inside)
{
	if (!w || !(w->flags & DESK_WF_APP) || !(w->flags & DESK_WF_RAW) ||
	    w->phase || w->button_down || private_panel || overview ||
	    w->app_pointer == (inside ? 1 : -1)) return;
	/* A snapshot includes a QuickDraw cursor at the old coordinates.
	 * On handoff send one absolute hover, even for a stationary mouse.
	 * In an integrated window the right end of the bar belongs to Linux.
	 * Park the entire 16x16 sprite under it instead of leaving a piece
	 * visible just inside a palette. Never move a captured drag. */
	int x = wm_ptr_x - w->content.x0, y = wm_ptr_y - w->content.y0;
	if (!inside && w != fullscreen && w->bw - app_bar_end(w) >= 16) {
		x = w->bw - 1;
		y = 0;
	}
	if (x < 0) x = 0;
	if (y < 0) y = 0;
	if (x >= w->bw) x = w->bw - 1;
	if (y >= w->bh) y = w->bh - 1;
	uint32_t now = plat_now_ms();
	struct desk_event ev = { .kind = DESK_EV_MOUSE_MOVE, .x = x, .y = y, .time_ms = now };
	plat_event(w, &ev);
	w->app_pointer = inside ? 1 : -1;
	w->last_motion = w->last_input = now;
	w->next_poll = 0;
}

static void send_simple(Win *w, int kind)
{
	struct desk_event ev;
	memset(&ev, 0, sizeof ev);
	ev.kind = kind;
	if (kind == DESK_EV_DEACTIVATE && w->app_pointer == 1)
		sync_app_pointer(w, 0);
	plat_event(w, &ev);
	if (kind == DESK_EV_ACTIVATE && (w->flags & DESK_WF_APP)) {
		w->app_pointer = 0;
		sync_app_pointer(w, guest_cursor(w));
	}
}

static void release_input(Win *w)
{
	/* keys and buttons this window saw go down must also go up */
	for (int i = 0; i < (int)sizeof w->keys * 8; i++)
		if (w->keys[i / 8] & (1 << (i % 8))) {
			struct desk_event ev;
			memset(&ev, 0, sizeof ev);
			ev.kind = DESK_EV_KEY;
			ev.code = i;
			ev.value = 0;
			plat_event(w, &ev);
		}
	memset(w->keys, 0, sizeof w->keys);
	if (w->button_down) {
		struct desk_event ev;
		memset(&ev, 0, sizeof ev);
		ev.kind = DESK_EV_MOUSE_UP;
		ev.code = content_button;
		if (!(w->flags & (DESK_WF_RAW | DESK_WF_FINDER))) ev.value = DESK_CANCEL;
		ev.x = wm_ptr_x - w->content.x0;
		ev.y = wm_ptr_y - image_top(w);
		plat_event(w, &ev);
		w->button_down = 0;
		if (w->flags & DESK_WF_APP) w->app_pointer = -1;
	}
}

Win *wm_active_mac(void)
{
	if (startup || private_panel || overview) return NULL;
	Win *w = wm_front();
	return w && !w->shaded && (w->flags & DESK_WF_RAW) ? w : NULL;
}

int wm_audio_visible(Win *w)
{
	return !startup && !private_panel && !overview && (w->flags & DESK_WF_RAW) &&
	       !w->phase && !w->shaded && here(w) && (!w->exclusive || w == fullscreen);
}

static int guest_cursor(Win *f)
{
	return fullscreen || (!private_panel && f && (f->flags & DESK_WF_RAW) && !f->shaded &&
		(tracking == TR_NONE || tracking == TR_CONTENT) &&
		!workspace_overlay(wm_ptr_x, wm_ptr_y) && !launch_contains(wm_ptr_x, wm_ptr_y) &&
		((f->flags & DESK_WF_APP) ? app_contains(f, wm_ptr_x, wm_ptr_y)
		                           : rect_contains(f->content, wm_ptr_x, wm_ptr_y)));
}

static void cursor_visibility(int hide)
{
	if (hide != cur_hidden) {
		if (hide) {
			Rect r = cur_rect;
			cursor_erase();
			cur_hidden = 1;
			plat_present(r);
		} else {
			cur_hidden = 0;
			cursor_draw();
			plat_present(cur_rect);
		}
	}
}

static void update_cursor_visibility(void)
{
	Win *front = wm_front();
	int inside = guest_cursor(front);
	if (tracking == TR_NONE) sync_app_pointer(front, inside);
	cursor_visibility(inside);
}

/* The label shows hours and minutes, so look again just after the next
 * minute begins rather than every second: on a quiet desktop this was
 * desk's only wakeup, about 1 a second. The next minute is the wall
 * clock's, so a clock set by Date & Time calls wm_clock_set(). */
unsigned wm_clock_wait_ms(const struct timespec *wall)
{
	unsigned into = (unsigned)(wall->tv_sec % 60) * 1000u + (unsigned)(wall->tv_nsec / 1000000);
	if (into >= 60000) into = 59999;
	return 60000 - into + 20;	/* 20 ms past the minute: the label has changed */
}
void wm_clock_set(void)
{
	clock_text[0] = 0;
	clock_next = 0;
}
static int update_menu_clock(uint32_t now)
{
	struct timespec wall;
	struct tm tm;
	char label[6];
	if (clock_gettime(CLOCK_REALTIME, &wall)) wall.tv_sec = time(NULL), wall.tv_nsec = 0;
	time_t stamp = wall.tv_sec;
	clock_next = now + wm_clock_wait_ms(&wall);
	if (!clock_next) clock_next = 1;	/* 0 means "now" */
	if (!localtime_r(&stamp, &tm)) return 0;
	prefs_clock_label(&tm, label);
	if (!strcmp(label, clock_text)) return 0;
	memcpy(clock_text, label, sizeof label);
	return 1;
}

static void leave_fullscreen(void)
{
	if (!fullscreen) return;
	if (direct_win) direct_end();
	fullscreen->content = saved_content;
	fullscreen = NULL;
	/* Refresh the hidden clock before the first desktop repaint. */
	update_menu_clock(plat_now_ms());
	for (int i = 0; i < wm_nwins; i++)
		wm_wins[i]->next_poll = 0;
}

/* Presentation is independent of ownership. F9 and private panels borrow
 * the screen. The Mac keeps its Space and continues to run offscreen. */
static void present_mac(Win *w)
{
	if (fullscreen || private_panel || overview || !expandable(w)) return;
	saved_content = w->content;
	w->pan_y = 0;
	fullscreen = w;
	if (!(w->flags & DESK_WF_APP))
		w->content = rect_make((wm_screen->w-w->bw)/2, (wm_screen->h-w->bh)/2, w->bw, w->bh);
	hover = -1;
	reveal = 0;
	clamp_pointer(&wm_ptr_x, &wm_ptr_y);
	if (w->flags & DESK_WF_APP) w->app_pointer = 0;
	else send_mouse(w, DESK_EV_MOUSE_MOVE, 0, plat_now_ms());
	w->next_poll = 0;
}

static void resume_space(void)
{
	Win *front = wm_front();
	if (front && front->exclusive) present_mac(front);
}

static void expand_mac(Win *w)
{
	/* With no Finder there is no Space switcher. Keep the existing
	 * full-screen toggle in that case. */
	if (desktop_window() && !w->exclusive && space_count < INT_MAX) {
		w->home_space = space;
		w->exclusive = 1;
		w->space = space = space_count++;
	}
	present_mac(w);
	update_cursor_visibility();
	wm_redraw_all();
}

/* Remove either an empty desktop or an exclusive Space. A live Mac
 * returns to the desktop it came from. If that desktop was removed,
 * substitute another ordinary Space. The guest process stays alive. */
static void remove_space(int j)
{
	if (!space_removable(j)) return;
	Win *owner = space_owner(j);
	int dest;
	if (owner) {
		if (fullscreen == owner) leave_fullscreen();
		dest = owner->home_space;
		owner->space = dest;
		owner->exclusive = 0;
	} else {
		dest = j - 1;
		while (dest >= 0 && space_owner(dest)) dest--;
		if (dest < 0) {
			dest = j + 1;
			while (space_owner(dest)) dest++;
		}
	}
	if (space == j) space = dest;
	if (space > j) space--;
	for (int i = 0; i < wm_nwins; i++) {
		Win *a = wm_wins[i];
		if (a->flags & DESK_WF_DESKTOP) a->space = 0;
		else {
			if (a->space == j) a->space = dest; /* hidden console or preload */
			if (a->space > j) a->space--;
		}
		if (!a->exclusive) continue;
		if (a->home_space == j) a->home_space = dest;
		if (a->home_space > j) a->home_space--;
	}
	space_count--;
	if (ov.destination == j) ov.destination = -1;
	else if (ov.destination > j) ov.destination--;
	ov.target = -1;
	ov_reveal(ov.destination >= 0 ? ov.destination : space);
}

static void toggle_mac(Win *w)
{
	if (!expandable(w) || w->button_down || w != wm_front()) return;
	release_input(w);
	if (fullscreen) {
		leave_fullscreen();
		if (w->exclusive) remove_space(w->space);
		appmenu_update();
		update_cursor_visibility();
		if ((w->flags & DESK_WF_SPACE) && guest_cursor(w))
			send_mouse(w, DESK_EV_MOUSE_MOVE, 0, plat_now_ms());
		wm_redraw_all();
		return;
	}
	w->shaded = 0;
	Rect from = window_area(w);
	if (rect_empty(from)) from = expand_box(w);
	/* Widely separated palettes can already reach all four edges. */
	if (from.x1-from.x0 >= wm_screen->w-12 && from.y1-from.y0 >= wm_screen->h-32)
		from = rect_inset(from, wm_screen->h/8);
	motion_begin(from, screen_rect(), 0, w->id);
	if (!motion.expand_id) expand_mac(w);
}

/* Focus changes affect the title, not the backing pixels. */
static void paint_title(Win *w)
{
	if (overview || (w->flags & (DESK_WF_DESKTOP | DESK_WF_APP))) return;
	Rect r = win_frame(w);
	r.y1 = w->content.y0;
	paint(r);
}

static void app_visible(Region *vis, Win *w);

/* An integrated Mac owns a screen-sized buffer. A palette change or
 * refocus only exposes its windows and, when frontmost, its menu bar.
 * The compositor still clips out windows in front and the Dock. */
static void repaint_content(Win *w)
{
	if (!here(w) || w->phase || fullscreen) return;
	if (!(w->flags & DESK_WF_APP)) {
		paint(win_bounds(w));
		return;
	}
	Region visible;
	app_visible(&visible, w);
	if (visible.overflow) paint(w->content);
	else for (int i = 0; i < visible.n; i++) paint(visible.r[i]);
}

Win *wm_create(int w, int h, int x, int y, const char *title, int flags,
	       uint8_t *buf, int stride, struct Client *cl, int kind)
{
	if (wm_nwins >= MAX_WINDOWS)
		return NULL;
	if ((flags & DESK_WF_SPACE) && (!desktop_window() || space_count == INT_MAX ||
	    (flags & ~(DESK_WF_RGB16 | DESK_WF_RGB32)) != (DESK_WF_SPACE | DESK_WF_RAW | DESK_WF_POLL) ||
	    w > wm_screen->w || h > wm_screen->h)) return NULL;
	if (flags & DESK_WF_DESKTOP) n_panel = 0;
	Win *win = calloc(1, sizeof *win);
	if (!win)
		return NULL;
	win->id = next_id++;
	win->kind = kind;
	win->space = ordinary_space();
	win->cl = cl;
	snprintf(win->title, sizeof win->title, "%s", title ? title : "");
	win->buf = buf;
	win->stride = stride;
	win->bw = w;
	win->bh = h;
	win->flags = flags;
	win->lut_identity = 1;
	for (int i = 0; i < 256; i++)
		win->lut[i] = i;
	memcpy(win->guest_rgb, desk_palette, sizeof win->guest_rgb);
	win->direct_fd = -1;
	if (flags & DESK_WF_SPACE) {
		/* Reserve a fresh Space without painting the guest on Finder or
		 * stealing input while the client is waiting for its buffer.
		 * Centre the return frame below the host menu bar. A screen-sized
		 * guest retains its stride and keeps both menu bars reachable. */
		x = (wm_screen->w - w) / 2;
		y = (wm_screen->h - h + MENUBAR_H + TITLE_H) / 2;
		clamp_origin(win, &x, &y);
		win->content = rect_make(x, y, w, h);
		win->home_space = win->space;
		win->space = space_count++;
		win->exclusive = 1;
		wm_wins[wm_nwins++] = win;
		return win;
	}
	if (flags & DESK_WF_APP) {
		/* Keep the snapshot producer and boot screen out of focus,
		 * hit testing and the switcher. Only preview the app splash. */
		win->phase = WM_STARTING;
		win->content = rect_make(0, 0, w, h);
		if (flags & DESK_WF_PRELOAD) {
			/* Allocate the same framebuffer for restore, but never activate,
			 * preview or animate a maintenance job. */
			win->phase = WM_PRELOADING;
			wm_wins[wm_nwins++] = win;
			return win;
		}
		Win *previous = starting();
		wm_wins[wm_nwins++] = win;
		animation = 0;
		launch_id = 0;
		launch_frames = 0;
		lp_window(&launches, win->id, win->title, flags, plat_now_ms());
		dock_refresh_hover();
		if (previous && previous->nrects) paint(previous->rects[0]);
		paint(dock_area());
		if (launch_dialog()) paint(launch_rect());
		update_cursor_visibility();
		paint(rect_make(0, 0, wm_screen->w, MENUBAR_H));
		return win;
	}
	if (x < 0 || y < 0) {
		int k = (wm_nwins + 0) % 8;
		x = 24 + 26 * k;
		y = MENUBAR_H + TITLE_H + 14 + 22 * k;
		/* Leave the left side free for app documents on wide desktops. */
		if ((flags & (DESK_WF_NOCLOSE | DESK_WF_RAW)) == (DESK_WF_NOCLOSE | DESK_WF_RAW) &&
		    wm_screen->w - w >= 640 && wm_screen->h - h >= 250) {
			x = wm_screen->w - w - 100;
			y = wm_screen->h - h - 4;
		}
		if (x + w + 2 > wm_screen->w) x = wm_screen->w - w - 2;
		int bottom = (flags & DESK_WF_GROW) && desktop_window() && !autohide ? 50 : 2;
		if (y + h + bottom > wm_screen->h) y = wm_screen->h - h - bottom;
		if (x < 1) x = 1;
		if (y < MENUBAR_H + TITLE_H) y = MENUBAR_H + TITLE_H;
	}
	/* Finder opens a folder on the second mouse-down. Its source still
	 * owns the click, even when the new window is already frontmost. */
	int folder = tracking == TR_CONTENT && (track_win->flags & DESK_WF_FINDER) &&
	             (flags & DESK_WF_GROW) && (flags & DESK_WF_FINDER) && track_win->cl == cl;
	int spring = folder && spring_stage == SPRING_DONE;
	if (spring) {
		x = wm_ptr_x - w/2;
		y = wm_ptr_y - h/2;
		if (x < 4) x = 4;
	}
	clamp_origin(win, &x, &y);
	if (flags & DESK_WF_DESKTOP) { x = 0; y = MENUBAR_H; }
	win->content = rect_make(x, y, w, h);
	if (flags & WM_BOOT_MAC) {
		win->phase = WM_HIDDEN;
		wm_wins[wm_nwins++] = win;
		return win;
	}
	Win *old = wm_front();
	int redraw = fullscreen != NULL;
	if (fullscreen) release_input(fullscreen);
	leave_fullscreen();
	space = win->space;
	memmove(wm_wins + 1, wm_wins, wm_nwins * sizeof wm_wins[0]);
	wm_wins[0] = win;
	wm_nwins++;
	if (!spring && !(flags & DESK_WF_DESKTOP)) reveal = 0;
	if (old) {
		if (!finder_capture(old, win)) release_input(old);
		send_simple(old, DESK_EV_DEACTIVATE);
		paint_title(old);
	}
	if (!(flags & (DESK_WF_DESKTOP | DESK_WF_RAW))) {
		win->origin = spring ? rect_make(wm_ptr_x-16, wm_ptr_y-16, 32, 32) : icon_area(win);
		if (folder && (spring || !spring_stage) && wm_effects && !private_panel && !startup && !overview) {
			/* Only a spring-loaded folder borrows an active drag outline. */
			outline_hide();
			motion.from = win->origin;
			motion.to = win_frame(win);
			motion.reveal_id = win->id;
			motion.step = 1;
			motion.next = 0;
			outline_show(rect_union(motion.from, motion.to));
		} else motion_start(win->origin, win_frame(win), win->id);
	}
	if (!overview && motion.reveal_id != win->id) paint(win_bounds(win));
	send_simple(win, DESK_EV_ACTIVATE);
	if (redraw) wm_redraw_all();
	update_cursor_visibility();
	appmenu_update();
	return win;
}

void wm_launch_space(Win *w)
{
	if (!w || !(w->flags & DESK_WF_SPACE) || !w->exclusive) return;
	/* A slow boot can finish during a drag, login or session switch.
	 * Keep that input with its owner. The new Mac remains available
	 * through Overview and Command-Tab. */
	if (tracking != TR_NONE || private_panel || overview || (fullscreen && fullscreen->button_down)) {
		send_simple(w, DESK_EV_DEACTIVATE);
		appmenu_update();
		return;
	}
	motion_finish();
	wm_select(w);
}

void wm_destroy(Win *w)
{
	if (bl_window_gone(&bluebox, w->id, plat_now_ms())) bluebox_changed();
	int was_front = w == wm_front();
	if (overview) ov_forget(w->id);
	int redraw = fullscreen == w || (w->exclusive && was_front && !overview);
	if (direct_win == w) direct_end();
	if (direct_repaint == w) direct_repaint = NULL;
	if (motion.expand_id == w->id) { motion.expand_id = 0; motion_finish(); }
	if (w == fullscreen) leave_fullscreen();
	if (w->exclusive) remove_space(w->space);
	if (context.id == w->id) context.id = 0;
	if (popup.visible && popup.tile == -1 && popup.id == w->id) {
		flash.left = 0;
		dock_dismiss();
	}
	int i;
	for (i = 0; i < wm_nwins && wm_wins[i] != w; i++)
		;
	if (i == wm_nwins)
		return;
	for (int k = 0; k < DESK_MENUS; k++) {
		free(w->app_menu[k]);
		w->app_menu[k] = NULL;
	}
	if (motion.reveal_id == w->id) motion_finish();
	Rect closing = was_front ? window_area(w) : (Rect){0};
	Rect b = win_bounds(w);
	memmove(wm_wins + i, wm_wins + i + 1, (wm_nwins - i - 1) * sizeof wm_wins[0]);
	wm_nwins--;
	if (w->phase == WM_STARTING) {
		paint(dock_area());
		if (lp_window_gone(&launches, w->id, plat_now_ms())) paint(launch_rect());
		/* Clear "Opening ..." from the menu bar when a launch fails. */
		paint(rect_make(0, 0, wm_screen->w, MENUBAR_H));
		if (w->nrects) paint(w->rects[0]);
		Win *next = starting();
		if (next && next->nrects) paint(next->rects[0]);
	}
	if (track_win == w) {
		spring_stage = spring_trash = 0;
		if (tracking == TR_DRAG || tracking == TR_CONTENT)
			outline_hide();
		tracking = TR_NONE;
		track_win = NULL;
	}
	if (!overview) paint(b);
	if (was_front && wm_front()) {
		paint_title(wm_front());
		send_simple(wm_front(), DESK_EV_ACTIVATE);
	}
	if (!rect_empty(w->origin)) motion_start(closing, w->origin, 0);
	int direct = w->flags & (DESK_WF_RGB16 | DESK_WF_RGB32);
	free(w);
	update_cursor_visibility();
	appmenu_update();
	if (redraw) wm_redraw_all();
	if (direct && !overview) direct_plane_release();
}

void wm_select(Win *w)
{
	Win *old = wm_front();
	if (w->phase == WM_HIDDEN) {
		w->phase = WM_VISIBLE;
		w->space = ordinary_space();
	}
	if (w->phase || w == old)
		return;
	int i;
	for (i = 0; i < wm_nwins && wm_wins[i] != w; i++)
		;
	if (i == wm_nwins)
		return;
	if (fullscreen) release_input(fullscreen);
	int was_full = fullscreen != NULL;
	leave_fullscreen();
	if (w->minimized && w->space == space)
		motion_start(icon_area(w), window_area(w), w->id);
	w->minimized = 0;
	int changed_space = !here(w) || (was_full && (w->flags & DESK_WF_DESKTOP));
	if (changed_space || !(w->flags & DESK_WF_DESKTOP)) reveal = 0;
	if (changed_space)
		space = (w->flags & DESK_WF_DESKTOP) ? ordinary_space() : w->space;
	memmove(wm_wins + 1, wm_wins, i * sizeof wm_wins[0]);
	wm_wins[0] = w;
	/* Forget a background window's long deadline when it gains focus. */
	if (w->flags & DESK_WF_POLL) w->next_poll = 0;
	if (old) {
		if (!finder_capture(old, w)) release_input(old);
		send_simple(old, DESK_EV_DEACTIVATE);
		paint_title(old);
	}
	resume_space();
	/* appmenu_update redraws the regrouped overview once. */
	if (!overview) {
		if (changed_space || was_full) wm_redraw_all();
		else repaint_content(w);
	}
	send_simple(w, DESK_EV_ACTIVATE);
	update_cursor_visibility();
	appmenu_update();
}

/* The console stays alive for the Toolbox agent. Only Mac OS itself
 * should shut down its writable volume. */
static void close_window(Win *w)
{
	if (!(w->flags & WM_BOOT_MAC)) {
		send_simple(w, DESK_EV_CLOSE);
		return;
	}
	release_input(w);
	send_simple(w, DESK_EV_DEACTIVATE);
	if (w == fullscreen) leave_fullscreen();
	if (w->exclusive) remove_space(w->space);
	w->phase = WM_HIDDEN;
	Win *next = wm_front();
	if (next) send_simple(next, DESK_EV_ACTIVATE);
	update_cursor_visibility();
	appmenu_update();
	wm_redraw_all();
}

/* MenuSelect prepends a menu to the guest window list. A palette move
 * changes one entry in the middle. Skip the common prefix and suffix so
 * neither operation repaints the entire document between the palettes.
 * The changed spans include overlaps (the guest supplies their pixels).
 * Normal polling still tracks drawing inside every stationary surface. */
static void paint_shape_change(const Rect *prev, int before, const Win *w)
{
	int first = 0, after = w->nrects;
	while (first < before && first < after &&
	       !memcmp(prev + first, w->rects + first, sizeof *prev))
		first++;
	while (first < before && first < after &&
	       !memcmp(prev + before - 1, w->rects + after - 1, sizeof *prev)) {
		before--;
		after--;
	}
	Rect old = {0}, current = {0};
	for (int i = first; i < before; i++) old = rect_union(old, prev[i]);
	for (int i = first; i < after; i++) current = rect_union(current, w->rects[i]);
	paint_pair(old, current);
}

/* A queued event can predate the previous display scan. Preserve the
 * guest's turn, and never postpone an already due or partial scan. */
static void advance_poll(Win *w, uint32_t due)
{
	if (!w->next_poll) return;
	if (w->poll_earliest && (int32_t)(due - w->poll_earliest) < 0)
		due = w->poll_earliest;
	if ((int32_t)(due - w->next_poll) < 0) w->next_poll = due;
}

/* A Mac that reaches an idle point again has usually just finished: show
 * its result at once instead of at the end of a quiet interval. */
void wm_mac_busy(Win *w, int busy, uint32_t now)
{
	if (!busy && w->mac_busy) w->busy_ended = now ? now : 1;
	w->mac_busy = busy;
	if (!busy && w->quiet_front) advance_poll(w, now);
}

void wm_shape(Win *w, const struct desk_shape *shape)
{
	int was_holding = w->holding;
	/* A poll that overlapped the start of a window call may have copied
	 * the Mac's desktop inside the old shape: repaint all of it */
	int raced = w->poll_raced;
	w->poll_raced = 0;
	w->shape_serial = shape->serial;
	/* The pixels that go with this shape may be copied now: at once */
	if (was_holding && !wm_app_hold(w, plat_now_ms())) advance_poll(w, plat_now_ms());
	if (!(w->flags & DESK_WF_APP) || shape->count > DESK_RECTS || w->phase == WM_CLOSING || w->phase == WM_PRELOADING) return;
	int preview = shape->h.type == DESK_PREVIEW;
	if (preview && (w->phase != WM_STARTING || shape->count > 1 || shape->closing)) return;
	if (overview) ov_forget(w->id);
	int dock_hidden = autohide == DOCK_OVERLAP && dock_auto_hidden();
	Rect old = window_area(w), current = {0};
	Rect prev[DESK_RECTS];
	int before = w->phase == WM_VISIBLE && !shape->closing ? w->nrects : 0;
	if (before) memcpy(prev, w->rects, before * sizeof *prev);
	w->nrects = 0;
	if (shape->closing) {
		int was_front = w == wm_front();
		if (motion.expand_id == w->id) { motion.expand_id = 0; motion_finish(); }
		if (fullscreen == w) leave_fullscreen();
		if (w->exclusive) {
			remove_space(w->space);
			if (was_front) wm_redraw_all();
		}
		if (was_front) {
			motion_start(old, w->origin, 0);
			release_input(w);
			for (int k = 0; k < wm_nwins; k++)
				if (wm_wins[k] != w && !wm_wins[k]->phase && here(wm_wins[k])) {
					wm_select(wm_wins[k]);
					break;
				}
		}
		int i = 0;
		while (i < wm_nwins && wm_wins[i] != w) i++;
		if (i < wm_nwins) {
			memmove(wm_wins + i, wm_wins + i + 1, (wm_nwins - i - 1) * sizeof w);
			wm_wins[wm_nwins - 1] = w;
		}
		w->phase = WM_CLOSING;
		appmenu_update();
	} else {
		Rect desk = w->content;
		desk.y0 = MENUBAR_H;
		for (int i = 0; i < shape->count; i++) {
			const struct desk_rect *d = &shape->rects[i];
			Rect r = rect_isect(desk, (Rect){d->left, d->top, d->right, d->bottom});
			if (rect_empty(r)) continue;
			w->rects[w->nrects++] = r;
			current = rect_union(current, r);
		}
		if (w->phase && !preview) {
			w->phase = WM_VISIBLE;
			if (here(w)) reveal = 0;
			paint(dock_area());
			if (lp_window_shown(&launches, w->id)) paint(launch_rect());
			Win *next = starting();
			if (next && next->nrects) paint(next->rects[0]);
			if (!here(w))
				return;
			if (w == wm_front()) {
				send_simple(w, DESK_EV_ACTIVATE);
				appmenu_update();
			} else wm_select(w);
		} else if (autohide == DOCK_OVERLAP && !preview && here(w)) {
			dock_after_move(dock_hidden);
		} else if (autohide == DOCK_WINDOWS && !preview && here(w) &&
		           rect_empty(old) != rect_empty(current)) {
			/* The last Mac document can close while the guest stays
			 * running. Its next window can appear without a focus change. */
			reveal = 0;
			dock_refresh_hover();
			paint(dock_area());
		}
	}
	if (fullscreen == w) {
		/* A menu can appear after the input-triggered poll. Keep shapes
		 * current for restoring the desktop and let the next poll pick up
		 * its pixels once, without restarting the physical input timer. */
		if (before != w->nrects || (before && memcmp(prev, w->rects, before * sizeof *prev)))
			advance_poll(w, plat_now_ms());
		return;
	}
	if (!overview && !here(w) && !preview) return;
	if (!preview && !w->phase && here(w) && w == wm_front() && !rect_empty(current) &&
	    rect_empty(w->origin)) {
		w->origin = icon_area(w);
		motion_start(w->origin, current, w->id);
	}
	if (overview) wm_redraw_all();
	else if (before && !raced) paint_shape_change(prev, before, w);
	else paint_pair(old, current);
	update_cursor_visibility();
}

void wm_damage(Win *w, Rect r)
{
	r = rect_isect(r, rect_make(0, 0, w->bw, w->bh));
	if (startup && (w->flags & DESK_WF_DESKTOP) && !rect_empty(r)) desktop_ready = 1;
	if (rect_empty(r) || w->id == motion.reveal_id) return;
	if (w == fullscreen) { full_paint(rect_offset(r,w->content.x0,w->content.y0)); return; }
	if (overview) ov_damage(w,r);
	else if (here(w)) paint(rect_isect(w->content, rect_offset(r, w->content.x0, image_top(w))));
}

void wm_set_title(Win *w, const char *title)
{
	snprintf(w->title, sizeof w->title, "%s", title);
	paint_title(w);
	appmenu_update();
}

void wm_set_palette(Win *w, int first, int count, const uint8_t *rgb)
{
	if ((w->flags & (DESK_WF_RGB16 | DESK_WF_RGB32)) || first < 0 || first > 255)
		return;
	if (count > 256 - first)
		count = 256 - first;
	int changed = 0;
	/* A Mac drawing directly shows its exact colours (the hardware CLUT
	 * holds them): any change, even one the desktop palette would not
	 * see, takes the screen back so the next offer loads the new ones. */
	if (memcmp(w->guest_rgb[first], rgb, 3 * count)) {
		memcpy(w->guest_rgb[first], rgb, 3 * count);
		if (w->direct) direct_end();
	}
	for (int i = 0; i < count; i++) {
		uint8_t v = palette_nearest(rgb[3 * i], rgb[3 * i + 1], rgb[3 * i + 2]);
		if (v != w->lut[first + i]) {
			w->lut[first + i] = v;
			changed = 1;
		}
	}
	if (!changed) return;
	w->lut_identity = 1;
	for (int i = 0; i < 256; i++)
		if (w->lut[i] != i)
			w->lut_identity = 0;
	if (fullscreen == w) full_paint(w->content);
	else if (overview) ov_damage(w,rect_make(0,0,w->bw,w->bh));
	else if (w->flags & DESK_WF_APP) repaint_content(w);
	else if (here(w) && !w->phase && !w->shaded) paint(w->content);
}

static void clamp_origin(Win *w, int *x, int *y)
{
	int width = w->bw + 2;
	if (w->flags & DESK_WF_GROW) {
		int right = wm_screen->w - width;
		int bottom = wm_screen->h - w->bh - (desktop_window() && !autohide ? 50 : 2);
		if (*x > right) *x = right;
		if (*y > bottom) *y = bottom;
	}
	*x &= ~3;	/* contents start on a long-word boundary (fast polling and copying) */
	if (*y < MENUBAR_H + TITLE_H) *y = MENUBAR_H + TITLE_H;
	if (*y > wm_screen->h - 8) *y = wm_screen->h - 8;
	if (*x + width < 40) *x = 40 - width;
	if (*x > wm_screen->w - 40) *x = wm_screen->w - 40;
}

void wm_move(Win *w, int x, int y)
{
	if (w->exclusive) return;
	if (fullscreen == w) { leave_fullscreen(); wm_redraw_all(); }
	if (w->flags & (DESK_WF_APP | DESK_WF_DESKTOP)) return;
	clamp_origin(w, &x, &y);
	int dock_hidden = autohide == DOCK_OVERLAP && dock_auto_hidden();
	Rect old = win_bounds(w);
	w->content = rect_make(x, y, w->bw, w->bh);
	dock_after_move(dock_hidden);
	paint_pair(old, win_bounds(w));
	update_cursor_visibility();
}

/* --------------------------------------------------------------- input */

static void hide_panels(void)
{
	if (!submenu) return;
	submenu = 0;
	paint(rect_inset(panels.box, -1));
}

static void menu_close(void)
{
	hide_panels();
	if (open_menu < 0)
		return;
	Menu *m = &menus[open_menu];
	Rect b = m->box;
	b.x1++;
	b.y1++;
	Rect t = m->trect;
	open_menu = -1;
	paint(b);
	paint(t);
	if (app_stale) {	/* the front window changed its menus while one was open */
		app_stale = 0;
		if (app_menus_fill(wm_front())) {
			layout_menus();
			paint(rect_make(0, 0, wm_screen->w, MENUBAR_H));
		}
	}
}

/* The order of the Application menu and of Command-Tab: the Macs (raw
 * windows: the Bluebox, macbox-run's Macs, app Macs, titled with the
 * instance's or the application's name) first, then the desktop's other
 * windows; each group in the order the windows were opened. Unlike the
 * front-to-back order this does not change when a window comes forward,
 * so Command-Tab steps through all of them. Returns the number of windows,
 * and in *nmacs how many of them are Macs. */
int wm_switch_order(Win **out, int max, int *nmacs)
{
	int n = 0;
	for (int pass = 0; pass < 2; pass++) {
		int last = 0;
		for (;;) {	/* the next window by id in this group (ids only grow) */
			Win *best = NULL;
			for (int i = 0; i < wm_nwins; i++) {
				Win *w = wm_wins[i];
				int mac = (w->flags & DESK_WF_RAW) != 0;
				if (!w->phase && mac == (pass == 0) && w->id > last && (!best || w->id < best->id))
					best = w;
			}
			if (!best || n >= max)
				break;
			out[n++] = best;
			last = best->id;
		}
		if (pass == 0 && nmacs)
			*nmacs = n;
	}
	return n;
}

/* The Application menu (System 7 lists the running applications there;
 * here each Mac by its name, then the desktop's own windows), with a check
 * mark at the front one */
static void windows_menu_fill(void)
{
	Menu *m = &menus[WINMENU];
	Win *order[MAX_WINDOWS];
	int nmacs = 0, n = wm_switch_order(order, MAX_WINDOWS, &nmacs);
	int bw = 0;
	m->n = 0;
	winmenu_front = -1;
	for (int i = 0; i < n && m->n < MAX_ITEMS; i++) {
		Win *w = order[i];
		if (i == nmacs && nmacs > 0 && m->n < MAX_ITEMS - 1) {	/* Macs above, the rest below */
			snprintf(winmenu_label[m->n], DESK_TITLE_LEN, "-");
			winmenu_id[m->n] = 0;
			m->items[m->n] = (MenuItem){ winmenu_label[m->n], 0, 0 };
			m->n++;
		}
		snprintf(winmenu_label[m->n], DESK_TITLE_LEN, "%s", w->title[0] ? w->title : "(untitled)");
		winmenu_id[m->n] = w->id;
		if (w == wm_front())
			winmenu_front = m->n;
		m->items[m->n] = (MenuItem){ winmenu_label[m->n], CMD_WINDOW + m->n, 1 };
		int iw = gfx_text_width(winmenu_label[m->n], 1);
		if (iw > bw) bw = iw;
		m->n++;
	}
	if (!m->n) {
		snprintf(winmenu_label[0], DESK_TITLE_LEN, "No Windows");
		m->items[0] = (MenuItem){ winmenu_label[0], 0, 0 };
		bw = gfx_text_width(winmenu_label[0], 1);
		m->n = 1;
	}
	place_menu(m, wm_screen->w, MENUBAR_H - 1, bw + 32, wm_screen->h - 1);
}

/* The front window changed (or its title): the Application menu's title
 * shows its name */
static void appmenu_update(void)
{
	Win *f = wm_front();
	/* A paged menu can outlive the click that opened it. Retire it
	 * before swapping in the next application's commands. */
	if (open_menu >= 0 && menu_front_id != (f ? f->id : 0)) {
		flash.left = 0;
		tracking = TR_NONE;
		menu_close();
		update_cursor_visibility();
	}
	if ((overview || desktop_window()) && wm_screen && !ov.finishing) {
		dock_refresh_hover();
		paint(overview ? screen_rect() : dock_area());
	}
	int next = f && (f->flags & DESK_WF_FINDER);
	int next_raw = f ? f->flags & (DESK_WF_RAW | DESK_WF_APP) : 0;
	int changed = next != finder || next_raw != raw;
	raw = next_raw;
	const char *t = next ? "Finder" : f ? (f->title[0] ? f->title : "(untitled)") : "";
	if (finder != next) {
		finder = next;
		for (int i = 0; i < WINMENU - 1; i++) {
			Menu tmp = menus[i + 1];
			menus[i + 1] = alternate[i];
			alternate[i] = tmp;
		}
	}
	if (app_menus_fill(f)) changed = 1;
	if (changed) {
		if (!finder) native_file_fill();
		layout_menus();
	} else if (!strcmp(t, appmenu_name))
		return;
	snprintf(appmenu_name, sizeof appmenu_name, "%s", t);
	menus[WINMENU].trect = appmenu_trect();
	if (!overview) paint(rect_make(0, 0, wm_screen->w, MENUBAR_H));
}

/* Command-Tab: bring the next window of the Application menu's order to
 * the front (Command-Shift-Tab: the previous one). As the user's own
 * choice, the Mac that comes forward is handed the clipboard, as with a
 * click or the menu. */
void wm_switch(int dir)
{
	Win *order[MAX_WINDOWS];
	int n = wm_switch_order(order, MAX_WINDOWS, NULL);
	if (n < 2)
		return;
	int k = 0;
	while (k < n && order[k] != wm_front())
		k++;
	if (k == n)
		k = 0;
	wm_select(order[(k + (dir < 0 ? n - 1 : 1)) % n]);
}

void wm_set_menu(Win *w, const struct desk_menu *m)
{
	if (!w || m->index >= DESK_MENUS || (w->flags & (DESK_WF_RAW | DESK_WF_FINDER))) return;
	struct desk_menu **slot = &w->app_menu[m->index];
	if (!m->n || !m->title[0]) {
		free(*slot);
		*slot = NULL;
	} else {
		if (!*slot && !(*slot = malloc(sizeof **slot))) return;
		struct desk_menu *c = *slot;
		*c = *m;
		c->n = m->n < DESK_MENU_ITEMS ? m->n : DESK_MENU_ITEMS;
		c->title[DESK_MENU_TITLE - 1] = 0;
		for (int i = 0; i < c->n; i++) {
			struct desk_menu_item *it = &c->items[i];
			it->label[DESK_MENU_LABEL - 1] = 0;
			if (!it->label[0] || !strcmp(it->label, "-")) {
				strcpy(it->label, "-");
				it->flags = it->key = 0;
			}
			if (it->cmd >= DESK_MENU_APP) it->flags &= ~DESK_MI_ENABLED;
			if (it->key >= 'a' && it->key <= 'z') it->key -= 32;
			if (!((it->key >= 'A' && it->key <= 'Z') || (it->key >= '0' && it->key <= '9')) ||
			    strchr(DESK_MENU_RESERVED, it->key) || (it->key == 'N' && (w->flags & DESK_WF_BROWSER)))
				it->key = 0;	/* (Command-N is New Window there) */
		}
	}
	if (w != wm_front()) return;
	app_gen++;
	if (open_menu >= 0) {	/* leave an open menu alone; menu_close() applies it */
		app_stale = 1;
		return;
	}
	if (app_menus_fill(w)) {
		layout_menus();
		paint(rect_make(0, 0, wm_screen->w, MENUBAR_H));
	}
}

static void apple_menu(void);
static void menu_open(int i)
{
	if (open_menu == i)
		return;
	menu_close();
	if (i < WINMENU && menus[i].title && !*menus[i].title)
		return;	/* an application menu that menu_close() just removed */
	if (i == WINMENU)
		windows_menu_fill();
	if (i == 0) {
		/* Rebuild and measure it again: the Recent rows come and go. */
		apple_menu();
		layout_menus();
	}
	open_menu = i;
	menu_front_id = wm_front() ? wm_front()->id : 0;
	Menu *m = &menus[i];
	m->hit = -1;
	m->first = 0;
	Win *front = wm_front();
	if (i == 1 || (i == 2 && !finder && !raw)) {
		for (int k = 0; k < m->n; k++) {
			MenuItem *item = &m->items[k];
			if (item->cmd == CMD_CLOSE || item->cmd == CMD_QUIT)
				item->enabled = front && closable(front);
			else if (i == 2 && item->cmd != CMD_SHOWCLIP)
				item->enabled = edit_enabled(front, item->cmd);
		}
	}
	paint(m->trect);
	Rect b = m->box;
	b.x1++;
	b.y1++;
	paint(b);
}

/* Control Panels read like a System Folder: sorted by name, case ignored. */
static int panel_order(const void *a, const void *b)
{
	return strcasecmp(((const MenuItem *)a)->label, ((const MenuItem *)b)->label);
}

static void build_panels(void)
{
	static char native[PANEL_COUNT][24];
	panels.n = 0;
	for (int k = 0; k < PANEL_COUNT; k++) {
		snprintf(native[k], sizeof native[k], "%s...", panels_names[k]);
		panels.items[panels.n++] = (MenuItem){native[k], CMD_PREFS + k, 1};
	}
	panels.items[panels.n++] = (MenuItem){"Network", CMD_TCPIP, 1};
	panels.items[panels.n++] = (MenuItem){"Displays", CMD_DISPLAY, 1};
	panels.items[panels.n++] = (MenuItem){"MacBox...", CMD_BOX, 1};
	if (desktop_window()) panels.items[panels.n++] = (MenuItem){"Desktop Patterns...", F_PATTERNS, 1};
	panels.items[panels.n++] = (MenuItem){"Sound...", CMD_AUDIO, 1};
	panels.items[panels.n++] = (MenuItem){"Users...", CMD_USERS, 1};
	if (desktop_window()) panels.items[panels.n++] = (MenuItem){"Accessibility...", F_ACCESS, 1};
	panels.items[panels.n++] = (MenuItem){"Snapshots...", CMD_SNAPSHOTS, 1};
	panels.items[panels.n++] = (MenuItem){"Remote Access...", CMD_REMOTE, 1};
	panels.items[panels.n++] = (MenuItem){"Startup Disk...", CMD_STARTUP_DISK, 1};
	panels.items[panels.n++] = (MenuItem){"Mission Control...", CMD_MISSION, 1};
	panels.items[panels.n++] = (MenuItem){"Dock...", CMD_DOCK, 1};
	qsort(panels.items, panels.n, sizeof panels.items[0], panel_order);
}

int wm_panel_row(const char *name)
{
	build_panels();
	size_t n = strlen(name);
	for (int k = 0; k < panels.n; k++)
		if (!strncasecmp(panels.items[k].label, name, n) &&
		    (!panels.items[k].label[n] || !strcmp(panels.items[k].label + n, "...")))
			return k;
	return -1;
}

static void build_recent(int apps)
{
	panels.n = 0;
	for (int i = 0; i < recent.n[apps] && i < MAX_ITEMS; i++)
		panels.items[panels.n++] = (MenuItem){recent.name[apps][i], CMD_RECENT + apps*32 + i, 1};
}

/* The Apple menu, rebuilt as it opens: Recent submenus follow Apple
 * Menu Options. */
static void apple_menu(void)
{
	static const MenuItem head[] = {
		{"About This Computer...", CMD_ABOUT, 1}, {"-", 0, 0}, {"Control Panels", CMD_CONTROLS, 1}};
	static const MenuItem tail[] = {
		{"-", 0, 0}, {"Terminal", CMD_TERMINAL, 1}, {"Expedition", CMD_BROWSER, 1}, {"Clock", CMD_CLOCK, 1},
		{"Read Me", CMD_README, 1},
		{"Bluebox", CMD_MACOS, 1}, {"System Profiler...", CMD_PROFILER, 1}};
	Menu *m = &menus[0];
	int n = 0;
	/* "About Expedition..." first, as a Mac has the front application's */
	for (int i = 0; !finder && !raw && app_owner && i < app_nabout; i++) {
		int k = (app_about[i] - CMD_APP) / DESK_MENU_ITEMS, j = (app_about[i] - CMD_APP) % DESK_MENU_ITEMS;
		m->items[n++] = (MenuItem){app_label[k][j], app_about[i], app_enabled[k][j]};
	}
	for (unsigned i = 0; i < sizeof head / sizeof head[0]; i++) m->items[n++] = head[i];
	if (!desk_prefs.h.type || desk_prefs.v[P_SUBMENUS]) {
		if (prefs_recent_limit(1))
			m->items[n++] = (MenuItem){"Recent Applications", CMD_RECENT_APPS, recent.n[1] > 0};
		if (prefs_recent_limit(0))
			m->items[n++] = (MenuItem){"Recent Documents", CMD_RECENT_DOCS, recent.n[0] > 0};
	}
	/* Registered applications follow the built-in ones, before Read Me. */
	static char apps[16][32];
	int napps = plat_apps(apps, 16);
	for (unsigned i = 0; i < sizeof tail / sizeof tail[0]; i++) {
		if (tail[i].cmd == CMD_README)
			for (int k = 0; k < napps; k++) m->items[n++] = (MenuItem){apps[k], CMD_NATIVE + k, 1};
		m->items[n++] = tail[i];
	}
	m->n = n;
}

static void show_panels(Rect parent, int cmd)
{
	int width = cmd == CMD_CONTROLS ? 180 : 220;
	sub_cmd = cmd;
	if (cmd == CMD_CONTROLS) build_panels();
	else build_recent(cmd == CMD_RECENT_APPS);
	place_menu(&panels, parent.x1, parent.y0 - 1, width, wm_screen->h - 1);
	submenu = 1;
	paint(rect_inset(panels.box, -1));
}

/* Hits always refer to the full list, including during a selection flash.
 * Arrow hits are distinct from both commands and the empty margin (-1). */
static int menu_hit(Menu *m)
{
	if (!rect_contains(rect_inset(m->box, 1), wm_ptr_x, wm_ptr_y)) return -1;
	int slot = (wm_ptr_y - m->box.y0 - 1) / ITEM_H;
	if (m->rows < m->n) {
		if (!slot) return PAGE_UP;
		if (slot == m->rows + 1) return PAGE_DOWN;
		slot--;
	}
	int k = m->first + slot;
	return m->items[k].enabled && strcmp(m->items[k].label, "-") ? k : -1;
}

static void set_menu_hit(Menu *m, int k, uint32_t now)
{
	if (m->hit == k) return;
	int old = m->hit;
	m->hit = k;
	page.turned = 0;
	page.due = now + PAGE_MS;
	paint_pair(old == -1 ? (Rect){0} : item_rect(m, old), k == -1 ? (Rect){0} : item_rect(m, k));
}

static void menu_track(uint32_t now)
{
	if (wm_ptr_y < MENUBAR_H) {
		for (int i = app_bar_end(wm_front()) ? WINMENU : 0; i < NMENUS; i++)
			if (wm_ptr_x >= menus[i].trect.x0 && wm_ptr_x < menus[i].trect.x1) {
				menu_open(i);
				break;
			}
	}
	if (open_menu < 0)
		return;
	Menu *m = &menus[open_menu];
	if (submenu) {
		set_menu_hit(&panels, menu_hit(&panels), now);
		if (rect_contains(panels.box, wm_ptr_x, wm_ptr_y)) return;
	}
	int k = menu_hit(m);
	if (k != m->hit) {
		hide_panels();
		set_menu_hit(m, k, now);
		if (k >= 0 && is_sub(m->items[k].cmd)) show_panels(item_rect(m, k), m->items[k].cmd);
	}
}

static Menu *tracked_menu(void)
{
	if (tracking == TR_DOCK && popup.visible) return &popup.menu;
	if (tracking != TR_MENU || open_menu < 0) return NULL;
	if (submenu && rect_contains(panels.box, wm_ptr_x, wm_ptr_y)) return &panels;
	return &menus[open_menu];
}

static void turn_page(Menu *m, int direction, uint32_t now)
{
	if (!can_page(m, direction)) return;
	if (direction == PAGE_UP)
		m->first = (m->first - 1) / m->rows * m->rows;
	else {
		m->first += m->rows;
		if (m->first + m->rows > m->n) m->first = m->n - m->rows;
	}
	if (m != &panels) hide_panels();
	m->hit = menu_hit(m);
	page.turned = 1;
	page.due = now + PAGE_MS;
	paint(m->box);
}

static Rect drag_rect_at(int x, int y)	/* x, y: pointer */
{
	Win *w = track_win;
	if (growing) {
		Rect r = win_frame(w);
		int width = w->bw + x - drag_dx, height = w->bh + y - drag_dy;
		if (width < 180) width = 180;
		if (height < 96) height = 96;
		if (width > wm_screen->w) width = wm_screen->w;
		if (height > wm_screen->h) height = wm_screen->h;
		int right = wm_screen->w - 2, bottom = wm_screen->h - (desktop_window() && !autohide ? 50 : 2);
		r.x1 = w->content.x0 + width + 1;
		r.y1 = w->content.y0 + height + 1;
		if (r.x1 > right && right - w->content.x0 > 180) r.x1 = right;
		if (r.y1 > bottom && bottom - w->content.y0 > 96) r.y1 = bottom;
		return r;
	}
	int cx = x - drag_dx, cy = y - drag_dy;
	clamp_origin(w, &cx, &cy);
	return (Rect){ cx - 1, cy - TITLE_H, cx + w->bw + 1, cy + (w->shaded ? 0 : w->bh) + 1 };
}

/*
 * The drag outline: dotted black and white, so it shows on any colour. The
 * pixels under it are saved and put back (an XOR outline is invisible on
 * some palette entries). paint() takes it off and puts it back when it
 * repaints anything under it.
 */
static uint8_t *ol_save;
static int ol_cap;

/* What the outline layer shows when no zoom is running: one dotted
 * rectangle (ol_n == 0), or a Finder drag image: dotted icon and name
 * outlines, a solid frame inside the target window and a badge. */
enum { OK_DOT, OK_SOLID, OK_COPY, OK_ALIAS, OK_ZOOM };
#define OL_MAX (DESK_DRAG_RECTS + 3)
#define OL_STRIPS (4 * OL_MAX + 4 + 4 * TRAIL)
static Rect ol_set[OL_MAX];
static uint8_t ol_set_kind[OL_MAX];
static int ol_n;

static int frame_strips(Rect r, Rect *st, uint8_t *sk, int kind)
{
	/* System 7.5 DragGrayRgn: the structure outline only, no title bar line. */
	Rect sr = screen_rect();
	Rect all[4] = {
		{ r.x0, r.y0, r.x1, r.y0 + 1 },
		{ r.x0, r.y1 - 1, r.x1, r.y1 },
		{ r.x0, r.y0 + 1, r.x0 + 1, r.y1 - 1 },
		{ r.x1 - 1, r.y0 + 1, r.x1, r.y1 - 1 },
	};
	int n = 0;
	for (int i = 0; i < 4; i++) {
		Rect x = rect_isect(all[i], sr);
		if (!rect_empty(x)) {
			sk[n] = kind;
			st[n++] = x;
		}
	}
	return n;
}

static Rect motion_frame(int step)
{
	Rect a = motion.from, b = motion.to;
	int t = step;
	return (Rect){a.x0 + (b.x0-a.x0)*t/ZOOM_STEPS, a.y0 + (b.y0-a.y0)*t/ZOOM_STEPS,
	              a.x1 + (b.x1-a.x1)*t/ZOOM_STEPS, a.y1 + (b.y1-a.y1)*t/ZOOM_STEPS};
}

static int collect_strips(Rect *st, uint8_t *sk)
{
	int n = 0;
	if (motion.step) {
		for (int i = 0; i < TRAIL && motion.step > i; i++)
			if (motion.step - i <= ZOOM_STEPS)
				n += frame_strips(motion_frame(motion.step - i), st + n, sk + n, OK_ZOOM);
		return n;
	}
	if (!ol_n) return frame_strips(ol_rect, st, sk, OK_DOT);
	for (int i = 0; i < ol_n; i++) {
		int kind = ol_set_kind[i];
		if (kind == OK_DOT) n += frame_strips(ol_set[i], st + n, sk + n, kind);
		else if (kind == OK_SOLID) {
			n += frame_strips(ol_set[i], st + n, sk + n, kind);
			n += frame_strips(rect_inset(ol_set[i], 1), st + n, sk + n, kind);
		} else {
			Rect x = rect_isect(ol_set[i], screen_rect());
			if (!rect_empty(x)) {
				sk[n] = kind;
				st[n++] = x;
			}
		}
	}
	return n;
}

/* 11x11 badges beside the pointer: copy (+) and alias (bent arrow). */
static Rect ol_badge;
static uint8_t badge_color(int kind, int x, int y)
{
	x -= ol_badge.x0;
	y -= ol_badge.y0;
	if (!x || !y || x == 10 || y == 10) return C_BLACK;
	if (kind == OK_COPY)
		return ((x == 5 && y >= 2 && y <= 8) || (y == 5 && x >= 2 && x <= 8)) ? C_BLACK : C_WHITE;
	if ((x == 3 && y >= 5 && y <= 8) || (y == 5 && x >= 3 && x <= 7) ||
	    (x == 7 && y >= 3 && y <= 6) || (y == 4 && (x == 6 || x == 8)) || (y == 3 && x == 7))
		return C_BLACK;
	return C_WHITE;
}

/* Solid contrasting edges for ZoomRects, including over true-color guests. */
static uint8_t edge_color(uint8_t index, int x, int y, int kind)
{
	if (kind == OK_DOT) return ((x+y) & 1) ? C_WHITE : C_BLACK;
	if (kind == OK_SOLID) return gfx_screen_bits > 1 && gfx_platinum ? C_HILITE : C_BLACK;
	if (kind != OK_ZOOM) return badge_color(kind, x, y);
	if (index == WM_DIRECT) {
		uint32_t rgb = wm_direct_rgb((size_t)y * wm_screen->w + x);
		if (rgb) return (rgb & 0x8000) ? C_BLACK : C_WHITE;
	}
	return desk_palette[index][1] >= 128 ? C_BLACK : C_WHITE;
}

static void outline_io(int restore)
{
	screen_begin(ol_rect);
	Rect st[OL_STRIPS];
	uint8_t sk[OL_STRIPS];
	int n = collect_strips(st, sk), k = 0;
	/* Edges can overlap. Undo the strips in reverse drawing order. */
	if (restore)
		for (int i = 0; i < n; i++)
			k += (st[i].x1 - st[i].x0) * (st[i].y1 - st[i].y0);
	Surface *s = wm_screen;
	/* A zoom's ink depends only on the pixel under it (unless a Mac in
	 * direct colour is on the screen): one table for the call, and no
	 * address arithmetic or call for each pixel. */
	uint8_t ink[256];
	int inked = 0;
	for (int j = 0; j < n; j++) {
		int i = restore ? n-1-j : j;
		int w = st[i].x1 - st[i].x0;
		int size = w * (st[i].y1 - st[i].y0);
		if (restore) k -= size;
		uint8_t *save = ol_save + k;
		int table = !restore && sk[i] == OK_ZOOM && !wm_rgb && !wm_rgb16;
		if (table && !inked) {
			for (int c = 0; c < 256; c++) ink[c] = edge_color(c, 0, 0, OK_ZOOM);
			inked = 1;
		}
		for (int y = st[i].y0; y < st[i].y1; y++, save += w) {
			uint8_t *p = s->pix + y * s->stride + st[i].x0;
			if (restore) {
				if (w >= 16) memcpy(p, save, w);
				else for (int x = 0; x < w; x++) p[x] = save[x];
			} else if (table) {
				for (int x = 0; x < w; x++) {
					save[x] = p[x];
					p[x] = ink[p[x]];
				}
			} else {
				for (int x = 0; x < w; x++) {
					save[x] = p[x];
					p[x] = edge_color(p[x], st[i].x0 + x, y, sk[i]);
				}
			}
		}
		if (!restore) k += size;
	}
	ol_drawn = !restore;
	/* The interior never changed. Nested repaints restore the same
	 * outline before the outer paint presents its own damage. */
	if (--screen_nest == 0) {
		finish_cursor();
		for (int i = 0; i < n; i++) plat_present(st[i]);
	}
}

/* Draw the current outline state (again, after a repaint under it). */
static void outline_redraw(void)
{
	Rect st[OL_STRIPS];
	uint8_t sk[OL_STRIPS];
	int n = collect_strips(st, sk), need = 0;
	for (int i = 0; i < n; i++) need += (st[i].x1 - st[i].x0) * (st[i].y1 - st[i].y0);
	if (need > ol_cap) {
		free(ol_save);
		ol_save = malloc(need);
		ol_cap = ol_save ? need : 0;
		if (!ol_save)
			return;
	}
	outline_io(0);
}

static void outline_show(Rect r)
{
	ol_n = 0;
	ol_rect = r;
	outline_redraw();
}

/* The selection a Finder press would drag, in screen coordinates at the
 * time of the press. Older clients send nothing: a 32-pixel square. */
static struct { int id, count; Rect r[DESK_DRAG_RECTS]; } drag_img;
static int key_mods;

void wm_drag_image(Win *w, const struct desk_drag_image *m)
{
	int n = m->count < 0 ? 0 : m->count > DESK_DRAG_RECTS ? DESK_DRAG_RECTS : m->count;
	drag_img.id = w->id;
	drag_img.count = 0;
	for (int i = 0; i < n; i++) {
		Rect r = { m->r[i][0], m->r[i][1], m->r[i][2], m->r[i][3] };
		/* A drag image never exceeds the window it came from. */
		r = rect_isect(r, rect_make(0, 0, w->bw, w->bh));
		if (rect_empty(r)) continue;
		drag_img.r[drag_img.count++] = rect_offset(r, w->content.x0, image_top(w));
	}
}

static Win *window_at(int x, int y);
/* Whether a Finder drag released here has somewhere to go: a window of
 * the same Finder (the desktop included) or the Dock. */
static int finder_drop_target(Win *src)
{
	if (show_dock() && dock_hit(wm_ptr_x, wm_ptr_y) >= 0) return 1;
	Win *t = window_at(wm_ptr_x, wm_ptr_y);
	return t && t->cl == src->cl && (t->flags & DESK_WF_FINDER) &&
	       rect_contains(t->content, wm_ptr_x, wm_ptr_y);
}

static void finder_drag_outline(void)
{
	Win *src = track_win;
	int dx = wm_ptr_x - drag_dx, dy = wm_ptr_y - drag_dy;
	if (!src || drag_img.id != src->id) {
		outline_show(rect_make(wm_ptr_x - 16, wm_ptr_y - 16, 32, 32));
		return;
	}
	if (!drag_img.count) return;	/* nothing to carry: a marquee or an empty press */
	Rect all = {0};
	ol_n = 0;
	for (int i = 0; i < drag_img.count; i++) {
		ol_set_kind[ol_n] = OK_DOT;
		ol_set[ol_n] = rect_offset(drag_img.r[i], dx, dy);
		all = rect_union(all, ol_set[ol_n++]);
	}
	/* Mac OS 8: a frame inside the folder window that would receive the drop. */
	Win *t = window_at(wm_ptr_x, wm_ptr_y);
	if (t && t != src && t->cl == src->cl && (t->flags & DESK_WF_FINDER) &&
	    !(t->flags & DESK_WF_DESKTOP) && !t->shaded && rect_contains(t->content, wm_ptr_x, wm_ptr_y)) {
		ol_set_kind[ol_n] = OK_SOLID;
		ol_set[ol_n] = rect_make(t->content.x0, t->content.y0, t->content.x1 - t->content.x0 - 16,
		                         t->content.y1 - t->content.y0);
		all = rect_union(all, ol_set[ol_n++]);
	}
	/* Option copies, Command-Option makes an alias. */
	if (key_mods & DESK_MOD_ALT) {
		ol_badge = rect_make(wm_ptr_x + 9, wm_ptr_y + 13, 11, 11);
		ol_set_kind[ol_n] = key_mods & DESK_MOD_META ? OK_ALIAS : OK_COPY;
		ol_set[ol_n] = ol_badge;
		all = rect_union(all, ol_set[ol_n++]);
	}
	ol_rect = rect_isect(all, screen_rect());
	if (rect_empty(ol_rect)) {
		ol_n = 0;
		return;
	}
	outline_redraw();
}

static int ol_drawn_any(Rect r)
{
	return ol_drawn && !rect_empty(rect_isect(r, ol_rect));
}

static void outline_hide(void)
{
	if (!ol_drawn)
		return;
	outline_io(1);
}

/* Only the outlines are animated. Never keep a client pointer across ticks. */
static void motion_finish(void)
{
	if (!motion.step) return;
	outline_hide();
	int id = motion.reveal_id;
	int expand = motion.expand_id;
	motion.step = motion.reveal_id = motion.expand_id = 0;
	if (expand) {
		Win *mac = wm_find(expand);
		if (mac && mac == wm_front() && !overview && !private_panel && expandable(mac))
			expand_mac(mac);
		return;
	}
	Win *w = id ? wm_find(id) : NULL;
	if (w) paint(win_bounds(w));
	if (tracking == TR_CONTENT && spring_stage)
		finder_drag_outline();
}

/* Draw the part D of a private panel (in its own coordinates) in memory,
 * then copy it to the screen: on direct video a panel that clears itself
 * and draws again would flicker. DRAW keeps to the clip, which is D. */
static void panel_part(void (*draw)(Surface *), Rect bounds, Rect d)
{
	int w = bounds.x1 - bounds.x0, h = bounds.y1 - bounds.y0;
	d = rect_isect(d, rect_make(0, 0, w, h));
	if (rect_empty(d)) return;
	int dw = d.x1 - d.x0;
	Rect to = rect_offset(d, bounds.x0, bounds.y0);
	Surface panel;
	uint8_t *buf = calloc(dw, d.y1 - d.y0);
	if (buf) {
		surface_init(&panel, buf - d.y0 * dw - d.x0, w, h, dw);
		panel.clip = d;
		draw(&panel);
	}
	screen_begin(to);
	clear_direct(to);
	if (buf) {
		for (int y = to.y0; y < to.y1; y++)
			memcpy(wm_screen->pix + y * wm_screen->stride + to.x0, buf + (y - to.y0) * dw, dw);
	} else {
		surface_init(&panel, wm_screen->pix + bounds.y0*wm_screen->stride + bounds.x0, w, h, wm_screen->stride);
		panel.clip = d;
		draw(&panel);
	}
	screen_end(to);
	free(buf);
}

/* Repaint only the N parts of the open private panel that changed. */
void wm_private_update(void (*draw)(Surface *), Rect bounds, const Rect *parts, int n)
{
	if (!private_panel) return;
	for (int i = 0; i < n; i++) panel_part(draw, bounds, parts[i]);
}

/* Server-owned modal panels suspend client painting and input. Only the
 * Force Quit panel keeps the frozen desktop visible around it. */
void wm_private_panel(void (*draw)(Surface *), Rect bounds)
{
	/* A login panel taking over from Force Quit must cover the desktop. */
	int cover = (!private_panel || force_active) && draw != force_draw;
	if (draw != force_draw) force_active = 0;
	if (!draw) {
		private_panel = 0;
		resume_space();
		wm_redraw_all();
		update_cursor_visibility();
		return;
	}
	int first = !private_panel;
	if (first) {
		motion_finish();
		if (wm_front()) release_input(wm_front());
		leave_fullscreen();
		private_panel = 1;
		update_cursor_visibility();
	}
	if (!cover) {
		panel_part(draw, bounds, rect_make(0, 0, bounds.x1 - bounds.x0, bounds.y1 - bounds.y0));
		return;
	}
	Rect dirty = screen_rect();
	screen_begin(dirty);
	clear_direct(dirty);
	/* (a full-screen panel, power_screen.h: no pattern flashing under it) */
	if (bounds.x0 > 0 || bounds.y0 > 0 || bounds.x1 < wm_screen->w || bounds.y1 < wm_screen->h)
		gfx_pattern(wm_screen, screen_rect(), desk_pat, C_DESK_FG, C_DESK_BG);
	Surface panel;
	surface_init(&panel, wm_screen->pix + bounds.y0*wm_screen->stride + bounds.x0,
	             bounds.x1-bounds.x0, bounds.y1-bounds.y0, wm_screen->stride);
	draw(&panel);
	screen_end(dirty);
}

static void motion_start(Rect from, Rect to, int reveal_id)
{
	motion_begin(from, to, reveal_id, 0);
}

/* The quick outline of a Mac taking the screen without effects keeps its
 * own timing (three frames a step). */
static int zoom_paced(void)
{
	return wm_zoom_pacing && !(motion.expand_id && !wm_effects);
}

/* When to draw the next step: when it is due, or later if the last step
 * was dear, but never after the zoom should have ended. */
static uint32_t zoom_wake(uint32_t now)
{
	uint32_t wake = motion.next;
	if (!zoom_paced()) return wake;
	uint32_t pace = now + ZOOM_SHARE * (zoom_cost_us / 1000);
	uint32_t end = motion.next + (ZOOM_STEPS + TRAIL - 1 - motion.step) * FRAME_MS;
	if ((int32_t)(pace - wake) > 0) wake = pace;
	if ((int32_t)(wake - end) > 0) wake = end;
	return wake;
}

static void motion_begin(Rect from, Rect to, int reveal_id, int expand_id)
{
	if (fullscreen) return;
	if (private_panel || (!wm_effects && !(expand_id && wm_space_outline)) ||
	    startup || overview || tracking != TR_NONE ||
	    rect_empty(from) || rect_empty(to)) return;
	motion_finish();
	motion.from = from;
	motion.to = to;
	motion.reveal_id = reveal_id;
	motion.expand_id = expand_id;
	motion.step = 1;
	motion.next = 0;
	/* Too slow for a second step: one picture, the middle of the zoom. */
	int one = zoom_paced() && ZOOM_SHARE * (zoom_cost_us / 1000) >= ZOOM_ALL_MS;
	if (one) motion.step = (ZOOM_STEPS + TRAIL) / 2;
	uint32_t t0 = plat_now_us();
	outline_show(rect_union(from, to));
	/* A step takes the outlines off and draws them again. The picture has
	 * a step's three rectangles, so it keeps the cost up to date (a
	 * display that got faster zooms in full again); the first frame of a
	 * full zoom has one, enough to start from. */
	if (one || !zoom_cost_us) zoom_cost_us = 2 * (plat_now_us() - t0);
}

static Win *window_at(int x, int y);
static void trash_highlight(int active)
{
	if (spring_trash == active) return;
	spring_trash = active;
	Dock d;
	dock_layout(&d);
	paint(rect_make(tile_center(&d, d.n-1)-d.pitch/2, d.box.y0, d.pitch, 47));
}

static void poll_after_input(Win *w, uint32_t now, int delay)
{
	w->last_input = now;
	advance_poll(w, now + delay);
}

static void send_mouse(Win *w, int kind, int button, uint32_t now)
{
	/* A button event carries its own position. Don't follow a release
	 * with a synthetic move before the Mac has processed the button. */
	if (w->flags & DESK_WF_APP)
		w->app_pointer = kind == DESK_EV_MOUSE_UP && !guest_cursor(w) ? -1 : 1;
	struct desk_event ev;
	memset(&ev, 0, sizeof ev);
	ev.kind = kind;
	int x = wm_ptr_x - w->content.x0, y = wm_ptr_y - image_top(w);
	if (w->flags & DESK_WF_RAW) {	/* a Mac wants its pointer inside its screen */
		if (x < 0) x = 0;
		if (y < 0) y = 0;
		if (x >= w->bw) x = w->bw - 1;
		if (y >= w->bh) y = w->bh - 1;
	}
	ev.x = x;
	ev.y = y;
	ev.code = button;
	/* Never expose another client's ids or coordinates to Finder. */
	if ((kind == DESK_EV_MOUSE_UP || (kind == DESK_EV_MOUSE_MOVE && !finder_scroll)) && (w->flags & DESK_WF_FINDER)) {
		Win *target = window_at(wm_ptr_x, wm_ptr_y);
		int hit = dock_hit(wm_ptr_x, wm_ptr_y);
		Dock d;
		if (show_dock() && wm_ptr_y >= wm_screen->h - 47 &&
		    (dock_layout(&d), rect_contains(d.box, wm_ptr_x, wm_ptr_y))) {
			if (abs(wm_ptr_x - drag_dx) + abs(wm_ptr_y - drag_dy) >= 6) {
				ev.value = hit == d.n - 1 ? DESK_DROP_TRASH : DESK_DROP_DOCK;
				/* Name the Finder's own pin under the pointer, so documents
				 * dropped on it open with that application. */
				if (ev.value == DESK_DROP_DOCK && hit >= 0 && hit < d.n && d.items[hit].pin >= 0)
					ev.ch = d.items[hit].pin + 1;
			}
		} else if (target && target->cl == w->cl && rect_contains(target->content, wm_ptr_x, wm_ptr_y)) {
			ev.value = target->id;
			ev.x = wm_ptr_x - target->content.x0;
			ev.y = wm_ptr_y - target->content.y0;
		}
		if (kind == DESK_EV_MOUSE_MOVE && !finder_scroll)
			trash_highlight(ev.value == DESK_DROP_TRASH && button != DESK_DRAG_LEAVE &&
			                button != DESK_DRAG_BLINK && button != DESK_DRAG_OPEN);
		/* A window clamped above the Dock can put its bottom border
		 * under the stationary pointer. Keep the actual Finder window ID
		 * and mark the chrome as outside. Only the sprung view accepts it. */
		if (kind == DESK_EV_MOUSE_UP && !ev.value && spring_stage == SPRING_DONE &&
		    target && target->cl == w->cl && wm_ptr_y == target->content.y1 &&
		    wm_ptr_x >= target->content.x0 && wm_ptr_x < target->content.x1) {
			ev.value = target->id;
			ev.y = -1;
		}
	}
	ev.time_ms = now;
	if (kind == DESK_EV_MOUSE_MOVE) w->last_motion = now;
	poll_after_input(w, now, kind == DESK_EV_MOUSE_MOVE ? 10 : 17);
	plat_event(w, &ev);
}

/* Changing the hover never reflows the Dock. At narrow pitches or
 * on a bouncing launch tile even the icon keeps its size. */
static Rect hover_damage(void)
{
	if (hover < 0) return (Rect){0};
	Dock d;
	dock_layout(&d);
	if (hover >= d.n || d.pitch <= 34 || hover == d.launch) return d.tip;
	Rect tile = rect_make(tile_center(&d, hover) - d.pitch/2, d.box.y0, d.pitch, 47);
	return rect_union(tile, d.tip);
}

static void pointer_moved(uint32_t now)
{
	if (fullscreen) {
		send_mouse(fullscreen, DESK_EV_MOUSE_MOVE, 0, now);
		return;
	}
	if (overview) { ov_pointer(); cursor_update(); return; }
	switch (tracking) {
	case TR_DOCK: dock_track(now); break;
	case TR_MENU:
		menu_track(now);
		break;
	case TR_DRAG: {
		Rect r = drag_rect_at(wm_ptr_x, wm_ptr_y);
		if (r.x0 != drag_outline.x0 || r.y0 != drag_outline.y0 ||
		    r.x1 != drag_outline.x1 || r.y1 != drag_outline.y1) {
			outline_hide();
			drag_outline = r;
			outline_show(drag_outline);
			drag_moved = 1;
		}
		break;
	}
	case TR_EXPAND:
	case TR_CLOSE: {
		Rect box = tracking == TR_EXPAND ? expand_box(track_win) : close_box(track_win);
		int in = rect_contains(rect_inset(box, -2), wm_ptr_x, wm_ptr_y);
		if (in != close_pressed) {
			close_pressed = in;
			paint(box);
		}
		break;
	}
	case TR_CONTENT:
		if (finder_scroll) {
			/* A selection rectangle that moves cancels the hold menu. */
			if (context.id && abs(wm_ptr_x - drag_dx) + abs(wm_ptr_y - drag_dy) >= 6) context.id = 0;
			send_mouse(track_win, DESK_EV_MOUSE_MOVE, 0, now);
		} else if (track_win->flags & DESK_WF_FINDER) {
			if (motion.step && !spring_stage) break;
			/* The last pixel of a drag can reveal the drop targets even
			 * when the pointer is inside the spring-open tolerance. */
			int changed = dock_edge(wm_ptr_y);
			if (!changed && spring_stage && spring_stage < SPRING_DONE &&
			    abs(wm_ptr_x-spring_x) + abs(wm_ptr_y-spring_y) <= 4) break;
			motion_finish();
			outline_hide();
			if (changed) paint(dock_area());
			if (spring_stage > 1)
				send_mouse(track_win, DESK_EV_MOUSE_MOVE, DESK_DRAG_LEAVE, now);
			spring_stage = 0;
			if (abs(wm_ptr_x - drag_dx) + abs(wm_ptr_y - drag_dy) >= 6) {
				context.id = 0;
				spring_x = wm_ptr_x;
				spring_y = wm_ptr_y;
				spring_stage = 1;
				spring_due = now + 90;
				finder_drag_outline();
			}
		} else
			send_mouse(track_win, DESK_EV_MOUSE_MOVE, 0, now);
		break;
	default: {
		Win *f = wm_front();
		int changed = dock_edge(wm_ptr_y);
		int hit = dock_hit(wm_ptr_x, wm_ptr_y);
		if (changed) {
			hover = hit;
			paint(dock_area());
		} else if (hit != hover) {
			Rect old = hover_damage();
			hover = hit;
			paint_pair(old, hover_damage());
		}
		int guest = guest_cursor(f);
		if (guest)
			send_mouse(f, DESK_EV_MOUSE_MOVE, 0, now);
		else if (f && f->app_pointer == 1)
			sync_app_pointer(f, 0);
		cursor_visibility(guest);
		cursor_update();
		return;
	}
	}
	update_cursor_visibility();
	cursor_update();
}

static void clamp_pointer(int *px, int *py)
{
	int x = *px, y = *py;
	if (x < 0) x = 0;
	if (y < 0) y = 0;
	if (x >= wm_screen->w) x = wm_screen->w - 1;
	if (y >= wm_screen->h) y = wm_screen->h - 1;
	if (fullscreen) {
		Rect r = fullscreen->content;
		if (x < r.x0) x = r.x0;
		if (y < r.y0) y = r.y0;
		if (x >= r.x1) x = r.x1-1;
		if (y >= r.y1) y = r.y1-1;
	}
	*px = x;
	*py = y;
}

void wm_mouse_abs(int x, int y, uint32_t now)
{
	event_now = now;
	shown_track();
	energy_wake();
	if (magnified) return;
	clamp_pointer(&x, &y);
	if (x == wm_ptr_x && y == wm_ptr_y)
		return;
	wm_ptr_x = x;
	wm_ptr_y = y;
	if (bluebox_shown()) {
		cursor_update();
		return;
	}
	if (private_panel) {
		cursor_update();
		if (force_active) force_event(DESK_EV_MOUSE_MOVE, 0, 0, 0);
		return;
	}
	pointer_moved(now);
}

void wm_motion_flush(WmMotion *m)
{
	if (!m->pending) return;
	m->pending = 0;
	wm_mouse_abs(m->x, m->y, m->time);
}

void wm_motion_report(WmMotion *m, int dx, int dy, uint32_t now)
{
	/* Clamp each report, even when skipping intermediate redraws. A
	 * reversal at the screen edge must immediately move away from it. */
	m->x = (m->pending ? m->x : wm_ptr_x) + dx;
	m->y = (m->pending ? m->y : wm_ptr_y) + dy;
	clamp_pointer(&m->x, &m->y);
	m->time = now;
	m->pending = 1;
	/* Never lose a drag sample, menu gesture or auto-hide transition. */
	if (tracking != TR_NONE || overview || (fullscreen && fullscreen->button_down) ||
	    (autohide && (m->y == wm_screen->h-1 || (reveal && m->y < wm_screen->h-67))))
		wm_motion_flush(m);
}

static Win *window_at(int x, int y)
{
	if (launch_contains(x, y) || workspace_overlay(x, y))
		return NULL;
	Win *desktop = NULL;
	for (int i = 0; i < wm_nwins; i++)
		if (wm_wins[i]->phase || !here(wm_wins[i]))
			continue;
		else if (wm_wins[i]->flags & DESK_WF_DESKTOP)
			desktop = wm_wins[i];
		else if ((wm_wins[i]->flags & DESK_WF_APP) ? app_contains(wm_wins[i], x, y) : rect_contains(win_frame(wm_wins[i]), x, y))
			return wm_wins[i];
	return desktop;
}

static void pan_mac(Win *w, int down, uint32_t now)
{
	int offset = down ? pan_range(w) : 0;
	if (w->pan_y == offset) return;
	w->pan_y = offset;
	if (guest_cursor(w)) send_mouse(w, DESK_EV_MOUSE_MOVE, 0, now);
	paint(win_bounds(w));
}

void wm_scroll(int lines, uint32_t now)
{
	shown_track();
	if (energy_wake()) return;
	if (force_active) { force_event(DESK_EV_SCROLL, 0, lines, 0); return; }
	if (!lines || startup || private_panel || overview || tracking != TR_NONE || open_menu >= 0)
		return;
	Win *w = wm_front();
	int x = wm_ptr_x, y = wm_ptr_y;
	if (!w || w->shaded || w->id == motion.reveal_id ||
	    !rect_contains(w->content, x, y) || window_at(x, y) != w) return;
	/* The Dock's margins and tooltip cover content too, even where
	 * there is no clickable tile. */
	if (y >= wm_screen->h - 80 && show_dock()) {
		Dock d;
		dock_layout(&d);
		if (rect_contains(d.box, x, y) || rect_contains(d.tip, x, y)) return;
	}
	if (w->flags & DESK_WF_RAW) {
		if (pan_range(w)) pan_mac(w, lines > 0, now);
		return;
	}
	struct desk_event ev = {.kind = DESK_EV_SCROLL, .value = lines,
		.x = x - w->content.x0, .y = y - w->content.y0, .time_ms = now};
	plat_event(w, &ev);
}

static void start_drag(Win *w, int resize)
{
	tracking = TR_DRAG;
	track_win = w;
	growing = resize;
	drag_dx = wm_ptr_x - (resize ? 0 : w->content.x0);
	drag_dy = wm_ptr_y - (resize ? 0 : w->content.y0);
	drag_moved = 0;
	drag_outline = win_frame(w);
	outline_show(drag_outline);
}

static void choose_space(int next, int move)
{
	if (next < 0 || next >= space_count) return;
	Win *old = wm_front();
	if (old) {
		release_input(old);
		if (move && !old->exclusive && !space_owner(next) && !(old->flags & DESK_WF_DESKTOP))
			old->space = next;
	}
	leave_fullscreen();
	space = next;
	/* Selecting the shared desktop on an empty Space must not bury
	 * the window that was active on the destination Space. */
	for (int j = 0; j < wm_nwins; j++) {
		Win *candidate = wm_wins[j];
		if (!candidate->phase && here(candidate) && !(candidate->flags & DESK_WF_DESKTOP)) {
			memmove(wm_wins + 1, wm_wins, j * sizeof wm_wins[0]);
			wm_wins[0] = candidate;
			break;
		}
	}
	Win *front = wm_front();
	if (old != front && old) send_simple(old, DESK_EV_DEACTIVATE);
	if (overview) ov_forget(0);
	overview = reveal = 0;
	resume_space();
	if (old != front && front) send_simple(front, DESK_EV_ACTIVATE);
	appmenu_update();
	update_cursor_visibility();
	wm_redraw_all();
}

static void ov_open(void)
{
	if (wm_front()) release_input(wm_front());
	leave_fullscreen();
	memset(&ov,0,sizeof ov);
	ov.destination = ov.target = hover = -1;
	ov_reveal(space);
	overview = 1;
	/* Keep one configuration throughout the transition and drag. */
	ov.style = wm_mission.style;
	if (ov.style == MISSION_AUTO)
		ov.style = wm_space_outline ? MISSION_BOXES : wm_effects ? MISSION_IMAGES : MISSION_INSTANT;
	ov.frame_ms = wm_mission.frame_ms;
	ov.budget = (size_t)wm_mission.cache_kib * 1024;
	ov.direction = ov.style != MISSION_INSTANT;
	ov.step = ov.direction ? OV_UNIT : OV_STEPS;
	/* Window images move at up to 60 frames a second when the machine
	 * keeps up; the clock sets their position, the setting the length. */
	ov.cadence = ov.style == MISSION_IMAGES && ov.frame_ms > OV_CADENCE ? OV_CADENCE : ov.frame_ms;
	update_cursor_visibility();
	wm_redraw_all();
}

/* Keep the groups in place until the selected preview reaches its
 * window. The client may have closed while the transition was running. */
static void ov_finish(void)
{
	Win *w = wm_find(ov.select);
	ov.direction = 0;
	if (ov.destination >= 0) {
		choose_space(ov.destination,0);
		return;
	}
	if (w && workspace_window(w) && w->space == space) {
		w->shaded = 0;
		ov.finishing = 1;
		wm_select(w);
		ov.finishing = 0;
	}
	ov_forget(0);
	overview = 0;
	resume_space();
	update_cursor_visibility();
	wm_redraw_all();
}

static void ov_close(Win *w)
{
	ov.select = w ? w->id : 0;
	ov.pressed = ov.dragging = ov.focus = 0;
	ov.target = -1;
	if (ov.style != MISSION_INSTANT && ov.step > OV_UNIT) {
		ov.direction = -1;
		ov.next = 0;
	} else ov_finish();
}

static void ov_tick(uint32_t now)
{
	if (!overview || !ov.direction || (ov.next && (int32_t)(now-ov.next) < 0)) return;
	int previous = ov.step;
	if (!ov.next) {
		/* A new run (or a reversal) starts one frame in. */
		ov.from = ov.step;
		ov.t0 = now - ov.cadence;
		ov.late = 0;
	} else if ((int)(now - ov.next) > ov.cadence) {
		/* Late twice running: draw fewer frames, then only outlines. */
		if (++ov.late >= 2) {
			ov.late = 0;
			if (ov.cadence < ov.frame_ms) ov.cadence = ov.frame_ms;
			else if (ov.style == MISSION_IMAGES) {
				ov.style = MISSION_BOXES;
				ov.from = ov.step;
				ov.t0 = now;
				ov.next = now + ov.cadence;
				paint(screen_rect());
				return;
			}
		}
	} else ov.late = 0;
	ov.next = now + ov.cadence;
	/* Outlines are cheap to draw and finish three times sooner. */
	int span = ov.frame_ms * (OV_STEPS / OV_UNIT) / (ov.style == MISSION_BOXES ? 3 : 1);
	int moved = (int)(now - ov.t0) * OV_STEPS / (span > 0 ? span : 1);
	ov.step = ov.from + ov.direction * (moved > OV_STEPS ? OV_STEPS : moved);
	if (ov.step == previous) return;
	if (ov.step <= 0) {
		ov_finish();
		return;
	}
	/* On departure remove the labels, highlights and any drag outline.
	 * An expanding Space replaces the whole field on its first frame. */
	if (previous == OV_STEPS) {
		paint(screen_rect());
		return;
	}
	if (!rect_empty(space_box(ov.destination))) {
		if (ov.style == MISSION_BOXES) {
			ov_paint_edges(ov_expansion(previous));
			ov_paint_edges(ov_expansion(ov.step));
		} else paint(ov_expansion(ov.step));
		return;
	}
	Preview list[MAX_WINDOWS];
	int n = ov_layout(list);
	Rect damage = {0};
	if (ov.step >= OV_STEPS) {
		ov.step = OV_STEPS;
		ov.direction = 0;
		ov.focus = ov_hit(list,n,wm_ptr_x,wm_ptr_y);
		ov.target = ov_space_at(wm_ptr_x,wm_ptr_y);
		if (ov.target >= 0) paint(rect_inset(space_box(ov.target),-3));
		if (!n) damage = rect_make(wm_screen->w/2-76,(wm_screen->h+ov_top())/2-11,152,22);
	}
	/* Restore the old edges and draw the new ones from the same layout.
	 * With many windows a single pass avoids hundreds of tiny presents. */
	if (ov.style == MISSION_BOXES && ov.step < OV_STEPS && n <= OV_EDGE_LIMIT) {
		for (int i = 0; i < n; i++) ov.boxes[i] = ov_frame(list+i);
		ov.nboxes = n;
		for (int i = 0; i < n; i++) {
			ov_paint_edges(ov_frame_at(list+i,previous));
			ov_paint_edges(ov.boxes[i]);
		}
		ov.nboxes = 0;
		return;
	}
	/* Cover both positions, including shadows and the final group labels.
	 * The rest of the background and Space strip stay in place. */
	for (int i = 0; i < n; i++) {
		Rect a = ov_frame_at(list+i,previous), b = ov_frame(list+i);
		damage = rect_union(damage,rect_inset(rect_union(a,b),-3));
		if (ov.step == OV_STEPS && list[i].count)
			damage = rect_union(damage,rect_inset(list[i].group,-1));
	}
	paint(damage);
}

static void ov_button(int down)
{
	if (ov.direction < 0) return;
	int x = wm_ptr_x, y = wm_ptr_y;
	if (down) {
		if (ov.direction) {
			ov.direction = 0;
			ov.step = OV_STEPS;
			wm_redraw_all();
		}
		int target = ov_space_at(x,y);
		int action = ov_action_at(x,y);
		if (action != OV_NONE) {
			if (action == OV_ADD && space_count < INT_MAX) {
				space_count++;
				ov_reveal(space_count-1);
			} else if (action == OV_REMOVE) {
				Win *old = wm_front();
				remove_space(target);
				if (old != wm_front()) {
					if (old) send_simple(old, DESK_EV_DEACTIVATE);
					if (wm_front()) send_simple(wm_front(), DESK_EV_ACTIVATE);
				}
				appmenu_update();
			} else if (action == OV_PREV || action == OV_NEXT)
				ov_page_by(action == OV_PREV ? -1 : 1);
			ov.target = ov_space_at(x,y);
			wm_redraw_all();
			return;
		}
		if (target >= 0) {
			if (target != space) ov.destination = target;
			ov_close(NULL);
			return;
		}
		Preview list[MAX_WINDOWS];
		int n = ov_layout(list);
		ov.pressed = ov_hit(list,n,x,y);
		ov.x = x;
		ov.y = y;
		ov_focus(list,n,ov.pressed);
		if (!ov.pressed) ov_close(NULL);
	} else if (ov.pressed) {
		Win *w = wm_find(ov.pressed);
		ov.pressed = 0;
		if (!ov.dragging) { ov_close(w); return; }
		int target = ov_space_at(x,y);
		if (w && workspace_window(w) && !w->exclusive && target >= 0 &&
		    !space_owner(target) && target != space) {
			Win *old = wm_front();
			w->space = target;
			if (old == w) {
				release_input(w);
				send_simple(w,DESK_EV_DEACTIVATE);
				if (wm_front()) send_simple(wm_front(),DESK_EV_ACTIVATE);
				appmenu_update();
			}
		}
		ov.dragging = ov.focus = 0;
		ov.ghost = (Rect){0};
		wm_redraw_all();
	}
}

static void ov_key(int code, int mods)
{
	if (ov.direction >= 0 && (code == 104 || code == 109)) {
		if (ov_page_by(code == 104 ? -1 : 1))
			paint((Rect){0,0,wm_screen->w,ov_top()});
		return;
	}
	if (ov.direction < 0 || ov.pressed) return;
	if ((code == 28 || code == 96) && ov.focus) { /* Return or keypad Enter */
		ov_close(wm_find(ov.focus));
		return;
	}
	if (code != 15 && code != 105 && code != 106 && code != 103 && code != 108) return;
	Preview list[MAX_WINDOWS];
	int n = ov_layout(list);
	if (!n) return;
	int reverse = code == 105 || code == 103 || (code == 15 && (mods & DESK_MOD_SHIFT));
	int i = 0;
	while (i < n && list[i].win->id != ov.focus) i++;
	int next = i == n ? (reverse ? n-1 : 0) : (i+n+(reverse ? -1 : 1))%n;
	ov_focus(list,n,list[next].win->id);
}

static int workspace_click(int hit)
{
	if (hit < 0)
		return 0;
	Dock d;
	dock_layout(&d);
	Tile a = d.items[hit];
	reveal = 0;
	if (hit == d.launch) return 1;
	if (hit == SLOT_FINDER) {
		Win *folder = NULL;
		for (int i = 0; i < wm_nwins; i++) {
			Win *w = wm_wins[i];
			if ((w->flags & DESK_WF_FINDER) && (w->flags & DESK_WF_ZOOM) &&
			    w->space == space && !w->phase) {
				if (!folder || !w->minimized) folder = w;
				if (!w->minimized) break;
			}
		}
		if (folder) {
			folder->shaded = 0;
			wm_select(folder);
		} else {
			struct desk_event e = {.kind = DESK_EV_MENU, .code = F_HD};
			plat_event(a.win, &e);
		}
	} else if (hit == SLOT_OVERVIEW) {
		ov_open();
		return 1;
	} else if (hit == d.n - 1) {
		struct desk_event e = {.kind = DESK_EV_DOCK, .code = DESK_DOCK_TRASH};
		plat_event(desktop_window(), &e);
	} else if (a.win) {
		a.win->shaded = 0;
		wm_select(a.win);
	} else if (hit == SLOT_TERMINAL)
		plat_command(CMD_TERMINAL);
	else if (hit == SLOT_BROWSER)
		plat_command(CMD_BROWSER);
	else if (a.pin >= 0) {
		struct desk_event e = {.kind = DESK_EV_DOCK, .code = a.pin};
		plat_event(desktop_window(), &e);
	}
	hover = -1;
	update_cursor_visibility();
	wm_redraw_all();
	return 1;
}

static void minimize_window(Win *w)
{
	release_input(w);
	if (fullscreen == w) leave_fullscreen();
	if (w->exclusive) remove_space(w->space);
	send_simple(w, DESK_EV_DEACTIVATE);
	Rect from = window_area(w);
	w->minimized = 1;
	w->shaded = 0;
	/* The old order drew the first outline, then painted the Dock under
	 * it (outline off and on), then the whole screen with the Dock again
	 * (off and on once more): five outline passes and two Dock paints
	 * before the first frame. Now the screen is painted once and the zoom
	 * starts on the finished picture. */
	if (!wm_zoom_pacing) motion_start(from, icon_area(w), 0);
	Win *next = wm_front();
	if (next) send_simple(next, DESK_EV_ACTIVATE);
	paint_hold = wm_zoom_pacing;
	update_cursor_visibility();
	appmenu_update();
	paint_hold = 0;
	wm_redraw_all();
	if (wm_zoom_pacing) motion_start(from, icon_area(w), 0);
}

static void apply_size(Win *w)
{
	w->bw = w->content.x1 - w->content.x0;
	w->bh = w->content.y1 - w->content.y0;
	struct desk_event ev = {.kind = DESK_EV_RESIZE, .x = w->bw, .y = w->bh};
	plat_event(w, &ev);
	wm_redraw_all();
}

static void zoom_window(Win *w)
{
	Rect from = win_frame(w);
	w->shaded = 0;
	if (w->zoomed)
		w->content = w->normal;
	else {
		w->normal = w->content;
		int bottom = desktop_window() && !autohide ? 50 : 2;
		w->content = (Rect){4, MENUBAR_H + TITLE_H, wm_screen->w - 4, wm_screen->h - bottom};
	}
	w->zoomed = !w->zoomed;
	motion_start(from, win_frame(w), w->id);
	apply_size(w);
}

#include "dock_menu.h"
#include "finder_menu.h"

/* General Controls: each blink is an off and an on phase. The blink
 * repaints one menu row a phase, so it stays on with DESK_NO_EFFECTS:
 * Mac OS blinks a chosen item even on a Mac Plus. */
static int menu_flashes(void)
{
	return desk_prefs.h.type ? 1 + 2 * desk_prefs.v[P_MENU_BLINKS] : 5;
}

static void flash_finish(void)
{
	if (!flash.left) return;
	flash.left = 0;
	int cmd = flash.cmd;
	/* Which of the application's commands, read before menu_close() may
	 * take in new menus. */
	int app = is_app(cmd) ? app_cmd[(cmd - CMD_APP) / DESK_MENU_ITEMS][(cmd - CMD_APP) % DESK_MENU_ITEMS] : -1;
	if (popup.visible) {
		if (popup.tile >= 0) dock_run(cmd);
		else {
			Win *w = wm_find(popup.id);
			dock_dismiss();
			if (w && w == wm_front()) {
				struct desk_event ev = {.kind = DESK_EV_MENU, .code = cmd};
				plat_event(w, &ev);
			}
		}
		return;
	}
	menu_close();
	if (menu_front_id != (wm_front() ? wm_front()->id : 0)) return;
	if (app >= 0) {
		app_pick(wm_front(), app);
	} else if (cmd == CMD_NEW_BROWSER) {
		Win *f = wm_front();
		if (f && (f->flags & DESK_WF_BROWSER)) plat_command(CMD_BROWSER);
	} else if (cmd >= CMD_NATIVE && cmd < CMD_NATIVE + 16) {
		plat_command(cmd);	/* (above F_NEW: not a Finder or an Edit command) */
	} else if (!finder && !raw && cmd >= F_NEW && cmd != F_PATTERNS && cmd != F_ACCESS) {
		native_edit(wm_front(), cmd);
	} else if ((cmd >= F_NEW && cmd <= F_EMPTY_NOW) || cmd == F_OPEN_BLUEBOX || cmd == F_OPEN_PRIVATE) {
		/* every Finder command but F_OPEN_RECENT (below) */
		Win *f = (cmd == F_PATTERNS || cmd == F_ACCESS) ? desktop_window() : wm_front();
		struct desk_event ev = { .kind = DESK_EV_MENU, .code = cmd };
		if (f && (f->flags & DESK_WF_FINDER)) plat_event(f, &ev);
	} else if (cmd == CMD_CLOSE || cmd == CMD_QUIT) {
		Win *f = wm_front();
		if (f && closable(f)) close_window(f);
	} else if (cmd >= CMD_WINDOW && cmd < CMD_WINDOW + MAX_ITEMS) {
		Win *x = wm_find(winmenu_id[cmd - CMD_WINDOW]);	/* (it may have gone meanwhile) */
		if (x) wm_select(x);
	} else if (cmd == CMD_CLEANUP) {
		for (int i = wm_nwins - 1, k = 0; i >= 0; i--, k++) {
			Win *x = wm_wins[i];
			wm_move(x, 24 + 26 * (k % 8), MENUBAR_H + TITLE_H + 14 + 22 * (k % 8));
		}
	} else if (cmd >= CMD_RECENT && cmd < CMD_RECENT + 64) {
		/* The desktop Finder opens it as the user. */
		int apps = (cmd - CMD_RECENT) / 32, i = (cmd - CMD_RECENT) % 32;
		Win *f = desktop_window();
		struct desk_event ev = {.kind = DESK_EV_MENU, .code = F_OPEN_RECENT,
					.value = (int32_t)recent.generation << 16 | apps << 8 | i};
		if (f && (f->flags & DESK_WF_FINDER)) plat_event(f, &ev);
	} else if (cmd != CMD_NONE && !is_sub(cmd))
		plat_command(cmd);
}

static void flash_step(uint32_t now)
{
	if (flash.left == 1 || (!popup.visible && (open_menu < 0 ||
	    menu_front_id != (wm_front() ? wm_front()->id : 0)))) {
		flash_finish();
		return;
	}
	Menu *m = popup.visible ? &popup.menu : flash.panel ? &panels : &menus[open_menu];
	m->hit = (flash.left & 1) ? -1 : flash.row;
	paint(item_rect(m, flash.row));
	flash.left--;
	flash.next = now + FLASH_MS;
}

#include "force_quit.h"

void wm_button(int button, int down, uint32_t now)
{
	event_now = now;
	shown_track();
	/* A click that wakes the screen does nothing else, nor its release. */
	if (energy_wake() && down) { energy.swallow_button = 1 + button; return; }
	if (!down && energy.swallow_button == 1 + button) { energy.swallow_button = 0; return; }
	if (force_active) {
		if (!button) force_event(down ? DESK_EV_MOUSE_DOWN : DESK_EV_MOUSE_UP, 0, 0, 0);
		return;
	}
	if (bluebox_shown() && !button) {
		bluebox_click(down);
		return;
	}
	if (startup || (tracking == TR_CONTENT && button != content_button)) return;
	if (motion.expand_id && down) motion_finish();
	if (fullscreen) {
		if (!!down == !!fullscreen->button_down || (!down && button != content_button)) return;
		content_button = button;
		fullscreen->button_down = down;
		send_mouse(fullscreen, down ? DESK_EV_MOUSE_DOWN : DESK_EV_MOUSE_UP, button, now);
		return;
	}
	page.held = down;
	if (down) {
		page.turned = 0;
		page.due = now + PAGE_MS;
		context.id = 0;
		flash_finish();
		if (private_panel) return;
		motion_finish();
		if (tracking == TR_MENU) {
			/* A page click left the menu open. Consume a dismissal
			 * here, without clicking the window underneath it. */
			Menu *m = tracked_menu();
			if (!m || !rect_contains(m->box, wm_ptr_x, wm_ptr_y)) {
				tracking = TR_NONE;
				menu_close();
				update_cursor_visibility();
			}
			return;
		}
		if (tracking == TR_DOCK) {
			if (popup.visible && !rect_contains(popup.menu.box, wm_ptr_x, wm_ptr_y)) dock_dismiss();
			return;
		}
		if (tracking != TR_NONE) return;
		if (overview) { ov_button(1); return; }
		int hit = dock_hit(wm_ptr_x, wm_ptr_y);
		if (hit >= 0) {
			Dock d;
			dock_layout(&d);
			if (hit == d.launch) return;
			Tile a = d.items[hit];
			tracking = TR_DOCK;
			popup.tile = hit;
			popup.pin = a.pin;
			popup.id = a.win ? a.win->id : 0;
			popup.generation = pin_generation;
			snprintf(popup.name, sizeof popup.name, "%s", a.name);
			popup.cancel = popup.sticky = 0;
			popup.deadline = now + DOCK_HOLD_MS;
			if (button == 1) dock_open();
			return;
		}
		if (launch_dialog() && rect_contains(launch_rect(), wm_ptr_x, wm_ptr_y)) {
			/* The dialog takes no input; its error note closes with OK. */
			Launch *l = lp_front(&launches);
			if (l->stage == LP_FAILED && rect_contains(rect_inset(lp_ok(launch_rect()), -4), wm_ptr_x, wm_ptr_y)) {
				lp_remove(&launches, l);
				launch_dirty = 1;
				paint(launch_rect());
			}
			return;
		}
		Win *front = wm_front();
		if (!button && expandable(front) && (front->flags & DESK_WF_APP) &&
		    rect_contains(rect_inset(expand_box(front), -2), wm_ptr_x, wm_ptr_y)) {
			tracking = TR_EXPAND;
			track_win = front;
			close_pressed = 1;
			paint(expand_box(front));
			return;
		}
		if (wm_ptr_y < MENUBAR_H && wm_ptr_x >= app_bar_end(wm_front())) {
			tracking = TR_MENU;
			menu_track(now);
			return;
		}
		Win *w = window_at(wm_ptr_x, wm_ptr_y);
		if (!w)
			return;
		int in_title = !plain(w) && wm_ptr_y < w->content.y0;
		static int title_id, title_x, title_y;
		static uint32_t title_time;
		int twice = in_title && title_id == w->id && now - title_time <= wm_click_ms(450) &&
			    abs(wm_ptr_x - title_x) <= 4 && abs(wm_ptr_y - title_y) <= 4;
		title_id = in_title ? w->id : 0;
		title_x = wm_ptr_x;
		title_y = wm_ptr_y;
		title_time = now;
		if (w != wm_front()) {
			/* Activate before tracking title controls, resize or a Finder item. */
			wm_select(w);
			if (fullscreen) return;
			if (!in_title && !(w->flags & DESK_WF_FINDER) &&
			    !((w->flags & DESK_WF_GROW) && wm_ptr_x >= w->content.x1 - DESK_GROW_SIZE &&
			      wm_ptr_y >= w->content.y1 - DESK_GROW_SIZE)) return;
		}
		if (in_title) {
			if ((w->flags & DESK_WF_ZOOM) && desktop_window() &&
			    rect_contains(rect_inset(minimize_box(w), -2), wm_ptr_x, wm_ptr_y)) {
				title_id = 0;
				minimize_window(w);
			} else if ((w->flags & DESK_WF_ZOOM) && rect_contains(rect_inset(zoom_box(w), -2), wm_ptr_x, wm_ptr_y)) {
				title_id = 0;
				zoom_window(w);
			} else if (!button && pan_range(w) && rect_contains(rect_inset(zoom_box(w), -2), wm_ptr_x, wm_ptr_y)) {
				title_id = 0;
				pan_mac(w, !w->pan_y, now);
			} else if (!button && expandable(w) && rect_contains(rect_inset(expand_box(w), -2), wm_ptr_x, wm_ptr_y)) {
				title_id = 0;
				tracking = TR_EXPAND;
				track_win = w;
				close_pressed = 1;
				paint(expand_box(w));
			} else if (closable(w) && rect_contains(rect_inset(close_box(w), -2), wm_ptr_x, wm_ptr_y)) {
				tracking = TR_CLOSE;
				track_win = w;
				close_pressed = 1;
				paint(close_box(w));
			} else if (twice && (!desk_prefs.h.type || desk_prefs.v[P_SHADE])) {
				title_id = 0;
				release_input(w);
				Rect from = win_frame(w);
				w->shaded = !w->shaded;
				motion_start(from, win_frame(w), w->id);
				wm_redraw_all();
			} else
				start_drag(w, 0);
		} else if (rect_contains(w->content, wm_ptr_x, wm_ptr_y)) {
			if ((w->flags & DESK_WF_GROW) && wm_ptr_x >= w->content.x1 - DESK_GROW_SIZE &&
			    wm_ptr_y >= w->content.y1 - DESK_GROW_SIZE) {
				start_drag(w, 1);
				return;
			}
			tracking = TR_CONTENT;
			content_button = button;
			finder_scroll = (w->flags & DESK_WF_FINDER) && (w->flags & DESK_WF_GROW) &&
			                wm_ptr_x >= w->content.x1 - 16;
			spring_stage = 0;
			drag_dx = wm_ptr_x;
			drag_dy = wm_ptr_y;
			track_win = w;
			drag_img.id = 0;	/* until the Finder describes this press */
			w->button_down = 1;
			if ((w->flags & DESK_WF_FINDER) && (w->flags & (DESK_WF_DESKTOP | DESK_WF_ZOOM))) {
				context.id = w->id;
				context.time = now;
				context.flags = context.released = 0;
			}
			send_mouse(w, DESK_EV_MOUSE_DOWN, button, now);
		}
		update_cursor_visibility();
		return;
	}

	if (overview) { ov_button(0); return; }
	Menu *active = tracked_menu();
	if (active && (active->hit == PAGE_UP || active->hit == PAGE_DOWN)) {
		/* A held arrow already advanced on its timer. Releasing it
		 * never runs a command or turns a page twice. */
		if (!page.turned) turn_page(active, active->hit, now);
		if (tracking == TR_DOCK) popup.sticky = 1;
		return;
	}
	if (tracking == TR_MENU && active && active->rows < active->n &&
	    rect_contains(active->trect, wm_ptr_x, wm_ptr_y)) return;
	/* A short click activates only on release. A held click may drag
	 * straight to a command, or leave the menu up for a second click. */
	if (tracking == TR_CONTENT && context.id && context.flags &&
	    (int)(now - context.time) >= DOCK_HOLD_MS) context_open();
	if (tracking == TR_DOCK) {
		if (flash.left) return;
		if (!popup.visible) {
			if (popup.cancel) { dock_dismiss(); return; }
			if ((int)(now - popup.deadline) < 0) { dock_run(D_OPEN); return; }
			dock_open();
			if (!popup.visible) return;
		}
		if (popup.menu.hit < 0) {
			if (!popup.sticky && (popup.tile == -1 || dock_hit(wm_ptr_x, wm_ptr_y) == popup.tile)) popup.sticky = 1;
			else dock_dismiss();
		} else {
			flash.row = popup.menu.hit;
			flash.cmd = popup.menu.items[flash.row].cmd;
			flash.left = menu_flashes();
			flash_step(now);
		}
		return;
	}
	/* button up */
	if (tracking == TR_CONTENT && spring_stage) motion_finish();
	int tr = tracking;
	Win *w = track_win;
	tracking = TR_NONE;
	track_win = NULL;
	switch (tr) {
	case TR_MENU: {
		if (!active || active->hit < 0) { menu_close(); break; }
		flash.row = active->hit;
		flash.cmd = active->items[flash.row].cmd;
		flash.panel = active == &panels;
		flash.left = menu_flashes();
		if (!is_sub(flash.cmd)) flash_step(now);
		else flash_finish();
		break;
	}
	case TR_DRAG:
		outline_hide();
		if (drag_moved && growing) {
			w->content.x1 = drag_outline.x1 - 1;
			w->content.y1 = drag_outline.y1 - 1;
			w->zoomed = 0;
			apply_size(w);
		} else if (drag_moved)
			wm_move(w, drag_outline.x0 + 1, drag_outline.y0 + TITLE_H);
		break;
	case TR_EXPAND:
		if (close_pressed) {
			close_pressed = 0;
			paint(expand_box(w));
			toggle_mac(w);
		}
		break;
	case TR_CLOSE:
		if (close_pressed) {
			close_pressed = 0;
			paint(close_box(w));
			close_window(w);
		}
		break;
	case TR_CONTENT: {
		Rect back = {0}, from = {0};
		if (spring_stage && (w->flags & DESK_WF_FINDER) && drag_img.id == w->id && drag_img.count &&
		    !finder_drop_target(w)) {
			/* Nowhere to put it: the outlines zoom back to where they came from. */
			for (int i = 0; i < drag_img.count; i++) {
				back = rect_union(back, drag_img.r[i]);
				from = rect_union(from, rect_offset(drag_img.r[i], wm_ptr_x - drag_dx, wm_ptr_y - drag_dy));
			}
		}
		if (!motion.step) outline_hide();
		context.released = 1;
		w->button_down = 0;
		send_mouse(w, DESK_EV_MOUSE_UP, button, now);
		trash_highlight(0);
		spring_stage = 0;
		if (!rect_empty(back)) motion_start(from, back, 0);
		break;
	}
	}
	update_cursor_visibility();
}

/* Freeze a 2x reading view only on request. Sample the composed display so
 * guest-rendered menus, windows and direct-color MacBox pixels work too.
 * No extra framebuffer or scaling cost while the desktop is live. */
static void magnify(void)
{
	int w = (wm_screen->w+1)/2, h = (wm_screen->h+1)/2;
	uint8_t *sample = malloc((size_t)w*h);
	if (!sample) return;
	int x = wm_ptr_x - w/2, y = wm_ptr_y - h/2;
	if (x < 0) x = 0;
	if (y < 0) y = 0;
	if (x+w > wm_screen->w) x = wm_screen->w-w;
	if (y+h > wm_screen->h) y = wm_screen->h-h;
	if (wm_front()) release_input(wm_front());
	magnified = private_panel = 1;
	/* Release full-screen input, keeping the exact image on screen to sample. */
	leave_fullscreen();
	screen_begin(screen_rect());
	for (int j = 0; j < h; j++) {
		uint8_t *row = sample + j*w;
		memcpy(row, wm_screen->pix + (y+j)*wm_screen->stride + x, w);
		if (wm_rgb || wm_rgb16) {
			size_t pos = (size_t)(y+j)*wm_screen->w + x;
			for (int i = 0; i < w; i++) {
				uint32_t rgb = row[i] == WM_DIRECT ? wm_direct_rgb(pos + i) : 0;
				if (rgb) row[i] = indexed_color(rgb & 0xffffff);
			}
		}
	}
	clear_direct(screen_rect());
	for (int j = 0; j < wm_screen->h; j++) {
		uint8_t *row = wm_screen->pix + j*wm_screen->stride;
		for (int i = 0; i < wm_screen->w; i++) row[i] = sample[(j/2)*w + i/2];
	}
	free(sample);
	screen_end(screen_rect());
	update_cursor_visibility();
}

void wm_key(int code, int value, int ch, int mods, uint32_t now)
{
	event_now = now;
	shown_track();
	if (startup) {
		/* Escape or Command-period: Skip */
		if (bluebox_shown() && value == 1 && ((code == 1 && !mods) || (code == 52 && mods == DESK_MOD_META)))
			bluebox_end_wait(1);
		return;
	}
	if (mods != key_mods) {
		key_mods = mods;
		/* Option and Command change a Finder drag's badge at once. */
		if (tracking == TR_CONTENT && spring_stage && ol_drawn && !motion.step &&
		    (track_win->flags & DESK_WF_FINDER)) {
			outline_hide();
			finder_drag_outline();
		}
	}
	/* So does a key, with its repeats and release. */
	if (energy_wake() && value) { energy.swallow_key = code; return; }
	if (energy.swallow_key == code && code) {
		if (!value) energy.swallow_key = 0;
		return;
	}
	if (force_active) { force_event(DESK_EV_KEY, code, value, mods); return; }
	/* Match exactly. Control-Option-Command-Escape is MacBox restart. */
	if (!private_panel && value && code == 1 && mods == (DESK_MOD_ALT | DESK_MOD_META)) {
		if (value == 1) force_open();
		return;
	}
	if (tracking == TR_MENU && code == 1 && value) {
		tracking = TR_NONE;
		menu_close();
		update_cursor_visibility();
		return;
	}
	if (!flash.left && value && (code == 104 || code == 109)) { /* Page Up / Down */
		Menu *m = tracked_menu();
		if (m && m->rows < m->n) {
			turn_page(m, code == 104 ? PAGE_UP : PAGE_DOWN, now);
			return;
		}
	}
	if (tracking == TR_DOCK) {
		if (value == 1 && code == 1 && !flash.left) dock_dismiss();
		return;
	}
	if (value == 1) { context.id = 0; flash_finish(); motion_finish(); }
	int magnifier_key = code == 44 && mods == (DESK_MOD_CTRL | DESK_MOD_ALT);
	if (magnified) {
		if (value == 1 && (code == 1 || magnifier_key)) {
			magnified = 0;
			wm_private_panel(NULL, (Rect){0});
			cursor_update();
		}
		return;
	}
	if (private_panel) return;
	Win *w = wm_front();
	/* Control-Command-F and the expand box share one transition. */
	if (code == 33 && mods == (DESK_MOD_CTRL | DESK_MOD_META) && value &&
	    !overview && tracking == TR_NONE && expandable(w)) {
		if (value == 1) toggle_mac(w);
		return;
	}
	/* Keep global navigation under host control even in a MacBox. */
	if (desktop_window() && tracking == TR_NONE && value) {
		if (!overview && mods == DESK_MOD_CTRL && (code == 104 || code == 109) && pan_range(w)) {
			if (value == 1) pan_mac(w, code == 109, now);
			return;
		}
		if (mods == DESK_MOD_CTRL && (code == 105 || code == 106)) {
			int next = space + (code == 105 ? -1 : 1);
			if (value == 1 && next >= 0 && next < space_count) choose_space(next, 0);
			return;
		}
		if ((mods == DESK_MOD_CTRL || mods == (DESK_MOD_CTRL|DESK_MOD_SHIFT)) &&
		    code >= 2 && code <= 10 && code-2 < space_count) {
			if (value == 1) choose_space(code - 2, mods & DESK_MOD_SHIFT);
			return;
		}
		if (code == 67 && value != 1) return;
	}
	if (desktop_window() && tracking == TR_NONE && value == 1) {
		if (magnifier_key) { magnify(); return; }
		if (code == 57 && (mods & DESK_MOD_META) && !overview) {
			if (fullscreen && w->exclusive) choose_space(w->home_space,0);
			struct desk_event e = {.kind = DESK_EV_MENU, .code = F_SEARCH};
			plat_event(desktop_window(), &e);
			return;
		}
		if (code == 67 || (overview && code == 1)) {
			if (overview) ov_close(NULL);
			else ov_open();
			return;
		}
		if (!overview && code == 50 && mods == DESK_MOD_META && w && !(w->flags & DESK_WF_DESKTOP)) {
			minimize_window(w);
			return;
		}
		if (!overview && (code == 88 || (code == 32 && mods == (DESK_MOD_META | DESK_MOD_ALT)))) {
			dock_toggle_hiding();
			return;
		}
	}
	if (overview && value) { ov_key(code,mods); return; }
	if (value && tracking == TR_CONTENT && (track_win->flags & DESK_WF_FINDER)) {
		if (code == 1) { /* Escape cancels a Finder drag without sending a drop. */
			motion_finish();
			outline_hide();
			trash_highlight(0);
			context.id = spring_stage = 0;
			tracking = TR_NONE;
			release_input(track_win);
			track_win = NULL;
		}
		return;
	}
	if (!w || code < 0 || code >= (int)sizeof w->keys * 8)
		return;
	/* Command-Tab and Command-Shift-Tab switch windows (Macs first); the
	 * Tab key never reaches the window. Not while a menu, a drag or a
	 * click is being tracked. */
	if (code == WM_KEY_TAB && (mods & DESK_MOD_META) && !(mods & (DESK_MOD_CTRL | DESK_MOD_ALT))) {
		if (value != 0 && tracking == TR_NONE)
			wm_switch(mods & DESK_MOD_SHIFT ? -1 : 1);
		if (value != 0 || !(w->keys[code / 8] & (1 << (code % 8))))
			return;
	}
	/* Native applications own the focused control. Consume unavailable
	 * shortcuts too, so e.g. Command-X cannot insert an 'x' in a field. */
	if (mods == DESK_MOD_META && !finder && !raw && value) {
		if (code == 16 || code == 17) { /* Q, W */
			if (value == 1 && tracking == TR_NONE && closable(w)) close_window(w);
			return;
		}
		for (int i = 0; code && i < NEDITS; i++)
			if (edits[i].key == code) {
				if (value == 1 && tracking == TR_NONE) native_edit(w, edits[i].cmd);
				return;
			}
		/* Command-N: File > New Window of an Expedition window, which
		 * the desktop starts, whatever the window's own menus say */
		if (code == 49 && (w->flags & DESK_WF_BROWSER)) {
			if (value == 1 && tracking == TR_NONE) plat_command(CMD_BROWSER);
			return;
		}
		const struct desk_menu_item *it = app_key_item(w, ch);
		if (it) {	/* consumed even when dimmed, as the Edit commands are */
			if (value == 1 && tracking == TR_NONE) app_pick(w, it->cmd);
			return;
		}
	}
	if (w->shaded) return;
	if (value == 1)
		w->keys[code / 8] |= 1 << (code % 8);
	else if (value == 0) {
		if (!(w->keys[code / 8] & (1 << (code % 8))))
			return;		/* went down in another window */
		w->keys[code / 8] &= ~(1 << (code % 8));
	}
	struct desk_event ev;
	memset(&ev, 0, sizeof ev);
	ev.kind = DESK_EV_KEY;
	ev.code = code;
	ev.value = value;
	ev.ch = ch;
	ev.mods = mods;
	ev.time_ms = now;
	poll_after_input(w, now, 17);
	plat_event(w, &ev);
}

/* ------------------------------------------------------------- polling */

/*
 * A Mac draws with QuickDraw straight into its buffer and never says where.
 * The server compares the buffer with what is on the screen and copies the
 * rows that differ. Only the visible part of the window is compared, so the
 * screen itself is the "previous frame" and no shadow copy is needed.
 *
 * Comparing every row of a 512x384 Mac costs about as much as copying it,
 * too much for a 16 MHz 68030 ten times a second. So each poll compares one
 * row in every band of POLL_BAND rows (a different row each time, so every
 * row is looked at within POLL_BAND polls); where a sample row differs, the
 * band and its two neighbours are compared in full. Anything QuickDraw draws
 * that is at least POLL_BAND rows tall (text lines, the cursor, windows,
 * menus) shows up in the next poll; thinner changes within a few polls.
 */
#define POLL_BAND 8

/*
 * The parts of the screen that one poll changed. A poll used to present
 * the bounding rectangle of all its changes. On a screen that desk keeps
 * in a shadow (1, 2 and 4 bits, docs/desktop.md) presenting converts every
 * pixel of that rectangle, and a Mac that changes a few places far apart,
 * such as a counter at the top and a dialog at the bottom, made desk
 * convert all the unchanged rows in between: one poll on the SE/30 changed
 * 6,096 pixels and presented 90,916. A poll now keeps a few rectangles,
 * adds each changed row to the one it extends at little cost, and presents
 * them one by one. The unattended display share (poll_interval) spaces
 * polls further apart, so each gathers changes from more places, which
 * made the waste larger (docs/known-issues.md).
 */
#define POLL_DAMAGE 6
/* Pixels of unchanged area a merge may add: a few rows of a 512-pixel
 * screen, so that the rows of one drawn shape stay one rectangle. */
#define POLL_DAMAGE_SLACK 2048
typedef struct { int n; Rect r[POLL_DAMAGE]; } PollDamage;
static PollDamage poll_damage;

static long rect_area(Rect r)
{
	return rect_empty(r) ? 0 : (long)(r.x1 - r.x0) * (r.y1 - r.y0);
}

/* Add a changed rectangle to the poll's list (and to the poll's bounds). */
static void note_change(Rect *changed, Rect r)
{
	*changed = rect_union(*changed, r);
	PollDamage *d = &poll_damage;
	long add = rect_area(r), least = -1;
	int best = -1;
	for (int i = 0; i < d->n; i++) {
		long grow = rect_area(rect_union(d->r[i], r)) - rect_area(d->r[i]) - add;
		if (best < 0 || grow < least) { best = i; least = grow; }
	}
	if (best >= 0 && (least <= POLL_DAMAGE_SLACK || d->n == POLL_DAMAGE)) {
		d->r[best] = rect_union(d->r[best], r);
		/* A grown rectangle can now cover another: fold that in too. */
		for (int i = 0; i < d->n; i++) {
			if (i == best) continue;
			Rect u = rect_union(d->r[best], d->r[i]);
			if (rect_area(u) - rect_area(d->r[best]) - rect_area(d->r[i]) <= POLL_DAMAGE_SLACK) {
				d->r[best] = u;
				d->r[i] = d->r[--d->n];
				if (best == d->n) best = i;
				i = -1;
			}
		}
		return;
	}
	d->r[d->n++] = r;
}

/* End a poll's drawing: present each of its changed rectangles. */
static void screen_end_damage(Rect changed)
{
	if (screen_nest > 1 || poll_damage.n < 2) {
		screen_end(changed);
		return;
	}
	screen_end((Rect){0, 0, 0, 0});
	for (int i = 0; i < poll_damage.n; i++) plat_present(poll_damage.r[i]);
}

/* An indexed Mac can keep drawing underneath the native arrow at a
 * palette edge. Refresh its saved background in place. Otherwise the
 * arrow disappears from physical VRAM for the duration of a slow poll. */
static int poll_cursor(Win *w, int y, int left, int end, Rect *changed)
{
	int row = y - cur_rect.y0;
	const volatile uint8_t *src = w->buf + (y - image_top(w)) * w->stride;
	uint8_t *dst = wm_screen->pix + y * wm_screen->stride;
	int updated = 0;
	for (int x = left; x < end; x++) {
		int col = x - cur_rect.x0;
		uint8_t pixel = src[x - w->content.x0];
		if (!w->lut_identity) pixel = w->lut[pixel];
		int opaque = cur_shape[row][col] != '.';
		/* cursor_erase also restores transparent holes between runs. */
		if (col >= cur_left[row] && col < cur_right[row])
			cur_save[row * CURSOR_W + col] = pixel;
		if (!opaque && dst[x] != pixel) {
			dst[x] = pixel;
			updated = 1;
		}
	}
	if (updated) {
		w->poll_rows++;
		note_change(changed, (Rect){left, y, end, y+1});
	}
	return updated;
}

/* compare one row segment of the window with the screen; copy what differs */
static int poll_row(Win *w, int y, int x0, int x1, Rect *changed)
{
	/* The server paints the rounded corner over the guest menu bar.
	 * Polling a guest after a Dock interaction must preserve that overlay. */
	if (!fullscreen && (unsigned)y < 4 && x0 < corner_width[y]) {
		x0 = corner_width[y];
		if (x0 >= x1) return 0;
	}
	Surface *s = wm_screen;
	if (w->flags & (DESK_WF_RGB16 | DESK_WF_RGB32)) {
		if (!direct_row(w, y, x0, x1)) return 0;
		w->poll_rows++;
		note_change(changed, (Rect){ x0, y, x1, y + 1 });
		return 1;
	}
	if (cur_drawn && y >= cur_rect.y0 && y < cur_rect.y1 &&
	    x0 < cur_rect.x1 && x1 > cur_rect.x0) {
		int left = x0 > cur_rect.x0 ? x0 : cur_rect.x0;
		int end = x1 < cur_rect.x1 ? x1 : cur_rect.x1;
		int updated = poll_cursor(w, y, left, end, changed);
		/* Both remaining intervals are disjoint from the arrow. */
		if (x0 < left) updated |= poll_row(w, y, x0, left, changed);
		if (end < x1) updated |= poll_row(w, y, end, x1, changed);
		return updated;
	}
	int n = x1 - x0;
	const uint8_t *src = w->buf + (y - image_top(w)) * w->stride + (x0 - w->content.x0);
	uint8_t *dst = s->pix + y * s->stride + x0;
	int first = -1, last = -1;
	/* src is the client's shared buffer, which the client (the Mac) writes
	 * while we read it: every scan is bounded, each byte is read once, and
	 * a row that changed back between the checks is simply "no change". */
	if (w->lut_identity) {
		if (!sync_row(src, dst, n, &first, &last)) return 0;
	} else if (!sync_mapped_row(src, dst, n, w->lut, &first, &last)) return 0;
	w->poll_rows++;
	note_change(changed, (Rect){ x0 + first, y, x0 + last + 1, y + 1 });
	return 1;
}

/* The rotating audit runs after the reported pages have been copied.
 * Don't read video RAM again for a row already covered in full. At
 * most two pages can cover a row of up to 4096 bytes. Check both so
 * we still detect a write via another alias on a split scanline. */
static int row_synced(Win *w, int y)
{
	if (w->stride > (1 << DESK_DIRTY_SHIFT)) return 0;
	unsigned offset = (y - image_top(w)) * w->stride;
	unsigned a = offset >> DESK_DIRTY_SHIFT;
	unsigned b = (offset + w->stride - 1) >> DESK_DIRTY_SHIFT;
	return (w->page_map[a >> 5] & (1u << (a & 31))) &&
	       (w->page_map[b >> 5] & (1u << (b & 31)));
}

static void poll_rect(Win *w, Rect r, int phase, int synced, Rect *changed)
{
	uint8_t dirty[1024 / POLL_BAND + 2];
	int b0 = (r.y0 - w->content.y0) / POLL_BAND, b1 = (r.y1 - 1 - w->content.y0) / POLL_BAND;
	if (b1 - b0 + 1 > (int)sizeof dirty - 2)
		b1 = b0 + sizeof dirty - 3;
	if (b1 < b0) return;
	memset(dirty, 0, b1 - b0 + 3);
	for (int b = b0; b <= b1; b++) {
		int y = w->content.y0 + b * POLL_BAND + phase;
		if (y >= r.y0 && y < r.y1 && !(synced && row_synced(w, y)) &&
		    poll_row(w, y, r.x0, r.x1, changed))
			dirty[b - b0] = dirty[b - b0 + 1] = dirty[b - b0 + 2] = 1;	/* b-1, b, b+1 (shifted by one) */
	}
	for (int b = b0 - 1; b <= b1 + 1; b++) {
		if (!dirty[b - b0 + 1])
			continue;
		int y0 = w->content.y0 + b * POLL_BAND, y1 = y0 + POLL_BAND;
		if (y0 < r.y0) y0 = r.y0;
		if (y1 > r.y1) y1 = r.y1;
		/* The sampling pass already synchronized this band's phase. */
		int sampled = w->content.y0 + b * POLL_BAND + phase;
		for (int y = y0; y < y1; y++)
			if (y != sampled && !(synced && row_synced(w, y)))
				poll_row(w, y, r.x0, r.x1, changed);
	}
}

/* Write-only copies (docs/desktop.md). The most pages a change up to 32
 * rows tall can touch: such a change, a caret or a blinking icon, still
 * goes through the comparing copy, so that its damage stays small enough
 * for the poll interval to back off (small_change). */
static int small_pages(const Win *w)
{
	return (32 * w->stride + 4095) / 4096 + 1;
}

static void bulk_rows(Win *w, Rect r, Rect *changed)
{
	if (r.y0 >= r.y1) return;
	app_pixels(w, r);
	wm_screen->clip = screen_rect();
	w->poll_rows += r.y1 - r.y0;
	w->direct_rows += r.y1 - r.y0;
	note_change(changed, r);
}

/* One visible span of a windowed Mac's written pages on an 8-bit frame
 * buffer. Reading video memory to compare costs as much as writing it,
 * so write the rows blind. Only the four rows under the server's
 * rounded corner and the rows the native arrow covers are compared,
 * which keeps the corner and refreshes the arrow's saved background. */
static void write_only(Win *w, Rect r, Rect *changed)
{
	while (r.y0 < r.y1 && r.y0 < 4) {
		poll_row(w, r.y0, r.x0, r.x1, changed);
		r.y0++;
	}
	if (!cur_drawn || rect_empty(rect_isect(cur_rect, r))) {
		bulk_rows(w, r, changed);
		return;
	}
	int top = cur_rect.y0 > r.y0 ? cur_rect.y0 : r.y0;
	int end = cur_rect.y1 < r.y1 ? cur_rect.y1 : r.y1;
	bulk_rows(w, (Rect){r.x0, r.y0, r.x1, top}, changed);
	for (int y = top; y < end; y++)
		poll_row(w, y, r.x0, r.x1, changed);
	bulk_rows(w, (Rect){r.x0, end, r.x1, r.y1}, changed);
}

/* Pages can begin inside a scanline. Coalesce each run of written pages
 * before rounding out to whole rows. Only the already clipped visible
 * spans are safe to copy, including when a native menu covers a Mac. */
static void sync_pages(Win *w, const Region *vis, int count, Rect *changed)
{
	const uint32_t *bits = w->page_map;
	int bytes = w->bh * w->stride;
	int pages = (bytes + 4095) >> DESK_DIRTY_SHIFT;
	int direct = wm_direct_fb && !(w->flags & (DESK_WF_RGB16|DESK_WF_RGB32))
	             && (fullscreen || count >= (pages+3)/4 ||
	                 (wm_write_only && count > small_pages(w)));
	/* Erasing and redrawing a 16-row cursor at 640 pixels can touch
	 * four pages at each position. Bound VRAM reads to that much work.
	 * A first sync, menu or larger redraw keeps write-only transfers. */
	int sparse = direct && fullscreen && w->page_polls > 1 &&
	             count <= 8 && count < (pages+3)/4;
	int done = 0, copied = 0;
	int i = w->resume_page;
	w->resume_page = 0;
	while (i < pages) {
		/* A cursor update usually touches only a few of the 75 pages
		 * on a 640x480 screen. Skip the clean runs one word at a time. */
		uint32_t pending = bits[i >> 5] >> (i & 31);
		if (!pending) { i = (i | 31) + 1; continue; }
		i += __builtin_ctz(pending);
		if (i >= pages) break;
		/* Even a single VRAM copy can monopolize a slow Mac. Finish
		 * the cursor save/restore and process events in the outer loop.
		 * Recompute visibility on resume, since a click can move windows. */
		if (copied >= 4) {
			if (plat_mouse_pending()) {
				w->resume_page = i;
				w->resume_count = count;
				return;
			}
			copied = 0;
		}
		int start = i;
		do i++; while (i < pages && i - start < 4 && (bits[i>>5] & (1u << (i&31))));
		copied += i - start;
		int first = (start << DESK_DIRTY_SHIFT) / w->stride;
		int past = ((i << DESK_DIRTY_SHIFT) + w->stride-1) / w->stride;
		if (past > w->bh) past = w->bh;
		if (sparse) {
			/* In fullscreen the entire indexed surface is visible. Read
			 * only the dirty bytes, including both halves of a scanline
			 * split at the four-page input checkpoint. */
			int offset = first * w->stride;
			for (int y = first; y < past; y++, offset += w->stride) {
				int left = (start << DESK_DIRTY_SHIFT) - offset;
				int right = (i << DESK_DIRTY_SHIFT) - offset;
				if (left < 0) left = 0;
				if (right > w->bw) right = w->bw;
				if (left < right)
					poll_row(w, y + image_top(w), w->content.x0 + left,
					         w->content.x0 + right, changed);
			}
			continue;
		}
		if (first < done) first = done;
		done = past;
		Rect block = {w->content.x0,image_top(w)+first,w->content.x1,image_top(w)+past};
		for (int k = 0; k < vis->n; k++) {
			Rect r = rect_isect(block, vis->r[k]);
			if (rect_empty(r)) continue;
			/* Avoid reading VRAM when a large part of the window was
			 * rewritten. Never copy over the server's top-left corner. */
			if (direct && wm_write_only && !fullscreen) {
				write_only(w, r, changed);
				continue;
			}
			int bulk = direct && !(cur_drawn && !rect_empty(rect_isect(cur_rect, r)));
			while (r.y0 < r.y1 && (!bulk || (!fullscreen && r.y0 < 4))) {
				poll_row(w, r.y0, r.x0, r.x1, changed);
				r.y0++;
			}
			if (r.y0 < r.y1) {
				app_pixels(w,r);
				wm_screen->clip = screen_rect();
				w->poll_rows += r.y1-r.y0;
				w->direct_rows += r.y1-r.y0;
				note_change(changed, r);
			}
		}
	}
}

static int visible_pages(Win *w, uint32_t *bits)
{
	int count = w->dirty_pages(w, bits);
	/* The ROM needs spare rows beyond the screen. These pages may
	 * never be faulted in and are conservatively reported as dirty. */
	if (count > 0) {
		unsigned end = w->buf_size >> DESK_DIRTY_SHIFT;
		unsigned visible = (w->bh * w->stride + 4095) >> DESK_DIRTY_SHIFT;
		for (unsigned i = visible; i < end; i++)
			count -= (bits[i>>5] >> (i&31)) & 1;
	}
	return count;
}

/* All of an integrated app's rectangles sample the same QuickDraw
 * buffer. A palette or menu over a document should not make us read
 * the same video memory twice. Keep the original bounds for hit testing
 * and layout changes. Bound fragmentation before clipping native UI. */
static void app_visible(Region *vis, Win *w)
{
	region_set(vis, (Rect){0});
	for (int k = 0; k < w->nrects; k++) {
		Rect r = w->rects[k];
		for (int i = 0; i < vis->n; i++)
			if (!rect_empty(rect_isect(vis->r[i], r))) {
				region_subtract(vis, r);
				break;
			}
		if (vis->n >= DESK_RECTS) {
			vis->n = w->nrects;
			memcpy(vis->r, w->rects, vis->n * sizeof *vis->r);
			break;
		}
		vis->r[vis->n++] = r;
	}
	int end = w == wm_front() ? app_bar_end(w) : 0;
	if (end > 0) vis->r[vis->n++] = rect_make(0, 0, end, MENUBAR_H);
}

/* Window moves and closes (docs/desktop.md): the Mac paints a window's
 * old place with its desktop inside MoveWindow, CloseWindow and the
 * like, before the shape that no longer has the window there can reach
 * us. Copying those pixels inside the old shape would show the Mac's
 * desktop where the window still is. So while the Mac is inside such a
 * call, or has sent a shape that has not arrived, an app Mac's window is
 * not polled; the shape's own repaint (paint_shape_change) then shows the
 * old place as the Copland desktop and the new one from the buffer. A Mac
 * that stays inside a call is polled again after WM_HOLD_MS. */
int wm_app_hold(Win *w, uint32_t now)
{
	const volatile struct desk_wm_sync *s = w->wm_sync;
	uint32_t busy = s ? s->busy : 0;
	if (!s || !(w->flags & DESK_WF_APP) || w == fullscreen ||
	    (!busy && s->shape == w->shape_serial)) {
		w->holding = w->hold_capped = 0;
		w->poll_raced = 0;
		return 0;
	}
	if (w->hold_capped) return 0;
	if (!w->holding) {
		w->holding = 1;
		w->hold_since = now;
		w->holds++;
	}
	/* DESK_WM_GAP: the call emptied the window list and the Mac waits to
	 * see whether its next window comes (an installer's next dialog) */
	if ((uint32_t)(now - w->hold_since) >= (busy == DESK_WM_GAP ? WM_GAP_MS : WM_HOLD_MS)) {
		w->hold_capped = 1;
		w->holds_capped++;
		return 0;
	}
	return 1;
}

static void poll_window(Win *w, uint32_t now)
{
	static Region vis;
	if (fullscreen) {
		region_set(&vis,w->content);
		goto ready;
	} else if (w->flags & DESK_WF_APP) {
		app_visible(&vis, w);
	} else {
		region_set(&vis, rect_isect(w->content, screen_rect()));
		region_subtract(&vis, (Rect){ 0, 0, wm_screen->w, MENUBAR_H });
	}
	if (popup.visible) region_subtract(&vis, rect_inset(popup.menu.box, -1));
	if (open_menu >= 0) {
		Rect b = menus[open_menu].box;
		b.x1++;
		b.y1++;
		region_subtract(&vis, b);
		if (submenu) region_subtract(&vis, rect_inset(panels.box, -1));
	}
	for (int i = 0; i < wm_nwins && wm_wins[i] != w; i++) {
		Win *a = wm_wins[i];
		if (!here(a) || a->phase || (a->flags & DESK_WF_DESKTOP))
			continue;
		if (a->flags & DESK_WF_APP) {
			for (int j = 0; j < a->nrects; j++) region_subtract(&vis, a->rects[j]);
		} else region_subtract(&vis, win_bounds(a));
	}
	Win *launch = starting();
	if (launch && launch->nrects) region_subtract(&vis, launch->rects[0]);
	if (launch_dialog()) region_subtract(&vis, launch_rect());
	if (show_dock()) {
		Dock d;
		dock_layout(&d);
		region_subtract(&vis, d.box);
		if (!rect_empty(d.lift))
			region_subtract(&vis, d.lift);
		if (!rect_empty(d.tip))
			region_subtract(&vis, d.tip);
	}
ready:
	if (vis.overflow || !vis.n) {
		w->poll_changed = 0;
		w->resume_page = 0;
		return;
	}
	uint32_t t0 = plat_now_us();
	Rect changed = { 0, 0, 0, 0 };
	poll_damage.n = 0;
	int resuming = w->resume_page != 0;
	int count = resuming ? w->resume_count :
	            w->dirty_pages ? visible_pages(w, w->page_map) : -1;
	int first = !w->page_polls;
	int slices = 0;
	if (count >= 0 && !w->resume_page) {
		w->page_polls++;
		if (!count) w->clean_polls++;
		/* Check a rotating sample for writes through a different alias,
		 * e.g. a second process. Split a large foreground window into
		 * quarters so a single audit won't hold up the pointer for an
		 * entire screen scan. Dirty pages always update in full. */
		if (first || count == (w->bh * w->stride + 4095) >> DESK_DIRTY_SHIFT)
			w->next_audit = now + 300;
		else if ((int32_t)(now - w->next_audit) >= 0 &&
		         (!w->last_motion || now - w->last_motion >= 100 || now - w->next_audit >= 250)) {
			slices = w == wm_front() && w->bh >= 320 ? 4 : 1;
			/* A quiet interval is long already: an audit costs more
			 * than the poll itself on a slow machine. */
			w->next_audit = now + (w->quiet_front ? 5000 : w->quiet >= 7 ? 1100 : 300) / slices;
		}
		if (!count && !first && !slices) goto done;
	} else if (count == -1) w->dirty_pages = NULL;
	/* An integrated Mac owns a screen-sized buffer. Its visible palettes
	 * may be nowhere near the native arrow. On direct video, erasing it
	 * for the whole poll would make it blink over the exposed desktop. */
	Rect under_cursor = {0};
	if (cur_drawn && (!wm_direct_fb || (w->flags & (DESK_WF_RGB16 | DESK_WF_RGB32))))
		for (int k = 0; k < vis.n; k++)
			if (!rect_empty(rect_isect(cur_rect, vis.r[k]))) {
				under_cursor = cur_rect;
				break;
			}
	/* Copying the Mac's own drawing is not desktop drawing: it must not
	 * hold off direct drawing, or a Mac that draws all the time (a
	 * blinking caret, a benchmark) would never get the frame buffer. */
	uint32_t quiet = direct_quiet;
	screen_begin(under_cursor);
	direct_quiet = quiet;
	if (count >= 0) {
		if (first) memset(w->page_map, 0xff, sizeof w->page_map);
		if (count || first || w->resume_page) sync_pages(w, &vis, count, &changed);
		if (slices && !w->resume_page) {
			uint32_t prior = w->poll_rows;
			Rect part = w->content;
			if (slices == 4) {
				part.y0 += w->bh * w->audit_slice / 4;
				part.y1 = w->content.y0 + w->bh * (w->audit_slice+1) / 4;
			}
			for (int k = 0; k < vis.n; k++) {
				Rect r = rect_isect(part, vis.r[k]);
				if (!rect_empty(r)) poll_rect(w, r, w->audit_phase, count, &changed);
			}
			if (++w->audit_slice >= slices) {
				w->audit_slice = 0;
				w->audit_phase = (w->audit_phase+3) % POLL_BAND;
			}
			/* The writer can run between collection and this slow audit.
			 * Recheck before counting a miss. Collection clears the bits
			 * so consume all newly touched pages, even outside the sample. */
			if (!count && prior != w->poll_rows) {
				int late = visible_pages(w, w->page_map);
				if (late > 0) sync_pages(w, &vis, late, &changed);
				else if (late == -1 || (!late && ++w->misses >= 2))
					w->dirty_pages = NULL;
			}
		}
	} else {
		int phase = (w->polls * 3) % POLL_BAND;
		for (int k = 0; k < vis.n; k++)
			poll_rect(w, vis.r[k], phase, 0, &changed);
	}
	screen_end_damage(changed);
done:
	/* An isolated blink in a quiet document shouldn't restart frequent
	 * scans of the whole screen. Consecutive changes still count as
	 * animation and input always shortens the deadline. */
	w->small_change = !resuming && count >= 0 && !w->poll_changed &&
		changed.x1-changed.x0 <= 32 && changed.y1-changed.y0 <= 32;
	w->poll_changed = (resuming && w->poll_changed) || !rect_empty(changed);
	/* Video or animation changes much of the window in poll after poll;
	 * a busy Mac's progress bar or counter does not. */
	if (!w->resume_page) {
		long area = (long)(changed.x1 - changed.x0) * (changed.y1 - changed.y0);
		if (area * 4 < (long)w->bw * w->bh) w->big_changes = 0;
		else if (w->big_changes < 2) w->big_changes++;
	}
	if (!resuming) w->polls++;
	w->poll_us += plat_now_us() - t0;
}

static int poll_interval(Win *w, uint32_t now)
{
	if (w != wm_front()) {
		w->quiet_front = 0;
		/* In the background: twice a second while it changes, once a
		 * second when its last poll found nothing; with more than two
		 * polled windows behind the front one their polls are spread out
		 * so that together they cost no more than two windows would */
		int nbg = 0;
		for (int i = 1; i < wm_nwins; i++)
			if (!wm_wins[i]->phase && (wm_wins[i]->flags & DESK_WF_POLL))
				nbg++;
		int t = w->poll_changed ? 500 : 1000;
		return nbg > 2 ? t * nbg / 2 : t;
	}
	uint32_t idle = now - w->last_input;
	/* Quiet front Mac: Mac OS has not reached an idle point for half a
	 * second (DESK_BUSY) and nobody has touched the window for
	 * QUIET_FRONT_AFTER_INPUT, so the Mac computes and its window changes
	 * little. On a slow machine a poll costs as much CPU time as the
	 * budget below gives it, so desk took a fixed fifth of an SE/30
	 * (docs/desktop.md). Poll once or twice a second, then, at about 4%
	 * of the time; input and a large change end it at once, and the
	 * Mac's next idle point brings one poll forward and ends it after
	 * QUIET_FRONT_HOLD. */
	int busy = w->mac_busy ||
	           (w->busy_ended && (uint32_t)(now - w->busy_ended) < QUIET_FRONT_HOLD);
	w->quiet_front = wm_quiet_front && busy && idle >= QUIET_FRONT_AFTER_INPUT &&
	                 !w->button_down && w->big_changes < 2;
	if (w->quiet_front) {
		int t = 25 * w->poll_cost;
		t = t < 1000 ? 1000 : t > 2000 ? 2000 : t;
		/* Held only by the last idle point: the next poll comes when the
		 * hold ends, not up to 2 s after, so a Mac that has finished is
		 * back on its usual polls QUIET_FRONT_HOLD after its result. */
		if (!w->mac_busy) {
			int left = (int)(w->busy_ended + QUIET_FRONT_HOLD - now);
			if (t > left) t = left < 25 ? 25 : left;
		}
		return t;
	}
	/* Wake immediately on input. A typing burst stays responsive while
	 * a blinking caret or a quiet document gradually backs off. */
	if (idle < 180 || (w->poll_changed && (!w->small_change || idle < 850))) w->quiet = 0;
	else if (w->quiet < 12) w->quiet++;
	int delay = idle < 180 ? 25 : idle < 850 ? 40 :
	            w->quiet < 3 ? 65 : w->quiet < 7 ? 110 : w->dirty_pages ? 300 : 200;
	/* Limit sustained display work on slow buses, leaving extra time
	 * for the client when there has been no recent interaction. */
	int budget = w->poll_cost + (idle < 850 ? w->poll_cost/2 : w->poll_cost);
	/* In foreground mode leave more CPU for the Mac during unattended
	 * redraws. Input still wakes the window on the interactive schedule. */
	if (w->favor_foreground && idle >= 850 && budget < 500)
		budget = budget < 250 ? budget * 2 : 500;
	/* Unattended display share: nobody has touched the Mac for 2 s, so
	 * its screen is being watched at most, not worked in. The budget
	 * above still lets desk take a third to a half of a slow machine
	 * while a benchmark or an animation redraws much of the window.
	 * Space the polls so that they take at most wm_display_share percent
	 * of the time, but never wait more than a second for them. */
	if (wm_display_share > 0 && wm_display_share < 100 && idle >= 2000 && !w->button_down) {
		int share = w->poll_cost * 100 / wm_display_share;
		if (share > 1000) share = 1000;
		if (budget < share) budget = share;
	}
	return delay > budget ? delay : budget;
}

/* ------------------------------------------------------ direct drawing */

/* A full-screen Mac whose screen has the frame buffer's format can draw
 * into the frame buffer itself, with no copying (docs/desktop.md "Direct
 * drawing"). Offer it once wm.c has drawn nothing for a second; anything
 * wm.c draws takes the screen back first (screen_begin). */
static int direct_ready(Win *w, uint32_t now)
{
	return wm_direct_on && w == fullscreen && (w->flags & DESK_WF_RAW) &&
	       !(w->flags & (DESK_WF_RGB16 | DESK_WF_RGB32)) && !w->direct_refused &&
	       w->bw == wm_screen->w && w->bh == wm_screen->h && !w->content.x0 && !w->content.y0 &&
	       !overview && !private_panel && !startup && !magnified && open_menu < 0 &&
	       !popup.visible && tracking == TR_NONE && !motion.step && !energy.level &&
	       w->polls > 0 && !w->resume_page && !screen_nest && !w->phase && !w->shaded &&
	       (int32_t)(now - direct_quiet) >= 1000 && plat_direct_capable(w);
}

static void direct_end(void)
{
	Win *w = direct_win;
	if (!w) return;
	direct_win = NULL;
	w->direct = 0;
	w->direct_revokes++;
	plat_direct_revoke(w);
	/* On an 8-bit screen the buffer now holds exactly what is on the
	 * screen: drop the page bits from copying it back, or the next poll
	 * would copy it all over whatever is drawn now. Elsewhere the client
	 * repaints its window from its shadow screen and the poll brings the
	 * desktop's own copy of the screen up to date. */
	if (wm_direct_fb && w->dirty_pages && visible_pages(w, w->page_map) == -1)
		w->dirty_pages = NULL;	/* (-2, busy: the next poll asks again) */
	memset(w->page_map, 0, sizeof w->page_map);
	w->next_poll = 0;
	/* The screen holds the Mac's own indices, shown through its CLUT,
	 * which plat_direct_revoke has just replaced: repaint it through the
	 * translation table, outside whatever drawing called us. */
	if (w->direct_clut) {
		w->direct_clut = 0;
		direct_repaint = w;
	}
}

void wm_direct_stop(void)
{
	if (direct_win) direct_end();
}

void wm_direct_state(Win *w, int on, int reason)
{
	if (on) return;
	/* The client could not take it (another depth, no memory), or it
	 * stopped by itself (a depth switch: it may fit now). */
	if (direct_win == w) direct_end();
	w->direct_refused = reason != DESK_DIRECT_CHANGED;
}

/* A full-screen window becomes eligible: offer it the frame buffer.
 * Returns whether the window draws directly (do not poll it). */
static int direct_tick(Win *w, uint32_t now)
{
	if (direct_win) return direct_win == w;
	if (!direct_ready(w, now)) return 0;
	if (plat_direct_offer(w) < 0) {
		w->direct_refused = 1;
		return 0;
	}
	direct_win = w;
	w->direct = 1;
	w->direct_grants++;
	return 1;
}

static int timeout(uint32_t now);
int wm_timeout(uint32_t now)
{
	int level, d = energy_due(now, &level);
	if (energy.level == 2) return d;
	int t = timeout(now);
	if (waiting.on) {
		int w = (int)(waiting.next - now);
		if (w < 0) w = 0;
		if (t < 0 || w < t) t = w;
	}
	return d >= 0 && (t < 0 || d < t) ? d : t;
}
static int timeout(uint32_t now)
{
	if (private_panel) return 250;
	if (startup) {
		int left = startup_left(now), w = (int)(welcome.next - now);
		return welcome.on && !bluebox_drawn && w < left ? w < 0 ? 0 : w : left;
	}
	/* A Space covers the native menu clock and launch animation. Keep
	 * the existing ceiling and all input and guest display deadlines. */
	int t = 1000;
	if (!fullscreen) {
		t = (int)(clock_next - now);
		if (!clock_next || t < 0) t = 0;
	}
	if (overview && ov.direction) {
		int d = ov.next ? (int)(ov.next-now) : 0;
		if (d < t) t = d < 0 ? 0 : d;
	}
	if (motion.step) {
		int d = motion.next ? (int)(motion.wake - now) : 0;
		if (d < t) t = d < 0 ? 0 : d;
	}
	if (sliding && t > 16) t = 16;
	if (tracking == TR_CONTENT && spring_stage && spring_stage < SPRING_DONE) {
		int d = (int)(spring_due - now);
		if (d < t) t = d < 0 ? 0 : d;
	}
	if (tracking == TR_CONTENT && spring_stage && !finder_scroll && track_win && (track_win->flags & DESK_WF_FINDER)) {
		int d = (int)(drag_scroll_due - now);
		if (d < t) t = d < 0 ? 0 : d;
	}
	if (tracking == TR_CONTENT && context.id && context.flags) {
		int d = (int)(context.time + DOCK_HOLD_MS - now);
		if (d < t) t = d < 0 ? 0 : d;
	}
	if (tracking == TR_DOCK && !popup.visible && !popup.cancel) {
		int d = (int)(popup.deadline - now);
		if (d < t) t = d < 0 ? 0 : d;
	}
	if (page.held) {
		Menu *m = tracked_menu();
		if (m && can_page(m, m->hit)) {
			int d = (int)(page.due - now);
			if (d < t) t = d < 0 ? 0 : d;
		}
	}
	if (flash.left) {
		int d = (int)(flash.next - now);
		if (d < t) t = d < 0 ? 0 : d;
	}
	/* A hidden launch tile needs no timer wakeup. A visible splash still
	 * needs its independent refresh even during the pause between hops. */
	Win *launch = (fullscreen || overview) ? NULL : starting();
	if (launch && (launch->nrects || show_dock())) {
		int delay = frame_delay(now);
		if (delay < t) t = delay;
	}
	if (launches.n) {
		/* the next picture of the dialog, and once a second its expiry */
		int d = launch_dialog() ? lp_due(&launches, now) : -1;
		if (d < 0 || d > 1000) d = 1000;
		if (d < t) t = d;
	}
	/* An outline suspends polling until the next drag or animation event. */
	if (tracking == TR_DRAG || motion.step) return t;
	for (int i = 0; i < wm_nwins; i++) {
		Win *w = wm_wins[i];
		if (overview || (fullscreen && w != fullscreen) || w->shaded || !here(w) || w->phase || !(w->flags & DESK_WF_POLL))
			continue;
		int d = w->next_poll ? (int32_t)(w->next_poll - now) : 0;
		if (d < 0) d = 0;
		if (t < 0 || d < t) t = d;
	}
	return t;
}

/* The Opening dialog's clock: repaint what changed (the whole dialog, or
 * only the inside of its bar), and once a second drop the launches that
 * have ended without a window. Nothing to do between its steps. */
static void launch_tick(uint32_t now)
{
	launch_now = now;
	if (!launches.n && launches.drawn_token == -1) return;
	int gone = 0;
	if (launches.n && now - launch_expired >= 1000) {
		launch_expired = now;
		gone = lp_expire(&launches, now, plat_pid_alive);
	}
	if (!gone && !launch_dirty && (int)(now - launch_next) < 0) return;
	launch_dirty = 0;
	int bar_only, d = lp_due(&launches, now);
	launch_next = now + (d < 0 || d > 1000 ? 1000 : d);
	if (!lp_changed(&launches, now, &bar_only) && !gone) return;
	if (fullscreen || overview) return;
	Rect r = launch_rect();
	paint(bar_only && !gone ? rect_inset(lp_bar(r), 1) : r);
}

int wm_launch(const struct desk_launch *m, int with_icon, Win *mac, int finder)
{
	uint32_t now = launch_now = plat_now_ms();
	int changed = 0;
	if (m->stage == DESK_LS_BEGIN) {
		if (!finder) return 0;
		/* Opening an application that already shows a window brings
		 * it forward at once, with no dialog (its launcher also does
		 * it, a moment later). */
		char title[DESK_TITLE_LEN];
		snprintf(title, sizeof title, "%.*s", DESK_TITLE_LEN - 1, m->title);
		Win *running = NULL;
		for (int i = 0; i < wm_nwins && !running; i++)
			if (wm_wins[i]->phase == WM_VISIBLE && (wm_wins[i]->flags & DESK_WF_APP) &&
			    !strcmp(wm_wins[i]->title, title))
				running = wm_wins[i];
		if (running && here(running) && !running->minimized) wm_select(running);
		changed = lp_begin(&launches, m, with_icon, running != NULL, now) != NULL;
	} else
		changed = lp_message(&launches, m, mac ? mac->id : 0, now);
	if (!changed) return 0;
	/* The first picture goes out within this event's frame. */
	launch_dirty = 1;
	launch_tick(now);
	return 1;
}

void wm_tick(uint32_t now)
{
	event_now = now;
	shown_track();
	if (direct_repaint) {
		Win *w = direct_repaint;
		direct_repaint = NULL;
		if (w == fullscreen && !overview) full_paint(w->content);
		else wm_redraw_all();
	}
	int level;
	if (!energy_due(now, &level)) energy_set(level);
	if (energy.level == 2) return;
	if (waiting.on && (int)(now - waiting.next) >= 0) {
		waiting.frame++;
		waiting.next = now + WATCH_MS;
		wait_show();
	}
	if (private_panel) return;
	if (startup) {
		if (bl_active(&bluebox)) {
			if (bl_tick(&bluebox, now)) bluebox_changed();
			else bluebox_paint(now);
		}
		if (startup_left(now)) {
			if (bluebox_drawn) return;
			if (welcome.on && (int)(now - welcome.next) >= 0) {
				plat_present(startup_welcome(wm_screen, welcome.name, ++welcome.frame));
				welcome.next = now + WELCOME_MS;
			}
			return;
		}
		startup = 0;
		startup_cut = 0;
		plat_startup_palette(NULL);
		wm_redraw_all();
		cursor_draw();
		plat_present(cur_rect);
		if (bluebox_note[0]) {
			wm_note("Bluebox", bluebox_note, 360, 96, -1, -1);
			bluebox_note[0] = 0;
		}
		/* The new desktop opens from the middle of the screen. */
		if (welcome.on)
			motion_start(rect_make(wm_screen->w/2 - 20, wm_screen->h/2 - 15, 40, 30), screen_rect(), 0);
		welcome.on = 0;
	}
	if (tracking == TR_CONTENT && context.id && context.flags &&
	    (int)(now - context.time) >= DOCK_HOLD_MS) context_open();
	/* Folder windows scroll while a drag is held at their edge. The
	 * Finder decides from the position; the desktop only keeps time. */
	if (tracking == TR_CONTENT && spring_stage && !finder_scroll && (track_win->flags & DESK_WF_FINDER) &&
	    (int)(now - drag_scroll_due) >= 0) {
		drag_scroll_due = now + DRAG_SCROLL_MS;
		Win *t = window_at(wm_ptr_x, wm_ptr_y);
		if (t && t->cl == track_win->cl && (t->flags & DESK_WF_FINDER) && !(t->flags & DESK_WF_DESKTOP) &&
		    rect_contains(t->content, wm_ptr_x, wm_ptr_y))
			send_mouse(track_win, DESK_EV_MOUSE_MOVE, DESK_DRAG_SCROLL, now);
	}
	if (tracking == TR_CONTENT && spring_stage && spring_stage < SPRING_DONE &&
	    (int)(now - spring_due) >= 0) {
		int event = spring_events[spring_stage].code;
		if (!wm_effects && event == DESK_DRAG_BLINK) event = DESK_DRAG_OVER;
		send_mouse(track_win, DESK_EV_MOUSE_MOVE, event, now);
		spring_due = now + spring_events[spring_stage].delay;
		spring_stage++;
	}
	if (tracking == TR_DOCK && !popup.visible && !popup.cancel &&
	    (int)(now - popup.deadline) >= 0) dock_open();
	if (page.held && (int)(now - page.due) >= 0) {
		Menu *m = tracked_menu();
		if (m) turn_page(m, m->hit, now);
	}
	if (flash.left && (int)(now - flash.next) >= 0) flash_step(now);
	if (private_panel) return;
	ov_tick(now);
	if (motion.step && (!motion.next || (int)(now - motion.wake) >= 0)) {
		if (!motion.next) {
			/* A zoom that started as one picture of step N keeps the
			 * time of the steps before it: every zoom lasts the same. */
			motion.next = now + motion.step * FRAME_MS;
			motion.wake = zoom_wake(now);
		} else {
			/* Skip missed frames on slow displays without blocking input. */
			unsigned advance = 1 + (now - motion.next) / FRAME_MS;
			unsigned frames = advance * (motion.expand_id && !wm_effects ? 3 : 1);
			if (motion.step + frames >= ZOOM_STEPS + TRAIL) motion_finish();
			else {
				uint32_t t0 = plat_now_us();
				outline_hide();
				motion.step += frames;
				outline_show(rect_union(motion.from, motion.to));
				zoom_cost_us = plat_now_us() - t0;
				motion.next += advance * FRAME_MS;
				motion.wake = zoom_wake(now);
			}
		}
	}
	shown_track();	/* (a window has zoomed open, the overview has closed) */
	if (sliding) {
		Dock d;
		dock_layout(&d);
		Rect before = d.box;
		int done = slide_step(now);
		/* Only the Dock's columns change: its old and new positions. */
		Rect strip = rect_make(before.x0, wm_screen->h - DOCK_H, before.x1 - before.x0, DOCK_H);
		if (overview || fullscreen) sliding = slide_hiding = dock_slide = 0;
		else paint(done ? dock_area() : strip);
	}
	if (!fullscreen && (!clock_next || (int)(now - clock_next) >= 0) && update_menu_clock(now))
		paint(rect_make(0, 0, wm_screen->w, MENUBAR_H));
	launch_tick(now);
	Win *launch = (fullscreen || overview) ? NULL : starting();
	if (launch && !frame_delay(now)) {
		/* Follow the clock, not the frame count: a late frame skips
		 * ahead, so a busy machine bounces as often, only less smoothly. */
		if (launch->id != launch_id) {
			launch_id = launch->id;
			launch_t0 = now - launch_period();
		}
		unsigned period = launch_period(), frames = (now - launch_t0) / period;
		unsigned next = frames % (sizeof bounce / sizeof bounce[0]);
		next_frame = launch_t0 + (frames + 1) * period;
		int old = bounce[animation].rise, rise = bounce[next].rise;
		animation = next;
		launch_frames = frames;
		if (old != rise && show_dock()) {
			Dock d;
			dock_layout(&d);
			int size = launch_size(&d);
			int x = tile_center(&d,d.launch) - size/2;
			int high = old > rise ? old : rise, low = old > rise ? rise : old;
			int y = d.box.y1 - 7 - size - high;
			if (size > 0) paint_layers(rect_make(x,y,size,size+high-low),&d);
		}
		if (launch->nrects) paint(launch->rects[0]);
	}
	/* Don't compare against a drag outline, or charge a skipped poll
	 * against a scan in progress. Leave outstanding deadlines intact. */
	if (tracking == TR_DRAG || motion.step) return;
	/* Return to poll() between expensive scans so a pointer report need
	 * not wait for every visible Mac. An unserviced deadline stays due
	 * (zero timeout). Resume at its window ID to avoid starving the back
	 * of the list if the front Mac becomes due again in the meantime. */
	static int resume_id;
	int start = 0;
	if (resume_id) {
		for (int i = 0; i < wm_nwins; i++)
			if (wm_wins[i]->id == resume_id) { start = i; break; }
		resume_id = 0;
	}
	uint32_t spent_us = 0;
	for (int k = 0, i = start; k < wm_nwins; k++, i++) {
		if (i == wm_nwins) i = 0;
		Win *w = wm_wins[i];
		if (overview || (fullscreen && w != fullscreen) || w->shaded || !here(w) || w->phase || !(w->flags & DESK_WF_POLL) ||
		    (w->next_poll && (int32_t)(w->next_poll - now) > 0))
			continue;
		/* The Mac draws on the screen itself: nothing to copy. */
		if (w == fullscreen && direct_tick(w, now)) {
			w->next_poll = now + 500;
			continue;
		}
		/* Inside a window move or close: look again shortly */
		if (wm_app_hold(w, now)) {
			w->next_poll = now + 10;
			continue;
		}
		if (spent_us >= 8000) {
			resume_id = w->id;
			break;
		}
		uint32_t partial = w->resume_page ? w->partial_us : 0;
		uint32_t prior = w->poll_us;
		/* The Mac runs while we copy (on a 68k it can preempt us): a
		 * window call that began meanwhile may have painted its desktop
		 * into rows just copied inside the old shape. Hold, and let
		 * the call's shape repaint the whole window (wm_shape). */
		const volatile struct desk_wm_sync *sync = w->wm_sync;
		uint32_t shape0 = sync ? sync->shape : 0;
		poll_window(w, now);
		if (sync && (w->flags & DESK_WF_APP) && w != fullscreen && !w->hold_capped &&
		    (sync->busy || sync->shape != shape0)) {
			w->poll_raced = 1;
			w->poll_races++;
		}
		uint32_t elapsed = w->poll_us - prior;
		if (w->resume_page) {
			w->partial_us = partial + elapsed;
			w->next_poll = 0;
			resume_id = w->id;
			break;
		}
		/* Price the complete scan once. Earlier slices happened before
		 * this tick, so subtract their time from the remaining delay. */
		spent_us += elapsed;
		uint32_t cost_ms = (partial + elapsed + 999) / 1000;
		if (cost_ms > 500) cost_ms = 500;
		w->poll_cost = (3 * w->poll_cost + cost_ms + 2) / 4;
		uint32_t delay = poll_interval(w, now);
		uint32_t prior_ms = partial / 1000;
		delay = delay > prior_ms ? delay - prior_ms : 0;
		/* Always leave a guest tick after the scan. On slow video,
		 * preserve half the scan time for a favored Mac even during
		 * continuous motion, capped at three ticks for responsiveness. */
		uint32_t pause = 17;
		if (w->favor_foreground && cost_ms > 34)
			pause = cost_ms < 100 ? cost_ms / 2 : 50;
		uint32_t earliest = (spent_us + 999) / 1000 + pause;
		if (earliest > delay) delay = earliest;
		w->poll_earliest = now + earliest;
		w->poll_delay = delay;
		w->next_poll = now + delay;
	}
}

/* ------------------------------------------------------- server windows */

int wm_draw_text_block(Surface *s, int x, int y, int width, const char *text, uint8_t c)
{
	int y0 = y;
	const char *p = text;
	y += FONT_ASCENT + 2;
	while (*p) {
		/* one line: as many words as fit */
		int n = 0;
		while (p[n] && p[n] != '\n') {
			int e = n;
			while (p[e] == ' ') e++;
			while (p[e] && p[e] != ' ' && p[e] != '\n') e++;
			if (gfx_text_width_n(p, e, 0) > width) {
				/* Split an oversized path or identifier even on a narrow screen. */
				if (!n) {
					int hi = e;
					n = 1;
					while (hi - n > 1) {
						int mid = (hi + n) / 2;
						if (gfx_text_width_n(p, mid, 0) <= width) n = mid;
						else hi = mid;
					}
				}
				break;
			}
			n = e;
		}
		gfx_text_n(s, x, y, p, n, c, 0);
		p += n;
		while (*p == ' ') p++;
		if (*p == '\n') p++;
		y += FONT_HEIGHT;
	}
	return y - y0;
}

Win *wm_note(const char *title, const char *text, int w, int h, int x, int y)
{
	uint8_t *buf = malloc((size_t)w * h);
	if (!buf)
		return NULL;
	Surface s;
	surface_init(&s, buf, w, h, w);
	gfx_fill(&s, rect_make(0, 0, w, h), C_WHITE);
	wm_draw_text_block(&s, 10, 6, w - 20, text, C_BLACK);
	Win *win = wm_create(w, h, x, y, title, 0, buf, w, NULL, WK_NOTE);
	if (!win)
		free(buf);
	return win;
}

/* Replace a note window's text (redrawn in place) */
void wm_note_set_text(Win *w, const char *text)
{
	Surface s;
	surface_init(&s, w->buf, w->bw, w->bh, w->stride);
	gfx_fill(&s, rect_make(0, 0, w->bw, w->bh), C_WHITE);
	wm_draw_text_block(&s, 10, 6, w->bw - 20, text, C_BLACK);
	wm_damage(w, rect_make(0, 0, w->bw, w->bh));
}

void wm_free_server_window(Win *w)
{
	uint8_t *buf = w->buf;
	wm_destroy(w);
	free(buf);
}
