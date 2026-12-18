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
	DeskWin *w = desk_window(&c, W, H, -1, -1, title, DESK_WF_ZOOM);
	if (!w)
		return 1;
	/* measure once (nothing is drawn with an empty clip), then draw the
	 * visible slice on every scroll */
	Surface *s = &w->s;
	gfx_set_clip(s, rect_make(0, 0, 0, 0));
	int used = wm_draw_text_block(s, 10, 6, W - 20, text, C_BLACK) + 12;
	int top = 0;
	for (;;) {
		gfx_set_clip(s, rect_make(0, 0, W, H));
		gfx_fill(s, rect_make(0, 0, W, H), C_WHITE);
		wm_draw_text_block(s, 10, 6 - top, W - 20, text, C_BLACK);
		desk_damage(w, rect_make(0, 0, W, H));
		struct desk_event ev;
		int e;
		do {
			e = desk_next_event(&c, &ev, -1);
			if (e < 0 || (e > 0 && ev.kind == DESK_EV_CLOSE))
				return 0;
			if (ev.kind == DESK_EV_RESIZE) {
				W = ev.x;
				H = ev.y;
				surface_init(s, s->pix, W, H, s->stride);
				gfx_set_clip(s, rect_make(0, 0, 0, 0));
				used = wm_draw_text_block(s, 10, 6, W - 20, text, C_BLACK) + 12;
				break;
			}
		} while (!(ev.kind == DESK_EV_KEY && ev.value));
		int step = 0;
		if (ev.code == KEY_DOWN) step = FONT_HEIGHT;
		else if (ev.code == KEY_UP) step = -FONT_HEIGHT;
		else if (ev.code == KEY_PAGEDOWN || ev.code == KEY_SPACE) step = H - FONT_HEIGHT;
		else if (ev.code == KEY_PAGEUP) step = -(H - FONT_HEIGHT);
		top += step;
		if (top > used - H) top = used - H;
		if (top < 0) top = 0;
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
