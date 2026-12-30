/*
 * deskproto.h - the desktop's client protocol (docs/desktop.md, "Protocol").
 *
 * Transport: an AF_UNIX SOCK_SEQPACKET socket (default /run/desk/socket,
 * environment DESK_SOCKET). One message per packet; every message starts with
 * struct desk_hdr. Window pixels never go through the socket: the server
 * creates each window's buffer as a sealed memfd (it cannot be shrunk, so a
 * client cannot make the server fault) and passes the descriptor with
 * SCM_RIGHTS in the DESK_WINDOW reply. The client draws into it and sends
 * DESK_DAMAGE; or, with DESK_WF_POLL, the server looks for changes itself
 * (a Mac draws with QuickDraw and does not say where).
 *
 * Pixels are 8-bit indices into the desktop palette (gfx.c), unless the
 * client sends DESK_PALETTE for the window: then they are indices into that
 * palette and the server translates. Raw Mac windows may instead specify
 * DESK_WF_RGB16 or DESK_WF_RGB32. All strides are in bytes.
 *
 * Shared by the desktop (C) and macbox (C++): plain fixed-size structs.
 */
#ifndef DESK_PROTO_H
#define DESK_PROTO_H

#include <stddef.h>
#include <stdint.h>
#include "../../macbox/sf_layout.h"

/* 2: desk_shape carries a serial; DESK_SYNC_WANT and DESK_SYNC (macbox and
 * the desktop are built and shipped together; nothing checks the number) */
#define DESK_PROTO_VERSION 2
#define DESK_SOCKET_DEFAULT "/run/desk/socket"
#define DESK_MAX_MSG 1024
#define DESK_TITLE_LEN 48

enum {
	/* client -> server */
	DESK_HELLO = 1,		/* desk_hello */
	DESK_NEW_WINDOW,	/* desk_new_window; reply DESK_WINDOW (+fd) or DESK_ERROR */
	DESK_DAMAGE,		/* desk_damage */
	DESK_TITLE,		/* desk_title */
	DESK_DESTROY,		/* desk_hdr */
	DESK_PALETTE,		/* desk_palette */
	DESK_SELECT,		/* desk_hdr: bring the window to the front */
	DESK_CLIP_SET,		/* desk_clip: set the session clipboard (rules: clip.c) */
	DESK_CLIP_GET,		/* desk_hdr: reply DESK_CLIP or DESK_ERROR (not for Macs) */
	DESK_CLIP_WANT,		/* desk_hdr: send me the clipboard when my window comes to the front */
	DESK_OPEN,		/* desk_open: open a document in an app Mac (rules: route.c); DESK_ERROR if refused */
	DESK_SHAPE,		/* desk_shape: visible regions of an app Mac */
	DESK_APPLE_ITEM, /* retired, keep message numbers stable */
	DESK_PANEL_ITEM, /* same layout, for Control Panels */
	DESK_PANEL_OPEN, /* desktop Finder requests an installed control panel */
	DESK_DOCK_ITEM, /* Finder pin, empty name starts a new list */
	DESK_PREVIEW, /* desk_shape: noninteractive startup splash */
	DESK_BOX_ROUTE,
	DESK_BOX_SETTINGS, /* request the per-app editor */
	DESK_PCM, /* a block of audio in either direction */
	DESK_DOCK_PIN, /* user-added launcher, same payload as DESK_DOCK_ITEM */
	DESK_CONTEXT, /* Finder selection for the current press */
	DESK_EDIT, /* desk_edit_state: available actions for one native window */
	DESK_DRAG_IMAGE, /* desk_drag_image: Finder outlines for the current press */
	DESK_RECENT_ITEM, /* desk_recent_item: the desktop Finder's recent items, for the Apple menu */
	DESK_FILE_ASK,		/* desk_file_ask: a Mac application's Open or Save dialog (filedialog.c) */
	DESK_FILE_CANCEL,	/* desk_file_ask (only h, id): the Mac gave up on that dialog */
	DESK_BUSY,		/* desk_busy: a polled Mac is busy (no idle point for 500 ms) or idle again */
	DESK_DIRECT_STATE,	/* desk_direct: the client's direct drawing state (see DESK_DIRECT) */
	DESK_FILE_LAYOUT,	/* desk_file_layout: an application's customised dialog, before its
				 * DESK_FILE_ASK (same id) and again whenever its items change */
	DESK_SYNC_WANT,		/* desk_hdr: an app Mac asks for its window's sync page (DESK_SYNC) */
	DESK_RESTRICT,		/* desk_hdr: from now on this connection has one plain window and the
				 * clipboard, and nothing else (rules: restrict.h). There is no way back. */
	DESK_MENU,		/* desk_menu: one of a native window's own menus, after Edit */
	DESK_LAUNCH,		/* desk_launch: how an application's launch is going, for the
				 * Opening dialog (launch_progress.h) */
	/* server -> client */
	DESK_WELCOME = 64,	/* desk_welcome */
	DESK_WINDOW,		/* desk_window, with the buffer fd */
	DESK_ERROR,		/* desk_error */
	DESK_EVENT,		/* desk_event */
	DESK_CLIP,		/* desk_clip: the session clipboard */
	DESK_PREFS,		/* desk_prefs: session preferences, after WELCOME and on every change */
	DESK_FILE_ANSWER,	/* desk_file_answer: the user's choice in a native Open or Save dialog */
	DESK_DIRECT,		/* desk_direct (+ two fds when on): draw straight into the frame buffer, or stop */
	DESK_FILE_HIT,		/* desk_file_hit: the dialog opened, or the user used one of the application's items */
	DESK_SYNC,		/* desk_hdr + the fd of a page holding a struct desk_wm_sync */
};

