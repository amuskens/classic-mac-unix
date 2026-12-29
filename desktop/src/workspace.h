/* Included by wm.c. Finder owns the launch entries and resolves their
 * names. All thumbnail reads stay inside the server-sized client buffers. */
#define PINS 12
static struct desk_dock_item pinned[PINS];
static int npins, overview, reveal, hover = -1;
static int autohide = DOCK_OVERLAP, last_hiding = DOCK_OVERLAP;
static Rect dock_footprint;
static int dock_screen_width;
static void paint(Rect r);
static void paint_pair(Rect a, Rect b);
static void update_cursor_visibility(void);

static Win *desktop_window(void)
{
	for (int i = 0; i < wm_nwins; i++)
		if (wm_wins[i]->flags & DESK_WF_DESKTOP)
			return wm_wins[i];
	return NULL;
}
/* A Mac with several palettes owns one window. A snapshot being prepared
 * or a Mac with no visible surfaces takes no desktop space. */
static int workspace_window(Win *w)
{
	return !w->phase && !(w->flags & DESK_WF_DESKTOP) &&
	       (!(w->flags & DESK_WF_APP) || w->nrects || w->exclusive);
}

static int dock_auto_hidden(void);

/* An automatically hidden Dock slides in from the bottom edge and back
 * out (about 150 ms). dock_slide lowers it by that many pixels. */
#define SLIDE_MS 150
#define DOCK_H 47
static int dock_slide, slide_hiding, sliding;
static uint32_t slide_t0;

static int show_dock(void)
{
	if (autohide == DOCK_OFF) return 0;
	return !overview && !fullscreen && (reveal || slide_hiding || !dock_auto_hidden()) && desktop_window();
}

static void slide_start(int hiding)
{
	if (!wm_effects || !wm_dock_slide || private_panel) {
		sliding = slide_hiding = dock_slide = 0;
		return;
	}
	/* Reverse from wherever a running slide has got to. */
	int from = sliding ? dock_slide : hiding ? 0 : DOCK_H;
	sliding = 1;
	slide_hiding = hiding;
	hover = -1;	/* no name label while moving */
	/* Back-date the start so the distance left takes its share of the time. */
	int done = hiding ? from : DOCK_H - from;
	slide_t0 = event_now - SLIDE_MS * done / DOCK_H;
	dock_slide = from;
}

/* Ease out: fast at first, settling at the end. Returns 1 when done. */
static int slide_step(uint32_t now)
{
	int p = (int)(now - slide_t0) * 256 / SLIDE_MS;
	if (p > 256 || p < 0) p = 256;
	int eased = 256 - (256 - p) * (256 - p) / 256;
	dock_slide = slide_hiding ? DOCK_H * eased / 256 : DOCK_H - DOCK_H * eased / 256;
	if (p < 256) return 0;
	sliding = slide_hiding = dock_slide = 0;
	return 1;
}
static Rect dock_area(void) { return rect_make(0, wm_screen->h - 80, wm_screen->w, 80); }
static int dock_hit(int x, int y);

/* A refresh can move a different tile under a stationary pointer. */
static void dock_refresh_hover(void)
{
	dock_footprint = (Rect){0};
	hover = tracking == TR_NONE ? dock_hit(wm_ptr_x, wm_ptr_y) : -1;
}

int wm_dock_mode(void) { return autohide; }

void wm_set_dock_mode(int mode)
{
	if (mode < DOCK_ALWAYS || mode > DOCK_OFF) return;
	int was_off = autohide == DOCK_OFF;
	/* The Opening dialog sits above the Dock's place, or lower without one. */
	if (wm_screen && was_off != (mode == DOCK_OFF)) paint(launch_rect());
	autohide = mode;
	if (mode == DOCK_WINDOWS || mode == DOCK_OVERLAP) last_hiding = mode;
	if (!wm_screen) return;
	reveal = 0;
	sliding = slide_hiding = dock_slide = 0;
	dock_refresh_hover();
	paint(dock_area());
	if (was_off != (mode == DOCK_OFF)) paint(launch_rect());
	update_cursor_visibility();
}

/* F12 toggles hiding; it never brings back a Dock that is turned off. */
static void dock_toggle_hiding(void)
{
	if (autohide == DOCK_OFF) return;
	wm_set_dock_mode(autohide ? DOCK_ALWAYS : last_hiding);
}

