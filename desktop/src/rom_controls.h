/* Included by gfx.c. Only bitmap data crosses into the native desktop.
 * The Control Manager itself needs a Mac heap and a QuickDraw port. */
static uint8_t scroll_bits[4][32];
static int have_arrows;

static void load_arrows(int fd)
{
	/* F1ACAD13 CDEF 1, data + 0x158. Vertical scroll buttons in order
	 * down, down highlighted, up, up highlighted. Check the resource
	 * header and the entire table before enabling the fast drawing path. */
	uint8_t header[6];
	have_arrows = 0;
	if (pread(fd, header, sizeof header, 0x792a0) != sizeof header ||
	    memcmp(header, "CDEF\0\1", sizeof header) ||
	    pread(fd, scroll_bits, sizeof scroll_bits, 0x79418) != sizeof scroll_bits)
		return;
	uint32_t sum = 2166136261u;
	const uint8_t *bytes = (const uint8_t *)scroll_bits;
	for (unsigned i = 0; i < sizeof scroll_bits; i++)
		sum = (sum ^ bytes[i]) * 16777619u;
	have_arrows = sum == 0x925a05b9u;
}

static void control_bitmap(Surface *s, int x, int y, const uint8_t *bits, int ink)
{
	Rect r = rect_isect(s->clip, rect_make(x,y,16,16));
	if (rect_empty(r)) return;
	int shift = r.x0 - x;
	for (int j = r.y0; j < r.y1; j++) {
		unsigned row = word(bits + 2*(j-y)) << shift;
		uint8_t *out = s->pix + j*s->stride + r.x0;
		for (int k = r.x0; k < r.x1; k++, row <<= 1)
			*out++ = row & 0x8000 ? ink : C_WHITE;
	}
}

int gfx_scroll_arrow(Surface *s, int x, int y, int down, int pressed, int dim)
{
	if (!have_arrows) return 0;
	const uint8_t *bits = scroll_bits[(down ? 0 : 2) + !!pressed];
	control_bitmap(s,x,y,bits,dim && !pressed ? C_GRAY3 : C_BLACK);
	if (dim && !pressed) gfx_frame(s,rect_make(x,y,16,16),C_BLACK);
	return 1;
}

/* Generated locally by tools/controls. System 7 renders variants of
 * CDEF 0 with QuickDraw at build time, outside the desktop process. */
static uint8_t toggle_bits[8][32];
static int have_toggles;
/* Optional second section: System 7.5's colour scroll bar, 16x16 RGB parts
 * captured from the Control Manager on an 8-bit screen (SB_* order). */
enum { SB_UP, SB_UP_DOWN, SB_DOWN, SB_DOWN_DOWN, SB_THUMB, SB_THUMB_DOWN,
       SB_TRACK, SB_TRACK_IDLE, SB_UP_DIM, SB_DOWN_DIM, SB_TRACK_DIM, SB_PARTS };
static uint8_t sb_rgb[SB_PARTS][16][16][3];
static uint8_t sb_pix[SB_PARTS][16][16];	/* palette indices, from palette_init */
static int have_sbar;
#ifndef DESK_WIDGETS_PATH
#define DESK_WIDGETS_PATH "/usr/share/desktop/widgets.bin"
#endif

static void load_toggles(void)
{
	int fd = open(DESK_WIDGETS_PATH, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0) return;
	static uint8_t data[4 + sizeof toggle_bits + 4 + sizeof sb_rgb + 1];
	ssize_t n = 0, r;
	while (n < (ssize_t)sizeof data && (r = read(fd, data + n, sizeof data - n)) > 0) n += r;
	close(fd);
	have_sbar = n == 4 + sizeof toggle_bits + 4 + sizeof sb_rgb &&
	            !memcmp(data + 4 + sizeof toggle_bits, "SBC1", 4);
	if (have_sbar) memcpy(sb_rgb, data + 8 + sizeof toggle_bits, sizeof sb_rgb);
	if ((n != 4 + sizeof toggle_bits && !have_sbar) || memcmp(data,"CDE2",4)) {
		have_sbar = 0;
		return;
	}
	for (int i = 0; i < 8; i++) {
		const uint8_t *p = data + 4 + i*32;
		uint8_t any = 0;
		for (int j = 0; j < 32; j++) any |= p[j];
		if (!any || ((i & 1) && !memcmp(p,p-32,32))) return;
	}
	memcpy(toggle_bits, data+4, sizeof toggle_bits);
	have_toggles = 1;
}

