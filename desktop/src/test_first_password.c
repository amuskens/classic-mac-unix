/* The first-password step (first_password.h) without a server: its input
 * state machine, the password rules shared with the Users panel, and the
 * panel drawn on the smallest and largest screens, in 1 and 8 bits.
 * Writes first-password-*.ppm into DIR.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "first_password.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int checks;
#define CHECK(x) do { assert(x); checks++; } while (0)

static void type(FirstStep *f, const char *text)
{
	for (; *text; text++)
		CHECK(first_input(f, FIRST_KEY, *text, 0, 0) == FIRST_DRAW);
}

static FirstStep step(int boot, int admin)
{
	FirstStep f = {.boot = boot, .admin = admin};
	strcpy(f.name, "mac");
	return f;
}

static FirstStep naming(void)
{
	FirstStep f = step(1, 1);
	strcpy(f.user, "mac");
	f.rename = f.selected = 1;
	return f;
}

/* The mouse goes down and up at X, Y */
static int push(FirstStep *f, int x, int y)
{
	int hit = first_input(f, FIRST_CLICK, 0, x, y);
	if (!f->down) return hit;
	CHECK(hit == FIRST_DRAW);	/* drawn pressed */
	return first_input(f, FIRST_RELEASE, 0, x, y);
}

static int button(int x0, int w) { return x0 + w / 2; }

static void shot(const char *dir, const char *name, int w, int h, int bits, const FirstStep *f)
{
	static uint8_t pix[640 * 480];
	gfx_screen_bits = bits;
	memset(pix, C_GRAY3, sizeof pix);
	assert(w * h <= (int)sizeof pix && PANEL_W <= w && PANEL_H <= h);
	Surface screen, panel;
	surface_init(&screen, pix, w, h, w);
	int x0 = (w - PANEL_W) / 2, y0 = (h - PANEL_H) / 2;
	surface_init(&panel, pix + y0 * w + x0, PANEL_W, PANEL_H, w);
	first_draw(&panel, f);
	int black = 0;
	for (int i = 0; i < w * h; i++) {
		if (bits == 1 && i / w >= y0 && i / w < y0 + PANEL_H && i % w >= x0 && i % w < x0 + PANEL_W)
			assert(pix[i] == C_WHITE || pix[i] == C_BLACK);
		black += pix[i] == C_BLACK;
	}
	CHECK(black > 2000);
	char path[512];
	snprintf(path, sizeof path, "%s/first-password-%s.ppm", dir, name);
	FILE *out = fopen(path, "wb");
	assert(out);
	fprintf(out, "P6\n%d %d\n255\n", w, h);
	for (int i = 0; i < w * h; i++)
		fwrite(desk_palette[pix[i]], 1, 3, out);
	fclose(out);
}

/* After any event, repainting only first_changed()'s parts gives the same
 * picture as drawing the whole panel, and a typed letter costs one field */
static void test_repaint(void)
{
	static uint8_t shown[PANEL_W * PANEL_H], whole[PANEL_W * PANEL_H];
	static const int xs[] = {52, 141, 260, 357, 200, 200, 200, 5};
	static const int ys[] = {228, 228, 228, 228, 65, 95, 122, 5};
	unsigned seed = 1;
	Surface s;
	for (int run = 0; run < 12; run++) {
		gfx_screen_bits = run & 1 ? 1 : 8;
		FirstStep f = step(run % 3 != 0, run & 2);
		strcpy(f.user, "mac");
		f.rename = f.selected = run % 3 == 1;
		surface_init(&s, shown, PANEL_W, PANEL_H, PANEL_W);
		first_draw(&s, &f);
		for (int i = 0; i < 400; i++) {
			FirstStep was = f;
			seed = seed * 1103515245 + 12345;
			unsigned r = seed >> 16;
			int kind = r % 10 < 5 ? FIRST_KEY : (int)(r % 7), at = r / 10 % 8;
			if (first_input(&f, kind, kind == FIRST_KEY ? 32 + r / 10 % 95 : 0, xs[at], ys[at]) == FIRST_SAVE)
				first_busy(&f, FIRST_SAVE);
			else if (f.busy)
				first_busy(&f, 0);
			Rect part[FIRST_PARTS];
			int n = first_changed(&was, &f, part);
			assert(n <= FIRST_PARTS);
			if (kind == FIRST_KEY && !strcmp(was.status, f.status))
				assert(n <= 1);
			surface_init(&s, shown, PANEL_W, PANEL_H, PANEL_W);
			for (int k = 0; k < n; k++) {
				s.clip = part[k];
				first_draw(&s, &f);
			}
			surface_init(&s, whole, PANEL_W, PANEL_H, PANEL_W);
			first_draw(&s, &f);
			CHECK(!memcmp(shown, whole, sizeof whole));
		}
	}
	gfx_screen_bits = 8;
}

