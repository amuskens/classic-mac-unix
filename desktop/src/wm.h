/*
 * wm.h - the desktop's window manager: menu bar, windows, painting, input
 * tracking. Platform-free: the server (server.c) and the host test harness
 * (test_render.c) supply the plat_* hooks.
 */
#ifndef DESK_WM_H
#define DESK_WM_H

#include <stddef.h>
#include "gfx.h"
#include "deskproto.h"
#include "deskdirty.h"

#define COPLAND_CREDIT "(C) 2026 Anders Muskens"
#define MENUBAR_H 20
#define TITLE_H 20		/* frame top to content top (border, 18-row bar, separator) */
#define MAX_WINDOWS 32

struct Client;

enum { WK_CLIENT, WK_NOTE, WK_ABOUT, WK_TCPIP, WK_DISPLAY, WK_AUDIO, WK_BOX, WK_REMOTE, WK_MISSION, WK_DOCK, WK_PREFS, WK_FILE };
enum { WM_VISIBLE, WM_STARTING, WM_CLOSING, WM_HIDDEN, WM_PRELOADING };
#define WM_BOOT_MAC 0x400 /* internal only, never accepted from a client */

/* A zoomable client window: DESK_WF_ZOOM, optionally DESK_WF_GROW, and at
 * most one of the Finder, Terminal and Expedition roles. Nothing else may
 * come with it: such a window keeps all its flags, so the list is closed. */
static inline int wm_zoom_flags(unsigned flags)
{
	unsigned role = flags & ~(unsigned)(DESK_WF_ZOOM | DESK_WF_GROW);
	return (flags & DESK_WF_ZOOM) &&
	       (!role || role == DESK_WF_FINDER || role == DESK_WF_TERMINAL || role == DESK_WF_BROWSER);
}

typedef struct Win {
	Rect origin; /* launch icon */
	int id;
	int kind;
	struct Client *cl;		/* NULL: the server's own window */
	char title[DESK_TITLE_LEN];
	Rect content;			/* on screen */
	uint8_t *buf;			/* content pixels (shared memfd for clients) */
	int stride, bw, bh;
	size_t buf_size;
	int space, shaded, zoomed, minimized;
	int exclusive, home_space; /* dedicated MacBox Space, and where to return */
	int pan_y;                 /* hidden top rows of a windowed full-size Mac */
	Rect normal;
	int phase;                    /* WM_VISIBLE, WM_STARTING, WM_CLOSING, WM_HIDDEN or WM_PRELOADING */
	int nrects;
	Rect rects[DESK_RECTS];       /* mapped QuickDraw window bounds */
	int flags;			/* DESK_WF_* */
	unsigned edit_mask;		/* DESK_EDIT_* for this window's current focus */
	struct desk_menu *app_menu[DESK_MENUS];	/* the client's own menus (NULL: none) */
	uint8_t lut[256];		/* client palette index -> desktop palette index */
	uint8_t guest_rgb[256][3];	/* the client's own colours (valid when !lut_identity) */
	int lut_identity;
	uint8_t keys[96];		/* evdev keys sent down to this window (bitmap) */
	int button_down;
	int app_pointer;       /* integrated Mac: 0 unknown, 1 tracking, -1 parked */
	/* polling (DESK_WF_POLL) */
	uint32_t next_poll, last_input, poll_earliest;
	uint32_t polls, poll_us, poll_rows;	/* totals, for About and the log */
	int poll_changed;			/* the last poll copied something */
	/* Optional collect-and-clear operation on the writer's shared mapping.
	 * Nonnegative = page count, -1 = disable, -2 = retry next poll. */
	int (*dirty_pages)(struct Win *, uint32_t *bits);
	/* A page collection clears the kernel hints. Preserve the unread
	 * suffix if mouse input interrupts a large copy. */
	uint32_t page_map[DESK_DIRTY_WORDS], last_motion;
	uint32_t partial_us;			/* time spent copying earlier slices */
	uint16_t resume_page, resume_count;
	uint32_t page_polls, clean_polls, direct_rows, next_audit;
	uint16_t poll_cost, poll_delay;
	uint8_t audit_phase, audit_slice, misses, quiet, small_change, favor_foreground;
	/* Quiet front Mac (wm.c): the Mac said it is busy (DESK_BUSY), the
	 * last complete polls that changed a quarter of the window or more,
	 * and whether the current interval is a quiet one; busy_ended is
	 * when the Mac last reached an idle point after a busy spell. */
	uint8_t mac_busy, big_changes, quiet_front;
	uint32_t busy_ended;
	uint32_t ev_keys, ev_buttons, ev_moves;	/* events sent to the client (stats) */
	/* Direct drawing (docs/desktop.md): the client has the frame buffer
	 * under its screen. direct_fd is the server's end of the pipe the
	 * client closes once it draws into its own buffer again. */
	int direct, direct_fd, direct_refused;
	int direct_clut;		/* the hardware CLUT holds guest_rgb while direct */
	uint32_t direct_grants, direct_revokes;
	/* Window moves and closes (docs/desktop.md): an app Mac's sync page
	 * (DESK_SYNC; NULL without one), the serial of its last shape, and
	 * the hold on polling while the Mac is inside a window call or its
	 * shape has not come yet (wm_app_hold) */
	const volatile struct desk_wm_sync *wm_sync;
	uint32_t shape_serial, hold_since;
	uint8_t holding, hold_capped;
	uint8_t poll_raced;		/* a poll overlapped a call's start: repaint on its shape */
	uint32_t holds, holds_capped, poll_races;	/* stats */
} Win;

