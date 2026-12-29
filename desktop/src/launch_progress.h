/*
 * launch_progress.h - the Opening dialog (docs/desktop.md, "The Opening
 * dialog"): what desk knows about each application launch that has not
 * shown a window yet, the text and bar it shows, when it must repaint, and
 * the drawing. No server state, so that the host test
 * (test_launch_progress.c) runs all of it; wm.c keeps one LaunchList.
 *
 * A launch begins with the Finder's DESK_LS_BEGIN (the click), or with an
 * app Mac's first window when nobody announced it (desk-app in Terminal).
 * The helpers and the Mac then report stages (deskproto.h, desk_launch).
 * It ends when the Mac's first window appears, on DESK_LS_END, when its
 * launcher has exited and no Mac is left, or after LP_SILENT_MS without a
 * word and without a Mac. DESK_LS_FAIL with a reason turns it into an
 * error note that the user closes.
 *
 * Cost: nothing runs per frame. lp_due() says when the picture next
 * changes: the barber pole moves 4 times a second, a bar that creeps
 * (Mac OS starting) at most twice a second and only when a pixel changes;
 * a message repaints only what it changed.
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef LAUNCH_PROGRESS_H
#define LAUNCH_PROGRESS_H

#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include "gfx.h"
#include "deskproto.h"

enum {
	LP_MAX = 4,		/* launches tracked at once; the newest is shown */
	LP_W = 320, LP_H = 78,	/* the dialog */
	LP_BAR_X = 58, LP_BAR_Y = 52, LP_BAR_W = LP_W - LP_BAR_X - 16, LP_BAR_H = 12,
	LP_POLE_MS = 250,	/* barber pole step */
	LP_CREEP_MS = 500,	/* least time between two repaints of a creeping bar */
	LP_CREEP_T = 6000,	/* a milestone's bar gets halfway to the next in this time */
	LP_SILENT_MS = 60000,	/* no Mac and no message for this long: give up */
	LP_GONE_MS = 3000,	/* no Mac and the launcher has exited: close */
};
/* LP_FAILED: the error note. LP_WAIT: between a first launch's snapshot
 * Mac and the clone that restores it (no window). */
enum { LP_FAILED = 100 };
/* Launch.kind, from the Mac window's flags */
enum { LK_UNKNOWN, LK_COLD, LK_FIRST, LK_RESTORE };

typedef struct {
	uint32_t token, pid;
	int win;		/* the Mac's window id while it starts, else 0 */
	int had_win;		/* a Mac has shown up for this launch */
	int stage;		/* DESK_LS_* or LP_FAILED */
	int kind;		/* LK_* */
	int first;		/* this launch builds a snapshot (sticks after its Mac exits) */
	uint32_t done, total;
	uint32_t t_begin, t_stage, t_heard;
	char title[DESK_TITLE_LEN];
	char text[DESK_LAUNCH_TEXT];
	int has_icon;
	uint8_t pixels[32*32], mask[32*32/8];
} Launch;

typedef struct {
	Launch l[LP_MAX];
	int n;
	/* what the dialog showed last, so a repaint happens only on a change */
	int drawn_token, drawn_stage, drawn_fill, drawn_pole;
	char drawn_text[DESK_LAUNCH_TEXT + DESK_TITLE_LEN];
} LaunchList;

static inline Launch *lp_find_token(LaunchList *L, uint32_t token)
{
	for (int i = 0; token && i < L->n; i++)
		if (L->l[i].token == token) return &L->l[i];
	return NULL;
}

static inline Launch *lp_find_win(LaunchList *L, int win)
{
	for (int i = 0; win && i < L->n; i++)
		if (L->l[i].win == win) return &L->l[i];
	return NULL;
}

static inline Launch *lp_find_title(LaunchList *L, const char *title)
{
	for (int i = L->n - 1; i >= 0; i--)
		if (!strcmp(L->l[i].title, title)) return &L->l[i];
	return NULL;
}

static inline void lp_remove(LaunchList *L, Launch *l)
{
	int i = (int)(l - L->l);
	memmove(L->l + i, L->l + i + 1, (L->n - i - 1) * sizeof *l);
	L->n--;
}