/* Touching the bottom of an idle desktop must not leave the Dock
 * revealed when a window subsequently opens under a stationary mouse. */
static int dock_edge(int y)
{
	int old = reveal;
	if (autohide == DOCK_OFF) return 0;
	if (y < wm_screen->h - 67) reveal = 0;
	else if (y == wm_screen->h - 1 && !reveal)
		reveal = dock_auto_hidden() && desktop_window();
	/* Slide only when the Dock really appears or disappears. */
	if (old != reveal && !overview && !fullscreen && desktop_window() && dock_auto_hidden())
		slide_start(!reveal);
	return old != reveal;
}

static unsigned pin_generation;
void wm_pin(const struct desk_dock_item *item)
{
	pin_generation++;
	if (!item->name[0])
		npins = 0;
	else if (npins < PINS)
		pinned[npins++] = *item;
	dock_refresh_hover();
	paint(dock_area());
}
typedef struct {
	Win *win;
	int pin;
	const char *name;
} Tile;
/* The fixed tiles, in order, before the pinned launchers. Terminal and
 * Expedition windows go to their own tile by window flag: their titles
 * change (Expedition shows the page's). */
enum { SLOT_FINDER, SLOT_OVERVIEW, SLOT_TERMINAL, SLOT_BROWSER, FIXED_TILES };

/* Keep hit testing, compositing and poll exclusions on the same geometry.
 * A minimized window has its own tile beyond the divider. Room for the
 * fixed tiles, the pins, a tile and a minimized tile for every window,
 * a launch and Trash. */
typedef struct {
	Tile items[2 * MAX_WINDOWS + PINS + FIXED_TILES + 2];
	int n, divider, pitch, launch, rise;
	Rect box, tip, lift;
} Dock;

static int tile_center(const Dock *d, int i)
{
	return d->box.x0 + 5 + d->pitch * i + d->pitch / 2 + (i >= d->divider ? 8 : 0);
}

static int launch_size(const Dock *d)
{
	return d->pitch > 34 ? 32 : d->pitch - 2;
}

static void dock_layout(Dock *d)
{
	Tile *list = d->items;
	int n = 0;
	list[n++] = (Tile){desktop_window(), -1, "Finder"};
	list[n++] = (Tile){NULL, -1, "Window Overview"};
	list[n++] = (Tile){NULL, -1, "Terminal"};
	list[n++] = (Tile){NULL, -1, "Expedition"};
	for (int j = 0; j < npins; j++)
		list[n++] = (Tile){NULL, j, pinned[j].name};
	Win *order[MAX_WINDOWS];
	int count = wm_switch_order(order, MAX_WINDOWS, NULL);
	for (int i = 0; i < count; i++) {
		Win *w = order[i];
		if (w->flags & DESK_WF_FINDER)
			continue;
		int slot = (w->flags & DESK_WF_TERMINAL) ? SLOT_TERMINAL :
		           (w->flags & DESK_WF_BROWSER) ? SLOT_BROWSER : -1;
		if (slot >= 0) {
			if (!list[slot].win || w == wm_front())
				list[slot].win = w;
			continue;
		}
		int j = FIXED_TILES;
		while (j < n && (list[j].win || strcmp(list[j].name, w->title)))
			j++;
		if (j < n)
			list[j].win = w;
		else
			list[n++] = (Tile){w, -1, w->title};
	}
	/* Animate the newest pending launch without making it selectable or
	 * adding it to the application switcher before its first window. */
	d->launch = -1;
	Win *pending = starting();
	if (pending) {
		int i = FIXED_TILES;
		while (i < n && (list[i].win || strcmp(list[i].name, pending->title)))
			i++;
		if (i == n)
			list[n++] = (Tile){NULL, -1, pending->title};
		d->launch = i;
	}
	d->divider = n;
	for (int i = 0; i < count; i++)
		if (order[i]->minimized)
			list[n++] = (Tile){order[i], -1, order[i]->title};
	list[n++] = (Tile){NULL, -1, "Trash"};
	d->n = n;
	d->pitch = (wm_screen->w - 18) / n;
	if (d->pitch > 42) d->pitch = 42;
	int width = d->pitch * n + 18;
	d->box = rect_make((wm_screen->w - width) / 2, wm_screen->h - 47 + dock_slide, width, 47);
	d->tip = (Rect){0};
	d->lift = (Rect){0};
	d->rise = 0;
	if (pending) {
		d->rise = bounce[animation].rise;
		int size = launch_size(d);
		int top = d->box.y1 - 7 - size - d->rise;
		if (top < d->box.y0)
			d->lift = rect_make(tile_center(d, d->launch) - size / 2, top, size, d->box.y0 - top);
	}
	if (hover >= 0 && hover < n) {
		int tw = gfx_text_width(list[hover].name, 1) + 12;
		int x = tile_center(d, hover) - tw / 2;
		if (x + tw > wm_screen->w) x = wm_screen->w - tw;
		if (x < 0) x = 0;
		/* Keep the label steady above the highest point of either hop.
		 * A resting 32px tile has 8px of headroom inside the Dock. */
		int gap = 3;
		if (pending) {
			int center = tile_center(d, d->launch);
			if (x < center + 16 && x + tw > center - 16) gap += 18 - 8;
		}
		d->tip = rect_make(x, d->box.y0 - gap - 18, tw, 18);
	}
}