/* menu commands */
enum { CMD_NONE, CMD_ABOUT, CMD_TERMINAL, CMD_CLOCK, CMD_README, CMD_MACOS,
       CMD_CLOSE, CMD_CLEANUP, CMD_RESTART, CMD_SHUTDOWN, CMD_SHOWCLIP,
       CMD_REMOTE, CMD_PROFILER, CMD_DISPLAY, CMD_BOX, CMD_TCPIP, CMD_CONTROLS, CMD_QUIT, CMD_AUDIO,
       CMD_SNAPSHOTS, CMD_USERS, CMD_SWITCH_USER, CMD_LOGOUT, CMD_LOCK, CMD_STARTUP_DISK, CMD_MISSION, CMD_DOCK,
       CMD_RECENT_APPS, CMD_RECENT_DOCS, /* Apple menu submenus */
       CMD_BROWSER, /* Expedition (docs/expedition.md) */
       CMD_NEW_BROWSER, /* File > New Window with an Expedition window in front: CMD_BROWSER (wm.c) */
       CMD_PREFS = 80 /* + PANEL_* (panels.h) */,
       CMD_WINDOW = 100 /* + item: the window list (handled in wm.c) */,
       CMD_RECENT = 300 /* + 32 * (1 for applications) + index (handled in wm.c) */,
       CMD_NATIVE = 1900 /* + index: a registered application in the Apple menu (appreg.h) */,
       CMD_APP = 2000 /* + menu * DESK_MENU_ITEMS + item: a native window's own menus (wm.c) */ };

extern Win *wm_wins[MAX_WINDOWS];	/* front to back */
extern int wm_nwins;
unsigned wm_click_ms(unsigned normal);
/* desk_prefs changed (DESK_PREFS_* groups): recolour and relabel chrome. */
void wm_prefs_changed(unsigned groups);
/* Row of a native Control Panels item (name without "..."), or -1. */
int wm_panel_row(const char *name);
extern Surface *wm_screen;
/* A tagged direct pixel is covered by the cursor/outline when its
 * indexed companion changes from WM_DIRECT to black or white. */
#define WM_DIRECT 254
/* The colour of each WM_DIRECT pixel of a 16, 24 or 32 bpp screen
 * (wm_truecolor is its depth, 0 on indexed screens). wm.c allocates the
 * plane when the first direct-colour window draws and frees it when the
 * last one goes: 0x8000 | RGB555 in wm_rgb16 at 16 bpp, 0x1000000 | RGB
 * in wm_rgb at 24 and 32. 0 is no colour. */
extern int wm_truecolor;
extern uint32_t *wm_rgb;
extern uint16_t *wm_rgb16;
static inline uint32_t wm_rgb555_to_rgb(unsigned c)
{
	uint32_t v = ((c & 0x7c00) << 9) | ((c & 0x3e0) << 6) | ((c & 31) << 3);
	return v | ((v >> 5) & 0x070707);
}
/* 0, or 0x1000000 | RGB, whichever plane holds it. */
static inline uint32_t wm_direct_rgb(size_t pos)
{
	if (wm_rgb) return wm_rgb[pos];
	if (wm_rgb16 && wm_rgb16[pos]) return 0x1000000 | wm_rgb555_to_rgb(wm_rgb16[pos]);
	return 0;
}
extern int wm_ptr_x, wm_ptr_y;

/* DOCK_OFF: no Dock at all; launches show the progress dialog. */
enum { DOCK_ALWAYS, DOCK_WINDOWS, DOCK_OVERLAP, DOCK_OFF };
int wm_dock_mode(void);
void wm_set_dock_mode(int mode);
void wm_pin(const struct desk_dock_item *item);
void dock_emblem(uint8_t *pixels);
Rect startup_welcome(Surface *s, const char *name, int frame);
void about_emblem(Surface *s, int left, int top);
void startup_draw(Surface *screen);
void startup_art_rows(const Surface *s, int *top, int *bottom);
/* The Bluebox at login (bluebox_login.h): the server started it with the
 * session (waiting_old: the last session's is still shutting down; then
 * wm_bluebox_spawned once it has been started). While wm_bluebox_waiting(),
 * the startup picture stays, with the steps, a bar and Skip under it. */
