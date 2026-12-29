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
	/* (the clip can be a part of the panel) */
	Rect all = rect_make(0, 0, PANEL_W, PANEL_H);
	gfx_fill(s, all, C_WHITE);
	gfx_frame(s, all, C_BLACK);
	gfx_frame(s, rect_inset(all, 3), C_BLACK);
	for (int i = 9; i < 21; i += 2) gfx_hline(s, 9, PANEL_W-9, i, C_BLACK);
	int width = gfx_text_width(title, 1);
	gfx_fill(s, rect_make((PANEL_W-width)/2-7, 6, width+14, 18), C_WHITE);
	gfx_text(s, (PANEL_W-width)/2, 19, title, C_BLACK, 1);
}

/* The parts of a page that change while it is used: field I with its focus
 * frame, the status line, and the row of buttons */
static inline Rect user_box_part(int i) { return rect_make(142, 53+i*29, 254, 26); }
static inline Rect user_status_part(void) { return rect_make(12, 188, PANEL_W-24, 20); }
static inline Rect user_buttons_part(void) { return rect_make(8, 211, PANEL_W-16, 34); }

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
/* The account name, as mkuser takes it; upper case is typed as lower. */
enum { NAME_OK, NAME_EMPTY, NAME_BAD, NAME_TAKEN };

static inline int name_check(const char *name)
{
	if (!*name)
		return NAME_EMPTY;
	if (!((*name >= 'a' && *name <= 'z') || *name == '_') || strlen(name) > 31 ||
	    strspn(name, "abcdefghijklmnopqrstuvwxyz0123456789_-") != strlen(name))
		return NAME_BAD;
	return NAME_OK;
}

static inline const char *name_message(int verdict)
{
	switch (verdict) {
	case NAME_EMPTY: return "Type a user name.";
	case NAME_BAD: return "User names: a-z, 0-9, - and _, and a letter first.";
	case NAME_TAKEN: return "That user name is taken. Choose another one.";
	}
	return "";
}

enum { FIRST_NONE, FIRST_DRAW, FIRST_SAVE, FIRST_CANCEL, FIRST_RESTART, FIRST_SHUTDOWN };
typedef struct {
	char name[32];		/* the account */
	char user[32];		/* the name typed for it (rename) */
	int rename;		/* the shipped account, never used: ask for its name too */
	int selected;		/* the whole name is selected: typing replaces it */
	int admin;		/* in group admin: may become root with doas */
	int boot;		/* before its desktop: Restart and Shut Down, nothing else */
	int field;		/* the row with the focus: [name,] new password, verify */
	int down;		/* the button held down (FIRST_SAVE...), or 0 */
	int busy;		/* the button whose work is under way: no input until it ends */
	char pass[PASS_FIELD], again[PASS_FIELD];
	char status[96];
} FirstStep;

enum { FIRST_KEY, FIRST_BACK, FIRST_TAB, FIRST_ENTER, FIRST_ESC, FIRST_CLICK, FIRST_RELEASE };

/* Buttons on the row at y 216-240 */
#define FIRST_RESTART_X 16
#define FIRST_RESTART_W 72
#define FIRST_SHUTDOWN_X 96
#define FIRST_SHUTDOWN_W 90
#define FIRST_CANCEL_X 221
#define FIRST_CANCEL_W 80
#define FIRST_SAVE_X 319
#define FIRST_SAVE_W 76

static inline int first_rows(const FirstStep *f) { return f->rename ? 3 : 2; }

static inline char *first_field(FirstStep *f, int i)
{
	if (f->rename && !i--)
		return f->user;
	return i ? f->again : f->pass;
}

static inline void first_reason(const FirstStep *f, char *line, size_t len)
{
	if (f->rename)
		snprintf(line, len, "You are the administrator: the password guards the system.");
	else if (f->admin)
		snprintf(line, len, "%.16s is an administrator: this password guards the system.", f->name);
	else
		snprintf(line, len, "This password keeps your files private.");
}

static inline void first_button(Surface *s, const FirstStep *f, int id, int x, int w, const char *label)
{
	unsigned flags = id == FIRST_SAVE ? BUTTON_DEFAULT : 0;
	if (f->busy ? f->busy == id : f->down == id) flags |= BUTTON_DOWN;
	else if (f->busy) flags |= BUTTON_DISABLED;
	gfx_button(s, rect_make(x, 216, w, 24), label, flags);
}

