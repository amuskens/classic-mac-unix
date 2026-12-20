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

static void load_toggles(void)
{
	int fd = open("/usr/share/desktop/widgets.bin", O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0) return;
	uint8_t data[4 + sizeof toggle_bits + 1];
	ssize_t n = read(fd, data, sizeof data);
	close(fd);
	if (n != 4 + sizeof toggle_bits || memcmp(data,"CDE2",4)) return;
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