/* Use the resting Dock, never the transient label or bouncing icon.
 * Its width changes with the tile list. Reuse it between list refreshes
 * so polling a guest does not rebuild the switch order for every row. */
/* A window hides the Dock only once it covers at least a third of the
 * Dock's height: an edge that just grazes the top keeps it in view. */
static int dock_intersects(Rect r)
{
	if (r.y1 <= wm_screen->h-47) return 0;
	if (rect_empty(dock_footprint) || dock_footprint.y1 != wm_screen->h ||
	    dock_screen_width != wm_screen->w) {
		Dock d;
		dock_layout(&d);
		dock_footprint = d.box;
		dock_screen_width = wm_screen->w;
	}
	Rect in = rect_isect(r,dock_footprint);
	int h = dock_footprint.y1 - dock_footprint.y0;
	return !rect_empty(in) && (in.y1 - in.y0) * 3 >= h;
}

static int dock_auto_hidden(void)
{
	if (autohide == DOCK_ALWAYS) return 0;
	if (autohide == DOCK_OFF) return 1;
	for (int i = 0; i < wm_nwins; i++) {
		Win *w = wm_wins[i];
		if (!here(w) || !workspace_window(w)) continue;
		if (autohide == DOCK_WINDOWS) return 1;
		if (w->flags & DESK_WF_APP) {
			/* The gaps between separate Mac windows are desktop. */
			for (int j = 0; j < w->nrects; j++)
				if (dock_intersects(w->rects[j])) return 1;
		} else if (dock_intersects(win_frame(w))) return 1;
	}
	return 0;
}

/* A partial window repaint cannot restore the rest of the Dock when
 * a single edge crosses it. Repaint the strip only on a transition. */
static void dock_after_move(int was_hidden)
{
	if (autohide != DOCK_OVERLAP || was_hidden == dock_auto_hidden()) return;
	reveal = 0;
	dock_refresh_hover();
	paint(dock_area());
}

static int dock_hit(int x, int y)
{
	if (y < wm_screen->h - 47 || !show_dock() || slide_hiding)
		return -1;
	Dock d;
	dock_layout(&d);
	x -= d.box.x0 + 5;
	if (x >= d.divider * d.pitch) {
		x -= 8;
		if (x < d.divider * d.pitch) return -1;
	}
	return x >= 0 && x < d.n * d.pitch ? x / d.pitch : -1;
}

static void thumbnail(Surface *s, Win *w, Rect dest, Rect clip);

/* The fixed tiles' kinds are their slots (draw_dock relies on it). */
enum { TILE_FINDER = SLOT_FINDER, TILE_OVERVIEW = SLOT_OVERVIEW, TILE_TERM = SLOT_TERMINAL,
       TILE_WEB = SLOT_BROWSER, TILE_APP = FIXED_TILES, TILE_MINI, TILE_TRASH };
static void tile_art(uint8_t *pixels, Tile *a, int kind, uint8_t bg);

/* Only the hovered tile can exceed 32 pixels. Cache one enlargement so
 * cursor repaints on a 68030 just copy rows. Blend after masking, using
 * the Dock background at transparent edges and integer pixel centers. */
