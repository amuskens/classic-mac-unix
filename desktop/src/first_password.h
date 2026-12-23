/* The first-password step (docs/accounts.md, "First password, and doas")
 * and the password rules of the Users panel, without server state, so
 * that the host tests (test_first_password.c) can run them. users.h
 * drives the step: desk shows it, full screen, before it starts any
 * program as a user whose password is empty, and only real input to desk
 * (its own input devices) reaches it.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef FIRST_PASSWORD_H
#define FIRST_PASSWORD_H

#include <stdio.h>
#include <string.h>
#include "gfx.h"

/* At most 64: well inside the field (95 characters), desk-auth's buffer
 * (126), musl's crypt (256) and chpasswd's line, and typeable. */
enum { PASS_MIN = 8, PASS_MAX = 64, PASS_FIELD = 96 };
enum { PASS_OK, PASS_EMPTY, PASS_SHORT, PASS_LONG, PASS_MISMATCH, PASS_CHARS };

static inline int pass_check(const char *pass, const char *again)
{
	size_t n = strlen(pass);
	if (!n)
		return PASS_EMPTY;
	for (size_t i = 0; i < n; i++)
		if ((unsigned char)pass[i] < 32 || (unsigned char)pass[i] > 126)
			return PASS_CHARS;
	if (n > PASS_MAX)
		return PASS_LONG;
	if (n < PASS_MIN)
		return PASS_SHORT;
	if (strcmp(pass, again))
		return PASS_MISMATCH;
	return PASS_OK;
}

static inline const char *pass_message(int verdict)
{
	switch (verdict) {
	case PASS_EMPTY: return "Type a new password, then type it again.";
	case PASS_SHORT: return "Use at least 8 characters.";
	case PASS_LONG: return "Use at most 64 characters.";
	case PASS_MISMATCH: return "The two passwords differ. Type both again.";
	case PASS_CHARS: return "Use only letters, digits and symbols.";
	}
	return "";
}

/* Whether NAME counts as having no password, from the shadow file F (NULL:
 * it could not be opened). One rule for desk, S49desktop, autologin and
 * copland-overnight (rootfs/usr/share/copland/no-password.sh): the account
 * has a password only if its first entry in /etc/shadow has a non-empty
 * password field. No file, no entry, or an empty field: no password, so
 * that an error never lets a session start (passwd-suid.c refuses on the
 * same errors). A line too long for the buffer is skipped whole. */
static inline int shadow_no_password(FILE *f, const char *name)
{
	size_t n = strlen(name);
	char line[512];
	int fresh = 1;
	if (!f || !n)
		return 1;
	while (fgets(line, sizeof line, f)) {
		size_t len = strlen(line);
		int start = fresh;
		fresh = len && line[len-1] == '\n';
		if (start && !strncmp(line, name, n) && line[n] == ':')
			return line[n+1] == ':' || line[n+1] == '\n' || !line[n+1];
	}
	return 1;
}

/* What the step says when chpasswd did not set the password */
static inline const char *first_failure(int read_only)
{
	return read_only ? "The system disk is read-only, so no password can be saved."
	                 : "The password could not be saved. Try again.";
}

/* Zeroing a password the compiler must not leave out */
static inline void pass_wipe(void *p, size_t n)
{
	volatile unsigned char *v = p;
	while (n--) *v++ = 0;
}

/* ------------------------------------------------------------- drawing
 * The panel of the Users pages, 412 x 254: it fits the smallest screen,
 * 512 x 342, and draws in black and white only. */
enum { PANEL_W = 412, PANEL_H = 254 };

static inline void user_frame(Surface *s, const char *title)
{
	gfx_fill(s, s->clip, C_WHITE);
	gfx_frame(s, s->clip, C_BLACK);
	gfx_frame(s, rect_inset(s->clip, 3), C_BLACK);
	for (int i = 9; i < 21; i += 2) gfx_hline(s, 9, PANEL_W-9, i, C_BLACK);
	int width = gfx_text_width(title, 1);
	gfx_fill(s, rect_make((PANEL_W-width)/2-7, 6, width+14, 18), C_WHITE);
	gfx_text(s, (PANEL_W-width)/2, 19, title, C_BLACK, 1);
}

/* Field I of a page: a label and a box; passwords show as stars */
static inline void user_box(Surface *s, int i, const char *label, const char *text, int masked, int focus)
{
	int y = 55+i*29;
	gfx_text(s, 16, y+15, label, C_BLACK, 1);
	Rect r = rect_make(144, y, 250, 22);
	gfx_frame(s, r, C_BLACK);
	char mask[PASS_FIELD];
	if (masked) {
		size_t n = strlen(text);
		if (n >= sizeof mask) n = sizeof mask - 1;
		memset(mask, '*', n);
		mask[n] = 0;
		text = mask;
	}
	text = gfx_text_tail(text, 235, 0);
	int end = gfx_text(s, 150, y+15, text, C_BLACK, 0);
	if (focus) {
		gfx_frame(s, rect_inset(r, -2), C_BLACK);
		gfx_vline(s, end+1, y+4, y+18, C_BLACK);
	}
}

/* ------------------------------------------------------------- the step */
typedef struct {
	char name[32];		/* the account */
	int admin;		/* in group admin: may become root with doas */
	int boot;		/* before its desktop: Restart and Shut Down, nothing else */
	int field;		/* 0 new password, 1 verify */
	char pass[PASS_FIELD], again[PASS_FIELD];
	char status[96];
} FirstStep;

