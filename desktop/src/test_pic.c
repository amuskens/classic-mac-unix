/*
 * test_pic.c - host test of the picture decoders (pic.h):
 *   test_pic DIR [SHOTS]
 * decodes every file in DIR (desktop/tests/pics, made by tools/mkpics.py)
 * and compares it with its reference, NAME.ppm or NAME.pgm for a file
 * NAME.case.ext. Then it damages each file in many ways and decodes it
 * again: nothing may crash (build with -fsanitize=address to be sure).
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "pic.h"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static uint8_t *slurp(const char *dir, const char *name, size_t *n)
{
	char path[1024];
	snprintf(path, sizeof path, "%s/%s", dir, name);
	FILE *f = fopen(path, "rb");
	if (!f) return NULL;
	fseek(f, 0, SEEK_END);
	*n = ftell(f);
	rewind(f);
	uint8_t *p = malloc(*n + 1);
	if (fread(p, 1, *n, f) != *n) { free(p); p = NULL; }
	fclose(f);
	return p;
}

/* A reference: binary PGM or PPM with maxval 255, as R, G, B bytes. */
static uint8_t *reference(const char *dir, const char *name, int *w, int *h)
{
	char file[300];
	size_t n;
	uint8_t *d = NULL;
	int gray = 0, max, used;
	snprintf(file, sizeof file, "%s.ppm", name);
	if (!(d = slurp(dir, file, &n))) {
		snprintf(file, sizeof file, "%s.pgm", name);
		d = slurp(dir, file, &n);
		gray = 1;
	}
	if (!d || sscanf((char *)d, "P%*c %d %d %d%n", w, h, &max, &used) != 3) return NULL;
	uint8_t *rgb = malloc((size_t)*w * *h * 3), *p = d + used + 1;
	for (int i = 0; i < *w * *h; i++)
		for (int c = 0; c < 3; c++) rgb[3 * i + c] = gray ? p[i] : p[3 * i + c];
	free(d);
	return rgb;
}

static void pixel(const Pic *p, int x, int y, int out[3])
{
	if (p->gray) out[0] = out[1] = out[2] = p->px[(size_t)y * p->w + x];
	else {
		unsigned c = ((const uint16_t *)p->px)[(size_t)y * p->w + x], r = c >> 11, g = c >> 5 & 63, b = c & 31;
		out[0] = r << 3 | r >> 2;
		out[1] = g << 2 | g >> 4;
		out[2] = b << 3 | b >> 2;
	}
}

