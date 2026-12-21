/*
 * consolefont.c - "desk console-font": the Linux text console in the Mac's
 * own fixed-width font, black on white (docs/desktop.md, "Text console").
 *
 * The F1ACAD13 Quadra ROM holds Monaco 9 as a packed FONT strike: 6 pixels
 * wide, 11 rows. It is read from /etc/macbox/ROM at boot and loaded with
 * KDFONTOP; no font data is part of the build. The glyphs are placed in
 * CP437 order, so the kernel's default Unicode map stays valid. Box drawing
 * and block characters, which Monaco lacks, are drawn here. Without a
 * supported ROM the kernel font stays and only the colours change.
 *
 * The colours are the console palette of tty1: entry 0 (the background) is
 * white and entry 7 (the text) black, with darker bright colours that stay
 * readable on white. Text already on the screen changes with them. Below
 * 16 colours the palette is fixed, and the screen is shown inverted instead.
 */
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

enum { CELL_W = 6, CELL_H = 11, STRIKE_OFFSET = 0x7ba80, STRIKE_SIZE = 2048 };

/* CP437 code points 0x80-0xff as Unicode. */
static const uint16_t cp437_high[128] = {
	0xc7, 0xfc, 0xe9, 0xe2, 0xe4, 0xe0, 0xe5, 0xe7, 0xea, 0xeb, 0xe8, 0xef, 0xee, 0xec, 0xc4, 0xc5,
	0xc9, 0xe6, 0xc6, 0xf4, 0xf6, 0xf2, 0xfb, 0xf9, 0xff, 0xd6, 0xdc, 0xa2, 0xa3, 0xa5, 0x20a7, 0x192,
	0xe1, 0xed, 0xf3, 0xfa, 0xf1, 0xd1, 0xaa, 0xba, 0xbf, 0x2310, 0xac, 0xbd, 0xbc, 0xa1, 0xab, 0xbb,
	0x2591, 0x2592, 0x2593, 0x2502, 0x2524, 0x2561, 0x2562, 0x2556, 0x2555, 0x2563, 0x2551, 0x2557, 0x255d, 0x255c, 0x255b, 0x2510,
	0x2514, 0x2534, 0x252c, 0x251c, 0x2500, 0x253c, 0x255e, 0x255f, 0x255a, 0x2554, 0x2569, 0x2566, 0x2560, 0x2550, 0x256c, 0x2567,
	0x2568, 0x2564, 0x2565, 0x2559, 0x2558, 0x2552, 0x2553, 0x256b, 0x256a, 0x2518, 0x250c, 0x2588, 0x2584, 0x258c, 0x2590, 0x2580,
	0x3b1, 0xdf, 0x393, 0x3c0, 0x3a3, 0x3c3, 0xb5, 0x3c4, 0x3a6, 0x398, 0x3a9, 0x3b4, 0x221e, 0x3c6, 0x3b5, 0x2229,
	0x2261, 0xb1, 0x2265, 0x2264, 0x2320, 0x2321, 0xf7, 0x2248, 0xb0, 0xb7, 0xb7, 0x221a, 0x207f, 0xb2, 0x25a0, 0xa0,
};

/* The CP437 symbols at 0x00-0x1f that MacRoman also has. */
static const uint16_t cp437_low[32] = {
	[7] = 0x2022, [20] = 0xb6, [21] = 0xa7,
};

/* MacRoman 0x80-0xff as Unicode. */
static const uint16_t macroman_high[128] = {
	0xc4, 0xc5, 0xc7, 0xc9, 0xd1, 0xd6, 0xdc, 0xe1, 0xe0, 0xe2, 0xe4, 0xe3, 0xe5, 0xe7, 0xe9, 0xe8,
	0xea, 0xeb, 0xed, 0xec, 0xee, 0xef, 0xf1, 0xf3, 0xf2, 0xf4, 0xf6, 0xf5, 0xfa, 0xf9, 0xfb, 0xfc,
	0x2020, 0xb0, 0xa2, 0xa3, 0xa7, 0x2022, 0xb6, 0xdf, 0xae, 0xa9, 0x2122, 0xb4, 0xa8, 0x2260, 0xc6, 0xd8,
	0x221e, 0xb1, 0x2264, 0x2265, 0xa5, 0xb5, 0x2202, 0x2211, 0x220f, 0x3c0, 0x222b, 0xaa, 0xba, 0x3a9, 0xe6, 0xf8,
	0xbf, 0xa1, 0xac, 0x221a, 0x192, 0x2248, 0x2206, 0xab, 0xbb, 0x2026, 0xa0, 0xc0, 0xc3, 0xd5, 0x152, 0x153,
	0x2013, 0x2014, 0x201c, 0x201d, 0x2018, 0x2019, 0xf7, 0x25ca, 0xff, 0x178, 0x2044, 0x20ac, 0x2039, 0x203a, 0xfb01, 0xfb02,
	0x2021, 0xb7, 0x201a, 0x201e, 0x2030, 0xc2, 0xca, 0xc1, 0xcb, 0xc8, 0xcd, 0xce, 0xcf, 0xcc, 0xd3, 0xd4,
	0xf8ff, 0xd2, 0xda, 0xdb, 0xd9, 0x131, 0x2c6, 0x2dc, 0xaf, 0x2d8, 0x2d9, 0x2da, 0xb8, 0x2dd, 0x2db, 0x2c7,
};

