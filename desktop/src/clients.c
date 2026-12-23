/*
 * clients.c - demo clients of the desktop protocol:
 *   deskclock            an analog clock with the date (integer trig, no FPU)
 *   desktext [-t TITLE] [-w W] [-h H] FILE
 *                        read-only text viewer with selection and copying
 *   deskalert [-t TITLE] [-l FILE] MESSAGE [DETAIL]
 *                        an alert box (alert.h) with OK, and Show Log when
 *                        FILE is given: FILE is read once, at the start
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
#include "prefs.h"
#include "finder.h"
#include "wm.h"
#include "alert.h"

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
		/* Region and Date & Time: 12 or 24 hours, and the date format. */
		prefs_format_time(&tm, 1, line, sizeof line);
		gfx_text(s, (W - gfx_text_width(line, 1)) / 2, cy + r + 16, line, C_BLACK, 1);
		prefs_format_date(&tm, line, sizeof line);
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

/* Keep selection in source bytes. Soft wraps never add line breaks to the
 * clipboard, and only the visible rows need painting after a scroll. */
static char text[16384];
static uint16_t line[sizeof text]; /* start of each row and one end offset */
static int rows;
enum { TEXT_X = 10, TEXT_Y = 8 };

static int text_char(int i)
{
	unsigned char c = text[i];
	int n = c < 0xc2 || c > 0xf4 ? 1 : c < 0xe0 ? 2 : c < 0xf0 ? 3 : 4;
	for (int k = 1; k < n; k++)
		if ((text[i+k] & 0xc0) != 0x80) return 1;
	return n;
}

static void text_wrap(int width)
{
	int i = 0;
	rows = 0;
	while (text[i]) {
		int start = i, space = -1, x = 0;
		line[rows++] = start;
		while (text[i] && text[i] != '\n') {
			if (text[i] == ' ' && i > start && text[i-1] != ' ') space = i;
			int n = text_char(i);
			x += gfx_text_width_n(text+i, n, 0);
			if (x > width && i > start) {
				if (space >= 0) i = space;
				break;
			}
			i += n;
		}
		while (text[i] == ' ') i++;
		if (text[i] == '\n') i++;
	}
	line[rows] = i;
}

static int text_end(int r)
{
	int i = line[r+1];
	if (text[i-1] == '\n') i--;
	while (i > line[r] && text[i-1] == ' ') i--;
	return i;
}

static int text_hit(int x, int y)
{
	if (y < TEXT_Y) return 0;
	int r = (y - TEXT_Y) / FONT_HEIGHT;
	if (r >= rows) return line[rows];
	x -= TEXT_X;
	int i = line[r], end = text_end(r);
	while (i < end) {
		int n = text_char(i), width = gfx_text_width_n(text+i, n, 0);
		if (2*x < width) break;
		x -= width;
		i += n;
	}
	return i;
}

/* Painting a drag only inverts the span traversed since the last event.
 * The short extension at the right marks a selected line break. */
