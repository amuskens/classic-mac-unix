/* The Bluebox at login (bluebox_login.h, bluebox_pref.h) without a server:
 * which Macs start it at login, a boot from desk's start to "ready" with a
 * crash and restart on the way, a supervisor that gives up, a Bluebox that
 * stops reporting, Skip, the wait for the last session's Bluebox, the
 * repaint clock, and the startup picture with the panel at each step on a
 * 640x480 8-bit and a 512x342 1-bit screen. Writes bluebox-*.ppm into DIR.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "bluebox_login.h"
#include "bluebox_pref.h"
#include "wm.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int checks;
#define CHECK(x) do { assert(x); checks++; } while (0)

/* startup.c's only call out of it: keep the desktop palette */
int plat_startup_palette(const uint8_t (*rgb)[3]) { (void)rgb; return 0; }

static struct desk_launch msg(int stage, uint32_t done, uint32_t total)
{
	struct desk_launch m;
	memset(&m, 0, sizeof m);
	m.h.type = DESK_LAUNCH;
	m.stage = stage;
	m.done = done;
	m.total = total;
	return m;
}

static int filled(BlueboxLogin *b, uint32_t now) { return bl_fill(b, now, BL_BAR_W - 2); }

/* The whole screen: the startup picture and the panel, as wm.c draws it */
static void shot(const char *dir, const char *name, BlueboxLogin *b, uint32_t now, int w, int h, int bits)
{
	static uint8_t pix[640 * 480];
	gfx_screen_bits = bits;
	Surface s;
	surface_init(&s, pix, w, h, w);
	startup_draw(&s);
	int top, bottom;
	startup_art_rows(&s, &top, &bottom);
	Rect r = bl_rect(w, h, top, bottom);
	CHECK(r.x0 >= 0 && r.y0 >= 0 && r.x1 <= w && r.y1 <= h);
	bl_draw(&s, r, b, now, 0);
	CHECK(pix[r.y0 * w + r.x0] == C_BLACK && pix[(r.y1 - 1) * w + r.x1 - 1] == C_BLACK);
	for (int i = 0; bits == 1 && i < w * h; i++)
		if (rect_contains(r, i % w, i / w)) CHECK(pix[i] == C_WHITE || pix[i] == C_BLACK);
	char path[512];
	snprintf(path, sizeof path, "%s/bluebox-%s-%dx%d-%d.ppm", dir, name, w, h, bits);
	FILE *out = fopen(path, "wb");
	assert(out);
	fprintf(out, "P6\n%d %d\n255\n", w, h);
	for (int i = 0; i < w * h; i++)
		fwrite(desk_palette[pix[i]], 1, 3, out);
	fclose(out);
}

static void shots(const char *dir, const char *name, BlueboxLogin *b, uint32_t now)
{
	shot(dir, name, b, now, 640, 480, 8);
	shot(dir, name, b, now, 512, 342, 1);
	gfx_screen_bits = 8;
}

static void rules(void)
{
	const char *why;
	const char *def = "root=PARTLABEL=Copland-x rootfstype=ext2 ro rootwait init=/init console=tty0 console=ttyS0 macbox desktop\n";
	const char *demand = "root=PARTLABEL=Copland-x rootfstype=ext2 ro rootwait init=/init console=tty0 console=ttyS0 desktop\n";
	/* the Quadra 800 (64 MB) and a 32 MB IIci: as the console login did */
	CHECK(bluebox_login_rule(def, 65536 - 2000, BLUEBOX_AVAILABLE, BLUEBOX_LOGIN_AUTO, &why) && strstr(why, "macbox"));
	CHECK(bluebox_login_rule(def, 32768 - 1500, BLUEBOX_PREFERRED, BLUEBOX_LOGIN_AUTO, &why));
	/* the IIcx (16 MB, MemTotal ~15.9 MB): on demand, with or without the word */
	CHECK(!bluebox_login_rule(def, 15948, BLUEBOX_AVAILABLE, BLUEBOX_LOGIN_AUTO, &why) && strstr(why, "25 MB"));
	CHECK(!bluebox_login_rule(demand, 15948, BLUEBOX_AVAILABLE, BLUEBOX_LOGIN_AUTO, &why) && strstr(why, "on demand"));
	/* ... unless showmac, or the owner's setting says on */
	char show[256];
	snprintf(show, sizeof show, "%.*s showmac\n", (int)strlen(def) - 1, def);
	CHECK(bluebox_login_rule(show, 15948, BLUEBOX_AVAILABLE, BLUEBOX_LOGIN_AUTO, &why) && strstr(why, "showmac"));
	CHECK(bluebox_login_rule(demand, 15948, BLUEBOX_AVAILABLE, BLUEBOX_LOGIN_ON, &why) && strstr(why, "on"));
	/* a MAC_ON_DEMAND image on a big Mac: on demand */
	CHECK(!bluebox_login_rule(demand, 130000, BLUEBOX_AVAILABLE, BLUEBOX_LOGIN_AUTO, &why));
	/* off wins over the word; no Bluebox (the Duo, 12 MB) and safe mode win over on */
	CHECK(!bluebox_login_rule(def, 130000, BLUEBOX_AVAILABLE, BLUEBOX_LOGIN_OFF, &why) && strstr(why, "off"));
	CHECK(!bluebox_login_rule(def, 11000, BLUEBOX_NONE, BLUEBOX_LOGIN_ON, &why) && strstr(why, "too little"));
	char safe[256];
	snprintf(safe, sizeof safe, "%.*s copland.safe\n", (int)strlen(def) - 1, def);
	CHECK(!bluebox_login_rule(safe, 130000, BLUEBOX_AVAILABLE, BLUEBOX_LOGIN_ON, &why) && strstr(why, "safe"));
	/* MemTotal unknown: the word decides; words, not substrings */
	CHECK(bluebox_login_rule(def, -1, BLUEBOX_AVAILABLE, BLUEBOX_LOGIN_AUTO, &why));
	CHECK(!bluebox_login_rule("console=tty0 macboxx desktop nomacbox", 130000, BLUEBOX_AVAILABLE, BLUEBOX_LOGIN_AUTO, &why));
	CHECK(bluebox_word("a\tmacbox\n", "macbox") && !bluebox_word("", "macbox") && !bluebox_word(NULL, "macbox"));
}