void wm_bluebox_begin(uint32_t now, uint32_t stall_ms, int waiting_old);
void wm_bluebox_spawned(uint32_t now);
int wm_bluebox_waiting(void);
/* Once after the wait has ended (ready, failed, skipped or cancelled):
 * returns 1, and *had_window says whether the Bluebox's window was up then */
int wm_bluebox_ended(int *had_window);
/* The server found that W is the Bluebox it started (its client descends
 * from the supervisor): its steps count for the wait */
void wm_bluebox_window(Win *w);
/* DESK_LAUNCH from a Mac's window W that is not an app Mac's */
void wm_bluebox_launch(Win *w, const struct desk_launch *m);
/* The supervisor the server started has exited (waitpid's status split up) */
void wm_bluebox_exited(int exited, int code, int sig);
/* End the wait without a note (a Bluebox that cannot be waited for) */
void wm_bluebox_cancel(void);
enum { MISSION_AUTO, MISSION_IMAGES, MISSION_BOXES, MISSION_INSTANT };
typedef struct {
	int style, frame_ms, cache_kib;
} MissionSettings;
#define MISSION_DEFAULTS ((MissionSettings){MISSION_AUTO, 26, 512})
extern MissionSettings wm_mission;
extern int wm_effects;
extern int wm_zoom_pacing; /* space a zoom's steps by what they cost; a minimise paints once (default on) */
extern int wm_dock_slide;	/* animate automatic Dock hiding (default on) */
extern int wm_space_outline; /* outline transitions on low-overhead images */
extern int wm_direct_fb; /* screen is a writable indexed framebuffer */
extern int wm_quiet_front; /* poll a busy front Mac with no input less often (default on) */
/* Unattended display share: at most this percentage of the time goes to
 * polling a front Mac that nobody has touched for 2 s (0: no limit
 * beyond the usual budget). docs/desktop.md "Unattended display share". */
#define WM_DISPLAY_SHARE 20
extern int wm_display_share;
/* Copy tracked pages of a windowed Mac to an 8-bit frame buffer without
 * reading video memory first, once a poll has more than a small
 * change (default on). docs/desktop.md "Write-only copies". */
extern int wm_write_only;
/* DESK_LAUNCH (launch_progress.h). mac: the sender's own starting app
 * window, for a Mac's stages; finder: the message came from the Finder's
 * desktop window (BEGIN, with its icon); else a helper's, by token. */
int wm_launch(const struct desk_launch *m, int with_icon, Win *mac, int finder);	/* 1: the dialog changed */
/* Whether the launcher with this pid still runs (server: /proc). */
int plat_pid_alive(uint32_t pid);
/* DESK_BUSY from the Mac that owns W. */
void wm_mac_busy(Win *w, int busy, uint32_t now);
int wm_fullscreen(const Win *w);
void wm_init(Surface *screen);
void wm_private_panel(void (*draw)(Surface *), Rect bounds);
void wm_private_update(void (*draw)(Surface *), Rect bounds, const Rect *parts, int n);
void wm_startup(Surface *screen, uint32_t now, int painted);
void wm_welcome(const char *name);	/* before wm_startup: greet NAME, with a moving bar */
void wm_wait_cursor(int on);	/* the pointer is a watch whose hand turns */
Win *wm_create(int w, int h, int x, int y, const char *title, int flags,
	       uint8_t *buf, int stride, struct Client *cl, int kind);
void wm_launch_space(Win *w); /* after replying to a verified DESK_WF_SPACE request */
void wm_shape(Win *w, const struct desk_shape *shape);
/* An app Mac's pixels do not go with its shape yet: do not copy them.
 * At most WM_HOLD_MS in a row (a Mac stuck inside a call still updates). */
#define WM_HOLD_MS 150
/* ... and at most WM_GAP_MS while the Mac waits after a call that emptied
 * its window list (desk_wm_sync.busy == DESK_WM_GAP; macbox waits 12 ticks,
 * or 60 for an installer, before it sends the empty shape) */
#define WM_GAP_MS 1500
int wm_app_hold(Win *w, uint32_t now);
void wm_destroy(Win *w);
/* DESK_MENU from a native client: set, change or (n = 0) remove one of its
 * window's own menus. Checked and cleaned here, so any bytes are safe. */
