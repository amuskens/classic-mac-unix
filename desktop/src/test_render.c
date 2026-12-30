/*
 * test_render.c - host-side test of the window manager (no Linux needed):
 * drives wm.c with scripted pointer input on an in-memory screen and writes
 * PPM screenshots. Checks the painting invariants:
 *   - repainting everything from scratch gives the same pixels as the
 *     incremental painting did (no stale or missing damage);
 *   - polled windows pick up changes in their buffer and translate palettes.
 *
 *   make -C desktop test
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include "printconf.h"
#include "wm.h"
#include "restrict.h"
#include "finder.h"
#include "mission.h"
#include "dockprefs.h"
#include "panels.h"
#include "settings.h"
#include "rom_note.h"
#include "launch_progress.h"
#include "power_screen.h"
#include "about_mem.h"

static int preferences = -1;
int settings_directory(void) { return dup(preferences); }

static Surface scr;
static int events, closes, commands[16], ncommands;
static Win *closed_win;
static struct desk_event last_scroll, last_move_event;
/* the events of the multi-Mac part: who got what */
static struct { Win *w; int kind, code, value; } evlog[512];
static int nev;

static int count_ev(Win *w, int kind, int code, int value)
{
	int n = 0;
	for (int i = 0; i < nev; i++)
		if (evlog[i].w == w && evlog[i].kind == kind && (code < 0 || evlog[i].code == code) &&
		    (value < 0 || evlog[i].value == value))
			n++;
	return n;
}

void plat_event(Win *w, struct desk_event *ev)
{
	if (w->kind == WK_DOCK) {
		dock_prefs_event(w,ev);
		if (ev->kind == DESK_EV_CLOSE) wm_free_server_window(w);
		return;
	}
	if (w->kind == WK_PREFS) {
		panels_event(w,ev);
		if (ev->kind == DESK_EV_CLOSE) wm_free_server_window(w);
		return;
	}
	if (w->kind == WK_MISSION) {
		mission_event(w,ev);
		if (ev->kind == DESK_EV_CLOSE) wm_free_server_window(w);
		return;
	}
	events++;
	if (ev->kind == DESK_EV_SCROLL) last_scroll = *ev;
	if (ev->kind == DESK_EV_MOUSE_MOVE) last_move_event = *ev;
	if (nev < 512)
		evlog[nev++] = (typeof(evlog[0])){ w, ev->kind, ev->code, ev->value };
	if (ev->kind == DESK_EV_CLOSE) {
		closes++;
		closed_win = w;
	}
}
void plat_command(int cmd) { if (ncommands < 16) commands[ncommands++] = cmd; }
/* The registered applications plat_apps reports (appreg.h). */
static const char *test_apps[4];
static int ntest_apps;
int plat_apps(char names[][32], int max)
{
	int n = ntest_apps < max ? ntest_apps : max;
	for (int k = 0; k < n; k++) snprintf(names[k], 32, "%s", test_apps[k]);
	return n;
}
static int forced_id, force_count, force_error;
int plat_app_pid(const Win *w) { return (int)(uintptr_t)w->cl; }
int plat_force_quit(const Win *w)
{
	force_count++;
	forced_id = w->id;
	return force_error;
}
static int have_text;
const uint8_t *plat_paste_text(size_t *n) { *n = have_text; return (const uint8_t *)"1"; }
void plat_panel_open(const char *name) {}
int plat_startup_palette(const uint8_t (*rgb)[3]) { return 0; }
static int energy_calls[3];
void plat_energy(int level) { if (level >= 0 && level < 3) energy_calls[level]++; }
/* Model a framebuffer that sees only the rectangles actually presented. */
static uint8_t visible[600][800];
static unsigned submitted, dock_pixels;
void plat_present(Rect r)
{
	r = rect_isect(r, rect_make(0, 0, scr.w, scr.h));
	if (rect_empty(r)) return;
	submitted += (r.x1-r.x0) * (r.y1-r.y0);
	if (r.y1 > scr.h-80) dock_pixels += (r.x1-r.x0) * (r.y1-r.y0);
	for (int y = r.y0; y < r.y1; y++)
		memcpy(&visible[y][r.x0], scr.pix + y*scr.stride + r.x0, r.x1-r.x0);
}
/* Direct drawing (docs/desktop.md): count the platform's offers and
 * revocations; the window must not be polled in between. */
static int direct_capable, direct_offers, direct_revokes;
int plat_direct_capable(const Win *w) { (void)w; return direct_capable; }
int plat_direct_offer(Win *w) { direct_offers++; w->direct_fd = 99; return 0; }
void plat_direct_revoke(Win *w) { direct_revokes++; w->direct_fd = -1; }
static uint32_t fake_poll_clock;
uint32_t plat_now_ms(void) { return 1000; }
int plat_pid_alive(uint32_t pid) { return 1; }
static int pending_mouse, check_cursor, cursor_samples, cursor_gaps;
int plat_mouse_pending(void)
{
	if (check_cursor) {
		cursor_samples++;
		uint8_t *tip = scr.pix + wm_ptr_y*scr.stride + wm_ptr_x;
		if (*tip != C_BLACK || tip[6*scr.stride+7] != C_WHITE) cursor_gaps++;
	}
	return pending_mouse;
}
/* Once armed, the next poll's start runs this, as the Mac would if it
 * preempted the desktop there (check_move_hold) */
static void (*preempt_poll)(void);
uint32_t plat_now_us(void)
{
	if (preempt_poll) {
		void (*f)(void) = preempt_poll;
		preempt_poll = NULL;
		f();
	}
	if (fake_poll_clock) return fake_poll_clock += 70000;
	struct timeval tv;
	gettimeofday(&tv, NULL);
	return tv.tv_sec * 1000000u + tv.tv_usec;
}

/* The Application menu's title is only an icon (System 7): dark pixels
 * sit inside its 25-pixel title and none spill to the left. */
static int menu_title_icon_only(void)
{
	int x0 = scr.w - 31, n = 0, left = scr.w;
	for (int y = 4; y < 16; y++)
		for (int x = x0 - 8; x < scr.w - 6; x++)
			if (scr.pix[y * scr.stride + x] == C_BLACK) {
				n++;
				if (x < left) left = x;
			}
	return n > 20 && left >= x0;
}

static void shot(const char *dir, const char *name)
{
	char path[512];
	snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
	FILE *f = fopen(path, "wb");
	fprintf(f, "P6\n%d %d\n255\n", scr.w, scr.h);
	for (int y = 0; y < scr.h; y++)
		for (int x = 0; x < scr.w; x++)
			fwrite(desk_palette[scr.pix[y * scr.stride + x]], 3, 1, f);
	fclose(f);
	printf("wrote %s\n", path);
}

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

/* repaint from scratch into a copy and compare (cursor excluded: move it away) */
static void check_consistent(const char *what)
{
	size_t n = (size_t)scr.stride * scr.h;
	uint8_t *before = malloc(n);
	memcpy(before, scr.pix, n);
	wm_redraw_all();
	int diff = 0;
	for (size_t i = 0; i < n; i++)
		diff += before[i] != scr.pix[i];
	CHECK(diff == 0, "%s: incremental painting differs from a full repaint in %d pixels", what, diff);
	free(before);
}

/* A chosen menu item blinks before its command runs (General Controls,
 * Menu blinking); run the blink out. */
static void blink_out(uint32_t *t)
{
	for (int i = 0; i < 7 && wm_timeout(*t) <= 42; i++) wm_tick(*t += 42);
}
static void move_to(int x, int y, uint32_t *t) { wm_mouse_abs(x, y, *t += 16); }
/* Rows of the Apple menu > Control Panels submenu opened at (205, 60). */
static int panel_y(const char *name) { return 60 + 16 * wm_panel_row(name); }

/* Photoshop publishes a menu before its palettes and document. All of
 * them are pixels of a single guest screen, even where they overlap. */
static void check_layout_changes(Win *app, const struct desk_shape *restore)
{
	struct desk_shape layout = { .count = 4, .rects = {
		{10, 40, 54, 300}, {520, 40, 634, 200}, {520, 220, 634, 300}, {30, 52, 598, 472}
	} };
	wm_shape(app, &layout);
	struct desk_shape menu = { .count = 5, .rects = {{34, 18, 194, 240}} };
	memcpy(menu.rects + 1, layout.rects, layout.count * sizeof *layout.rects);
	/* Preserve the top 20 rows owned by the menu bar. */
	for (int y = MENUBAR_H; y < 240; y++)
		memset(app->buf + y * app->stride + 34, C_BLUE, 160);
	submitted = 0;
	wm_shape(app, &menu);
	unsigned opened = submitted;
	CHECK(opened == 160 * (240 - MENUBAR_H), "guest menu opens without repainting the document");
	CHECK(!memcmp(visible, scr.pix, sizeof visible), "guest menu opening presents all damage");
	check_consistent("guest menu opening");
	for (int y = MENUBAR_H; y < 240; y++)
		memset(app->buf + y * app->stride + 34, C_RED, 160);
	submitted = 0;
	wm_shape(app, &layout);
	printf("MacBox menu: %u pixels on open, %u on close\n", opened, submitted);
	CHECK(submitted == 160 * (240 - MENUBAR_H), "guest menu closes without repainting the document");
	check_consistent("guest menu closing");
	layout.rects[1] = (struct desk_rect){ 506, 42, 620, 202 };
	submitted = 0;
	wm_shape(app, &layout);
	CHECK(submitted <= 128 * 162, "moving a single palette skips other surfaces");
	check_consistent("palette over guest document");
	wm_shape(app, restore);
	check_consistent("restored guest layout");
}

/* Window moves and closes (docs/desktop.md): while the Mac is inside a
 * Window Manager call, or before the shape it sent at the end of one has
 * come, its pixels are not copied; then the shape's own repaint shows the
 * old place as the Copland desktop and the new one from the buffer. */
static void fill_guest(Win *app, Rect r, uint8_t c)
{
	for (int y = r.y0; y < r.y1; y++)
		memset(app->buf + y * app->stride + r.x0, c, r.x1 - r.x0);
}

static Win *race_app;
static struct desk_wm_sync *race_sync;
static void mac_enters_call(void)
{
	/* SizeWindow: the Mac erases the window before it draws it again */
	race_sync->busy = 1;
	fill_guest(race_app, (Rect){ 400, 200, 600, 300 }, C_BLUE);
}

static void check_move_hold(Win *app, const struct desk_shape *restore, uint32_t *t)
{
	uint8_t *pix = scr.pix;
	const int W = scr.stride;
	struct desk_wm_sync sync = { 0, 0 };
	Rect a = { 100, 200, 300, 300 }, b = { 400, 200, 600, 300 };
	/* the Copland desktop at both places, before the window is there */
	uint8_t desk_a = pix[250 * W + 200], desk_b = pix[250 * W + 500];
	struct desk_shape at_a = { .count = 1, .rects = {{100, 200, 300, 300}}, .serial = 1 };
	struct desk_shape at_b = { .count = 1, .rects = {{400, 200, 600, 300}}, .serial = 2 };
	app->wm_sync = &sync;
	sync.shape = 1;
	fill_guest(app, a, C_FACE1);
	wm_shape(app, &at_a);
	CHECK(pix[250 * W + 200] == C_FACE1 && pix[250 * W + 500] == desk_b, "window at its first place");
	/* MoveWindow starts: the Mac paints the old place with its desktop
	 * (blue here) and the window at the new one */
	sync.busy = 1;
	fill_guest(app, a, C_BLUE);
	fill_guest(app, b, C_FACE1);
	app->next_poll = 0;
	uint32_t polls = app->polls;
	wm_tick(*t += 100);
	CHECK(app->polls == polls && pix[250 * W + 200] == C_FACE1,
	      "no poll while the Mac is inside a window call (window still shows itself)");
	CHECK(app->next_poll && (int32_t)(app->next_poll - *t) <= 10, "a held poll looks again soon (%d ms)",
	      (int)(app->next_poll - *t));
	/* the call has returned and its shape is on its way */
	sync.busy = 0;
	sync.shape = 2;
	app->next_poll = 0;
	wm_tick(*t += 5);
	CHECK(app->polls == polls && pix[250 * W + 200] == C_FACE1, "no poll before the call's shape has come");
	wm_shape(app, &at_b);
	CHECK(pix[250 * W + 200] == desk_a && pix[250 * W + 500] == C_FACE1,
	      "the shape shows the old place as the Copland desktop, the new one as the window");
	check_consistent("window moved");
	app->next_poll = 0;
	wm_tick(*t += 20);
	CHECK(app->polls == polls + 1 && !app->holding, "polling again after the shape");
	/* closing: the Mac erases the window inside CloseWindow */
	sync.busy = 1;
	fill_guest(app, b, C_BLUE);
	app->next_poll = 0;
	wm_tick(*t += 20);
	CHECK(pix[250 * W + 500] == C_FACE1, "a closing window keeps its pixels while the Mac closes it");
	sync.busy = 0;
	sync.shape = 3;
	struct desk_shape none = { .count = 0, .serial = 3 };
	wm_shape(app, &none);
	CHECK(pix[250 * W + 500] == desk_b, "the closed window's place shows the Copland desktop");
	check_consistent("window closed");
	/* a Mac stuck inside a call is shown after WM_HOLD_MS */
	sync.shape = 4;
	struct desk_shape again = at_b;
	again.serial = 4;
	fill_guest(app, b, C_FACE1);
	wm_shape(app, &again);
	sync.busy = 1;
	fill_guest(app, b, C_BLACK);
	app->next_poll = 0;
	wm_tick(*t += 20);
	CHECK(pix[250 * W + 500] == C_FACE1, "held at the start of a stuck call");
	app->next_poll = 0;
	wm_tick(*t += WM_HOLD_MS);
	CHECK(pix[250 * W + 500] == C_BLACK && app->hold_capped, "shown after %d ms inside one call", WM_HOLD_MS);
	app->next_poll = 0;
	fill_guest(app, b, C_FACE1);
	wm_tick(*t += 20);
	CHECK(pix[250 * W + 500] == C_FACE1, "and polled normally while it stays there");
	sync.busy = 0;
	/* A close followed by the next window, which GetNewDialog does not
	 * announce: macbox keeps the list's emptying back for a while
	 * (DESK_WM_GAP) and the old window stays as it was meanwhile */
	sync.shape = 5;
	struct desk_shape at_a5 = at_a;
	at_a5.serial = 5;
	fill_guest(app, a, C_FACE1);
	fill_guest(app, b, C_FACE1);
	wm_shape(app, &at_a5);
	app->next_poll = 0;
	wm_tick(*t += 20);
	CHECK(pix[250 * W + 200] == C_FACE1 && !app->holding, "a window before it closes");
	sync.busy = DESK_WM_GAP;
	fill_guest(app, a, C_BLUE);
	app->next_poll = 0;
	wm_tick(*t += 20);
	app->next_poll = 0;
	wm_tick(*t += WM_HOLD_MS);
	CHECK(pix[250 * W + 200] == C_FACE1 && app->holding && !app->hold_capped,
	      "held past %d ms while the Mac waits for the next window", WM_HOLD_MS);
	/* the next dialog comes at b */
	fill_guest(app, b, C_FACE1);
	sync.busy = 0;
	sync.shape = 6;
	struct desk_shape at_b6 = at_b;
	at_b6.serial = 6;
	wm_shape(app, &at_b6);
	CHECK(pix[250 * W + 200] == desk_a && pix[250 * W + 500] == C_FACE1 && !app->holding,
	      "the next window replaces the closed one without an empty desktop between");
	/* ... or none comes: the empty shape after the wait, and the cap */
	sync.busy = DESK_WM_GAP;
	fill_guest(app, b, C_BLUE);
	app->next_poll = 0;
	wm_tick(*t += 20);
	CHECK(pix[250 * W + 500] == C_FACE1 && app->holding, "held while the list is empty");
	app->next_poll = 0;
	wm_tick(*t += WM_GAP_MS);
	CHECK(pix[250 * W + 500] == C_BLUE && app->hold_capped, "shown after %d ms of an empty list", WM_GAP_MS);
	sync.busy = 0;
	sync.shape = 7;
	struct desk_shape none7 = { .count = 0, .serial = 7 };
	wm_shape(app, &none7);
	CHECK(pix[250 * W + 500] == desk_b && !app->holding, "then closed");
	/* A poll the Mac preempts as it enters a call: the call's shape
	 * repaints the whole window, even the part whose place stays */
	Rect pal = { 100, 200, 200, 250 }, pal2 = { 100, 260, 200, 300 };
	struct desk_shape two = { .count = 2, .rects = {{400, 200, 600, 300}, {100, 200, 200, 250}}, .serial = 8 };
	fill_guest(app, a, C_BLUE);
	fill_guest(app, b, C_FACE1);
	fill_guest(app, pal, C_RED);
	sync.shape = 8;
	wm_shape(app, &two);
	app->next_poll = 0;
	wm_tick(*t += 20);
	CHECK(pix[250 * W + 500] == C_FACE1 && pix[220 * W + 150] == C_RED && !app->poll_raced,
	      "a window and a palette");
	race_app = app;
	race_sync = &sync;
	preempt_poll = mac_enters_call;
	polls = app->polls;
	app->next_poll = 0;
	wm_tick(*t += 20);
	preempt_poll = NULL;
	CHECK(app->polls == polls + 1 && app->poll_raced, "a poll the Mac preempted is noticed");
	app->next_poll = 0;
	wm_tick(*t += 20);
	CHECK(app->polls == polls + 1, "and held after it");
	/* the call ends: the window is drawn again, the palette has moved */
	fill_guest(app, b, C_FACE1);
	fill_guest(app, pal, C_BLUE);
	fill_guest(app, pal2, C_RED);
	struct desk_shape moved = { .count = 2, .rects = {{400, 200, 600, 300}, {100, 260, 200, 300}}, .serial = 9 };
	sync.busy = 0;
	sync.shape = 9;
	wm_shape(app, &moved);
	CHECK(pix[250 * W + 500] == C_FACE1 && pix[280 * W + 150] == C_RED && pix[220 * W + 150] == desk_a &&
	      !app->poll_raced, "the call's shape repaints the window the preempted poll copied");
	check_consistent("after a preempted poll");
	printf("Window move hold: %u holds, %u past the cap, %u preempted polls\n", app->holds, app->holds_capped,
	       app->poll_races);
	app->wm_sync = NULL;
	fill_guest(app, a, C_RED);
	fill_guest(app, b, C_RED);
	struct desk_shape back = *restore;
	back.serial = 10;
	wm_shape(app, &back);
	check_consistent("restored after the move test");
}

/* Fake the PMMU results independently of the platform. A 4 KiB page
 * crosses scanlines at 800 pixels, including the first and last bytes. */
static int report_page;
static int page_map(Win *w, uint32_t *map)
{
	if (report_page < 0) return report_page;
	memset(map, 0, 64*sizeof *map);
	map[report_page/32] = 1u << (report_page%32);
	return 1;
}

static int collections;
static int all_pages(Win *w, uint32_t *map)
{
	memset(map, 0xff, DESK_DIRTY_WORDS * sizeof *map);
	return w->buf_size >> DESK_DIRTY_SHIFT;
}

static int first_pages(Win *w, uint32_t *map)
{
	memset(map, 0, DESK_DIRTY_WORDS * sizeof *map);
	map[0] = (1u << report_page) - 1;
	return report_page;
}

static int racing_page_map(Win *w, uint32_t *map)
{
	memset(map, 0, 64*sizeof *map);
	if (++collections & 1) {
		/* Guest paints a caret just after we read the page bits. */
		for (int y = 55; y < 72; y++) w->buf[y*800+25] = collections == 1 ? C_BLUE : C_RED;
		return 0;
	}
	/* A second, unsampled update occurs before the recheck. */
	w->buf[39*800+78] = collections == 2 ? C_BLUE : C_RED;
	map[0] = (1u<<7) | (15u<<10);
	return 5;
}

/* Write-only copies and the unattended display share (docs/desktop.md).
 * A windowed Mac on an 8-bit frame buffer reports pages [wo_lo, wo_hi). */
static int wo_lo, wo_hi;
static int range_pages(Win *w, uint32_t *map)
{
	(void)w;
	memset(map, 0, DESK_DIRTY_WORDS * sizeof *map);
	for (int i = wo_lo; i < wo_hi; i++) map[i / 32] |= 1u << (i % 32);
	return wo_hi - wo_lo;
}

static void test_visible_mac(uint32_t *clock)
{
	uint32_t t = *clock;
	enum { VW = 512, VH = 384 };	/* 8 rows a page: 48 pages, a quarter is 12 */
	uint8_t *buf = malloc(VW * VH);
	memset(buf, C_GRAY3, VW * VH);
	Surface ms;
	surface_init(&ms, buf, VW, VH, VW);
	move_to(790, 300, &t);
	Win *w = wm_create(VW, VH, 60, 60, "Graphics", DESK_WF_POLL | DESK_WF_RAW, buf, VW, NULL, WK_CLIENT);
	w->buf_size = VW * VH;
	w->dirty_pages = range_pages;
	int was_fb = wm_direct_fb;
	wm_direct_fb = 1;
	wo_lo = wo_hi = 0;
	w->next_poll = 0;
	wm_tick(t += 100);
	CHECK(w->page_polls == 1, "page tracking on the visible Mac");
	check_consistent("visible Mac: first poll");

	/* A graphics test fills 64 rows: 8 pages, more than a 32-row change
	 * can touch (5) and fewer than a quarter of the window (12). */
	gfx_fill(&ms, rect_make(10, 64, 400, 64), C_RED);
	wo_lo = 8; wo_hi = 16;
	unsigned direct = w->direct_rows;
	w->next_poll = 0;
	wm_tick(t += 100);
	CHECK(w->direct_rows - direct == 64, "8 written pages are copied without reading video memory (%u rows)",
	      w->direct_rows - direct);
	check_consistent("visible Mac: write-only copy");

	/* A caret: two pages, compared as before, so its damage stays small. */
	gfx_fill(&ms, rect_make(300, 200, 1, 12), C_BLACK);
	wo_lo = 25; wo_hi = 27;
	direct = w->direct_rows;
	w->next_poll = 0;
	wm_tick(t += 100);
	CHECK(w->direct_rows == direct, "a caret keeps the comparing copy");
	check_consistent("visible Mac: caret");
	wo_lo = wo_hi = 0;
	w->next_poll = 0;
	wm_tick(t += 100);
	gfx_fill(&ms, rect_make(300, 200, 1, 12), C_GRAY3);
	wo_lo = 25; wo_hi = 27;
	w->next_poll = 0;
	wm_tick(t += 100);
	CHECK(w->small_change, "the caret's damage stays small (blinking does not count as animation)");

	/* The native arrow is hidden over the Mac's own content, but it can
	 * reach into it from the frame beside it. Its rows are compared,
	 * which refreshes its saved background; the rows above and below
	 * are written blind. */
	move_to(w->content.x0 - 4, w->content.y0 + 90, &t);
	gfx_fill(&ms, rect_make(0, 64, VW, 64), C_BLUE);
	wo_lo = 8; wo_hi = 16;
	direct = w->direct_rows;
	w->next_poll = 0;
	wm_tick(t += 100);
	unsigned blind = w->direct_rows - direct;
	CHECK(blind > 0 && blind < 64, "rows under the arrow are compared, the others written (%u rows)", blind);
	int wrong = 0;
	for (int y = 64; y < 128; y++)
		for (int x = 0; x < VW; x++) {
			int sx = w->content.x0 + x, sy = w->content.y0 + y;
			if (sx >= wm_ptr_x - 1 && sx < wm_ptr_x + 15 && sy >= wm_ptr_y - 1 && sy < wm_ptr_y + 23) continue;
			wrong += scr.pix[sy * scr.stride + sx] != C_BLUE;
		}
	CHECK(!wrong, "write-only copy beside the arrow (%d pixels differ)", wrong);
	move_to(790, 300, &t);
	check_consistent("visible Mac: the arrow's saved background is current");

	/* The switch (/etc/desk/no-write-only): compare as before. */
	wm_write_only = 0;
	gfx_fill(&ms, rect_make(0, 64, VW, 64), C_GRAY4);
	direct = w->direct_rows;
	w->next_poll = 0;
	wm_tick(t += 100);
	CHECK(w->direct_rows == direct, "no-write-only compares an 8-page change");
	check_consistent("visible Mac: write-only copies off");
	wm_write_only = 1;

	/* Unattended display share: a 60 ms poll of a Mac nobody touched for
	 * 2 s waits 300 ms (20%), not 2 x 60 ms; at most a second. */
	w->last_input = t - 3000;
	w->favor_foreground = 0;
	w->poll_cost = 80;	/* (the tick averages in this poll's ~0 ms: 60) */
	w->quiet = 0;
	gfx_fill(&ms, rect_make(0, 64, VW, 64), C_RED);
	w->next_poll = 0;
	uint32_t start = t += 100;
	wm_tick(start);
	CHECK(w->next_poll - start >= 280 && w->next_poll - start <= 320,
	      "unattended polls take at most a fifth of the time (%u ms)", w->next_poll - start);
	w->poll_cost = 533;
	w->next_poll = 0;
	wm_tick(start = t += 1000);
	CHECK(w->next_poll - start <= 1000 && w->next_poll - start >= 800,
	      "an unattended poll waits at most a second (%u ms)", w->next_poll - start);
	w->last_input = t;
	w->poll_cost = 80;
	w->next_poll = 0;
	wm_tick(start = t += 100);
	CHECK(w->next_poll - start < 200, "input brings the usual budget back (%u ms)", w->next_poll - start);
	wm_display_share = 0;
	w->last_input = t - 3000;
	w->poll_cost = 80;
	w->next_poll = 0;
	wm_tick(start = t += 100);
	CHECK(w->next_poll - start < 200, "no-display-share keeps twice the poll cost (%u ms)", w->next_poll - start);
	wm_display_share = WM_DISPLAY_SHARE;

	/* A shadow screen (1, 2 or 4 bits: the SE/30) converts every pixel
	 * it presents. Two small changes far apart, as a counter and a
	 * dialog: present each, not the 444x306 box around both
	 * (docs/known-issues.md). */
	wm_direct_fb = 0;
	gfx_fill(&ms, rect_make(20, 40, 64, 16), C_BLUE);
	gfx_fill(&ms, rect_make(400, 330, 64, 16), C_BLUE);
	wo_lo = 5; wo_hi = 44;
	submitted = 0;
	w->next_poll = 0;
	wm_tick(t += 100);
	/* (A compared row's changed span is rounded out to whole words.) */
	CHECK(submitted >= 2 * 64 * 16 && submitted <= 2 * 96 * 16,
	      "two changes far apart present about their own pixels (%u)", submitted);
	check_consistent("shadow screen: two changes far apart");
	/* One shape keeps one rectangle: a filled circle-like stair. */
	for (int y = 0; y < 48; y++) {
		int half = y < 24 ? y + 8 : 55 - y;
		gfx_fill(&ms, rect_make(200 - half, 150 + y, 2 * half, 1), C_RED);
	}
	submitted = 0;
	w->next_poll = 0;
	wm_tick(t += 100);
	CHECK(submitted <= 96 * 48, "one drawn shape is presented as one box (%u)", submitted);
	check_consistent("shadow screen: one shape");
	wo_lo = wo_hi = 0;

	wm_direct_fb = was_fb;
	wm_destroy(w);
	free(buf);
	*clock = t;
}