int gfx_toggle(Surface *s, int x, int y, int radio, int checked, int pressed, int ink)
{
	if (!have_toggles) return 0;
	int which = (pressed ? 4 : 0) + (radio ? 2 : 0) + !!checked;
	control_bitmap(s,x,y,toggle_bits[which],ink);
	return 1;
}

/* ------------------------------------------------- the scroll bar
 * Parts are 16x16 including both border lines, as the Control Manager
 * draws them. Colour screens use System 7.5's captured artwork; 1-bit
 * screens, and colour screens without a capture, the black-and-white
 * System 7 bar: the ROM's arrows, a 50% gray track and a white thumb.
 * Platinum keeps its flat gray. */
static void sb_index(void)
{
	for (int p = 0; have_sbar && p < SB_PARTS; p++)
		for (int y = 0; y < 16; y++)
			for (int x = 0; x < 16; x++)
				sb_pix[p][y][x] = palette_nearest(sb_rgb[p][y][x][0], sb_rgb[p][y][x][1], sb_rgb[p][y][x][2]);
}
static int sb_colour(void) { return have_sbar && gfx_screen_bits > 1 && !gfx_platinum; }
static void sb_part(Surface *s, int x, int y, int part, int rows)
{
	Rect r = rect_isect(s->clip, rect_make(x, y, 16, rows));
	for (int j = r.y0; j < r.y1; j++)
		for (int i = r.x0; i < r.x1; i++)
			s->pix[j*s->stride + i] = sb_pix[part][(j-y) & 15][i-x];
}

void gfx_sb_track(Surface *s, Rect r, int active, int dim)
{
	if (sb_colour()) {
		int part = dim ? SB_TRACK_DIM : active ? SB_TRACK : SB_TRACK_IDLE;
		Rect clip = s->clip;
		s->clip = rect_isect(clip, r);
		for (int y = r.y0; y < r.y1; y += 16) sb_part(s, r.x0, y, part, 16);
		s->clip = clip;
		gfx_hline(s, r.x0, r.x1, r.y0, C_BLACK);
		gfx_hline(s, r.x0, r.x1, r.y1-1, C_BLACK);
		return;
	}
	gfx_fill(s, r, gfx_platinum && gfx_screen_bits > 1 && active && !dim ? C_GRAY2 : C_WHITE);
	if (active && !dim && !(gfx_platinum && gfx_screen_bits > 1)) {
		static const uint8_t gray[8] = {0xaa, 0x55, 0xaa, 0x55, 0xaa, 0x55, 0xaa, 0x55};
		gfx_pattern(s, rect_inset(r, 1), gray, C_BLACK, C_WHITE);
	}
	gfx_frame(s, r, C_BLACK);
}

void gfx_sb_arrow(Surface *s, int x, int y, int down, int pressed, int dim)
{
	if (sb_colour()) {
		sb_part(s, x, y, down ? (dim ? SB_DOWN_DIM : pressed ? SB_DOWN_DOWN : SB_DOWN)
		                      : (dim ? SB_UP_DIM : pressed ? SB_UP_DOWN : SB_UP), 16);
		return;
	}
	if (gfx_scroll_arrow(s, x, y, down, pressed, dim)) return;
	Rect b = rect_make(x, y, 16, 16);
	gfx_fill(s, b, pressed ? C_BLACK : C_WHITE);
	gfx_frame(s, b, C_BLACK);
	int ink = pressed ? C_WHITE : dim ? C_GRAY3 : C_BLACK;
	for (int j = 0; j < 5; j++)
		gfx_hline(s, x + 8 - j, x + 9 + j, y + (down ? 10 - j : 5 + j), ink);
}

void gfx_sb_thumb(Surface *s, int x, int y, int h, int pressed)
{
	if (sb_colour() && h == 16) {
		sb_part(s, x, y, pressed ? SB_THUMB_DOWN : SB_THUMB, 16);
		return;
	}
	Rect t = rect_make(x, y, 16, h);
	gfx_fill(s, t, pressed ? C_GRAY1 : C_WHITE);
	gfx_frame(s, t, C_BLACK);
	if (gfx_platinum && gfx_screen_bits > 1) {	/* Platinum's grip */
		int m = y + h/2;
		for (int k = -2; k <= 2; k += 2) gfx_hline(s, x + 4, x + 12, m + k, C_GRAY4);
	}
}
