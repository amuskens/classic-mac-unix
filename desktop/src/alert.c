/*
 * alert.c - the desktop alert box (alert.h).
 */
#include "alert.h"

enum { M = 16, ICON = 32, TEXT_X = M + ICON + 16, BUTTON_H = 20, OK_W = 70, LOG_W = 86, GAP = 12 };

int alert_text(Surface *s, int x, int y, int width, const char *text, int bold)
{
	const char *p = text;
	while (*p) {
		/* one line: as many words as fit; a word wider than the line is cut */
		int n = 0;
		while (p[n] && p[n] != '\n') {
			int e = n;
			while (p[e] == ' ') e++;
			while (p[e] && p[e] != ' ' && p[e] != '\n') e++;
			if (gfx_text_width_n(p, e, bold) > width) {
				if (!n) {
					int hi = e;
					n = 1;
					while (hi - n > 1) {
						int mid = (hi + n) / 2;
						if (gfx_text_width_n(p, mid, bold) <= width) n = mid;
						else hi = mid;
					}
				}
				break;
			}
			n = e;
		}
		if (s) gfx_text_n(s, x, y + FONT_ASCENT + 2, p, n, C_BLACK, bold);
		y += FONT_HEIGHT;
		p += n;
		while (*p == ' ') p++;
		if (*p == '\n') p++;
	}
	return y;
}

static int text_bottom(const Alert *a, Surface *s)
{
	int width = a->W - TEXT_X - M;
	int y = alert_text(s, TEXT_X, M - 2, width, a->message, 1);
	if (a->detail && a->detail[0])
		y = alert_text(s, TEXT_X, y + 6, width, a->detail, 0);
	return y;
}

void alert_layout(Alert *a, int W)
{
	a->W = W > 0 ? W : ALERT_W;
	int y = text_bottom(a, NULL);
	if (y < M + ICON) y = M + ICON;
	a->H = y + 18 + BUTTON_H + 14;
}

int alert_controls(const Alert *a, UiControl *c)
{
	int n = 0, by = a->H - 14 - BUTTON_H, x = a->W - M - OK_W;
	if (a->has_log)
		c[n++] = (UiControl){ALERT_LOG, UI_BUTTON, rect_make(x - GAP - LOG_W, by, LOG_W, BUTTON_H), "Show Log"};
	c[n++] = (UiControl){ALERT_OK, UI_BUTTON, rect_make(x, by, OK_W, BUTTON_H), "OK", .flags = UI_DEFAULT};
	return n;
}

/* The stop sign: an octagon with a white rim and a raised hand */
static void stop_icon(Surface *s, int x, int y)
{
	uint8_t face = gfx_screen_bits > 1 ? C_RED : C_BLACK;
	for (int i = 0; i < ICON; i++) {
		int in = 9 - i > 0 ? 9 - i : i - 22 > 0 ? i - 22 : 0;
		gfx_hline(s, x + in, x + ICON - in, y + i, C_BLACK);
		int rim = 9 - (i - 2) > 0 ? 9 - (i - 2) : (i - 2) - 18 > 0 ? (i - 2) - 18 : 0;
		if (i >= 2 && i < ICON - 2) {
			gfx_hline(s, x + 2 + rim, x + ICON - 2 - rim, y + i, C_WHITE);
			if (i >= 3 && i < ICON - 3) {
				int r3 = 9 - (i - 3) > 0 ? 9 - (i - 3) : (i - 3) - 16 > 0 ? (i - 3) - 16 : 0;
				gfx_hline(s, x + 3 + r3, x + ICON - 3 - r3, y + i, face);
			}
		}
	}
	/* the hand, palm out */
	static const int finger[4][2] = {{10, 9}, {14, 7}, {18, 7}, {22, 9}};
	for (int f = 0; f < 4; f++)
		gfx_fill(s, rect_make(x + finger[f][0], y + finger[f][1], 3, 18 - finger[f][1]), C_WHITE);
	gfx_fill(s, rect_make(x + 10, y + 16, 15, 9), C_WHITE);
	for (int t = 0; t < 4; t++)
		gfx_fill(s, rect_make(x + 6 + t, y + 15 + t, 3, 3), C_WHITE);
}

void alert_draw(Surface *s, const Alert *a)
{
	Rect all = rect_make(0, 0, a->W, a->H);
	gfx_set_clip(s, all);
	gfx_fill(s, all, C_WHITE);
	stop_icon(s, M, M);
	text_bottom(a, s);
	UiControl c[2];
	ui_draw(s, &a->ui, c, alert_controls(a, c));
}

int alert_event(Alert *a, const struct desk_event *e)
{
	if (e->kind == DESK_EV_KEY && e->value == 1 && (e->code == 1 /* Escape */ || e->code == 96 /* keypad Enter */))
		return ALERT_OK;
	UiControl c[2];
	int r = ui_event(&a->ui, c, alert_controls(a, c), rect_make(0, 0, a->W, a->H), e);
	return r == ALERT_OK || r == ALERT_LOG || r == -1 ? r : 0;
}
