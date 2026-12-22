/*
 * test_preview.c - host test of Preview's viewer (preview.h) without a
 * desktop: test_preview PICS [SHOTS]. Opens pictures from desktop/tests/pics,
 * drives the viewer with events and checks what it draws.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "preview.h"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

enum { SW = 640, SH = 480 };
static uint8_t pix[SW * SH];
static const char *shots;

static void shot(const Preview *p, const char *name)
{
	if (!shots) return;
	char path[1024];
	snprintf(path, sizeof path, "%s/preview-%s.ppm", shots, name);
	FILE *f = fopen(path, "wb");
	if (!f) return;
	fprintf(f, "P6\n%d %d\n255\n", p->w, p->h);
	for (int y = 0; y < p->h; y++)
		for (int x = 0; x < p->w; x++) fwrite(desk_palette[pix[y * SW + x]], 1, 3, f);
	fclose(f);
}

static int send(Preview *p, Surface *s, int kind, int x, int y, int code, int mods, int value)
{
	struct desk_event e = { .kind = kind, .x = x, .y = y, .code = code, .mods = mods, .value = value };
	Rect damage;
	int flags = pv_event(p, s, &e, &damage);
	if (flags & PV_RELOAD) {
		pv_load(p);
		pv_resize(p, p->w, p->h);
	}
	return flags;
}

static void click(Preview *p, Surface *s, int x, int y)
{
	send(p, s, DESK_EV_MOUSE_DOWN, x, y, 0, 0, 0);
	send(p, s, DESK_EV_MOUSE_UP, x, y, 0, 0, 0);
	pv_draw(p, s);
}

int main(int argc, char **argv)
{
	if (argc < 2) return 2;
	shots = argc > 2 ? argv[2] : NULL;
	palette_init();
	char path[1024];
	snprintf(path, sizeof path, "%s/smooth.420.jpg", argv[1]);
	CHECK(preview_file_kind(path, NULL) == PV_PICTURE, "kind of %s", path);
	CHECK(!strcmp(preview_kind_name(path, NULL), "JPEG picture"), "kind name");
	snprintf(path, sizeof path, "%s/../../Makefile", argv[1]);
	CHECK(preview_file_kind(path, NULL) == PV_NONE, "a Makefile is not a picture");

	snprintf(path, sizeof path, "%s/smooth.rgb.png", argv[1]);
	size_t size;
	const uint8_t *d = preview_map(path, &size);
	CHECK(d != NULL, "map %s", path);
	if (!d) return 1;
	Preview p;
	Surface s;
	pv_init(&p, d, size, "smooth.rgb.png", NULL, 1 << 20);
	CHECK(!pv_probe(&p) && p.full_w == 52 && p.full_h == 37, "probe: %dx%d", p.full_w, p.full_h);
	int w, h;
	pv_best_size(&p, SW, SH, &w, &h);
	CHECK(w == 340 && h == 150, "best size %dx%d", w, h);
	surface_init(&s, pix, w, h, SW);
	pv_resize(&p, w, h);
	CHECK(!pv_load(&p), "load: %s", p.message);
	pv_draw(&p, &s);
	shot(&p, "1-open");
	CHECK(p.zoom == PV_ZOOM_ONE && p.fit, "a small picture opens at its own size");
	/* The picture is centred: its black corner, and gray around it. */
	Rect a = rect_make(0, PV_TOOLBAR_H, w - PV_BAR, h - PV_TOOLBAR_H - PV_BAR);
	int ox = (a.x1 - 52) / 2, oy = a.y0 + (a.y1 - a.y0 - 37) / 2;
	CHECK(pix[oy * SW + ox] == C_BLACK && pix[(oy - 2) * SW + ox] == C_GRAY2, "centred picture");

	/* Zoom in three times with the + button: 150, 200, 300 per cent. */
	for (int i = 0; i < 3; i++) click(&p, &s, 40, 12);
	CHECK(p.zoom == 3072 && !p.fit, "zoom %d after three steps", p.zoom);
	shot(&p, "2-zoom-300");
	int mx = 52 * 3 - (a.x1 - a.x0), my = 37 * 3 - (a.y1 - a.y0);
	CHECK(mx < 0 && my > 0, "test geometry");
	/* Scroll down by the wheel and compare with a full redraw. */
	send(&p, &s, DESK_EV_SCROLL, 100, 80, 0, 0, 1);
	CHECK(p.sy == (my < 24 ? my : 24), "wheel: sy %d", p.sy);
	static uint8_t moved[SW * SH];
	memcpy(moved, pix, sizeof pix);
	pv_draw(&p, &s);
	CHECK(!memcmp(moved, pix, sizeof pix), "a scrolled window equals a redrawn one");
	/* Drag the picture back (panning). */
	send(&p, &s, DESK_EV_MOUSE_DOWN, 100, 60, 0, 0, 0);
	send(&p, &s, DESK_EV_MOUSE_MOVE, 100, 90, 0, 0, 0);
	send(&p, &s, DESK_EV_MOUSE_UP, 100, 90, 0, 0, 0);
	CHECK(p.sy == 0, "pan: sy %d", p.sy);
	/* A bigger window at 800%: both bars live; scroll sideways too. */
	surface_init(&s, pix, 400, 300, SW);
	pv_resize(&p, 400, 300);
	send(&p, &s, DESK_EV_KEY, 0, 0, 13, DESK_MOD_META, 1);	/* Command-= */
	send(&p, &s, DESK_EV_KEY, 0, 0, 13, DESK_MOD_META, 1);
	CHECK(p.zoom == 8192, "zoom %d", p.zoom);
	pv_draw(&p, &s);
	send(&p, &s, DESK_EV_KEY, 0, 0, 106, 0, 1);	/* Right */
	send(&p, &s, DESK_EV_KEY, 0, 0, 108, 0, 1);	/* Down */
	send(&p, &s, DESK_EV_SCROLL, 100, 80, 0, DESK_MOD_SHIFT, -1);
	send(&p, &s, DESK_EV_KEY, 0, 0, 109, 0, 1);	/* Page Down */
	memcpy(moved, pix, sizeof pix);
	pv_draw(&p, &s);
	CHECK(!memcmp(moved, pix, sizeof pix), "scrolling both ways equals a redraw");
	shot(&p, "3-zoom-800");
	/* The scroll box follows the pointer. */
	send(&p, &s, DESK_EV_KEY, 0, 0, 102, 0, 1);	/* Home */
	send(&p, &s, DESK_EV_MOUSE_DOWN, 400 - 8, PV_TOOLBAR_H + PV_BAR + 5, 0, 0, 0);
	send(&p, &s, DESK_EV_MOUSE_MOVE, 400 - 8, 300 - PV_BAR - 2, 0, 0, 0);
	send(&p, &s, DESK_EV_MOUSE_UP, 400 - 8, 300 - PV_BAR - 2, 0, 0, 0);
	CHECK(p.sy == 37 * 8 - (300 - PV_TOOLBAR_H - PV_BAR), "scroll box to the end: sy %d", p.sy);
	/* Fit, then turn: the window now fits 37 x 52. */
	send(&p, &s, DESK_EV_KEY, 0, 0, 10, DESK_MOD_META, 1);	/* Command-9 */
	CHECK(p.fit && p.zoom == PV_ZOOM_ONE && !p.sx && !p.sy, "fit");
	send(&p, &s, DESK_EV_KEY, 0, 0, 19, DESK_MOD_META, 1);	/* Command-R */
	CHECK(p.turn == 1, "turn");
	pv_draw(&p, &s);
	shot(&p, "4-turned");
	send(&p, &s, DESK_EV_KEY, 0, 0, 38, DESK_MOD_META, 1);	/* Command-L */
	CHECK(p.turn == 0, "turn back");
	/* Zooming far out uses a reduced copy. */
	for (int i = 0; i < 4; i++) send(&p, &s, DESK_EV_KEY, 0, 0, 12, DESK_MOD_META, 1);
	pv_draw(&p, &s);
	CHECK(p.zoom == 256 && p.small.px && p.small_k == 4, "zoomed out: %d, copy reduced by %d", p.zoom, p.small_k);
	pv_free(&p);

	/* A file that is no picture, and one that is damaged. */
	pv_init(&p, (const uint8_t *)"hello, world", 12, "hello.txt", NULL, 1 << 20);
	CHECK(p.kind == PV_NONE && p.message[0], "text is refused");
	surface_init(&s, pix, 300, 150, SW);
	pv_resize(&p, 300, 150);
	pv_draw(&p, &s);
	shot(&p, "5-refused");
	snprintf(path, sizeof path, "%s/smooth.none.tif", argv[1]);
	size_t whole;
	const uint8_t *tif = preview_map(path, &whole);
	static uint8_t cut[4096];
	if (tif) memcpy(cut, tif, 3000);
	pv_init(&p, cut, 3000, "cut.tif", NULL, 1 << 20);
	CHECK(!pv_probe(&p) && !pv_load(&p) && p.partial, "a cut-off picture shows what there is");
	pv_resize(&p, 300, 150);
	pv_draw(&p, &s);
	shot(&p, "6-damaged");
	pv_free(&p);

	/* Quick Look: fitted and centred in an area. */
	surface_init(&s, pix, 200, 100, SW);
	gfx_fill(&s, s.clip, C_WHITE);
	snprintf(path, sizeof path, "%s/smooth.rgb.png", argv[1]);
	CHECK(preview_render(path, NULL, &s, rect_make(10, 10, 30, 80)) == 1, "render");
	/* 52 x 37 into 30 x 80 is 30 x 21, from y = 10 + 29. */
	CHECK(pix[39 * SW + 10] == C_BLACK && pix[38 * SW + 10] == C_WHITE && pix[60 * SW + 10] == C_WHITE, "render placement");
	snprintf(path, sizeof path, "%s/../../Makefile", argv[1]);
	CHECK(preview_render(path, NULL, &s, rect_make(10, 10, 30, 80)) == 0, "render refuses a Makefile");
	printf("test_preview: %d failures\n", failures);
	return failures != 0;
}