static inline Launch *lp_add(LaunchList *L, const char *title, uint32_t now)
{
	if (L->n == LP_MAX) lp_remove(L, &L->l[0]);	/* the oldest goes */
	Launch *l = &L->l[L->n++];
	memset(l, 0, sizeof *l);
	snprintf(l->title, sizeof l->title, "%s", title);
	l->stage = DESK_LS_BEGIN;
	l->t_begin = l->t_stage = l->t_heard = now;
	return l;
}

/* The shown launch: the newest. */
static inline Launch *lp_front(LaunchList *L)
{
	return L->n ? &L->l[L->n - 1] : NULL;
}

/* The Finder's BEGIN. running: a window of this application is already
 * shown (wm.c brings it forward): no dialog. Returns the new launch, or
 * NULL when there is none to show (running, or already starting: one
 * dialog per application). */
static inline Launch *lp_begin(LaunchList *L, const struct desk_launch *m, int with_icon, int running, uint32_t now)
{
	char title[DESK_TITLE_LEN];
	snprintf(title, sizeof title, "%.*s", DESK_TITLE_LEN - 1, m->title);
	Launch *old = lp_find_title(L, title);
	if (old && old->stage == LP_FAILED) {	/* trying again replaces the note */
		lp_remove(L, old);
		old = NULL;
	}
	if (running || !*title || !m->token || old || lp_find_token(L, m->token))
		return NULL;
	Launch *l = lp_add(L, title, now);
	l->token = m->token;
	l->pid = m->pid;
	if (with_icon && (m->flags & DESK_LF_ICON)) {
		l->has_icon = 1;
		memcpy(l->pixels, m->pixels, sizeof l->pixels);
		memcpy(l->mask, m->mask, sizeof l->mask);
	}
	return l;
}

/* A stage from a helper (by token) or a Mac (by window). Returns 1 if the
 * dialog may look different. */
static inline int lp_message(LaunchList *L, const struct desk_launch *m, int win, uint32_t now)
{
	Launch *l = win ? lp_find_win(L, win) : lp_find_token(L, m->token);
	if (!l || l->stage == LP_FAILED) return 0;
	l->t_heard = now;
	switch (m->stage) {
	case DESK_LS_END:
		lp_remove(L, l);
		return 1;
	case DESK_LS_FAIL:
		/* Without a reason another alert says it (desk-app's): just go. */
		if (!m->text[0]) { lp_remove(L, l); return 1; }
		l->stage = LP_FAILED;
		snprintf(l->text, sizeof l->text, "%.*s", DESK_LAUNCH_TEXT - 1, m->text);
		l->win = 0;
		return 1;
	case DESK_LS_COPY: case DESK_LS_START: case DESK_LS_BOOT: case DESK_LS_SNAPSHOT: case DESK_LS_READY:
		break;
	default:
		return 0;
	}
	/* The helpers' stages come before the Mac's: a late one (macbox-local
	 * is still waiting for the agent) must not move the bar back. */
	if (!win && l->win && m->stage < DESK_LS_BOOT) return 0;
	/* A restored Mac passes the boot milestones again: it did not boot. */
	if (win && l->kind == LK_RESTORE && m->stage == DESK_LS_BOOT) return 0;
	int changed = l->stage != m->stage || l->done != m->done || l->total != m->total;
	/* (a new milestone restarts the creep) */
	if (l->stage != m->stage || (m->stage == DESK_LS_BOOT && l->done != m->done)) l->t_stage = now;
	if (m->stage == DESK_LS_SNAPSHOT) l->first = 1;
	l->stage = m->stage;
	l->done = m->total && m->done > m->total ? m->total : m->done;
	l->total = m->total;
	return changed;
}

/* An app Mac's window while it starts (DESK_WF_APP, not a preload). It
 * belongs to the launch of the same name, else to the oldest announced
 * launch still waiting for its Mac (a name that the Mac spells
 * differently), else it starts a launch of its own. */