static const uint8_t *dock_zoom(Tile *a, int size)
{
	static uint8_t zoom[40*40];
	static int last_pin = -1, last_size;
	static unsigned generation;
	if (a->pin == last_pin && size == last_size && generation == pin_generation) return zoom;
	uint8_t pixels[32*32];
	tile_art(pixels,a,TILE_APP,C_GRAY2);
	last_pin = a->pin;
	last_size = size;
	generation = pin_generation;
	int coord[40];
	for (int i = 0; i < size; i++) {
		int t = (2*i+1)*256/size - 8;
		coord[i] = t < 0 ? 0 : t > 31*16 ? 31*16 : t;
	}
	for (int y = 0; y < size; y++) {
		int fy = coord[y] & 15;
		const uint8_t *row = pixels + (coord[y] >> 4)*32;
		for (int x = 0; x < size; x++) {
			int fx = coord[x] & 15;
			const uint8_t *p = row + (coord[x] >> 4);
			int dx = !!fx, dy = fy ? 32 : 0;
			if (p[0] == p[dx] && p[0] == p[dy] && p[0] == p[dy+dx]) {
				zoom[y*size+x] = *p;
				continue;
			}
			uint32_t rgb = 0;
			for (int c = 0; c < 3; c++) {
				unsigned a = desk_palette[p[0]][c]*(16-fx) + desk_palette[p[dx]][c]*fx;
				unsigned b = desk_palette[p[dy]][c]*(16-fx) + desk_palette[p[dy+dx]][c]*fx;
				rgb = (rgb << 8) | ((a*(16-fy) + b*fy + 128) >> 8);
			}
			zoom[y*size+x] = indexed_color(rgb);
		}
	}
	return zoom;
}