/* window flags */
#define DESK_WF_GROW 0x2000 /* zoomable client draws a lower-right resize box */
#define DESK_GROW_SIZE 15
/* Mouse move codes during a Finder drag, addressed to the captured source.
 * value is the same-connection destination id, x/y are relative to it. */
enum { DESK_DRAG_LEAVE, DESK_DRAG_OVER, DESK_DRAG_RAISE, DESK_DRAG_BLINK, DESK_DRAG_OPEN,
       DESK_DRAG_SCROLL /* every 100 ms over a folder window: scroll if at an edge */ };
#define DESK_WF_TERMINAL 0x1000 /* supports text clipboard menu commands */
#define DESK_WF_ZOOM 0x800 /* indexed client accepts DESK_EV_RESIZE */
#define DESK_WF_POLL	0x01	/* server polls the buffer for changes (no damage messages) */
#define DESK_WF_RAW	0x02	/* raw input: evdev key codes, absolute pointer while active; no desktop cursor over it */
#define DESK_WF_NOCLOSE	0x04	/* no close box */

#define DESK_WF_FINDER 0x10 /* receives Finder menu commands and drop targets */
#define DESK_WF_DESKTOP 0x20 /* fixed, frameless background */
#define DESK_WF_RGB16 0x40 /* raw Mac RGB555, native byte order */
#define DESK_WF_RGB32 0x80 /* raw Mac xRGB8888 */
#define DESK_WF_PRELOAD 0x4000 /* hidden snapshot worker */
#define DESK_WF_SPACE 0x8000 /* verified full-system Mac starts in a new Space */
#define DESK_WF_PREPARE 0x100
#define DESK_WF_RESTORE 0x200
#define DESK_WF_APP 0x08       /* app Mac, invisible until the first shape */
#define DESK_WF_FBSTRIDE 0x10000 /* request only: a screen-sized 8-bit raw window gets the
				  * frame buffer's stride, so that it can draw there directly */
#define DESK_WF_BROWSER 0x20000 /* an Expedition window: it belongs to the Dock's Expedition
				 * tile, whatever page title it shows */