/* CP437 0xb3-0xda: the arms up, down, left and right; 1 single, 2 double. */
static const char box_arms[40][5] = {
	"1100", "1110", "1120", "2210", "0210", "0120", "2220", "2200", "0220", "2020",
	"2010", "1020", "0110", "1001", "1011", "0111", "1101", "0011", "1111", "1102",
	"2201", "2002", "0202", "2022", "0222", "2202", "0022", "2222", "1022", "2011",
	"0122", "0211", "2001", "1002", "0102", "0201", "2211", "1122", "1010", "0101",
};

static uint8_t font[256 * 32];

static void plot(int ch, int x, int y)
{
	if (x >= 0 && x < CELL_W && y >= 0 && y < CELL_H)
		font[ch * 32 + y] |= 0x80 >> x;
}

static void vline(int ch, int x, int y0, int y1)
{
	for (int y = y0; y <= y1; y++) plot(ch, x, y);
}

static void hline(int ch, int y, int x0, int x1)
{
	for (int x = x0; x <= x1; x++) plot(ch, x, y);
}

/* Single lines run through column 2 and row 5, double lines through
 * columns 1 and 3 and rows 4 and 6. Each line stops where it meets the
 * line that turns it, so corners and joins are closed. */
static void draw_box(int ch, const char *arms)
{
	int u = arms[0] - '0', d = arms[1] - '0', l = arms[2] - '0', r = arms[3] - '0';
	int hd = l == 2 || r == 2, vd = u == 2 || d == 2;
	if (u == 1) vline(ch, 2, 0, d ? 5 : hd ? (l && r ? 4 : 6) : 5);
	if (d == 1) vline(ch, 2, u ? 5 : hd ? (l && r ? 6 : 4) : 5, CELL_H - 1);
	if (u == 2) {
		vline(ch, 1, 0, l ? (l == 2 ? 4 : 5) : d ? 5 : hd ? 6 : 5);
		vline(ch, 3, 0, r ? (r == 2 ? 4 : 5) : d ? 5 : hd ? 6 : 5);
	}
	if (d == 2) {
		vline(ch, 1, l ? (l == 2 ? 6 : 5) : u ? 5 : hd ? 4 : 5, CELL_H - 1);
		vline(ch, 3, r ? (r == 2 ? 6 : 5) : u ? 5 : hd ? 4 : 5, CELL_H - 1);
	}
	if (l == 1) hline(ch, 5, 0, r ? 2 : vd ? (u && d ? 1 : 3) : 2);
	if (r == 1) hline(ch, 5, l ? 2 : vd ? (u && d ? 3 : 1) : 2, CELL_W - 1);
	if (l == 2) {
		hline(ch, 4, 0, u ? (u == 2 ? 1 : 2) : r ? 2 : vd ? 3 : 2);
		hline(ch, 6, 0, d ? (d == 2 ? 1 : 2) : r ? 2 : vd ? 3 : 2);
	}
	if (r == 2) {
		hline(ch, 4, u ? (u == 2 ? 3 : 2) : l ? 2 : vd ? 1 : 2, CELL_W - 1);
		hline(ch, 6, d ? (d == 2 ? 3 : 2) : l ? 2 : vd ? 1 : 2, CELL_W - 1);
	}
}

static void draw_blocks(void)
{
	for (int y = 0; y < CELL_H; y++)
		for (int x = 0; x < CELL_W; x++) {
			if ((x & 1) == 0 && (y & 1) == (x & 2) >> 1) plot(0xb0, x, y);
			if ((x + y) & 1) plot(0xb1, x, y);
			if (!((x & 1) == 0 && (y & 1) == (x & 2) >> 1)) plot(0xb2, x, y);
			plot(0xdb, x, y);
			if (y > CELL_H / 2) plot(0xdc, x, y);
			if (x < CELL_W / 2) plot(0xdd, x, y);
			if (x >= CELL_W / 2) plot(0xde, x, y);
			if (y <= CELL_H / 2) plot(0xdf, x, y);
			if (x >= 1 && x <= 4 && y >= 3 && y <= 7) plot(0xfe, x, y);
		}
	for (int i = 0; i < 40; i++)
		draw_box(0xb3 + i, box_arms[i]);
}

static unsigned word(const uint8_t *p) { return p[0] << 8 | p[1]; }

