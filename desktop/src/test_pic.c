/*
 * test_pic.c - host test of the picture decoders (pic.h):
 *   test_pic DIR [SHOTS]
 * decodes every file in DIR (desktop/tests/pics, made by tools/mkpics.py)
 * and compares it with its reference, NAME.ppm or NAME.pgm for a file
 * NAME.case.ext. Then it damages each file in many ways and decodes it
 * again: nothing may crash (build with -fsanitize=address to be sure).
 * Last come files written here byte by byte to be hostile: sizes that
 * overflow, positions past the end, and small files that ask for a great
 * deal of work.
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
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

/* ------------------------------------------------------- hostile files */

typedef struct {
	uint8_t *d;
	size_t n, cap;
} Buf;

static void put(Buf *b, const void *p, size_t n)
{
	if (b->n + n > b->cap) {
		b->cap = (b->n + n) * 2 + 256;
		b->d = realloc(b->d, b->cap);
	}
	memcpy(b->d + b->n, p, n);
	b->n += n;
}
static void fill(Buf *b, size_t count, int value)
{
	while (count--) put(b, &(uint8_t){ value }, 1);
}
static void be16(Buf *b, unsigned v) { put(b, (uint8_t[]){ v >> 8, v }, 2); }
static void be32(Buf *b, uint32_t v) { put(b, (uint8_t[]){ v >> 24, v >> 16, v >> 8, v }, 4); }
static void le16(Buf *b, unsigned v) { put(b, (uint8_t[]){ v, v >> 8 }, 2); }
static void le32(Buf *b, uint32_t v) { put(b, (uint8_t[]){ v, v >> 8, v >> 16, v >> 24 }, 4); }
static void rect(Buf *b, int t, int l, int bo, int r) { be16(b, t), be16(b, l), be16(b, bo), be16(b, r); }

/* A version 2 picture with this frame, without the 512 bytes a picture
 * file starts with: size, frame, version, and a header that is not the
 * extended one. */
static void pict_head(Buf *b, int t, int l, int bo, int r)
{
	b->n = 0;
	be16(b, 0);
	rect(b, t, l, bo, r);
	be16(b, 0x0011), be16(b, 0x02ff);
	be16(b, 0x0c00), be32(b, 0xffffffff), fill(b, 20, 0);
}

/* BitsRect: a one-bit bitmap of w x h, all of it drawn into dst. Its rows
 * follow. */
static void pict_bits(Buf *b, int rowbytes, int w, int h, int dt, int dl, int db, int dr)
{
	be16(b, 0x0090), be16(b, rowbytes);
	rect(b, 0, 0, h, w), rect(b, 0, 0, h, w), rect(b, dt, dl, db, dr);
	be16(b, 0);	/* srcCopy */
}

static int decode(int kind, const Buf *b, long max, PicSink *s)
{
	/* A copy of exactly the file's size, so that the sanitizer sees a
	 * read past its end. */
	uint8_t *exact = malloc(b->n ? b->n : 1);
	memcpy(exact, b->d, b->n);
	*s = (PicSink){ .max_bytes = max };
	int rc = pic_decode(kind, exact, b->n, 0, s);
	free(exact);
	return rc;
}