/* 0x400 is WM_BOOT_MAC (wm.h), which the server sets itself. */

#define DESK_DOCK_TRASH 0xffff
#define DESK_DOCK_CONTEXT 1 /* value: reveal a pin or confirm emptying Trash */
#define DESK_DOCK_UNPIN 2
#define DESK_DOCK_BLUEBOX 3	/* open the pin in the Bluebox, this time only */
#define DESK_DOCK_PRIVATE 4	/* ... in a MacBox of its own */
#define DESK_DROP_TRASH (-1)
#define DESK_DROP_DOCK (-2) /* ch: 1 + the Finder pin under the pointer, or 0 */
#define DESK_DROP_CONTEXT (-3)
#define DESK_CANCEL (-4) /* synthetic mouse-up on focus loss */

/* event kinds */
enum {
	DESK_EV_MOUSE_DOWN = 1,	/* x, y in content coordinates; code = button (0 left) */
	DESK_EV_MOUSE_UP, /* Finder: value = drop window ID, DESK_DROP_* or 0, x/y relative to target */
	DESK_EV_MOUSE_MOVE,	/* while a button is held in the content, or always for RAW windows */
	DESK_EV_KEY,		/* code = evdev key code, value 1 down 0 up 2 repeat, ch = ASCII or 0 */
	DESK_EV_ACTIVATE,	/* the window became the front window */
	DESK_EV_DEACTIVATE,
	DESK_EV_CLOSE, /* close window */
	DESK_EV_DOCK, /* code is the Finder pin index or DESK_DOCK_TRASH */
	DESK_EV_MENU, /* code from finder.h */
	DESK_EV_RESIZE, /* new content width and height in x and y */
	DESK_EV_END_SESSION, /* ask the hidden console to perform a normal Mac shutdown */
	DESK_EV_SCROLL, /* x/y in content coordinates, value = rows down */
	DESK_EV_APPEARANCE, /* deskc.c received DESK_PREFS: repaint. code = DESK_PREFS_* changed groups */
};

/* modifier bits in desk_event.mods */
#define DESK_MOD_SHIFT	1
#define DESK_MOD_CTRL	2
#define DESK_MOD_ALT	4	/* Option */
#define DESK_MOD_META	8	/* Command */

struct desk_hdr {
	uint16_t type;
	uint16_t len;		/* whole message, including this header */
	uint32_t win;		/* window id, or 0 */
};

struct desk_context {
	struct desk_hdr h;
	uint32_t time_ms, flags;
};

/* The window manager owns the labels, order and keyboard equivalents.
 * A client advertises only the actions valid for its current selection. */
enum {
	DESK_EDIT_UNDO = 1, DESK_EDIT_CUT = 2, DESK_EDIT_COPY = 4,
	DESK_EDIT_PASTE = 8, DESK_EDIT_CLEAR = 16, DESK_EDIT_ALL = 32
};
/* The Finder describes what a drag from the current press would carry:
 * icon and name rectangles in content coordinates, at most
 * DESK_DRAG_RECTS. The server draws them as dotted outlines that follow
 * the pointer (System 7). flags: DESK_DRAGF_* */
#define DESK_DRAG_RECTS 12
#define DESK_DRAGF_MORE 1 /* the selection had more items than rectangles */
struct desk_drag_image {
	struct desk_hdr h;
	int16_t count, flags;
	int16_t r[DESK_DRAG_RECTS][4]; /* x0, y0, x1, y1 */
};

struct desk_edit_state {
	struct desk_hdr h;
	uint32_t mask;
};

