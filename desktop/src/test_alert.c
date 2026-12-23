/* The alert box (alert.h) without a server: layout, keys and clicks, and
 * drawing on 8-bit and 1-bit screens. Writes alert-*.ppm into DIR. */
#include "alert.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static uint8_t pix[ALERT_W * 400];

static void shot(const char *dir, const char *name, const Alert *a)
{
	char path[512];
	snprintf(path, sizeof path, "%s/alert-%s.ppm", dir, name);
	FILE *f = fopen(path, "wb");
	assert(f);
	fprintf(f, "P6\n%d %d\n255\n", a->W, a->H);
	for (int i = 0; i < a->W * a->H; i++)
		fwrite(desk_palette[pix[i]], 1, 3, f);
	fclose(f);
}

static int draw(Alert *a)
{
	Surface s;
	assert(a->W * a->H <= (int)sizeof pix);
	memset(pix, 0x55, sizeof pix);
	surface_init(&s, pix, a->W, a->H, a->W);
	alert_draw(&s, a);
	int red = 0;
	for (int i = 0; i < a->W * a->H; i++) {
		if (gfx_screen_bits == 1) assert(pix[i] == C_WHITE || pix[i] == C_BLACK);
		red += pix[i] == C_RED;
	}
	return red;
}

static int ev(Alert *a, int kind, int code, int x, int y)
{
	struct desk_event e = {.kind = kind, .code = code, .value = 1, .x = x, .y = y};
	return alert_event(a, &e);
}

int main(int argc, char **argv)
{
	const char *dir = argc > 1 ? argv[1] : ".";
	palette_init();
	Alert a = {.message = "\"Speedometer\" has unexpectedly quit.",
		   .detail = "Cause: system error 16 (floating point error) at 00826204.", .has_log = 1};
	alert_layout(&a, 0);
	assert(a.W == ALERT_W && a.H >= 16 + 32 + 18 + 20 + 14 && a.H < 140);
	UiControl c[2];
	assert(alert_controls(&a, c) == 2);
	assert(c[0].id == ALERT_LOG && c[1].id == ALERT_OK && (c[1].flags & UI_DEFAULT));
	assert(c[0].r.x1 + 8 <= c[1].r.x0 && c[1].r.x1 <= a.W - 16 && c[1].r.y1 <= a.H - 8);
	int text_end = alert_text(NULL, 64, 14, ALERT_W - 80, a.message, 1);
	assert(text_end < c[1].r.y0);
	/* colour: a red stop sign; 1-bit: black and white only */
	assert(draw(&a) > 50);
	shot(dir, "8bit", &a);
	gfx_screen_bits = 1;
	draw(&a);
	shot(dir, "1bit", &a);
	gfx_screen_bits = 8;
	/* Return, keypad Enter and Escape mean OK */
	assert(ev(&a, DESK_EV_KEY, 28, 0, 0) == ALERT_OK);
	assert(ev(&a, DESK_EV_KEY, 96, 0, 0) == ALERT_OK);
	assert(ev(&a, DESK_EV_KEY, 1, 0, 0) == ALERT_OK);
	/* a click on Show Log, then one that leaves OK before the release */
	int lx = (c[0].r.x0 + c[0].r.x1) / 2, ly = (c[0].r.y0 + c[0].r.y1) / 2;
	assert(ev(&a, DESK_EV_MOUSE_DOWN, 0, lx, ly) == -1);
	assert(ev(&a, DESK_EV_MOUSE_UP, 0, lx, ly) == ALERT_LOG);
	int ox = (c[1].r.x0 + c[1].r.x1) / 2, oy = (c[1].r.y0 + c[1].r.y1) / 2;
	assert(ev(&a, DESK_EV_MOUSE_DOWN, 0, ox, oy) == -1);
	ev(&a, DESK_EV_MOUSE_MOVE, 0, 5, 5);
	assert(ev(&a, DESK_EV_MOUSE_UP, 0, 5, 5) != ALERT_OK);
	assert(ev(&a, DESK_EV_MOUSE_DOWN, 0, ox, oy) == -1);
	assert(ev(&a, DESK_EV_MOUSE_UP, 0, ox, oy) == ALERT_OK);
	/* a long cause wraps and makes the box taller; no log: OK only */
	Alert b = {.message = "\"Photoshop\" has unexpectedly quit.",
		   .detail = "Cause: segmentation fault (SIGSEGV) in Mac code at 0001a2b4, address 00000000. "
			     "Its Mac has ended; what was not saved in it is lost. A_very_long_identifier_without_any_spaces_that_must_be_cut_somewhere_in_the_middle."};
	alert_layout(&b, 0);
	assert(b.H > a.H && alert_controls(&b, c) == 1 && c[0].id == ALERT_OK);
	draw(&b);
	shot(dir, "long", &b);
	puts("test_alert: ok");
	return 0;
}