static void check_acceleration(Win *w, uint32_t *clock)
{
	uint32_t t = *clock;
	unsigned total = w->bh*w->stride, spare = (total+4095)/4096;
	w->buf_size = (spare+1)*4096;
	w->dirty_pages = page_map;
	report_page = spare;
	w->next_poll = 0;
	wm_tick(++t);
	uint32_t rows = w->poll_rows;
	w->next_poll = 0;
	wm_tick(++t);
	CHECK(w->clean_polls == 2 && rows == w->poll_rows, "spare pages do not trigger visible work");
	w->buf[67*800+10] = C_BLUE;
	w->buf[67*800+700] = C_GRAY1;
	report_page = 13;
	w->next_poll = 0;
	wm_tick(++t);
	CHECK(scr.pix[67*800+10] == C_BLUE && scr.pix[67*800+700] != C_GRAY1,
	      "one pixel refreshed immediately within a clipped app shape");
	check_consistent("page update");
	wm_direct_fb = 1;
	wm_key(33,1,0,DESK_MOD_CTRL|DESK_MOD_META,++t);
	wm_key(33,0,0,0,++t);
	CHECK(wm_fullscreen(w) && !memcmp(scr.pix,w->buf,total), "fullscreen replaces overlays");
	unsigned direct = w->direct_rows;
	rows = w->poll_rows;
	w->buf[0] = C_BLUE;
	w->buf[4095] = C_BLUE;
	report_page = 0;
	submitted = 0;
	wm_tick(++t);
	CHECK(w->direct_rows == direct && w->poll_rows == rows + 2 && submitted <= 6 * 96 &&
	      !memcmp(scr.pix,w->buf,total), "sparse page zero updates only corner and partial last row");
	/* The rotating check can skip fully synchronized rows, but must
	 * still inspect both sides of a page boundary inside a scanline.
	 * Report one page and change the other one through an alias. */
	for (int side = 0; side < 2; side++) {
		w->buf[4095] ^= 1;
		w->buf[4096] ^= 1;
		report_page = side;
		w->audit_slice = 0;
		w->audit_phase = 5; /* row five spans bytes 4000 through 4799 */
		w->last_motion = 0;
		w->next_audit = t;
		w->next_poll = 0;
		wm_tick(++t);
		CHECK(!memcmp(scr.pix, w->buf, total),
		      "rotating audit covers the unreported half of a split row, page %d", side);
	}
	w->buf[total-1] = C_BLUE;
	report_page = spare-1;
	w->next_poll = 0;
	submitted = 0;
	wm_tick(++t);
	CHECK(w->direct_rows == direct && submitted <= 16 && !memcmp(scr.pix,w->buf,total),
	      "final partial page in bounds");
	/* A clean write to a tracked page must not report a full-width change. */
	w->next_poll = 0;
	submitted = 0;
	wm_tick(++t);
	CHECK(!w->poll_changed && !submitted, "identical sparse writes produce no screen damage");
	/* A custom palette still translates each changed source index. */
	wm_set_palette(w, C_RED, 1, desk_palette[C_GRAY5]);
	CHECK(!w->lut_identity, "custom guest palette active");
	w->buf[0] = w->buf[4095] = C_RED;
	report_page = 0;
	w->next_poll = 0;
	wm_tick(++t);
	CHECK(w->direct_rows == direct && scr.pix[0] == C_GRAY5 && scr.pix[4095] == C_GRAY5,
	      "sparse page comparison translates guest colors");
	wm_set_palette(w, C_RED, 1, desk_palette[C_RED]);
	CHECK(w->lut_identity && !memcmp(scr.pix, w->buf, total), "restoring the default palette redraws pixels");
	/* Two pixels of one row straddle a four-page input checkpoint. */
	w->dirty_pages = first_pages;
	report_page = 6;
	w->buf[16383] = w->buf[16384] = C_BLUE;
	w->next_poll = 0;
	submitted = 0;
	wm_tick(++t);
	CHECK(w->direct_rows == direct && submitted <= 32 && !memcmp(scr.pix, w->buf, total),
	      "sparse updates cover both halves of a split row");
	printf("Fullscreen sparse update: %u pixels submitted across six pages\n", submitted);
	/* A menu can open after the last input-triggered display poll. The
	 * changed shape should shorten the wait but not consume the guest turn. */
	struct desk_shape restore = { .count = 2, .rects = {
		{0, 30, 180, 110}, {300, 450, 800, 600}
	} };
	struct desk_shape menu = { .count = 3, .rects = {{34, 20, 194, 170}} };
	memcpy(menu.rects + 1, restore.rects, sizeof *restore.rects * 2);
	report_page = 31;
	uint32_t last = w->last_input;
	w->next_poll = t + 300;
	w->poll_earliest = t + 17;
	w->buf[50*800+50] = C_GRAY5;
	submitted = 0;
	wm_shape(w, &menu);
	CHECK(w->next_poll == t + 17 && w->last_input == last && !submitted,
	      "fullscreen shape advances the poll without repainting twice");
	wm_tick(t += 16);
	CHECK(!submitted, "shape change preserves the guest turn");
	wm_tick(++t);
	CHECK(w->direct_rows == direct + 159 && !memcmp(scr.pix, w->buf, total),
	      "menu-sized changes keep write-only transfers");
	w->next_poll = t + 300;
	wm_shape(w, &menu);
	CHECK(w->next_poll == t + 300, "duplicate fullscreen layout leaves the poll unchanged");
	wm_shape(w, &restore);
	CHECK(w->next_poll == w->poll_earliest, "closing the menu also advances the poll");
	/* A physical report arrives during a large scan. Collection has
	 * already cleared the dirty bits, even for the as-yet unread end. */
	w->dirty_pages = all_pages;
	w->buf[0] = w->buf[total-1] = C_GRAY3;
	w->next_poll = 0;
	unsigned started = w->polls;
	uint32_t before = w->poll_us;
	w->poll_cost = 200;
	w->favor_foreground = 1;
	w->last_input = t;
	fake_poll_clock = 1;
	pending_mouse = 1;
	wm_tick(++t);
	unsigned collected = w->page_polls;
	CHECK(w->resume_page == 4 && !wm_timeout(t) && scr.pix[0] == C_GRAY3 &&
	      scr.pix[total-1] == C_BLUE, "large refresh yields to mouse after one chunk");
	wm_key(30, 1, 'a', 0, t-40);
	wm_key(30, 0, 'a', 0, t-39);
	CHECK(!wm_timeout(t), "typing does not delay a partial scan");
	wm_tick(t += 70);
	CHECK(w->resume_page == 8 && w->page_polls == collected, "continuous input still allows progress");
	pending_mouse = 0;
	w->dirty_pages = page_map;
	report_page = spare;
	wm_tick(t += 70);
	fake_poll_clock = 0;
	CHECK(!w->resume_page && w->page_polls == collected && !memcmp(scr.pix,w->buf,total),
	      "resumed scan consumes all pending pages without collecting again");
	CHECK(!memcmp(visible,scr.pix,total), "accelerated updates reach remote and packed screens");
	CHECK(w->polls == started + 1 && w->poll_us - before == 210000 && w->poll_cost == 203,
	      "three 70 ms slices are charged as one 210 ms poll");
	CHECK(w->next_poll - t == 164 && w->poll_earliest - t == 120,
	      "earlier slices count toward the interval and a large scan leaves 50 ms for the guest");
	wm_key(30, 1, 'a', 0, t-40);
	wm_key(30, 0, 'a', 0, t-39);
	CHECK(w->next_poll == w->poll_earliest, "queued key respects the guest's turn");
	wm_mouse_abs(700, 500, t+10);
	CHECK(w->next_poll == w->poll_earliest, "continued motion preserves the guest's turn");
	wm_tick(t += 119);
	CHECK(w->polls == started + 1, "no early scan during guest turn");
	wm_tick(++t);
	CHECK(w->polls == started + 2 && w->page_polls == collected + 1, "scan resumes promptly after guest turn");
	w->poll_us -= 210000;
	w->favor_foreground = 0;
	w->poll_cost = 0;
	move_to(798,598,&t);
	wm_button(0,1,++t);
	nev = 0;
	WmMotion drag = {0};
	wm_motion_report(&drag, -10, -5, ++t);
	wm_motion_report(&drag, -15, 5, ++t);
	CHECK(!drag.pending && count_ev(w, DESK_EV_MOUSE_MOVE, -1, -1) == 2,
	      "fullscreen preserves each drag report");
	wm_button(1,0,++t);
	CHECK(w->button_down, "wrong button cannot terminate a fullscreen gesture");
	wm_button(0,0,++t);
	CHECK(!w->button_down, "fullscreen button released");
	/* Direct drawing: once the desktop has drawn nothing for a second,
	 * the full-screen Mac gets the frame buffer and is not polled. */
	direct_capable = 1;
	w->next_poll = 0;
	wm_tick(t += 10);
	CHECK(!direct_offers, "no direct drawing right after the desktop drew");
	/* The Mac itself keeps drawing (a caret, a benchmark): copying that
	 * is not desktop drawing and does not hold the offer off. */
	uint8_t shown = scr.pix[5*800+5];
	rows = w->poll_rows;
	for (int k = 0; k < 3 && !direct_offers; k++) {
		w->buf[5*800+5] ^= 1;
		report_page = 0;
		w->next_poll = 0;
		wm_tick(t += 500);
	}
	CHECK(w->poll_rows > rows && scr.pix[5*800+5] != shown, "the Mac's drawing is copied while it is not direct");
	w->buf[5*800+5] = shown;
	report_page = 0;
	w->next_poll = 0;
	wm_tick(t += 500);
	CHECK(direct_offers == 1 && w->direct, "a full-screen Mac that only draws itself is offered the frame buffer");
	rows = w->poll_rows;
	shown = scr.pix[5*800+5];
	w->buf[5*800+5] = shown ^ 1;
	report_page = 0;
	w->next_poll = 0;
	wm_tick(t += 600);
	CHECK(w->poll_rows == rows && scr.pix[5*800+5] == shown, "a directly drawing Mac is not copied");
	wm_redraw_all();
	CHECK(direct_revokes == 1 && !w->direct && w->direct_fd < 0, "drawing on the screen takes it back first");
	w->buf[5*800+5] = shown;
	w->next_poll = 0;
	wm_tick(t += 10);
	CHECK(direct_offers == 1, "no new offer while the desktop is still drawing");
	w->next_poll = 0;
	wm_tick(t += 1200);
	CHECK(direct_offers == 2 && w->direct, "offered again after a quiet second");
	wm_direct_state(w, 0, DESK_DIRECT_FORMAT);
	CHECK(direct_revokes == 2 && !w->direct && w->direct_refused, "a declined offer ends direct drawing");
	w->next_poll = 0;
	wm_tick(t += 1200);
	CHECK(direct_offers == 2, "a Mac that declined is not asked again");
	wm_direct_state(w, 0, DESK_DIRECT_CHANGED);
	w->next_poll = 0;
	wm_tick(t += 1200);
	CHECK(direct_offers == 3 && w->direct, "a Mac whose screen changed is asked again");
	/* A Mac with its own colours (gamma, a custom CLUT) draws its own
	 * indices through its own CLUT; on revoke the desktop translates the
	 * window again. Any colour change takes the screen back, even one
	 * the desktop's palette cannot show. */
	wm_set_palette(w, C_RED, 1, desk_palette[C_GRAY5]);
	CHECK(direct_revokes == 3 && !w->direct && !w->lut_identity, "a palette change takes the screen back");
	w->next_poll = 0;
	wm_tick(t += 1200);
	CHECK(direct_offers == 4 && w->direct, "a Mac with its own colours is offered the frame buffer");
	w->direct_clut = 1;		/* as the server does once the Mac draws */
	w->buf[5*800+5] = C_RED;
	scr.pix[5*800+5] = C_RED;	/* the Mac's own index, on the screen */
	wm_direct_stop();
	CHECK(direct_revokes == 4 && !w->direct && !w->direct_clut, "revoked");
	wm_tick(++t);
	CHECK(scr.pix[5*800+5] == C_GRAY5, "after revoke the window is shown through the table again");
	w->next_poll = 0;
	wm_tick(t += 1200);
	CHECK(direct_offers == 5 && w->direct, "offered again");
	wm_set_palette(w, C_RED, 1, (const uint8_t[]){ 0x55, 0x55, 0x56 });
	CHECK(direct_revokes == 5 && !w->direct && w->lut[C_RED] == C_GRAY5, "a colour the table cannot see takes the screen back");
	wm_set_palette(w, C_RED, 1, desk_palette[C_RED]);
	w->buf[5*800+5] = shown;
	w->next_poll = 0;
	wm_tick(t += 1200);
	CHECK(direct_offers == 6 && w->direct, "offered again with the standard colours");
	/* The switch (/etc/desk/direct-fb or DESK_DIRECT_FB; no-direct-fb wins). */
	wm_direct_on = 0;
	wm_direct_stop();
	w->next_poll = 0;
	wm_tick(t += 1200);
	CHECK(direct_offers == 6 && !w->direct && direct_revokes == 6, "switched off: no offer");
	wm_direct_on = 1;
	w->next_poll = 0;
	wm_tick(t += 1200);
	CHECK(direct_offers == 7 && w->direct, "switched on again: offered");
	wm_key(33,1,0,DESK_MOD_CTRL|DESK_MOD_META,++t);
	wm_key(33,0,0,0,++t);
	CHECK(direct_revokes == 7 && !w->direct && !wm_fullscreen(w), "leaving full screen takes the screen back");
	direct_capable = 0;
	wm_key(33,1,0,DESK_MOD_CTRL|DESK_MOD_META,++t);
	wm_key(33,0,0,0,++t);
	CHECK(wm_fullscreen(w) && !w->direct, "full screen again, copying");
	wm_key(33,1,0,DESK_MOD_CTRL|DESK_MOD_META,++t);
	wm_key(33,0,0,0,++t);
	CHECK(!wm_fullscreen(w), "fullscreen toggle restores the desktop");
	check_consistent("fullscreen exit");
	move_to(320, 97, &t);
	w->dirty_pages = all_pages;
	w->next_poll = 0;
	check_cursor = 1;
	wm_tick(++t);
	check_cursor = 0;
	CHECK(cursor_samples && !cursor_gaps, "arrow remains visible outside palettes during a full Mac scan");
	/* One pixel left of a palette, the native arrow straddles both the
	 * desktop and the Mac. Its rim must stay on screen throughout the
	 * poll, and moving away must expose the newly drawn guest pixels. */
	move_to(299, 480, &t);
	for (int y = 480; y < 496; y++)
		memset(w->buf + y*w->stride + 300, C_BLUE, 16);
	cursor_samples = cursor_gaps = 0;
	check_cursor = 1;
	w->next_poll = 0;
	wm_tick(++t);
	check_cursor = 0;
	CHECK(cursor_samples && !cursor_gaps, "native arrow remains visible across the palette edge");
	check_consistent("palette edge under native arrow");
	move_to(320, 97, &t);
	CHECK(scr.pix[486*scr.stride + 306] == C_BLUE, "moving arrow reveals refreshed palette");
	check_consistent("palette edge after native arrow moves");
	/* A document behind a palette already contains the composited
	 * QuickDraw pixels of both. It needs one scan of each visible row. */
	struct desk_shape overlay = { .count = 2, .rects = {
		{38, 40, 100, 110}, {20, 32, 500, 300}
	} };
	wm_shape(w, &overlay);
	direct = w->direct_rows;
	w->next_poll = 0;
	wm_tick(++t);
	CHECK(w->direct_rows - direct == 300 - 32 + MENUBAR_H - 4,
	      "a floating palette adds no duplicate document rows");
	check_consistent("palette over document after page sync");
	wm_shape(w, &restore);
	wm_direct_fb = 0;
	w->dirty_pages = page_map;
	report_page = spare;
	for (int i = 0; i < 15; i++) wm_tick(t += 400);
	CHECK(w->poll_delay >= 200, "idle polling backs off");
	report_page = 13;
	w->buf[67*800+27] = C_BLUE;
	wm_tick(t += 400);
	CHECK(w->poll_changed && w->poll_delay >= 200, "an isolated caret blink leaves the idle interval intact");
	w->buf[67*800+27] = C_RED;
	wm_tick(t += 400);
	CHECK(w->poll_changed && w->poll_delay < 200, "continuous small changes restore the animation rate");
	w->favor_foreground = 1;
	w->poll_cost = 80;
	w->buf[67*800+27] = C_BLUE;
	wm_tick(t += 400);
	CHECK(w->poll_delay == 100 / WM_DISPLAY_SHARE * w->poll_cost,
	      "an unattended display share limits passive display scans (%u ms)", w->poll_delay);
	wm_display_share = 0;
	w->poll_cost = 80;
	w->buf[67*800+27] = C_RED;
	wm_tick(t += 400);
	CHECK(w->poll_delay == 4 * w->poll_cost, "foreground mode limits passive display scans");
	wm_display_share = WM_DISPLAY_SHARE;
	w->poll_cost = 0;
	wm_key(30,1,'a',0,++t);
	wm_key(30,0,'a',0,++t);
	CHECK(w->next_poll - t <= 17, "keyboard input overrides idle timer");
	wm_tick(t += 20);
	CHECK(w->poll_delay <= 40, "short interactive interval");
	w->favor_foreground = 0;
	report_page = -2;
	w->next_poll = 0;
	wm_tick(++t);
	CHECK(w->dirty_pages != NULL, "retry a busy writer");
	report_page = -1;
	w->next_poll = 0;
	wm_tick(++t);
	CHECK(!w->dirty_pages, "sampling fallback after page tracking error");
	/* A foreground consistency sample visits all four quarters before
	 * advancing the sampled row. The last one includes the lower window. */
	w->dirty_pages = page_map;
	report_page = spare;
	w->audit_slice = w->audit_phase = 0;
	w->buf[480*800+520] = C_BLUE;
	for (int i = 0; i < 4; i++) {
		w->next_poll = 0;
		w->next_audit = t;
		wm_tick(++t);
		CHECK(scr.pix[480*800+520] == (i == 3 ? C_BLUE : C_RED),
		      "foreground audit covers the bottom on the fourth pass");
	}
	CHECK(w->audit_phase == 3 && !w->audit_slice && w->misses == 1, "audit advances after a complete sweep");
	w->misses = 0;
	w->dirty_pages = racing_page_map;
	for (int i = 0; i < 2; i++) {
		w->audit_slice = 0;
		w->next_poll = 0;
		w->next_audit = t;
		wm_tick(++t);
		CHECK(w->dirty_pages && !w->misses && collections == 2*(i+1) &&
		      scr.pix[39*800+78] == (i ? C_RED : C_BLUE),
		      "a racing writer keeps tracking and all late changes reach the screen");
	}
	/* An alias can write without changing the registered PTE. A second
	 * independent discrepancy must disable the fast path. */
	w->dirty_pages = page_map;
	report_page = spare;
	for (int i = 0; i < 2; i++) {
		w->audit_slice = 0;
		w->next_poll = 0;
		w->next_audit = t;
		for (int y = 55; y < 72; y++)
			w->buf[y*800+25] = i ? C_RED : C_BLUE;
		wm_tick(++t);
	}
	CHECK(!w->dirty_pages, "repeated misses fall back to sampling");
	memset(w->buf,C_RED,total);
	wm_redraw_all();
	*clock = t;
}

static void test_paged_menu(const char *dir, uint32_t *clock)
{
	uint32_t t = *clock;
	int w = scr.w, h = scr.h;
	scr.w = 640;
	scr.h = 480;
	wm_init(&scr);
	/* Fill the real window switcher, in launch order. */
	Win *windows[32];
	uint8_t pixels[120*40] = {0};
	int width = 0;
	for (int i = 0; i < 32; i++) {
		char title[16];
		snprintf(title, sizeof title, "Window %02d", i+1);
		int tw = gfx_text_width(title,1) + 32;
		if (tw > width) width = tw;
		windows[i] = wm_create(120,40,120,110,title,0,pixels,120,NULL,WK_CLIENT);
	}
	wm_select(windows[0]);
	int x = scr.w - 16, center = scr.w - 2 - width + width/2;
	move_to(x, 8, &t);
	wm_button(0, 1, ++t);
	/* 28 complete rows, with room for a border and shadow. */
	int up = MENUBAR_H + 8, down = up + 27*16;
	CHECK(visible[up][center] == C_GRAY3 && visible[down][center] == C_BLACK,
	      "long menu has a disabled up arrow and a live down arrow");
	shot(dir, "03c-paged-switcher");
	move_to(x, down, &t);
	wm_button(0, 0, ++t);
	CHECK(wm_front() == windows[0] && visible[up][center] == C_BLACK && visible[down][center] == C_GRAY3,
	      "releasing a page arrow advances without switching");
	check_consistent("last switcher page");
	move_to(x, up, &t);
	wm_button(0, 1, ++t);
	wm_button(0, 0, ++t);
	CHECK(visible[down][center] == C_BLACK, "clicking the up arrow returns to the first page");
	wm_key(109, 1, 0, 0, ++t);
	move_to(x, down - 16, &t);
	wm_effects = 1;
	wm_button(0, 1, ++t);
	wm_button(0, 0, ++t);
	for (int k = 0; k < 4; k++) {
		check_consistent("flashing a paged command");
		wm_tick(t += 42);
	}
	wm_effects = 0;
	CHECK(wm_front() == windows[31], "Page Down and click select the last window");

	/* Three pages. A timed turn followed by release must not skip the
	 * middle page. The next click should select its first entry. */
	move_to(x, 8, &t);
	scr.h = 240;
	wm_init(&scr);
	move_to(x, 8, &t);
	wm_button(0, 1, ++t);
	move_to(x, up + 12*16, &t);
	CHECK(wm_timeout(t) <= 350, "held page arrow schedules a turn");
	wm_tick(t += 350);
	wm_button(0, 0, ++t);
	move_to(x, up + 16, &t);
	wm_button(0, 1, ++t);
	wm_button(0, 0, ++t);
	blink_out(&t);
	CHECK(wm_front() == windows[11],
	      "held arrow advances exactly one page before release");
	for (int escape = 0; escape < 2; escape++) {
		move_to(x, 8, &t);
		wm_button(0, 1, ++t);
		wm_button(0, 0, ++t);
		CHECK(visible[up][center] == C_GRAY3, "reopening starts on the first page");
		wm_key(109, 1, 0, 0, ++t);
		if (escape) wm_key(1, 1, 0, 0, ++t);
		else {
			move_to(8, 90, &t);
			wm_button(0, 1, ++t);
			wm_button(0, 0, ++t);
		}
		CHECK(wm_front() == windows[11] && visible[2][scr.w-7] == (gfx_platinum && gfx_screen_bits > 1 ? C_GRAY2 : C_WHITE),
		      "dismissal closes the paged menu without a command");
		check_consistent("paged menu dismissed");
	}
	Win *original = wm_front();
	uint8_t background = visible[up][center];
	move_to(x, 8, &t);
	wm_button(0, 1, ++t);
	wm_button(0, 0, ++t);
	wm_select(windows[0]);
	CHECK(visible[up][center] == background, "changing focus dismisses the previous application's menu");
	wm_select(original);
	for (int i = 31; i >= 0; i--) wm_destroy(windows[i]);
	nev = 0;
	scr.w = w;
	scr.h = h;
	wm_init(&scr);
	*clock = t;
}

static void check_dock_name(int center, int gap, const char *name)
{
	int width = gfx_text_width(name, 1) + 12;
	uint8_t pixels[18 * width];
	Surface expected;
	surface_init(&expected, pixels, width, 18, width);
	memset(pixels, C_WHITE, sizeof pixels);
	gfx_frame(&expected, rect_make(0, 0, width, 18), C_BLACK);
	gfx_text(&expected, 6, 13, name, C_BLACK, 1);
	for (int y = 0; y < 18; y++) {
		uint8_t *actual = scr.pix + (scr.h - 47 - gap - 18 + y)*scr.stride + center - width/2;
		if (memcmp(actual, pixels + y*width, width)) {
			CHECK(0, "Dock label for %s differs on row %d", name, y);
			break;
		}
	}
}

/* Read the live submenu while Sound is selected. Its left edge depends
 * on the menu font, so locate it from the top border. */
static void check_panel_rows(void)
{
	static const char *const labels[] = {
		"Accessibility...", "Appearance...", "Apple Menu Options...", "Date & Time...",
		"Desktop Patterns...", "Displays", "Dock...", "Energy Saver...", "General Controls...",
		"Keyboard...", "Labels...", "MacBox...", "Memory...", "Mission Control...", "Mouse...",
		"Network", "Printers...", "Region...", "Remote Access...", "Sharing...", "Snapshots...",
		"Sound...", "Startup Disk...", "Users...", "Views..."
	};
	int left = 245;
	while (left && scr.pix[51*scr.stride+left-1] == C_BLACK) left--;
	/* Rows follow the sorted list, which also holds the native panels. */
	for (unsigned i = 0; i < sizeof labels / sizeof labels[0]; i++) {
		char name[32];
		snprintf(name, sizeof name, "%s", labels[i]);
		char *dots = strstr(name, "...");
		if (dots) *dots = 0;
		int k = wm_panel_row(name);
		CHECK(k >= 0, "%s is in Control Panels", labels[i]);
		if (k < 0) continue;
		uint8_t pixels[132*16];
		Surface row;
		surface_init(&row,pixels,132,16,132);
		uint8_t *start = scr.pix + (52+k*16)*scr.stride + left+1;
		memset(pixels,*start,sizeof pixels);
		gfx_text(&row,0,12,labels[i],!strcmp(name, "Sound") ? C_WHITE : C_BLACK,1);
		int ink = 0, match = 1;
		for (int y = 0; y < 16; y++) {
			uint8_t *line = start + y*scr.stride;
			/* (The pointer covers the right of the Sound and Startup Disk rows.) */
			if (memcmp(line+26,pixels+y*132,48)) match = 0;
			for (int x = 4; x < 20; x++) ink += line[x] != *start;
		}
		CHECK(match, "expected %s at panel row %d",labels[i],k+1);
		CHECK(ink >= 60, "missing icon for %s",labels[i]);
	}
}

static void test_buttons(void)
{
	uint8_t full[100*40], partial[100*40];
	Surface a, b;
	surface_init(&a, full, 100, 40, 100);
	surface_init(&b, partial, 100, 40, 100);
	Rect r = rect_make(10, 8, 80, 24);
	int bits = gfx_screen_bits;
	for (int depth = 1; depth <= 8; depth *= 2) {
		gfx_screen_bits = depth;
		for (int flags = 0; flags < 8; flags++) {
			memset(full, C_WHITE, sizeof full);
			memset(partial, C_WHITE, sizeof partial);
			gfx_button(&a, r, "Save", flags);
			CHECK(((flags & BUTTON_DEFAULT) || full[810] == C_WHITE) && full[850] != C_WHITE, "rounded button face");
			CHECK((full[450] != C_WHITE) == !!(flags & BUTTON_DEFAULT), "default ring");
			if (flags & BUTTON_DEFAULT) {
				int prev = 50;
				for (int y = 4; y <= 20; y++) {
					int x = 0;
					while (x < 50 && full[y*100+x] == C_WHITE) x++;
					CHECK(x <= prev, "smooth default button corner");
					prev = x;
				}
			}
			int raised = gfx_platinum && depth > 1 && !(flags & BUTTON_DISABLED);
			int pressed = (flags & (BUTTON_DOWN|BUTTON_DISABLED)) == BUTTON_DOWN;
			CHECK(full[2015] == (pressed ? (raised ? C_GRAY5 : C_BLACK) : (raised ? C_GRAY2 : C_WHITE)),
			      "disabled button cannot press");
			for (int i = 0; i < 100; i += 5) {
				b.clip = rect_make(i, 0, 5, 40);
				gfx_button(&b, r, "Save", flags);
				CHECK(b.clip.x0 == i && b.clip.x1 == i+5, "button preserves clip");
			}
			CHECK(!memcmp(full, partial, sizeof full), "button redraw across damage strips");
		}
	}
	gfx_screen_bits = bits;
}

static void test_force_quit(const char *dir, uint32_t *clock)
{
	uint32_t t = *clock;
	const int chord = DESK_MOD_ALT | DESK_MOD_META;
	uint8_t buf[160*90];
	memset(buf, C_WHITE, sizeof buf);
	Win *console = wm_create(160, 90, 60, 75, "Bluebox", DESK_WF_RAW | DESK_WF_NOCLOSE,
	                         buf, 160, (struct Client *)12, WK_CLIENT);
	Win *folder = wm_create(160, 90, 100, 110, "Home", DESK_WF_FINDER,
	                        buf, 160, (struct Client *)13, WK_CLIENT);
	Win *dialog = wm_create(160, 90, 200, 190, "Dialog", 0, buf, 160, folder->cl, WK_CLIENT);
	Win *worker = wm_create(160, 90, 0, 0, "Snapshot", DESK_WF_RAW | DESK_WF_APP | DESK_WF_PRELOAD,
	                        buf, 160, (struct Client *)14, WK_CLIENT);
	wm_key(1, 1, 0, chord, ++t);
	wm_key(28, 1, 0, 0, ++t);
	wm_key(28, 1, 0, 0, ++t);
	CHECK(!force_count && count_ev(dialog, DESK_EV_KEY, 28, 1) == 1,
	      "empty Force Quit protects Finder dialogs, Bluebox and snapshot jobs");
	wm_key(28, 0, 0, 0, ++t);
	Win *editor = wm_create(160, 90, 271, 126, "Editor", 0, buf, 160, (struct Client *)15, WK_CLIENT);
	Win *second = wm_create(160, 90, 320, 175, "Second Window", 0, buf, 160, editor->cl, WK_CLIENT);
	Win *mac = wm_create(160, 90, 422, 250, "SimpleText", DESK_WF_RAW | DESK_WF_POLL,
	                     buf, 160, (struct Client *)16, WK_CLIENT);
	nev = 0;
	wm_key(1, 1, 0, chord | DESK_MOD_CTRL, ++t);
	wm_key(1, 0, 0, chord | DESK_MOD_CTRL, ++t);
	CHECK(count_ev(mac, DESK_EV_KEY, 1, -1) == 2, "Mac restart chord passes through");
	nev = 0;
	wm_key(33, 1, 0, DESK_MOD_CTRL | DESK_MOD_META, ++t);
	CHECK(wm_fullscreen(mac), "full screen for Force Quit");
	wm_key(125, 1, 0, DESK_MOD_META, ++t);
	wm_key(56, 1, 0, chord, ++t);
	wm_key(1, 1, 0, chord, ++t);
	wm_key(1, 2, 0, chord, ++t);
	wm_key(1, 0, 0, chord, ++t);
	wm_key(125, 0, 0, DESK_MOD_ALT, ++t);
	wm_key(56, 0, 0, 0, ++t);
	CHECK(!wm_fullscreen(mac) && !wm_active_mac() && !count_ev(mac, DESK_EV_KEY, 1, -1) &&
	      count_ev(mac, DESK_EV_KEY, 125, 0) == 1 && count_ev(mac, DESK_EV_KEY, 56, 0) == 1,
	      "Force Quit takes over raw input and releases guest modifiers");
	shot(dir, "force-quit");
	wm_key(28, 1, 0, 0, ++t);
	wm_key(28, 2, 0, 0, ++t);
	shot(dir, "force-quit-confirm");
	wm_key(1, 1, 0, 0, ++t);
	wm_key(1, 1, 0, 0, ++t);
	CHECK(!force_count && wm_active_mac() == mac, "repeat cannot confirm and Escape cancels");
	check_consistent("cancel Force Quit");
	wm_key(1, 1, 0, chord, ++t);
	wm_key(108, 1, 0, 0, ++t);
	wm_key(108, 1, 0, 0, ++t);
	wm_key(28, 1, 0, 0, ++t);
	wm_key(28, 1, 0, 0, ++t);
	CHECK(force_count == 1 && forced_id == second->id, "one entry per process, Down selects next app");
	wm_key(1, 1, 0, chord, ++t);
	wm_key(28, 1, 0, 0, ++t);
	wm_destroy(mac);
	mac = wm_create(160, 90, 422, 250, "SimpleText", DESK_WF_RAW | DESK_WF_POLL,
	                buf, 160, (struct Client *)16, WK_CLIENT);
	wm_key(28, 1, 0, 0, ++t);
	CHECK(force_count == 1, "stale confirmation cannot kill a replacement peer");
	wm_key(1, 1, 0, 0, ++t);
	wm_key(1, 1, 0, chord, ++t);
	move_to(510, 390, &t);
	for (int k = 0; k < 2; k++) { wm_button(0, 1, ++t); wm_button(0, 0, ++t); }
	CHECK(force_count == 1, "double-click cannot approve destructive action");
	move_to(510, 365, &t);
	wm_button(0, 1, ++t);
	wm_button(0, 0, ++t);
	CHECK(force_count == 2 && forced_id == mac->id, "mouse confirmation targets the front Mac");
	force_error = -1;
	wm_key(1, 1, 0, chord, ++t);
	wm_key(28, 1, 0, 0, ++t);
	wm_key(28, 1, 0, 0, ++t);
	CHECK(force_count == 3 && !wm_active_mac(), "failed signal keeps Force Quit open");
	wm_key(1, 1, 0, 0, ++t);
	CHECK(wm_active_mac() == mac, "Escape after signal failure returns to the application");
	force_error = 0;
	wm_destroy(mac);
	wm_destroy(second);
	wm_destroy(editor);
	wm_destroy(worker);
	wm_destroy(dialog);
	wm_destroy(folder);
	wm_destroy(console);
	nev = 0;
	*clock = t;
}

static void press_at(int x, int y, uint32_t *t)
{
	move_to(x, y, t);
	wm_button(0, 1, ++*t);
	wm_button(0, 0, ++*t);
}

static int clock_sets;
static time_t clock_set_to;
static int test_admin(void) { return 1; }
static int test_set_time(time_t when) { clock_sets++; clock_set_to = when; return 0; }
static unsigned changed_groups;
static void test_changed(unsigned groups) { changed_groups |= groups; }

static void type_text(const char *text, uint32_t *t)
{
	for (; *text; text++) wm_key(30, 1, *text, 0, ++*t);
}

/* Region: the formats, and the panel saving them with the shared clock. */
static void test_region(const char *dir, uint32_t *clock, PanelHooks *hooks)
{
	uint32_t t = *clock;
	struct tm tm = {.tm_year = 126, .tm_mon = 11, .tm_mday = 21, .tm_hour = 13, .tm_min = 5, .tm_sec = 7};
	char text[40];
	static const char *const dates[] = {"21 Dec 2026", "Dec 21, 2026", "2026-12-21", "12/21/2026",
					    "21/12/2026", "21.12.2026"};
	for (int i = 0; i < PREFS_DATE_FORMATS; i++) {
		desk_prefs.v[P_DATE_FORMAT] = i;
		prefs_format_date(&tm, text, sizeof text);
		CHECK(!strcmp(text, dates[i]) && !strcmp(prefs_date_names[i], dates[i]), "date format %d: %s", i, text);
	}
	desk_prefs.v[P_DATE_FORMAT] = 0;
	prefs_format_time(&tm, 1, text, sizeof text);
	CHECK(!strcmp(text, "13:05:07"), "24-hour time with seconds");
	desk_prefs.v[P_CLOCK24] = 0;
	prefs_format_time(&tm, 0, text, sizeof text);
	CHECK(!strcmp(text, "1:05 PM"), "12-hour time: %s", text);
	tm.tm_hour = 0;
	prefs_format_time(&tm, 0, text, sizeof text);
	CHECK(!strcmp(text, "12:05 AM"), "12-hour midnight: %s", text);
	desk_prefs.v[P_CLOCK24] = 1;
	static const char *const groups[] = {"1,234,567", "1.234.567", "1 234 567", "1'234'567", "1234567"};
	for (int i = 0; i < 5; i++) {
		desk_prefs.v[P_THOUSANDS] = i;
		prefs_format_number(1234567, text, sizeof text);
		CHECK(!strcmp(text, groups[i]), "digit groups %d: %s", i, text);
	}
	prefs_format_number(999, text, sizeof text);
	CHECK(!strcmp(text, "999"), "no separator below 1000");
	desk_prefs.v[P_THOUSANDS] = 0;
	desk_prefs.v[P_DECIMAL] = 1;
	CHECK(prefs_decimal() == ',', "decimal comma");
	desk_prefs.v[P_DECIMAL] = 0;

	panels_open(PANEL_REGION);
	Win *panel = wm_front();
	CHECK(panel == panels_window(PANEL_REGION), "Region opens");
	shot(dir, "08l-region");
	int x = panel->content.x0, y = panel->content.y0;
	int keys[] = {15, 57, 108, 108, 28};	/* Date format: 2026-12-21 */
	for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; i++) wm_key(keys[i], 1, 0, 0, ++t);
	press_at(x + 30, y + 56, &t);		/* 24-hour clock off */
	changed_groups = 0;
	press_at(x + 360 - 55, y + 232 - 24, &t);
	CHECK(!panels_window(PANEL_REGION) && desk_prefs.v[P_DATE_FORMAT] == 2 && !desk_prefs.v[P_CLOCK24] &&
	      changed_groups == (DESK_PREFS_REGION | DESK_PREFS_CLOCK), "Region saves its formats and the clock");
	panels_init(501, hooks);
	CHECK(desk_prefs.v[P_DATE_FORMAT] == 2 && !desk_prefs.v[P_CLOCK24], "Region persists");
	panels_set_pref(P_CLOCK24, 1);
	panels_set_pref(P_DATE_FORMAT, 0);
	*clock = t;
}