static inline Launch *lp_window(LaunchList *L, int win, const char *title, int flags, uint32_t now)
{
	Launch *l = lp_find_title(L, title);
	if (l && l->win) l = NULL;
	for (int i = 0; !l && i < L->n; i++)
		if (!L->l[i].win && L->l[i].token && !L->l[i].had_win && L->l[i].stage != LP_FAILED)
			l = &L->l[i];
	if (!l) l = lp_add(L, title, now);
	l->win = win;
	l->had_win = 1;
	l->kind = flags & DESK_WF_PREPARE ? LK_FIRST : flags & DESK_WF_RESTORE ? LK_RESTORE : LK_COLD;
	if (l->kind == LK_FIRST) l->first = 1;
	l->stage = l->kind == LK_RESTORE ? DESK_LS_START : DESK_LS_BOOT;
	l->done = l->total = 0;
	l->t_stage = l->t_heard = now;
	return l;
}

/* The Mac's first window is on the screen: the launch is over. */
static inline int lp_window_shown(LaunchList *L, int win)
{
	Launch *l = lp_find_win(L, win);
	if (!l) return 0;
	lp_remove(L, l);
	return 1;
}

/* The Mac ended before it showed a window. A first launch's snapshot Mac
 * ends so: its clone follows. Anything else waits for its launcher (pid)
 * to say more, or to exit. */
static inline int lp_window_gone(LaunchList *L, int win, uint32_t now)
{
	Launch *l = lp_find_win(L, win);
	if (!l) return 0;
	l->win = 0;
	l->had_win = l->kind == LK_FIRST ? 0 : 1;	/* the clone may attach */
	l->stage = DESK_LS_START;
	l->kind = l->first ? LK_RESTORE : LK_UNKNOWN;
	l->done = l->total = 0;
	l->t_stage = l->t_heard = now;
	return 1;
}

/* Once a second or so. alive(pid): the launcher still runs. Returns 1
 * when a launch went away. */
static inline int lp_expire(LaunchList *L, uint32_t now, int (*alive)(uint32_t pid))
{
	int changed = 0;
	for (int i = L->n - 1; i >= 0; i--) {
		Launch *l = &L->l[i];
		if (l->win || l->stage == LP_FAILED) continue;
		uint32_t quiet = now - l->t_heard;
		int gone = l->pid ? !alive(l->pid) : l->had_win || !l->token;
		if (quiet >= LP_SILENT_MS || (gone && quiet >= LP_GONE_MS)) {
			lp_remove(L, l);
			changed = 1;
		}
	}
	return changed;
}

/* The second line: what is happening now. */
static inline const char *lp_stage_text(const Launch *l, char *buf, size_t size)
{
	switch (l->stage) {
	case LP_FAILED:
		return l->text;
	case DESK_LS_COPY:
		if (l->done >= 1024 * 1024)
			snprintf(buf, size, "Copying to the Mac disk (%u.%u MB)...",
			         (unsigned)(l->done >> 20), (unsigned)((l->done & 0xfffff) * 10 >> 20));
		else
			snprintf(buf, size, "Copying to the Mac disk (%u KB)...", (unsigned)(l->done >> 10));
		return buf;
	case DESK_LS_START:
		return l->kind == LK_RESTORE ? "Restoring the snapshot..." : "Starting the Mac...";
	case DESK_LS_BOOT:
		if (l->first)
			return l->done >= DESK_BOOT_RUNNING ? "Building snapshot: waiting for the application..." :
			       "Building snapshot (first launch only)...";
		if (l->done >= DESK_BOOT_APP) {
			snprintf(buf, size, "Starting %s...", l->title);
			return buf;
		}
		return "Starting Mac OS...";
	case DESK_LS_SNAPSHOT:
		return "Building snapshot: saving it for quicker launches...";
	case DESK_LS_READY:
		return "Opening its window...";
	}
	return "Getting ready...";
}

/* The bar: pixels filled out of width, or -1 for a barber pole. A first
 * launch gives its boot the first four fifths and the snapshot's pages the
 * rest; its boot has one step more, the wait for the application's idle
 * point after DESK_BOOT_RUNNING, so that the bar is not full while the
 * snapshot is still to be written. */
static inline uint32_t lp_boot_steps(const Launch *l) { return l->total + (l->first ? 1 : 0); }