/*
 * A native window's own menus (docs/sdk.md), shown after Edit while the
 * window is in front. Send one desk_menu per menu, again whenever an item
 * changes, and with n = 0 to remove it. A pick arrives as DESK_EV_MENU
 * with code DESK_MENU_APP + the item's cmd. key: Command and that letter
 * or digit (upper case). The desktop ignores the keys of its own commands
 * (DESK_MENU_RESERVED), and the menus of Finder windows and Macs.
 * A menu titled "File" is not a title of its own: its items go at the top
 * of the desktop's File menu, above Close Window and Quit. An item with
 * DESK_MI_ABOUT goes at the top of the Apple menu instead of in its menu
 * (an older desktop shows it where it was sent). docs/sdk.md, "Menus".
 */
#define DESK_MENUS 3
#define DESK_MENU_ITEMS 20
#define DESK_MENU_LABEL 32
#define DESK_MENU_TITLE 16
#define DESK_MENU_APP 0x4000
#define DESK_MENU_RESERVED "QWZXCVA"
enum { DESK_MI_ENABLED = 1, DESK_MI_CHECKED = 2, DESK_MI_ABOUT = 4 };
struct desk_menu_item {
	char label[DESK_MENU_LABEL];	/* MacRoman; "-" is a separator line */
	uint16_t cmd;			/* 0 .. DESK_MENU_APP - 1 */
	uint8_t key, flags;		/* DESK_MI_* */
};
struct desk_menu {
	struct desk_hdr h;
	uint8_t index, n;		/* 0 .. DESK_MENUS - 1; items in use */
	char title[DESK_MENU_TITLE];
	uint16_t reserved;
	struct desk_menu_item items[DESK_MENU_ITEMS];
};

/* Unsigned 8-bit mono at 22050 Hz. Capture is requested only during
 * an active read. The server independently checks focus and permission. */
#define DESK_FRAMES 368
struct desk_pcm {
	struct desk_hdr h;
	uint16_t frames, capture;
	uint8_t samples[DESK_FRAMES];
};

/* Half-open rectangles in the shared screen. A zero count leaves the
 * application's menu available with no documents open. */
#define DESK_RECTS 32
struct desk_rect { int16_t left, top, right, bottom; };
struct desk_shape {
	struct desk_hdr h;
	uint16_t count, closing;
	struct desk_rect rects[DESK_RECTS];
	uint32_t serial;	/* counts the shapes the client sent (desk_wm_sync.shape) */
};

/* Window moves and closes (docs/desktop.md, "Window moves and closes").
 * An app Mac moves, closes and reorders its windows itself, and its screen
 * shows the result (the old place painted with the Mac's desktop) before
 * the desktop has the new shape. The page DESK_SYNC hands over (one page,
 * a sealed memfd the server maps read-only and the client writes) says
 * when pixels and shape belong together:
 *   busy   nonzero while the Mac is inside a Window Manager call that
 *          moves, sizes, shows, hides, reorders or closes windows
 *          (macbox/basilisk/wm_sync_macbox.cpp); DESK_WM_GAP after such
 *          a call emptied the application's window list, while the client
 *          waits to see whether its next window comes before it sends the
 *          empty shape (an installer closing one dialog and opening the
 *          next, which NewWindow and GetNewDialog do not announce);
 *   shape  the serial of the last desk_shape the client sent, written
 *          before it is sent.
 * The server does not copy the window's pixels while busy is set or its
 * last shape's serial is not shape (at most WM_HOLD_MS in a row, or
 * WM_GAP_MS when busy is DESK_WM_GAP). */
#define DESK_WM_GAP 2
struct desk_wm_sync {
	uint32_t busy;
	uint32_t shape;
};

/* Sent only when the state changes. busy = 1: Mac OS has not reached an
 * idle point (SynchIdleTime) for half a second; 0: it has again. desk may
 * then poll a front window that has no input less often (wm.c, "quiet
 * front Mac"). */
struct desk_busy {
	struct desk_hdr h;
	uint32_t busy;
};