/* The Dock and Window Overview share application artwork. */
static void tile_art(uint8_t *pixels, Tile *a, int kind, uint8_t bg)
{
	int mono = gfx_screen_bits == 1;
	Surface icon_surface, *s = &icon_surface;
	surface_init(s, pixels, 32, 32, 32);
	memset(pixels, bg, 32 * 32);
	int x = 0, y = 0;
	if (kind == TILE_TRASH) {
		gfx_fill(s, rect_make(6, 6, 20, 25), C_WHITE);
		gfx_frame(s, rect_make(6, 6, 20, 25), C_BLACK);
		for (int i = 10; i <= 22; i += 4)
			gfx_vline(s, i, 11, 27, C_BLACK);
		gfx_frame(s, rect_make(12, 1, 8, 5), C_BLACK);
		gfx_fill(s, rect_make(3, 4, 26, 4), C_WHITE);
		gfx_frame(s, rect_make(3, 4, 26, 4), C_BLACK);
	} else if (kind == TILE_MINI) {
		gfx_fill(s, rect_make(0, 3, 32, 26), C_WHITE);
		gfx_frame(s, rect_make(0, 3, 32, 26), C_BLACK);
		gfx_hline(s, 1, 31, 7, C_BLACK);
		thumbnail(s, a->win, rect_make(1, 8, 30, 20), s->clip);
	} else if (kind == TILE_TERM) {
		gfx_fill(s, rect_make(0, 3, 32, 26), C_BLACK);
		gfx_frame(s, rect_make(1, 4, 30, 24), C_WHITE);
		gfx_text(s, 5, 20, ">_", C_WHITE, 1);
	} else if (kind == TILE_WEB) {
		/* Expedition: a pocket compass with a brass bezel, blue dial and
		 * red north needle. Separate tick ink keeps the dial legible at 1 bit. */
		static const char *const compass[] = {
			"             kkkkkk             ",
			"             kggggk             ",
			"             kggggk             ",
			"           kkkkkkkkkk           ",
			"         kkhhhhhhhhhhkk         ",
			"       kkhhhhhhhhhhhgggkk       ",
			"      kkhhhkkkkkkkkkkgggkk      ",
			"     kkhhhkkcccttcbbkkgggkk     ",
			"     khhkkcccccttbbbbbkkggk     ",
			"    khhhkccccccttbbbbkkkgggk    ",
			"   khhhkctcccccbbbbkkpkbkgggk   ",
			"   khhkcccccccbbbbkpprkbbkggk   ",
			"   khhkccccccbbbkkpprkbbbkgsk   ",
			"  khhkccccccbbkkpppprkbbbbkssk  ",
			"  khhkcccccbbkppppprkbbbbbkssk  ",
			"  khhkccccbbbkpkkkrrkbbbbbkssk  ",
			"  khhktttbbbkwwkwkrkbbbtttkssk  ",
			"  khhkccbbbbkwwkkkrkbbbbbdkssk  ",
			"  khhkcbbbbkwwwaarkbbbbbddkssk  ",
			"  khhkbbbbbkwwaaaakbbbbdddkssk  ",
			"   khgkbbbkwwaaakkbbbbdddkssk   ",
			"   kggkbbbkwaakkbbbbbddddkssk   ",
			"   kgggkbkwaakbbbbbbddtdksssk   ",
			"    kgggkkakkbbttbbddddksssk    ",
			"     kggkkkbbbbttbddddkkssk     ",
			"     kkgkgkkbbbttdddkkssskk     ",
			"      kkgggkkkkkkkkkkssskk      ",
			"       kkgggssssssssssskk       ",
			"         kksssssssssskk         ",
			"           kkkkkkkkkk           ",
			"                                ",
			"                                "};
		/* Classic palette: cream, gold, bronze, navy and pale red. */
		const uint8_t color[] = {C_BLACK, C_WHITE, 1, 8, 94, C_BLUE, C_FACE2,
		                         207, C_RED, 14, C_GRAY3, C_WHITE};
		const uint8_t bw[] = {C_BLACK, C_WHITE, C_WHITE, C_WHITE, C_WHITE, C_WHITE,
		                      C_WHITE, C_WHITE, C_BLACK, C_BLACK, C_WHITE, C_BLACK};
		gfx_picture(s, 0, 0, compass, 32, "kwhgsbcdrpat", mono ? bw : color);
	} else if (a->pin >= 0) {
		const struct desk_dock_item *icon = pinned + a->pin;
		for (int k = 0; k < 32*32; k++)
			if (icon->mask[k / 8] & (128 >> (k % 8)))
				pixels[k] = icon->pixels[k];
	} else if (kind == TILE_OVERVIEW) {
		gfx_fill(s, rect_make(10, 28, 12, 3), C_BLACK);
		gfx_fill(s, rect_make(7, 30, 18, 2), C_BLACK);
		gfx_fill(s, rect_make(0, 2, 32, 26), C_BLACK);
		gfx_frame(s, rect_make(1, 3, 30, 24), C_WHITE);
		gfx_fill(s, rect_make(2, 4, 28, 20), mono ? C_WHITE : C_BLUE);
		const Rect windows[] = {{3, 5, 16, 16}, {17, 7, 29, 19}, {8, 12, 23, 23}};
		uint8_t fills[] = {C_FACE2, C_RED, C_WHITE};
		for (int i = 0; i < 3; i++) {
			Rect r = windows[i];
			gfx_fill(s, r, mono ? C_WHITE : fills[i]);
			gfx_frame(s, r, C_BLACK);
			gfx_hline(s, r.x0+1, r.x1-1, r.y0+3, C_BLACK);
			gfx_hline(s, r.x0+1, r.x1-1, r.y0+1, C_WHITE);
			gfx_vline(s, r.x0+3, r.y0+1, r.y0+3, C_BLACK);
		}
		gfx_hline(s, 22, 27, 25, C_WHITE);
	} else if (kind == TILE_FINDER) {
		dock_emblem(pixels);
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
	} else if (!strcmp(a->name, "Bluebox") || !strcmp(a->name, "Mac OS")) {
		gfx_fill(s, rect_make(x + 4, y, 24, 29), C_GRAY1);
		gfx_frame(s, rect_make(x + 4, y, 24, 29), C_BLACK);
		gfx_fill(s, rect_make(x + 7, y + 3, 18, 16), C_BLACK);
		gfx_picture(s, x + 10, y + 4, emblem, EMBLEM_H, "kabc",
			    (uint8_t[]){C_BLACK, C_FACE1, C_FACE2, C_FACE3});
		gfx_hline(s, x + 16, x + 25, y + 23, C_BLACK);
		gfx_fill(s, rect_make(x + 6, y + 29, 20, 3), C_GRAY5);
	} else {
		Rect b = rect_make(x, y + 2, 32, 27);
		gfx_fill(s, b, C_WHITE);
		gfx_frame(s, b, C_BLACK);
		gfx_fill(s, rect_make(x + 1, y + 3, 30, 5), C_BLUE);
		gfx_text_n(s, x + 5, y + 22, a->name, strlen(a->name) > 2 ? 2 : strlen(a->name),
			   C_BLACK, 1);
	}
}