static void hostile_pict(void)
{
	Buf b = { 0 };
	PicSink s;
	/* A frame of 46341 x 46341: its 16-bit pixels are 9,266 bytes in a
	 * 32-bit size_t. It is refused as a size, before anything is
	 * allocated for it, and its size is not reported either. */
	pict_head(&b, -23170, -23170, 23171, 23171);
	pict_bits(&b, 1, 8, 8, 0, 0, 8, 8), fill(&b, 8, 0xff);
	be16(&b, 0x00ff);
	int rc = decode(PIC_PICT, &b, 1 << 20, &s);
	CHECK(rc && s.err && strstr(s.err, "size"), "PICT 46341 x 46341: %s", rc ? s.err : "decoded");
	s = (PicSink){ .probe = 1 };
	CHECK(pic_decode(PIC_PICT, b.d, b.n, 0, &s), "PICT 46341 x 46341: probed as %d x %d", s.pic.full_w, s.pic.full_h);
	pict_head(&b, 0, 0, 30000, 30001);
	be16(&b, 0x00ff);
	rc = decode(PIC_PICT, &b, 1 << 20, &s);
	CHECK(rc && s.err && strstr(s.err, "size"), "PICT 30001 wide: %s", rc ? s.err : "decoded");

	/* An opcode whose data ends at the end of a file of odd length: the
	 * reader steps to the next even position, one past the end. What
	 * lies in memory after the file (here: a bitmap that paints the
	 * frame black) must not be read as more of it. */
	pict_head(&b, 0, 0, 8, 8);
	be16(&b, 0x00a1), be16(&b, 0), be16(&b, 1), fill(&b, 1, 0);	/* a long comment of one byte */
	size_t len = b.n;
	CHECK(len & 1, "PICT: the test file has an even length");
	fill(&b, 1, 0);
	pict_bits(&b, 1, 8, 8, 0, 0, 8, 8), fill(&b, 8, 0xff);
	be16(&b, 0x00ff);
	fill(&b, 64, 0);
	s = (PicSink){ .max_bytes = 1 << 20 };
	rc = pic_decode(PIC_PICT, b.d, len, 0, &s);
	CHECK(rc, "PICT: %d rows read from beyond the end of the file", s.got);
	pic_free(&s.pic);
	b.n = len;
	if (!decode(PIC_PICT, &b, 1 << 20, &s)) pic_free(&s.pic);

	/* A frame one pixel wide and 2000 tall, and one bitmap row drawn 44
	 * times into a destination 65535 wide over all of its height: only
	 * the one column inside the frame is work. (Opcodes start at even
	 * positions, so each odd row has a byte after it.) */
	pict_head(&b, 0, 0, 2000, 1);
	for (int i = 0; i < 44; i++) pict_bits(&b, 1, 8, 1, 0, -32768, 2000, 32767), fill(&b, 1, 0xff), fill(&b, 1, 0);
	be16(&b, 0x00ff);
	clock_t t0 = clock();
	rc = decode(PIC_PICT, &b, 1 << 20, &s);
	double took = (double)(clock() - t0) / CLOCKS_PER_SEC;
	CHECK(!rc && !s.partial && s.pic.w == 1 && s.pic.h == 2000 && !s.pic.gray && ((uint16_t *)s.pic.px)[1999] == 0, "PICT: a stretched row");
	CHECK(took < 0.5, "PICT: %d bytes took %.1f s of work outside the frame", (int)b.n, took);
	pic_free(&s.pic);

	/* The frame painted over 400 times by 15 KiB: it stops, and says the
	 * picture is not whole. A few layers are an ordinary picture. */
	for (int ops = 4; ops <= 400; ops *= 100) {
		pict_head(&b, 0, 0, 64, 64);
		for (int i = 0; i < ops; i++) pict_bits(&b, 1, 8, 8, 0, 0, 64, 64), fill(&b, 8, i & 1 ? 0 : 0xff);
		be16(&b, 0x00ff);
		rc = decode(PIC_PICT, &b, 1 << 20, &s);
		if (ops == 4) CHECK(!rc && !s.partial && ((uint16_t *)s.pic.px)[0] == 0xffff, "PICT: four layers");
		else CHECK(rc || s.partial, "PICT: %d layers were all painted", ops);
		pic_free(&s.pic);
	}

	/* One row of eight pixels, 10100101, drawn 16 wide and 2 high, its
	 * left quarter outside the frame: each pixel twice, from the third
	 * on, in both rows. */
	pict_head(&b, 0, 0, 2, 12);
	pict_bits(&b, 1, 8, 1, 0, -4, 2, 12), fill(&b, 1, 0xa5), fill(&b, 1, 0);
	be16(&b, 0x00ff);
	rc = decode(PIC_PICT, &b, 1 << 20, &s);
	CHECK(!rc && !s.partial && s.pic.w == 12 && s.pic.h == 2 && !s.pic.gray, "PICT: a row drawn twice as wide");
	for (int i = 0; !rc && i < 24; i++) {
		static const uint8_t ink[6] = { 1, 0, 0, 1, 0, 1 };
		unsigned v = ((uint16_t *)s.pic.px)[i];
		CHECK(v == (ink[i % 12 / 2] ? 0 : 0xffff), "PICT: a row drawn twice as wide: pixel %d of row %d is %04x", i % 12, i / 12, v);
	}
	pic_free(&s.pic);

	/* A frame of a million pixels and four bitmaps of one row, each drawn
	 * over all of it: 160 bytes. The frame is painted once for any file;
	 * the three times more are not what 160 bytes account for. */
	pict_head(&b, 0, 0, 1000, 1000);
	for (int i = 0; i < 4; i++) pict_bits(&b, 1, 8, 1, 0, 0, 1000, 1000), fill(&b, 1, 0xff), fill(&b, 1, 0);
	be16(&b, 0x00ff);
	rc = decode(PIC_PICT, &b, 1 << 20, &s);
	CHECK(!rc && s.partial && s.pic.px && ((uint16_t *)s.pic.px)[0] == 0,
	      "PICT: %d bytes painted a million pixels four times (%s)", (int)b.n, rc ? "refused" : s.partial ? "damaged" : "whole");
	pic_free(&s.pic);
	/* Two bitmaps that do hold the frame's rows, black and then white,
	 * are a whole picture: their bytes account for the second one. */
	pict_head(&b, 0, 0, 600, 600);
	for (int i = 0; i < 2; i++) {
		pict_bits(&b, 75, 600, 600, 0, 0, 600, 600);
		for (int y = 0; y < 600; y++) put(&b, (uint8_t[]){ 2, 257 - 75, i ? 0 : 0xff }, 3);
	}
	be16(&b, 0x00ff);
	rc = decode(PIC_PICT, &b, 1 << 20, &s);
	CHECK(!rc && !s.partial && s.pic.px && ((uint16_t *)s.pic.px)[600 * 600 - 1] == 0xffff, "PICT: two whole layers in %d bytes", (int)b.n);
	pic_free(&s.pic);

	/* 30000 packed rows of no bytes at all, each to be cleared to 32767
	 * bytes: 60 KiB that ask for a gigabyte of rows. */
	pict_head(&b, 0, 0, 8, 8);
	pict_bits(&b, 0x7fff, 8, 30000, 0, 0, 8, 8), fill(&b, 2 * 30000, 0);
	be16(&b, 0x00ff);
	rc = decode(PIC_PICT, &b, 1 << 20, &s);
	CHECK(rc || s.partial, "PICT: 30000 empty rows were all unpacked");
	pic_free(&s.pic);
	free(b.d);
}

