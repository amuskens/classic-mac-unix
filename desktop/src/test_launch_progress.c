/* The Opening dialog (launch_progress.h) without a server: a first launch
 * from the click to its window, a launch with a copy, a second click, a
 * failure, launches that end without a window, the repaint clock, and the
 * dialog drawn at each stage in 1 and 8 bits. Writes launch-*.ppm into DIR.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include "launch_progress.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static int checks;
#define CHECK(x) do { assert(x); checks++; } while (0)

static int alive_pid;
static int alive(uint32_t pid) { return pid == (uint32_t)alive_pid; }

static struct desk_launch msg(int stage, uint32_t token, uint32_t done, uint32_t total)
{
	struct desk_launch m;
	memset(&m, 0, sizeof m);
	m.h.type = DESK_LAUNCH;
	m.stage = stage;
	m.token = token;
	m.done = done;
	m.total = total;
	return m;
}

static struct desk_launch begin(const char *title, uint32_t token, uint32_t pid)
{
	struct desk_launch m = msg(DESK_LS_BEGIN, token, 0, 0);
	snprintf(m.title, sizeof m.title, "%s", title);
	m.pid = pid;
	/* a small icon: a black square with a white middle */
	m.flags = DESK_LF_ICON;
	for (int k = 0; k < 32 * 32; k++) {
		int x = k % 32, y = k / 32;
		if (x >= 4 && x < 28 && y >= 4 && y < 28) {
			m.mask[k / 8] |= 128 >> (k % 8);
			m.pixels[k] = x > 8 && x < 23 && y > 8 && y < 23 ? C_WHITE : C_BLACK;
		}
	}
	return m;
}

static const char *text(Launch *l)
{
	static char buf[160];
	return lp_stage_text(l, buf, sizeof buf);
}

static void shot(const char *dir, const char *name, Launch *l, uint32_t now, int bits)
{
	enum { W = 400, H = 120 };
	static uint8_t pix[W * H];
	gfx_screen_bits = bits;
	memset(pix, C_GRAY3, sizeof pix);
	Surface s;
	surface_init(&s, pix, W, H, W);
	Rect r = lp_rect(W, H);
	uint8_t icon[32 * 32];
	lp_draw(&s, r, l, now, lp_icon(l, icon) ? icon : NULL, 0);
	/* the frame, and nothing outside the dialog */
	CHECK(pix[r.y0 * W + r.x0] == C_BLACK && pix[(r.y1 - 1) * W + r.x1 - 1] == C_BLACK);
	CHECK(pix[(r.y0 - 1) * W + r.x0] == C_GRAY3 && pix[r.y1 * W + r.x1] == C_GRAY3);
	for (int i = 0; bits == 1 && i < W * H; i++)
		if (rect_contains(r, i % W, i / W)) CHECK(pix[i] == C_WHITE || pix[i] == C_BLACK);
	char path[512];
	snprintf(path, sizeof path, "%s/launch-%s-%d.ppm", dir, name, bits);
	FILE *out = fopen(path, "wb");
	assert(out);
	fprintf(out, "P6\n%d %d\n255\n", W, H);
	for (int i = 0; i < W * H; i++)
		fwrite(desk_palette[pix[i]], 1, 3, out);
	fclose(out);
}

static void shots(const char *dir, const char *name, Launch *l, uint32_t now)
{
	shot(dir, name, l, now, 8);
	shot(dir, name, l, now, 1);
	gfx_screen_bits = 8;
}

/* Pixels of the bar's inside that are filled (determinate) */
static int filled(Launch *l, uint32_t now) { return lp_fill(l, now, LP_BAR_W - 2); }