/* Only one launch bounces. Cache its masked, scaled pixels without
 * retaining a pointer to a pending client or its title. */
static const uint8_t *launch_art(Tile *a, uint8_t bg, int size)
{
	static uint8_t pixels[32*32];
	static char title[DESK_TITLE_LEN];
	static int last_pin, last_size, last_bg;
	static unsigned generation;
	if (size == last_size && last_bg == bg && last_pin == a->pin &&
	    generation == pin_generation && !strcmp(title,a->name)) return pixels;
	last_pin = a->pin;
	last_size = size;
	last_bg = bg;
	generation = pin_generation;
	snprintf(title,sizeof title,"%s",a->name);
	tile_art(pixels,a,TILE_APP,bg);
	if (size < 32) {
		/* Downsampling in place reads at or ahead of the write index. */
		uint8_t sample[32];
		for (int i = 0; i < size; i++) sample[i] = i*32/size;
		for (int y = 0; y < size; y++)
			for (int x = 0; x < size; x++)
				pixels[y*size+x] = pixels[sample[y]*32+sample[x]];
	}
	return pixels;
}

static void draw_dock(Dock *d, Rect clip)
{
	Surface *screen = wm_screen;
	Rect r = d->box;
	gfx_set_clip(screen, clip);
	int mono = gfx_screen_bits == 1;
	uint8_t bg = mono ? C_WHITE : C_GRAY2;
	gfx_fill(screen, r, bg);
	gfx_frame(screen, r, C_BLACK);
	gfx_frame(screen, rect_inset(r, 1), C_WHITE);
	int split = r.x0 + 9 + d->divider * d->pitch;
	gfx_vline(screen, split, r.y0 + 6, r.y1 - 6, mono ? C_BLACK : C_GRAY5);
	gfx_vline(screen, split + 1, r.y0 + 6, r.y1 - 6, C_WHITE);
	if (!rect_empty(rect_isect(clip,d->tip))) {
		gfx_fill(screen, d->tip, C_WHITE);
		gfx_frame(screen, d->tip, C_BLACK);
		gfx_text(screen, d->tip.x0 + 6, d->tip.y0 + 13, d->items[hover].name, C_BLACK, 1);
	}
	for (int j = 0; j < d->n; j++) {
		int center = tile_center(d, j);
		int size = d->pitch - 2;
		if (size > 32 && (j != hover || j == d->launch)) size = 32;
		int left = center - size / 2, top = r.y1 - 7 - size;
		if (j == d->launch) top -= d->rise;
		if (left >= clip.x1) break;
		if (left + size <= clip.x0) continue;
		Tile *a = d->items + j;
		if (a->win && j < d->divider && clip.y1 > r.y1-6)
			for (int i = 0; i < 4; i++)
				gfx_hline(screen, center - i, center + i + 1, r.y1 - 6 + i, C_BLACK);
		Rect part = rect_isect(clip, rect_make(left, top, size, size));
		if (rect_empty(part)) continue;
		if (j == d->launch) {
			gfx_blit(screen,left,top,launch_art(a,bg,size),size,size,size,NULL);
			continue;
		}
		if (a->pin >= 0 && size > 32 && gfx_screen_bits >= 8) {
			gfx_blit(screen,left,top,dock_zoom(a,size),size,size,size,NULL);
			continue;
		}
		uint8_t pixels[32 * 32];
		int kind = j == d->n-1 ? TILE_TRASH : j >= d->divider ? TILE_MINI :
		           j < FIXED_TILES ? j : TILE_APP;
		tile_art(pixels, a, kind, bg);
		if (kind == TILE_TRASH && spring_trash) {
			/* Lift the lid and darken the can, including on 1-bit screens. */
			Surface bin;
			surface_init(&bin, pixels, 32, 32, 32);
			gfx_fill(&bin, rect_make(0,0,32,8), bg);
			gfx_fill(&bin, rect_make(6,8,20,23), C_BLACK);
			for (int k = 10; k <= 22; k += 4) gfx_vline(&bin,k,11,27,C_WHITE);
			gfx_fill(&bin, rect_make(3,2,26,4), C_BLACK);
			gfx_fill(&bin, rect_make(12,0,8,2), C_BLACK);
		}
		if (size == 32) {
			gfx_blit(screen,left,top,pixels,32,32,32,NULL);
		} else for (int v = part.y0; v < part.y1; v++) {
			uint8_t *dst = screen->pix + v * screen->stride;
			const uint8_t *row = pixels + (v - top) * 32 / size * 32;
			for (int u = part.x0; u < part.x1; u++)
				dst[u] = row[(u - left) * 32 / size];
		}
	}
}
static int workspace_overlay(int x, int y)
{
	if (overview || dock_hit(x, y) >= 0) return 1;
	if (y < wm_screen->h - 80 || !starting() || !show_dock()) return 0;
	Dock d;
	dock_layout(&d);
	return rect_contains(d.lift, x, y);
}