static void jpeg_scan(Buf *b, int ss, int se, int ahal)
{
	put(b, (uint8_t[]){ 0xff, 0xda, 0, 8, 1, 1, 0x00, ss, se, ahal }, 10);
}

static void hostile_jpeg(void)
{
	Buf b = { 0 };
	PicSink s;
	/* 30000 x 30000 in one component, a restart after every block and no
	 * data: 31 bytes. Nothing of it can be decoded; before, each restart
	 * forgot that the data had run out and 14 million blocks were. */
	put(&b, (uint8_t[]){ 0xff, 0xd8, 0xff, 0xc0, 0, 11, 8, 0x75, 0x30, 0x75, 0x30, 1, 1, 0x11, 0 }, 15);
	put(&b, (uint8_t[]){ 0xff, 0xdd, 0, 4, 0, 1 }, 6);
	jpeg_scan(&b, 0, 63, 0);
	int rc = decode(PIC_JPEG, &b, 1 << 20, &s);
	CHECK(rc || s.partial, "JPEG: %d bytes and no data decoded as %d x %d", (int)b.n, s.pic.w, s.pic.h);
	pic_free(&s.pic);

	/* Wider than a picture may be: refused where its size is read, also
	 * when only the size is asked for. */
	b.n = 0;
	put(&b, (uint8_t[]){ 0xff, 0xd8, 0xff, 0xc2, 0, 11, 8, 0, 16, 0x75, 0x31, 1, 1, 0x11, 0 }, 15);
	jpeg_scan(&b, 0, 0, 0), fill(&b, 64, 0);
	rc = decode(PIC_JPEG, &b, 1 << 20, &s);
	CHECK(rc && s.err && strstr(s.err, "size"), "JPEG 30001 wide: %s", rc ? s.err : "decoded");
	s = (PicSink){ .probe = 1 };
	CHECK(pic_decode(PIC_JPEG, b.d, b.n, 0, &s), "JPEG 30001 wide: probed as %d x %d", s.pic.full_w, s.pic.full_h);

	/* A progressive picture of 16384 blocks. Each of its scans says in
	 * two bytes "no more coefficients in the next 16384 blocks", which
	 * is a walk over all of them. After 20 or 100 of those a last scan
	 * raises every block's first coefficient. The walks stop at twice
	 * the picture and 64 blocks for each of the file's 2400 or 3400
	 * bytes, 11 or 15 walks, so that last scan is never read: the
	 * picture stays the flat gray it was, and is said to be damaged. */
	static const int counts[3] = { 3, 20, 100 };
	for (int k = 0; k < 3; k++) {
		int scans = counts[k];
		b.n = 0;
		put(&b, (uint8_t[]){ 0xff, 0xd8, 0xff, 0xdb, 0, 67, 0, 255 }, 8), fill(&b, 63, 1);
		put(&b, (uint8_t[]){ 0xff, 0xc2, 0, 11, 8, 4, 0, 4, 0, 1, 1, 0x11, 0 }, 13);
		/* One code of one bit: a run of 2^14 blocks, its length to follow. */
		put(&b, (uint8_t[]){ 0xff, 0xc4, 0, 20, 0x10, 1 }, 6), fill(&b, 15, 0), fill(&b, 1, 0xe0);
		for (int i = 0; i < scans; i++) jpeg_scan(&b, 1, 63, 0), fill(&b, 2, 0);
		jpeg_scan(&b, 0, 0, 0x10), fill(&b, 2048, 0xfe);
		put(&b, (uint8_t[]){ 0xff, 0xd9 }, 2);
		rc = decode(PIC_JPEG, &b, 2 << 20, &s);
		int v = !rc && s.pic.px && s.pic.gray && s.pic.w == 1024 ? s.pic.px[0] : -1;
		/* A few scans are an ordinary picture, and all of it is read. */
		if (scans == 3) CHECK(v == 160 && !s.partial, "JPEG: three scans and a refinement give %d, not 160%s", v, s.partial ? ", damaged" : "");
		else
			CHECK(v == 128 && s.partial, "JPEG: %d scans over every block in %d bytes: first pixel %d, %s", scans, (int)b.n, v,
			      s.partial ? "damaged" : "not said to be damaged");
		pic_free(&s.pic);
	}

	/* A progressive picture of 16384 blocks whose first scan has data for
	 * half of them (a bit each) and then the file ends: what there is of
	 * it is shown, and it is said to be damaged, as a sequential picture
	 * cut off is. */
	b.n = 0;
	put(&b, (uint8_t[]){ 0xff, 0xd8, 0xff, 0xdb, 0, 67, 0, 255 }, 8), fill(&b, 63, 1);
	put(&b, (uint8_t[]){ 0xff, 0xc2, 0, 11, 8, 4, 0, 4, 0, 1, 1, 0x11, 0 }, 13);
	put(&b, (uint8_t[]){ 0xff, 0xc4, 0, 20, 0x00, 1 }, 6), fill(&b, 15, 0), fill(&b, 1, 0);
	jpeg_scan(&b, 0, 0, 0), fill(&b, 1024, 0);
	rc = decode(PIC_JPEG, &b, 2 << 20, &s);
	CHECK(!rc && s.partial && s.pic.px && s.pic.px[0] == 128, "JPEG: half of a progressive picture's first scan: %s",
	      rc ? "refused" : s.partial ? "damaged" : "not said to be damaged");
	pic_free(&s.pic);
	free(b.d);
}