/* Energy Saver: dims, turns off, stays idle and wakes without the click. */
static void test_energy(const char *dir, uint32_t *clock)
{
	uint32_t t = *clock;
	panels_open(PANEL_ENERGY);
	Win *panel = wm_front();
	CHECK(panel == panels_window(PANEL_ENERGY), "Energy Saver opens");
	shot(dir, "08m-energy-saver");
	int x = panel->content.x0, y = panel->content.y0;
	int keys[] = {15, 57, 108, 28, 15, 57, 108, 28};	/* dim after 2, off after 5 minutes */
	for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; i++) wm_key(keys[i], 1, 0, 0, ++t);
	press_at(x + 360 - 55, y + 220 - 24, &t);
	CHECK(!panels_window(PANEL_ENERGY) && desk_prefs.v[P_DIM] == 1 && desk_prefs.v[P_BLANK] == 1,
	      "Energy Saver saves");
	/* plat_now_ms() is 1000 here: the timer restarted when it saved. */
	int timeout = wm_timeout(1000);
	CHECK(timeout >= 0 && timeout <= 120000, "the dim deadline bounds the timeout (%d)", timeout);
	memset(energy_calls, 0, sizeof energy_calls);
	wm_tick(1000 + 119999);
	CHECK(!wm_energy_level(), "not dimmed early");
	wm_tick(1000 + 120000);
	CHECK(wm_energy_level() == 1 && energy_calls[1] == 1, "dimmed after 2 minutes");
	timeout = wm_timeout(1000 + 120000);
	CHECK(timeout > 0 && timeout <= 180000, "then the off deadline (%d)", timeout);
	wm_tick(1000 + 300000);
	CHECK(wm_energy_level() == 2 && energy_calls[2] == 1, "off after 5 minutes");
	CHECK(wm_timeout(1000 + 300001) < 0, "no wakeups while the screen is off");
	unsigned before = submitted;
	wm_tick(1000 + 400000);
	CHECK(submitted == before, "nothing is painted while the screen is off");
	int n = ncommands, ev = nev;
	wm_button(0, 1, ++t);
	CHECK(!wm_energy_level() && energy_calls[0] == 1 && submitted > before, "a click wakes the screen");
	wm_button(0, 0, ++t);
	CHECK(ncommands == n && nev == ev, "the waking click does nothing else");
	panels_set_pref(P_DIM, 0);
	panels_set_pref(P_BLANK, 0);
	wm_tick(1000 + 100000000);
	CHECK(!wm_energy_level(), "Never turns it off");
	*clock = t;
}

static Win *desktop_win(void)
{
	for (int i = 0; i < wm_nwins; i++)
		if (wm_wins[i]->flags & DESK_WF_DESKTOP) return wm_wins[i];
	return NULL;
}

/* Apple Menu Options and the Recent submenus in the Apple menu. */
static void test_apple_menu(const char *dir, uint32_t *clock)
{
	uint32_t t = *clock;
	panels_open(PANEL_APPLE_MENU);
	Win *panel = wm_front();
	CHECK(panel == panels_window(PANEL_APPLE_MENU), "Apple Menu Options opens");
	shot(dir, "08n-apple-menu-options");
	wm_key(1, 1, 0, 0, ++t);
	CHECK(!panels_window(PANEL_APPLE_MENU), "Apple Menu Options cancels");
	CHECK(prefs_recent_limit(0) == 15 && prefs_recent_limit(1) == 15, "15 of each by default");
	Win *desk = desktop_win();
	CHECK(desk != NULL, "a desktop Finder for the recent items");
	if (!desk) return;
	wm_recent_item(&(struct desk_recent_item){.kind = DESK_RECENT_CLEAR, .generation = 7});
	wm_recent_item(&(struct desk_recent_item){.kind = DESK_RECENT_APP, .generation = 7, .name = "SimpleText"});
	wm_recent_item(&(struct desk_recent_item){.kind = DESK_RECENT_DOC, .generation = 7, .name = "Letter"});
	wm_recent_item(&(struct desk_recent_item){.kind = DESK_RECENT_DOC, .generation = 7,
		.name = "A very long document name that does not fit"});
	wm_recent_item(&(struct desk_recent_item){.kind = DESK_RECENT_DOC, .generation = 6, .name = "Stale"});
	/* Apple menu: About, -, Control Panels, Recent Applications, Recent Documents. */
	move_to(13, 10, &t);
	wm_button(0, 1, ++t);
	move_to(70, 92, &t);
	move_to(205, 92, &t);
	move_to(245, 108, &t);
	shot(dir, "08o-recent-documents");
	nev = 0;
	wm_button(0, 0, ++t);
	blink_out(&t);
	CHECK(count_ev(desk, DESK_EV_MENU, F_OPEN_RECENT, 7 << 16 | 0 << 8 | 1) == 1,
	      "a recent document goes to the Finder by kind, index and generation");
	move_to(13, 10, &t);
	wm_button(0, 1, ++t);
	move_to(70, 76, &t);
	move_to(205, 76, &t);
	move_to(245, 76, &t);
	nev = 0;
	wm_button(0, 0, ++t);
	blink_out(&t);
	CHECK(count_ev(desk, DESK_EV_MENU, F_OPEN_RECENT, 7 << 16 | 1 << 8 | 0) == 1, "a recent application");
	/* Submenus off: the row below Control Panels is a separator. */
	CHECK(!panels_set_pref(P_SUBMENUS, 0) && !desk_prefs.v[P_SUBMENUS], "turn submenus off");
	move_to(13, 10, &t);
	wm_button(0, 1, ++t);
	move_to(70, 76, &t);
	move_to(205, 76, &t);
	nev = 0;
	int n = ncommands;
	wm_button(0, 0, ++t);
	CHECK(!count_ev(desk, DESK_EV_MENU, -1, -1) && ncommands == n, "no Recent submenus when they are off");
	panels_set_pref(P_SUBMENUS, 1);
	CHECK(panels_set_pref(P_RECENT_DOCS, 9) < 0, "values out of range are refused");
	/* Registered applications (appreg.h) after Clock, before Read Me:
	 * rows 9 and 10 below About, 16 pixels each. */
	test_apps[0] = "Hello";
	test_apps[1] = "Sketch Pad";
	ntest_apps = 2;
	move_to(13, 10, &t);
	wm_button(0, 1, ++t);
	move_to(70, 188, &t);
	shot(dir, "08p-registered-apps");
	n = ncommands;
	wm_button(0, 0, ++t);
	for (int k = 0; k < 12; k++) wm_tick(t += 40);
	CHECK(ncommands == n+1 && commands[n] == CMD_NATIVE + 1, "a registered application by its index");
	move_to(13, 10, &t);
	wm_button(0, 1, ++t);
	move_to(70, 204, &t);
	n = ncommands;
	wm_button(0, 0, ++t);
	for (int k = 0; k < 12; k++) wm_tick(t += 40);
	CHECK(ncommands == n+1 && commands[n] == CMD_README, "Read Me follows them");
	ntest_apps = 0;
	*clock = t;
}

static char hostname_set[64];
static int test_set_hostname(const char *name) { snprintf(hostname_set, sizeof hostname_set, "%s", name); return 0; }
static unsigned test_sharing_status(void) { return SHARE_REMOTE_INSTALLED | SHARE_SSH; }
static int admin_flag = 1;
static int test_admin_flag(void) { return admin_flag; }

static void test_sharing(const char *dir, uint32_t *clock, PanelHooks *hooks)
{
	uint32_t t = *clock;
	ncommands = 0;	/* (it keeps 16) */
	hooks->set_hostname = test_set_hostname;
	hooks->sharing = test_sharing_status;
	hooks->admin = test_admin_flag;
	panels_init(501, hooks);
	panels_open(PANEL_SHARING);
	Win *panel = wm_front();
	CHECK(panel == panels_window(PANEL_SHARING), "Sharing opens");
	int x = panel->content.x0, y = panel->content.y0;
	press_at(x + 250, y + 24, &t);
	for (int i = 0; i < 70; i++) wm_key(14, 1, 8, 0, ++t);
	type_text("quadra_610.lan", &t);	/* '_' and '.' are not typed */
	shot(dir, "08p-sharing");
	press_at(x + 380 - 55, y + 262 - 24, &t);
	CHECK(!panels_window(PANEL_SHARING) && !strcmp(hostname_set, "quadra610lan"), "set the computer name");
	panels_open(PANEL_SHARING);
	press_at(x + 250, y + 24, &t);
	for (int i = 0; i < 70; i++) wm_key(14, 1, 8, 0, ++t);
	type_text("-x", &t);
	hostname_set[0] = 0;
	press_at(x + 380 - 55, y + 262 - 24, &t);
	CHECK(panels_window(PANEL_SHARING) && !hostname_set[0], "an invalid name keeps the panel open");
	wm_key(1, 1, 0, 0, ++t);
	CHECK(panels_hostname_ok("copland") && panels_hostname_ok("a-1") && !panels_hostname_ok("a-") &&
	      !panels_hostname_ok("") && !panels_hostname_ok("a.b"), "host name rules");
	/* Remote Access opens from Sharing. */
	panels_open(PANEL_SHARING);
	int n = ncommands;
	press_at(x + 16 + 70, y + 172 + 12, &t);
	CHECK(ncommands == n + 1 && commands[ncommands-1] == CMD_REMOTE, "Remote Access... from Sharing");
	if (panels_window(PANEL_SHARING)) wm_key(1, 1, 0, 0, ++t);
	*clock = t;
}

/* Printers: a temporary printers.conf, ~/.macprint in memory and a fake
 * macprintd in a child process. */
static char written_conf[8192], user_text[1024];
static int conf_writes, mkdirs, connects, service_up;
static int test_write_printers(const char *text)
{
	conf_writes++;
	snprintf(written_conf, sizeof written_conf, "%s", text);
	return 0;
}
static int test_user_file(const char *name, char *text, int size, int write)
{
	if (strcmp(name, ".macprint")) return -1;
	if (write) { snprintf(user_text, sizeof user_text, "%.*s", size, text); return 0; }
	int n = strlen(user_text);
	if (n > size) n = size;
	memcpy(text, user_text, n);
	return n;
}
static int test_user_mkdir(const char *path) { (void)path; mkdirs++; return 0; }
static void fake_macprintd(int fd)
{
	struct timeval tv = {2, 0};
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	uint8_t in[64], out[sizeof(MpHeader) + sizeof(MpItem)];
	for (;;) {
		ssize_t n = recv(fd, in, sizeof in, 0);
		if (n < (ssize_t)sizeof(MpHeader)) _exit(0);
		if (!memcmp(in, "LIST", 4)) {
			for (int i = 0; i < 2; i++) {
				MpItem item = {.id = 5 + i, .uid = 501, .state = i ? MP_WAITING : MP_PRINTING, .pages = 3};
				snprintf(item.name, sizeof item.name, i ? "Budget" : "Letter to Anna");
				strcpy(item.printer, i ? "Office" : "PDF");
				MpHeader h = {{'I', 'T', 'E', 'M'}, sizeof item};
				memcpy(out, &h, sizeof h);
				memcpy(out + sizeof h, &item, sizeof item);
				send(fd, out, sizeof out, 0);
			}
			MpHeader end = {{'E', 'N', 'D', ' '}, 0};
			send(fd, &end, sizeof end, 0);
		} else {
			MpHeader ok = {{'O', 'K', ' ', ' '}, 0};
			send(fd, &ok, sizeof ok, 0);
		}
	}
}
static int test_print_connect(void)
{
	connects++;
	if (!service_up) return -1;
	int sv[2];
	if (socketpair(AF_UNIX, SOCK_DGRAM, 0, sv)) return -1;
	pid_t pid = fork();
	if (!pid) { close(sv[0]); fake_macprintd(sv[1]); }
	close(sv[1]);
	struct timeval tv = {2, 0};
	setsockopt(sv[0], SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
	return sv[0];
}

static void test_printers(const char *dir, uint32_t *clock, PanelHooks *hooks)
{
	uint32_t t = *clock;
	char path[] = "/tmp/desk-printers-XXXXXX";
	int fd = mkstemp(path);
	if (fd < 0) { CHECK(0, "create printers.conf"); return; }
	static const char conf[] =
		"printer PDF   pdf      -\n"
		"printer Office ipp     ipp://192.168.0.50/ipp/print\n"
		"printer Laser  socket  192.168.0.51:9100\n"
		"default Office\n"
		"appletalk \"Linux Printer\" Office\n";
	CHECK(write(fd, conf, sizeof conf - 1) == sizeof conf - 1, "write printers.conf");
	close(fd);
	hooks->printers_conf = path;
	hooks->write_printers = test_write_printers;
	hooks->user_file = test_user_file;
	hooks->user_mkdir = test_user_mkdir;
	hooks->print_connect = test_print_connect;
	hooks->home = "/home/mac";
	panels_init(501, hooks);
	panels_open(PANEL_PRINTERS);
	Win *panel = wm_front();
	CHECK(panel == panels_window(PANEL_PRINTERS), "Printers opens");
	CHECK(panel->content.y1 - panel->content.y0 <= 480 - 2 * 20 - 2, "Printers fits a 640x480 screen");
	int x = panel->content.x0, y = panel->content.y0;
	shot(dir, "08q-printers");
	press_at(x + 100, y + 45 + 2*20 + 10, &t);	/* Laser */
	press_at(x + 16 + 55, y + 154 + 12, &t);	/* Make Default */
	press_at(x + 250, y + 198, &t);			/* AppleTalk name */
	type_text("Laser Room", &t);
	press_at(x + 100, y + 240, &t);			/* a new printer */
	type_text("Lab2", &t);
	press_at(x + 200, y + 272, &t);
	type_text("ipp://10.0.2.2/ipp/print", &t);
	press_at(x + 368, y + 240, &t);			/* Add */
	shot(dir, "08r-printers-edited");
	CHECK(!conf_writes, "edits wait for Save");
	press_at(x + 420 - 55, y + 332 - 24, &t);
	PrintConf c;
	CHECK(!panels_window(PANEL_PRINTERS) && conf_writes == 1 && !printconf_parse(&c, written_conf) &&
	      !strcmp(c.def, "Laser") && c.count == 4 && printconf_find(&c, "Lab2") == 3 &&
	      !strcmp(printconf_appletalk(&c, "Laser"), "Laser Room") &&
	      !strcmp(printconf_appletalk(&c, "Office"), "Linux Printer"), "save printers.conf");
	/* A bad address is refused before Save. */
	panels_open(PANEL_PRINTERS);
	press_at(x + 100, y + 240, &t);
	type_text("Bad", &t);
	press_at(x + 200, y + 272, &t);
	type_text("http://x", &t);
	press_at(x + 368, y + 240, &t);
	press_at(x + 420 - 55, y + 332 - 24, &t);
	CHECK(!panels_window(PANEL_PRINTERS) && conf_writes == 1, "an unchanged list is not written");
	/* Others see the list but cannot change it. */
	admin_flag = 0;
	panels_open(PANEL_PRINTERS);
	press_at(x + 100, y + 45 + 2*20 + 10, &t);
	press_at(x + 16 + 55, y + 154 + 12, &t);
	shot(dir, "08s-printers-user");
	press_at(x + 420 - 55, y + 332 - 24, &t);
	CHECK(conf_writes == 1, "only administrators change printers");
	admin_flag = 1;

	/* PDF Printer page: the user's folder and the open choice. */
	panels_open(PANEL_PRINTERS);
	int keys[] = {15, 57, 108, 28};
	for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; i++) wm_key(keys[i], 1, 0, 0, ++t);
	shot(dir, "08t-pdf-printer");
	press_at(x + 200, y + 76, &t);
	for (int i = 0; i < 60; i++) wm_key(14, 1, 8, 0, ++t);
	type_text("/home/mac/PDFs", &t);
	press_at(x + 24, y + 110, &t);
	press_at(x + 420 - 55, y + 332 - 24, &t);
	CHECK(!panels_window(PANEL_PRINTERS) && !strcmp(user_text, "pdf_folder /home/mac/PDFs\nopen_pdf 0\n") &&
	      mkdirs == 1, "save ~/.macprint and make the folder");
	panels_open(PANEL_PRINTERS);
	for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; i++) wm_key(keys[i], 1, 0, 0, ++t);
	press_at(x + 200, y + 76, &t);
	for (int i = 0; i < 60; i++) wm_key(14, 1, 8, 0, ++t);
	type_text("PDFs", &t);
	press_at(x + 420 - 55, y + 332 - 24, &t);
	CHECK(panels_window(PANEL_PRINTERS) && !strcmp(user_text, "pdf_folder /home/mac/PDFs\nopen_pdf 0\n"),
	      "a relative folder is refused");
	wm_key(1, 1, 0, 0, ++t);

	/* Print Queue: not running, then two jobs and Cancel. */
	panels_open(PANEL_PRINTERS);
	int queue[] = {15, 57, 108, 108, 28};
	for (unsigned i = 0; i < sizeof queue / sizeof queue[0]; i++) wm_key(queue[i], 1, 0, 0, ++t);
	CHECK(connects == 1, "the queue asks the service");
	shot(dir, "08u-queue-not-running");
	service_up = 1;
	press_at(x + 16 + 45, y + 214 + 12, &t);	/* Refresh */
	press_at(x + 100, y + 63 + 10, &t);		/* the first job */
	shot(dir, "08v-queue");
	press_at(x + 114 + 50, y + 214 + 12, &t);	/* Cancel Job */
	CHECK(connects == 4, "Cancel Job sends CNCL, then lists again (%d)", connects);
	wm_key(1, 1, 0, 0, ++t);
	CHECK(!panels_window(PANEL_PRINTERS), "Printers closes");
	service_up = 0;
	while (waitpid(-1, NULL, 0) > 0) {}
	unlink(path);
	hooks->printers_conf = NULL;
	*clock = t;
}

static void test_prefs_panels(const char *dir, uint32_t *clock)
{
	uint32_t t = *clock;
	/* Control Panels: one alphabetical list of native panels. */
	static const char *const order[] = {
		"Accessibility", "Appearance", "Apple Menu Options", "Date & Time", "Desktop Patterns", "Displays",
		"Dock", "Energy Saver", "General Controls", "Keyboard", "Labels", "MacBox", "Memory",
		"Mission Control", "Mouse", "Network", "Printers", "Region", "Remote Access", "Sharing",
		"Snapshots", "Sound", "Startup Disk", "Users", "Views"
	};
	int sorted = 1;
	for (unsigned i = 0; i < sizeof order / sizeof order[0]; i++)
		if (wm_panel_row(order[i]) != (int)i) {
			printf("  %s is row %d, want %u\n", order[i], wm_panel_row(order[i]), i);
			sorted = 0;
		}
	CHECK(sorted, "Control Panels are sorted by name");
	CHECK(wm_panel_row("Color") < 0, "unknown panels have no row");

	/* The text format round-trips and rejects bad values. */
	struct desk_prefs a, b;
	prefs_defaults(&a);
	a.v[P_HIGHLIGHT] = 3;
	a.v[P_ACCENT] = 2;
	a.v[P_ZONE] = 7;
	a.v[P_COL_VERSION] = 1;
	strcpy(a.label[0], "Urgent");
	char text[2048];
	CHECK(prefs_format(&a, text, sizeof text) > 0, "format preferences");
	prefs_defaults(&b);
	prefs_parse(&b, text);
	CHECK(!memcmp(a.v, b.v, sizeof a.v) && !memcmp(a.label, b.label, sizeof a.label), "preferences round-trip");
	prefs_parse(&b, "highlight=99\naccent=x\nlabel.2=\nlabel.3= lead\nlabel.4=Way too long a label\nzone=3\nbogus=1");
	CHECK(b.v[P_HIGHLIGHT] == 3 && b.v[P_ACCENT] == 2 && b.v[P_ZONE] == 3 &&
	      !strcmp(b.label[1], "Hot") && !strcmp(b.label[2], "In Progress") && !strcmp(b.label[3], "Cool"),
	      "invalid preference values are ignored");
	CHECK(prefs_format(&a, text, 40) < 0, "short buffer is refused");
	CHECK(prefs_diff(&a, &b) == DESK_PREFS_CLOCK, "diff names the changed groups");
	strcpy(b.label[6], "Later");
	CHECK(prefs_diff(&a, &b) == (DESK_PREFS_CLOCK | DESK_PREFS_LABELS), "label names are a group");

	/* Appearance colours, including Other and one-bit screens. */
	desk_prefs = a;
	desk_prefs.v[P_HIGHLIGHT] = 1;	/* Blue */
	desk_prefs.v[P_ACCENT] = 1;	/* Blue */
	desk_prefs.v[P_STYLE] = 2;
	prefs_apply_gfx();
	CHECK(C_SELECT == palette_nearest(0xcc, 0xcc, 0xff) && gfx_select_ink() == C_BLACK,
	      "highlight colour selects with black text");
	CHECK(C_HILITE == palette_nearest(0x33, 0x66, 0x99) && gfx_platinum, "accent and Platinum style apply");
	desk_prefs.v[P_HIGHLIGHT] = PREFS_HIGHLIGHTS - 1;
	desk_prefs.v[P_OTHER_R] = 5; desk_prefs.v[P_OTHER_G] = 5; desk_prefs.v[P_OTHER_B] = 0;
	prefs_apply_gfx();
	CHECK(C_SELECT == palette_nearest(0xff, 0xff, 0x00), "Other highlight colour");
	gfx_screen_bits = 1;
	prefs_apply_gfx();
	CHECK(C_SELECT == C_BLACK, "one-bit screens keep inverse highlight");
	gfx_screen_bits = 8;
	prefs_defaults(&desk_prefs);
	prefs_apply_gfx();
	CHECK(C_SELECT == C_BLACK && C_HILITE == palette_nearest(0x33, 0x33, 0x66) &&
	      C_TITLE_LINE == palette_nearest(0x88, 0x88, 0x88) && !gfx_platinum, "defaults keep the standard look");

	/* Clock, double-click and tracking helpers. */
	struct tm tm = {.tm_hour = 13, .tm_min = 5};
	char label[6];
	prefs_clock_label(&tm, label);
	CHECK(!strcmp(label, "13:05"), "24-hour clock");
	desk_prefs.v[P_CLOCK24] = 0;
	prefs_clock_label(&tm, label);
	CHECK(!strcmp(label, "1:05"), "12-hour clock");
	tm.tm_hour = 0;
	prefs_clock_label(&tm, label);
	CHECK(!strcmp(label, "12:05"), "12-hour midnight");
	desk_prefs.v[P_CLOCK] = 0;
	prefs_clock_label(&tm, label);
	CHECK(!label[0], "clock off");
	desk_prefs.v[P_DOUBLE_CLICK] = 2;
	CHECK(prefs_click_ms(450) == 300 && wm_click_ms(450) == 300, "fast double-click");
	int rem = 0;
	CHECK(prefs_accel(5, &rem) == 5, "normal tracking is one to one");
	desk_prefs.v[P_TRACKING] = 0;
	int sum = 0;
	for (int i = 0; i < 4; i++) sum += prefs_accel(1, &rem);
	CHECK(sum == 2, "tablet tracking halves motion and keeps the remainder");
	desk_prefs.v[P_TRACKING] = 6;
	rem = 0;
	CHECK(prefs_accel(-4, &rem) == -12 && prefs_accel(1, &rem) == 1, "fast tracking accelerates large moves");
	prefs_defaults(&desk_prefs);

	/* Panels save their own groups per user. */
	char path[] = "/tmp/desk-prefs-XXXXXX";
	if (!mkdtemp(path)) { CHECK(0, "create settings directory"); return; }
	preferences = open(path, O_RDONLY | O_DIRECTORY);
	PanelHooks hooks = {test_admin, test_set_time, test_changed};
	panels_init(501, &hooks);
	panels_open(PANEL_APPEARANCE);
	Win *panel = wm_front();
	CHECK(panel && panel->kind == WK_PREFS && panel == panels_window(PANEL_APPEARANCE), "Appearance opens");
	shot(dir, "08d-appearance");
	/* Highlight: Tab, open the popup, one down, choose. */
	int keys[] = {15, 57, 108, 28};
	for (unsigned i = 0; i < sizeof keys / sizeof keys[0]; i++) wm_key(keys[i], 1, 0, 0, ++t);
	CHECK(desk_prefs.v[P_HIGHLIGHT] == 0, "edits wait for Save");
	int x = panel->content.x0, y = panel->content.y0;
	changed_groups = 0;
	press_at(x + 360 - 55, y + 288 - 24, &t);
	CHECK(wm_front() != panel && desk_prefs.v[P_HIGHLIGHT] == 1 && changed_groups == DESK_PREFS_APPEARANCE &&
	      C_SELECT != C_BLACK, "save Appearance");
	panels_init(502, &hooks);
	CHECK(desk_prefs.v[P_HIGHLIGHT] == 0 && C_SELECT == C_BLACK, "per-user defaults");
	panels_init(501, &hooks);
	CHECK(desk_prefs.v[P_HIGHLIGHT] == 1, "load saved Appearance");

	/* Labels: rename label 1 and keep the other groups. */
	panels_open(PANEL_LABELS);
	panel = wm_front();
	x = panel->content.x0, y = panel->content.y0;
	press_at(x + 200, y + 24, &t);
	for (int i = 0; i < 12; i++) wm_key(14, 1, 8, 0, ++t);
	type_text("Urgent", &t);
	shot(dir, "08e-labels");
	press_at(x + 360 - 55, y + 254 - 24, &t);
	CHECK(!strcmp(prefs_label_name(1), "Urgent") && desk_prefs.v[P_HIGHLIGHT] == 1, "rename a label");
	/* Empty names are refused. */
	panels_open(PANEL_LABELS);
	press_at(x + 200, y + 52, &t);
	for (int i = 0; i < 12; i++) wm_key(14, 1, 8, 0, ++t);
	press_at(x + 360 - 55, y + 254 - 24, &t);
	CHECK(wm_front() == panels_window(PANEL_LABELS) && !strcmp(prefs_label_name(2), "Hot"),
	      "an empty label name keeps the panel open");
	wm_key(1, 1, 0, 0, ++t);
	CHECK(!panels_window(PANEL_LABELS), "Escape cancels");

	/* Date & Time sets the clock for administrators. */
	panels_open(PANEL_DATETIME);
	panel = wm_front();
	x = panel->content.x0, y = panel->content.y0;
	press_at(x + 200, y + 24, &t);
	for (int i = 0; i < 12; i++) wm_key(14, 1, 8, 0, ++t);
	type_text("2030-01-02", &t);
	shot(dir, "08f-date-time");
	clock_sets = 0;
	press_at(x + 360 - 55, y + 236 - 24, &t);
	struct tm set;
	localtime_r(&clock_set_to, &set);
	CHECK(clock_sets == 1 && set.tm_year == 130 && set.tm_mon == 0 && set.tm_mday == 2, "set the date");
	panels_open(PANEL_DATETIME);
	press_at(x + 200, y + 24, &t);
	for (int i = 0; i < 5; i++) wm_key(14, 1, 8, 0, ++t);
	type_text("x13-01", &t);
	press_at(x + 360 - 55, y + 236 - 24, &t);
	CHECK(clock_sets == 1 && panels_window(PANEL_DATETIME), "malformed dates keep the panel open");
	wm_key(1, 1, 0, 0, ++t);

	const char *names[] = {"08g-general", "08h-keyboard", "08i-mouse", "08j-views", "08k-memory"};
	int which[] = {PANEL_GENERAL, PANEL_KEYBOARD, PANEL_MOUSE, PANEL_VIEWS, PANEL_MEMORY};
	for (int i = 0; i < 5; i++) {
		panels_open(which[i]);
		CHECK(wm_front() == panels_window(which[i]), "panel opens");
		shot(dir, names[i]);
		wm_key(1, 1, 0, 0, ++t);
		if (panels_window(which[i])) press_at(wm_front()->content.x1 - 55, wm_front()->content.y1 - 24, &t);
		CHECK(!panels_window(which[i]), "panel closes");
	}
	/* Defaults restore every group of a panel. */
	panels_open(PANEL_APPEARANCE);
	panel = wm_front();
	press_at(panel->content.x0 + 60, panel->content.y0 + 288 - 24, &t);
	press_at(panel->content.x0 + 360 - 55, panel->content.y0 + 288 - 24, &t);
	CHECK(desk_prefs.v[P_HIGHLIGHT] == 0 && !strcmp(prefs_label_name(1), "Urgent"), "Appearance defaults");
	test_region(dir, &t, &hooks);
	test_energy(dir, &t);
	test_apple_menu(dir, &t);
	test_sharing(dir, &t, &hooks);
	test_printers(dir, &t, &hooks);
	unlinkat(preferences, "501-prefs", 0);
	close(preferences);
	preferences = -1;
	rmdir(path);
	/* Leave the rest of the run with the built-in look. */
	prefs_defaults(&desk_prefs);
	prefs_apply_gfx();
	memset(&desk_prefs, 0, sizeof desk_prefs);
	wm_prefs_changed(~0u);
	*clock = t;
}

static void test_mission_panel(const char *dir, uint32_t *clock)
{
	char path[] = "/tmp/desk-mission-XXXXXX";
	if (!mkdtemp(path)) { CHECK(0, "create settings directory"); return; }
	preferences = open(path,O_RDONLY|O_DIRECTORY);
	uint32_t t = *clock;
	mission_init(501);
	mission_open();
	Win *panel = wm_front();
	CHECK(panel && panel->kind == WK_MISSION, "Mission Control panel opens");
	mission_open();
	CHECK(wm_front() == panel, "reuse the open panel");
	shot(dir,"08c-mission-control");
	/* Tab through the popups and select boxes, fast and no cache. */
	int keys[] = {15,57,108,108,28, 15,57,102,28, 15,57,102,28};
	for (unsigned i = 0; i < sizeof keys/sizeof keys[0]; i++)
		wm_key(keys[i],1,0,0,++t);
	CHECK(wm_mission.style == MISSION_AUTO, "edits wait for Save");
	int x = panel->content.x0, y = panel->content.y0;
	press_at(x+280,y+196,&t);
	CHECK(wm_front() != panel && wm_mission.style == MISSION_BOXES &&
	      wm_mission.frame_ms == 16 && !wm_mission.cache_kib, "save Mission Control preferences");
	mission_init(502);
	CHECK(wm_mission.style == MISSION_AUTO && wm_mission.cache_kib == 512, "per-user defaults");
	mission_init(501);
	CHECK(wm_mission.style == MISSION_BOXES && wm_mission.frame_ms == 16 &&
	      !wm_mission.cache_kib, "load saved preferences");
	wm_key(67,1,0,0,++t);
	wm_tick(++t);
	submitted = 0;
	wm_tick(t += 15);
	CHECK(!submitted, "fast outline waits for the selected interval");
	wm_tick(++t);
	CHECK(submitted && submitted < scr.w*scr.h/2, "saved fast outline advances at 16 ms");
	wm_tick(t += 16);
	wm_key(1,1,0,0,++t);
	wm_tick(++t);
	wm_tick(t += 100);
	mission_open();
	press_at(x+56,y+196,&t);
	wm_key(1,1,0,0,++t);
	CHECK(wm_mission.style == MISSION_BOXES, "Escape cancels reset");
	mission_open();
	press_at(x+56,y+196,&t);
	int fd = preferences;
	preferences = -1;
	press_at(x+280,y+196,&t);
	CHECK(wm_front()->kind == WK_MISSION && wm_mission.style == MISSION_BOXES,
	      "failed save preserves settings and keeps panel open");
	preferences = fd;
	press_at(x+280,y+196,&t);
	mission_init(501);
	CHECK(wm_mission.style == MISSION_AUTO && wm_mission.cache_kib == 512 &&
	      wm_mission.frame_ms == 26, "restore defaults");
	CHECK(!settings_save("501-mission","2 0 2048\n"), "write invalid speed");
	mission_init(501);
	CHECK(wm_mission.style == MISSION_AUTO && wm_mission.frame_ms == 26, "reject invalid settings");
	unlinkat(preferences,"501-mission",0);
	close(preferences);
	preferences = -1;
	rmdir(path);
	*clock = t;
}

/* Finder drag image: System 7 outlines of each icon and name follow the
 * pointer, a folder window that would receive the drop gets a frame, and
 * Option adds a copy badge. Everything comes off again on release. */
/* Expedition's fixed tile comes after Terminal's (workspace.h). With no
 * window it starts Expedition; its windows, whatever page title they
 * show, go to that tile and add none of their own. left is the Dock's
 * left edge on a W x H screen with the Dock showing over windows. */