static inline int lp_fill(const Launch *l, uint32_t now, int width)
{
	if (l->stage == DESK_LS_READY) return width;
	if (!l->total) return -1;
	int bw = l->first ? width * 4 / 5 : width;
	if (l->stage == DESK_LS_SNAPSHOT && l->first)
		return bw + (int)((uint64_t)(width - bw) * l->done / l->total);
	if (l->stage != DESK_LS_BOOT)
		return (int)((uint64_t)width * l->done / l->total);
	uint32_t total = lp_boot_steps(l);
	if (l->done >= total) return bw;
	/* Milestones are seconds apart on a 68030: creep towards the next,
	 * never reaching it, so that a slow step still shows life. */
	uint64_t t = now - l->t_stage;
	if (t > 3600000) t = 3600000;
	uint64_t num = (uint64_t)l->done * (t + LP_CREEP_T) + t;
	uint64_t den = (uint64_t)total * (t + LP_CREEP_T);
	int fill = (int)(bw * num / den);
	int cap = (int)((uint64_t)bw * (l->done + 1) / total) - 1;
	return fill < cap ? fill : cap;
}

/* The milestone a creeping bar last moved at. A BOOT message restarts it. */
static inline int lp_creeps(const Launch *l)
{
	return l->stage == DESK_LS_BOOT && l->total && l->done < lp_boot_steps(l);
}

static inline int lp_pole(uint32_t now) { return (int)(now / LP_POLE_MS) % 4; }

/* ms until the shown launch looks different without a message (-1: never),
 * given what lp_changed() saw last. */
static inline int lp_due(LaunchList *L, uint32_t now)
{
	Launch *l = lp_front(L);
	if (!l || l->stage == LP_FAILED) return -1;
	if (lp_fill(l, now, LP_BAR_W - 2) < 0)
		return LP_POLE_MS - (int)(now % LP_POLE_MS);
	if (lp_creeps(l)) return LP_CREEP_MS;
	return -1;
}

/* Whether the dialog must be painted again; remembers what it will show.
 * bar_only: only the bar's inside changed (the pole, a creeping bar). */
static inline int lp_changed(LaunchList *L, uint32_t now, int *bar_only)
{
	Launch *l = lp_front(L);
	*bar_only = 0;
	if (!l) {
		int was = L->drawn_token != -1;
		L->drawn_token = -1;
		return was;
	}
	char buf[DESK_LAUNCH_TEXT + DESK_TITLE_LEN], text[sizeof L->drawn_text];
	snprintf(text, sizeof text, "%s", lp_stage_text(l, buf, sizeof buf));
	int id = l->token ? (int)l->token : -2 - l->win;
	int fill = l->stage == LP_FAILED ? 0 : lp_fill(l, now, LP_BAR_W - 2);
	int pole = fill < 0 ? lp_pole(now) : 0;
	int whole = id != L->drawn_token || l->stage != L->drawn_stage || strcmp(text, L->drawn_text);
	int bar = fill != L->drawn_fill || pole != L->drawn_pole;
	L->drawn_token = id;
	L->drawn_stage = l->stage;
	L->drawn_fill = fill;
	L->drawn_pole = pole;
	snprintf(L->drawn_text, sizeof L->drawn_text, "%s", text);
	if (!whole && bar) *bar_only = 1;
	return whole || bar;
}

/* Where the dialog goes: bottom centre, above a Dock (dock_top: the
 * Dock's top edge, or the screen height without a Dock). */
static inline Rect lp_rect(int screen_w, int dock_top)
{
	return rect_make((screen_w - LP_W) / 2, dock_top - LP_H - 10, LP_W, LP_H);
}
static inline Rect lp_bar(Rect r) { return rect_make(r.x0 + LP_BAR_X, r.y0 + LP_BAR_Y, LP_BAR_W, LP_BAR_H); }
static inline Rect lp_ok(Rect r) { return rect_make(r.x1 - 70, r.y1 - 26, 54, 18); }