int main(int argc, char **argv)
{
	const char *dir = argc > 1 ? argv[1] : ".";
	palette_init();
	gfx_screen_bits = 8;
	rules();

	BlueboxLogin B, *b = &B;
	int bar_only;
	uint32_t t = 30000, stall = 240000;
	struct desk_launch m;

	/* 1. A cold boot from desk's start to "ready", with a crash on the way */
	bl_begin(b, t, stall, 0);
	CHECK(bl_active(b) && b->state == BL_STARTING && b->step == BLS_START);
	CHECK(!strcmp(bl_text(b), "Starting the Bluebox..."));
	CHECK(bl_changed(b, t, &bar_only) && !bar_only);
	CHECK(!bl_changed(b, t, &bar_only));
	CHECK(bl_due(b, t) == BL_CREEP_MS);
	CHECK(filled(b, t) == 0);
	shots(dir, "1-start", b, t);
	/* the bar creeps, never into the next step */
	CHECK(filled(b, t + 60000) > 0 && filled(b, t + 3000000) < (BL_BAR_W - 2) / BLS_STEPS);
	/* a message from another window, or before the window: nothing */
	m = msg(DESK_LS_BOOT, DESK_BOOT_ROM, DESK_BOOT_STEPS);
	CHECK(!bl_message(b, 7, &m, t));
	t += 90000;	/* (the IIcx: 106 s from the menu to the window) */
	CHECK(bl_window(b, 7, t) && b->step == BLS_WINDOW && b->win == 7);
	CHECK(!bl_window(b, 8, t));		/* only one Bluebox */
	CHECK(bl_changed(b, t, &bar_only) && !bar_only);
	t += 9000;
	CHECK(bl_message(b, 7, &m, t) && b->step == BLS_ROM);
	CHECK(!bl_message(b, 7, &m, t));	/* again: no change */
	shots(dir, "2-rom", b, t);
	/* it crashes: its supervisor starts a fresh one; the steps start over */
	CHECK(!bl_window_gone(b, 8, t));
	CHECK(bl_window_gone(b, 7, t + 5000) && b->win == 0 && b->restarts == 1 && b->step == BLS_START);
	CHECK(strstr(bl_text(b), "quit unexpectedly") != NULL);
	shots(dir, "3-restart", b, t + 5000);
	t += 30000;
	CHECK(bl_window(b, 9, t) && b->step == BLS_WINDOW);
	m = msg(DESK_LS_BOOT, DESK_BOOT_ROM, DESK_BOOT_STEPS);
	CHECK(bl_message(b, 9, &m, t += 8000));
	m.done = DESK_BOOT_SYSTEM;
	CHECK(bl_message(b, 9, &m, t += 40000) && b->step == BLS_SYSTEM);
	shots(dir, "4-system", b, t + 10000);
	/* a late, lower milestone never moves the bar back */
	m.done = DESK_BOOT_ROM;
	CHECK(!bl_message(b, 9, &m, t) && b->step == BLS_SYSTEM);
	m.done = DESK_BOOT_APP;
	CHECK(bl_message(b, 9, &m, t += 15000) && b->step == BLS_FINDER);
	m.done = DESK_BOOT_RUNNING;
	CHECK(bl_message(b, 9, &m, t += 10000) && b->step == BLS_RUNNING);
	shots(dir, "5-running", b, t + 4000);
	int before = filled(b, t + 4000);
	CHECK(before > (BL_BAR_W - 2) * 5 / 6 - 2 && before < BL_BAR_W - 2);
	/* no timer ends it: still waiting long after the last step, under the stall */
	CHECK(!bl_tick(b, t + stall - 1) && bl_active(b));
	m = msg(DESK_LS_READY, 0, 0);
	CHECK(bl_message(b, 9, &m, t += 6000) && b->state == BL_READY && !bl_active(b));
	CHECK(filled(b, t) == BL_BAR_W - 2 && bl_due(b, t) < 0);
	shots(dir, "6-ready", b, t);
	/* after it: the supervisor's exit, a gone window or a message change nothing */
	CHECK(!bl_exited(b, 1, 1, 0) && !bl_window_gone(b, 9, t) && !bl_message(b, 9, &m, t) && b->state == BL_READY);

	/* 2. The supervisor exits before "ready": the note says why */
	bl_begin(b, t, stall, 0);
	CHECK(bl_window(b, 3, t + 1000));
	CHECK(bl_exited(b, 1, 1, 0) && b->state == BL_FAILED && !bl_active(b));
	CHECK(strstr(b->why, "crashed too often") && strstr(b->why, "/var/log/macbox.log"));
	char why[BL_WHY];
	bl_exit_reason(why, sizeof why, 1, 9, 0);
	CHECK(strstr(why, "sandbox refused"));
	bl_exit_reason(why, sizeof why, 1, 0, 0);
	CHECK(strstr(why, "before it was ready"));
	bl_exit_reason(why, sizeof why, 0, 0, 9);
	CHECK(strstr(why, "signal 9"));
	/* the Mac's own failure text */
	bl_begin(b, t, stall, 0);
	bl_window(b, 3, t);
	m = msg(DESK_LS_FAIL, 0, 0);
	snprintf(m.text, sizeof m.text, "No System Folder.");
	CHECK(bl_message(b, 3, &m, t) && b->state == BL_FAILED && !strcmp(b->why, "No System Folder."));

	/* 3. It reports nothing for the stall time: the wait ends, the Mac goes on */
	bl_begin(b, t, stall, 0);
	CHECK(bl_window(b, 4, t + 20000));
	CHECK(!bl_tick(b, t + 20000 + stall - 1));
	CHECK(bl_due(b, t + 20000 + stall - 100) == 100);
	CHECK(bl_due(b, t + 20000 + stall) == 0);
	CHECK(bl_tick(b, t + 20000 + stall) && b->state == BL_FAILED && strstr(b->why, "no progress for 240 seconds"));
	CHECK(!bl_tick(b, t + 20000 + stall + 1));
	/* each step restarts the clock */
	bl_begin(b, t, stall, 0);
	bl_window(b, 4, t + stall - 1000);
	CHECK(!bl_tick(b, t + stall + 1000) && bl_active(b));

	/* 4. Skip: the wait ends at once and nothing later reopens it */
	bl_begin(b, t, stall, 0);
	bl_window(b, 5, t);
	bl_skip(b);
	CHECK(b->state == BL_SKIPPED && !bl_active(b));
	m = msg(DESK_LS_READY, 0, 0);
	CHECK(!bl_message(b, 5, &m, t) && !bl_tick(b, t + stall * 2) && b->state == BL_SKIPPED);

	/* 5. The last session's Bluebox still shuts down */
	bl_begin(b, t, 30000, 1);
	CHECK(b->state == BL_WAIT_OLD && bl_active(b) && strstr(bl_text(b), "shut down"));
	CHECK(!bl_window(b, 6, t));		/* (the old one's window is not ours) */
	CHECK(filled(b, t + 10000) == 0);
	shots(dir, "0-wait-old", b, t + 1000);
	bl_spawned(b, t + 5000);
	CHECK(b->state == BL_STARTING && b->t_step == t + 5000 && bl_window(b, 6, t + 6000));
	bl_begin(b, t, 30000, 1);
	CHECK(bl_tick(b, t + 30000) && b->state == BL_FAILED && strstr(b->why, "did not shut down"));

	/* 6. Where the panel goes */
	Rect r = bl_rect(640, 480, 102, 102 + 298 + 4);
	CHECK(r.y0 == 102 + 302 + 8 && r.y1 <= 480);
	r = bl_rect(512, 384, 54, 54 + 302);
	CHECK(r.y1 <= 54 && r.y0 >= 0);
	r = bl_rect(512, 342, 33, 33 + 302);
	CHECK(r.y1 == 342 - 4);
	CHECK(rect_contains(r, bl_skip_rect(r).x0, bl_skip_rect(r).y0) &&
	      rect_contains(r, bl_skip_rect(r).x1 - 1, bl_skip_rect(r).y1 - 1));
	CHECK(bl_bar(r).x1 < bl_skip_rect(r).x0);

	printf("test_bluebox_login: %d checks passed\n", checks);
	return 0;
}