void wm_set_menu(Win *w, const struct desk_menu *m);
void wm_select(Win *w);
void wm_damage(Win *w, Rect r);		/* r in content coordinates */
void wm_set_title(Win *w, const char *title);
void wm_set_palette(Win *w, int first, int count, const uint8_t *rgb);
void wm_move(Win *w, int x, int y);	/* content origin */
Win *wm_find(int id);
Win *wm_front(void);
/* 1 if W is in front with its picture on the screen, and in *SINCE the
 * time (plat_now_ms) from which that has held without a break. 0 while W
 * still opens, behind another window, under the overview or a private
 * panel, or on a dark screen. */
int wm_shown_since(const Win *w, uint32_t *since);
Win *wm_active_mac(void);
int wm_audio_visible(Win *w);
void wm_redraw_all(void);

void wm_scroll(int lines, uint32_t now);
/* Batch only consecutive hover reports from one device read. Flush before
 * any other input, and before returning to the desktop event loop. */
typedef struct { int x, y, pending; uint32_t time; } WmMotion;
void wm_motion_report(WmMotion *m, int dx, int dy, uint32_t now);
void wm_motion_flush(WmMotion *m);
void wm_mouse_abs(int x, int y, uint32_t now);
void wm_context(Win *w, const struct desk_context *m);
void wm_drag_image(Win *w, const struct desk_drag_image *m);
void wm_button(int button, int down, uint32_t now);
void wm_key(int code, int value, int ch, int mods, uint32_t now);
#define WM_KEY_TAB 15		/* evdev KEY_TAB: Command-Tab switches windows */
/* The Application menu's order (Macs first, then the other windows, each
 * in the order they opened); *nmacs = how many are Macs */
int wm_switch_order(Win **out, int max, int *nmacs);
void wm_switch(int dir);		/* Command-Tab: +1 next, -1 previous */
int wm_timeout(uint32_t now);		/* ms until wm_tick() is due, -1 = never */
int wm_energy_level(void);		/* 0 on, 1 dimmed, 2 off */
/* The menu-bar clock wakes desk once a minute, WALL's ms to the next
 * minute; wm_clock_set() after the clock was set reads it again now. */
struct timespec;
unsigned wm_clock_wait_ms(const struct timespec *wall);
void wm_clock_set(void);
void wm_tick(uint32_t now);

/* A server-owned window showing wrapped text. */
Win *wm_note(const char *title, const char *text, int w, int h, int x, int y);
void wm_free_server_window(Win *w);
void wm_note_set_text(Win *w, const char *text);
/* Render wrapped text into a surface; returns the height used. */
int wm_draw_text_block(Surface *s, int x, int y, int width, const char *text, uint8_t c);

/* provided by the platform */
void plat_event(Win *w, struct desk_event *ev);
/* Server-local hooks. Zero means the client is not a user application.
 * The PID groups windows for display only. Signal the socket peer. */
int plat_app_pid(const Win *w);
int plat_force_quit(const Win *w);
void plat_command(int cmd);
/* The registered applications the Apple menu lists (appreg_list), read as
 * the menu opens. CMD_NATIVE + k picks names[k] of the last such call. */
int plat_apps(char names[][32], int max);
int plat_copy_text(const char *text, size_t n);
const uint8_t *plat_paste_text(size_t *n);
void wm_panel_item(const struct desk_apple_item *item);
/* DESK_RECENT_ITEM from the desktop Finder: the Recent submenus. */
void wm_recent_item(const struct desk_recent_item *item);
void wm_open_panel(const char *name);
void plat_panel_open(const char *name);
void plat_present(Rect r);
/* Direct drawing (docs/desktop.md "Direct drawing"). capable: the frame
 * buffer has a format a full-screen window of this size could draw into
 * directly, and nothing else needs to see the screen. offer: send the
 * offer (0) or fail (-1). revoke: take the screen back and wait until the
 * client draws into its own buffer again (bounded). */
int plat_direct_capable(const Win *w);
int plat_direct_offer(Win *w);
void plat_direct_revoke(Win *w);
/* DESK_DIRECT_STATE from the client (on, DESK_DIRECT_* reason) */
void wm_direct_state(Win *w, int on, int reason);
/* Take the screen back from a directly drawing window, if there is one,
 * before drawing on the screen without wm.c (the platform's own repaint). */
void wm_direct_stop(void);
extern int wm_direct_on;	/* direct drawing allowed (/etc/desk/direct-fb, off by default) */
/* Energy Saver: 0 normal, 1 dim, 2 off. The platform keeps the screen
 * dark until it is called with 0, then wm presents the whole screen. */
void plat_energy(int level);
int plat_startup_palette(const uint8_t (*rgb)[3]);
uint32_t plat_now_us(void);
uint32_t plat_now_ms(void);
int plat_mouse_pending(void);

#endif