/* The bar's inside only: the pole or the fill. */
static inline void lp_draw_bar(Surface *s, Rect r, const Launch *l, uint32_t now)
{
	Rect bar = lp_bar(r), in = rect_inset(bar, 1);
	Rect clip = s->clip;
	int ink = gfx_screen_bits == 1 ? C_BLACK : C_BLUE;
	int fill = lp_fill(l, now, in.x1 - in.x0);
	gfx_set_clip(s, rect_isect(clip, in));
	if (fill >= 0) {
		gfx_fill(s, rect_make(in.x0, in.y0, fill, in.y1 - in.y0), gfx_screen_bits == 1 ? C_BLACK : C_GRAY5);
		gfx_fill(s, (Rect){in.x0 + fill, in.y0, in.x1, in.y1}, C_WHITE);
	} else {
		/* System 7's barber pole: 45-degree stripes that move right */
		gfx_fill(s, in, C_WHITE);
		int shift = lp_pole(now) * 4, h = in.y1 - in.y0;
		for (int x = in.x0 - 2 * h - 16 + shift; x < in.x1; x += 16)
			for (int j = 0; j < h; j++)
				gfx_hline(s, x + h - j, x + h - j + 8, in.y0 + j, ink);
	}
	s->clip = clip;
}

/* The launch's own icon (the Finder's) over a white ground, into out.
 * 0 if it has none: wm.c then uses the Dock's art for the name. */
static inline int lp_icon(const Launch *l, uint8_t *out)
{
	if (!l->has_icon) return 0;
	for (int k = 0; k < 32 * 32; k++)
		out[k] = l->mask[k / 8] & (128 >> (k % 8)) ? l->pixels[k] : C_WHITE;
	return 1;
}

/* The whole dialog at r (lp_rect), with a 32x32 icon (or NULL). */
static inline void lp_draw(Surface *s, Rect r, const Launch *l, uint32_t now, const uint8_t *icon, int ok_down)
{
	Rect clip = s->clip;
	gfx_set_clip(s, rect_isect(clip, r));
	gfx_fill(s, r, C_BLACK);
	gfx_fill(s, rect_inset(r, 1), C_WHITE);
	gfx_frame(s, rect_inset(r, 3), gfx_screen_bits == 1 ? C_BLACK : C_GRAY4);
	if (icon) gfx_blit(s, r.x0 + 14, r.y0 + 14, icon, 32, 32, 32, NULL);
	char head[DESK_TITLE_LEN + 32], buf[DESK_LAUNCH_TEXT + DESK_TITLE_LEN];
	int failed = l->stage == LP_FAILED;
	snprintf(head, sizeof head, failed ? "Could not open %s." : "Opening %s", l->title);
	Rect text = (Rect){r.x0 + LP_BAR_X, r.y0 + 6, r.x1 - 12, r.y1 - 6};
	gfx_set_clip(s, rect_isect(clip, text));
	gfx_text(s, text.x0, r.y0 + 26, head, C_BLACK, 1);
	const char *line = lp_stage_text(l, buf, sizeof buf);
	if (!failed) {
		gfx_text(s, text.x0, r.y0 + 44, line, gfx_screen_bits == 1 ? C_BLACK : C_GRAY5, 0);
		s->clip = clip;
		gfx_set_clip(s, rect_isect(clip, r));
		gfx_frame(s, lp_bar(r), C_BLACK);
		lp_draw_bar(s, r, l, now);
	} else {
		/* The reason, on up to two lines: break at the last space that
		 * fits; the second line stops short of OK. */
		int width = text.x1 - text.x0, n = (int)strlen(line), cut = n;
		while (cut > 0 && gfx_text_width_n(line, cut, 0) > width) {
			cut--;
			while (cut > 0 && line[cut] != ' ') cut--;
		}
		if (cut <= 0) cut = n;
		gfx_text_n(s, text.x0, r.y0 + 41, line, cut, C_BLACK, 0);
		if (cut < n) {
			Rect two = rect_isect(text, (Rect){text.x0, r.y0, lp_ok(r).x0 - 8, r.y1});
			gfx_set_clip(s, rect_isect(clip, two));
			gfx_text(s, text.x0, r.y0 + 55, line + cut + (line[cut] == ' '), C_BLACK, 0);
		}
		s->clip = clip;
		gfx_set_clip(s, rect_isect(clip, r));
		gfx_button(s, lp_ok(r), "OK", BUTTON_DEFAULT | (ok_down ? BUTTON_DOWN : 0));
	}
	s->clip = clip;
}

#endif