/*
 * Launch progress (docs/desktop.md, "The Opening dialog"). The Finder sends
 * DESK_LS_BEGIN from its desktop window as soon as the user opens an
 * application, with a new token, the launcher's pid and the icon, and
 * starts the launcher with DESK_LAUNCH=TOKEN in its environment. The
 * launch helpers (`desk launch-progress`, as the session's user or root)
 * send the stages before the Mac starts, with that token. A Mac sends its
 * own stages with token 0 and its window in h.win. The dialog closes when
 * the Mac's first window appears, or after DESK_LS_END or DESK_LS_FAIL.
 * Only DESK_LS_BEGIN carries the icon: shorter messages end at pixels.
 * The Bluebox (a Mac window without a close box, not an app Mac) sends the
 * same DESK_LS_BOOT milestones with token 0, then DESK_LS_READY once it can
 * take applications: desk's login screen waits for that (bluebox_login.h).
 */
enum {
	DESK_LS_BEGIN = 1,	/* the user opened the application (Finder only) */
	DESK_LS_COPY,		/* copying it to the Mac disk: done/total bytes */
	DESK_LS_START,		/* starting its Mac (macbox-app, macbox-local) */
	DESK_LS_BOOT,		/* Mac OS starting: done/total milestones (DESK_BOOT_*) */
	DESK_LS_SNAPSHOT,	/* first launch: writing the snapshot, done/total pages */
	DESK_LS_READY,		/* the application is running; its window is next */
	DESK_LS_FAIL,		/* the launch failed: text says why (empty: another alert does) */
	DESK_LS_END,		/* the launch handed over (another Mac, a running copy) */
};
/* DESK_LS_BOOT milestones, out of DESK_BOOT_STEPS */
enum { DESK_BOOT_ROM = 1, DESK_BOOT_SYSTEM, DESK_BOOT_APP, DESK_BOOT_RUNNING, DESK_BOOT_STEPS = DESK_BOOT_RUNNING };
#define DESK_LF_ICON 1		/* BEGIN: pixels and mask hold the application's icon */
#define DESK_LAUNCH_TEXT 80
struct desk_launch {
	struct desk_hdr h;
	uint32_t token;		/* 0 from a Mac */
	uint32_t pid;		/* BEGIN: the launcher */
	uint16_t stage;		/* DESK_LS_* */
	uint16_t flags;		/* DESK_LF_* */
	uint32_t done, total;	/* progress within the stage; total 0: not known */
	char title[DESK_TITLE_LEN];	/* BEGIN: the application's name */
	char text[DESK_LAUNCH_TEXT];	/* FAIL: the reason (MacRoman, one or two lines) */
	uint8_t pixels[32*32], mask[32*32/8];	/* BEGIN with DESK_LF_ICON, as desk_dock_item */
};
#define DESK_LAUNCH_SHORT ((uint16_t)offsetof(struct desk_launch, pixels))

struct desk_hello {
	struct desk_hdr h;
	uint32_t version;
	char name[32];
};

struct desk_apple_item {
	struct desk_hdr h;
	char name[DESK_TITLE_LEN]; /* single HFS leaf, MacRoman */
	uint8_t pixels[256], mask[32];
};

/* Apple Menu Options. A CLEAR starts a new list with its generation;
 * items follow newest first. A pick comes back to the desktop Finder as
 * DESK_EV_MENU F_OPEN_RECENT, value = generation << 16 | app << 8 | index. */
enum { DESK_RECENT_DOC, DESK_RECENT_APP, DESK_RECENT_CLEAR = 0xffff };
struct desk_recent_item {
	struct desk_hdr h;
	uint16_t kind, generation;
	char name[DESK_TITLE_LEN];	/* the alias's name */
};

/* The Dock uses the large System 7 family, independently of menu icons. */
struct desk_dock_item {
	struct desk_hdr h;
	char name[DESK_TITLE_LEN];
	uint8_t pixels[32*32], mask[32*32/8];
	uint32_t flags;	/* DESK_PIN_* */
};
#define DESK_PIN_ROUTE 1	/* a Mac application that can run in the Bluebox or its own MacBox */

