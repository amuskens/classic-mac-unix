/*
 * bluebox_login.h - the Bluebox at login (docs/desktop.md, "The Bluebox at
 * login"): when this Mac starts the Bluebox with the session, the startup
 * picture stays up, with a bar under it, until the Bluebox reports that it
 * is ready for applications. No server state, so that the host test
 * (test_bluebox_login.c) runs all of it; wm.c keeps one BlueboxLogin.
 *
 * The steps come from the Bluebox itself, not from a timer: desk started
 * its supervisor (desk-macos, macbox-start), the Mac's window connected,
 * then macbox's DESK_LAUNCH messages for that window (deskproto.h): the
 * ROM is done (DESK_BOOT_ROM), the extensions have loaded
 * (DESK_BOOT_SYSTEM), the Finder is in front (DESK_BOOT_APP), the Finder
 * is at its event loop (DESK_BOOT_RUNNING) and ready (DESK_LS_READY: the
 * Linux Toolbox agent in its Startup Items has registered;
 * macbox/basilisk/appmac_macbox.cpp, bluebox_second).
 *
 * It never locks the user out: Skip (a click, Escape or Command-period)
 * opens the desktop at once and lets the Bluebox go on starting hidden; a
 * supervisor that exits before "ready" (refused, too little memory, crashed
 * too often) or a Bluebox that reports nothing for stall_ms ends the wait
 * with a note that says why. A Mac that crashes while it starts is started
 * again by its supervisor: its new window continues the same wait.
 *
 * Cost: nothing per frame. bl_due() says when the picture next changes: a
 * bar that creeps towards the next step at most twice a second, and only
 * when a pixel changes.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef BLUEBOX_LOGIN_H
#define BLUEBOX_LOGIN_H

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "gfx.h"
#include "deskproto.h"

enum {
	BL_OFF,			/* no wait (not started at login, or over) */
	BL_WAIT_OLD,		/* the last session's Bluebox is still shutting down */
	BL_STARTING,		/* desk started it; waiting for "ready" */
	BL_READY,		/* it said so */
	BL_FAILED,		/* why says why */
	BL_SKIPPED,		/* the user went on without it */
};
/* Steps of the bar, in order; BL_READY fills it. */
enum { BLS_START, BLS_WINDOW, BLS_ROM, BLS_SYSTEM, BLS_FINDER, BLS_RUNNING, BLS_STEPS };
enum {
	BL_W = 320, BL_H = 46,	/* the panel */
	BL_BAR_X = 12, BL_BAR_Y = 24, BL_BAR_H = 12, BL_BAR_W = BL_W - BL_BAR_X - 80,
	BL_CREEP_MS = 500,	/* least time between two repaints of a creeping bar */
	BL_CREEP_T = 20000,	/* a step's bar gets halfway to the next in this time */
	BL_WHY = 160,
};

typedef struct {
	int state;		/* BL_* */
	int step;		/* BLS_* reached */
	int win;		/* the Bluebox's window while it starts, else 0 */
	int restarts;		/* its windows that closed before it was ready */
	uint32_t t_begin, t_step, stall_ms;
	char why[BL_WHY];	/* BL_FAILED: for the note */
	/* what the panel showed last, so a repaint happens only on a change */
	int drawn_state, drawn_step, drawn_fill, drawn_restarts;
} BlueboxLogin;

static inline int bl_active(const BlueboxLogin *b)
{
	return b->state == BL_WAIT_OLD || b->state == BL_STARTING;
}

/* The session starts the Bluebox. waiting_old: another supervisor still
 * runs (the last session's Bluebox shutting down); bl_spawned follows. */
static inline void bl_begin(BlueboxLogin *b, uint32_t now, uint32_t stall_ms, int waiting_old)
{
	memset(b, 0, sizeof *b);
	b->state = waiting_old ? BL_WAIT_OLD : BL_STARTING;
	b->t_begin = b->t_step = now;
	b->stall_ms = stall_ms;
	b->drawn_state = -1;
}

static inline void bl_spawned(BlueboxLogin *b, uint32_t now)
{
	if (b->state != BL_WAIT_OLD) return;
	b->state = BL_STARTING;
	b->step = BLS_START;
	b->t_step = now;
}

static inline void bl_fail(BlueboxLogin *b, const char *why)
{
	if (!bl_active(b)) return;
	b->state = BL_FAILED;
	b->win = 0;
	snprintf(b->why, sizeof b->why, "%s", why);
}

static inline void bl_skip(BlueboxLogin *b)
{
	if (bl_active(b)) b->state = BL_SKIPPED;
}