/* Copy MacRoman character mac of the strike into console glyph ch. */
static void copy_glyph(const uint8_t *s, int ch, unsigned mac)
{
	unsigned last = word(s + 4), rows = word(s + 14), stride = 2 * word(s + 24);
	int kern = (int16_t)word(s + 8);
	const uint8_t *bits = s + 26, *loc = bits + stride * rows;
	const uint8_t *owt = s + 16 + 2 * word(s + 16);
	if (mac > last || word(owt + 2 * mac) == 0xffff)
		mac = last + 1;	/* the font's missing-character box */
	unsigned l = word(loc + 2 * mac), r = word(loc + 2 * mac + 2);
	int off = (word(owt + 2 * mac) >> 8) + kern;
	for (unsigned y = 0; y < rows; y++)
		for (unsigned x = l; x < r; x++)
			if (bits[y * stride + x / 8] >> (7 - x % 8) & 1)
				plot(ch, off + (int)(x - l), y);
}

/* The strike is Monaco 9 when every character is 6 pixels wide. */
static int check_strike(const uint8_t *s)
{
	unsigned last = word(s + 4), rows = word(s + 14), stride = 2 * word(s + 24);
	if (word(s) != 0x9001 || word(s + 2) || last < 126 || last > 254 || rows != CELL_H ||
	    word(s + 6) != CELL_W || word(s + 18) + word(s + 20) != rows)
		return 0;
	unsigned owt = 16 + 2 * word(s + 16);
	if (26 + stride * rows + 2 * (last + 3) > owt || owt + 2 * (last + 2) > STRIKE_SIZE)
		return 0;
	const uint8_t *loc = s + 26 + stride * rows;
	for (unsigned ch = 0; ch <= last + 1; ch++) {
		unsigned l = word(loc + 2 * ch), r = word(loc + 2 * ch + 2), m = word(s + owt + 2 * ch);
		if (r < l || r > stride * 8 || r - l > CELL_W)
			return 0;
		if (m != 0xffff && (((m & 255) != CELL_W && (m & 255)) || (int)(m >> 8) + (int16_t)word(s + 8) + (int)(r - l) > CELL_W))
			return 0;
	}
	return 1;
}

/* Lay out the console glyphs from a checked Monaco 9 strike. */
static void build_font(const uint8_t *strike)
{
	memset(font, 0, sizeof font);
	for (unsigned ch = 0; ch < 256; ch++) {
		unsigned uni = ch >= 0x80 ? cp437_high[ch - 0x80] : ch < 0x20 ? cp437_low[ch] : ch;
		if (ch == 0x7f) uni = 0;
		if (uni >= 0x20 && uni < 0x7f) {
			copy_glyph(strike, ch, uni);
			continue;
		}
		for (unsigned m = 0; uni && m < 128; m++)
			if (macroman_high[m] == uni) {
				copy_glyph(strike, ch, 0x80 + m);
				break;
			}
	}
	draw_blocks();
}

static int load_font(int tty)
{
	uint8_t strike[STRIKE_SIZE], id[4];
	int fd = open("/etc/macbox/ROM", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return 0;
	int ok = pread(fd, id, 4, 0) == 4 && !memcmp(id, "\xf1\xac\xad\x13", 4) &&
		 pread(fd, strike, sizeof strike, STRIKE_OFFSET) == sizeof strike && check_strike(strike);
	close(fd);
	if (!ok)
		return 0;
	build_font(strike);
	struct console_font_op op = {
		.op = KD_FONT_OP_SET, .width = CELL_W, .height = CELL_H, .charcount = 256, .data = font,
	};
	if (ioctl(tty, KDFONTOP, &op) < 0) {
		perror("console-font: KDFONTOP");
		return 0;
	}
	return 1;
}

/* A light palette: the console's default colours are entry 0 for the
 * background and 7 for the text; bold text uses 15. */
static const char light_palette[] =
	"\033]P0ffffff\033]P1b00000\033]P2007000\033]P3905000"
	"\033]P40000b0\033]P5a000a0\033]P6007878\033]P7000000"
	"\033]P8707070\033]P9e00000\033]PA009000\033]PBa07000"
	"\033]PC0000ff\033]PDd000d0\033]PE009898\033]PF000000";

static int fb_depth(void)
{
	struct fb_var_screeninfo var;
	int fd = open("/dev/fb0", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return 0;
	int depth = ioctl(fd, FBIOGET_VSCREENINFO, &var) < 0 ? 0 : var.bits_per_pixel;
	close(fd);
	return depth;
}

int console_font_main(int argc, char **argv)
{
	(void)argc;
	(void)argv;
	int tty = open("/dev/tty1", O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (tty < 0) {
		perror("console-font: /dev/tty1");
		return 1;
	}
	int font_ok = load_font(tty);
	int depth = fb_depth();
	/* fbcon takes the console palette only at 4 bits per pixel and up. */
	const char *colours = depth >= 4 ? light_palette : depth ? "\033[?5h" : "";
	if (write(tty, colours, strlen(colours)) < 0)
		perror("console-font: colours");
	close(tty);
	printf("  console: %s, black on white\n", font_ok ? "Monaco 9 from the ROM" : "kernel font");
	return 0;
}