int main(int argc, char **argv)
{
	const char *dir = argc > 1 ? argv[1] : ".";
	palette_init();

	/* The rules, as the Users panel applies them too */
	CHECK(pass_check("", "") == PASS_EMPTY);
	CHECK(pass_check("", "something") == PASS_EMPTY);
	CHECK(pass_check("seven77", "seven77") == PASS_SHORT);
	CHECK(pass_check("eight888", "eight888") == PASS_OK);
	CHECK(pass_check("eight888", "eight889") == PASS_MISMATCH);
	CHECK(pass_check("eight888", "") == PASS_MISMATCH);
	CHECK(pass_check("with\ttab", "with\ttab") == PASS_CHARS);
	char long_pass[PASS_FIELD];
	memset(long_pass, 'a', PASS_MAX);
	long_pass[PASS_MAX] = 0;
	CHECK(pass_check(long_pass, long_pass) == PASS_OK);
	long_pass[PASS_MAX] = 'a';
	long_pass[PASS_MAX + 1] = 0;
	CHECK(pass_check(long_pass, long_pass) == PASS_LONG);
	for (int v = PASS_EMPTY; v <= PASS_CHARS; v++)
		CHECK(*pass_message(v) && gfx_text_width(pass_message(v), 0) < PANEL_W - 32);
	CHECK(!*pass_message(PASS_OK));

	test_repaint();

	/* Typing, Tab, Return */
	FirstStep f = step(1, 1);
	CHECK(first_input(&f, FIRST_ENTER, 0, 0, 0) == FIRST_DRAW && !strcmp(f.status, pass_message(PASS_EMPTY)));
	type(&f, "secret");
	CHECK(!strcmp(f.pass, "secret") && f.field == 0);
	CHECK(first_input(&f, FIRST_ENTER, 0, 0, 0) == FIRST_DRAW && f.field == 1);	/* on to Verify */
	type(&f, "secret");
	CHECK(first_input(&f, FIRST_ENTER, 0, 0, 0) == FIRST_DRAW);
	CHECK(!strcmp(f.status, pass_message(PASS_SHORT)) && !*f.pass && !*f.again && f.field == 0);
	type(&f, "correct horse");
	CHECK(first_input(&f, FIRST_TAB, 0, 0, 0) == FIRST_DRAW && f.field == 1);
	type(&f, "correct house");
	CHECK(first_input(&f, FIRST_ENTER, 0, 0, 0) == FIRST_DRAW);
	CHECK(!strcmp(f.status, pass_message(PASS_MISMATCH)) && !*f.pass && !*f.again);
	type(&f, "correct horse");
	CHECK(first_input(&f, FIRST_BACK, 0, 0, 0) == FIRST_DRAW && !strcmp(f.pass, "correct hors"));
	CHECK(first_input(&f, FIRST_KEY, 'e', 0, 0) == FIRST_DRAW);
	CHECK(first_input(&f, FIRST_KEY, 0, 0, 0) == FIRST_NONE);	/* an arrow key */
	CHECK(first_input(&f, FIRST_KEY, '\n', 0, 0) == FIRST_NONE);
	CHECK(first_input(&f, FIRST_KEY, 0xe9, 0, 0) == FIRST_NONE);
	first_input(&f, FIRST_TAB, 0, 0, 0);
	type(&f, "correct horse");
	CHECK(first_input(&f, FIRST_ENTER, 0, 0, 0) == FIRST_SAVE);
	CHECK(!strcmp(f.pass, "correct horse") && !strcmp(f.again, "correct horse"));
	first_clear(&f);
	CHECK(!*f.pass && !*f.again && f.field == 0);
	CHECK(first_input(&f, FIRST_BACK, 0, 0, 0) == FIRST_NONE);

	/* At most PASS_MAX characters, and it says so */
	f = step(1, 0);
	for (int i = 0; i < PASS_MAX; i++)
		CHECK(first_input(&f, FIRST_KEY, 'x', 0, 0) == FIRST_DRAW);
	CHECK(!*f.status);
	CHECK(first_input(&f, FIRST_KEY, 'x', 0, 0) == FIRST_DRAW);
	CHECK(strlen(f.pass) == PASS_MAX && !strcmp(f.status, pass_message(PASS_LONG)));

	/* No way out but the buttons: Escape and Cancel do nothing before a session */
	f = step(1, 1);
	CHECK(first_input(&f, FIRST_ESC, 0, 0, 0) == FIRST_NONE);
	CHECK(push(&f, button(FIRST_CANCEL_X, FIRST_CANCEL_W), 228) == FIRST_NONE);
	CHECK(push(&f, button(FIRST_RESTART_X, FIRST_RESTART_W), 228) == FIRST_RESTART);
	CHECK(push(&f, button(FIRST_SHUTDOWN_X, FIRST_SHUTDOWN_W), 228) == FIRST_SHUTDOWN);
	CHECK(push(&f, button(FIRST_RESTART_X, FIRST_RESTART_W), 215) == FIRST_NONE);
	CHECK(first_input(&f, FIRST_CLICK, 0, 5, 5) == FIRST_NONE);
	CHECK(first_input(&f, FIRST_CLICK, 0, 200, 90) == FIRST_DRAW && f.field == 1);
	CHECK(first_input(&f, FIRST_CLICK, 0, 200, 60) == FIRST_DRAW && f.field == 0);
	CHECK(push(&f, button(FIRST_SAVE_X, FIRST_SAVE_W), 228) == FIRST_DRAW &&
	      !strcmp(f.status, pass_message(PASS_EMPTY)));
	type(&f, "Copland-test1");
	first_input(&f, FIRST_CLICK, 0, 200, 90);
	type(&f, "Copland-test1");
	CHECK(push(&f, button(FIRST_SAVE_X, FIRST_SAVE_W), 228) == FIRST_SAVE);
	/* During a session (password emptied by root): Cancel, no power buttons */
	f = step(0, 1);
	CHECK(first_input(&f, FIRST_ESC, 0, 0, 0) == FIRST_CANCEL);
	CHECK(push(&f, button(FIRST_CANCEL_X, FIRST_CANCEL_W), 228) == FIRST_CANCEL);
	CHECK(push(&f, button(FIRST_RESTART_X, FIRST_RESTART_W), 228) == FIRST_NONE);
	CHECK(push(&f, button(FIRST_SHUTDOWN_X, FIRST_SHUTDOWN_W), 228) == FIRST_NONE);

	/* A button acts when released on it, and not when released elsewhere */
	f = step(1, 1);
	CHECK(first_input(&f, FIRST_CLICK, 0, button(FIRST_RESTART_X, FIRST_RESTART_W), 228) == FIRST_DRAW &&
	      f.down == FIRST_RESTART);
	CHECK(first_input(&f, FIRST_RELEASE, 0, 5, 5) == FIRST_DRAW && !f.down);
	CHECK(first_input(&f, FIRST_RELEASE, 0, button(FIRST_RESTART_X, FIRST_RESTART_W), 228) == FIRST_NONE);
	/* Busy: nothing is taken until the work ends */
	first_busy(&f, FIRST_SHUTDOWN);
	CHECK(*f.status && first_input(&f, FIRST_KEY, 'x', 0, 0) == FIRST_NONE && !*f.pass);
	CHECK(push(&f, button(FIRST_RESTART_X, FIRST_RESTART_W), 228) == FIRST_NONE);
	first_busy(&f, 0);
	CHECK(push(&f, button(FIRST_RESTART_X, FIRST_RESTART_W), 228) == FIRST_RESTART);

	/* The first start: a user name too, "mac" unless another is typed */
	f = naming();
	first_input(&f, FIRST_TAB, 0, 0, 0);
	type(&f, "Copland-test1");
	CHECK(first_input(&f, FIRST_ENTER, 0, 0, 0) == FIRST_DRAW && f.field == 2);
	type(&f, "Copland-test1");
	CHECK(first_input(&f, FIRST_ENTER, 0, 0, 0) == FIRST_SAVE && !strcmp(f.user, "mac"));
	f = naming();
	type(&f, "Clarus");		/* replaces the selected name, in lower case */
	CHECK(!strcmp(f.user, "clarus") && !f.selected);
	CHECK(first_input(&f, FIRST_KEY, ' ', 0, 0) == FIRST_DRAW && !strcmp(f.user, "clarus") &&
	      !strcmp(f.status, name_message(NAME_BAD)));
	CHECK(first_input(&f, FIRST_ENTER, 0, 0, 0) == FIRST_DRAW && f.field == 1);
	type(&f, "Copland-test1");
	first_input(&f, FIRST_TAB, 0, 0, 0);
	type(&f, "Copland-test1");
	CHECK(push(&f, button(FIRST_SAVE_X, FIRST_SAVE_W), 228) == FIRST_SAVE);
	CHECK(first_input(&f, FIRST_TAB, 0, 0, 0) == FIRST_DRAW && f.field == 0 && f.selected);
	CHECK(first_input(&f, FIRST_TAB, -1, 0, 0) == FIRST_DRAW && f.field == 2);
	first_error(&f, pass_message(PASS_MISMATCH));
	CHECK(f.field == 1 && !strcmp(f.user, "clarus"));
	f = naming();
	CHECK(first_input(&f, FIRST_BACK, 0, 0, 0) == FIRST_DRAW && !*f.user);
	CHECK(push(&f, button(FIRST_SAVE_X, FIRST_SAVE_W), 228) == FIRST_DRAW &&
	      !strcmp(f.status, name_message(NAME_EMPTY)));
	for (int i = 0; i < 40; i++) first_input(&f, FIRST_KEY, 'a', 0, 0);
	CHECK(strlen(f.user) == 31 && name_check(f.user) == NAME_OK);
	CHECK(name_check("1st") == NAME_BAD && name_check("-x") == NAME_BAD && name_check("a:b") == NAME_BAD &&
	      name_check("Root") == NAME_BAD && name_check("a_b-9") == NAME_OK);
	for (int v = NAME_EMPTY; v <= NAME_TAKEN; v++)
		CHECK(*name_message(v) && gfx_text_width(name_message(v), 0) < PANEL_W - 32);
	{
		char text[96];
		first_reason(&f, text, sizeof text);
		CHECK(16 + gfx_text_width(text, 0) <= PANEL_W - 12);
	}

	/* Every line fits the panel, also for a long account name */
	FirstStep wide = step(1, 1);
	strcpy(wide.name, "abcdefghijklmnopqrstuvwxyz01234");
	char line[96];
	first_reason(&wide, line, sizeof line);
	CHECK(16 + gfx_text_width(line, 0) <= PANEL_W - 12);
	wide.admin = 0;
	first_reason(&wide, line, sizeof line);
	CHECK(16 + gfx_text_width(line, 0) <= PANEL_W - 12);
	snprintf(line, sizeof line, "Set a password for %.20s to continue.", wide.name);
	CHECK(16 + gfx_text_width(line, 1) <= PANEL_W - 12);
	CHECK(16 + gfx_text_width("Use 8 to 64 characters. Passwords are case-sensitive.", 0) <= PANEL_W - 12);
	CHECK(16 + gfx_text_width("The desktop starts when the password is set.", 0) <= PANEL_W - 12);
	CHECK(FIRST_RESTART_X + FIRST_RESTART_W < FIRST_SHUTDOWN_X &&
	      FIRST_SHUTDOWN_X + FIRST_SHUTDOWN_W < FIRST_SAVE_X && FIRST_SAVE_X + FIRST_SAVE_W <= PANEL_W - 12);
	CHECK(gfx_text_width("Shut Down", 1) + 12 <= FIRST_SHUTDOWN_W);

	/* Who has no password: fails closed (no file, no entry), first entry wins */
	static const struct { const char *shadow, *name; int none; } shadows[] = {
		{"root:!:1::::::\nmac::19000:0:99999:7:::\n", "mac", 1},
		{"mac:$5$salt$hash:19000:0:99999:7:::\n", "mac", 0},
		{"mac:!:19000::::::\n", "mac", 0},		/* locked: login refuses */
		{"mac:", "mac", 1},
		{"mac:\n", "mac", 1},
		{"macintosh:$5$x$y:1::::::\nmac::1::::::\n", "mac", 1},
		{"mac::1::::::\nmacintosh:$5$x$y:1::::::\n", "macintosh", 0},
		{"root:!:1::::::\n", "mac", 1},		/* no entry */
		{"", "mac", 1},
		{"mac::1::::::\nmac:$5$x$y:1::::::\n", "mac", 1},
		{"mac:$5$x$y:1::::::\n", "", 1},
	};
	for (size_t i = 0; i < sizeof shadows / sizeof *shadows; i++) {
		FILE *sf = fmemopen((void *)shadows[i].shadow, strlen(shadows[i].shadow), "r");
		if (!*shadows[i].shadow) sf = fopen("/dev/null", "r");
		assert(sf);
		CHECK(shadow_no_password(sf, shadows[i].name) == shadows[i].none);
		fclose(sf);
	}
	CHECK(shadow_no_password(NULL, "mac") == 1);	/* /etc/shadow unreadable */
	{
		/* a line longer than the buffer that ends in "mac::" is not mac's */
		static char longline[2048];
		memset(longline, 'x', 511);	/* fgets stops after 511 */
		strcpy(longline + 511, "mac::\nmac:$5$x$y:1::::::\n");
		FILE *sf = fmemopen(longline, strlen(longline), "r");
		assert(sf);
		CHECK(shadow_no_password(sf, "mac") == 0);
		fclose(sf);
	}
	CHECK(strstr(first_failure(1), "read-only") && !strstr(first_failure(0), "read-only"));
	CHECK(16 + gfx_text_width(first_failure(1), 0) <= PANEL_W - 12);
	CHECK(16 + gfx_text_width(first_failure(0), 0) <= PANEL_W - 12);

	f = step(1, 1);
	type(&f, "Copland");
	snprintf(f.status, sizeof f.status, "%s", pass_message(PASS_MISMATCH));
	shot(dir, "512x342-1bit", 512, 342, 1, &f);
	shot(dir, "640x480-8bit", 640, 480, 8, &f);
	f = step(0, 0);
	shot(dir, "session-512x342-1bit", 512, 342, 1, &f);
	f = naming();
	shot(dir, "name-512x342-1bit", 512, 342, 1, &f);
	shot(dir, "name-640x480-8bit", 640, 480, 8, &f);
	strcpy(f.user, "clarus");
	first_clear(&f);
	first_busy(&f, FIRST_SAVE);
	shot(dir, "busy-640x480-8bit", 640, 480, 8, &f);
	f.down = 0;
	first_busy(&f, FIRST_RESTART);
	shot(dir, "restart-512x342-1bit", 512, 342, 1, &f);
	gfx_screen_bits = 8;
	printf("first password: %d checks passed\n", checks);
	return 0;
}