static inline void bl_step(BlueboxLogin *b, int step, uint32_t now)
{
	if (step <= b->step) return;
	b->step = step;
	b->t_step = now;
}

/* The Bluebox desk started has opened its window (server.c checks that
 * the window's client descends from that supervisor). */
static inline int bl_window(BlueboxLogin *b, int win, uint32_t now)
{
	if (b->state != BL_STARTING || b->win) return 0;
	b->win = win;
	b->t_step = now;	/* (also after a restart: new life) */
	bl_step(b, BLS_WINDOW, now);
	return 1;
}

/* Its window closed before it was ready: it crashed or restarted, and its
 * supervisor starts a fresh one (or exits: bl_exited). */
static inline int bl_window_gone(BlueboxLogin *b, int win, uint32_t now)
{
	if (b->state != BL_STARTING || !win || win != b->win) return 0;
	b->win = 0;
	b->restarts++;
	b->step = BLS_START;
	b->t_step = now;
	return 1;
}

/* A DESK_LAUNCH from the Bluebox's window. Returns whether it changed. */
static inline int bl_message(BlueboxLogin *b, int win, const struct desk_launch *m, uint32_t now)
{
	if (b->state != BL_STARTING || !win || win != b->win || m->token) return 0;
	int was = b->step;
	switch (m->stage) {
	case DESK_LS_BOOT:
		switch (m->done) {
		case DESK_BOOT_ROM: bl_step(b, BLS_ROM, now); break;
		case DESK_BOOT_SYSTEM: bl_step(b, BLS_SYSTEM, now); break;
		case DESK_BOOT_APP: bl_step(b, BLS_FINDER, now); break;
		case DESK_BOOT_RUNNING: bl_step(b, BLS_RUNNING, now); break;
		default: return 0;
		}
		return b->step != was;
	case DESK_LS_READY:
		b->state = BL_READY;
		return 1;
	case DESK_LS_FAIL:
		bl_fail(b, m->text[0] ? m->text : "The Bluebox could not start.");
		return 1;
	default:
		return 0;
	}
}

/* Why a supervisor (macbox-supervise via macbox-start, docs/crash-
 * handling.md) ended, from its wait status split up: exited with code,
 * or killed by signal sig. */
static inline void bl_exit_reason(char *out, size_t size, int exited, int code, int sig)
{
	const char *what;
	char buf[64];
	if (!exited) {
		snprintf(buf, sizeof buf, "Its supervisor was stopped (signal %d).", sig);
		what = buf;
	} else if (code == 9)
		what = "The sandbox refused to start it.";
	else if (code == 0)
		what = "It stopped before it was ready.";
	else
		what = "It could not start, or it crashed too often.";
	snprintf(out, size, "The Bluebox did not start. %s See /var/log/macbox.log.", what);
}

/* The supervisor desk started has exited. */
static inline int bl_exited(BlueboxLogin *b, int exited, int code, int sig)
{
	if (b->state != BL_STARTING) return 0;
	char why[BL_WHY];
	bl_exit_reason(why, sizeof why, exited, code, sig);
	bl_fail(b, why);
	return 1;
}

/* Nothing new for stall_ms: give up waiting (the Bluebox goes on). */
static inline int bl_tick(BlueboxLogin *b, uint32_t now)
{
	if (!bl_active(b) || !b->stall_ms || now - b->t_step < b->stall_ms) return 0;
	char why[BL_WHY];
	snprintf(why, sizeof why, b->state == BL_WAIT_OLD ?
	         "The last session's Bluebox did not shut down within %u seconds; this session has none." :
	         "The Bluebox reported no progress for %u seconds. It goes on starting: once its window is up, Bluebox in the Apple menu shows it.",
	         (unsigned)(b->stall_ms / 1000));
	bl_fail(b, why);
	return 1;
}

static inline const char *bl_text(const BlueboxLogin *b)
{
	if (b->state == BL_WAIT_OLD) return "Waiting for the last session's Bluebox to shut down...";
	if (b->state == BL_READY) return "The Bluebox is ready.";
	switch (b->step) {
	case BLS_START: return b->restarts ? "The Bluebox quit unexpectedly; starting it again..." :
	                                     "Starting the Bluebox...";
	case BLS_WINDOW: return "Bluebox: starting up the Mac...";
	case BLS_ROM: return "Bluebox: starting the System...";
	case BLS_SYSTEM: return "Bluebox: loading the System and extensions...";
	case BLS_FINDER: return "Bluebox: starting the Finder...";
	default: return "Bluebox: opening the Startup Items...";
	}
}