static void hostile_others(void)
{
	Buf b = { 0 };
	PicSink s;
	/* BMP: a header said to be 4 GiB long in a file of 58 bytes. In 32
	 * bits the palette that follows it would begin before the file. */
	put(&b, "BM", 2), le32(&b, 58), le32(&b, 0), le32(&b, 54);
	le32(&b, 0xffffffee), le32(&b, 1), le32(&b, 1), le16(&b, 1), le16(&b, 8), fill(&b, 24, 0);
	fill(&b, 4, 0);
	int rc = decode(PIC_BMP, &b, 1 << 20, &s);
	CHECK(rc, "BMP: a header of 4 GiB in 58 bytes was read");
	pic_free(&s.pic);
	/* BMP, run-length coded: 16,843,009 moves of 255 columns to the right
	 * bring a 32-bit column counter round to one before the row, one more
	 * to its start, and the run after them would be written there (and
	 * with fewer moves, before the picture's memory). The column stays at
	 * the row's end, so the run is not drawn. 67 MB of file. */
	b.n = 0;
	put(&b, "BM", 2), le32(&b, 0), le32(&b, 0), le32(&b, 54 + 1024);
	le32(&b, 40), le32(&b, 16), le32(&b, 16), le16(&b, 1), le16(&b, 8), le32(&b, 1), fill(&b, 20, 0);
	fill(&b, 4, 0), fill(&b, 4, 255), fill(&b, 4 * 254, 0);
	{
		size_t moves = 16843009, at = b.n;
		fill(&b, moves * 4, 0);
		for (size_t i = 0; i < moves; i++) b.d[at + 4 * i + 1] = 2, b.d[at + 4 * i + 2] = 255;
		put(&b, (uint8_t[]){ 0, 2, 1, 0, 4, 1, 0, 1 }, 8);
		rc = decode(PIC_BMP, &b, 1 << 20, &s);
		size_t lit = 0, px = rc ? 0 : (size_t)s.pic.w * s.pic.h * (s.pic.gray ? 1 : 2);
		for (size_t i = 0; i < px; i++) lit += s.pic.px[i] != 0;
		CHECK(!rc && s.pic.w == 16 && !lit, "BMP: a run after the column counter came round was drawn (rc %d, %d bytes lit)", rc, (int)lit);
		if (!rc) pic_free(&s.pic);
	}
	/* TIFF: offsets within a few bytes of 4 GiB, as the first directory
	 * and as where an entry keeps its values. On this host they are only
	 * far outside the file; test_bounds tries them at 32 bits. */
	b.n = 0;
	put(&b, "II*\0", 4), le32(&b, 0xfffffffe);
	CHECK(decode(PIC_TIFF, &b, 1 << 20, &s), "TIFF: a directory at 4 GiB");
	b.n = 0;
	put(&b, "II*\0", 4), le32(&b, 8), le16(&b, 4);
	le16(&b, 256), le16(&b, 4), le32(&b, 1), le32(&b, 4);
	le16(&b, 257), le16(&b, 4), le32(&b, 1), le32(&b, 4);
	le16(&b, 273), le16(&b, 4), le32(&b, 0x40000000), le32(&b, 0xfffffffc);
	le16(&b, 279), le16(&b, 4), le32(&b, 0x40000000), le32(&b, 0xfffffffd);
	le32(&b, 0);
	if (!decode(PIC_TIFF, &b, 1 << 20, &s)) pic_free(&s.pic);
	free(b.d);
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
	hostile_pict();
	hostile_jpeg();
	hostile_others();
	printf("test_pic: %d files, %d failures\n", count, failures);
	return failures != 0;
}