/* In DESK_BOX_SETTINGS, shareable is 0 for a shortcut to a private disk,
 * BOX_SHARE_YES, or BOX_SHARE_STAGED for an application outside the Mac
 * folder: it runs from a staged copy (desk-import), which keeps its own
 * MacBox unless saved otherwise, whatever this Mac's default. */
enum { BOX_SHARE_NO, BOX_SHARE_YES, BOX_SHARE_STAGED };
struct desk_box_settings {
	struct desk_hdr h;
	char key[20], name[DESK_TITLE_LEN];
	uint16_t legacy_ram, shareable, preferred_mb, minimum_mb;
};
/* In DESK_BOX_ROUTE, shareable says where this one launch runs instead of
 * the saved setting: 0 as saved (else this Mac's default for the key),
 * BOX_ROUTE_BLUEBOX, BOX_ROUTE_PRIVATE, or BOX_ROUTE_SAVED_ONLY as saved
 * without the Mac's default (a staged copy). */
enum { BOX_ROUTE_SAVED, BOX_ROUTE_BLUEBOX, BOX_ROUTE_PRIVATE, BOX_ROUTE_SAVED_ONLY };

struct desk_welcome {
	struct desk_hdr h;
	uint32_t version;
	uint16_t screen_w, screen_h;
	uint16_t depth;		/* session depth for new Mac screens */
	uint16_t menubar_h;
	uint16_t screen_bits;	/* physical desktop, independent of Mac screen depth */
	uint16_t screen_gray;	/* monochrome hardware or requested grayscale output */
	uint16_t no_sound_out;	/* no speaker and no audio bridge: a Mac's sound is not heard
				 * (zero from a desktop that predates the field) */
};

struct desk_new_window {
	struct desk_hdr h;
	int16_t x, y;		/* content origin on screen; -1, -1 = let the server place it */
	uint16_t w, h_;		/* content size */
	uint32_t flags;
	char title[DESK_TITLE_LEN];
};

struct desk_window {
	struct desk_hdr h;	/* h.win = the new window's id */
	uint16_t w, h_;
	uint32_t stride;	/* bytes per row of the buffer */
	uint32_t size;		/* bytes to mmap */
	/* Where pixel 0,0 of a 1-bit frame buffer lies in its page (the
	 * SE/30's is at 0x40): a client that keeps a shadow screen puts its
	 * own there, so that it can draw directly. 0 otherwise. */
	uint16_t fb_page_offset;
	uint16_t reserved;
};

struct desk_error {
	struct desk_hdr h;
	uint32_t code;		/* errno value */
	char msg[60];
};

struct desk_damage {
	struct desk_hdr h;
	int16_t x, y;
	uint16_t w, h_;
};

struct desk_title {
	struct desk_hdr h;
	char title[DESK_TITLE_LEN];
};

struct desk_palette {
	struct desk_hdr h;
	uint16_t first, count;	/* entries first .. first+count-1 */
	uint8_t rgb[256 * 3];
};

/*
 * Direct drawing (docs/desktop.md, "Direct drawing"). The server offers a
 * full-screen Mac the frame buffer itself: DESK_DIRECT with on = 1 carries
 * two descriptors, the frame buffer and the write end of a pipe. If the
 * client's current screen has exactly this format (bpp, stride, w, h_,
 * and pixel 0,0 at byte offset in its page, as in the frame buffer's
 * mapping from 0), it maps the frame buffer over its screen, copies its picture there and keeps the
 * pipe open. Otherwise it closes the pipe at once and answers
 * DESK_DIRECT_STATE with on = 0 and reason DESK_DIRECT_FORMAT.
 *
 * DESK_DIRECT with on = 0 (no descriptors) takes the screen back: the
 * client copies the picture into its window buffer (or shadow screen),
 * maps that again, and only then closes the pipe. The server waits for
 * the pipe to close before it draws on the screen again.
 *
 * The client also sends DESK_DIRECT_STATE with on = 0 and reason
 * DESK_DIRECT_CHANGED when its screen format changes (a depth switch),
 * after it has stopped drawing directly: the server may offer again.
 */
