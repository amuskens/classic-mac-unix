// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * fbcolors - does the frame buffer's colour table (CLUT) take the colours
 * Linux loads, and does a depth change work? For a card's palette driver
 * (kernel patch 0220, RasterOps ColorBoard 264) and depth driver (0222).
 *
 *   fbcolors [-d BPP] [-s SECONDS]
 *
 * Run it as root on the real Mac with desk stopped (kill -STOP $(pidof desk)
 * or from the console before desk starts). It switches the console to
 * graphics mode, keeps a copy of the screen, then
 *   -d BPP    asks the driver for BPP bits a pixel (FBIOPUT_VSCREENINFO)
 *             and says what it got; the old depth comes back at the end;
 *   draws one bar for each pixel value (a 16 x 16 grid at 8 bpp), loads a
 *   palette with FBIOPUTCMAP and prints what the screen must show;
 *   waits SECONDS (default 10), puts the screen, the depth and text mode
 *   back.
 * The palette: at 2 and 4 bpp, bars left to right are white, red, green,
 * blue, yellow, cyan, magenta, then greys getting darker, black last (4
 * bpp; at 2 bpp white, red, green, black). At 8 bpp red grows from left
 * to right, green from top to bottom, and blue is half on: top left dark
 * blue, top right purple, bottom left cyan-green, bottom right light. At
 * 1 bpp (no palette in fbdev) the left bar is white and the right black.
 * Wrong colours, or colours in the wrong bars, mean the CLUT address,
 * byte lane or index order is wrong; bars in the wrong places or a torn
 * screen after -d mean the depth register or row layout is.
 *
 * Built static for m68k by scripts/build-in-container.sh, like every
 * macbox/<name>.c.
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static void put(uint8_t *row, int x, int bpp, unsigned v)
{
	int bit = x * bpp, shift = 8 - bpp - bit % 8;
	uint8_t mask = ((1u << bpp) - 1) << shift;
	row[bit / 8] = (row[bit / 8] & ~mask) | (v << shift & mask);
}

int main(int argc, char **argv)
{
	int want = 0, secs = 10, c;
	while ((c = getopt(argc, argv, "d:s:")) != -1) {
		if (c == 'd') want = atoi(optarg);
		else if (c == 's') secs = atoi(optarg);
		else { fprintf(stderr, "usage: fbcolors [-d BPP] [-s SECONDS]\n"); return 2; }
	}
	int fd = open("/dev/fb0", O_RDWR), tty = open("/dev/tty0", O_RDWR);
	struct fb_var_screeninfo var, old;
	struct fb_fix_screeninfo fix;
	if (fd < 0 || ioctl(fd, FBIOGET_VSCREENINFO, &old) < 0 || ioctl(fd, FBIOGET_FSCREENINFO, &fix) < 0) {
		perror("/dev/fb0");
		return 1;
	}
	printf("fb0 \"%s\": %ux%u, %u bpp, %u bytes a row, visual %u, at 0x%08lx\n", fix.id,
	       old.xres, old.yres, old.bits_per_pixel, fix.line_length, fix.visual, fix.smem_start);
	size_t len = fix.smem_len, pg = fix.smem_start & 4095;
	uint8_t *map = mmap(NULL, len + pg, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	uint8_t *save = malloc(len);
	if (map == MAP_FAILED || !save) { perror("mmap"); return 1; }
	uint8_t *fb = map + pg;
	if (tty >= 0) ioctl(tty, KDSETMODE, KD_GRAPHICS);
	memcpy(save, fb, len);
	static uint16_t sr[256], sg[256], sb[256];
	struct fb_cmap saved = { 0, old.bits_per_pixel <= 8 ? 1u << old.bits_per_pixel : 0, sr, sg, sb, NULL };
	int have_saved = saved.len && !ioctl(fd, FBIOGETCMAP, &saved);
	var = old;
	if (want && want != (int)old.bits_per_pixel) {
		var.bits_per_pixel = want;
		var.activate = FB_ACTIVATE_NOW;
		int r = ioctl(fd, FBIOPUT_VSCREENINFO, &var);
		int e = errno;
		ioctl(fd, FBIOGET_VSCREENINFO, &var);
		ioctl(fd, FBIOGET_FSCREENINFO, &fix);
		if (r < 0) printf("-d %d: refused (%s)\n", want, strerror(e));
		else if ((int)var.bits_per_pixel != want) printf("-d %d: the driver kept %u bpp (it cannot change depth)\n", want, var.bits_per_pixel);
		else printf("-d %d: now %u bpp, %u bytes a row, visual %u\n", want, var.bits_per_pixel, fix.line_length, fix.visual);
	}
	int bpp = var.bits_per_pixel, w = var.xres, h = var.yres;
	if (bpp > 8 || (size_t)fix.line_length * h > len) {
		printf("%d bpp: direct colour, no palette to check\n", bpp);
	} else {
		int n = 1 << bpp;
		for (int y = 0; y < h; y++) {
			uint8_t *row = fb + (size_t)y * fix.line_length;
			for (int x = 0; x < w; x++)
				put(row, x, bpp, bpp == 8 ? (y * 16 / h) * 16 + x * 16 / w : x * n / w);
		}
		static const uint8_t named[7][3] = {{255,255,255},{255,0,0},{0,170,0},{0,0,255},{255,255,0},{0,255,255},{255,0,255}};
		uint16_t r[256], g[256], b[256];
		for (int i = 0; i < n; i++) {
			int R, G, B;
			if (bpp == 8) { R = (i % 16) * 17; G = (i / 16) * 17; B = 128; }
			else if (i == n - 1) R = G = B = 0;
			else if (i < 7 && (bpp == 4 || i < 3)) { R = named[i][0]; G = named[i][1]; B = named[i][2]; }
			else R = G = B = 255 - (i - 6) * 255 / (n - 7);
			r[i] = R * 0x101; g[i] = G * 0x101; b[i] = B * 0x101;
		}
		struct fb_cmap cmap = { 0, n, r, g, b, NULL };
		if (bpp == 1)
			printf("1 bpp: no palette load; left half white, right half black\n");
		else if (ioctl(fd, FBIOPUTCMAP, &cmap) < 0)
			printf("FBIOPUTCMAP: %s: no palette driver (colours are Mac OS's)\n", strerror(errno));
		else if (bpp == 8)
			printf("8 bpp: 16 x 16 squares; red grows to the right, green downwards, blue half on\n");
		else
			printf("%d bpp: %d bars: %s\n", bpp, n, bpp == 2 ? "white, red, green, black" :
			       "white, red, green, blue, yellow, cyan, magenta, 8 greys darker to the right, black");
	}
	fflush(stdout);
	sleep(secs);
	if (var.bits_per_pixel != old.bits_per_pixel) {
		old.activate = FB_ACTIVATE_NOW;
		if (ioctl(fd, FBIOPUT_VSCREENINFO, &old) < 0) perror("restoring the depth");
		ioctl(fd, FBIOGET_FSCREENINFO, &fix);
	}
	memcpy(fb, save, len);
	if (have_saved) ioctl(fd, FBIOPUTCMAP, &saved);
	if (tty >= 0) ioctl(tty, KDSETMODE, KD_TEXT);
	printf("put back: %u bpp\n", old.bits_per_pixel);
	return 0;
}