/* Pixels of the bar's inside that are filled (of width). Steps are tens of
 * seconds apart on a 68030: creep towards the next, never reaching it, so
 * that a slow step still shows life. */
static inline int bl_fill(const BlueboxLogin *b, uint32_t now, int width)
{
	if (b->state == BL_READY) return width;
	if (b->state == BL_WAIT_OLD) return 0;
	uint64_t t = now - b->t_step;
	if (t > 3600000) t = 3600000;
	uint64_t num = (uint64_t)b->step * (t + BL_CREEP_T) + t;
	uint64_t den = (uint64_t)BLS_STEPS * (t + BL_CREEP_T);
	int fill = (int)(width * num / den);
	int cap = (int)((uint64_t)width * (b->step + 1) / BLS_STEPS) - 1;
	return fill < cap ? fill : cap;
}

/* ms until the panel may look different without a message (-1: never). */
static inline int bl_due(const BlueboxLogin *b, uint32_t now)
{
	if (!bl_active(b)) return -1;
	uint32_t left = b->stall_ms ? b->stall_ms - (now - b->t_step) : BL_CREEP_MS;
	if (b->stall_ms && now - b->t_step >= b->stall_ms) return 0;
	return b->state == BL_STARTING && left > BL_CREEP_MS ? BL_CREEP_MS : (int)left;
}

/* Whether the panel must be painted again; remembers what it will show.
 * bar_only: only the bar's inside changed. */
static inline int bl_changed(BlueboxLogin *b, uint32_t now, int *bar_only)
{
	int fill = bl_fill(b, now, BL_BAR_W - 2);
	int whole = b->state != b->drawn_state || b->step != b->drawn_step || b->restarts != b->drawn_restarts;
	int bar = fill != b->drawn_fill;
	b->drawn_state = b->state;
	b->drawn_step = b->step;
	b->drawn_restarts = b->restarts;
	b->drawn_fill = fill;
	*bar_only = !whole && bar;
	return whole || bar;
}

/* Where the panel goes: under the startup picture (art_bottom: its last
 * row, wordmark and credit line included) if it fits, else above it, else
 * at the bottom of the screen. */
static inline Rect bl_rect(int screen_w, int screen_h, int art_top, int art_bottom)
{
	int x = (screen_w - BL_W) / 2, y;
	if (art_bottom + 8 + BL_H + 4 <= screen_h) y = art_bottom + 8;
	else if (art_top >= BL_H + 8) y = art_top - BL_H - 4;
	else y = screen_h - BL_H - 4;
	return rect_make(x, y, BL_W, BL_H);
}
static inline Rect bl_bar(Rect r) { return rect_make(r.x0 + BL_BAR_X, r.y0 + BL_BAR_Y, BL_BAR_W, BL_BAR_H); }
static inline Rect bl_skip_rect(Rect r) { return rect_make(r.x1 - 68, r.y0 + 21, 56, 18); }

/* The bar's inside only. */
static inline void bl_draw_bar(Surface *s, Rect r, const BlueboxLogin *b, uint32_t now)
{
	Rect in = rect_inset(bl_bar(r), 1), clip = s->clip;
	int fill = bl_fill(b, now, in.x1 - in.x0);
	gfx_set_clip(s, rect_isect(clip, in));
	gfx_fill(s, rect_make(in.x0, in.y0, fill, in.y1 - in.y0), gfx_screen_bits == 1 ? C_BLACK : C_GRAY5);
	gfx_fill(s, (Rect){in.x0 + fill, in.y0, in.x1, in.y1}, C_WHITE);
	s->clip = clip;
}

/* The whole panel at r (bl_rect): the step, the bar and Skip. */
static inline void bl_draw(Surface *s, Rect r, const BlueboxLogin *b, uint32_t now, int skip_down)
{
	Rect clip = s->clip;
	gfx_set_clip(s, rect_isect(clip, r));
	gfx_fill(s, r, C_BLACK);
	gfx_fill(s, rect_inset(r, 1), C_WHITE);
	Rect text = (Rect){r.x0 + BL_BAR_X, r.y0 + 2, r.x1 - 10, r.y0 + 20};
	gfx_set_clip(s, rect_isect(clip, text));
	gfx_text(s, text.x0, r.y0 + 16, bl_text(b), C_BLACK, 0);
	s->clip = clip;
	gfx_set_clip(s, rect_isect(clip, r));
	gfx_frame(s, bl_bar(r), C_BLACK);
	bl_draw_bar(s, r, b, now);
	gfx_button(s, bl_skip_rect(r), "Skip", skip_down ? BUTTON_DOWN : 0);
	s->clip = clip;
}

#endif
