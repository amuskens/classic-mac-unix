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
 * palette and the server translates.
 *
 * Shared by the desktop (C) and macbox (C++): plain fixed-size structs.
 */
#ifndef DESK_PROTO_H
#define DESK_PROTO_H

#include <stdint.h>

#define DESK_PROTO_VERSION 1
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
	/* server -> client */
	DESK_WELCOME = 64,	/* desk_welcome */
	DESK_WINDOW,		/* desk_window, with the buffer fd */
	DESK_ERROR,		/* desk_error */
	DESK_EVENT,		/* desk_event */
};

/* window flags */
#define DESK_WF_POLL	0x01	/* server polls the buffer for changes (no damage messages) */
#define DESK_WF_RAW	0x02	/* raw input: evdev key codes, absolute pointer while active; no desktop cursor over it */
#define DESK_WF_NOCLOSE	0x04	/* no close box */

/* event kinds */
enum {
	DESK_EV_MOUSE_DOWN = 1,	/* x, y in content coordinates; code = button (0 left) */
	DESK_EV_MOUSE_UP,
	DESK_EV_MOUSE_MOVE,	/* while a button is held in the content, or always for RAW windows */
	DESK_EV_KEY,		/* code = evdev key code, value 1 down 0 up 2 repeat, ch = ASCII or 0 */
	DESK_EV_ACTIVATE,	/* the window became the front window */
	DESK_EV_DEACTIVATE,
	DESK_EV_CLOSE,		/* close box clicked or session ending: the client decides */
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

struct desk_hello {
	struct desk_hdr h;
	uint32_t version;
	char name[32];
};

struct desk_welcome {
	struct desk_hdr h;
	uint32_t version;
	uint16_t screen_w, screen_h;
	uint16_t depth;		/* bits per pixel of the screen */
	uint16_t menubar_h;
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

#endif