static void test_dock_expedition(const char *dir, uint8_t *guest, int left, uint32_t *clock)
{
	uint32_t t = *clock;
	int W = scr.w, H = scr.h;
	uint8_t *pix = scr.pix;
	int term_x = left + 5 + 2*42 + 21, web_x = left + 5 + 3*42 + 21;
	ncommands = 0;
	move_to(web_x, H-25, &t);
	check_dock_name(web_x, 3, "Expedition");
	wm_button(0, 1, ++t);
	wm_button(0, 0, ++t);
	CHECK(ncommands == 1 && commands[0] == CMD_BROWSER, "Expedition tile starts Expedition");
	move_to(term_x, H-25, &t);
	check_dock_name(term_x, 3, "Terminal");
	wm_button(0, 1, ++t);
	wm_button(0, 0, ++t);
	CHECK(ncommands == 2 && commands[1] == CMD_TERMINAL, "Terminal tile still starts Terminal");
	move_to(20, 40, &t);
	/* The compass: a red north needle, white tail and blue dial.
	 * The tile rests seven pixels above the edge. */
	int top = H - 7 - 32, x0 = web_x - 16;
	CHECK(pix[(top+13)*W + x0+20] == C_RED && pix[(top+19)*W + x0+13] == C_WHITE &&
	      pix[(top+19)*W + x0+20] == C_BLUE && pix[(top+16)*W + x0] == C_GRAY2,
	      "Expedition compass in colour");
	int saved_bits = gfx_screen_bits;
	gfx_screen_bits = 1;
	wm_redraw_all();
	int only_bw = 1;
	for (int y = top; y < top+32; y++)
		for (int x = x0; x < x0+32; x++)
			if (pix[y*W+x] != C_BLACK && pix[y*W+x] != C_WHITE) only_bw = 0;
	CHECK(only_bw && pix[(top+13)*W + x0+20] == C_BLACK && pix[(top+19)*W + x0+13] == C_WHITE &&
	      pix[(top+7)*W + x0+16] == C_BLACK, "Expedition compass in black and white");
	shot(dir, "12b-dock-expedition-1bit");
	gfx_screen_bits = saved_bits;
	wm_redraw_all();
	/* The server keeps the Expedition role on a zoomable window with or
	 * without a resize box, as it does Terminal's, and never on its own. */
	CHECK(wm_zoom_flags(DESK_WF_ZOOM | DESK_WF_BROWSER) &&
	      wm_zoom_flags(DESK_WF_ZOOM | DESK_WF_GROW | DESK_WF_BROWSER) &&
	      wm_zoom_flags(DESK_WF_ZOOM | DESK_WF_TERMINAL) &&
	      wm_zoom_flags(DESK_WF_ZOOM | DESK_WF_GROW | DESK_WF_FINDER) &&
	      wm_zoom_flags(DESK_WF_ZOOM) && wm_zoom_flags(DESK_WF_ZOOM | DESK_WF_GROW),
	      "zoomable windows keep their role, with or without a resize box");
	CHECK(!wm_zoom_flags(DESK_WF_BROWSER) && !wm_zoom_flags(DESK_WF_GROW | DESK_WF_BROWSER) &&
	      !wm_zoom_flags(DESK_WF_ZOOM | DESK_WF_BROWSER | DESK_WF_TERMINAL) &&
	      !wm_zoom_flags(DESK_WF_ZOOM | DESK_WF_POLL) && !wm_zoom_flags(DESK_WF_ZOOM | DESK_WF_RAW) &&
	      !wm_zoom_flags(DESK_WF_ZOOM | DESK_WF_DESKTOP) && !wm_zoom_flags(DESK_WF_ZOOM | WM_BOOT_MAC),
	      "no other flag rides along with a zoomable window");
	/* A window titled by its page belongs to the tile. */
	int flags = DESK_WF_ZOOM | DESK_WF_GROW | DESK_WF_BROWSER;
	/* Expedition restricts its connection before it opens that window
	 * (restrict.h): the restriction must let these flags through, or the
	 * tile would never find the window. */
	CHECK(desk_restrict_window(flags, 0) && wm_zoom_flags(flags),
	      "a restricted connection may open Expedition's window, and the server keeps its role");
	CHECK(desk_restrict_window(DESK_WF_ZOOM | DESK_WF_BROWSER | DESK_WF_TERMINAL, 0) &&
	      !wm_zoom_flags(DESK_WF_ZOOM | DESK_WF_BROWSER | DESK_WF_TERMINAL),
	      "two roles at once pass the restriction but the server keeps neither");
	Win *page = wm_create(300, 160, 60, 60, "A Page", flags, guest, W, NULL, WK_CLIENT);
	int now_left = W/2;
	while (now_left > 0 && pix[(H-47)*W+now_left-1] == C_BLACK) now_left--;
	CHECK(now_left == left, "an Expedition window adds no Dock tile of its own");
	CHECK(pix[(H-6)*W + web_x] == C_BLACK, "Expedition tile shows a running window");
	check_consistent("Expedition window");
	shot(dir, "12c-dock-expedition");
	Win *desk = desktop_win();
	wm_select(desk);
	move_to(web_x, H-25, &t);
	wm_button(0, 1, ++t);
	wm_button(0, 0, ++t);
	CHECK(wm_front() == page && ncommands == 2, "Expedition tile brings its window forward");
	/* The tile's menu: from the bottom the window, the Dock's hiding,
	 * Close Window, Minimize, New Window (16 pixels a row). */
	move_to(web_x, H-25, &t);
	wm_button(1, 1, ++t);
	wm_button(1, 0, ++t);
	move_to(web_x, H-154, &t);
	wm_button(0, 1, ++t);
	wm_button(0, 0, ++t);
	for (int j = 0; j < 4; j++) wm_tick(t += 42);
	CHECK(ncommands == 3 && commands[2] == CMD_BROWSER, "Expedition's Dock menu opens a new window");
	check_consistent("Expedition Dock menu");
	wm_select(desk);
	move_to(web_x, H-25, &t);
	wm_button(1, 1, ++t);
	wm_button(1, 0, ++t);
	move_to(web_x, H-58, &t);
	wm_button(0, 1, ++t);
	wm_button(0, 0, ++t);
	for (int j = 0; j < 4; j++) wm_tick(t += 42);
	CHECK(wm_front() == page, "Expedition's Dock menu lists its windows");
	move_to(20, 40, &t);
	wm_destroy(page);
	wm_redraw_all();
	check_consistent("Expedition window closed");
	*clock = t;
}

/* With a window open the Dock hides. Touching the bottom edge slides it
 * up over about 150 ms; moving away slides it down again. Each frame
 * repaints only the Dock's own columns. */
static void test_dock_slide(uint8_t *guest, uint32_t *clock)
{
	uint32_t t = *clock;
	int W = scr.w, H = scr.h, effects = wm_effects, mode = wm_dock_mode();
	uint8_t *pix = scr.pix;
	wm_effects = 1;
	wm_dock_slide = 1;
	wm_set_dock_mode(DOCK_WINDOWS);
	Win *w = wm_create(300, 200, 100, 100, "Slide", DESK_WF_FINDER, guest, W, NULL, WK_CLIENT);
	move_to(W/2, H/2, &t);
	for (int k = 0; k < 40; k++) wm_tick(t += 16);	/* let the window's zoom finish */
	int top = (H-47)*W + W/2;
	CHECK(pix[top] != C_BLACK, "Dock hidden with a window open");
	move_to(10, H-1, &t);	/* away from the tiles: no magnified icon */
	CHECK(pix[top] != C_BLACK, "the Dock starts below the screen");
	unsigned most = 0;
	int frames = 0;
	for (int k = 0; k < 12 && pix[top] != C_BLACK; k++) {
		submitted = 0;
		wm_tick(t += 16);
		if (submitted > most) most = submitted;
		frames++;
	}
	CHECK(pix[top] == C_BLACK && frames >= 4 && frames <= 11, "Dock slides up in %d frames", frames);
	CHECK(most <= (unsigned)W * 47, "slide frames repaint the Dock strip only (%u pixels)", most);
	check_consistent("Dock revealed by sliding");
	move_to(W/2, H/2, &t);
	CHECK(pix[top] == C_BLACK, "hiding starts from the resting Dock");
	for (int k = 0; k < 12; k++) wm_tick(t += 16);
	CHECK(pix[top] != C_BLACK, "Dock slides away");
	check_consistent("Dock hidden by sliding");
	wm_destroy(w);
	wm_set_dock_mode(mode);
	wm_dock_slide = 0;
	wm_effects = effects;
	*clock = t;
}
/* Finder menu commands past the labels (New Finder Window, Back, Quick
 * Look, ...) reach the Finder like the older ones. */
static void test_finder_menu(uint8_t *guest, uint32_t *clock)
{
	uint32_t t = *clock;
	int effects = wm_effects;
	wm_effects = 0;
	Win *w = wm_create(300, 200, 100, 100, "Home", DESK_WF_FINDER, guest, scr.w, NULL, WK_CLIENT);
	for (int k = 0; k < 40; k++) wm_tick(t += 16);
	int fx = 10 + 13 + 12 + 10;	/* the File title, after the Apple menu */
	move_to(fx, 8, &t);
	wm_button(0, 1, ++t);
	move_to(fx + 20, 20 + 8, &t);	/* first item: New Finder Window */
	nev = 0;
	wm_button(0, 0, ++t);
	for (int k = 0; k < 10; k++) wm_tick(t += 50);
	CHECK(count_ev(w, DESK_EV_MENU, F_NEW_WINDOW, -1) == 1, "File > New Finder Window reaches the Finder (%d)",
	      count_ev(w, DESK_EV_MENU, -1, -1));
	wm_destroy(w);
	wm_effects = effects;
	*clock = t;
}
static void test_drag_image(const char *dir, uint8_t *guest, uint32_t *clock)
{
	uint32_t t = *clock;
	int W = scr.w, effects = wm_effects;
	uint8_t *pix = scr.pix;
	wm_effects = 1;
	int flags = DESK_WF_ZOOM | DESK_WF_GROW | DESK_WF_FINDER;
	Win *a = wm_create(300, 200, 40, 60, "Source", flags, guest, W, NULL, WK_CLIENT);
	Win *b = wm_create(300, 200, 420, 300, "Target", flags, guest, W, NULL, WK_CLIENT);
	wm_select(a);
	int px = a->content.x0 + 50, py = a->content.y0 + 50;
	move_to(px, py, &t);
	wm_button(0, 1, ++t);
	struct desk_drag_image m = {.count = 2, .r = {{34, 34, 66, 66}, {20, 70, 80, 86}}};
	wm_drag_image(a, &m);
	int qx = b->content.x0 + 100, qy = b->content.y0 + 100;
	move_to(qx - 20, qy, &t);
	move_to(qx, qy, &t);
	int dx = qx - px, dy = qy - py;
	int ox = a->content.x0 + 34 + dx + 10, oy = a->content.y0 + 34 + dy;
	CHECK(pix[oy*W + ox] == (((ox+oy) & 1) ? C_WHITE : C_BLACK) &&
	      pix[oy*W + ox+1] == (((ox+oy+1) & 1) ? C_WHITE : C_BLACK), "dotted icon outline follows the pointer");
	int ny = a->content.y0 + 86 + dy - 1, nx = a->content.x0 + 40 + dx;
	CHECK(pix[ny*W + nx] == (((nx+ny) & 1) ? C_WHITE : C_BLACK), "name outline follows the pointer");
	uint8_t frame = gfx_screen_bits > 1 && gfx_platinum ? C_HILITE : C_BLACK;
	CHECK(pix[(b->content.y0+40)*W + b->content.x0] == frame &&
	      pix[(b->content.y0+40)*W + b->content.x0+1] == frame, "target folder window is framed");
	/* Held over a folder window: scroll ticks every 100 ms name it. */
	nev = 0;
	for (int k = 0; k < 4; k++) wm_tick(t += 100);
	CHECK(count_ev(a, DESK_EV_MOUSE_MOVE, DESK_DRAG_SCROLL, (int)b->id) >= 3,
	      "drag scroll ticks while held over a folder window (%d)", count_ev(a, DESK_EV_MOUSE_MOVE, DESK_DRAG_SCROLL, -1));
	wm_key(56, 1, 0, DESK_MOD_ALT, ++t);
	CHECK(pix[(qy+13)*W + qx+9] == C_BLACK && pix[(qy+18)*W + qx+14] == C_BLACK &&
	      pix[(qy+15)*W + qx+11] == C_WHITE, "Option shows the copy badge");
	shot(dir, "17-file-drag");
	wm_key(56, 0, 0, 0, ++t);
	CHECK(pix[(qy+15)*W + qx+11] != C_WHITE || pix[(qy+18)*W + qx+14] != C_BLACK, "badge goes with Option");
	move_to(b->content.x0 + 150, b->content.y0 + 150, &t);
	wm_button(0, 0, ++t);
	move_to(5, 5, &t);
	check_consistent("drag image removed on release");
	/* Released where nothing can take it (the menu bar): the outlines
	 * zoom back to the source, then everything is restored. */
	wm_select(a);
	move_to(px, py, &t);
	wm_button(0, 1, ++t);
	wm_drag_image(a, &m);
	move_to(px + 30, 30, &t);
	move_to(px + 31, 5, &t);
	submitted = 0;
	wm_button(0, 0, ++t);
	unsigned snap = 0;
	for (int k = 0; k < 12; k++) {
		submitted = 0;
		wm_tick(t += 21);
		snap += submitted;
	}
	CHECK(snap > 0, "refused drop zooms back (%u pixels)", snap);
	move_to(5, 300, &t);
	check_consistent("snap-back finished");
	/* A press with nothing to carry (empty space, a marquee) draws nothing. */
	wm_select(a);
	move_to(px, py, &t);
	wm_button(0, 1, ++t);
	struct desk_drag_image none = {.count = 0};
	wm_drag_image(a, &none);
	move_to(px + 40, py + 40, &t);
	move_to(px + 41, py + 41, &t);
	wm_button(0, 0, ++t);
	move_to(5, 5, &t);
	check_consistent("empty drag image");
	wm_destroy(b);
	wm_destroy(a);
	wm_effects = effects;
	*clock = t;
}
static void test_dock_modes(const char *dir, uint8_t *guest, uint32_t *clock)
{
	char path[] = "/tmp/desk-dock-XXXXXX";
	if (!mkdtemp(path)) { CHECK(0, "create Dock settings directory"); return; }
	preferences = open(path,O_RDONLY|O_DIRECTORY);
	uint32_t t = *clock;
	int effects = wm_effects, W = scr.w, H = scr.h;
	int top = (H-47)*W + W/2;
	wm_effects = 0;
	dock_prefs_init(501);
	dock_prefs_open();
	Win *panel = wm_front();
	CHECK(panel->kind == WK_DOCK, "Dock preferences open");
	int x = panel->content.x0, y = panel->content.y0;
	press_at(x+25,y+64,&t);
	move_to(20,40,&t);
	shot(dir,"08d-dock-settings");
	CHECK(wm_dock_mode() == DOCK_OVERLAP, "visibility changes wait for Save");
	press_at(x+288,y+189,&t);
	CHECK(wm_dock_mode() == DOCK_WINDOWS, "save any-window mode");
	dock_prefs_init(502);
	CHECK(wm_dock_mode() == DOCK_OVERLAP, "Dock preferences are per user, overlap by default");
	dock_prefs_init(501);
	CHECK(wm_dock_mode() == DOCK_WINDOWS, "reload any-window mode");
	wm_set_dock_mode(DOCK_OVERLAP);
	move_to(20,40,&t);
	Win *w = wm_create(100,80,12,H-90,"Small",0,guest,W,NULL,WK_CLIENT);
	CHECK(scr.pix[top] == C_BLACK, "window beside the Dock leaves it visible");
	wm_move(w,W/2-50,H-47-81);
	CHECK(scr.pix[top] == C_BLACK, "touching the Dock edge does not overlap");
	wm_move(w,W/2-50,H-47-80);
	CHECK(scr.pix[top] == C_BLACK, "one row of overlap leaves the Dock");
	wm_move(w,W/2-50,H-47-80+14);
	CHECK(scr.pix[top] == C_BLACK, "under a third of the Dock leaves it");
	wm_move(w,W/2-50,H-47-80+16);
	CHECK(scr.pix[top+72] == C_WHITE, "a third of the Dock's height hides it");
	check_consistent("window enters Dock");
	wm_move(w,W/2-50,H-90);
	CHECK(scr.pix[top] == C_RED, "window occupies hidden Dock area");
	move_to(10,H-1,&t);	/* off the tiles: a hovered tile grows over the Dock's top edge */
	CHECK(scr.pix[top] == C_BLACK, "edge reveal while overlapping");
	move_to(20,40,&t);
	CHECK(scr.pix[top] == C_RED, "overlap hides Dock after leaving edge");
	wm_key(88,1,0,0,++t);
	CHECK(scr.pix[top] == C_BLACK, "F12 keeps Dock visible over a window");
	wm_key(88,1,0,0,++t);
	CHECK(wm_dock_mode() == DOCK_OVERLAP && scr.pix[top] == C_RED, "F12 restores overlap mode");
	wm_move(w,12,H-90);
	CHECK(scr.pix[top] == C_BLACK, "moving beside Dock restores it");
	check_consistent("window leaves Dock");
	wm_move(w,W/2-50,H-90);
	wm_key(50,1,0,DESK_MOD_META,++t);
	CHECK(w->minimized && scr.pix[top] == C_BLACK, "minimized windows do not hide the Dock");
	wm_select(w);
	CHECK(!w->minimized && scr.pix[top] == C_RED, "restoring an overlapping window hides Dock");
	wm_destroy(w);
	w = wm_create(280,160,260,90,"Zoom",DESK_WF_GROW|DESK_WF_ZOOM,guest,W,NULL,WK_CLIENT);
	press_at(w->content.x1-12,w->content.y0-10,&t);
	CHECK(w->zoomed && scr.pix[top] == C_RED, "zoom into Dock area hides Dock");
	press_at(w->content.x1-12,w->content.y0-10,&t);
	CHECK(!w->zoomed && scr.pix[top] == C_BLACK, "restoring original size brings Dock back");
	wm_destroy(w);
	Win *app = wm_create(W,H,0,0,"Guest",DESK_WF_APP|DESK_WF_RAW,guest,W,NULL,WK_CLIENT);
	struct desk_shape shape = {.count=2,.rects={{5,H-90,90,H},{W-90,H-90,W-5,H}}};
	wm_shape(app,&shape);
	CHECK(scr.pix[top] == C_BLACK, "Dock stays visible between guest windows");
	shape.rects[0].right = W/2+20;
	wm_shape(app,&shape);
	CHECK(scr.pix[top] == C_RED, "moving guest surface hides Dock");
	check_consistent("guest enters Dock");
	shape.rects[0].right = 90;
	wm_shape(app,&shape);
	CHECK(scr.pix[top] == C_BLACK, "moving guest surface restores Dock");
	check_consistent("guest leaves Dock");
	dock_prefs_open();
	press_at(x+24,y+88,&t);
	wm_key(1,1,0,0,++t);
	CHECK(wm_dock_mode() == DOCK_OVERLAP, "cancel Dock preference");
	dock_prefs_open();
	press_at(x+24,y+88,&t);
	press_at(x+288,y+189,&t);
	shape.rects[0].right = W/2+20;
	wm_shape(app,&shape);
	CHECK(wm_dock_mode() == DOCK_ALWAYS && scr.pix[top] == C_BLACK, "disable Dock hiding");
	wm_destroy(app);
	/* Turning the Dock off: no Dock, F12 cannot bring it back, and a
	 * launching Mac shows the progress dialog instead of a bounce. */
	dock_prefs_open();
	press_at(x+24,y+112,&t);
	press_at(x+288,y+189,&t);
	CHECK(wm_dock_mode() == DOCK_OFF && scr.pix[top] != C_BLACK, "turn the Dock off");
	wm_key(88,1,0,0,++t);
	CHECK(wm_dock_mode() == DOCK_OFF && scr.pix[top] != C_BLACK, "F12 leaves the Dock off");
	Win *launch = wm_create(64,48,0,0,"Launching",DESK_WF_APP|DESK_WF_RAW,guest,W,NULL,WK_CLIENT);
	Rect lr = lp_rect(W, H);
	int lx = lr.x0, ly = lr.y0;
	CHECK(scr.pix[ly*W+lx] == C_BLACK && scr.pix[(ly+LP_BAR_Y)*W+lx+150] == C_BLACK,
	      "launch progress dialog without a Dock");
	shot(dir,"08e-dock-off-launch");
	wm_destroy(launch);
	/* (it waits a moment for a clone, then goes: the next expiry) */
	t += LP_GONE_MS + 1000;
	wm_tick(t);
	CHECK(scr.pix[(ly+LP_BAR_Y)*W+lx+150] != C_BLACK, "dialog goes when the launch ends");
	check_consistent("failed launch clears the dialog and menu bar");
	dock_prefs_init(501);
	CHECK(wm_dock_mode() == DOCK_OFF, "reload Dock off");
	unlinkat(preferences,"501-dock",0);
	close(preferences);
	preferences = -1;
	rmdir(path);
	wm_set_dock_mode(DOCK_WINDOWS);
	wm_effects = effects;
	*clock = t;
}

/* Start on an empty second desktop. Drive the public input paths, including
 * the same close/return action while another desktop has keyboard focus. */
static void test_mac_spaces(const char *dir, uint8_t *guest, Win *desk, uint32_t *timer)
{
	uint32_t t = *timer;
	int mods = DESK_MOD_CTRL | DESK_MOD_META;
	int raw = DESK_WF_RAW | DESK_WF_POLL;
	int dedicated = raw | DESK_WF_SPACE;
	CHECK(!wm_create(640,480,-1,-1,"App",dedicated|DESK_WF_APP,guest,800,NULL,WK_CLIENT) &&
	      !wm_create(640,480,-1,-1,"Boot",dedicated|DESK_WF_NOCLOSE,guest,800,NULL,WK_CLIENT),
	      "automatic launch cannot capture the app or boot console modes");
	nev = 0;
	Win *system = wm_create(800,600,-1,-1,"System",dedicated,guest,800,NULL,WK_CLIENT);
	CHECK(system && system->exclusive && system->home_space == 1 && system->space == 4 &&
	      wm_front() == desk && !nev, "reserve the Mac Space before the window reply");
	wm_launch_space(system);
	CHECK(wm_front() == system && wm_fullscreen(system) && !system->content.x0 && !system->content.y0 &&
	      count_ev(system,DESK_EV_ACTIVATE,-1,-1) == 1 && count_ev(system,DESK_EV_MOUSE_MOVE,-1,-1) == 1,
	      "a full-system Mac starts at desktop size after its buffer arrives");
	wm_key(67,1,0,0,++t);
	CHECK(!wm_fullscreen(system) && !wm_active_mac(), "Overview releases the new full-system Mac");
	wm_key(1,1,0,0,++t);
	CHECK(wm_fullscreen(system), "Escape returns to the new full-system Mac");
	wm_key(33,1,0,mods,++t);
	CHECK(!system->exclusive && system->space == 1 && !system->content.x0 &&
	      system->content.y0 == MENUBAR_H+TITLE_H && system->stride == 800 && system->bh == 600,
	      "return to Finder preserves screen memory and exposes the guest title bar");
	check_consistent("windowed desktop-sized Mac");
	int bottom = 599*800+49;
	guest[bottom] = C_BLUE;
	press_at(787,29,&t);
	CHECK(system->pan_y == 40 && scr.pix[bottom] == C_BLUE, "title arrow reveals the last guest row");
	check_consistent("panned desktop-sized Mac");
	system->dirty_pages = page_map;
	system->buf_size = ((800*600+4095)/4096)*4096;
	report_page = bottom >> DESK_DIRTY_SHIFT;
	system->next_poll = 0;
	wm_tick(++t);
	guest[bottom] = C_RED;
	system->next_poll = 0;
	wm_tick(++t);
	CHECK(scr.pix[bottom] == C_RED, "last dirty page still updates the bottom edge");
	move_to(49,530,&t);
	CHECK(last_move_event.y == 530, "pointer stays over the panned guest pixel");
	wm_key(104,1,0,DESK_MOD_CTRL,++t);
	CHECK(!system->pan_y && last_move_event.y == 490 && !count_ev(system,DESK_EV_KEY,104,-1),
	      "Control-Page Up restores the Mac menu and adjusts the stationary pointer");
	wm_scroll(1,++t);
	CHECK(system->pan_y == 40 && last_move_event.y == 530, "wheel reveals the lower edge");
	wm_key(33,1,0,mods,++t);
	CHECK(wm_fullscreen(system) && !system->pan_y, "expansion resets the window offset");
	check_consistent("expanded after panning");
	wm_destroy(system);
	system = wm_create(640,480,-1,-1,"System",dedicated,guest,800,NULL,WK_CLIENT);
	wm_launch_space(system);
	wm_key(33,1,0,mods,++t);
	CHECK(system->content.x0 == 80 && system->content.y0 == 80,
	      "a smaller full-system Mac returns to a centered frame");
	wm_destroy(system);
	Win *mac = wm_create(320,210,140,130,"Bluebox",raw,guest,800,NULL,WK_CLIENT);
	Rect saved = mac->content;
	int x = saved.x0+28, y = saved.y0-11;
	nev = 0;
	move_to(x,y,&t);
	wm_button(0,1,++t);
	move_to(x+52,y,&t);
	wm_button(0,0,++t);
	CHECK(!mac->exclusive, "dragging out cancels the expand button");
	wm_effects = 1;
	press_at(x,y,&t);
	wm_tick(++t);
	wm_tick(t += 53);
	CHECK(!mac->exclusive && !count_ev(mac,DESK_EV_MOUSE_DOWN,-1,-1), "outline expands without guest input");
	shot(dir,"15-expand-outline");
	wm_tick(t += 250);
	wm_effects = 0;
	CHECK(wm_fullscreen(mac) && mac->exclusive && mac->space == 4 && mac->home_space == 1,
	      "expand creates a fifth Space for the console");
	t += 2000;
	mac->next_poll = t + 300;
	CHECK(wm_timeout(t) == 300, "a hidden clock doesn't wake a quiet Space");
	wm_key(30, 1, 'a', 0, ++t);
	wm_key(30, 0, 'a', 0, ++t);
	CHECK(wm_timeout(t) <= 17, "keyboard input still advances the Space display check");
	wm_button(0,1,++t);
	wm_key(67,1,0,0,++t);
	CHECK(!wm_active_mac() && !mac->button_down && !wm_fullscreen(mac) && mac->exclusive,
	      "F9 releases a held drag but keeps its Space");
	wm_button(0,0,++t);
	CHECK(count_ev(mac,DESK_EV_MOUSE_UP,-1,-1) == 1, "balanced release on F9");
	shot(dir,"16-mac-space");
	wm_key(1,1,0,0,++t);
	CHECK(wm_fullscreen(mac), "Escape returns to the same Space");
	wm_key(3,1,0,DESK_MOD_CTRL,++t);
	nev = 0;
	wm_key(3,2,0,DESK_MOD_CTRL,++t);
	CHECK(wm_front() == desk && mac->exclusive && !count_ev(desk,DESK_EV_KEY,3,2) &&
	      !memcmp(&saved,&mac->content,sizeof saved), "hidden Mac stays dedicated and shortcuts do not leak");
	submitted = 0;
	wm_set_palette(mac,C_RED,1,desk_palette[C_BLUE]);
	wm_damage(mac,rect_make(0,0,90,90));
	CHECK(!submitted, "hidden Mac palette and damage produce no desktop work");
	wm_key(6,1,0,DESK_MOD_CTRL,++t);
	CHECK(wm_fullscreen(mac) && scr.pix[(mac->content.y0+20)*800+mac->content.x0+20] == C_BLUE,
	      "Space 5 restores the current palette");
	wm_key(44,1,0,DESK_MOD_CTRL|DESK_MOD_ALT,++t);
	CHECK(!wm_fullscreen(mac) && !wm_active_mac(), "magnifier takes over exclusive Space");
	wm_key(1,1,0,0,++t);
	CHECK(wm_fullscreen(mac), "magnifier restores dedicated Mac");
	wm_key(67,1,0,0,++t);
	/* First miniature on page 2 at 800x600. */
	press_at(215,15,&t);
	wm_key(1,1,0,0,++t);
	CHECK(!mac->exclusive && mac->space == 1 && wm_front() == mac &&
	      !memcmp(&saved,&mac->content,sizeof saved), "x returns Mac to original desktop without quitting");
	wm_space_outline = 1;
	wm_key(33,1,0,mods,++t);
	wm_tick(++t);
	CHECK(!wm_fullscreen(mac), "low-overhead profile shows the outline before switching");
	wm_tick(t += 65);
	CHECK(wm_fullscreen(mac), "low-overhead expansion skips late frames");
	wm_space_outline = 0;
	wm_key(3,1,0,DESK_MOD_CTRL,++t);
	Win *app = wm_create(800,600,0,0,"Paint",raw|DESK_WF_APP,guest,800,NULL,WK_CLIENT);
	struct desk_shape shape = {.count=1,.rects={{30,40,120,165}}};
	wm_shape(app,&shape);
	int switcher = scr.w - 31;	/* icon-only Application menu */
	shot(dir,"16b-app-menubar");
	nev = 0;
	press_at(switcher-112,9,&t);
	CHECK(scr.pix[9*800+switcher-112] == C_RED && count_ev(app,DESK_EV_MOUSE_DOWN,-1,-1) == 1,
	      "the old profile menu region belongs to the guest");
	move_to(switcher+11,9,&t);
	wm_button(0,1,++t);
	CHECK(scr.pix[2*800+switcher+1] == (gfx_platinum && gfx_screen_bits > 1 ? C_HILITE : C_BLACK), "the native switcher still opens");
	wm_button(0,0,++t);
	press_at(switcher-8,9,&t);
	CHECK(count_ev(app,DESK_EV_MOUSE_DOWN,-1,-1) == 1,
	      "the switcher and adjacent expand control send no guest clicks");
	CHECK(wm_fullscreen(app) && app->space == 5 && mac->space == 4, "two dedicated Macs");
	wm_destroy(mac);
	CHECK(wm_fullscreen(app) && app->space == 4 && wm_front() == app, "background exit keeps active guest and renumbers Spaces");
	wm_key(3,1,0,DESK_MOD_CTRL,++t);
	submitted = 0;
	shape.rects[0].right++;
	wm_shape(app,&shape);
	wm_set_palette(app,C_RED,1,desk_palette[C_BLUE]);
	CHECK(!submitted, "background integrated guest only updates its state");
	nev = 0;
	wm_shape(app,&(struct desk_shape){.closing=1});
	wm_destroy(app);
	CHECK(wm_front() == desk && !count_ev(desk,DESK_EV_ACTIVATE,-1,-1),
	      "closing a hidden guest preserves focus");

	/* Add enough desktops to cross several pages, then use space 12. */
	wm_key(67,1,0,0,++t);
	for (int i = 0; i < 8; i++) press_at(782,58,&t);
	press_at(660,50,&t);
	Win *note = wm_create(160,80,40,80,"Note",0,guest,800,NULL,WK_CLIENT);
	CHECK(note->space == 11, "can select a desktop past the numbered shortcuts");
	wm_key(105,1,0,DESK_MOD_CTRL,++t);
	CHECK(wm_front() == desk, "Control-Left selects previous Space");
	wm_key(106,1,0,DESK_MOD_CTRL,++t);
	CHECK(wm_front() == note, "Control-Right returns to Space 12");
	wm_key(67,1,0,0,++t);
	wm_key(104,1,0,0,++t);
	press_at(215,15,&t);
	CHECK(note->space == 10, "removing an empty desktop renumbers later Spaces");
	wm_key(1,1,0,0,++t);
	wm_destroy(note);
	check_consistent("after creating and removing desktops");
	*timer = t;
}

enum { FRAME_TEST_MS = 21 };

/* The minimised start (docs/performance-030.md): a minimise paints the
 * screen once and its zoom is spaced by what a step costs.
 * One minimise: the pixels presented by the key itself, the steps drawn
 * during the zoom, and how long the outline stayed. */
