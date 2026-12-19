/*
 * clients.c - demo clients of the desktop protocol:
 *   deskclock            an analog clock with the date (integer trig, no FPU)
 *   desktext [-t TITLE] [-w W] [-h H] FILE
 *                        a window showing a text file (arrow keys scroll)
 */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include <linux/input.h>
#include "deskc.h"
#include "wm.h"		/* wm_draw_text_block */

int desk_clock_main(int argc, char **argv)
{
	(void)argc;
	(void)argv;
	signal(SIGUSR1, SIG_IGN);
	DeskConn c;
	if (desk_connect(&c, "Clock") < 0)
		return 1;
	palette_init();
	const int W = 132, H = 150;
	DeskWin *w = desk_window(&c, W, H, c.screen_w - W - 110, c.menubar_h + TITLE_H + 16, "Clock", 0);
	if (!w)
		return 1;
	Surface *s = &w->s;
	int cx = W / 2, cy = 62, r = 54;
	/* the face is drawn once and copied each second; only hands and text
	 * are drawn anew (a full redraw cost ~30 ms a second at 4 MIPS) */
	static uint8_t face[132 * 150];
	Surface fs;
	surface_init(&fs, face, W, H, W);
	gfx_fill(&fs, rect_make(0, 0, W, H), C_WHITE);
	gfx_disc(&fs, cx, cy, r, C_GRAY1);
	gfx_circle(&fs, cx, cy, r, C_BLACK);
	for (int i = 0; i < 60; i += 5) {
		int len = (i % 15) ? 5 : 9;
		gfx_line(&fs, cx + isin60(i) * (r - 2) / 1024, cy - icos60(i) * (r - 2) / 1024,
			 cx + isin60(i) * (r - 2 - len) / 1024, cy - icos60(i) * (r - 2 - len) / 1024, C_BLACK);
	}
	for (;;) {
		time_t t = time(NULL);
		struct tm tm;
		localtime_r(&t, &tm);
		gfx_blit(s, 0, 0, face, W, W, H, NULL);
		int hpos = (tm.tm_hour % 12) * 5 + tm.tm_min / 12;
		for (int d = -1; d <= 1; d++) {	/* thick hands */
			gfx_line(s, cx + d, cy, cx + d + isin60(hpos) * (r * 5 / 10) / 1024,
				 cy - icos60(hpos) * (r * 5 / 10) / 1024, C_BLACK);
			gfx_line(s, cx, cy + d, cx + isin60(tm.tm_min) * (r * 8 / 10) / 1024,
				 cy + d - icos60(tm.tm_min) * (r * 8 / 10) / 1024, C_BLACK);
		}
		gfx_line(s, cx, cy, cx + isin60(tm.tm_sec) * (r - 6) / 1024,
			 cy - icos60(tm.tm_sec) * (r - 6) / 1024, C_RED);
		gfx_disc(s, cx, cy, 2, C_BLACK);
		char line[32];
		strftime(line, sizeof line, "%H:%M:%S", &tm);
		gfx_text(s, (W - gfx_text_width(line, 1)) / 2, cy + r + 16, line, C_BLACK, 1);
		strftime(line, sizeof line, "%a %d %b %Y", &tm);
		gfx_text(s, (W - gfx_text_width(line, 0)) / 2, cy + r + 30, line, C_GRAY5, 0);
		desk_damage(w, rect_make(0, 0, W, H));
		/* sleep to the next second, handling events meanwhile */
		struct timespec ts;
		clock_gettime(CLOCK_REALTIME, &ts);
		int left = 1000 - ts.tv_nsec / 1000000;
		struct desk_event ev;
		while (left > 0) {
			struct timespec a, b;
			clock_gettime(CLOCK_MONOTONIC, &a);
			int e = desk_next_event(&c, &ev, left);
			if (e < 0)
				return 0;
			if (e > 0 && ev.kind == DESK_EV_CLOSE)
				return 0;
			clock_gettime(CLOCK_MONOTONIC, &b);
			left -= (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000;
		}
	}
}

static void text_scrollbar(Surface *s, int thumb, int enabled)
{
	int b = DESK_GROW_SIZE, x = s->w - b, h = s->h;
	gfx_vline(s, x, 0, h, C_BLACK);
	gfx_hline(s, x, s->w, b-1, C_BLACK);
	gfx_hline(s, x, s->w, h-2*b, C_BLACK);
	gfx_hline(s, x, s->w, h-b, C_BLACK);
	for (int i = 0; i < 5; i++) {
		int ink = enabled ? C_BLACK : C_GRAY4;
		gfx_hline(s, x+7-i, x+8+i, 4+i, ink);
		gfx_hline(s, x+7-i, x+8+i, h-b-4-i, ink);
	}
	if (enabled) {
		gfx_fill(s, rect_make(x+1, b, b-1, h-3*b), C_GRAY2);
		Rect r = rect_make(x, thumb, b, b);
		gfx_fill(s, r, C_WHITE);
		gfx_frame(s, r, C_BLACK);
	}
	gfx_frame(s, rect_make(x+3, h-b+3, 7, 7), C_BLACK);
	Rect grip = rect_make(x+6, h-b+6, 7, 7);
	gfx_fill(s, grip, C_WHITE);
	gfx_frame(s, grip, C_BLACK);
}

int desk_text_main(int argc, char **argv)
{
	const char *title = NULL;
	int W = 320, H = 200, opt;
	while ((opt = getopt(argc, argv, "t:w:h:")) != -1)
		switch (opt) {
		case 't': title = optarg; break;
		case 'w': W = atoi(optarg); break;
		case 'h': H = atoi(optarg); break;
		default:
			fprintf(stderr, "usage: desktext [-t title] [-w width] [-h height] file\n");
			return 2;
		}
	if (optind >= argc) {
		fprintf(stderr, "usage: desktext [-t title] [-w width] [-h height] file\n");
		return 2;
	}
	const char *path = argv[optind];
	signal(SIGUSR1, SIG_IGN);
	static char text[16384];
	FILE *f = fopen(path, "r");
	size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
	if (f)
		fclose(f);
	else
		snprintf(text, sizeof text, "Cannot open %s.", path);
	text[n ? n : strlen(text)] = 0;
	if (!title) {
		const char *b = strrchr(path, '/');
		title = b ? b + 1 : path;
	}
	DeskConn c;
	if (desk_connect(&c, title) < 0)
		return 1;
	palette_init();
	/* Keep the grow box reachable on a compact Mac, above the Dock. */
	int max_h = c.screen_h - c.menubar_h - TITLE_H - 50;
	if (W < 180) W = 180;
	if (H < 96) H = 96;
	if (W > c.screen_w - 8) W = c.screen_w - 8;
	if (H > max_h) H = max_h;
	DeskWin *w = desk_window(&c, W, H, -1, -1, title, DESK_WF_ZOOM | DESK_WF_GROW);
	if (!w) return 1;
	Surface *s = &w->s;
	int top = 0, drag = -1, used = 0, reflow = 1;
	const int bar = DESK_GROW_SIZE;
	for (;;) {
		if (reflow) {
			gfx_set_clip(s, rect_make(0, 0, 0, 0));
			used = wm_draw_text_block(s, 10, 6, W - bar - 20, text, C_BLACK) + 12;
			reflow = 0;
		}
		int limit = used > H ? used - H : 0;
		if (top > limit) top = limit;
		if (top < 0) top = 0;
		int travel = H - 4*bar;
		int thumb = bar + (limit ? (int)((long long)top * travel / limit) : 0);
		gfx_set_clip(s, rect_make(0, 0, W, H));
		gfx_fill(s, s->clip, C_WHITE);
		wm_draw_text_block(s, 10, 6 - top, W - bar - 20, text, C_BLACK);
		text_scrollbar(s, thumb, limit > 0);
		desk_damage(w, s->clip);
		for (;;) {
			struct desk_event ev;
			int e = desk_next_event(&c, &ev, -1);
			if (e < 0 || (e > 0 && ev.kind == DESK_EV_CLOSE)) return 0;
			if (!e) continue;
			if (ev.kind == DESK_EV_RESIZE) {
				W = ev.x;
				H = ev.y;
				surface_init(s, s->pix, W, H, s->stride);
				reflow = 1;
				drag = -1;
				break;
			}
			if (ev.kind == DESK_EV_MOUSE_UP || ev.kind == DESK_EV_DEACTIVATE) drag = -1;
			if (ev.kind == DESK_EV_MOUSE_DOWN && ev.x >= W - bar && limit) {
				if (ev.y < bar) top -= FONT_HEIGHT;
				else if (ev.y >= H - 2*bar) top += FONT_HEIGHT;
				else if (ev.y < thumb) top -= H - FONT_HEIGHT;
				else if (ev.y >= thumb + bar) top += H - FONT_HEIGHT;
				else { drag = ev.y - thumb; continue; }
			} else if (ev.kind == DESK_EV_MOUSE_MOVE && drag >= 0 && travel > 0) {
				int y = ev.y - drag - bar;
				top = y <= 0 ? 0 : y >= travel ? limit : (int)((long long)y * limit / travel);
			} else if (ev.kind == DESK_EV_KEY && ev.value) {
				if (ev.code == KEY_DOWN) top += FONT_HEIGHT;
				else if (ev.code == KEY_UP) top -= FONT_HEIGHT;
				else if (ev.code == KEY_PAGEDOWN || ev.code == KEY_SPACE) top += H - FONT_HEIGHT;
				else if (ev.code == KEY_PAGEUP) top -= H - FONT_HEIGHT;
				else if (ev.code == KEY_HOME) top = 0;
				else if (ev.code == KEY_END) top = limit;
				else continue;
			} else continue;
			break;
		}
	}
}

/*
 * deskbench MODE SECONDS: a polled 512x384 window like a Mac's, to measure
 * what polling costs the server (it logs the totals when the window closes).
 *   idle  nothing changes (the cost of comparing)
 *   rows  16 rows change every 100 ms (typing, a blinking caret, a clock)
 *   full  the whole window changes every 100 ms (scrolling, animation)
 */
int desk_bench_main(int argc, char **argv)
{
	const char *mode = argc > 1 ? argv[1] : "idle";
	int secs = argc > 2 ? atoi(argv[2]) : 20;
	signal(SIGUSR1, SIG_IGN);
	DeskConn c;
	if (desk_connect(&c, "Bench") < 0)
		return 1;
	palette_init();
	DeskWin *w = desk_window(&c, 512, 384, -1, -1, "Bench", DESK_WF_POLL);
	if (!w)
		return 1;
	Surface *s = &w->s;
	gfx_fill(s, rect_make(0, 0, 512, 384), C_GRAY3);
	struct timespec t0, t;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (int frame = 0;; frame++) {
		struct desk_event ev;
		if (desk_next_event(&c, &ev, 100) < 0)
			return 0;
		clock_gettime(CLOCK_MONOTONIC, &t);
		if (t.tv_sec - t0.tv_sec >= secs)
			break;
		if (!strcmp(mode, "rows"))
			gfx_fill(s, rect_make(0, (frame * 16) % 384, 512, 16), (uint8_t)frame);
		else if (!strcmp(mode, "full"))
			gfx_fill(s, rect_make(0, 0, 512, 384), (uint8_t)frame);
	}
	return 0;
}
