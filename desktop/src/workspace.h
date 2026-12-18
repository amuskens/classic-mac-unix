/* Included by wm.c. Finder owns the launch entries and resolves their
 * names. All thumbnail reads stay inside the server-sized client buffers. */
#define SPACES 4
#define PINS 12
static struct desk_apple_item pinned[PINS];
static int npins, overview, reveal, hover = -1;
static void paint(Rect r);
static void update_cursor_visibility(void);

static Win *desktop_window(void)
{
	for (int i = 0; i < wm_nwins; i++)
		if (wm_wins[i]->flags & DESK_WF_DESKTOP)
			return wm_wins[i];
	return NULL;
}
static int show_dock(void)
{
	Win *f = wm_front();
	return desktop_window() && !overview && !starting() && (reveal || (f && (f->flags & DESK_WF_FINDER)));
}
static Rect dock_area(void) { return rect_make(0, wm_screen->h - 66, wm_screen->w, 66); }
void wm_pin(const struct desk_apple_item *item)
{
	if (!item->name[0])
		npins = 0;
	else if (npins < PINS)
		pinned[npins++] = *item;
	paint(dock_area());
}
typedef struct {
	Win *win;
	int pin;
	const char *name;
} Tile;
static int tiles(Tile *list)
{
	int n = 0, limit = (wm_screen->w - 20) / 42;
	list[n++] = (Tile){desktop_window(), -1, "Finder"};
	list[n++] = (Tile){NULL, -1, "Window Overview"};
	for (int j = 0; j < npins && n < limit; j++)
		list[n++] = (Tile){NULL, j, pinned[j].name};
	Win *order[MAX_WINDOWS];
	int count = wm_switch_order(order, MAX_WINDOWS, NULL);
	for (int i = 0; i < count && n < limit; i++) {
		Win *w = order[i];
		if (w->flags & DESK_WF_FINDER)
			continue;
		int j = 2;
		for (; j < n; j++)
			if (!list[j].win && !strcmp(list[j].name, w->title)) {
				list[j].win = w;
				break;
			}
		if (j == n)
			list[n++] = (Tile){w, -1, w->title};
	}
	return n;
}
static Rect dock_box(int n)
{
	return rect_make((wm_screen->w - n * 42) / 2 - 5, wm_screen->h - 47, n * 42 + 10, 47);
}
static int dock_hit(int x, int y)
{
	if (!show_dock())
		return -1;
	Tile list[MAX_WINDOWS + PINS + 2];
	int n = tiles(list);
	Rect r = dock_box(n);
	r.x0 += 5;
	r.x1 -= 5;
	return rect_contains(r, x, y) ? (x - r.x0) / 42 : -1;
}
static void draw_dock(Rect clip)
{
	Surface *s = wm_screen;
	Tile list[MAX_WINDOWS + PINS + 2];
	int n = tiles(list);
	Rect r = dock_box(n);
	gfx_set_clip(s, clip);
	int mono = gfx_screen_bits == 1;
	gfx_fill(s, r, mono ? C_WHITE : C_GRAY2);
	gfx_frame(s, r, C_BLACK);
	gfx_frame(s, rect_inset(r, 1), C_WHITE);
	for (int j = 0; j < n; j++) {
		int x = r.x0 + 10 + j * 42, y = r.y0 + 5;
		Tile *a = list + j;
		if (hover == j) {
			int tw = gfx_text_width(a->name, 1) + 12, tx = x + 16 - tw / 2;
			if (tx + tw > s->w)
				tx = s->w - tw;
			if (tx < 0)
				tx = 0;
			Rect tip = rect_make(tx, y - 23, tw, 18);
			gfx_fill(s, tip, C_WHITE);
			gfx_frame(s, tip, C_BLACK);
			gfx_text(s, tx + 6, y - 10, a->name, C_BLACK, 1);
			y -= 3;
		}
		if (a->pin >= 0) {
			const struct desk_apple_item *icon = pinned + a->pin;
			for (int k = 0; k < 256; k++)
				if (icon->mask[k / 8] & (128 >> (k % 8)))
					gfx_fill(s, rect_make(x + k % 16 * 2, y + k / 16 * 2, 2, 2),
						 icon->pixels[k]);
		} else if (j == 1) {
			for (int i = 0; i < 4; i++) {
				Rect b = rect_make(x + (i % 2) * 16, y + (i / 2) * 16, 15, 15);
				gfx_fill(s, b, i == space ? (mono ? C_BLACK : C_BLUE) : C_WHITE);
				gfx_frame(s, b, C_BLACK);
			}
		} else if (!j) {
			Rect face = rect_make(x + 1, y + 1, 30, 30);
			gfx_fill(s, face, mono ? C_WHITE : C_FACE2);
			gfx_fill(s, rect_make(x + 16, y + 1, 15, 30), C_WHITE);
			gfx_frame(s, face, C_BLACK);
			gfx_vline(s, x + 9, y + 8, y + 13, C_BLACK);
			gfx_vline(s, x + 23, y + 8, y + 13, C_BLACK);
			gfx_line(s, x + 17, y + 2, x + 14, y + 18, C_BLACK);
			gfx_hline(s, x + 14, x + 18, y + 18, C_BLACK);
			gfx_vline(s, x + 17, y + 18, y + 30, C_BLACK);
			gfx_hline(s, x + 10, x + 23, y + 24, C_BLACK);
			gfx_line(s, x + 7, y + 21, x + 10, y + 24, C_BLACK);
			gfx_line(s, x + 22, y + 24, x + 25, y + 21, C_BLACK);
		} else if (!strcmp(a->name, "Clock")) {
			for (int i = -13; i <= 13; i++) {
				int half = 0;
				while ((half + 1) * (half + 1) + i * i < 196)
					half++;
				gfx_hline(s, x + 16 - half, x + 17 + half, y + 16 + i, C_WHITE);
			}
			gfx_circle(s, x + 16, y + 16, 14, C_BLACK);
			gfx_line(s, x + 16, y + 16, x + 10, y + 12, C_BLACK);
			gfx_line(s, x + 16, y + 16, x + 22, y + 7, C_BLACK);
			gfx_line(s, x + 16, y + 16, x + 20, y + 26, C_RED);
		} else if (!strcmp(a->name, "Mac OS")) {
			gfx_fill(s, rect_make(x + 4, y, 24, 29), C_GRAY1);
			gfx_frame(s, rect_make(x + 4, y, 24, 29), C_BLACK);
			gfx_fill(s, rect_make(x + 7, y + 3, 18, 16), C_BLACK);
			gfx_picture(s, x + 10, y + 4, emblem, EMBLEM_H, "kabc",
				    (uint8_t[]){C_BLACK, C_FACE1, C_FACE2, C_FACE3});
			gfx_hline(s, x + 16, x + 25, y + 23, C_BLACK);
			gfx_fill(s, rect_make(x + 6, y + 29, 20, 3), C_GRAY5);
		} else {
			Rect b = rect_make(x, y + 2, 32, 27);
			gfx_fill(s, b, j ? C_WHITE : C_FACE2);
			gfx_frame(s, b, C_BLACK);
			gfx_fill(s, rect_make(x + 1, y + 3, 30, 5), j ? C_BLUE : C_FACE3);
			gfx_text_n(s, x + 5, y + 22, a->name, strlen(a->name) > 2 ? 2 : strlen(a->name),
				   C_BLACK, 1);
		}
		if (a->win)
			gfx_fill(s, rect_make(x + 13, r.y1 - 7, 6, 4),
				 a->win == wm_front() ? C_BLUE : C_BLACK);
	}
}
static Rect space_box(int j)
{
	int w = (wm_screen->w - 24) / SPACES;
	return rect_make(14 + j * w, 34, w - 6, 32);
}
static Rect card(int i, int n)
{
	int cols = 1;
	while (cols * cols < n)
		cols++;
	int rows = (n + cols - 1) / cols;
	int w = (wm_screen->w - 20) / cols, h = (wm_screen->h - 88) / rows;
	return rect_make(12 + i % cols * w, 78 + i / cols * h, w - 5, h - 5);
}
static int overview_list(Win **out)
{
	int n = 0;
	for (int j = 0; j < wm_nwins; j++) {
		Win *w = wm_wins[j];
		if (!w->phase && !(w->flags & DESK_WF_DESKTOP) &&
		    (!(w->flags & DESK_WF_APP) || w->nrects))
			out[n++] = w;
	}
	return n;
}
static void draw_overview(Rect clip)
{
	Surface *s = wm_screen;
	gfx_set_clip(s, clip);
	gfx_fill(s, clip, C_HILITE);
	for (int j = 0; j < SPACES; j++) {
		Rect b = space_box(j);
		char label[] = "Space 1";
		label[6] += j;
		if (gfx_screen_bits <= 4) {
			gfx_fill(s, b, space == j ? C_BLACK : C_WHITE);
			gfx_frame(s, rect_inset(b, 2), space == j ? C_WHITE : C_BLACK);
		} else
			gfx_fill(s, b, space == j ? C_FACE1 : C_GRAY2);
		gfx_frame(s, b, C_BLACK);
		gfx_text(s, b.x0 + 10, b.y0 + 20, label, gfx_screen_bits <= 4 && space == j ? C_WHITE : C_BLACK, 1);
	}
	Win *list[MAX_WINDOWS];
	int n = overview_list(list);
	for (int j = 0; j < n; j++) {
		Win *w = list[j];
		Rect b = card(j, n);
		if (rect_empty(rect_isect(clip, b)))
			continue;
		gfx_fill(s, b, C_WHITE);
		gfx_frame(s, b, C_BLACK);
		gfx_set_clip(s, rect_isect(clip, rect_inset(b, 2)));
		char title[DESK_TITLE_LEN + 16];
		snprintf(title, sizeof title, "%d  %s", w->space + 1, w->title);
		gfx_text(s, b.x0 + 6, b.y0 + 14, title, C_BLACK, 1);
		Rect dest = rect_inset(b, 5);
		dest.y0 += 15;
		int width = dest.x1 - dest.x0, height = dest.y1 - dest.y0;
		if (!w->buf || width <= 0 || height <= 0) {
			gfx_set_clip(s, clip);
			continue;
		}
		if (width * w->bh > height * w->bw) {
			int fit = height * w->bw / w->bh;
			dest.x0 += (width - fit) / 2;
			dest.x1 = dest.x0 + (width = fit);
		} else {
			int fit = width * w->bh / w->bw;
			dest.y0 += (height - fit) / 2;
			dest.y1 = dest.y0 + (height = fit);
		}
		Rect part = rect_isect(dest, clip);
		for (int y = part.y0; y < part.y1; y++) {
			int v = (y - dest.y0) * w->bh / height;
			const uint8_t *row = w->buf + v * w->stride;
			for (int x = part.x0; x < part.x1; x++) {
				int u = (x - dest.x0) * w->bw / width;
				uint8_t pixel;
				if (w->flags & (DESK_WF_RGB16 | DESK_WF_RGB32)) {
					uint32_t c = direct_pixel(w, row, u);
					pixel = indexed_color(c);
				} else
					pixel = w->lut[row[u]];
				s->pix[y * s->stride + x] = pixel;
			}
		}
		gfx_set_clip(s, clip);
	}
}
static int workspace_overlay(int x, int y) { return overview || dock_hit(x, y) >= 0; }