static void minimise_once(uint32_t *clock, unsigned *key_pixels, int *steps, int *lasted)
{
	uint32_t t = *clock;
	static uint8_t content[300 * 200];
	memset(content, C_GRAY2, sizeof content);
	Win *w = wm_create(300, 200, 180, 120, "Zoom", 0, content, 300, NULL, WK_CLIENT);
	for (int i = 0; i < 12; i++) wm_tick(t += FRAME_TEST_MS);	/* its opening zoom */
	check_consistent("before the minimise");
	submitted = 0;
	wm_key(50, 1, 0, DESK_MOD_META, ++t);
	wm_key(50, 0, 0, DESK_MOD_META, ++t);
	CHECK(w->minimized, "Command-M minimises the window");
	*key_pixels = submitted;
	/* Every later presentation is a step of the zoom or its end. */
	*steps = 0;
	*lasted = 0;
	uint32_t start = t;
	for (int i = 0; i < 40; i++) {
		int wait = wm_timeout(t);
		if (wait < 0 || wait > 1000) break;	/* nothing left to animate */
		t += wait > 0 ? wait : 1;
		submitted = 0;
		wm_tick(t);
		if (submitted) {
			++*steps;
			*lasted = (int)(t - start);
		}
	}
	check_consistent("after the minimise");
	wm_destroy(w);
	for (int i = 0; i < 3; i++) wm_tick(t += 100);
	*clock = t;
}

static void test_minimise_start(uint32_t *clock)
{
	enum { FULL = 7 };	/* a fast display draws at least this many steps */
	int W = scr.w, H = scr.h;
	uint8_t *deskbuf = malloc(W * H);
	memset(deskbuf, C_GRAY3, W * H);
	Win *desk = wm_create(W, H-20, 0, 20, "Finder", DESK_WF_DESKTOP | DESK_WF_FINDER,
	                      deskbuf, W, NULL, WK_CLIENT);
	int effects = wm_effects, pacing = wm_zoom_pacing;
	wm_effects = 1;
	unsigned old_px, new_px;
	int steps, lasted;

	wm_zoom_pacing = 0;
	minimise_once(clock, &old_px, &steps, &lasted);
	CHECK(steps >= FULL, "without pacing the zoom draws every frame (%d)", steps);
	int old_steps = steps;

	wm_zoom_pacing = 1;
	minimise_once(clock, &new_px, &steps, &lasted);
	printf("minimise: %u pixels presented by the key, %u with one paint; %d and %d zoom steps\n",
	       old_px, new_px, old_steps, steps);
	CHECK(new_px >= (unsigned)(W * H) && new_px < old_px,
	      "a minimise paints the screen once (%u pixels, %u before)", new_px, old_px);
	CHECK(new_px < (unsigned)(W * H) + (unsigned)(W * H) / 20,
	      "a minimise presents little beyond the one screen (%u of %d)", new_px, W * H);
	CHECK(steps == old_steps && lasted >= 150 && lasted <= 260,
	      "a fast display still draws every frame (%d steps, %d ms)", steps, lasted);

	/* A display where every reading of the clock is 70 ms later: a step
	 * costs 70 ms, so a second one may not come before 280 ms, after the
	 * zoom's end. The zoom that finds this out draws one step and ends on
	 * time; the next one is a single picture that stays as long. */
	fake_poll_clock = 1;
	minimise_once(clock, &new_px, &steps, &lasted);
	CHECK(steps <= 3 && lasted >= 150 && lasted <= 260,
	      "a zoom that turns out slow stops drawing steps (%d steps, %d ms)", steps, lasted);
	minimise_once(clock, &new_px, &steps, &lasted);
	printf("minimise on a slow display: %d step, %d ms\n", steps, lasted);
	CHECK(steps == 1 && lasted >= 150 && lasted <= 260,
	      "a slow display shows one picture and takes it off on time (%d steps, %d ms)", steps, lasted);
	fake_poll_clock = 0;
	/* With the real clock again, the window's opening zoom is one picture
	 * that measures itself as fast: the minimise after it is a full zoom. */
	minimise_once(clock, &new_px, &steps, &lasted);
	CHECK(steps == old_steps, "a display that got fast again zooms in full (%d steps)", steps);

	/* The off switch gives the old animation whatever the cost. */
	wm_zoom_pacing = 0;
	fake_poll_clock = 1;
	minimise_once(clock, &new_px, &steps, &lasted);
	fake_poll_clock = 0;
	CHECK(steps == old_steps, "the off switch draws every frame on a slow display (%d steps)", steps);

	wm_effects = effects;
	wm_zoom_pacing = pacing;
	wm_destroy(desk);
	free(deskbuf);
}

/* A native client's own menus (DESK_MENU) after Edit, by mouse and by key. */
static int bar_ink_from(int x0)
{
	uint8_t bg = gfx_platinum && gfx_screen_bits > 1 ? C_GRAY2 : C_WHITE;
	for (int x = x0; x < 400; x++)
		for (int y = 3; y < 16; y++)
			if (scr.pix[y * scr.stride + x] != bg) return x;
	return -1;
}
static void pick_row(int title_x, int row, uint32_t *t)
{
	move_to(title_x, 9, t);
	wm_button(0, 1, ++*t);
	move_to(title_x + 20, MENUBAR_H + row * 16 + 8, t);
	wm_button(0, 0, ++*t);
	for (int i = 0; i < 20; i++) wm_tick(*t += 50);
}
/* A client's menu titled "File" goes into the desktop's File menu, its
 * About item into the Apple menu; an Expedition window's File menu has
 * the desktop's own New Window first (docs/sdk.md, "Menus"). */
static void test_app_file_menu(const char *dir, Win *w, uint32_t *t)
{
	enum { FILE_X = 43, APPLE_X = 13 };
	struct desk_menu f = {.h = {DESK_MENU, sizeof f, w->id}, .index = 1, .n = 5, .title = "File"};
	f.items[0] = (struct desk_menu_item){"Save", 10, 'S', DESK_MI_ENABLED};
	f.items[1] = (struct desk_menu_item){"Save As...", 11, 0, DESK_MI_ENABLED};
	f.items[2] = (struct desk_menu_item){"-", 0, 0, 0};
	f.items[3] = (struct desk_menu_item){"About Clock...", 12, 0, DESK_MI_ENABLED | DESK_MI_ABOUT};
	f.items[4] = (struct desk_menu_item){"Dimmed", 13, 'D', 0};
	wm_set_menu(w, &f);
	CHECK(bar_ink_from(125) < 0, "a menu titled File takes no title of its own");
	check_consistent("after a File menu");
	/* Rows: Save, Save As..., -, Dimmed, -, Close Window, -, Quit. */
	nev = 0;
	move_to(FILE_X, 9, t);
	wm_button(0, 1, ++*t);
	move_to(FILE_X + 20, MENUBAR_H + 8, t);
	shot(dir, "02d-app-file-menu");
	wm_button(0, 0, ++*t);
	for (int i = 0; i < 20; i++) wm_tick(*t += 50);
	CHECK(count_ev(w, DESK_EV_MENU, DESK_MENU_APP + 10, -1) == 1, "the File menu's first row is the client's Save");
	pick_row(FILE_X, 1, t);
	CHECK(count_ev(w, DESK_EV_MENU, DESK_MENU_APP + 11, -1) == 1, "then its Save As...");
	pick_row(FILE_X, 3, t);
	CHECK(!count_ev(w, DESK_EV_MENU, DESK_MENU_APP + 13, -1) && !count_ev(w, DESK_EV_MENU, DESK_MENU_APP + 12, -1),
	      "a dimmed File item sends nothing, and About is not in File");
	int c0 = closes;
	pick_row(FILE_X, 5, t);
	CHECK(closes == c0 + 1, "Close Window follows the client's items and a separator");
	pick_row(FILE_X, 7, t);
	CHECK(closes == c0 + 2, "and Quit ends the menu");
	wm_key(31, 1, 's', DESK_MOD_META, ++*t);
	wm_key(31, 0, 0, DESK_MOD_META, ++*t);
	CHECK(count_ev(w, DESK_EV_MENU, DESK_MENU_APP + 10, -1) == 2 && !count_ev(w, DESK_EV_KEY, 31, -1),
	      "Command-S picks the File menu's Save once, and is not also a key");
	/* The Apple menu: About Clock..., then About This Computer... */
	int n0 = ncommands;
	pick_row(APPLE_X, 0, t);
	CHECK(count_ev(w, DESK_EV_MENU, DESK_MENU_APP + 12, -1) == 1 && ncommands == n0,
	      "an About item heads the Apple menu and goes to the client");
	pick_row(APPLE_X, 1, t);
	CHECK(ncommands == n0 + 1 && commands[n0] == CMD_ABOUT, "About This Computer comes after it");
	/* Command-N is the window's own unless it is Expedition's. */
	n0 = ncommands;
	wm_key(49, 1, 'n', DESK_MOD_META, ++*t);
	wm_key(49, 0, 0, DESK_MOD_META, ++*t);
	CHECK(ncommands == n0 && count_ev(w, DESK_EV_KEY, 49, 1) == 1, "Command-N reaches a window that is not Expedition's");

	/* An Expedition window: New Window first, started by the desktop. */
	uint8_t *buf = calloc(200, 120);
	Win *web = wm_create(200, 120, 60, 80, "A Page", DESK_WF_ZOOM | DESK_WF_GROW | DESK_WF_BROWSER, buf, 200, NULL, WK_CLIENT);
	wm_select(web);
	struct desk_menu g = f;
	g.h.win = web->id;
	g.items[4] = (struct desk_menu_item){"Mine", 14, 'N', DESK_MI_ENABLED};
	wm_set_menu(web, &g);
	nev = 0;
	n0 = ncommands;
	pick_row(FILE_X, 0, t);
	CHECK(ncommands == n0 + 1 && commands[n0] == CMD_BROWSER && !count_ev(web, DESK_EV_MENU, -1, -1),
	      "an Expedition window's File > New Window starts another Expedition");
	pick_row(FILE_X, 1, t);
	CHECK(count_ev(web, DESK_EV_MENU, DESK_MENU_APP + 10, -1) == 1, "and its own items follow");
	wm_key(49, 1, 'n', DESK_MOD_META, ++*t);
	wm_key(49, 0, 0, DESK_MOD_META, ++*t);
	CHECK(ncommands == n0 + 2 && commands[n0 + 1] == CMD_BROWSER && !count_ev(web, DESK_EV_KEY, 49, -1) &&
	      !count_ev(web, DESK_EV_MENU, DESK_MENU_APP + 14, -1),
	      "Command-N there is New Window, not the client's own item nor a key");
	pick_row(FILE_X, 4, t);
	CHECK(count_ev(web, DESK_EV_MENU, DESK_MENU_APP + 14, -1) == 1, "the item that wanted Command-N still works from the menu");
	check_consistent("Expedition's File menu");
	/* Another native window in front: no New Window, no About. */
	wm_destroy(web);
	free(buf);
	wm_select(w);
	nev = 0;
	n0 = ncommands;
	pick_row(FILE_X, 0, t);
	CHECK(ncommands == n0 && count_ev(w, DESK_EV_MENU, DESK_MENU_APP + 10, -1) == 1,
	      "with Expedition gone, the File menu is the front window's again");
	/* The Finder in front: its own menus, none of the client's. */
	uint8_t *fbuf = calloc(200, 120);
	Win *fw = wm_create(200, 120, 80, 90, "Folder", DESK_WF_ZOOM | DESK_WF_FINDER, fbuf, 200, NULL, WK_CLIENT);
	wm_select(fw);
	nev = 0;
	n0 = ncommands;
	pick_row(APPLE_X, 0, t);
	pick_row(FILE_X, 0, t);
	wm_key(31, 1, 's', DESK_MOD_META, ++*t);
	wm_key(31, 0, 0, DESK_MOD_META, ++*t);
	CHECK(!count_ev(w, DESK_EV_MENU, -1, -1) && ncommands == n0 + 1 && commands[n0] == CMD_ABOUT &&
	      count_ev(fw, DESK_EV_MENU, F_NEW_WINDOW, -1) == 1,
	      "with the Finder in front, the Apple and File menus and keys are its own");
	wm_destroy(fw);
	free(fbuf);
	wm_select(w);
	f.n = 0;
	wm_set_menu(w, &f);
	nev = 0;
	n0 = ncommands;
	pick_row(FILE_X, 0, t);
	CHECK(closes == c0 + 3, "without it, File is Close Window and Quit again");
	check_consistent("after removing the File menu");
}

static void test_app_menus(const char *dir, Win *w, uint32_t *t)
{
	CHECK(bar_ink_from(125) < 0, "no application menu before the client sends one");
	struct desk_menu m = {.h = {DESK_MENU, sizeof m, w->id}, .index = 0, .n = 6, .title = "Clock"};
	m.items[0] = (struct desk_menu_item){"Show Seconds", 1, 'S', DESK_MI_ENABLED | DESK_MI_CHECKED};
	m.items[1] = (struct desk_menu_item){"-", 0, 0, 0};
	m.items[2] = (struct desk_menu_item){"Reset", 2, 'R', 0};
	m.items[3] = (struct desk_menu_item){"Today", 3, 't', DESK_MI_ENABLED};
	m.items[4] = (struct desk_menu_item){"Leave", 4, 'Q', DESK_MI_ENABLED};
	m.items[5] = (struct desk_menu_item){"Too big", DESK_MENU_APP, 'B', DESK_MI_ENABLED};
	wm_set_menu(w, &m);
	int x = bar_ink_from(125);
	CHECK(x > 0, "the client's menu title follows Edit");
	check_consistent("after DESK_MENU");
	nev = 0;
	move_to(x + 4, 9, t);
	wm_button(0, 1, ++*t);
	move_to(x + 24, MENUBAR_H + 8, t);
	shot(dir, "02c-app-menu");
	wm_button(0, 0, ++*t);
	for (int i = 0; i < 20; i++) wm_tick(*t += 50);
	CHECK(count_ev(w, DESK_EV_MENU, DESK_MENU_APP + 1, 0) == 1, "a menu pick sends the item's command");
	pick_row(x + 4, 2, t);
	CHECK(!count_ev(w, DESK_EV_MENU, DESK_MENU_APP + 2, -1), "a dimmed item sends nothing");
	pick_row(x + 4, 5, t);
	CHECK(!count_ev(w, DESK_EV_MENU, DESK_MENU_APP + DESK_MENU_APP, -1) && !count_ev(w, DESK_EV_MENU, DESK_MENU_APP, -1),
	      "a command out of range is dimmed");
	wm_key(31, 1, 's', DESK_MOD_META, ++*t);
	wm_key(31, 0, 0, DESK_MOD_META, ++*t);
	CHECK(count_ev(w, DESK_EV_MENU, DESK_MENU_APP + 1, -1) == 2, "Command-S picks Show Seconds");
	wm_key(19, 1, 'r', DESK_MOD_META, ++*t);
	wm_key(19, 0, 0, DESK_MOD_META, ++*t);
	CHECK(!count_ev(w, DESK_EV_MENU, DESK_MENU_APP + 2, -1) && !count_ev(w, DESK_EV_KEY, 19, -1),
	      "the key of a dimmed item is consumed");
	wm_key(20, 1, 't', DESK_MOD_META, ++*t);
	CHECK(count_ev(w, DESK_EV_MENU, DESK_MENU_APP + 3, -1) == 1, "a lower-case key works as upper case");
	int c0 = closes;
	wm_key(16, 1, 'q', DESK_MOD_META, ++*t);
	wm_key(16, 0, 0, DESK_MOD_META, ++*t);
	CHECK(closes == c0 + 1 && !count_ev(w, DESK_EV_MENU, DESK_MENU_APP + 4, -1),
	      "Command-Q stays Quit");
	/* Changed while open: the open menu stays as it was until it closes. */
	move_to(x + 4, 9, t);
	wm_button(0, 1, ++*t);
	m.items[2].flags = DESK_MI_ENABLED;
	wm_set_menu(w, &m);
	move_to(x + 24, MENUBAR_H + 2 * 16 + 8, t);
	wm_button(0, 0, ++*t);
	for (int i = 0; i < 20; i++) wm_tick(*t += 50);
	CHECK(!count_ev(w, DESK_EV_MENU, DESK_MENU_APP + 2, -1), "an item enabled while its menu was open waits for the next opening");
	pick_row(x + 4, 2, t);
	CHECK(count_ev(w, DESK_EV_MENU, DESK_MENU_APP + 2, -1) == 1, "and then it works");
	m.n = 0;
	wm_set_menu(w, &m);
	CHECK(bar_ink_from(125) < 0, "n = 0 removes the menu");
	check_consistent("after removing the menu");
	test_app_file_menu(dir, w, t);
	nev = 0;
}

/* A part of a private panel: only its pixels are written and presented */
static int panel_ink;
static void ink_panel(Surface *s) { gfx_fill(s, rect_make(0, 0, s->w, s->h), panel_ink); }
static void test_private_update(void)
{
	Rect at = rect_make(100, 100, 200, 100), part = rect_make(20, 30, 50, 10);
	panel_ink = C_WHITE;
	wm_private_panel(ink_panel, at);
	panel_ink = C_BLACK;
	submitted = 0;
	wm_private_update(ink_panel, at, &part, 1);
	int wrong = 0;
	for (int y = 0; y < 100; y++)
		for (int x = 0; x < 200; x++)
			wrong += scr.pix[(100 + y) * scr.stride + 100 + x] !=
			         (x >= 20 && x < 70 && y >= 30 && y < 40 ? C_BLACK : C_WHITE);
	CHECK(!wrong, "a panel's part repaints only itself");
	CHECK(submitted == 500, "a panel's part presents only itself");
	wm_private_panel(NULL, (Rect){0});
}

/* Shut Down and Restart (power_screen.h): black and white on a 512x342
 * 1-bit screen; the pole's step changes nothing outside the bar; as a
 * full-screen private panel it covers everything, with no pattern. */
static int power_restart, power_step;
static void power_test_panel(Surface *s) { power_draw(s, power_restart, power_step); }
/* About This Computer's memory rows (about_mem.c): the Bluebox and app
 * Macs with their resident memory, RAM size and swapped-out part. The
 * window is drawn as server.c's about_draw does, header and all. */
static void about_shot(const char *dir, const char *name, const uint8_t *pix, int w, int h)
{
	char path[512];
	snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
	FILE *f = fopen(path, "wb");
	if (!f)
		return;
	fprintf(f, "P6\n%d %d\n255\n", w, h);
	for (int i = 0; i < w * h; i++)
		fwrite(desk_palette[pix[i]], 3, 1, f);
	fclose(f);
	printf("wrote %s\n", path);
}

static int about_count(const uint8_t *pix, int w, int y0, int y1, int x0, int x1, int c)
{
	int n = 0;
	for (int y = y0; y < y1; y++)
		for (int x = x0; x < x1; x++)
			n += pix[y * w + x] == c;
	return n;
}

static int about_window(uint8_t *pix, const AboutRow *rows, int n)
{
	enum { AW = 380, AH = 240 };
	Surface s;
	surface_init(&s, pix, AW, AH, AW);
	gfx_fill(&s, rect_make(0, 0, AW, AH), C_WHITE);
	about_emblem(&s, 12, 10);
	gfx_text(&s, 90, 21, "Copland OS", C_BLACK, 1);
	gfx_text(&s, AW - 12 - gfx_text_width(COPLAND_CREDIT, 0), 21, COPLAND_CREDIT, C_BLACK, 0);
	gfx_text(&s, 90, 37, "Linux 6.12.0, 68030", C_BLACK, 0);
	gfx_text(&s, 90, 56, "Built-in Memory: 15864 K", C_BLACK, 0);
	gfx_text(&s, 90, 72, "Available: 7412 K", C_BLACK, 0);
	gfx_hline(&s, 8, AW - 8, 84, C_GRAY3);
	return about_rows_draw(&s, rows, n, 15864, 100, AW, AH - 8);
}

/* A fake /proc for about_bluebox_mac: pid, ppid, command line */
static struct { pid_t pid, ppid; const char *cmd; size_t len; int reads; } fake_proc[8];
static int fake_n, fake_reads;
#define FAKE(p, pp, c) (fake_proc[fake_n++] = (typeof(fake_proc[0])){ p, pp, c, sizeof c - 1, 0 })
static int fake_read(pid_t pid, const char *what, char *buf, size_t len)
{
	fake_reads++;
	for (int i = 0; i < fake_n; i++) {
		if (fake_proc[i].pid != pid)
			continue;
		if (!strcmp(what, "stat"))
			return snprintf(buf, len, "%d (x) S %d 1 1 0", (int)pid, (int)fake_proc[i].ppid);
		size_t n = fake_proc[i].len < len - 1 ? fake_proc[i].len : len - 1;
		memcpy(buf, fake_proc[i].cmd, n);
		buf[n] = 0;
		return (int)n;
	}
	return -1;
}

static void about_test_bluebox(void)
{
	static const char mac[] = "/usr/bin/macbox\0--config\0/etc/macbox/prefs\0--ramsize\0004\0";
	static const char ns[] = "macbox-ns\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0";
	static const char init[] = "macbox-init\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0";
	static const char pty[] = "macbox-pty\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0";
	static const char other[] = "/bin/sh\0-c\0true\0";
	pid_t m = 0;
	/* with namespaces, as on the IIcx: the outer is renamed; a shell and
	 * the Mac's pty helper got pids in between */
	fake_n = 0;
	FAKE(300, 290, ns);
	FAKE(301, 1, other);
	FAKE(303, 300, init);
	FAKE(305, 1, mac);	/* a macbox, not under this init (an app Mac) */
	FAKE(306, 303, mac);
	FAKE(307, 306, pty);
	CHECK(about_bluebox_mac(300, fake_read, &m) == 1 && m == 306,
	      "the Bluebox's Mac is found under macbox-ns and macbox-init (%d)", (int)m);
	fake_reads = 0;
	CHECK(about_bluebox_mac(300, fake_read, &m) == 1 && m == 306 && fake_reads <= 6,
	      "a found Mac is kept (%d reads)", fake_reads);
	/* the Mac not forked yet: the Bluebox runs, its Mac is unknown */
	fake_n = 0;
	FAKE(300, 290, ns);
	FAKE(303, 300, init);
	FAKE(304, 303, pty);
	m = 0;
	CHECK(about_bluebox_mac(300, fake_read, &m) == 1 && m == 0,
	      "no Mac yet: running, but no process (not the pty helper's)");
	/* without namespaces the outer is the Mac, its pty helper is not */
	fake_n = 0;
	FAKE(400, 290, mac);
	FAKE(401, 400, pty);
	CHECK(about_bluebox_mac(400, fake_read, &m) == 1 && m == 400, "without namespaces the outer is the Mac");
	/* a stale pid file: the pid is another program now */
	fake_n = 0;
	FAKE(300, 1, other);
	CHECK(about_bluebox_mac(300, fake_read, &m) == 0 && m == 0, "a stale macbox.pid is no Bluebox");
	CHECK(about_bluebox_mac(999, fake_read, &m) == 0, "a gone macbox.pid is no Bluebox");
}

static void test_about_memory(const char *dir)
{
	/* /proc/PID/status, as Linux 6 writes it */
	const char *st = "Name:\tmacbox\nVmPeak:\t   9000 kB\nVmRSS:\t    3120 kB\n"
			 "RssAnon:\t    2900 kB\nVmSwap:\t     612 kB\n";
	CHECK(about_status_kb(st, "VmRSS") == 3120, "VmRSS read from status");
	CHECK(about_status_kb(st, "VmSwap") == 612, "VmSwap read from status");
	CHECK(about_status_kb(st, "VmRSSx") == -1 && about_status_kb("", "VmRSS") == -1,
	      "a missing status key is unknown, not a prefix match");
	/* macbox's command line, NUL-separated (macbox-start, macbox-app) */
	static const char c1[] = "/usr/bin/macbox\0--config\0/etc/macbox/prefs\0--user\0mac\0--ramsize\0004\0";
	static const char c2[] = "macbox\0--ramsize=8\0";
	static const char c3[] = "/usr/bin/macbox\0--ramsize\0004194304\0";
	static const char c4[] = "/usr/bin/macbox\0--ramsize\0";
	static const char c5[] = "/usr/bin/macbox\0--ramsize\0004";	/* cut: no final NUL */
	static const char c6[] = "/usr/bin/macbox\0--ramsize\0004\0--ramsize\0002\0";
	CHECK(about_ramsize_mb(c1, sizeof c1 - 1) == 4, "--ramsize 4 is a 4 MB Mac");
	CHECK(about_ramsize_mb(c2, sizeof c2 - 1) == 8, "--ramsize=8 is an 8 MB Mac");
	CHECK(about_ramsize_mb(c3, sizeof c3 - 1) == 4, "--ramsize in bytes, as macbox reads it");
	CHECK(about_ramsize_mb(c4, sizeof c4 - 1) == 0, "--ramsize without a value is unknown");
	CHECK(about_ramsize_mb(c5, sizeof c5 - 1) == 0, "a cut-off last argument is not read");
	CHECK(about_ramsize_mb(c6, sizeof c6 - 1) == 2, "the last --ramsize wins, as in macbox");
	/* macbox-start passes no --ramsize when the prefs' size fits: the
	 * --config file's "ramsize" (bytes or MB), else macbox's 8 MB */
	static const char c7[] = "/usr/bin/macbox\0--config\0/etc/macbox/prefs\0--user\0mac\0";
	const char *conf = about_cmdline_value(c7, sizeof c7 - 1, "--config");
	CHECK(conf && !strcmp(conf, "/etc/macbox/prefs") && about_ramsize_mb(c7, sizeof c7 - 1) == 0,
	      "--config found, no --ramsize");
	CHECK(about_prefs_ramsize_mb("rom /etc/macbox/ROM\n# ramsize 2\nramsize 32\nramsize 4\n") == 32,
	      "the first ramsize line of the prefs, comments skipped");
	CHECK(about_prefs_ramsize_mb("ramsize\t16777216\n") == 16, "ramsize in bytes in the prefs");
	CHECK(about_prefs_ramsize_mb("rom ROM\nramsizex 4\n") == 8, "no ramsize: macbox's default 8 MB");
	CHECK(about_config_ok("/etc/macbox/prefs") && about_config_ok("/etc/macbox/instances/second"),
	      "macbox's own config files are read");
	CHECK(!about_config_ok("/etc/shadow") && !about_config_ok("/etc/macbox/../shadow") &&
	      !about_config_ok("/etc/macbox/./x") && !about_config_ok("/home/mac/prefs") &&
	      !about_config_ok("/etc/macboxes/prefs"), "no file outside /etc/macbox is read for a Mac");
	CHECK(about_is_macbox(c1, sizeof c1 - 1) && about_is_macbox(c2, sizeof c2 - 1),
	      "macbox's command line is recognised");
	static const char sh[] = "/bin/sh\0/usr/sbin/macbox-supervise\0";
	static const char lm[] = "/usr/bin/macboxer\0";
	CHECK(!about_is_macbox(sh, sizeof sh - 1) && !about_is_macbox(lm, sizeof lm - 1) &&
	      !about_is_macbox("macbox", 6), "other programs are not macbox");
	static const char ns[] = "macbox-ns\0\0\0\0\0\0\0\0";
	CHECK(!about_is_macbox(ns, sizeof ns - 1) && about_cmdline_is(ns, sizeof ns - 1, "macbox-ns"),
	      "the renamed outer macbox is macbox-ns, not the Mac");
	about_test_bluebox();
	CHECK(about_stat_ppid("412 (macbox) S 411 412 300 0") == 411, "ppid from stat");
	CHECK(about_stat_ppid("412 (a) (b) R 7 1 1") == 7, "ppid after a comm with ')'");
	CHECK(about_stat_ppid("412 (macbox") == 0, "a cut stat line has no ppid");

	AboutRow rows[] = {
		{ "Desktop", 1840, 0, ABOUT_NOT_MAC, 0, 0 },
		{ "Bluebox", 3120, 612, ABOUT_BLUEBOX, 4, 0 },
		{ "SimpleText", 1460, 0, ABOUT_APP_MAC, 2, 0 },
		{ "Finder", 412, 0, ABOUT_NOT_MAC, 0, 0 },
		{ "Clock", 96, 0, ABOUT_NOT_MAC, 0, 0 },
		{ "Index", 208, 0, ABOUT_NOT_MAC, 0, 0 },
	};
	char note[96];
	about_mac_note(&rows[1], note, sizeof note);
	CHECK(!strcmp(note, "Mac OS with 4 MB RAM, 612 K swapped out"), "Bluebox note: \"%s\"", note);
	about_mac_note(&rows[2], note, sizeof note);
	CHECK(!strcmp(note, "App Mac with 2 MB RAM"), "app Mac note: \"%s\"", note);
	about_mac_note(&rows[3], note, sizeof note);
	CHECK(!*note, "no note under a program that is not a Mac");
	AboutRow boot = { "Bluebox", 1210, 0, ABOUT_BLUEBOX, 4, 1 };
	about_mac_note(&boot, note, sizeof note);
	CHECK(!strcmp(note, "Starting: Mac OS with 4 MB RAM"), "starting note: \"%s\"", note);

	enum { AW = 380, AH = 240 };
	static uint8_t pix[AW * AH];
	int y = about_window(pix, rows, 6);
	about_shot(dir, "13-about-bluebox-memory", pix, AW, AH);
	CHECK(y <= AH - 8 + 16, "the rows end inside the window (%d)", y);
	/* the Bluebox's bar (second row, baseline 116): 3120 of 15864 K of a
	 * 204-pixel bar is 40 pixels a line */
	int filled = about_count(pix, AW, 116 - 8, 116, 163, AW - 13, C_BAR);
	CHECK(filled >= 8 * 38 && filled <= 8 * 42, "the Bluebox's bar is its share of memory (%d)", filled);
	/* its gray note right under it, before the next row */
	CHECK(about_count(pix, AW, 120, 131, 24, 300, C_GRAY5) > 50, "the Bluebox's note is drawn under it");
	/* the Desktop row has no note: the Bluebox row comes 16 pixels later */
	CHECK(about_count(pix, AW, 102, 106, 12, 150, C_GRAY5) == 0, "no note under the Desktop row");
	/* every program got its row: the last one (Index) is drawn */
	CHECK(y > 100 + 5 * 16 + 2 * 13, "all six rows and two notes fit (%d)", y);

	/* the Bluebox booting: its row says so and counts what it holds */
	AboutRow booting[] = { rows[0], boot, rows[3] };
	static uint8_t pix2[AW * AH];
	about_window(pix2, booting, 3);
	about_shot(dir, "13-about-bluebox-starting", pix2, AW, AH);
	filled = about_count(pix2, AW, 116 - 8, 116, 163, AW - 13, C_BAR);
	CHECK(filled > 0, "a starting Bluebox's memory is shown (%d)", filled);
	boot.kb = boot.swap_kb = -1;
	booting[1] = boot;
	about_window(pix2, booting, 3);
	CHECK(about_count(pix2, AW, 116 - 8, 116, 163, AW - 13, C_BAR) == 0,
	      "an unknown size draws an empty bar, not a full one");
	/* about_draw redraws a row only when its about_row_key changed (#243's
	 * incremental refresh): a change in any one figure a row shows, and
	 * nothing else, has to change the key, and the row drawn again has to
	 * differ only inside its own lines */
	{
		AboutRow was = rows[1];
		char k0[160], k1[160];
		about_row_key(&was, k0, sizeof k0);
		AboutRow same = was;
		about_row_key(&same, k1, sizeof k1);
		CHECK(!strcmp(k0, k1), "an unchanged row keeps its key");
		AboutRow ch[4] = { was, was, was, was };
		ch[0].swap_kb = 700;	/* only what is swapped out */
		ch[1].mac_mb = 8;	/* only the RAM size */
		ch[2].starting = 1;	/* only "Starting" */
		ch[3].kb = 3121;	/* only the resident figure */
		static const char *what[] = { "swapped-out", "RAM size", "Starting", "resident" };
		for (int i = 0; i < 4; i++) {
			about_row_key(&ch[i], k1, sizeof k1);
			CHECK(strcmp(k0, k1), "a change in only the %s figure changes the row's key", what[i]);
		}
		static uint8_t a[AW * AH], b[AW * AH];
		Surface sa, sb;
		surface_init(&sa, a, AW, AH, AW);
		surface_init(&sb, b, AW, AH, AW);
		gfx_fill(&sa, (Rect){ 0, 0, AW, AH }, C_WHITE);
		gfx_fill(&sb, (Rect){ 0, 0, AW, AH }, C_WHITE);
		int na = about_row_draw(&sa, &was, 15864, 116, AW, AH - 8);
		int nb = about_row_draw(&sb, &ch[0], 15864, 116, AW, AH - 8);
		CHECK(na == 116 + 29 && nb == na && about_row_next(&was, 116, AH - 8) == na,
		      "a Mac's row with its note is 29 pixels (%d, %d)", na, nb);
		CHECK(about_row_next(&rows[0], 100, AH - 8) == 116, "a row without a note is 16 pixels");
		int in = 0, out = 0;
		for (int y = 0; y < AH; y++)
			for (int x = 0; x < AW; x++)
				if (a[y * AW + x] != b[y * AW + x])
					*(y >= 116 - 11 && y < na - 11 ? &in : &out) += 1;
		CHECK(in > 0 && out == 0, "only the swapped-out figure changed: the row's note "
		      "differs (%d pixels), nothing outside it (%d)", in, out);
	}
	/* a row bigger than the total (shared pages) stays inside its bar */
	AboutRow huge = { "Bluebox", 40000, 0, ABOUT_BLUEBOX, 32, 0 };
	about_window(pix2, &huge, 1);
	CHECK(pix2[(100 - 4) * AW + AW - 12 - 1] == C_BLACK, "a full bar keeps its right frame");
}

