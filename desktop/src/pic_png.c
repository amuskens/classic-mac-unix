/*
 * pic_png.c - PNG (ISO/IEC 15948): every colour type and bit depth, palette
 * and colour-key transparency, alpha (shown over white) and Adam7
 * interlacing. Checksums are not verified; gamma and colour profiles are
 * ignored.
 */
#include <stdlib.h>
#include <string.h>
#include "bounds.h"
#include "pic.h"
#include "inflate.h"

typedef struct {
	const uint8_t *d;
	size_t n, pos;		/* the next chunk to look at */
	int depth, type, channels, bits;
	uint8_t pal[256][3], alpha[256];
	int has_key;
	uint8_t key[6];
	int gray;
} Png;

/* Inflate's input: the IDAT chunks, one after another. */
static int more(Inflate *z)
{
	Png *g = z->user;
	while (span_ok(g->pos, 12, g->n)) {
		uint32_t len = pic_be32(g->d + g->pos);
		const uint8_t *type = g->d + g->pos + 4;
		if (len > g->n - g->pos - 12) return 0;
		size_t at = g->pos + 8;
		g->pos += 12 + len;
		if (!memcmp(type, "IDAT", 4)) {
			if (!len) continue;
			z->in = g->d + at;
			z->end = z->in + len;
			return 1;
		}
		if (!memcmp(type, "IEND", 4)) return 0;
	}
	return 0;
}

static inline unsigned over_white(unsigned c, unsigned a)
{
	return a == 255 ? c : a == 0 ? 255 : (c * a + 255 * (255 - a) + 127) / 255;
}

/* count pixels of an unfiltered row to gray bytes or R, G, B bytes. */
static void convert(const Png *g, const uint8_t *raw, int count, uint8_t *out)
{
	int step = g->depth / 8;
	if (g->depth < 8) {
		int max = (1 << g->depth) - 1;
		for (int i = 0; i < count; i++) {
			int bit = i * g->depth;
			unsigned v = raw[bit >> 3] >> (8 - g->depth - (bit & 7)) & max;
			if (g->type == 3) {
				unsigned a = g->alpha[v];
				*out++ = over_white(g->pal[v][0], a);
				*out++ = over_white(g->pal[v][1], a);
				*out++ = over_white(g->pal[v][2], a);
			} else *out++ = g->has_key && v == g->key[1] ? 255 : v * 255 / max;
		}
		return;
	}
	for (int i = 0; i < count; i++, raw += g->channels * step) {
		switch (g->type) {
		case 0:
			*out++ = g->has_key && !memcmp(raw, g->key + 2 - step, step) ? 255 : raw[0];
			break;
		case 2:
			if (g->has_key && (step == 2 ? !memcmp(raw, g->key, 6) :
					   raw[0] == g->key[1] && raw[1] == g->key[3] && raw[2] == g->key[5]))
				out[0] = out[1] = out[2] = 255;
			else {
				out[0] = raw[0];
				out[1] = raw[step];
				out[2] = raw[2 * step];
			}
			out += 3;
			break;
		case 3: {
			unsigned a = g->alpha[raw[0]];
			*out++ = over_white(g->pal[raw[0]][0], a);
			*out++ = over_white(g->pal[raw[0]][1], a);
			*out++ = over_white(g->pal[raw[0]][2], a);
			break;
		}
		case 4:
			*out++ = over_white(raw[0], raw[step]);
			break;
		default: {
			unsigned a = raw[3 * step];
			*out++ = over_white(raw[0], a);
			*out++ = over_white(raw[step], a);
			*out++ = over_white(raw[2 * step], a);
		}
		}
	}
}

static int unfilter(uint8_t *cur, const uint8_t *prev, int n, int bpp)
{
	uint8_t *p = cur + 1;
	switch (cur[0]) {
	case 0: break;
	case 1:
		for (int i = bpp; i < n; i++) p[i] += p[i - bpp];
		break;
	case 2:
		for (int i = 0; i < n; i++) p[i] += prev[i];
		break;
	case 3:
		for (int i = 0; i < n; i++) p[i] += ((i >= bpp ? p[i - bpp] : 0) + prev[i]) >> 1;
		break;
	case 4:
		for (int i = 0; i < n; i++) {
			int a = i >= bpp ? p[i - bpp] : 0, b = prev[i], c = i >= bpp ? prev[i - bpp] : 0;
			int pa = abs(b - c), pb = abs(a - c), pc = abs(a + b - 2 * c);
			p[i] += pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
		}
		break;
	default: return -1;
	}
	return 0;
}