enum { DESK_DIRECT_OK, DESK_DIRECT_FORMAT, DESK_DIRECT_CHANGED, DESK_DIRECT_FAILED };
struct desk_direct {
	struct desk_hdr h;
	uint16_t on;
	uint16_t bpp;		/* bits per pixel: 1 or 8 */
	uint32_t stride;	/* bytes per row */
	uint16_t w, h_;		/* pixels */
	uint32_t offset;	/* pixel 0,0 in the mapping's first page (< 4096) */
	uint32_t serial;	/* the server's; the state message echoes it */
	uint16_t reason;	/* DESK_DIRECT_STATE: DESK_DIRECT_* */
	uint16_t reserved;
};

struct desk_event {
	struct desk_hdr h;
	uint16_t kind;
	int16_t x, y;
	uint16_t code;
	int32_t value;
	uint16_t ch;
	uint16_t mods;
	uint32_t time_ms;
};

/*
 * Session preferences from the native Control Panels (prefs.h names the
 * slots of v[]). Unknown trailing slots are zero; slots are never reused.
 * label[] holds the seven Finder label names, NUL-terminated MacRoman.
 */
#define DESK_PREF_SLOTS 64
#define DESK_LABELS 7
#define DESK_LABEL_LEN 16
enum {
	DESK_PREFS_APPEARANCE = 1, DESK_PREFS_GENERAL = 2, DESK_PREFS_CLOCK = 4,
	DESK_PREFS_KEYBOARD = 8, DESK_PREFS_MOUSE = 16, DESK_PREFS_LABELS = 32,
	DESK_PREFS_VIEWS = 64, DESK_PREFS_ENERGY = 128, DESK_PREFS_REGION = 256,
	DESK_PREFS_APPLE_MENU = 512, DESK_PREFS_SOUND = 1024
};
struct desk_prefs {
	struct desk_hdr h;
	uint16_t changed;	/* DESK_PREFS_* bits, all bits in the first message */
	uint16_t reserved;
	uint8_t v[DESK_PREF_SLOTS];
	char label[DESK_LABELS][DESK_LABEL_LEN];
};

/*
 * The session clipboard (docs/desktop.md, "Clipboard"). One message holds
 * every flavour: struct desk_clip, then `count` times a struct desk_flavor
 * followed by its data, padded to a multiple of 4. Flavours are classic Mac
 * scrap types: 'TEXT' (MacRoman, CR line ends), 'styl', 'PICT'; each at most
 * once. h.len is the whole message, at most DESK_CLIP_MSG_MAX (h.len is 16
 * bits). count 0 empties the clipboard.
 */
#define DESK_CLIP_MSG_MAX	65532
#define DESK_CLIP_FLAVORS	4
#define DESK_FOURCC(a, b, c, d)	((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))
#define DESK_CLIP_TEXT		DESK_FOURCC('T', 'E', 'X', 'T')
#define DESK_CLIP_STYL		DESK_FOURCC('s', 't', 'y', 'l')
#define DESK_CLIP_PICT		DESK_FOURCC('P', 'I', 'C', 'T')

struct desk_clip {
	struct desk_hdr h;
	uint32_t gen;		/* server -> client: the clipboard's generation */
	uint16_t count;		/* flavours that follow */
	uint16_t flags;		/* 0 */
};

struct desk_flavor {
	uint32_t type;
	uint32_t len;		/* data bytes (without the padding) */
};

/*
 * Opening a document in an app Mac (docs/app-macs.md section 6): a Mac or
 * the Linux Finder asks the desktop to open the file PATH with the application APP,
 * an app Mac profile in /etc/macbox/apps. The desktop checks the request
 * (route.c) and runs `desk-app --open APP PATH [N]` as the session's user;
 * N is the launch of APP whose window is nearest the front, if any.
 */