static inline void first_draw(Surface *s, const FirstStep *f)
{
	char line[96];
	int row = 0, y = f->rename ? 152 : 134, step = f->rename ? 16 : 18;
	user_frame(s, f->rename ? "Welcome to Copland OS" : "Choose a Password");
	if (f->rename)
		snprintf(line, sizeof line, "Choose your user name and a password.");
	else
		snprintf(line, sizeof line, "Set a password for %.20s to continue.", f->name);
	gfx_text(s, 16, 44, line, C_BLACK, 1);
	if (f->rename) {
		user_box(s, 0, "User name", f->user, 0, f->field == 0 && !f->selected);
		if (f->field == 0 && f->selected) {
			Rect r = rect_make(144, 55, 250, 22);
			gfx_frame(s, rect_inset(r, -2), C_BLACK);
			gfx_fill(s, rect_make(148, 58, gfx_text_width(f->user, 0) + 4, 16), C_BLACK);
			gfx_text(s, 150, 70, f->user, C_WHITE, 0);
		}
		row = 1;
	}
	user_box(s, row, "New password", f->pass, 1, f->field == row);
	user_box(s, row + 1, "Verify password", f->again, 1, f->field == row + 1);
	first_reason(f, line, sizeof line);
	gfx_text(s, 16, y, line, C_BLACK, 0);
	gfx_text(s, 16, y + step, "Use 8 to 64 characters. Passwords are case-sensitive.", C_BLACK, 0);
	if (f->boot && !f->rename)
		gfx_text(s, 16, y + 2 * step, "The desktop starts when the password is set.", C_BLACK, 0);
	gfx_text(s, 16, 202, f->status, C_BLACK, 0);
	if (f->boot) {
		first_button(s, f, FIRST_RESTART, FIRST_RESTART_X, FIRST_RESTART_W, "Restart");
		first_button(s, f, FIRST_SHUTDOWN, FIRST_SHUTDOWN_X, FIRST_SHUTDOWN_W, "Shut Down");
	} else
		first_button(s, f, FIRST_CANCEL, FIRST_CANCEL_X, FIRST_CANCEL_W, "Cancel");
	first_button(s, f, FIRST_SAVE, FIRST_SAVE_X, FIRST_SAVE_W, f->rename ? "OK" : "Save");
}

/* What differs on the screen between two states of the step */
enum { FIRST_PARTS = 5 };
static inline int first_changed(const FirstStep *a, const FirstStep *b, Rect part[FIRST_PARTS])
{
	int n = 0;
	for (int i = 0; i < first_rows(b); i++)
		if ((a->field == i) != (b->field == i) ||
		    strcmp(first_field((FirstStep *)a, i), first_field((FirstStep *)b, i)) ||
		    (b->rename && !i && a->selected != b->selected))
			part[n++] = user_box_part(i);
	if (strcmp(a->status, b->status))
		part[n++] = user_status_part();
	if (a->down != b->down || a->busy != b->busy)
		part[n++] = user_buttons_part();
	return n;
}

static inline void first_clear(FirstStep *f)
{
	pass_wipe(f->pass, sizeof f->pass);
	pass_wipe(f->again, sizeof f->again);
	f->field = f->rename;
	f->selected = 0;
}

static inline void first_error(FirstStep *f, const char *msg)
{
	first_clear(f);
	snprintf(f->status, sizeof f->status, "%s", msg);
}

/* The name was refused: back to it, selected, with the passwords kept */
static inline void first_name_error(FirstStep *f, int verdict)
{
	f->field = 0;
	f->selected = *f->user != 0;
	snprintf(f->status, sizeof f->status, "%s", name_message(verdict));
}

/* The step's work starts (BUTTON) or ends (0) */
static inline void first_busy(FirstStep *f, int button)
{
	f->busy = button;
	f->down = 0;
	snprintf(f->status, sizeof f->status, "%s",
	         button == FIRST_SAVE ? "Setting up your account. One moment..." :
	         button == FIRST_RESTART ? "Restarting..." :
	         button == FIRST_SHUTDOWN ? "Shutting down..." : "");
}