enum { FIRST_KEY, FIRST_BACK, FIRST_TAB, FIRST_ENTER, FIRST_ESC, FIRST_CLICK };
enum { FIRST_NONE, FIRST_DRAW, FIRST_SAVE, FIRST_CANCEL, FIRST_RESTART, FIRST_SHUTDOWN };

/* Buttons on the row at y 216-240 */
#define FIRST_RESTART_X 16
#define FIRST_RESTART_W 72
#define FIRST_SHUTDOWN_X 96
#define FIRST_SHUTDOWN_W 90
#define FIRST_CANCEL_X 221
#define FIRST_CANCEL_W 80
#define FIRST_SAVE_X 319
#define FIRST_SAVE_W 76

static inline void first_reason(const FirstStep *f, char *line, size_t len)
{
	if (f->admin)
		snprintf(line, len, "%.16s is an administrator: this password guards the system.", f->name);
	else
		snprintf(line, len, "This password keeps your files private.");
}

static inline void first_draw(Surface *s, const FirstStep *f)
{
	char line[96];
	user_frame(s, "Choose a Password");
	snprintf(line, sizeof line, "Set a password for %.20s to continue.", f->name);
	gfx_text(s, 16, 44, line, C_BLACK, 1);
	user_box(s, 0, "New password", f->pass, 1, f->field == 0);
	user_box(s, 1, "Verify password", f->again, 1, f->field == 1);
	first_reason(f, line, sizeof line);
	gfx_text(s, 16, 134, line, C_BLACK, 0);
	gfx_text(s, 16, 152, "Use 8 to 64 characters. Passwords are case-sensitive.", C_BLACK, 0);
	if (f->boot)
		gfx_text(s, 16, 170, "The desktop starts when the password is set.", C_BLACK, 0);
	gfx_text(s, 16, 202, f->status, C_BLACK, 0);
	if (f->boot) {
		gfx_button(s, rect_make(FIRST_RESTART_X, 216, FIRST_RESTART_W, 24), "Restart", 0);
		gfx_button(s, rect_make(FIRST_SHUTDOWN_X, 216, FIRST_SHUTDOWN_W, 24), "Shut Down", 0);
	} else
		gfx_button(s, rect_make(FIRST_CANCEL_X, 216, FIRST_CANCEL_W, 24), "Cancel", 0);
	gfx_button(s, rect_make(FIRST_SAVE_X, 216, FIRST_SAVE_W, 24), "Save", BUTTON_DEFAULT);
}

static inline void first_clear(FirstStep *f)
{
	pass_wipe(f->pass, sizeof f->pass);
	pass_wipe(f->again, sizeof f->again);
	f->field = 0;
}

static inline void first_error(FirstStep *f, const char *msg)
{
	first_clear(f);
	snprintf(f->status, sizeof f->status, "%s", msg);
}

static inline int first_inside(int x, int y, int x0, int w)
{
	return y >= 216 && y < 240 && x >= x0 && x < x0 + w;
}

/* One event, in panel coordinates for a click. FIRST_SAVE means: both
 * fields hold the same acceptable password, to be set now. */
static inline int first_input(FirstStep *f, int kind, int ch, int x, int y)
{
	char *p = f->field ? f->again : f->pass;
	size_t len = strlen(p);
	switch (kind) {
	case FIRST_KEY:
		if (ch < 32 || ch > 126)
			return FIRST_NONE;
		if (len >= PASS_MAX) {
			snprintf(f->status, sizeof f->status, "%s", pass_message(PASS_LONG));
			return FIRST_DRAW;
		}
		p[len] = (char)ch;
		p[len+1] = 0;
		return FIRST_DRAW;
	case FIRST_BACK:
		if (!len)
			return FIRST_NONE;
		p[len-1] = 0;
		return FIRST_DRAW;
	case FIRST_TAB:
		f->field ^= 1;
		return FIRST_DRAW;
	case FIRST_ESC:
		return f->boot ? FIRST_NONE : FIRST_CANCEL;
	case FIRST_CLICK:
		if (f->boot && first_inside(x, y, FIRST_RESTART_X, FIRST_RESTART_W))
			return FIRST_RESTART;
		if (f->boot && first_inside(x, y, FIRST_SHUTDOWN_X, FIRST_SHUTDOWN_W))
			return FIRST_SHUTDOWN;
		if (!f->boot && first_inside(x, y, FIRST_CANCEL_X, FIRST_CANCEL_W))
			return FIRST_CANCEL;
		if (!first_inside(x, y, FIRST_SAVE_X, FIRST_SAVE_W)) {
			if (x >= 144 && x < 394 && ((y >= 55 && y < 77) || (y >= 84 && y < 106))) {
				f->field = y >= 84;
				return FIRST_DRAW;
			}
			return FIRST_NONE;
		}
		/* fall through: Save */
	case FIRST_ENTER: {
		if (kind == FIRST_ENTER && !f->field && *f->pass && !*f->again) {
			f->field = 1;	/* Return after the first field: on to the second */
			return FIRST_DRAW;
		}
		int verdict = pass_check(f->pass, f->again);
		if (verdict != PASS_OK) {
			first_error(f, pass_message(verdict));
			return FIRST_DRAW;
		}
		return FIRST_SAVE;
	}
	}
	return FIRST_NONE;
}

#endif