static void decode_all(const char *dir, const char *name)
{
	const char *dot = strchr(name, '.'), *ext = strrchr(name, '.');
	if (!dot || dot == name) return;
	char base[200];
	snprintf(base, sizeof base, "%.*s", (int)(dot - name), name);
	size_t n;
	uint8_t *d = slurp(dir, name, &n);
	int kind = d ? pic_sniff(d, n, name, NULL) : 0, rw, rh;
	CHECK(kind, "%s: not recognised", name);
	uint8_t *ref = reference(dir, base, &rw, &rh);
	if (!kind || !ref) { CHECK(ref != NULL, "%s: no reference", name); free(d); return; }
	PicSink s = { .max_bytes = 1 << 20 };
	int rc = pic_decode(kind, d, n, 0, &s);
	CHECK(!rc && !s.partial, "%s: %s", name, s.err ? s.err : "damaged");
	if (!rc) {
		int lossy = !strcmp(ext, ".jpg"), paint = kind == PIC_PAINT;
		CHECK(paint || (s.pic.w == rw && s.pic.h == rh), "%s: %dx%d, expected %dx%d", name, s.pic.w, s.pic.h, rw, rh);
		long sum = 0, worst = 0;
		if (paint || (s.pic.w == rw && s.pic.h == rh)) {
			for (int y = 0; y < rh; y++)
				for (int x = 0; x < rw; x++) {
					int got[3];
					pixel(&s.pic, x, y, got);
					for (int c = 0; c < 3; c++) {
						/* The stored picture has five or six bits a channel. */
						int want = ref[(y * rw + x) * 3 + c];
						if (!s.pic.gray) want = c == 1 ? (want & ~3) | want >> 6 : (want & ~7) | want >> 5;
						int e = abs(got[c] - want);
						sum += e;
						if (e > worst) worst = e;
					}
				}
			long mean100 = sum * 100 / (rw * rh * 3);
			if (lossy) CHECK(mean100 < 400 && worst < 64, "%s: mean error %ld/100, worst %ld", name, mean100, worst);
			else CHECK(!worst, "%s: mean error %ld/100, worst %ld (lossless)", name, mean100, worst);
			printf("  %-26s %-16s %dx%d %s err %ld.%02ld max %ld\n", name, pic_kind_name(kind), s.pic.w, s.pic.h,
			       s.pic.gray ? "gray" : "rgb ", mean100 / 100, mean100 % 100, worst);
		}
	}
	pic_free(&s.pic);
	/* Reduced on the way in: a quarter of the memory, then a small area. */
	PicSink q = { .max_bytes = rw * rh / 2 };
	if (!pic_decode(kind, d, n, 0, &q)) {
		CHECK((long)q.pic.w * q.pic.h * (q.pic.gray ? 1 : 2) <= rw * rh / 2 || kind == PIC_PAINT, "%s: not reduced to fit", name);
		pic_free(&q.pic);
	}
	PicSink t = { .max_bytes = 1 << 20, .want_w = 13, .want_h = 13 };
	if (!pic_decode(kind, d, n, 0, &t)) {
		int fw, fh;
		pic_fit(t.pic.full_w, t.pic.full_h, 13, 13, &fw, &fh);
		CHECK(t.pic.w >= fw && t.pic.w < 2 * fw + 2 && t.pic.h >= fh, "%s: %dx%d for an area of 13", name, t.pic.w, t.pic.h);
		if (kind != PIC_PAINT && t.pic.w < rw) {
			/* The middle keeps about the colour it had. */
			int got[3], k = rw / t.pic.w ? rw / t.pic.w : 1, x = t.pic.w / 2, y = t.pic.h / 2;
			pixel(&t.pic, x, y, got);
			long want[3] = { 0, 0, 0 }, cnt = 0;
			int scale_num = rw, scale_den = t.pic.w;
			for (int sy = y * scale_num / scale_den; sy < (y + 1) * scale_num / scale_den && sy < rh; sy++)
				for (int sx = x * scale_num / scale_den; sx < (x + 1) * scale_num / scale_den && sx < rw; sx++, cnt++)
					for (int c = 0; c < 3; c++) want[c] += ref[(sy * rw + sx) * 3 + c];
			(void)k;
			if (!strncmp(base, "smooth", 6) && cnt)
				for (int c = 0; c < 3; c++)
					CHECK(labs(want[c] / cnt - got[c]) < 24, "%s: reduced middle %d, expected %ld", name, got[c], want[c] / cnt);
		}
		pic_free(&t.pic);
	}
	/* Damage: cut short, and bytes changed. Only must not crash or hang. */
	uint8_t *bad = malloc(n + 1);
	unsigned seed = 12345;
	for (int round = 0; round < 300; round++) {
		size_t len = n;
		memcpy(bad, d, n);
		if (round < 60) len = n * round / 60;
		else
			for (int k = 0; k < 1 + round % 5; k++) {
				seed = seed * 1103515245 + 12345;
				size_t at = (seed >> 8) % n;
				seed = seed * 1103515245 + 12345;
				bad[at] = round % 3 ? seed >> 16 : bad[at] ^ (1 << (seed >> 16 & 7));
			}
		PicSink b = { .max_bytes = 1 << 18 };
		int k2 = pic_sniff(bad, len, name, NULL);
		if (k2 && !pic_decode(k2, bad, len, 0, &b)) pic_free(&b.pic);
	}
	free(bad);
	free(ref);
	free(d);
}