#define DESK_OPEN_PATH	960	/* path bytes, with the NUL */
#define DESK_APP_LEN	16	/* an app Mac profile's name, with the NUL */

struct desk_open {
	struct desk_hdr h;
	char app[DESK_APP_LEN];	/* profile name: [A-Za-z0-9_-], at most 15, not starting with - */
	char path[DESK_OPEN_PATH];	/* absolute Linux path, in the session user's home */
};


/*
 * Native Standard File (docs/native-file-dialogs.md). A Mac application
 * calls StandardGetFile, StandardPutFile, SFGetFile or SFPutFile; macbox
 * asks the desktop instead of drawing the Mac dialog. The desktop shows its
 * own dialog over the Mac's window (h.win), limited to the Mac's shared
 * folder, which it reads from the record root wrote before the Mac started
 * (/run/macbox/UID/INSTANCE/toolbox.share), never from this message. It
 * reads folders as the session's user. The answer names a path relative to
 * that folder; macbox turns it into the Mac's file reference.
 *
 * Strings are MacRoman, NUL-terminated. dir is a start folder relative to
 * the shared folder (Linux names, '/' between them), or empty.
 */
#define DESK_FILE_TYPES	4
#define DESK_FILE_REL	512	/* relative path bytes, with the NUL */
enum { DESK_FILE_OPEN, DESK_FILE_SAVE,
       /* The Mac looks into a place it has not been given, named in
	* `name` (docs/volume-grants.md). The desktop asks the user; the
	* answer is DESK_FILE_OK once the place is mounted. */
       DESK_FILE_PLACE };
/* desk_file_answer.status */
enum {
	DESK_FILE_OK,		/* path names the chosen file */
	DESK_FILE_CANCELLED,	/* the user cancelled: the application gets sfGood false */
	DESK_FILE_REFUSED	/* no native dialog (no shared folder, busy, ...): use the Mac's */
};

struct desk_file_ask {
	struct desk_hdr h;
	uint32_t id;		/* macbox's, echoed in the answer */
	uint16_t kind;		/* DESK_FILE_OPEN or DESK_FILE_SAVE */
	uint16_t ntypes;	/* OPEN: 0 = every file, else types[0..ntypes-1] */
	uint32_t types[DESK_FILE_TYPES];
	char prompt[128];	/* SAVE: the prompt ("Save document as:") */
	char name[32];		/* SAVE: the default name, at most 31 bytes */
	char app[32];		/* the application's name, for the title */
	char dir[DESK_FILE_REL];
};

/*
 * A customised dialog (CustomGetFile, CustomPutFile): where Standard
 * File's own items are in the application's dialog, and the items the
 * application added (macbox/sf_layout.h, made by sf_proxy.cpp). The
 * desktop trusts none of it beyond drawing it.
 */
struct desk_file_layout {
	struct desk_hdr h;
	uint32_t id;
	struct sfl_layout l;
};
struct desk_file_hit {
	struct desk_hdr h;
	uint32_t id;
	uint16_t item;		/* 0: the dialog is open; else the item's number.
				 * SFL_LIST: another file is selected (OPEN) */
	int16_t value;		/* POPUP: the menu item chosen, from 1 */
	char name[DESK_FILE_REL];	/* SAVE: the name as typed so far. SFL_LIST: the file's
				 * path as in an answer, empty if none (or one in a place
				 * the Mac has not been given) */
};

struct desk_file_answer {
	struct desk_hdr h;
	uint32_t id;
	uint16_t status;	/* DESK_FILE_* */
	uint16_t replacing;	/* SAVE: the user agreed to replace an existing file */
	uint32_t type;		/* OPEN: the file's Mac type, as the dialog saw it */
	char path[DESK_FILE_REL];	/* relative to the shared folder, Linux names */
};

#endif