static inline int first_hit(const FirstStep *f, int x, int y)
{
	static const struct { int id, x, w, boot; } b[] = {
		{FIRST_RESTART, FIRST_RESTART_X, FIRST_RESTART_W, 1},
		{FIRST_SHUTDOWN, FIRST_SHUTDOWN_X, FIRST_SHUTDOWN_W, 1},
		{FIRST_CANCEL, FIRST_CANCEL_X, FIRST_CANCEL_W, 0},
		{FIRST_SAVE, FIRST_SAVE_X, FIRST_SAVE_W, -1},
	};
	if (y >= 216 && y < 240)
		for (int i = 0; i < 4; i++)
			if ((b[i].boot < 0 || b[i].boot == !!f->boot) && x >= b[i].x && x < b[i].x + b[i].w)
				return b[i].id;
	return FIRST_NONE;
}

/* Save: what is wrong is said, else FIRST_SAVE */
static inline int first_submit(FirstStep *f)
{
	int verdict = f->rename ? name_check(f->user) : NAME_OK;
	if (verdict != NAME_OK) {
		first_name_error(f, verdict);
		return FIRST_DRAW;
	}
	verdict = pass_check(f->pass, f->again);
	if (verdict != PASS_OK) {
		first_error(f, pass_message(verdict));
		return FIRST_DRAW;
	}
	return FIRST_SAVE;
}

/* One event, in panel coordinates for the mouse. A button is drawn pressed
 * while it is held and acts when it is released on it, as on a Mac.
 * FIRST_SAVE means: an acceptable name, and both password fields hold the
 * same acceptable password, to be set now. */
static inline int first_input(FirstStep *f, int kind, int ch, int x, int y)
{
	if (f->busy)
		return FIRST_NONE;
	char *p = first_field(f, f->field);
	size_t len = strlen(p);
	int rows = first_rows(f);
	switch (kind) {
	case FIRST_KEY:
		if (ch < 32 || ch > 126)
			return FIRST_NONE;
		if (p == f->user) {
			char one[2] = {(char)(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch), 0};
			if (f->selected)
				len = 0;
			if (!strspn(one, "abcdefghijklmnopqrstuvwxyz0123456789_-") || len >= sizeof f->user - 1) {
				snprintf(f->status, sizeof f->status, "%s", len >= sizeof f->user - 1 ?
				         "Use at most 31 characters." : name_message(NAME_BAD));
				return FIRST_DRAW;
			}
			f->selected = 0;
			*f->status = 0;
			ch = *one;
		} else if (len >= PASS_MAX) {
			snprintf(f->status, sizeof f->status, "%s", pass_message(PASS_LONG));
			return FIRST_DRAW;
		}
		p[len] = (char)ch;
		p[len+1] = 0;
		return FIRST_DRAW;
	case FIRST_BACK:
		if (!len)
			return FIRST_NONE;
		p[p == f->user && f->selected ? 0 : len-1] = 0;
		f->selected = 0;
		return FIRST_DRAW;
	case FIRST_TAB:
		f->field = (f->field + (ch < 0 ? rows - 1 : 1)) % rows;
		f->selected = f->rename && !f->field && *f->user;
		return FIRST_DRAW;
	case FIRST_ESC:
		return f->boot ? FIRST_NONE : FIRST_CANCEL;
	case FIRST_CLICK:
		f->down = first_hit(f, x, y);
		if (f->down)
			return FIRST_DRAW;
		for (int i = 0; i < rows; i++)
			if (x >= 144 && x < 394 && y >= 55 + i * 29 && y < 77 + i * 29) {
				f->field = i;
				f->selected = 0;
				return FIRST_DRAW;
			}
		return FIRST_NONE;
	case FIRST_RELEASE: {
		int id = f->down;
		if (!id)
			return FIRST_NONE;
		f->down = 0;
		if (first_hit(f, x, y) != id)
			return FIRST_DRAW;
		return id == FIRST_SAVE ? first_submit(f) : id;
	}
	case FIRST_ENTER:
		/* Return goes on to the next empty field, from the last one it saves */
		if (f->field + 1 < rows && *p && !*first_field(f, f->field + 1)) {
			f->field++;
			f->selected = 0;
			return FIRST_DRAW;
		}
		return first_submit(f);
	}
	return FIRST_NONE;
}

#endif