/* Project each visible Mac window separately. The pixels between palettes,
 * menus and documents belong to the hidden guest desktop. Round both edges
 * up to match the floor used for nearest-neighbor sampling. */
static Rect thumbnail_project(Rect src, Rect dest, Rect visible)
{
	int sw = src.x1 - src.x0, sh = src.y1 - src.y0;
	int width = dest.x1 - dest.x0, height = dest.y1 - dest.y0;
	return (Rect){
		dest.x0 + ((visible.x0 - src.x0) * width + sw-1) / sw,
		dest.y0 + ((visible.y0 - src.y0) * height + sh-1) / sh,
		dest.x0 + ((visible.x1 - src.x0) * width + sw-1) / sw,
		dest.y0 + ((visible.y1 - src.y0) * height + sh-1) / sh
	};
}

static void thumbnail_part(Surface *s, Win *w, Rect src, Rect dest, Rect visible, Rect clip)
{
	int sw = src.x1 - src.x0, sh = src.y1 - src.y0;
	int width = dest.x1 - dest.x0, height = dest.y1 - dest.y0;
	Rect part = rect_isect(thumbnail_project(src, dest, visible), clip);
	if (rect_empty(part)) return;
	/* Advance the nearest-neighbour sample with a remainder, avoiding
	 * a divide per pixel on the 68030. Start at the clipped column. */
	int start = (part.x0 - dest.x0) * sw;
	int first = src.x0 + start / width, error = start % width;
	int step = sw / width, rem = sw % width;
	for (int y = part.y0; y < part.y1; y++) {
		int v = src.y0 + (y - dest.y0) * sh / height;
		const uint8_t *row = w->buf + v * w->stride;
		int u = first, e = error;
		for (int x = part.x0; x < part.x1; x++) {
			s->pix[y * s->stride + x] = w->flags & (DESK_WF_RGB16 | DESK_WF_RGB32)
				? indexed_color(direct_pixel(w, row, u)) : w->lut[row[u]];
			u += step;
			e += rem;
			if (e >= width) { e -= width; u++; }
		}
	}
}

static Rect thumbnail_fit(Rect src, Rect dest)
{
	int width = dest.x1 - dest.x0, height = dest.y1 - dest.y0;
	if (width <= 0 || height <= 0) return (Rect){0};
	int sw = src.x1 - src.x0, sh = src.y1 - src.y0;
	if (sw <= 0 || sh <= 0) return (Rect){0};
	int fit_w = width, fit_h = height;
	if (width * sh > height * sw) fit_w = height * sw / sh;
	else fit_h = width * sh / sw;
	if (!fit_w || !fit_h) return (Rect){0};
	return rect_make(dest.x0 + (width-fit_w)/2, dest.y0 + (height-fit_h)/2, fit_w, fit_h);
}

static void thumbnail(Surface *s, Win *w, Rect dest, Rect clip)
{
	if (!w->buf) return;
	int app = w->flags & DESK_WF_APP;
	Rect src = app ? window_area(w) : rect_make(0, 0, w->bw, w->bh);
	dest = thumbnail_fit(src, dest);
	if (rect_empty(dest)) return;
	clip = rect_isect(s->clip, clip);
	if (app) {
		for (int i = 0; i < w->nrects; i++)
			thumbnail_part(s, w, src, dest, w->rects[i], clip);
	} else thumbnail_part(s, w, src, dest, src, clip);
}

#include "overview.h"