static void test_power_screen(const char *dir)
{
	int bits = gfx_screen_bits;
	gfx_screen_bits = 1;
	enum { PW = 512, PH = 342 };
	static uint8_t a[PW * PH], b[PW * PH], part[POWER_BAR_W * POWER_BAR_H];
	Surface s;
	surface_init(&s, a, PW, PH, PW);
	power_draw(&s, 0, 0);
	/* (the emblem's grays are the 1-bit display's dithers, as at startup) */
	Rect emblem = rect_make((PW - 64) / 2, PH / 2 - 113, 66, 67);
	int other = 0, black = 0;
	for (int i = 0; i < PW * PH; i++) {
		other += a[i] != C_WHITE && a[i] != C_BLACK && !rect_contains(emblem, i % PW, i / PW);
		black += a[i] == C_BLACK;
	}
	CHECK(!other, "the shutdown screen is black and white outside the emblem (%d other pixels)", other);
	CHECK(black > 500, "the shutdown screen shows its text and pole");
	Rect bar = power_bar(PW, PH);
	CHECK(bar.y1 < PH && bar.x0 >= 0, "the pole fits a 512x342 screen");
	CHECK(gfx_text_width(power_text(0), 1) < PW && gfx_text_width(power_text(1), 1) < PW,
	      "the shutdown text fits a 512x342 screen");
	/* the next step drawn as wm_private_update does: the bar alone, in a
	 * buffer of its size */
	memcpy(b, a, sizeof b);
	surface_init(&s, part - bar.y0 * POWER_BAR_W - bar.x0, PW, PH, POWER_BAR_W);
	s.clip = bar;
	power_draw(&s, 0, 1);
	for (int y = 0; y < POWER_BAR_H; y++)
		memcpy(b + (bar.y0 + y) * PW + bar.x0, part + y * POWER_BAR_W, POWER_BAR_W);
	surface_init(&s, a, PW, PH, PW);
	power_draw(&s, 0, 1);
	CHECK(!memcmp(a, b, sizeof a), "a pole step repaints only the bar, and the same pixels");
	power_draw(&s, 0, 2);
	CHECK(memcmp(a, b, sizeof a), "the pole moves");
	gfx_screen_bits = bits;

	power_restart = 1;
	power_step = 0;
	wm_private_panel(power_test_panel, rect_make(0, 0, scr.w, scr.h));
	static uint8_t want[800 * 600];
	surface_init(&s, want, scr.w, scr.h, scr.w);
	power_draw(&s, 1, 0);
	/* (but for the pointer, drawn over it) */
	Rect pointer = rect_make(wm_ptr_x - 20, wm_ptr_y - 20, 40, 40);
	int wrong = 0;
	for (int y = 0; y < scr.h; y++)
		for (int x = 0; x < scr.w; x++)
			wrong += scr.pix[y * scr.stride + x] != want[y * scr.w + x] && !rect_contains(pointer, x, y);
	CHECK(!wrong && scr.w <= 800 && scr.h <= 600, "the restart screen covers the whole screen (%d pixels differ)", wrong);
	shot(dir, "power_restart");
	wm_private_panel(NULL, (Rect){0});
}

/* The Bluebox at login (bluebox_login.h, wm.c): the startup picture waits
 * for the window the server bound and for its "ready", Skip (Escape) ends
 * it at once, and a supervisor that exits ends it with a note. The end is
 * reported once (wm_bluebox_ended), so that the server shows the
 * Bluebox's next window again (hide_boot_mac). */
static Win *find_note(const char *title)
{
	for (int i = 0; i < wm_nwins; i++)
		if (wm_wins[i]->kind == WK_NOTE && !strcmp(wm_wins[i]->title, title)) return wm_wins[i];
	return NULL;
}

static void test_bluebox_wait(const char *dir, uint32_t *clock)
{
	uint32_t t = *clock;
	static uint8_t buf[160 * 90];
	struct desk_launch m;
	int had = -1;
	memset(buf, C_WHITE, sizeof buf);
	CHECK(!wm_bluebox_ended(&had), "no Bluebox wait yet");
	/* ready */
	wm_startup(&scr, t, 0);
	wm_bluebox_begin(t, 120000, 0);
	CHECK(wm_bluebox_waiting(), "the login waits for the Bluebox");
	wm_tick(t += 9000);
	CHECK(scr.pix[0] == C_WHITE, "the picture outlasts its own 8 s while the Bluebox starts");
	CHECK(wm_timeout(t) >= 0 && wm_timeout(t) <= 500, "the creeping bar wakes the loop at most twice a second");
	Win *other = wm_create(160, 90, 60, 75, "Other", DESK_WF_RAW | DESK_WF_NOCLOSE | WM_BOOT_MAC,
	                       buf, 160, (struct Client *)21, WK_CLIENT);
	Win *bb = wm_create(160, 90, 60, 75, "Bluebox", DESK_WF_RAW | DESK_WF_NOCLOSE | WM_BOOT_MAC,
	                    buf, 160, (struct Client *)22, WK_CLIENT);
	wm_bluebox_window(bb);	/* (the server bound this one, not "other") */
	memset(&m, 0, sizeof m);
	m.stage = DESK_LS_READY;
	wm_bluebox_launch(other, &m);
	CHECK(wm_bluebox_waiting(), "another Mac window's \"ready\" does not end the wait");
	m.stage = DESK_LS_BOOT;
	m.done = DESK_BOOT_SYSTEM;
	wm_bluebox_launch(bb, &m);
	shot(dir, "00-bluebox-wait");
	m.stage = DESK_LS_READY;
	m.done = 0;
	wm_bluebox_launch(bb, &m);
	CHECK(!wm_bluebox_waiting(), "the Bluebox's \"ready\" ends the wait");
	CHECK(wm_bluebox_ended(&had) && had == 1 && !wm_bluebox_ended(&had), "the end is reported once, with its window");
	wm_tick(t += 3000);
	wm_tick(t += 1);
	CHECK(scr.pix[0] == C_BLACK, "the desktop comes after \"ready\"");
	CHECK(!find_note("Bluebox"), "no note after \"ready\"");
	wm_destroy(other);
	wm_destroy(bb);
	/* Skip: Escape on the picture */
	wm_startup(&scr, t, 0);
	wm_bluebox_begin(t, 120000, 0);
	wm_tick(t += 1000);
	wm_key(1, 1, 0, 0, ++t);
	CHECK(!wm_bluebox_waiting() && wm_bluebox_ended(&had) && had == 0, "Escape skips the wait");
	wm_tick(t += 1);
	CHECK(scr.pix[0] == C_BLACK && !find_note("Bluebox"), "Skip opens the desktop at once, without a note");
	/* the supervisor exits before "ready" */
	wm_startup(&scr, t, 0);
	wm_bluebox_begin(t, 120000, 0);
	wm_tick(t += 1000);
	wm_bluebox_exited(1, 0, 0);
	CHECK(!wm_bluebox_waiting() && wm_bluebox_ended(&had), "a supervisor that exits ends the wait");
	wm_tick(t += 1);
	Win *note = find_note("Bluebox");
	CHECK(scr.pix[0] == C_BLACK && note, "the desktop comes with a note that says why");
	shot(dir, "00-bluebox-failed");
	if (note) wm_destroy(note);
	/* nothing for the stall time */
	wm_startup(&scr, t, 0);
	wm_bluebox_begin(t, 120000, 0);
	wm_tick(t += 119000);
	CHECK(wm_bluebox_waiting(), "still waiting before the stall time");
	wm_tick(t += 1000);
	CHECK(!wm_bluebox_waiting(), "the stall time ends the wait");
	wm_tick(t += 1);
	note = find_note("Bluebox");
	CHECK(scr.pix[0] == C_BLACK && note && wm_bluebox_ended(&had), "a stalled Bluebox: the desktop and a note");
	if (note) wm_destroy(note);
	*clock = t;
}