int png_decode(const uint8_t *d, size_t n, PicSink *s)
{
	if (n < 33 || memcmp(d + 12, "IHDR", 4) || pic_be32(d + 8) != 13) return -1;
	Png *g = calloc(1, sizeof *g);
	Inflate *z = malloc(sizeof *z);
	uint8_t *cur = NULL, *prev = NULL, *out = NULL, *img = NULL;
	int rc = -1;
	if (!g || !z) goto done;
	uint32_t w = pic_be32(d + 16), h = pic_be32(d + 20);
	g->d = d;
	g->n = n;
	g->depth = d[24];
	g->type = d[25];
	int interlace = d[28];
	static const int8_t chans[7] = { 1, 0, 3, 1, 2, 0, 4 };
	if (g->type > 6 || !chans[g->type] || d[26] || d[27] || interlace > 1 || w > PIC_MAX_SIDE || h > PIC_MAX_SIDE)
		goto done;
	int dp = g->depth;
	if ((dp != 1 && dp != 2 && dp != 4 && dp != 8 && dp != 16) || (g->type == 3 && dp == 16) ||
	    (g->type != 0 && g->type != 3 && dp < 8))
		goto done;
	g->channels = chans[g->type];
	g->bits = g->channels * dp;
	g->gray = g->type == 0 || g->type == 4;
	memset(g->alpha, 255, sizeof g->alpha);
	/* The chunks before the picture data. */
	size_t pos = 33;
	while (span_ok(pos, 12, n)) {
		uint32_t len = pic_be32(d + pos);
		const uint8_t *type = d + pos + 4, *data = d + pos + 8;
		if (len > n - pos - 12) goto done;
		if (!memcmp(type, "IDAT", 4)) break;
		if (!memcmp(type, "PLTE", 4))
			memcpy(g->pal, data, len > 768 ? 768 : len / 3 * 3);
		else if (!memcmp(type, "tRNS", 4)) {
			if (g->type == 3) memcpy(g->alpha, data, len > 256 ? 256 : len);
			else if ((g->type == 0 && len >= 2) || (g->type == 2 && len >= 6)) {
				g->has_key = 1;
				memcpy(g->key, data, g->type == 0 ? 2 : 6);
			}
		}
		pos += 12 + len;
	}
	g->pos = pos;
	if (!pic_begin(s, w, h, g->gray, 0)) goto done;
	inflate_init(z, d, 0, 0);
	z->more = more;
	z->user = g;
	/* The zlib header is the first two bytes of the first IDAT. */
	if (!more(z) || z->end - z->in < 2 || (z->in[0] & 15) != 8) goto done;
	z->in += 2;
	int bpp = g->bits < 8 ? 1 : g->bits / 8, och = g->gray ? 1 : 3;
	size_t rowbytes = ((size_t)w * g->bits + 7) / 8;
	cur = malloc(rowbytes + 1);
	prev = malloc(rowbytes + 1);
	out = malloc((size_t)w * 3);
	if (!cur || !prev || !out) { s->err = "There is not enough memory to show the picture."; goto done; }
	if (!interlace) {
		memset(prev, 0, rowbytes + 1);
		for (uint32_t y = 0; y < h; y++) {
			if (inflate_read(z, cur, rowbytes + 1) != (long)rowbytes + 1 || unfilter(cur, prev + 1, rowbytes, bpp))
				goto done;
			convert(g, cur + 1, w, out);
			pic_row(s, y, out);
			uint8_t *t = cur;
			cur = prev;
			prev = t;
		}
		rc = 0;
		goto done;
	}
	/* Adam7 arrives in seven passes: the whole picture has to be held,
	 * within twice what the stored picture may take and a megabyte. */
	size_t total = bytes3(w, h, och, allowance(s->max_bytes, 2));
	if (!total || !(img = malloc(total))) {
		s->err = "There is not enough memory to show this interlaced picture.";
		goto done;
	}
	memset(img, 255, total);
	static const uint8_t xs[7] = { 0, 4, 0, 2, 0, 1, 0 }, ys[7] = { 0, 0, 4, 0, 2, 0, 1 };
	static const uint8_t dx[7] = { 8, 8, 4, 4, 2, 2, 1 }, dy[7] = { 8, 8, 8, 4, 4, 2, 2 };
	rc = 0;
	for (int p = 0; p < 7 && !rc; p++) {
		if (w <= xs[p] || h <= ys[p]) continue;
		int pw = (w - xs[p] + dx[p] - 1) / dx[p], ph = (h - ys[p] + dy[p] - 1) / dy[p];
		size_t rb = ((size_t)pw * g->bits + 7) / 8;
		memset(prev, 0, rb + 1);
		for (int y = 0; y < ph; y++) {
			if (inflate_read(z, cur, rb + 1) != (long)rb + 1 || unfilter(cur, prev + 1, rb, bpp)) {
				rc = -1;
				break;
			}
			convert(g, cur + 1, pw, out);
			uint8_t *o = img + ((size_t)(ys[p] + y * dy[p]) * w + xs[p]) * och;
			for (int x = 0; x < pw; x++, o += dx[p] * och) memcpy(o, out + x * och, och);
			uint8_t *t = cur;
			cur = prev;
			prev = t;
		}
	}
	for (uint32_t y = 0; y < h; y++) pic_row(s, y, img + (size_t)y * w * och);
done:
	free(img);
	free(out);
	free(cur);
	free(prev);
	free(z);
	free(g);
	return rc;
}