static Rect text_paint(Surface *s, int top, int a, int b, int redraw)
{
	Rect changed = {0};
	int lo = a < b ? a : b, hi = a < b ? b : a;
	for (int r = (top - TEXT_Y) / FONT_HEIGHT; r < rows; r++) {
		int y = TEXT_Y + r * FONT_HEIGHT - top;
		if (y >= s->h) break;
		int start = line[r], end = text_end(r);
		if (redraw) {
			char saved = text[end];
			text[end] = 0;
			gfx_text(s, TEXT_X, y + FONT_ASCENT, text + start, C_BLACK, 0);
			text[end] = saved;
		}
		if (lo >= hi || hi <= start || lo >= line[r+1]) continue;
		int left = lo > start ? (lo < end ? lo : end) : start;
		int right = hi < end ? hi : end;
		int x = TEXT_X + gfx_text_width_n(text+start, left-start, 0);
		int w = gfx_text_width_n(text+left, right-left, 0) + (hi > end && lo <= end ? 4 : 0);
		Rect span = rect_isect(rect_make(x, y, w, FONT_HEIGHT), s->clip);
		if (!rect_empty(span)) {
			gfx_invert(s, span);
			changed = rect_union(changed, span);
		}
	}
	return changed;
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
	gfx_grow_box(s);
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
	FILE *f = fopen(path, "r");
	size_t n = f ? fread(text, 1, sizeof text - 1, f) : 0;
	if (f) {
		fclose(f);
		text[n] = 0;
	} else
		snprintf(text, sizeof text, "Cannot open %s.", path);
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
	int top = 0, drag = -1, reflow = 1;
	int anchor = 0, head = 0, selecting = 0, scroll = 0;
	const int bar = DESK_GROW_SIZE;
	for (;;) {
		if (reflow) {
			text_wrap(W - bar - 2*TEXT_X);
			reflow = 0;
		}
		int used = TEXT_Y + rows*FONT_HEIGHT + FONT_ASCENT + 6;
		int limit = used > H ? used - H : 0;
		if (top > limit) top = limit;
		if (top < 0) top = 0;
		int travel = H - 4*bar;
		int thumb = bar + (limit ? (int)((long long)top * travel / limit) : 0);
		gfx_set_clip(s, rect_make(0, 0, W, H));
		gfx_fill(s, s->clip, C_WHITE);
		text_paint(s, top, anchor, head, 1);
		text_scrollbar(s, thumb, limit > 0);
		desk_damage(w, s->clip);
		unsigned edit = rows ? DESK_EDIT_ALL : 0;
		desk_edit(w, edit | (anchor != head ? DESK_EDIT_COPY : 0));
		for (;;) {
			struct desk_event ev;
			int e = desk_next_event(&c, &ev, scroll ? 90 : -1);
			if (e < 0 || (e > 0 && ev.kind == DESK_EV_CLOSE)) return 0;
			if (!e) {
				top += scroll * FONT_HEIGHT;
				if (top <= 0) top = scroll = 0;
				if (top >= limit) { top = limit; scroll = 0; }
				head = scroll < 0 || !top ? text_hit(0, top) : text_hit(W, top+H-1);
				break;
			}
			if (ev.kind == DESK_EV_RESIZE) {
				W = ev.x;
				H = ev.y;
				surface_init(s, s->pix, W, H, s->stride);
				reflow = 1;
				drag = -1;
				selecting = scroll = 0;
				break;
			}
			if (ev.kind == DESK_EV_DEACTIVATE || (ev.kind == DESK_EV_MOUSE_UP && ev.value == DESK_CANCEL)) {
				drag = -1;
				selecting = scroll = 0;
				continue;
			}
			if (ev.kind == DESK_EV_MENU) {
				if (ev.code == F_ALL) {
					anchor = 0;
					head = line[rows];
					break;
				}
				if (ev.code == F_COPY && head != anchor)
					desk_copy_text(w, text + (anchor < head ? anchor : head), abs(head-anchor));
				continue;
			}
			if (ev.kind == DESK_EV_MOUSE_UP) drag = -1;
			if (ev.kind == DESK_EV_MOUSE_DOWN && !ev.code && ev.x < W - bar) {
				selecting = 1;
				int old = anchor != head;
				anchor = head = text_hit(ev.x, ev.y + top);
				if (!old) continue;
			} else if (selecting && (ev.kind == DESK_EV_MOUSE_MOVE || ev.kind == DESK_EV_MOUSE_UP)) {
				if (ev.kind == DESK_EV_MOUSE_UP) selecting = 0;
				scroll = !selecting ? 0 : ev.y < 0 && top ? -1 : ev.y >= H && top < limit ? 1 : 0;
				int next = ev.y < 0 ? text_hit(0, top) :
				           ev.y >= H ? text_hit(W, top+H-1) : text_hit(ev.x, ev.y + top);
				if (next == head) continue;
				Rect changed = text_paint(s, top, head, next, 0);
				if (!rect_empty(changed)) desk_damage(w, changed);
				if (head == anchor || next == anchor)
					desk_edit(w, edit | (next != anchor ? DESK_EDIT_COPY : 0));
				head = next;
				continue;
			} else if (ev.kind == DESK_EV_SCROLL) top += ev.value * FONT_HEIGHT;
			else if (ev.kind == DESK_EV_MOUSE_DOWN && ev.x >= W - bar && limit) {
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

/* Show Log: desktext with the log through a pipe (it reads its file once) */
static void show_log(const char *title, const char *log, size_t n)
{
	int p[2];
	if (pipe(p) < 0) return;
	pid_t pid = fork();
	if (pid == 0) {
		close(p[1]);
		dup2(p[0], 0);
		if (p[0]) close(p[0]);
		execlp("desktext", "desktext", "-t", title, "-w", "480", "-h", "260", "/proc/self/fd/0", (char *)NULL);
		_exit(127);
	}
	close(p[0]);
	if (pid > 0)
		while (n) {
			ssize_t k = write(p[1], log, n);
			if (k <= 0) break;
			log += k;
			n -= k;
		}
	close(p[1]);
}

static char alert_log[16384];

int desk_alert_main(int argc, char **argv)
{
	const char *title = "Alert", *path = NULL;
	int opt;
	while ((opt = getopt(argc, argv, "t:l:")) != -1)
		switch (opt) {
		case 't': title = optarg; break;
		case 'l': path = optarg; break;
		default:
			fprintf(stderr, "usage: deskalert [-t title] [-l log-file] message [detail]\n");
			return 2;
		}
	if (optind >= argc) {
		fprintf(stderr, "usage: deskalert [-t title] [-l log-file] message [detail]\n");
		return 2;
	}
	signal(SIGUSR1, SIG_IGN);
	signal(SIGCHLD, SIG_IGN);	/* Show Log's viewers: no zombies */
	signal(SIGPIPE, SIG_IGN);
	size_t log_n = 0;
	if (path) {
		FILE *f = fopen(path, "r");
		if (f) {
			log_n = fread(alert_log, 1, sizeof alert_log - 1, f);
			fclose(f);
		}
	}
	Alert a = {.message = argv[optind], .detail = optind + 1 < argc ? argv[optind + 1] : NULL,
		   .has_log = log_n > 0};
	DeskConn c;
	if (desk_connect(&c, title) < 0)
		return 1;
	palette_init();
	alert_layout(&a, c.screen_w - 16 < ALERT_W ? c.screen_w - 16 : ALERT_W);
	if (a.H > c.screen_h - c.menubar_h - TITLE_H - 8)
		a.H = c.screen_h - c.menubar_h - TITLE_H - 8;
	DeskWin *w = desk_window(&c, a.W, a.H, -1, -1, title, 0);
	if (!w) return 1;
	for (;;) {
		alert_draw(&w->s, &a);
		desk_damage(w, rect_make(0, 0, a.W, a.H));
		int r = 0;
		while (!r) {
			struct desk_event ev;
			int e = desk_next_event(&c, &ev, -1);
			if (e < 0 || (e > 0 && ev.kind == DESK_EV_CLOSE)) return 0;
			if (e > 0 && ev.kind == DESK_EV_APPEARANCE) r = -1;
			else if (e > 0) r = alert_event(&a, &ev);
		}
		if (r == ALERT_OK) return 0;
		if (r == ALERT_LOG) {
			char t[96];
			snprintf(t, sizeof t, "%s Log", title);
			show_log(t, alert_log, log_n);
		}
	}
}