int main(int argc, char **argv)
{
	const char *dir = argc > 1 ? argv[1] : ".";
	palette_init();
	gfx_screen_bits = 8;
	LaunchList L = {.drawn_token = -1};
	int bar_only;
	uint32_t t = 10000;

	/* 1. A first launch of a profile application (desk-app): the
	 * click, the helper, the snapshot Mac's boot and snapshot, its exit,
	 * the clone's restore and the window. */
	struct desk_launch b = begin("SimpleText", 77, 500);
	alive_pid = 500;
	Launch *l = lp_begin(&L, &b, 1, 0, t);
	CHECK(l && L.n == 1 && l->has_icon && !strcmp(l->title, "SimpleText"));
	CHECK(!strcmp(text(l), "Getting ready...") && filled(l, t) < 0);
	CHECK(lp_changed(&L, t, &bar_only) && !bar_only);	/* the first picture */
	CHECK(!lp_changed(&L, t, &bar_only));			/* and nothing new */
	CHECK(lp_due(&L, t) > 0 && lp_due(&L, t) <= LP_POLE_MS);
	shots(dir, "1-begin", l, t);
	/* a second click while it starts: the same dialog */
	struct desk_launch again = begin("SimpleText", 78, 501);
	CHECK(!lp_begin(&L, &again, 1, 0, t) && L.n == 1);
	/* the pole steps four times a second, the bar's inside only */
	t += LP_POLE_MS;
	CHECK(lp_changed(&L, t, &bar_only) && bar_only);
	struct desk_launch m = msg(DESK_LS_START, 77, 0, 0);
	CHECK(lp_message(&L, &m, 0, t) && !strcmp(text(l), "Starting the Mac..."));
	CHECK(!lp_message(&L, &m, 0, t));		/* the same again: no change */
	CHECK(lp_changed(&L, t, &bar_only) && !bar_only);
	/* the snapshot Mac's window (macbox: DESK_WF_PREPARE) */
	t += 2000;
	CHECK(lp_window(&L, 41, "SimpleText", DESK_WF_APP | DESK_WF_PREPARE, t) == l);
	CHECK(l->kind == LK_FIRST && l->first && l->stage == DESK_LS_BOOT);
	CHECK(!strcmp(text(l), "Building snapshot (first launch only)..."));
	/* a helper's late stage does not move it back */
	CHECK(!lp_message(&L, &m, 0, t) && l->stage == DESK_LS_BOOT);
	/* the milestones, and the bar creeping between them, never past the next */
	m = msg(DESK_LS_BOOT, 0, DESK_BOOT_ROM, DESK_BOOT_STEPS);
	CHECK(lp_message(&L, &m, 41, t));
	/* a first launch: the boot has four fifths of the bar, in five steps */
	int w = LP_BAR_W - 2, bw = w * 4 / 5, step = bw / (DESK_BOOT_STEPS + 1);
	CHECK(filled(l, t) == step);
	CHECK(lp_due(&L, t) == LP_CREEP_MS);
	CHECK(filled(l, t + LP_CREEP_T) > step + step / 3 && filled(l, t + LP_CREEP_T) < 2 * step);
	CHECK(filled(l, t + 3600000) == 2 * step - 1);
	shots(dir, "2-first-boot", l, t + 3000);
	lp_changed(&L, t, &bar_only);
	CHECK(lp_changed(&L, t + LP_CREEP_MS, &bar_only) && bar_only);	/* a creeping step */
	m.done = DESK_BOOT_SYSTEM;
	t += 20000;
	CHECK(lp_message(&L, &m, 41, t) && filled(l, t) == 2 * step);
	m.done = DESK_BOOT_RUNNING;
	t += 5000;
	CHECK(lp_message(&L, &m, 41, t) && filled(l, t) == bw * DESK_BOOT_STEPS / (DESK_BOOT_STEPS + 1));
	CHECK(lp_due(&L, t) == LP_CREEP_MS && filled(l, t + 3600000) == bw - 1);
	CHECK(!strcmp(text(l), "Building snapshot: waiting for the application..."));
	/* the snapshot's pages */
	m = msg(DESK_LS_SNAPSHOT, 0, 512, 2048);
	t += 2000;
	CHECK(lp_message(&L, &m, 41, t) && filled(l, t) == bw + (w - bw) / 4);
	CHECK(!strcmp(text(l), "Building snapshot: saving it for quicker launches..."));
	shots(dir, "3-snapshot", l, t);
	/* the snapshot Mac exits; the clone restores it */
	t += 9000;
	CHECK(lp_window_gone(&L, 41, t) && L.n == 1 && !l->win && l->kind == LK_RESTORE);
	CHECK(!strcmp(text(l), "Restoring the snapshot...") && filled(l, t) < 0);
	CHECK(!lp_expire(&L, t + LP_GONE_MS, alive));	/* its launcher still runs */
	CHECK(lp_window(&L, 42, "SimpleText", DESK_WF_APP | DESK_WF_RESTORE, t + 500) == l);
	CHECK(l->kind == LK_RESTORE && !strcmp(text(l), "Restoring the snapshot..."));
	shots(dir, "4-restore", l, t + 500);
	/* a restored Mac passes the milestones again: no boot shown */
	m = msg(DESK_LS_BOOT, 0, DESK_BOOT_SYSTEM, DESK_BOOT_STEPS);
	CHECK(!lp_message(&L, &m, 42, t + 600) && l->stage == DESK_LS_START);
	/* its first window: the end */
	CHECK(lp_window_shown(&L, 42) && L.n == 0 && !lp_front(&L));
	CHECK(lp_changed(&L, t, &bar_only));		/* repaint once to remove it */
	CHECK(!lp_changed(&L, t, &bar_only) && lp_due(&L, t) < 0);

	/* 2. Opening it again: the window is there. No dialog. */
	b = begin("SimpleText", 79, 502);
	CHECK(!lp_begin(&L, &b, 1, 1, t) && L.n == 0);

	/* 3. An application on an external disk: the copy, macbox-local and a
	 * cold boot of a private Mac whose title the Mac spells differently. */
	b = begin("Quill 1.0", 90, 600);
	alive_pid = 600;
	l = lp_begin(&L, &b, 0, 0, t);
	CHECK(l && !l->has_icon);
	m = msg(DESK_LS_COPY, 90, 300 * 1024, 1300 * 1024);
	CHECK(lp_message(&L, &m, 0, t) && filled(l, t) == w * 300 / 1300);
	CHECK(!strcmp(text(l), "Copying to the Mac disk (300 KB)..."));
	shots(dir, "5-copy", l, t);
	m.done = 1300 * 1024;
	CHECK(lp_message(&L, &m, 0, t) && filled(l, t) == w);
	CHECK(!strcmp(text(l), "Copying to the Mac disk (1.2 MB)..."));
	m = msg(DESK_LS_START, 90, 0, 0);
	CHECK(lp_message(&L, &m, 0, t));
	/* another Mac's window (a profile launched from Terminal) is not it... */
	Launch *other = lp_window(&L, 50, "Photoshop", DESK_WF_APP, t);
	/* ...but takes the waiting announced launch: its name differs */
	CHECK(other == l && l->win == 50 && l->kind == LK_COLD);
	CHECK(!strcmp(text(l), "Starting Mac OS..."));
	m = msg(DESK_LS_BOOT, 0, DESK_BOOT_APP, DESK_BOOT_STEPS);
	CHECK(lp_message(&L, &m, 50, t) && !strcmp(text(l), "Starting Quill 1.0..."));
	shots(dir, "6-cold-app", l, t + 1500);
	/* the Mac crashed before a window: desk-app's alert says it */
	CHECK(lp_window_gone(&L, 50, t) && L.n == 1);
	m = msg(DESK_LS_FAIL, 90, 0, 0);
	CHECK(lp_message(&L, &m, 0, t) && L.n == 0);

	/* 4. A failure with a reason: the note stays until OK */
	b = begin("Game", 91, 700);
	alive_pid = 0;
	l = lp_begin(&L, &b, 1, 0, t);
	m = msg(DESK_LS_FAIL, 91, 0, 0);
	snprintf(m.text, sizeof m.text, "The application and its files exceed the 64 MiB staging limit.");
	CHECK(lp_message(&L, &m, 0, t) && l->stage == LP_FAILED);
	CHECK(lp_due(&L, t) < 0 && !lp_expire(&L, t + LP_SILENT_MS * 2, alive));
	CHECK(lp_changed(&L, t, &bar_only) && !bar_only);
	shots(dir, "7-failed", l, t);
	/* further words for it change nothing */
	m = msg(DESK_LS_COPY, 91, 1, 2);
	CHECK(!lp_message(&L, &m, 0, t));
	/* opening it again replaces the note */
	b = begin("Game", 96, 701);
	l = lp_begin(&L, &b, 1, 0, t);
	CHECK(l && L.n == 1 && l->stage == DESK_LS_BEGIN && l->token == 96);
	lp_remove(&L, l);	/* (wm.c: OK on a note) */
	CHECK(L.n == 0);

	/* 5. Ends without a window: the launcher exits (desk-main took it,
	 * an old helper said nothing), or nothing is heard for a minute. */
	b = begin("Note Pad", 92, 800);
	alive_pid = 800;
	l = lp_begin(&L, &b, 1, 0, t);
	CHECK(!lp_expire(&L, t + LP_GONE_MS, alive));
	alive_pid = 0;
	CHECK(!lp_expire(&L, t + LP_GONE_MS - 1, alive) && L.n == 1);
	CHECK(lp_expire(&L, t + LP_GONE_MS, alive) && L.n == 0);
	b = begin("Note Pad", 93, 801);
	alive_pid = 801;
	lp_begin(&L, &b, 1, 0, t);
	CHECK(!lp_expire(&L, t + LP_SILENT_MS - 1, alive));
	CHECK(lp_expire(&L, t + LP_SILENT_MS, alive) && L.n == 0);
	/* END: the shared Mac opened it */
	b = begin("Note Pad", 94, 802);
	lp_begin(&L, &b, 1, 0, t);
	m = msg(DESK_LS_END, 94, 0, 0);
	CHECK(lp_message(&L, &m, 0, t) && L.n == 0);
	/* a Mac nobody announced (desk-app in Terminal) has a dialog of its
	 * own, and it waits for a first launch's clone a moment only */
	l = lp_window(&L, 60, "Speedometer", DESK_WF_APP | DESK_WF_PREPARE, t);
	CHECK(l && !l->token && L.n == 1);
	CHECK(lp_window_gone(&L, 60, t) && !lp_expire(&L, t + LP_GONE_MS - 1, alive));
	CHECK(lp_window(&L, 61, "Speedometer", DESK_WF_APP | DESK_WF_RESTORE, t + 900) == l);
	CHECK(lp_window_shown(&L, 61) && L.n == 0);
	l = lp_window(&L, 62, "Speedometer", DESK_WF_APP, t);
	CHECK(lp_window_gone(&L, 62, t) && lp_expire(&L, t + LP_GONE_MS, alive) && L.n == 0);
	/* a stranger's token, a BEGIN without a name or token */
	m = msg(DESK_LS_COPY, 12345, 1, 2);
	CHECK(!lp_message(&L, &m, 0, t));
	b = begin("", 95, 1);
	CHECK(!lp_begin(&L, &b, 1, 0, t));
	b = begin("X", 0, 1);
	CHECK(!lp_begin(&L, &b, 1, 0, t));
	/* at most LP_MAX: the oldest goes; the newest is shown */
	for (int i = 0; i < LP_MAX + 2; i++) {
		char name[16];
		snprintf(name, sizeof name, "App %d", i);
		b = begin(name, 200 + i, 1);
		CHECK(lp_begin(&L, &b, 1, 0, t));
	}
	CHECK(L.n == LP_MAX && !strcmp(lp_front(&L)->title, "App 5") && !strcmp(L.l[0].title, "App 2"));
	/* a long title is cut by the dialog's edge, not past it */
	l = lp_front(&L);
	snprintf(l->title, sizeof l->title, "A Very Long Application Name That Goes On And On");
	shots(dir, "8-long-title", l, t);
	m = msg(DESK_LS_READY, 205, 0, 0);
	CHECK(lp_message(&L, &m, 0, t) && filled(l, t) == w && !strcmp(text(l), "Opening its window..."));

	printf("launch progress: %d checks passed\n", checks);
	return 0;
}