int main(int argc, char **argv)
{
	const char *dir = argc > 1 ? argv[1] : ".";
	int W = 800, H = 600;
	uint8_t *pix = calloc(W, H);
	surface_init(&scr, pix, W, H, W);
	palette_init();
	test_buttons();
	wm_dock_slide = 0;	/* older checks expect instant hiding; see test_dock_slide */
	CHECK(wm_dock_mode() == DOCK_OVERLAP, "the Dock hides by default when a window overlaps it");
	wm_set_dock_mode(DOCK_WINDOWS);	/* older checks expect hiding for any window */
	uint32_t t = 1000;
	wm_effects = 0;
	wm_startup(&scr, t, 0);
	shot(dir, "00-startup");
	CHECK(pix[0] == C_WHITE && pix[W * H / 2 + W / 2] != C_WHITE, "centered startup artwork");
	{	/* the greeting after the first-password step, also where it goes on top */
		uint8_t *keep = malloc(W * H), *one = malloc(W * H);
		memcpy(keep, pix, W * H);
		for (int small = 0; small < 2; small++) {
			if (small) surface_init(&scr, pix, 512, 342, W);
			startup_draw(&scr);
			Rect all = startup_welcome(&scr, "clarus", 0);
			CHECK(all.x0 >= 0 && all.y0 >= 0 && all.x1 <= scr.w && all.y1 <= scr.h, "greeting on the screen");
			memcpy(one, pix, W * H);
			Rect in = startup_welcome(&scr, "clarus", 5);
			CHECK(memcmp(one, pix, W * H) && in.y1 - in.y0 == 8, "greeting's bar moves");
			shot(dir, small ? "00-welcome-512x342" : "00-welcome");
		}
		surface_init(&scr, pix, W, H, W);
		memcpy(pix, keep, W * H);
		free(keep);
		free(one);
	}
	wm_tick(t += 2000);
	CHECK(wm_timeout(t) == 6000, "startup fallback deadline without Finder");
	wm_tick(t += 6000);
	CHECK(pix[0] == C_BLACK, "startup timeout restores the menu bar");
	shot(dir, "01-empty");
	{	/* the menu-bar clock wakes the desktop once a minute, not every second */
		struct timespec a = {120, 0}, b = {179, 999000000}, c = {150, 500000000}, now;
		CHECK(wm_clock_wait_ms(&a) == 60020 && wm_clock_wait_ms(&b) == 21 && wm_clock_wait_ms(&c) == 29520,
		      "the clock's next look is just past the next minute");
		clock_gettime(CLOCK_REALTIME, &now);
		int wait = wm_timeout(t), want = (int)wm_clock_wait_ms(&now);
		CHECK(wait > 0 && wait <= 60020 && wait >= want - 100 && wait <= want + 100,
		      "a quiet desktop sleeps until the clock's minute (%d ms, want %d)", wait, want);
		/* a new zone or a set clock: the label is read again at once */
		wm_clock_set();
		CHECK(wm_timeout(t) == 0, "a set clock or zone wakes the desktop now");
		wm_tick(t);
		wait = wm_timeout(t);
		CHECK(wait > 0 && wait <= 60020, "then it sleeps to the minute again (%d ms)", wait);
	}
	/* The pointer as a watch: its hand moves with the clock, and the
	 * arrow and what was under it come back */
	{
		uint8_t *before = malloc(W * H), *one = malloc(W * H);
		memcpy(before, pix, W * H);
		wm_wait_cursor(1);
		CHECK(memcmp(before, pix, W * H), "wait pointer is drawn");
		CHECK(wm_timeout(plat_now_ms()) <= 125, "wait pointer wakes the loop");
		shot(dir, "01-watch");
		memcpy(one, pix, W * H);
		wm_tick(plat_now_ms() + 200);
		CHECK(memcmp(one, pix, W * H), "wait pointer turns");
		wm_wait_cursor(0);
		CHECK(!memcmp(before, pix, W * H), "arrow restored after the wait pointer");
		free(before);
		free(one);
	}
	test_private_update();
	test_power_screen(dir);
	test_about_memory(dir);
	test_force_quit(dir, &t);
	test_paged_menu(dir, &t);
	WmMotion batch = {0};
	submitted = 0;
	wm_motion_report(&batch, -W, -H, ++t);
	wm_motion_report(&batch, 32, 24, ++t);
	CHECK(!submitted, "burst of hover events does not repaint intermediate positions");
	wm_motion_flush(&batch);
	CHECK(wm_ptr_x == 32 && wm_ptr_y == 24 && submitted <= 2*12*17,
	      "one cursor repaint preserves edge reversal");
	CHECK(!wm_active_mac(), "empty desktop has no foreground guest");

	/* The black tip remains at the click position even at screen edges. */
	for (int dark = 0; dark < 2; dark++) {
		uint8_t bg = dark ? C_BLACK : C_WHITE;
		gfx_set_clip(&scr, rect_make(0, 0, W, H));
		gfx_fill(&scr, rect_make(0, 0, 32, 32), bg);
		move_to(0, 0, &t);
		CHECK(pix[0] == C_BLACK && pix[6*W+2] == C_BLACK && pix[6*W+7] == C_WHITE,
		      "black cursor and white rim on %s", dark ? "black" : "white");
		move_to(W-1, H-1, &t);
		CHECK(pix[W*H-1] == C_BLACK && pix[0] == bg && pix[6*W+7] == bg,
		      "clipped cursor restores background");
	}
	wm_redraw_all();

	/* a text note, a "clock"-like client window and a polled "Mac" window */
	Win *note = wm_note("Read Me", "This is a test of the desktop's window manager. "
			    "Windows overlap, can be dragged by their title bars and closed with the close box.",
			    300, 120, 60, 100);
	uint8_t *cbuf = calloc(132, 150);
	Surface cs;
	surface_init(&cs, cbuf, 132, 150, 132);
	gfx_fill(&cs, rect_make(0, 0, 132, 150), C_WHITE);
	gfx_disc(&cs, 66, 62, 54, C_GRAY1);
	gfx_circle(&cs, 66, 62, 54, C_BLACK);
	gfx_text(&cs, 30, 140, "12:34:56", C_BLACK, 1);
	Win *clock = wm_create(132, 150, 250, 150, "Clock", 0, cbuf, 132, NULL, WK_CLIENT);
	move_to(clock->content.x0 + 15, clock->content.y0 + 22, &t);
	wm_scroll(-3, ++t);
	CHECK(count_ev(clock, DESK_EV_SCROLL, -1, -1) == 1 && last_scroll.value == -3 &&
	      last_scroll.x == 15 && last_scroll.y == 22 && last_scroll.time_ms == t,
	      "wheel event retains direction, window coordinates and timestamp");
	wm_scroll(0, ++t);
	move_to(265, 145, &t);
	wm_scroll(1, ++t);
	move_to(16, 8, &t);
	wm_button(0, 1, ++t);
	move_to(265, 172, &t);
	wm_scroll(1, ++t);
	wm_button(0, 0, ++t);
	CHECK(count_ev(clock, DESK_EV_SCROLL, -1, -1) == 1, "no wheel events for idle input, chrome or menu tracking");
	wm_button(0, 1, ++t);
	wm_button(1, 0, ++t);
	CHECK(clock->button_down && !count_ev(clock, DESK_EV_MOUSE_UP, -1, -1),
	      "an unrelated button release does not end a press");
	int before_focus = nev;
	wm_select(note);
	CHECK(!clock->button_down && nev > before_focus && evlog[before_focus].w == clock &&
	      evlog[before_focus].kind == DESK_EV_MOUSE_UP && evlog[before_focus].value == DESK_CANCEL,
	      "switching focus cancels the press without activating the control");
	wm_button(0, 0, ++t);
	wm_select(clock);
	/* All native windows share File and Edit, with per-window actions. */
	int blank = 1, edit = 0;
	for (int y = 3; y < 16; y++)
		for (int x = 75; x < 340; x++)
			if (pix[y * W + x] != (gfx_platinum && gfx_screen_bits > 1 ? C_GRAY2 : C_WHITE)) {
				if (x < 119) edit++;
				else blank = 0;
			}
	CHECK(edit && blank, "native menu bar has File and Edit without Finder commands");
	move_to(43, 9, &t);
	wm_button(0, 1, ++t);
	move_to(55, 60, &t);
	shot(dir, "02a-native-quit");
	wm_button(0, 0, ++t);
	blink_out(&t);
	CHECK(closes == 1 && closed_win == clock, "File > Quit closes the native window");
	wm_key(16, 1, 'q', DESK_MOD_META, ++t);
	wm_key(16, 0, 0, DESK_MOD_META, ++t);
	CHECK(closes == 2 && closed_win == clock, "Command-Q closes the native window");
	wm_key(17, 1, 'w', DESK_MOD_META, ++t);
	wm_key(17, 0, 0, DESK_MOD_META, ++t);
	CHECK(closes == 3 && closed_win == clock, "Command-W closes the native window");
	nev = 0;
	move_to(85, 9, &t); wm_button(0, 1, ++t);
	move_to(100, 76, &t);
	shot(dir, "02b-native-edit");
	wm_button(0, 0, ++t);
	wm_key(45, 1, 'x', DESK_MOD_META, ++t);
	wm_key(45, 0, 0, 0, ++t);
	CHECK(!count_ev(clock, DESK_EV_MENU, -1, -1) && !count_ev(clock, DESK_EV_KEY, 45, -1),
	      "disabled native edits consume shortcuts and menu clicks");
	clock->edit_mask = DESK_EDIT_ALL | DESK_EDIT_COPY | DESK_EDIT_PASTE;
	move_to(85, 9, &t); wm_button(0, 1, ++t);
	move_to(100, 76, &t); wm_button(0, 0, ++t);
	blink_out(&t);
	CHECK(count_ev(clock, DESK_EV_MENU, F_COPY, -1) == 1, "native Edit > Copy follows the selection");
	wm_key(47, 1, 'v', DESK_MOD_META, ++t);
	CHECK(!count_ev(clock, DESK_EV_MENU, F_PASTE, -1), "empty text disables Paste");
	have_text = 1;
	wm_key(47, 1, 'v', DESK_MOD_META, ++t);
	wm_key(47, 2, 'v', DESK_MOD_META, ++t);
	wm_key(47, 0, 0, 0, ++t);
	CHECK(count_ev(clock, DESK_EV_MENU, F_PASTE, -1) == 1, "paste once per Command-V press");
	wm_key(30, 1, 'a', DESK_MOD_META, ++t);
	CHECK(count_ev(clock, DESK_EV_MENU, F_ALL, -1) == 1, "Command-A delivered as Select All");
	move_to(85, 9, &t); wm_button(0, 1, ++t);
	move_to(100, 76, &t);
	clock->edit_mask = 0;
	wm_button(0, 0, ++t);
	CHECK(count_ev(clock, DESK_EV_MENU, F_COPY, -1) == 1, "stale Copy rechecked at dispatch");
	move_to(85, 9, &t); wm_button(0, 1, ++t);
	move_to(100, 156, &t); wm_button(0, 0, ++t);
	blink_out(&t);
	CHECK(ncommands && commands[ncommands-1] == CMD_SHOWCLIP, "Show Clipboard works without an editor");
	test_app_menus(dir, clock, &t);
	have_text = ncommands = nev = 0;
	closes = 0;
	check_consistent("after native Quit");
	int MW = 320, MH = 240;
	uint8_t *mbuf = calloc(MW, MH);
	Win *mac = wm_create(MW, MH, 420, 200, "Bluebox", DESK_WF_POLL | DESK_WF_RAW | DESK_WF_NOCLOSE,
			     mbuf, MW, NULL, WK_CLIENT);
	CHECK(wm_front() == mac, "new window is in front");
	/* the "Mac" draws: gray desktop and a menu bar, inverted palette order */
	Surface ms;
	surface_init(&ms, mbuf, MW, MH, MW);
	gfx_fill(&ms, rect_make(0, 0, MW, MH), C_GRAY3);
	gfx_fill(&ms, rect_make(0, 0, MW, 18), C_WHITE);
	gfx_text(&ms, 10, 13, "File Edit View", C_BLACK, 1);
	wm_tick(t += 1000);
	CHECK(mac->polls == 1 && mac->poll_rows > 0, "poll copied rows (%u polls, %u rows)", mac->polls, mac->poll_rows);
	check_consistent("after poll");
	shot(dir, "02-windows");

	/* open the emblem menu and highlight "About" */
	move_to(16, 8, &t);
	wm_button(0, 1, t += 16);
	move_to(40, 20 + 8, &t);
	shot(dir, "03-menu");
	/* The chosen item blinks also with effects off (low-overhead Macs). */
	CHECK(!wm_effects, "menu flash checked with effects off");
	uint8_t selected = pix[27*W+5];
	wm_button(0, 0, t += 16);
	for (int k = 0; k < 4; k++) {
		CHECK(!ncommands && (pix[27*W+5] == selected) == (k & 1), "released menu flash %d", k);
		CHECK(wm_timeout(t) <= 42, "menu repaint scheduled");
		wm_tick(t += 42);
	}
	CHECK(ncommands == 1 && commands[0] == CMD_ABOUT, "About chosen (%d commands, first %d)", ncommands,
	      ncommands ? commands[0] : -1);
	check_consistent("after menu");

	/* A framed Mac ends its left-hand menus at Special. */
	int ax = 10 + 13 + 12 + gfx_text_width("File", 1) + 16 + gfx_text_width("Special", 1) + 16;
	move_to(ax + 10, 8, &t);
	uint8_t before_menu[96];
	memcpy(before_menu, &visible[30][ax], sizeof before_menu);
	wm_button(0, 1, t += 16);
	CHECK(!memcmp(before_menu, &visible[30][ax], sizeof before_menu), "no launcher after Special");
	wm_button(0, 0, t += 16);
	check_consistent("after empty menu-bar click");
	move_to(mac->content.x0 + 10, mac->content.y0 + 10, &t);
	wm_scroll(1, ++t);
	CHECK(!count_ev(mac, DESK_EV_SCROLL, -1, -1), "wheel input stays out of raw Mac windows");

	/* drag the note by its title bar to overlap the clock */
	Rect nc = note->content;
	move_to(nc.x0 + 150, nc.y0 - 10, &t);
	wm_button(0, 1, t += 16);	/* brings it to the front */
	CHECK(wm_front() == note, "click brought the note to the front");
	submitted = 0;
	for (int i = 1; i <= 10; i++) {
		move_to(nc.x0 + 150 + i * 20, nc.y0 - 10 + i * 12, &t);
		CHECK(!memcmp(visible, scr.pix, sizeof visible), "drag frame %d presented completely", i);
	}
	printf("drag: %u pixels submitted for 10 moves\n", submitted);
	CHECK(submitted < 40000, "drag submits strips and cursor only");
	shot(dir, "04-dragging");
	/* polling is skipped while dragging, but must stay scheduled (a
	 * timeout of 0 would make the server spin) */
	mac->next_poll = t;
	wm_tick(t);
	CHECK(wm_timeout(t) > 0, "poll rescheduled during a drag (timeout %d)", wm_timeout(t));
	wm_button(0, 0, t += 16);
	CHECK(note->content.x0 == nc.x0 + 200 && note->content.y0 == nc.y0 + 120,
	      "note moved by 200,120 (now %d,%d from %d,%d)", note->content.x0, note->content.y0, nc.x0, nc.y0);
	check_consistent("after drag");
	shot(dir, "05-dragged");

	/* A short move exposes two strips of background. The resting pointer
	 * must survive repainting the overlap between the old and new titles. */
	Rect at = note->content;
	submitted = 0;
	wm_move(note, at.x0 + 8, at.y0 + 4);
	printf("window move: %u pixels submitted for an 8x4 offset\n", submitted);
	CHECK(submitted <= (note->bw + 3 + 8) * (note->bh + TITLE_H + 2 + 4),
	      "small move paints the overlap once");
	CHECK(!memcmp(visible, scr.pix, sizeof visible), "small move presents all damage");
	check_consistent("small move");
	wm_move(note, at.x0, at.y0);
	check_consistent("move back");

	/* the Mac changes its palette: pixel values now mean other colours */
	uint8_t rgb[256 * 3];
	for (int i = 0; i < 256; i++) {
		rgb[3 * i] = 255 - i;
		rgb[3 * i + 1] = 255 - i;
		rgb[3 * i + 2] = 255 - i;	/* a gray ramp */
	}
	wm_set_palette(mac, 0, 256, rgb);
	CHECK(!mac->lut_identity, "palette translation is active");
	check_consistent("after palette");
	submitted = 0;
	wm_set_palette(mac, 0, 256, rgb);
	CHECK(!submitted, "same palette skips repaint");

	/* a click into the Mac window activates it; the next goes to the Mac */
	move_to(mac->content.x0 + 250, mac->content.y0 + 150, &t);
	wm_button(0, 1, t += 16);
	wm_button(0, 0, t += 16);
	CHECK(wm_front() == mac, "Mac window in front");
	int before = events;
	wm_button(0, 1, t += 16);
	wm_button(0, 0, t += 16);
	CHECK(events - before == 2, "Mac got down and up (%d events)", events - before);
	check_consistent("after Mac click");
	Rect saved = mac->content;
	wm_key(33,1,0,DESK_MOD_CTRL|DESK_MOD_META,++t);
	wm_key(33,0,0,0,++t);
	CHECK(wm_fullscreen(mac) && pix[0] == C_BLACK &&
	      mac->content.x0 == (W-MW)/2 && mac->content.y0 == (H-MH)/2, "center the small console");
	move_to(0,0,&t);
	CHECK(wm_ptr_x == mac->content.x0 && wm_ptr_y == mac->content.y0, "pointer stays inside console");
	wm_select(note);
	CHECK(!wm_fullscreen(mac) && !memcmp(&saved,&mac->content,sizeof saved), "switch restores original frame");
	wm_select(mac);
	check_consistent("fullscreen console released on switching");

	/* close the clock with its close box: bring it forward, click the box */
	move_to(clock->content.x0 + 60, clock->content.y0 - 10, &t);
	wm_button(0, 1, t += 16);
	wm_button(0, 0, t += 16);
	move_to(clock->content.x0 + 10, clock->content.y0 - 10, &t);
	wm_button(0, 1, t += 16);
	wm_button(0, 0, t += 16);
	CHECK(closes == 1 && closed_win == clock, "close box sent CLOSE to the clock (%d)", closes);
	wm_destroy(clock);
	check_consistent("after close");
	shot(dir, "06-closed");

	/* a one-row change shows up within POLL_BAND (8) polls */
	gfx_fill(&ms, rect_make(0, 101, MW, 1), C_RED);
	int seen = -1;
	for (int i = 0; i < 8 && seen < 0; i++) {
		uint32_t rows = mac->poll_rows;
		mac->next_poll = 0;
		wm_tick(t += 100);
		if (mac->poll_rows != rows)
			seen = i;
	}
	CHECK(seen >= 0, "one-row change seen within 8 polls");
	printf("one-row change seen after %d polls\n", seen + 1);
	check_consistent("after one-row change");
	/* a 12-row change (a line of text) shows up in the next poll, completely */
	gfx_fill(&ms, rect_make(10, 150, 200, 12), C_BLUE);
	mac->next_poll = 0;
	wm_tick(t += 100);
	check_consistent("after 12-row change, one poll");
	/* Mixed and repeating words in one shared scanline, including a tail. */
	for (int j = 0; j < 13; j++)
		for (int i = 3; i < 194; i++)
			ms.pix[(130 + j) * ms.stride + i] = i < 100 ? i : 22;
	mac->next_poll = 0;
	mac->last_input = t;
	fake_poll_clock = 1;
	wm_tick(t += 50);
	fake_poll_clock = 0;
	CHECK(mac->next_poll - t >= 87, "slow display leaves a guest tick after polling");
	mac->poll_us -= 70000;
	check_consistent("mixed and repeating palette indices");

	/* ---- quiet front Mac: busy, no input for 2 s, small changes */
	mac->last_input = t - 3000;
	mac->next_poll = 0;
	wm_tick(t += 100);
	CHECK(!mac->quiet_front && mac->next_poll - t < 1000, "an idle Mac keeps its usual polls");
	wm_mac_busy(mac, 1, t);
	mac->next_poll = 0;
	gfx_fill(&ms, rect_make(10, 200, 40, 4), C_RED);
	wm_tick(t += 100);
	CHECK(mac->quiet_front && mac->next_poll - t >= 1000 && mac->next_poll - t <= 2000,
	      "a busy front Mac with no input is polled once or twice a second (%u)", mac->next_poll - t);
	check_consistent("quiet front poll");
	uint32_t audit = mac->next_audit;
	CHECK((int32_t)(audit - t) <= 5000, "the audit is not lost in quiet polls");
	/* the Mac's next idle point brings the next poll forward */
	wm_mac_busy(mac, 0, t);
	CHECK(mac->next_poll == mac->poll_earliest && (int32_t)(mac->next_poll - t) < 100,
	      "an idle Mac is polled again at once (%d)", (int)(mac->next_poll - t));
	/* ... and the polls stay quiet for QUIET_FRONT_HOLD after it (the
	 * clock is not moved on: later tests depend on its phase) */
	mac->next_poll = 0;
	wm_tick(t);
	CHECK(mac->quiet_front && mac->next_poll - t >= 1000,
	      "an idle point inside a computation keeps the polls quiet (%u)", mac->next_poll - t);
	mac->busy_ended = t - 1200;
	mac->next_poll = 0;
	wm_tick(t);
	CHECK(mac->quiet_front && mac->next_poll - t <= 300,
	      "a quiet poll near the end of the hold waits only for its end (%u)", mac->next_poll - t);
	mac->busy_ended = t - 1500;
	mac->next_poll = 0;
	wm_tick(t);
	CHECK(!mac->quiet_front && mac->next_poll - t < 1000,
	      "1.5 s after the idle point an idle Mac has its usual polls");
	wm_mac_busy(mac, 1, t);
	mac->next_poll = 0;
	wm_tick(t += 100);
	CHECK(mac->quiet_front, "busy again");
	/* input ends quiet polling at once */
	move_to(mac->content.x0 + 30, mac->content.y0 + 30, &t);
	CHECK(!mac->next_poll || (int32_t)(mac->next_poll - t) <= 17, "pointer motion overrides a quiet poll");
	wm_tick(t += 20);
	CHECK(!mac->quiet_front && mac->next_poll - t < 1000, "recent input polls at the usual rate");
	/* the key that starts a computation: quiet again 0.7 s after it */
	mac->last_input = t - 400;
	mac->next_poll = 0;
	wm_tick(t += 100);
	CHECK(!mac->quiet_front, "half a second after input keeps the usual polls");
	mac->last_input = t - 800;
	mac->next_poll = 0;
	wm_tick(t += 100);
	CHECK(mac->quiet_front, "a busy Mac is polled quietly 0.7 s after the key that started it");
	/* animation: two polls in a row that change much of the window */
	mac->last_input = t - 3000;
	for (int i = 0; i < 3; i++) {
		gfx_fill(&ms, rect_make(0, 0, MW, MH), i & 1 ? C_GRAY2 : C_GRAY4);
		mac->next_poll = 0;
		wm_tick(t += 100);
	}
	CHECK(mac->big_changes == 2 && !mac->quiet_front && mac->next_poll - t < 1000,
	      "a busy Mac that animates keeps its usual polls");
	check_consistent("animation in a busy Mac");
	mac->next_poll = 0;
	wm_tick(t += 100);
	mac->next_poll = 0;
	wm_tick(t += 100);
	CHECK(mac->quiet_front, "quiet again once the animation stops");
	/* the switch (/etc/desk/no-quiet-front) */
	wm_quiet_front = 0;
	mac->next_poll = 0;
	wm_tick(t += 100);
	CHECK(!mac->quiet_front && mac->next_poll - t < 1000, "no-quiet-front keeps the usual polls");
	wm_quiet_front = 1;
	wm_mac_busy(mac, 0, t);
	mac->last_input = t;
	mac->next_poll = 0;
	wm_tick(t += 100);

	test_visible_mac(&t);

	/* ---- several Macs: two more polled raw windows with close boxes */
	uint8_t *b2 = calloc(MW, MH), *b3 = calloc(MW, MH);
	memset(b2, C_GRAY2, MW * MH);
	memset(b3, C_GRAY4, MW * MH);
	Win *mac2 = wm_create(MW, MH, 40, 260, "second", DESK_WF_POLL | DESK_WF_RAW, b2, MW, NULL, WK_CLIENT);
	Win *mac3 = wm_create(MW, MH, 200, 330, "third", DESK_WF_POLL | DESK_WF_RAW, b3, MW, NULL, WK_CLIENT);
	CHECK(wm_front() == mac3, "the newest Mac is in front");
	CHECK(wm_active_mac() == mac3, "framed Mac has foreground priority");
	/* All three deadlines collide on a slow machine. Return to the input
	 * loop after each long scan even if the front one stays busy. */
	fake_poll_clock = 1;
	mac->next_poll = mac2->next_poll = mac3->next_poll = 0;
	unsigned initial = mac->polls;
	wm_tick(t += 100);
	CHECK(mac3->polls == 1 && !mac2->polls && mac->polls == initial && !wm_timeout(t),
	      "one expensive foreground poll yields to input with no extra sleep");
	move_to(mac3->content.x0 + 90, mac3->content.y0 + 42, &t);
	CHECK(mac3->next_poll == mac3->poll_earliest && (int32_t)(mac3->next_poll-t) > 0,
	      "queued motion leaves the guest a turn after a costly poll");
	wm_tick(t += 100);
	CHECK(mac2->polls == 1 && mac3->polls == 1 && !wm_timeout(t),
	      "resume with first deferred Mac even when the front is due again");
	wm_tick(t += 100);
	CHECK(mac->polls == initial + 1, "rear Mac makes progress on the third pass");
	fake_poll_clock = 0;
	for (int i = 0; i < 3; i++) {
		mac->next_poll = mac2->next_poll = mac3->next_poll = 0;
		wm_tick(t += 100);
	}
	check_consistent("three Macs");
	/* keys go to the front Mac only; key-up when it loses the front */
	nev = 0;
	move_to(mac3->content.x0 + 100, mac3->content.y0 + 100, &t);
	wm_key(30, 1, 'a', 0, t += 16);		/* KEY_A down, held */
	CHECK(count_ev(mac3, DESK_EV_KEY, 30, 1) == 1 && count_ev(mac2, DESK_EV_KEY, -1, -1) == 0 &&
	      count_ev(mac, DESK_EV_KEY, -1, -1) == 0, "key down went to the front Mac only");
	CHECK(count_ev(mac3, DESK_EV_MOUSE_MOVE, -1, -1) >= 1 && count_ev(mac2, DESK_EV_MOUSE_MOVE, -1, -1) == 0,
	      "pointer moves went to the front Mac only");
	/* the Application menu: open it at the right end of the bar, choose
	 * "second". Its order: the Macs (raw windows) in the order they opened,
	 * a separator, then the other windows */
	CHECK(menu_title_icon_only(), "the Application menu title is an icon");
	Win *ord[MAX_WINDOWS];
	int nm = 0, nord = wm_switch_order(ord, MAX_WINDOWS, &nm);
	CHECK(nm == 3 && ord[0] == mac && ord[1] == mac2 && ord[2] == mac3 && nord == wm_nwins,
	      "Macs first, in the order they opened (%d Macs of %d)", nm, nord);
	move_to(scr.w - 14, 8, &t);
	wm_button(0, 1, t += 16);
	int k2 = 1;		/* "second": the second Mac */
	move_to(scr.w - 60, 20 + k2 * 16 + 8, &t);
	shot(dir, "07-windowmenu");
	wm_button(0, 0, t += 16);
	blink_out(&t);
	CHECK(wm_front() == mac2, "window list brought \"second\" to the front");
	CHECK(count_ev(mac3, DESK_EV_KEY, 30, 0) == 1, "the Mac that lost the front got the key-up");
	CHECK(count_ev(mac3, DESK_EV_DEACTIVATE, -1, -1) == 1 && count_ev(mac2, DESK_EV_ACTIVATE, -1, -1) == 1,
	      "deactivate/activate sent");
	wm_key(30, 0, 0, 0, t += 16);		/* the real key-up: nobody gets it twice */
	CHECK(count_ev(mac3, DESK_EV_KEY, 30, 0) == 1 && count_ev(mac2, DESK_EV_KEY, 30, 0) == 0,
	      "the late key-up went nowhere");
	check_consistent("after the window list");
	CHECK(menu_title_icon_only(), "the Application menu title stays an icon");
	/* Command-Tab: the next in that order ("third"), Tab never reaches a
	 * window; Command-Shift-Tab back; from the last Mac to the first other
	 * window, and round */
	nev = 0;
	wm_key(125, 1, 0, DESK_MOD_META, t += 16);		/* KEY_LEFTMETA down: to "second" */
	wm_key(WM_KEY_TAB, 1, '\t', DESK_MOD_META, t += 16);
	CHECK(wm_front() == mac3, "Command-Tab: \"second\" -> \"third\"");
	wm_key(WM_KEY_TAB, 0, 0, DESK_MOD_META, t += 16);
	wm_key(125, 0, 0, 0, t += 16);
	CHECK(count_ev(mac3, DESK_EV_KEY, WM_KEY_TAB, -1) == 0 && count_ev(mac2, DESK_EV_KEY, WM_KEY_TAB, -1) == 0,
	      "the Tab of Command-Tab reached no window");
	CHECK(count_ev(mac2, DESK_EV_KEY, 125, 0) == 1 && count_ev(mac3, DESK_EV_KEY, 125, -1) == 0,
	      "Command went up in the Mac that had it down, not in the new one");
	CHECK(count_ev(mac2, DESK_EV_DEACTIVATE, -1, -1) == 1 && count_ev(mac3, DESK_EV_ACTIVATE, -1, -1) == 1,
	      "Command-Tab sends deactivate/activate as a click does");
	wm_key(WM_KEY_TAB, 1, '\t', DESK_MOD_META, t += 16);
	CHECK(wm_front() == ord[3], "Command-Tab after the last Mac: the first other window");
	wm_key(WM_KEY_TAB, 2, '\t', DESK_MOD_META, t += 16);	/* auto-repeat steps on */
	CHECK(nord < 5 || wm_front() == ord[4], "Command-Tab repeat: the next one");
	wm_key(WM_KEY_TAB, 0, 0, DESK_MOD_META, t += 16);
	for (int i = 0; i < nord && wm_front() != mac2; i++)
		wm_key(WM_KEY_TAB, 1, '\t', DESK_MOD_META | DESK_MOD_SHIFT, t += 16);
	CHECK(wm_front() == mac2, "Command-Shift-Tab goes back round to \"second\"");
	wm_key(WM_KEY_TAB, 1, '\t', DESK_MOD_META | DESK_MOD_SHIFT, t += 16);
	CHECK(wm_front() == mac, "Command-Shift-Tab: \"second\" -> the first Mac");
	wm_key(WM_KEY_TAB, 1, '\t', DESK_MOD_META, t += 16);
	CHECK(wm_front() == mac2, "Command-Tab: back to \"second\"");
	nev = 0;
	wm_key(WM_KEY_TAB, 1, '\t', 0, t += 16);		/* a plain Tab goes to the Mac */
	wm_key(WM_KEY_TAB, 0, 0, 0, t += 16);
	CHECK(count_ev(mac2, DESK_EV_KEY, WM_KEY_TAB, -1) == 2 && wm_front() == mac2, "a plain Tab reaches the Mac");
	check_consistent("after Command-Tab");
	shot(dir, "07b-switched");
	/* a click in a background Mac only brings it forward (System 7's first click) */
	nev = 0;
	Rect c3 = mac3->content;
	move_to(c3.x1 - 20, c3.y1 - 20, &t);
	wm_button(0, 1, t += 16);
	wm_button(0, 0, t += 16);
	CHECK(wm_front() == mac3 && count_ev(mac3, DESK_EV_MOUSE_DOWN, -1, -1) == 0, "first click only selects");
	wm_button(0, 1, t += 16);
	wm_button(0, 0, t += 16);
	CHECK(count_ev(mac3, DESK_EV_MOUSE_DOWN, -1, -1) == 1 && count_ev(mac2, DESK_EV_MOUSE_DOWN, -1, -1) == 0,
	      "second click reached only the front Mac");
	/* background polling: once a second when nothing changes, spread out */
	mac2->next_poll = 0;
	wm_tick(t += 10);
	CHECK((int)(mac2->next_poll - t) == 1000, "unchanged background Mac polled once a second (%d ms)",
	      (int)(mac2->next_poll - t));
	Surface s2;
	surface_init(&s2, b2, MW, MH, MW);
	gfx_fill(&s2, rect_make(0, 40, MW, 16), C_RED);
	mac2->next_poll = 0;
	wm_tick(t += 10);
	CHECK((int)(mac2->next_poll - t) == 500, "changing background Mac polled twice a second (%d ms)",
	      (int)(mac2->next_poll - t));
	check_consistent("background polls");
	/* the close box of a Mac with one sends CLOSE (the Mac decides) */
	closes = 0;
	Rect f3 = mac3->content;
	move_to(f3.x0 + 1 + 8 + 5, f3.y0 - 20 + 4 + 5, &t);
	wm_button(0, 1, t += 16);
	wm_button(0, 0, t += 16);
	CHECK(closes == 1 && closed_win == mac3, "close box of \"third\" sent CLOSE (%d)", closes);
	CHECK(wm_find(mac3->id) == mac3, "the window stays until its client goes");
	shot(dir, "08-three-macs");
	wm_destroy(mac3);
	wm_destroy(mac2);
	check_consistent("Macs gone");

	/* A guest surface has no frame or focus until it is ready. Linux
	 * windows remain visible and clickable through the holes. */
	Win *prior_front = wm_front();
	uint8_t *guest = malloc(W * H);
	memset(guest, C_RED, W * H);
	Win *app = wm_create(W, H, 0, 0, "Writer", DESK_WF_POLL | DESK_WF_RAW | DESK_WF_APP,
	                     guest, W, NULL, WK_CLIENT);
	int n = wm_switch_order(ord, MAX_WINDOWS, &nm);
	CHECK(wm_front() == prior_front && n == wm_nwins - 1, "boot is offscreen and outside switch order");
	wm_tick(t += 1100);
	CHECK(pix[8*W+120] != C_RED, "boot menu remains hidden");
	struct desk_shape preview = { .h.type = DESK_PREVIEW, .count = 1, .rects = {{180, 90, 620, 370}} };
	wm_shape(app, &preview);
	CHECK(wm_front() == prior_front && pix[200*W+350] == C_RED && pix[8*W+120] != C_RED,
	      "cold launch shows only splash without focus");
	CHECK(wm_active_mac() != app, "a preview does not take foreground priority");
	CHECK(wm_timeout(t) > 0 && wm_timeout(t) <= 500, "launch sleeps between animation frames");
	check_consistent("starting app");
	struct desk_shape shape = { .count = 2, .rects = {{-10, 30, 180, 110}, {300, 450, 900, 700}} };
	move_to(90, 62, &t);
	nev = 0;
	wm_shape(app, &shape);
	CHECK(wm_front() == app && app->nrects == 2, "ready app activates");
	CHECK(count_ev(app, DESK_EV_MOUSE_MOVE, -1, -1) == 1 &&
	      last_move_event.x == 90 && last_move_event.y == 62,
	      "restore updates the guest cursor under a stationary pointer");
	CHECK(pix[8*W+120] == C_RED && pix[60*W+48] == C_RED && pix[599*W+799] == C_RED,
	      "menu and separate guest windows painted and clipped");
	CHECK(pix[40*W+780] != C_RED, "guest desktop is transparent");
	check_consistent("app shown");
	submitted = 0;
	wm_set_palette(app, C_RED, 1, desk_palette[C_BLUE]);
	printf("Integrated palette change: %u pixels submitted\n", submitted);
	CHECK(submitted <= 180*80+500*150+W*20 && pix[60*W+48] == C_BLUE &&
	      pix[8*W+120] == C_BLUE, "palette change only repaints the visible guest regions");
	check_consistent("partial guest palette change");
	wm_set_palette(app, C_RED, 1, desk_palette[C_RED]);
	CHECK(wm_active_mac() == app, "restored app takes foreground priority");
	check_layout_changes(app, &shape);
	check_move_hold(app, &shape, &t);
	move_to(90, 62, &t);
	nev = 0;
	wm_motion_report(&batch, 8, 2, ++t);
	wm_motion_report(&batch, 12, 3, ++t);
	wm_motion_flush(&batch);
	CHECK(count_ev(app, DESK_EV_MOUSE_MOVE, -1, -1) == 1 && wm_ptr_x == 110 && wm_ptr_y == 67,
	      "one absolute guest motion per backlog");
	move_to(180, 62, &t);
	CHECK(last_move_event.x == W-1 && last_move_event.y == 0,
	      "leaving a palette by one pixel hides the whole guest cursor");
	uint32_t last_move = app->last_input;
	move_to(320, 97, &t);
	move_to(332, 105, &t);
	CHECK(count_ev(app, DESK_EV_MOUSE_MOVE, -1, -1) == 2 && last_move == app->last_input,
	      "one exit then no guest wakeups over exposed desktop");
	move_to(112, 80, &t);
	CHECK(count_ev(app, DESK_EV_MOUSE_MOVE, -1, -1) == 3, "guest motion resumes on entry");
	nev = 0;
	shape.rects[0].right = 100;
	wm_shape(app, &shape);
	CHECK(last_move_event.x == W-1 && last_move_event.y == 0,
	      "moving a palette from under the pointer parks the guest cursor");
	shape.rects[0].right = 180;
	wm_shape(app, &shape);
	wm_shape(app, &shape);
	CHECK(count_ev(app, DESK_EV_MOUSE_MOVE, -1, -1) == 2 &&
	      last_move_event.x == 112 && last_move_event.y == 80,
	      "a surface moving under the pointer resyncs once");
	wm_select(prior_front);
	nev = 0;
	submitted = 0;
	wm_select(app);
	CHECK(submitted < W*H/2, "reactivating the guest does not repaint its full backing buffer");
	check_consistent("reactivating the guest");
	CHECK(count_ev(app, DESK_EV_MOUSE_MOVE, -1, -1) == 1 &&
	      last_move_event.x == 112 && last_move_event.y == 80,
	      "focus restores the guest cursor without a click");
	check_acceleration(app, &t);
	nev = 0;
	move_to(54, 8, &t);
	wm_button(0, 1, t += 16);
	wm_motion_report(&batch, 1, 120, ++t);
	wm_motion_report(&batch, 0, 62, ++t);
	CHECK(!batch.pending && count_ev(app, DESK_EV_MOUSE_MOVE, -1, -1) == 3,
	      "menu drag keeps all samples across transparent areas");
	wm_button(0, 0, t += 16);
	CHECK(count_ev(app, DESK_EV_MOUSE_DOWN, -1, -1) == 1 && count_ev(app, DESK_EV_MOUSE_UP, -1, -1) == 1,
	      "global menu passes the entire gesture to the app");
	shape.count = 1;
	shape.rects[0] = (struct desk_rect){ 32, 100, 250, 210 };
	wm_shape(app, &shape);
	CHECK(pix[60*W+48] != C_RED && pix[599*W+799] != C_RED, "old window locations restored");
	check_consistent("app moved");
	move_to(300, 250, &t);
	shape.rects[0] = (struct desk_rect){ 564, 392, 782, 502 };
	submitted = 0;
	wm_shape(app, &shape);
	printf("MacBox move: %u pixels submitted for two distant positions\n", submitted);
	CHECK(submitted <= 2 * 218 * 110, "moving a single MacBox window skips the gap");
	CHECK(!memcmp(visible, scr.pix, sizeof visible), "MacBox move presents all damage");
	check_consistent("MacBox move");
	shape.rects[0] = (struct desk_rect){ 32, 100, 250, 210 };
	wm_shape(app, &shape);
	move_to(mac->content.x1 - 20, mac->content.y1 - 20, &t);
	wm_button(0, 1, t += 16);
	wm_button(0, 0, t += 16);
	CHECK(wm_front() == mac && pix[8*W+120] != C_RED, "background click restores Linux menu");
	wm_select(app);
	shape.count = 0;
	wm_shape(app, &shape);
	CHECK(wm_front() == app && pix[8*W+120] == C_RED, "last document closed, app menu remains");
	shape.closing = 1;
	wm_shape(app, &shape);
	wm_select(app);
	CHECK(wm_front() == mac && pix[8*W+120] != C_RED, "quitting app cannot regain focus");
	wm_destroy(app);
	free(guest);
	check_consistent("app quit");

	Win *boot = wm_create(MW, MH, 420, 200, "Boot Mac",
			      DESK_WF_POLL | DESK_WF_RAW | DESK_WF_NOCLOSE | WM_BOOT_MAC,
			      mbuf, MW, NULL, WK_CLIENT);
	wm_tick(t += 1000);
	CHECK(wm_front() == mac && !boot->polls && wm_switch_order(ord, MAX_WINDOWS, &nm) == wm_nwins - 1,
	      "console boot stays hidden and does not steal focus");
	wm_select(boot);
	CHECK(wm_front() == boot, "explicit console reveal");
	move_to(432, 189, &t);
	wm_button(0, 1, t += 16);
	wm_button(0, 0, t += 16);
	CHECK(wm_front() == mac && boot->phase == WM_HIDDEN, "console close hides it");
	check_consistent("console hidden");
	wm_select(boot);
	CHECK(wm_front() == boot, "reopen same console");
	wm_destroy(boot);

	/* Shared direct-color buffers, padded strides, indexed fallback and
	 * native overlays that reuse the same palette index as the tag. */
	for (int bytes = 2; bytes <= 4; bytes += 2) {
		uint32_t buf[64 * 64] = {0};
		int flags = DESK_WF_RAW | DESK_WF_POLL | (bytes == 2 ? DESK_WF_RGB16 : DESK_WF_RGB32);
		int offset = 8*64 + 12;
		if (bytes == 2) ((uint16_t *)buf)[offset] = 0x7c00;
		else buf[offset] = 0xffff0000;
		Win *rgb = wm_create(60, 64, 150, 100, "Color", flags, (uint8_t *)buf, 64*bytes, NULL, WK_CLIENT);
		int pos = (rgb->content.y0 + 8)*W + rgb->content.x0 + 12;
		CHECK(pix[pos] == palette_nearest(255,0,0), "direct red on indexed display");
		wm_rgb = calloc(W * H, sizeof *wm_rgb);
		wm_redraw_all();
		CHECK(pix[pos] == WM_DIRECT && wm_rgb[pos] == 0x1ff0000, "direct red on true color display");
		memset(buf, 0xff, sizeof buf);
		wm_tick(t += 1100);
		CHECK(wm_rgb[pos] == 0x1ffffff, "direct poll updates display");
		uint8_t overlay[64 * 64];
		memset(overlay, WM_DIRECT, sizeof overlay);
		Win *above = wm_create(64, 64, 150, 100, "Native", 0, overlay, 64, NULL, WK_CLIENT);
		CHECK(!wm_rgb[pos] && pix[pos] == WM_DIRECT, "native overlay covers direct color");
		wm_destroy(above);
		CHECK(wm_rgb[pos] == 0x1ffffff, "direct color exposed again");
		wm_destroy(rgb);
		free(wm_rgb);
		wm_rgb = NULL;
	}

	/* A true-colour screen (wm_truecolor): the direct-colour plane exists
	 * only while a direct-colour window does, at 2 bytes a pixel at 16 bpp,
	 * and a 16-bit Mac's pixels are kept as they are. */
	for (int depth = 16; depth <= 32; depth += 16)
		for (int bytes = 2; bytes <= 4; bytes += 2) {
			uint32_t buf[64 * 64] = {0};
			int flags = DESK_WF_RAW | DESK_WF_POLL | (bytes == 2 ? DESK_WF_RGB16 : DESK_WF_RGB32);
			int offset = 8*64 + 12;
			if (bytes == 2) ((uint16_t *)buf)[offset] = 0x7c00;
			else buf[offset] = 0xffff0000;
			wm_truecolor = depth;
			wm_redraw_all();
			CHECK(!wm_rgb && !wm_rgb16, "no direct-colour plane without a direct window");
			Win *rgb = wm_create(60, 64, 150, 100, "Color", flags, (uint8_t *)buf, 64*bytes, NULL, WK_CLIENT);
			wm_redraw_all();
			int pos = (rgb->content.y0 + 8)*W + rgb->content.x0 + 12;
			CHECK(depth == 16 ? wm_rgb16 && !wm_rgb && wm_rgb16[pos] == 0xfc00
			                  : wm_rgb && !wm_rgb16 && wm_rgb[pos] == 0x1ff0000,
			      "plane allocated at the screen's depth");
			CHECK(pix[pos] == WM_DIRECT && wm_direct_rgb(pos) == 0x1ff0000, "direct red read back");
			Win *other = wm_create(60, 64, 300, 100, "Second", flags, (uint8_t *)buf, 64*bytes, NULL, WK_CLIENT);
			wm_destroy(rgb);
			CHECK(wm_rgb || wm_rgb16, "plane kept while a direct window remains");
			wm_destroy(other);
			CHECK(!wm_rgb && !wm_rgb16, "plane freed with the last direct window");
			wm_truecolor = 0;
		}
	wm_redraw_all();
	check_consistent("true-colour plane released");

	/* A window's opening zoom over a direct-colour Mac: each edge pixel
	 * contrasts with the Mac's own colour under it, also with the 16 bpp
	 * plane (edge_color per pixel, not the palette's guess for WM_DIRECT). */
	for (int depth = 16; depth <= 32; depth += 16) {
		static uint16_t mac16[64 * 64];
		static uint32_t mac32[64 * 64];
		static uint8_t native[200 * 150];
		/* the colour the palette alone would get wrong */
		int bright = desk_palette[WM_DIRECT][1] < 128;
		for (int i = 0; i < 64 * 64; i++) {
			mac16[i] = bright ? 0x7fff : 0;
			mac32[i] = bright ? 0xffffff : 0;
		}
		memset(native, C_WHITE, sizeof native);
		uint8_t ink = bright ? C_BLACK : C_WHITE;
		wm_truecolor = depth;
		int flags = DESK_WF_RAW | DESK_WF_POLL | (depth == 16 ? DESK_WF_RGB16 : DESK_WF_RGB32);
		Win *mac = wm_create(64, 64, 300, 200, "Mac", flags,
		                     depth == 16 ? (uint8_t *)mac16 : (uint8_t *)mac32, depth == 16 ? 128 : 256,
		                     NULL, WK_CLIENT);
		wm_redraw_all();
		Rect c = mac->content;
		move_to(c.x0 + 32, c.y0 + 32, &t);
		int effects = wm_effects;
		wm_effects = 1;
		Win *front = wm_create(200, 150, 220, 160, "Native", 0, native, 200, NULL, WK_CLIENT);
		int edge = 0, wrong = 0;
		for (int step = 0; step < 4; step++) {
			for (int y = c.y0; y < c.y1; y++)
				for (int x = c.x0; x < c.x1; x++) {
					uint8_t p = pix[y * W + x];
					/* (the pointer, at the zoom's start, has both inks) */
					if (p == WM_DIRECT || (x >= wm_ptr_x - 2 && x < wm_ptr_x + 20 &&
					                       y >= wm_ptr_y - 2 && y < wm_ptr_y + 24))
						continue;
					edge++;
					wrong += p != ink;
				}
			wm_tick(t += 25);
		}
		CHECK(edge && !wrong, "zoom edges over a %d bpp direct Mac contrast with it (%d of %d wrong)",
		      depth, wrong, edge);
		wm_effects = effects;
		for (int k = 0; k < 40; k++) wm_tick(t += 25);
		wm_destroy(front);
		wm_destroy(mac);
		CHECK(!wm_rgb && !wm_rgb16, "plane freed after the zoom test");
		wm_truecolor = 0;
	}
	wm_redraw_all();
	check_consistent("zoom over direct colour");

	/* Spaces share the desktop and retain individual window focus. */
	uint8_t *deskbuf = calloc(W, H);
	Win *desk = wm_create(W, H-20, 0, 20, "Finder", DESK_WF_DESKTOP | DESK_WF_FINDER,
	                      deskbuf, W, NULL, WK_CLIENT);
	/* A mounted System Folder must not add guest settings to Finder. */
	uint8_t *native_menu = malloc(W * H);
	for (int pass = 0; pass < 2; pass++) {
		if (pass) {
			wm_panel_item(&(struct desk_apple_item){.name = "MacTCP"});
			wm_panel_item(&(struct desk_apple_item){.name = "Monitors"});
		}
		move_to(13, 10, &t);
		wm_button(0, 1, ++t);
		move_to(70, 60, &t);
		move_to(205, 60, &t);
		move_to(245, panel_y("Sound"), &t);
		if (!pass) memcpy(native_menu, pix, W * H);
		else {
			CHECK(!memcmp(native_menu, pix, W * H), "guest panels stay out of the Apple menu");
			check_panel_rows();
			shot(dir, "08b-native-panels");
			int depth = gfx_screen_bits;
			gfx_screen_bits = 1;
			wm_redraw_all();
			check_panel_rows();
			gfx_screen_bits = depth;
			wm_redraw_all();
		}
		wm_button(0, 0, ++t);
		blink_out(&t);
		CHECK(ncommands && commands[ncommands-1] == CMD_AUDIO, "native Sound remains accessible");
	}
	free(native_menu);
	move_to(13, 10, &t);
	wm_button(0, 1, ++t);
	move_to(70, 60, &t);
	move_to(205, 60, &t);
	move_to(245, panel_y("Startup Disk"), &t);
	wm_button(0, 0, ++t);
	blink_out(&t);
	CHECK(ncommands && commands[ncommands-1] == CMD_STARTUP_DISK, "Startup Disk opens the native control panel");
	wm_open_panel("Startup Disk");
	CHECK(ncommands >= 2 && commands[ncommands-2] == CMD_STARTUP_DISK &&
	      commands[ncommands-1] == CMD_STARTUP_DISK, "Startup Disk name resolves without a guest");
	move_to(13,10,&t);
	wm_button(0,1,++t);
	move_to(70,60,&t);
	move_to(205,60,&t);
	move_to(245,panel_y("Mission Control"),&t);
	wm_button(0,0,++t);
	blink_out(&t);
	CHECK(ncommands && commands[ncommands-1] == CMD_MISSION, "Mission Control in Control Panels");
	wm_open_panel("Mission Control");
	CHECK(commands[ncommands-1] == CMD_MISSION, "Mission Control opens by name");
	test_mission_panel(dir,&t);
	test_prefs_panels(dir,&t);
	move_to(13,10,&t);
	wm_button(0,1,++t);
	move_to(70,60,&t);
	move_to(205,60,&t);
	move_to(245,panel_y("Dock"),&t);
	wm_button(0,0,++t);
	blink_out(&t);
	CHECK(ncommands && commands[ncommands-1] == CMD_DOCK, "Dock in Control Panels");
	wm_open_panel("MacTCP");
	CHECK(commands[ncommands-1] == CMD_TCPIP, "direct MacTCP opens native TCP/IP");
	wm_select(mac);
	wm_key(3, 1, 0, DESK_MOD_CTRL, ++t);
	CHECK(wm_front() == desk, "Space 2 starts with the shared desktop");
	wm_key(2, 1, 0, DESK_MOD_CTRL, ++t);
	CHECK(wm_front() == mac, "Space 1 restores the Mac");
	wm_key(3, 1, 0, DESK_MOD_CTRL | DESK_MOD_SHIFT, ++t);
	CHECK(mac->space == 1 && wm_front() == mac, "move Mac to Space 2");
	wm_key(67, 1, 0, 0, ++t);
	wm_key(1, 1, 0, 0, ++t);
	wm_key(2, 1, 0, DESK_MOD_CTRL | DESK_MOD_SHIFT, ++t);
	CHECK(mac->space == 0 && wm_front() == mac, "return after Window Overview");
	move_to(W/2, H/2, &t);
	uint8_t *normal = malloc(W * H);
	memcpy(normal, pix, W * H);
	wm_key(44, 1, 0, DESK_MOD_CTRL | DESK_MOD_ALT, ++t);
	int enlarged = 1;
	for (int y = 0; y < H; y += 7)
		for (int x = 0; x < W; x += 7) {
			if (abs(x-W/2) < 48 && abs(y-H/2) < 48) continue;
			if (pix[y*W+x] != normal[(H/4+y/2)*W+W/4+x/2]) enlarged = 0;
		}
	CHECK(enlarged, "magnifier doubles the pixels around the pointer");
	wm_key(1, 1, 0, 0, ++t);
	CHECK(!memcmp(normal, pix, W * H), "magnifier restores the Mac desktop");
	free(normal);
	wm_destroy(desk);
	free(deskbuf);

	/* Zoomable clients keep the full buffer stride at either size. */
	uint8_t *large = malloc(W * H);
	memset(large, C_RED, W * H);
	wm_effects = 1;
	Win *z = wm_create(320, 200, 80, 90, "Terminal", DESK_WF_ZOOM, large, W, NULL, WK_CLIENT);
	for (int k = 0; k < 10; k++) {
		wm_tick(t += 21);
		if (k == 4) shot(dir, "09-opening");
		check_consistent("opening");
	}
	CHECK(pix[150*W+150] == C_RED, "open reveals content");
	move_to(200, 80, &t);
	for (int k = 0; k < 4; k++) {
		wm_button(0, 1, t += 50);
		wm_button(0, 0, t += 50);
		if (k % 2) for (int j = 0; j < 10; j++) {
			wm_tick(t += 21);
			check_consistent("shade");
		}
		if (k == 1)
			CHECK(z->shaded && pix[150*W+150] != C_RED, "shade hides content");
	}
	CHECK(!z->shaded && pix[150*W+150] == C_RED, "double-click restores content");
	for (int k = 0; k < 2; k++) {
		move_to(z->content.x1 - 12, z->content.y0 - 10, &t);
		wm_button(0, 1, t += 50);
		wm_button(0, 0, t += 50);
		CHECK(z->zoomed == !k && z->bw == (k ? 320 : W-8), "zoom toggles");
		for (int j = 0; j < 10; j++) {
			wm_tick(t += 21);
			check_consistent("zoom");
		}
	}
	CHECK(z->content.x0 == 80 && z->content.y0 == 90 && z->bh == 200, "restore original bounds");
	/* Finder replies describe a particular press. Movement cancels the hold
	 * even if a slow drag returns to the original point. */
	z->flags |= DESK_WF_FINDER;
	move_to(120, 115, &t);
	struct desk_context ctx = {.flags = FC_ITEM | FC_SINGLE | FC_FILES | FC_EDIT};
	nev = 0;
	wm_button(0, 1, ++t);
	ctx.time_ms = t;
	wm_context(z, &ctx);
	move_to(140, 115, &t);
	move_to(120, 115, &t);
	wm_tick(t += 600);
	CHECK(z->button_down, "moving cancels the Finder context timer");
	wm_button(0, 0, ++t);
	wm_button(1, 1, ++t);
	ctx.time_ms = t;
	ctx.flags |= FC_NOW;
	wm_context(z, &ctx);
	wm_button(1, 0, ++t);
	check_consistent("Finder right click");
	move_to(150, 115+12+4*16, &t);
	wm_button(0, 1, ++t);
	wm_button(0, 0, ++t);
	for (int j = 0; j < 5; j++) wm_tick(t += 42);
	CHECK(count_ev(z, DESK_EV_MENU, F_COPY, -1) == 1, "right click sends Copy to original window");
	/* A Finder context menu also needs a second page on short screens.
	 * Its last row is a real command even with the separator above it. */
	scr.h = 220;
	wm_redraw_all();
	move_to(120, 115, &t);
	wm_button(1, 1, ++t);
	ctx.time_ms = t;
	wm_context(z, &ctx);
	wm_button(1, 0, ++t);
	move_to(150, scr.h-11, &t);
	wm_button(0, 1, ++t);
	wm_button(0, 0, ++t);
	move_to(150, scr.h-27, &t);
	wm_button(0, 1, ++t);
	wm_button(0, 0, ++t);
	for (int j = 0; j < 4; j++) wm_tick(t += 42);
	CHECK(count_ev(z, DESK_EV_MENU, F_TRASH, -1) == 1, "paged Finder popup reaches its final command");
	check_consistent("paged Finder popup dismissed");
	scr.h = H;
	wm_redraw_all();
	wm_button(0, 1, ++t);
	ctx.time_ms = t;
	ctx.flags = FC_EDIT;
	wm_context(z, &ctx);
	wm_tick(t += 450);
	CHECK(!z->button_down, "stationary hold opens background menu");
	wm_button(0, 0, ++t);
	wm_key(1, 1, 0, 0, ++t);
	check_consistent("Escape closes Finder context menu");
	z->flags &= ~DESK_WF_FINDER;
	z->flags |= DESK_WF_GROW;
	move_to(393, 283, &t);
	wm_button(0, 1, t += 50);
	move_to(473, 333, &t);
	CHECK(z->bw == 320 && z->bh == 200, "resize outline leaves client alone");
	wm_button(0, 0, t += 50);
	CHECK(z->bw == 400 && z->bh == 250 && z->content.x0 == 80 && z->content.y0 == 90,
	      "grow box keeps top left fixed");
	check_consistent("grow");
	move_to(473, 333, &t);
	wm_button(0, 1, t += 50);
	move_to(100, 100, &t);
	wm_button(0, 0, t += 50);
	CHECK(z->bw == 180 && z->bh == 96, "grow box minimum size");
	check_consistent("shrink");
	Surface wrapped;
	surface_init(&wrapped, large, 180, 96, W);
	int wrapped_height = wm_draw_text_block(&wrapped, 0, 0, gfx_text_width("MMMM", 0), "MMMMMMMMM", C_BLACK);
	CHECK(wrapped_height == FONT_ASCENT + 2 + 3 * FONT_HEIGHT, "unbroken identifiers wrap to the measured width");
	/* server.c's Mac OS note without a ROM: 360 x 112, text from y 6 */
	static const char *const rom_states[] = {
		"", "state=absent", "state=unusable", "state=damaged", "state=untrusted", "state=error",
	};
	Surface notesurf;
	surface_init(&notesurf, large, 360, 300, W);
	for (unsigned k = 0; k < sizeof rom_states / sizeof rom_states[0]; k++) {
		int h = wm_draw_text_block(&notesurf, 0, 0, 360 - 20, rom_note_text(rom_states[k]), C_BLACK);
		CHECK(6 + h <= 112, "the no-ROM note fits its window");
	}
	wm_destroy(z);
	free(large);
	for (int j = 0; j < 10; j++) {
		wm_tick(t += 21);
		check_consistent("close");
	}

	/* The Mac stays on Space 1. Start the Dock tests on an empty Space. */
	deskbuf = malloc(W * H);
	memset(deskbuf, C_WHITE, W * H);
	desk = wm_create(W, H-20, 0, 20, "Finder", DESK_WF_DESKTOP | DESK_WF_FINDER,
	                 deskbuf, W, NULL, WK_CLIENT);
	int dock_top = (H-47)*W + W/2;
	move_to(20, 40, &t);
	CHECK(pix[dock_top] != C_BLACK, "Mac window hides Dock by default");
	wm_key(4, 1, 0, DESK_MOD_CTRL, ++t);
	CHECK(wm_front() == desk && pix[dock_top] == C_BLACK, "empty Space shows Dock");
	guest = malloc(W * H);
	memset(guest, C_RED, W * H);
	test_dock_modes(dir,guest,&t);
	test_finder_menu(guest,&t);
	test_drag_image(dir,guest,&t);
	test_dock_slide(guest,&t);
	/* The second Finder mouse-down creates the folder before mouse-up. */
	move_to(W-40, 52, &t);
	wm_button(0, 1, ++t);
	wm_button(0, 0, t += 40);
	wm_button(0, 1, t += 60);
	Win *folder = wm_create(470, 292, 32, 72, "Everything",
	                        DESK_WF_FINDER | DESK_WF_GROW | DESK_WF_ZOOM,
	                        guest, W, NULL, WK_CLIENT);
	wm_damage(folder, rect_make(0, 0, 470, 292));
	CHECK(pix[150*W+150] != C_RED, "Finder holds window content during double-click");
	wm_tick(t += 21);
	move_to(W-39, 53, &t);
	wm_button(0, 0, t += 10);
	CHECK(!desk->button_down && pix[150*W+150] != C_RED, "release preserves Finder animation");
	uint8_t *first_frame = malloc(W * H);
	memcpy(first_frame, pix, W * H);
	for (int k = 0; k < 10; k++) {
		wm_tick(t += 21);
		if (k == 3) {
			CHECK(pix[150*W+150] != C_RED && memcmp(first_frame, pix, W*H),
			      "outlines expand before desktop window appears");
			shot(dir, "09b-desktop-open");
		}
		check_consistent("desktop opening");
	}
	free(first_frame);
	CHECK(pix[150*W+150] == C_RED, "Finder reveals window after expanding outlines");
	CHECK(pix[dock_top] == C_WHITE, "Finder window hides Dock");
	move_to(folder->content.x1 - 12, folder->content.y0 - 10, &t);
	wm_button(0, 1, t += 50);
	wm_button(0, 0, t += 50);
	CHECK(folder->zoomed && folder->content.y1 == H-2, "zoom uses the space behind Dock");
	for (int k = 0; k < 10; k++) wm_tick(t += 21);
	wm_destroy(folder);
	for (int k = 0; k < 10; k++) wm_tick(t += 21);
	check_consistent("desktop closing");
	CHECK(pix[dock_top] == C_BLACK, "closing last Finder window shows Dock");
	/* Maintenance snapshots need the exact desktop framebuffer but may
	 * never raise a splash, take focus, or animate a pending launch. */
	Win *front = wm_front();
	uint8_t *idle = malloc(W * H);
	memcpy(idle, pix, W * H);
	app = wm_create(W, H, 0, 0, "Preload", DESK_WF_APP | DESK_WF_RAW | DESK_WF_POLL |
	                DESK_WF_PREPARE | DESK_WF_PRELOAD, guest, W, NULL, WK_CLIENT);
	shape = (struct desk_shape){.count = 1, .rects = {{20, 30, 100, 200}}};
	wm_shape(app, &shape);
	wm_select(app);
	wm_redraw_all();
	CHECK(app->phase == WM_PRELOADING && wm_front() == front && !memcmp(idle, pix, W * H),
	      "preparation stays offscreen");
	wm_destroy(app);
	free(idle);
	app = wm_create(W, H, 0, 0, "Empty", DESK_WF_APP | DESK_WF_RAW | DESK_WF_POLL,
	                guest, W, NULL, WK_CLIENT);
	/* A pending snapshot moves only its icon. The active desktop remains
	 * usable and the application stays out of the switcher. */
	uint8_t *rest = malloc(W * 80);
	memcpy(rest, pix + W*(H-80), W*80);
	unsigned cycle_pixels = 0;
	/* Tick at the 65 ms launch period, as the main loop's deadline does. */
	/* The Opening dialog's barber pole steps four times a second: the
	 * inside of its bar, and nothing else of it */
	const unsigned pole_pixels = (LP_BAR_W - 2) * (LP_BAR_H - 2);
	for (int k = 0; k < 20; k++) {
		dock_pixels = 0;
		int pole = lp_pole(t);
		wm_tick(t += 65);
		if (pole != lp_pole(t)) {
			CHECK(dock_pixels >= pole_pixels, "the pole step %d", k);
			dock_pixels -= pole_pixels;
		}
		cycle_pixels += dock_pixels;
		CHECK(k < 16 ? dock_pixels > 0 && dock_pixels <= 32*38 : dock_pixels == 0,
		      "bounce frame %d submits %u pixels",k,dock_pixels);
		CHECK(!memcmp(visible,pix,sizeof visible), "present all changed bounce pixels");
		if (k == 4 || k == 12) {
			/* The 32-pixel tile rests seven pixels above the screen edge. */
			/* (from row 10: the Opening dialog's bar ends above it) */
			int top = 10;
			while (top < 80 && !memcmp(rest + W*top, pix + W*(H-80+top), W)) top++;
			int rise = 80 - 7 - 32 - top;
			CHECK(rise == (k == 4 ? 18 : 9), "launch bounce peak %d pixels", rise);
		}
		check_consistent("bounce");
	}
	printf("Dock bounce: %u pixels per cycle\n",cycle_pixels);
	CHECK(cycle_pixels == 32*(16*32+2*(18+9)), "bounce repaints only the swept icon area");
	CHECK(!memcmp(rest + W*10, pix + W*(H-70), W*70), "launch icon returns to baseline");
	int right = W/2;
	while (right < W && pix[(H-47)*W+right] == C_BLACK) right++;
	int launch_center = right - 5 - 42 - 8 - 21;
	move_to(launch_center, H-20, &t);
	for (int k = 0; k < 5; k++) {
		wm_tick(t += 100);
		check_dock_name(launch_center, 13, "Empty");
		check_consistent("label over bouncing icon");
	}
	move_to(right-26, H-20, &t);
	check_dock_name(right-26, 3, "Trash");
	move_to(20, 40, &t);
	check_consistent("leave Dock while launching");
	/* Replace a launcher's artwork in the middle of a hop, then force
	 * narrow tiles. An old mask or scale must not survive the refresh. */
	struct desk_dock_item launch_pin = {.name="Empty"};
	memset(launch_pin.mask,255,sizeof launch_pin.mask);
	memset(launch_pin.pixels,C_BLUE,sizeof launch_pin.pixels);
	wm_pin(&launch_pin);
	int launch_x = 0;
	while (launch_x < W && pix[(H-44)*W+launch_x] != C_BLUE) launch_x++;
	CHECK(launch_x < W, "pinned artwork replaces the bouncing placeholder");
	wm_pin(&(struct desk_dock_item){0});
	memset(launch_pin.pixels,C_RED,sizeof launch_pin.pixels);
	wm_pin(&launch_pin);
	CHECK(launch_x < W && pix[(H-44)*W+launch_x] == C_RED, "pin refresh invalidates bounce cache");
	scr.w = 512;
	for (int i = 1; i < 12; i++) {
		snprintf(launch_pin.name,sizeof launch_pin.name,"Pin %d",i);
		wm_pin(&launch_pin);
	}
	wm_redraw_all();
	for (int k = 0; k < 20; k++) {
		dock_pixels = 0;
		int pole = lp_pole(t);
		wm_tick(t += 100);
		if (pole != lp_pole(t)) dock_pixels -= pole_pixels;
		CHECK(dock_pixels < 32*32, "compressed bounce uses scaled bounds");
		check_consistent("compressed bounce");
	}
	scr.w = W;
	wm_pin(&(struct desk_dock_item){0});
	wm_redraw_all();
	free(rest);
	shape = (struct desk_shape){.count = 2, .rects = {{20, 30, 100, 200}, {140, 30, 200, 200}}};
	wm_shape(app, &shape);
	CHECK(pix[dock_top] == C_WHITE, "first guest window hides Dock");
	shape.count = 0;
	wm_shape(app, &shape);
	CHECK(pix[dock_top] == C_BLACK, "windowless guest leaves Dock visible");
	shape.count = 2;
	wm_shape(app, &shape);
	CHECK(pix[dock_top] == C_WHITE, "opening a document hides Dock without changing focus");
	wm_key(50, 1, 0, DESK_MOD_META, ++t);
	CHECK(app->minimized && wm_front() != app, "Command-M releases focus");
	for (int j = 0; j < 10; j++) {
		wm_tick(t += 21);
		if (j == 4) shot(dir, "10-minimizing");
		check_consistent("minimize");
	}
	CHECK(pix[dock_top] == C_BLACK, "minimizing last window shows Dock");
	/* Change every hidden guest pixel, including the gap between windows.
	 * Neither the Dock nor Overview should sample those pixels. */
	uint8_t *snapshot = malloc(W * H);
	memcpy(snapshot, pix, W * H);
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++)
			if (!rect_contains(app->rects[0], x, y) && !rect_contains(app->rects[1], x, y))
				guest[y * W + x] = C_BLUE;
	wm_redraw_all();
	CHECK(!memcmp(snapshot, pix, W * H), "Dock masks hidden guest desktop");
	wm_key(67, 1, 0, 0, ++t);
	for (int k = 0; k < 9; k++) wm_tick(t += 27);
	memcpy(snapshot, pix, W * H);
	memset(guest, C_RED, W * H);
	wm_redraw_all();
	CHECK(!memcmp(snapshot, pix, W * H), "Overview masks hidden guest desktop");
	memset(guest, C_BLUE, W * H);
	wm_damage(app, rect_make(0, 0, W, H));
	CHECK(memcmp(snapshot, pix, W * H), "visible windows update in Overview");
	check_consistent("Overview card damage");
	submitted = 0;
	wm_damage(app, rect_make(105, 50, 20, 10));
	CHECK(!submitted, "damage in a gap between guest windows skips Overview");
	memcpy(snapshot, pix, W * H);
	for (int y = 52; y < 62; y++) memset(guest + y * W + 36, C_RED, 12);
	submitted = 0;
	wm_damage(app, rect_make(36, 52, 12, 10));
	printf("Overview: %u pixels for 12x10 guest damage\n", submitted);
	CHECK(submitted && submitted <= 120 && memcmp(snapshot, pix, W * H),
	      "small guest damage updates only matching preview pixels");
	memcpy(snapshot, pix, W * H);
	wm_damage(app, rect_make(0, 0, W, H));
	CHECK(!memcmp(snapshot, pix, W * H), "partial preview refresh matches full resampling");
	memset(guest, C_RED, W * H);
	wm_key(1, 1, 0, 0, ++t);
	for (int k = 0; k < 9; k++) wm_tick(t += 27);
	free(snapshot);
	/* The red guest thumbnail is on the right, immediately before Trash. */
	int thumb = W - 1;
	while (thumb >= 0 && pix[(H-22)*W+thumb] != C_RED) thumb--;
	CHECK(thumb >= W/2, "minimized guest has a thumbnail");
	if (thumb >= 0) {
		move_to(thumb - 5, H-22, &t);
		wm_button(0, 1, ++t);
		CHECK(app->minimized && wm_timeout(t) <= 450, "press defers activation");
		wm_tick(t += 450);
		shot(dir, "11-dock-menu");
		wm_button(0, 0, ++t);
		CHECK(app->minimized, "holding a thumbnail leaves it minimized");
		check_consistent("sticky Dock menu");
		wm_key(1, 1, 0, 0, ++t);
		check_consistent("Escape closes Dock menu");
		wm_button(0, 1, ++t);
		move_to(thumb - 5, H-95, &t);
		wm_button(0, 0, ++t);
		CHECK(app->minimized, "dragging off cancels a quick click");
		move_to(thumb - 5, H-22, &t);
		wm_button(0, 1, ++t);
		wm_button(0, 0, ++t);
		CHECK(!app->minimized && wm_front() == app, "thumbnail restores guest");
		for (int j = 0; j < 10; j++) {
			wm_tick(t += 21);
			check_consistent("restore");
		}
	}
	CHECK(pix[dock_top] == C_WHITE, "restoring a guest hides Dock under stationary pointer");
	wm_key(88, 1, 0, 0, ++t);
	CHECK(pix[dock_top] == C_BLACK, "F12 keeps Dock visible with windows open");
	/* Keep one-pixel details all the way to the last row of the large
	 * icon. A transparent pixel in the pattern must show the Dock. */
	move_to(20, 40, &t);
	scr.w = 640;
	scr.h = 480;
	wm_redraw_all();
	struct desk_dock_item pin = {.name = "Fine detail"};
	memset(pin.mask, 255, sizeof pin.mask);
	for (int k = 0; k < 32*32; k++)
		pin.pixels[k] = (k & 1) ? C_WHITE : C_BLACK;
	pin.mask[127] &= ~1;
	wm_pin(&pin);
	int border = scr.w/2;
	while (border > 0 && pix[(scr.h-47)*W+border-1] == C_BLACK) border--;
	int px = border + 5 + 4*42 + 21 - 16;	/* the first pin, after the four fixed tiles */
	uint8_t *row = pix + (scr.h-8)*W + px;
	CHECK(row[0] == C_BLACK && row[1] == C_WHITE && row[30] == C_BLACK &&
	      row[31] == C_GRAY2, "large Dock icon detail and mask");
	submitted = 0;
	move_to(px+16, scr.h-20, &t);
	printf("Dock entry: %u pixels submitted\n", submitted);
	CHECK(submitted < scr.w * 16, "pointer entry repaints only the hovered tile and label");
	CHECK(!memcmp(visible, scr.pix, sizeof visible), "hover presents all damage");
	CHECK(row[1] != C_WHITE && row[1] != C_BLACK, "smooth Dock enlargement");
	check_dock_name(px+16, 3, pin.name);
	check_consistent("hover enlarged Dock icon");
	submitted = 0;
	move_to(px+16-42, scr.h-20, &t);
	printf("Dock crossing: %u pixels submitted\n", submitted);
	CHECK(submitted < scr.w * 20, "crossing to the next tile repaints only two slots and labels");
	CHECK(row[1] == C_WHITE, "crossing restores the old tile");
	CHECK(!memcmp(visible, scr.pix, sizeof visible), "crossing presents all damage");
	check_consistent("crossing Dock tiles");
	move_to(px+16, scr.h-20, &t);
	wm_pin(&(struct desk_dock_item){0});
	strcpy(pin.name, "Updated");
	wm_pin(&pin);
	check_dock_name(px+16, 3, pin.name);
	move_to(20, 40, &t);
	CHECK(row[1] == C_WHITE, "hover restores original Dock pixels");
	wm_pin(&(struct desk_dock_item){0});
	scr.w = W;
	scr.h = H;
	wm_redraw_all();
	/* The Dock is centered. Finder is the leftmost tile, Trash the
	 * rightmost. Measure the border so other running apps do not matter. */
	int left = W/2;
	while (left > 0 && pix[(H-47)*W+left-1] == C_BLACK) left--;
	move_to(left+26, H-25, &t);
	nev = 0;
	wm_button(0, 1, ++t);
	wm_button(0, 0, ++t);
	CHECK(count_ev(desk, DESK_EV_MENU, F_HD, -1) == 1, "Finder tile opens native Everything");
	wm_button(0, 1, ++t);
	wm_tick(t += 450);
	shot(dir, "12-finder-menu");
	nev = 0;
	move_to(left+26, H-90, &t);
	wm_button(0, 0, ++t);
	for (int j = 0; j < 4; j++) wm_tick(t += 42);
	CHECK(count_ev(desk, DESK_EV_MENU, F_DOWNLOADS, -1) == 1, "hold and drag to Downloads");
	move_to(W-left-26, H-25, &t);
	wm_button(1, 1, ++t);
	wm_button(1, 0, ++t);
	move_to(W-left-26, H-106, &t);
	wm_button(0, 1, ++t);
	wm_button(0, 0, ++t);
	for (int j = 0; j < 4; j++) wm_tick(t += 42);
	CHECK(count_ev(desk, DESK_EV_DOCK, DESK_DOCK_TRASH, 0) == 1, "right-click then Open Trash");
	check_consistent("after Dock commands");
	/* The last command on Trash changes the hiding mode. Keep the
	 * menu usable while the pointer moves off a temporarily shown Dock. */
	for (int k = 0; k < 2; k++) {
		move_to(W-left-26, H-1, &t);
		wm_button(1, 1, ++t);
		wm_button(1, 0, ++t);
		move_to(W-left-26, H-58, &t);
		wm_button(0, 1, ++t);
		wm_button(0, 0, ++t);
		for (int j = 0; j < 4; j++) wm_tick(t += 42);
		move_to(20, 40, &t);
		CHECK(pix[dock_top] == (k ? C_BLACK : C_WHITE), "Dock menu toggles visibility");
		check_consistent("Dock menu changes hiding mode");
	}
	test_dock_expedition(dir, guest, left, &t);
	/* Only six rows fit above the Dock. Keep the final commands, with
	 * arrows on the same rows throughout both pages. */
	move_to(10, 40, &t);
	scr.h = 176;
	wm_redraw_all();
	move_to(left+26, scr.h-25, &t);
	wm_button(1, 1, ++t);
	wm_button(1, 0, ++t);
	move_to(left+26, scr.h-58, &t);
	wm_button(0, 1, ++t);
	wm_button(0, 0, ++t);
	move_to(left+26, scr.h-106, &t);
	wm_button(0, 1, ++t);
	wm_button(0, 0, ++t);
	for (int j = 0; j < 4; j++) wm_tick(t += 42);
	CHECK(count_ev(desk, DESK_EV_MENU, F_DOWNLOADS, -1) == 2, "short screen pages the Dock menu");
	check_consistent("paged Dock menu dismissed");
	scr.h = H;
	wm_redraw_all();
	/* Hold over the Dock Trash. A little hand movement must not reset
	 * the countdown, and neither flash should release the source. */
	move_to(W-50, 50, &t);
	wm_button(0, 1, ++t);
	nev = 0;
	move_to(W-left-26, H-25, &t);
	int pulse[] = {DESK_DRAG_OVER, DESK_DRAG_RAISE, DESK_DRAG_BLINK,
	               DESK_DRAG_OVER, DESK_DRAG_BLINK, DESK_DRAG_OVER, DESK_DRAG_OPEN};
	for (int k = 0; k < 7; k++) {
		if (k == 3) move_to(W-left-25, H-25, &t);
		wm_tick(t += 260);
		CHECK(nev == k+1 && evlog[k].w == desk && evlog[k].kind == DESK_EV_MOUSE_MOVE &&
		      evlog[k].code == pulse[k] && evlog[k].value == DESK_DROP_TRASH,
		      "Trash hover phase %d", k);
		int dark = k != 2 && k != 4 && k != 6;
		if (k == 1 || k == 2) shot(dir, dark ? "trash-lit" : "trash-dim");
		CHECK((pix[(H-27)*W + W-left-34] == C_BLACK) == dark, "Trash pulse %d", k);
		check_consistent("Trash flashing");
	}
	CHECK(desk->button_down, "spring-open keeps the original drag");
	wm_key(1, 1, 0, 0, ++t);
	wm_button(0, 0, ++t);
	CHECK(count_ev(desk, DESK_EV_MOUSE_UP, 0, 0) == 1, "cancel sends no drop destination");
	check_consistent("cancel Trash drag");
	move_to(20, 40, &t);
	wm_key(32, 1, 0, DESK_MOD_META | DESK_MOD_ALT, ++t);
	check_consistent("auto-hide");
	CHECK(pix[dock_top] == C_WHITE, "Command-Option-D enables automatic hiding");
	move_to(10, H-1, &t);	/* off the tiles, as above */
	check_consistent("edge reveal");
	CHECK(pix[dock_top] == C_BLACK, "bottom edge reveals Dock");
	move_to(20, 40, &t);
	CHECK(pix[dock_top] == C_WHITE, "leaving the Dock hides it");
	move_to(W-50, 50, &t);
	wm_button(0, 1, ++t);
	move_to(W/2, H-3, &t);
	CHECK(pix[dock_top] == C_WHITE, "desktop focus keeps Dock hidden with a window open");
	move_to(W/2, H-1, &t);
	CHECK(pix[dock_top] == C_BLACK, "two-pixel drag to bottom edge reveals Dock");
	wm_key(1, 1, 0, 0, ++t);
	wm_button(0, 0, ++t);
	move_to(20, 40, &t);
	wm_select(app);
	/* A guest with no document windows still owns a menu. It should
	 * produce exactly the same overview as a closed guest. */
	wm_key(67, 1, 0, 0, ++t);
	shape.count = 0;
	wm_shape(app, &shape);
	uint8_t *empty_overview = malloc(W * H);
	memcpy(empty_overview, pix, W * H);
	wm_destroy(app);
	/* An empty Space gains a remove button in the rail when the last
	 * process exits. Everything below the rail stays exactly the same. */
	int rail = H/7+32;
	CHECK(!memcmp(empty_overview+W*rail, pix+W*rail, W*(H-rail)), "no stale card for a windowless Mac");
	wm_key(1, 1, 0, 0, ++t);
	/* Isolate two Finder windows and one terminal on an otherwise empty
	 * Space. F9 animates without allocating another screen buffer. */
	wm_key(5, 1, 0, DESK_MOD_CTRL, ++t);
	wm_effects = 0;
	int finder_flags = DESK_WF_ZOOM | DESK_WF_GROW | DESK_WF_FINDER;
	Win *home = wm_create(400, 240, 50, 80, "Home", finder_flags, guest, W, NULL, WK_CLIENT);
	Win *docs = wm_create(400, 240, 80, 120, "Documents", finder_flags, guest, W, NULL, WK_CLIENT);
	Win *term = wm_create(480, 250, 140, 180, "Terminal", DESK_WF_TERMINAL, guest, W, NULL, WK_CLIENT);
	wm_space_outline = 1;
	move_to(0, 0, &t);
	wm_key(67, 1, 0, 0, ++t);
	wm_tick(t += 27);
	check_consistent("overlapping outline edges");
	wm_key(1,1,0,0,++t);
	wm_tick(t += 27);
	check_consistent("reversing outline animation");
	wm_tick(t += 27);
	wm_mission = (MissionSettings){MISSION_INSTANT,26,0};
	wm_key(67,1,0,0,++t);
	memcpy(empty_overview,pix,W*H);
	guest[0] ^= 0xff;
	wm_redraw_all();
	CHECK(memcmp(empty_overview,pix,W*H), "cache off reads the latest client pixels");
	guest[0] ^= 0xff;
	wm_key(1,1,0,0,++t);
	CHECK(pix[19*W+15] == C_BLACK, "instant mode overrides automatic outlines");
	wm_mission = MISSION_DEFAULTS;
	wm_space_outline = 0;
	wm_effects = 1;
	/* Late frames skip ahead: the transition still ends after its length
	 * (8 x 26 ms), and closing again returns to the desktop. */
	wm_key(67, 1, 0, 0, ++t);
	int late_ticks = 0;
	while (wm_timeout(t) <= 26 && late_ticks < 20) {
		wm_tick(t += 90);
		late_ticks++;
	}
	CHECK(late_ticks <= 3, "late ticks finish the opening on time (%d ticks)", late_ticks);
	check_consistent("overview after late frames");
	wm_key(1, 1, 0, 0, ++t);
	for (int k = 0; k < 20; k++) wm_tick(t += 30);
	check_consistent("overview closed after late frames");
	wm_key(67, 1, 0, 0, ++t);
	memcpy(empty_overview,pix,W*H);
	unsigned transition_pixels = 0;
	for (int k = 0; k < 9; k++) {
		CHECK(k >= 7 || wm_timeout(t) <= 26, "overview redraw scheduled");
		submitted = 0;
		wm_tick(t += 27);
		transition_pixels += submitted;
		check_consistent("overview animation");
	}
	printf("Overview: %u pixels for opening ticks\n", transition_pixels);
	CHECK(transition_pixels < 5*W*H, "animation skips the unchanged background");
	CHECK(memcmp(empty_overview,pix,W*H), "overview spreads windows apart");
	CHECK(pix[19*W+15] != C_BLACK, "overview hides the menu bar separator");
	shot(dir,"13-overview");
	memcpy(empty_overview,pix,W*H);
	/* A client may write its next frame before sending damage. */
	uint8_t saved_pixel = guest[0];
	guest[0] ^= 0xff;
	wm_redraw_all();
	CHECK(!memcmp(empty_overview,pix,W*H), "clean cards and miniatures reuse cached pixels");
	guest[0] = saved_pixel;
	submitted = 0;
	wm_key(15, 1, 0, 0, ++t);
	printf("Overview: %u pixels for keyboard focus\n",submitted);
	CHECK(submitted && submitted < 10000, "keyboard focus repaints only the preview border");
	check_consistent("overview focus ring");
	move_to(1, 1, &t);
	move_to(0, 0, &t);
	int saved_bits = gfx_screen_bits;
	scr.w = 512;
	scr.h = 342;
	gfx_screen_bits = 1;
	wm_redraw_all();
	shot(dir,"14-compact-overview");
	check_consistent("compact overview");
	scr.w = W;
	scr.h = H;
	gfx_screen_bits = saved_bits;
	wm_redraw_all();
	move_to(200, 345, &t);
	wm_button(0, 1, ++t);
	move_to(312, 60, &t);
	check_consistent("dragging preview onto Space 2");
	wm_button(0, 0, ++t);
	CHECK(term->space == 1 && home->space == 3 && docs->space == 3 && wm_front() == docs,
	      "move only the dragged preview and reactivate the next window");
	check_consistent("overview after moving preview");
	wm_key(15, 1, 0, 0, ++t);
	wm_key(15, 1, 0, 0, ++t);
	wm_key(28, 1, 0, 0, ++t);
	for (int k = 0; k < 9; k++) wm_tick(t += 27);
	CHECK(wm_front() == home, "keyboard selection in Finder group");
	CHECK(pix[19*W+15] == C_BLACK, "menu bar returns after overview");
	wm_key(67, 1, 0, 0, ++t);
	for (int k = 0; k < 9; k++) wm_tick(t += 27);
	move_to(605, 340, &t);
	wm_button(0, 1, ++t);
	wm_button(0, 0, ++t);
	wm_destroy(docs);
	for (int k = 0; k < 9; k++) wm_tick(t += 27);
	CHECK(wm_front() == home, "selected preview closed during transition");
	check_consistent("return after client exit");
	wm_key(67, 1, 0, 0, ++t);
	for (int k = 0; k < 9; k++) wm_tick(t += 27);
	move_to(313, 60, &t);
	wm_button(0, 1, ++t);
	wm_button(0, 0, ++t);
	for (int k = 0; k < 9; k++) {
		wm_tick(t += 27);
		check_consistent("expanding Space 2");
	}
	CHECK(wm_front() == term, "Space preview activates its front window");
	/* Low-overhead F9 moves high-contrast outlines and draws content
	 * only at rest. A forced repaint must reproduce every moving edge. */
	wm_effects = 0;
	wm_space_outline = 1;
	move_to(0,0,&t);
	wm_key(67,1,0,0,++t);
	memcpy(empty_overview,pix,W*H);
	submitted = 0;
	wm_tick(t += 27);
	printf("Overview: %u pixels for an outline tick\n", submitted);
	CHECK(submitted && submitted < W*H/10 && memcmp(empty_overview,pix,W*H),
	      "low-overhead overview advances just the box edges");
	check_consistent("opening overview outlines");
	wm_tick(t += 27);
	check_consistent("second overview outline tick");
	wm_tick(t += 27);
	check_consistent("settled low-overhead overview");
	move_to(W/2,H/2,&t);
	wm_button(0,1,++t);
	move_to(W/2+56,H/2,&t);
	CHECK(pix[(H/2-24)*W+W/2+56] == C_BLACK &&
	      pix[(H/2-23)*W+W/2+56] == C_WHITE, "drag preview uses contrasting outlines");
	move_to(W/2+80,H/2+10,&t);
	check_consistent("moving drag outline");
	wm_button(0,0,++t);
	wm_key(1,1,0,0,++t);
	wm_tick(t += 27);
	check_consistent("closing overview outline");
	wm_tick(t += 27);
	check_consistent("moving closing outline");
	wm_tick(t += 27);
	CHECK(pix[19*W+15] == C_BLACK, "outline transition restores desktop");
	wm_key(67,1,0,0,++t);
	wm_tick(t += 27);
	wm_tick(t += 200);
	press_at(110,60,&t);
	wm_tick(t += 27);
	check_consistent("expanding Space outline");
	wm_tick(t += 27);
	check_consistent("moving Space outline");
	wm_tick(t += 27);
	CHECK(wm_front() != term, "outline switches away from the terminal Space");
	wm_key(3,1,0,DESK_MOD_CTRL,++t);
	wm_space_outline = 0;
	wm_destroy(term);
	wm_destroy(home);
	test_mac_spaces(dir, guest, desk, &t);
	wm_key(2, 1, 0, DESK_MOD_CTRL, ++t);
	wm_destroy(desk);
	free(empty_overview);
	free(guest);
	free(deskbuf);

	/* poll cost on this host, for the record */
	uint32_t t0 = plat_now_us();
	for (int i = 0; i < 100; i++) {
		gfx_fill(&ms, rect_make(0, 20 + (i % 200), MW, 1), (uint8_t)i);
		mac->next_poll = 0;
		wm_tick(t += 100);
	}
	printf("poll: %u polls, %u us average (host)\n", mac->polls, mac->poll_us / mac->polls);
	(void)t0;
	test_minimise_start(&t);
	test_bluebox_wait(dir, &t);
	printf("%s (%d failures)\n", fails ? "FAILED" : "ok", fails);
	return fails != 0;
}