static void draw_test(const char *dir, const char *shots)
{
	size_t n;
	uint8_t *d = slurp(dir, "smooth.rgb.png", &n);
	if (!d) return;
	PicSink s = { .max_bytes = 1 << 20 };
	if (pic_decode(PIC_PNG, d, n, 0, &s)) { CHECK(0, "draw: no picture"); return; }
	palette_init();
	enum { SW = 240, SH = 200 };
	static uint8_t pix[SW * SH];
	for (int mode = 0; mode < 3; mode++) {
		Surface sf;
		surface_init(&sf, pix, SW, SH, SW);
		gfx_screen_bits = mode == 2 ? 2 : 8;
		gfx_screen_gray = mode != 0;
		gfx_fill(&sf, rect_make(0, 0, SW, SH), C_GRAY2);
		/* 3x, each quarter turn, and a clipped copy */
		pic_draw(&sf, &s.pic, 4, 4, 52 * 2, 37 * 2, 0, sf.clip);
		pic_draw(&sf, &s.pic, 120, 4, 37 * 2, 52 * 2, 1, sf.clip);
		pic_draw(&sf, &s.pic, 4, 90, 52 * 2, 37 * 2, 2, sf.clip);
		pic_draw(&sf, &s.pic, 120, 115, 37, 52, 3, sf.clip);
		pic_draw(&sf, &s.pic, 170, 115, 52, 37, 0, rect_make(180, 120, 20, 20));
		if (mode == 0) {
			/* Dithering keeps the average colour of the 2x copy. */
			long got[3] = { 0, 0, 0 }, want[3] = { 0, 0, 0 };
			for (int y = 0; y < 74; y++)
				for (int x = 0; x < 104; x++) {
					int p[3];
					pixel(&s.pic, x / 2, y / 2, p);
					for (int c = 0; c < 3; c++) {
						want[c] += p[c];
						got[c] += desk_palette[pix[(y + 4) * SW + x + 4]][c];
					}
				}
			for (int c = 0; c < 3; c++)
				CHECK(labs(got[c] - want[c]) / (74 * 104) < 6, "draw: average %ld, expected %ld", got[c] / (74 * 104), want[c] / (74 * 104));
			/* Turned a quarter: the picture's top-left is at the top right. */
			int a = pix[4 * SW + 4], b = pix[(4 + 1) * SW + 120 + 72];
			CHECK(desk_palette[a][0] < 60 && desk_palette[b][0] < 60 && desk_palette[b][1] < 60, "draw: turn");
			CHECK(pix[118 * SW + 175] == C_GRAY2 && pix[125 * SW + 185] != C_GRAY2, "draw: clip");
		}
		if (shots) {
			char path[1024];
			snprintf(path, sizeof path, "%s/pic-draw-%d.ppm", shots, mode);
			FILE *f = fopen(path, "wb");
			if (f) {
				fprintf(f, "P6\n%d %d\n255\n", SW, SH);
				for (int i = 0; i < SW * SH; i++) fwrite(desk_palette[pix[i]], 1, 3, f);
				fclose(f);
			}
		}
	}
	gfx_screen_bits = 8;
	gfx_screen_gray = 0;
	Pic half;
	CHECK(!pic_reduce(&s.pic, 2, &half) && half.w == 26 && half.h == 19, "reduce");
	pic_free(&half);
	pic_free(&s.pic);
	free(d);
}

int main(int argc, char **argv)
{
	if (argc < 2) return 2;
	DIR *dir = opendir(argv[1]);
	if (!dir) { perror(argv[1]); return 2; }
	struct dirent *e;
	int count = 0;
	while ((e = readdir(dir)))
		if (e->d_name[0] != '.') { decode_all(argv[1], e->d_name); count++; }
	closedir(dir);
	CHECK(count >= 30, "only %d pictures in %s", count, argv[1]);
	draw_test(argv[1], argc > 2 ? argv[2] : NULL);
	printf("test_pic: %d files, %d failures\n", count, failures);
	return failures != 0;
}
