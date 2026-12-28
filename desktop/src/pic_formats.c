/*
 * pic_formats.c - the smaller picture formats: GIF, BMP, PBM/PGM/PPM, TIFF,
 * MacPaint and the bitmaps of QuickDraw pictures (pic.h).
 */
#include <stdlib.h>
#include <string.h>
#include "bounds.h"
#include "pic.h"
#include "inflate.h"
#include "lzw.h"

static const char no_memory[] = "There is not enough memory to show the picture.";
static const char bad_size[] = "The picture's size is not valid.";

/* Rows that must be held whole before they can be shown in order: w x h
 * of `unit` bytes, at most twice what the stored picture may take and a
 * megabyte. *bytes is their size. The product is not formed in a size_t,
 * where a file's width and height can make it wrap to a few bytes. */
static uint8_t *hold(PicSink *s, int w, int h, int unit, size_t *bytes)
{
	*bytes = w > 0 && h > 0 ? bytes3(w, h, unit, allowance(s->max_bytes, 2)) : 0;
	uint8_t *p = *bytes ? malloc(*bytes) : NULL;
	if (!p) s->err = no_memory;
	return p;
}

/* PackBits: n packed bytes to at most outlen bytes, in units (2 for 16-bit
 * pixels). Returns the bytes produced. */
static size_t unpackbits(const uint8_t *in, size_t n, uint8_t *out, size_t outlen, int unit)
{
	size_t i = 0, o = 0;
	while (i < n && o < outlen) {
		unsigned c = in[i++];
		if (c < 128) {
			size_t k = (c + 1) * (size_t)unit;
			if (k > n - i) k = n - i;
			if (k > outlen - o) k = outlen - o;
			memcpy(out + o, in + i, k);
			i += k;
			o += k;
		} else if (c > 128) {
			if (n - i < (size_t)unit) break;
			for (unsigned r = 257 - c; r && o + unit <= outlen; r--, o += unit) memcpy(out + o, in + i, unit);
			i += unit;
		}
	}
	return o;
}

/* ------------------------------------------------------------------ GIF */

typedef struct {
	const uint8_t *p, *end;
	int left, nbits;
	uint32_t bits;
} GifBits;

static int gif_code(GifBits *g, int size)
{
	while (g->nbits < size) {
		if (!g->left) {
			if (g->p >= g->end || !*g->p) return -1;
			g->left = *g->p++;
		}
		if (g->p >= g->end) return -1;
		g->bits |= (uint32_t)*g->p++ << g->nbits;
		g->left--;
		g->nbits += 8;
	}
	int code = g->bits & ((1 << size) - 1);
	g->bits >>= size;
	g->nbits -= size;
	return code;
}

/* The first picture of the file. A transparent colour shows as white. */
int gif_decode(const uint8_t *d, size_t n, PicSink *s)
{
	if (n < 13) return -1;
	const uint8_t *pal = NULL;
	int colors = 0, clear_index = -1;
	size_t pos = 13;
	if (d[10] & 0x80) {
		colors = 2 << (d[10] & 7);
		pal = d + pos;
		pos += 3 * colors;
	}
	for (;;) {
		if (pos >= n) return -1;
		if (d[pos] == ',') break;
		if (d[pos] != '!' || !span_ok(pos, 2, n)) return -1;
		if (d[pos + 1] == 0xf9 && span_ok(pos, 8, n) && d[pos + 2] == 4 && (d[pos + 3] & 1)) clear_index = d[pos + 6];
		pos += 2;
		while (pos < n && d[pos]) pos += 1 + d[pos];
		pos++;
	}
	if (!span_ok(pos, 10, n)) return -1;
	int w = pic_le16(d + pos + 5), h = pic_le16(d + pos + 7), flags = d[pos + 9];
	pos += 10;
	if (flags & 0x80) {
		colors = 2 << (flags & 7);
		pal = d + pos;
		pos += 3 * colors;
	}
	if (!colors || !span_ok(pos, 1, n) || !span_ok(pal - d, 3 * colors, n)) return -1;
	int min = d[pos++];
	if (min < 2 || min > 8 || !pic_begin(s, w, h, 0, 0)) return -1;
	uint8_t map[256][3];
	memset(map, 0, sizeof map);
	memcpy(map, pal, 3 * colors);
	if (clear_index >= 0) memset(map[clear_index], 255, 3);
	int interlaced = flags & 0x40, rc = -1;
	size_t held = 0;
	uint8_t *img = interlaced ? hold(s, w, h, 1, &held) : NULL;
	uint8_t *line = malloc(w), *rgb = malloc((size_t)w * 3), *suffix = malloc(4096), *stack = malloc(4097);
	uint16_t *prefix = malloc(4096 * sizeof *prefix);
	if (!line || !rgb || !suffix || !stack || !prefix || (interlaced && !img)) goto out;
	if (img) memset(img, clear_index >= 0 ? clear_index : 0, held);
	GifBits g = { d + pos, d + n, 0, 0, 0 };
	int clear = 1 << min, end = clear + 1, next = clear + 2, size = min + 1, old = -1, first = 0;
	int x = 0, y = 0;
	for (int k = 0; k < clear; k++) {
		prefix[k] = 0xffff;
		suffix[k] = k;
	}
	while (y < h) {
		int code = gif_code(&g, size);
		if (code < 0 || code == end) break;
		if (code == clear) {
			next = clear + 2;
			size = min + 1;
			old = -1;
			continue;
		}
		int in = code, sp = 0;
		if (old < 0) {
			if (code >= clear) break;
			stack[sp++] = first = code;
		} else {
			if (code >= next) {
				if (code > next) break;
				stack[sp++] = first;
				code = old;
			}
			while (code >= clear && sp < 4096) {
				stack[sp++] = suffix[code];
				code = prefix[code];
			}
			stack[sp++] = first = suffix[code];
			if (next < 4096) {
				prefix[next] = old;
				suffix[next] = first;
				next++;
				if (next == 1 << size && size < 12) size++;
			}
		}
		old = in;
		while (sp && y < h) {
			line[x++] = stack[--sp];
			if (x < w) continue;
			if (img) memcpy(img + (size_t)y * w, line, w);
			else {
				for (int i = 0; i < w; i++) memcpy(rgb + 3 * i, map[line[i]], 3);
				pic_row(s, y, rgb);
			}
			x = 0;
			y++;
		}
	}
	rc = y == h ? 0 : -1;
	if (img) {
		/* Interlaced rows arrive in passes of 8, 8, 4 and 2. */
		static const int start[] = { 0, 4, 2, 1 }, step[] = { 8, 8, 4, 2 };
		int *where = malloc(h * sizeof *where), k = 0;
		if (where) {
			for (int p = 0; p < 4; p++)
				for (int r = start[p]; r < h; r += step[p]) where[r] = k++;
			for (int r = 0; r < h; r++) {
				const uint8_t *src = img + (size_t)where[r] * w;
				for (int i = 0; i < w; i++) memcpy(rgb + 3 * i, map[src[i]], 3);
				pic_row(s, r, rgb);
			}
			free(where);
		}
	}
out:
	free(img);
	free(line);
	free(rgb);
	free(suffix);
	free(stack);
	free(prefix);
	return rc;
}

/* ------------------------------------------------------------------ BMP */

static int mask_shift(uint32_t m, int *bits)
{
	int shift = 0;
	*bits = 0;
	if (!m) return 0;
	while (!(m & 1)) { m >>= 1; shift++; }
	while (m & 1) { m >>= 1; (*bits)++; }
	return shift;
}

static unsigned mask_value(uint32_t v, uint32_t m, int shift, int bits)
{
	if (!bits) return 0;
	v = (v & m) >> shift;
	return bits >= 8 ? v >> (bits - 8) : v * 255 / ((1u << bits) - 1);
}

int bmp_decode(const uint8_t *d, size_t n, PicSink *s)
{
	if (n < 26) return -1;
	uint32_t off = pic_le32(d + 10), hs = pic_le32(d + 14);
	int w, h, bpp, comp = 0, flip = 1, entry = 4;
	uint32_t used = 0;
	if (hs == 12) {
		w = pic_le16(d + 18);
		h = pic_le16(d + 20);
		bpp = pic_le16(d + 24);
		entry = 3;
	} else {
		if (n < 54) return -1;
		w = (int32_t)pic_le32(d + 18);
		h = (int32_t)pic_le32(d + 22);
		bpp = pic_le16(d + 28);
		comp = pic_le32(d + 30);
		used = pic_le32(d + 46);
	}
	if (h < 0) {
		h = -h;
		flip = 0;
	}
	if (w < 1 || h < 1 || w > PIC_MAX_SIDE || h > PIC_MAX_SIDE) return -1;
	/* The header lies in the file: what follows it is found by adding
	 * its size, which must not wrap. */
	if (!span_ok(14, hs, n)) return -1;
	if (bpp != 1 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 24 && bpp != 32) return -1;
	if (comp > 3 && comp != 6) {
		s->err = "This kind of BMP picture cannot be shown.";
		return -1;
	}
	uint8_t pal[256][3];
	memset(pal, 0, sizeof pal);
	size_t palpos = 14 + (size_t)hs;
	uint32_t mr = bpp == 16 ? 0x7c00 : 0xff0000, mg = bpp == 16 ? 0x3e0 : 0xff00, mb = bpp == 16 ? 0x1f : 0xff;
	if ((comp == 3 || comp == 6) && n >= 66) {
		mr = pic_le32(d + 54);
		mg = pic_le32(d + 58);
		mb = pic_le32(d + 62);
		if (hs == 40) palpos += 12;
	}
	if (bpp <= 8) {
		unsigned count = used && used <= 256 ? used : 1u << bpp;
		for (unsigned i = 0; i < count && span_ok(palpos, (i + 1) * entry, n); i++) {
			const uint8_t *e = d + palpos + i * entry;
			pal[i][0] = e[2];
			pal[i][1] = e[1];
			pal[i][2] = e[0];
		}
	}
	if (off >= n || !pic_begin(s, w, h, 0, 0)) return -1;
	uint8_t *rgb = malloc((size_t)w * 3);
	if (!rgb) return -1;
	int rc = 0;
	if (comp == 1 || comp == 2) {
		/* Run-length coded: runs may skip about, so hold the indices. */
		size_t held;
		uint8_t *img = hold(s, w, h, 1, &held);
		if (!img) { free(rgb); return -1; }
		memset(img, 0, held);
		size_t p = off;
		int x = 0, y = 0;
		while (span_ok(p, 2, n) && y < h) {
			unsigned count = d[p], v = d[p + 1];
			p += 2;
			if (count) {
				for (unsigned i = 0; i < count && x < w; i++, x++)
					img[(size_t)y * w + x] = comp == 1 ? v : (i & 1 ? v & 15 : v >> 4);
			} else if (v == 0) {
				x = 0;
				y++;
			} else if (v == 1) break;
			else if (v == 2) {
				if (!span_ok(p, 2, n)) break;
				/* A column past the row's end stays there: counted on
				 * without end it would come round to a column before
				 * the row, and the next run be written there. */
				x += d[p];
				if (x > w) x = w;
				y += d[p + 1];
				p += 2;
			} else {
				size_t bytes = comp == 1 ? v : (v + 1) / 2;
				if (!span_ok(p, bytes, n)) break;
				for (unsigned i = 0; i < v && x < w; i++, x++)
					img[(size_t)y * w + x] = comp == 1 ? d[p + i] : (i & 1 ? d[p + i / 2] & 15 : d[p + i / 2] >> 4);
				p += (bytes + 1) & ~(size_t)1;
			}
		}
		for (int r = h - 1; r >= 0; r--) {
			const uint8_t *src = img + (size_t)r * w;
			for (int i = 0; i < w; i++) memcpy(rgb + 3 * i, pal[src[i]], 3);
			pic_row(s, flip ? h - 1 - r : r, rgb);
		}
		free(img);
		free(rgb);
		return 0;
	}
	size_t stride = (((size_t)w * bpp + 31) / 32) * 4;
	int sr, sg, sb, br, bg, bb;
	sr = mask_shift(mr, &br);
	sg = mask_shift(mg, &bg);
	sb = mask_shift(mb, &bb);
	for (int r = 0; r < h; r++) {
		if (!span_ok(off, (size_t)(r + 1) * stride, n)) { rc = -1; break; }
		const uint8_t *src = d + off + (size_t)r * stride;
		uint8_t *o = rgb;
		for (int x = 0; x < w; x++, o += 3) {
			if (bpp <= 8) {
				unsigned v = bpp == 8 ? src[x] : src[x * bpp >> 3] >> (8 - bpp - (x * bpp & 7)) & ((1 << bpp) - 1);
				memcpy(o, pal[v], 3);
			} else if (bpp == 24) {
				o[0] = src[3 * x + 2];
				o[1] = src[3 * x + 1];
				o[2] = src[3 * x];
			} else {
				uint32_t v = bpp == 16 ? pic_le16(src + 2 * x) : pic_le32(src + 4 * x);
				o[0] = mask_value(v, mr, sr, br);
				o[1] = mask_value(v, mg, sg, bg);
				o[2] = mask_value(v, mb, sb, bb);
			}
		}
		pic_row(s, flip ? h - 1 - r : r, rgb);
	}
	free(rgb);
	return rc;
}

/* ------------------------------------------------------------------ PNM */

static long pnm_number(const uint8_t *d, size_t n, size_t *pos)
{
	size_t p = *pos;
	for (;;) {
		while (p < n && (d[p] == ' ' || d[p] == '\t' || d[p] == '\r' || d[p] == '\n')) p++;
		if (p < n && d[p] == '#') {
			while (p < n && d[p] != '\n') p++;
			continue;
		}
		break;
	}
	if (p >= n || d[p] < '0' || d[p] > '9') return -1;
	long v = 0;
	while (p < n && d[p] >= '0' && d[p] <= '9') {
		if (v > 100000) return -1;
		v = v * 10 + d[p++] - '0';
	}
	*pos = p;
	return v;
}

int pnm_decode(const uint8_t *d, size_t n, PicSink *s)
{
	if (n < 3) return -1;
	int kind = d[1] - '0';
	size_t pos = 2;
	long w = pnm_number(d, n, &pos), h = pnm_number(d, n, &pos);
	long max = kind == 1 || kind == 4 ? 1 : pnm_number(d, n, &pos);
	if (w < 1 || h < 1 || max < 1 || max > 65535) return -1;
	int ch = kind == 3 || kind == 6 ? 3 : 1, wide = max > 255;
	if (!pic_begin(s, w, h, ch == 1, 0)) return -1;
	uint8_t *row = malloc((size_t)w * 3);
	if (!row) return -1;
	int rc = 0;
	if (kind >= 4) pos++;	/* one white space after the header */
	for (long y = 0; y < h && !rc; y++) {
		if (kind == 4) {
			size_t bytes = (w + 7) / 8;
			if (!span_ok(pos, bytes, n)) { rc = -1; break; }
			for (long x = 0; x < w; x++) row[x] = d[pos + (x >> 3)] & (0x80 >> (x & 7)) ? 0 : 255;
			pos += bytes;
		} else if (kind >= 5) {
			size_t bytes = (size_t)w * ch * (wide + 1);
			if (!span_ok(pos, bytes, n)) { rc = -1; break; }
			for (long i = 0; i < w * ch; i++) {
				unsigned v = wide ? pic_be16(d + pos + 2 * i) : d[pos + i];
				row[i] = max == 255 ? v : v >= max ? 255 : v * 255 / max;
			}
			pos += bytes;
		} else {
			for (long i = 0; i < w * ch; i++) {
				long v;
				if (kind == 1) {
					/* Digits may follow one another without spaces. */
					while (pos < n && d[pos] != '0' && d[pos] != '1') pos++;
					v = pos < n ? d[pos++] == '0' : -1;
				} else v = pnm_number(d, n, &pos);
				if (v < 0) { rc = -1; break; }
				row[i] = v >= max ? 255 : v * 255 / max;
			}
			if (rc) break;
		}
		pic_row(s, y, row);
	}
	free(row);
	return rc;
}

/* ------------------------------------------------------------- MacPaint */

int paint_decode(const uint8_t *d, size_t n, PicSink *s)
{
	if (n <= 512 || !pic_begin(s, 576, 720, 1, 0)) return -1;
	uint8_t bits[72], row[576];
	size_t pos = 512;
	for (int y = 0; y < 720; y++) {
		/* Each row is packed on its own: find where it ends. */
		size_t o = 0, p = pos;
		while (p < n && o < 72) {
			unsigned c = d[p++];
			if (c < 128) {
				o += c + 1;
				p += c + 1;
			} else if (c > 128) {
				o += 257 - c;
				p++;
			}
		}
		if (p > n) p = n;
		memset(bits, 0, sizeof bits);
		unpackbits(d + pos, p - pos, bits, 72, 1);
		pos = p;
		for (int x = 0; x < 576; x++) row[x] = bits[x >> 3] & (0x80 >> (x & 7)) ? 0 : 255;
		pic_row(s, y, row);
		if (pos >= n) return y > 8 ? 0 : -1;
	}
	return 0;
}

/* ----------------------------------------------------------------- TIFF */

typedef struct {
	const uint8_t *d;
	size_t n;
	int le;
} Tiff;

/* A field at an offset the file gives, or 0 if it is not all inside. */
static unsigned t16(const Tiff *t, size_t at) { return !span_ok(at, 2, t->n) ? 0 : t->le ? pic_le16(t->d + at) : pic_be16(t->d + at); }
static uint32_t t32(const Tiff *t, size_t at) { return !span_ok(at, 4, t->n) ? 0 : t->le ? pic_le32(t->d + at) : pic_be32(t->d + at); }

/* Value number i of the directory entry at e (bytes, shorts or longs). */
static uint32_t tiff_value(const Tiff *t, size_t e, uint32_t i)
{
	unsigned type = t16(t, e + 2);
	uint32_t count = t32(t, e + 4);
	int size = type == 3 ? 2 : type == 4 ? 4 : 1;
	if (i >= count) return 0;
	/* Where the values are and which one: both are the file's, and their
	 * sum does not fit 32 bits. */
	uint64_t where = ((uint64_t)count * size <= 4 ? e + 8 : t32(t, e + 8)) + (uint64_t)i * size;
	if (where >= t->n) return 0;
	size_t at = (size_t)where;
	return size == 2 ? t16(t, at) : size == 4 ? t32(t, at) : t->d[at];
}

/* One strip's rows, unpacked as they are asked for. */
typedef struct {
	int comp;
	const uint8_t *p, *end;
	Inflate *z;
	Lzw *l;
} Strip;

static int strip_row(Strip *st, uint8_t *row, size_t bytes)
{
	switch (st->comp) {
	case 1:
		if ((size_t)(st->end - st->p) < bytes) return -1;
		memcpy(row, st->p, bytes);
		st->p += bytes;
		return 0;
	case 5: return lzw_read(st->l, row, bytes) == (long)bytes ? 0 : -1;
	case 8: return inflate_read(st->z, row, bytes) == (long)bytes ? 0 : -1;
	default: {
		/* PackBits, each row on its own. */
		size_t o = 0;
		while (o < bytes && st->p < st->end) {
			unsigned c = *st->p++;
			if (c < 128) {
				size_t k = c + 1;
				if (k > (size_t)(st->end - st->p) || k > bytes - o) return -1;
				memcpy(row + o, st->p, k);
				st->p += k;
				o += k;
			} else if (c > 128) {
				size_t k = 257 - c;
				if (st->p >= st->end || k > bytes - o) return -1;
				memset(row + o, *st->p++, k);
				o += k;
			}
		}
		return o == bytes ? 0 : -1;
	}
	}
}

int tiff_decode(const uint8_t *d, size_t n, int page, PicSink *s)
{
	Tiff t = { d, n, d[0] == 'I' };
	if (n < 8) return -1;
	/* Count the pictures and find the one asked for. */
	size_t ifd = 0, at = t32(&t, 4);
	int pages = 0;
	while (at && span_ok(at, 6, n) && pages < 4096) {
		if (pages == page) ifd = at;
		pages++;
		unsigned count = t16(&t, at);
		size_t next = at + 2 + (size_t)count * 12;
		at = t32(&t, next);
		if (at <= next - 2 - (size_t)count * 12 && at) break;	/* a loop */
	}
	s->pages = pages ? pages : 1;
	if (!ifd) return -1;
	uint32_t w = 0, h = 0, bps = 1, comp = 1, photo = 0, spp = 1, rps = 0xffffffff, planar = 1, predictor = 1;
	size_t offsets = 0, counts = 0, cmap = 0;
	unsigned entries = t16(&t, ifd);
	for (unsigned i = 0; i < entries; i++) {
		size_t e = ifd + 2 + (size_t)i * 12;
		if (!span_ok(e, 12, n)) break;
		uint32_t v = tiff_value(&t, e, 0);
		switch (t16(&t, e)) {
		case 256: w = v; break;
		case 257: h = v; break;
		case 258: bps = v; break;
		case 259: comp = v; break;
		case 262: photo = v; break;
		case 273: offsets = e; break;
		case 277: spp = v; break;
		case 278: rps = v; break;
		case 279: counts = e; break;
		case 284: planar = v; break;
		case 317: predictor = v; break;
		case 320: cmap = e; break;
		case 322: case 324:
			s->err = "Tiled TIFF pictures cannot be shown.";
			return -1;
		}
	}
	if (comp == 32946) comp = 8;
	if (comp != 1 && comp != 5 && comp != 8 && comp != 32773) {
		s->err = comp == 2 || comp == 3 || comp == 4 ? "Fax-compressed TIFF pictures cannot be shown." :
			 comp == 6 || comp == 7 ? "JPEG-compressed TIFF pictures cannot be shown." :
						  "This TIFF picture's compression is not supported.";
		return -1;
	}
	if (!offsets || spp < 1 || spp > 5 || (planar != 1 && spp > 1) || photo > 5 || photo == 4 ||
	    (bps != 1 && bps != 2 && bps != 4 && bps != 8 && bps != 16) || (spp > 1 && bps < 8) ||
	    (photo == 2 && spp < 3) || (photo == 5 && spp < 4) || (photo == 3 && (!cmap || bps > 8)) ||
	    w > PIC_MAX_SIDE || h > PIC_MAX_SIDE) {
		if (!s->err) s->err = "This kind of TIFF picture cannot be shown.";
		return -1;
	}
	int gray = photo < 2;
	if (!pic_begin(s, w, h, gray, 0)) return -1;
	size_t rowbytes = ((size_t)w * spp * bps + 7) / 8;
	uint8_t *raw = malloc(rowbytes + 8), *out = malloc((size_t)w * 3);
	Strip st = { comp, NULL, NULL, comp == 8 ? malloc(sizeof(Inflate)) : NULL, comp == 5 ? malloc(sizeof(Lzw)) : NULL };
	int rc = raw && out && (comp != 8 || st.z) && (comp != 5 || st.l) ? 0 : -1;
	if (rps < 1) rps = 1;
	int step = bps / 8, hi = bps == 16 && t.le;	/* where the high byte of a sample is */
	uint32_t max = (1u << (bps > 8 ? 8 : bps)) - 1;
	for (uint32_t y = 0; y < h && !rc; y++) {
		if (y % rps == 0) {
			uint32_t k = y / rps, off = tiff_value(&t, offsets, k);
			uint32_t len = counts ? tiff_value(&t, counts, k) : n - off;
			if (off >= n) { rc = -1; break; }
			if (len > n - off) len = n - off;
			st.p = d + off;
			st.end = st.p + len;
			if (comp == 5) lzw_init(st.l, st.p, len, 1);
			if (comp == 8) inflate_init(st.z, st.p, len, 1);
		}
		if (strip_row(&st, raw, rowbytes)) { rc = -1; break; }
		if (predictor == 2 && bps >= 8) {
			size_t unit = spp * step;
			if (bps == 8)
				for (size_t i = unit; i < rowbytes; i++) raw[i] += raw[i - unit];
			else
				for (size_t i = unit; i + 1 < rowbytes; i += 2) {
					unsigned a = t.le ? pic_le16(raw + i) : pic_be16(raw + i);
					unsigned b = t.le ? pic_le16(raw + i - unit) : pic_be16(raw + i - unit);
					a += b;
					raw[i + (t.le ? 0 : 1)] = a;
					raw[i + (t.le ? 1 : 0)] = a >> 8;
				}
		}
		uint8_t *o = out;
		for (uint32_t x = 0; x < w; x++) {
			unsigned v[5];
			if (bps >= 8)
				for (uint32_t c = 0; c < spp; c++) v[c] = raw[(x * spp + c) * step + hi];
			else {
				size_t bit = (size_t)x * bps;
				v[0] = raw[bit >> 3] >> (8 - bps - (bit & 7)) & max;
			}
			switch (photo) {
			case 0: *o++ = 255 - v[0] * 255 / max; break;
			case 1: *o++ = v[0] * 255 / max; break;
			case 2:
				o[0] = v[0];
				o[1] = v[1];
				o[2] = v[2];
				o += 3;
				break;
			case 3: {
				uint32_t size = 1u << bps;
				o[0] = tiff_value(&t, cmap, v[0]) >> 8;
				o[1] = tiff_value(&t, cmap, size + v[0]) >> 8;
				o[2] = tiff_value(&t, cmap, 2 * size + v[0]) >> 8;
				o += 3;
				break;
			}
			default:
				for (int c = 0; c < 3; c++) o[c] = (255 - v[c]) * (255 - v[3]) / 255;
				o += 3;
			}
		}
		pic_row(s, y, out);
	}
	free(raw);
	free(out);
	free(st.z);
	free(st.l);
	return rc;
}

/* ----------------------------------------------------------------- PICT */

/*
 * QuickDraw pictures, version 1 and 2 (Inside Macintosh: Imaging With
 * QuickDraw, appendix A). The bitmaps and pixel maps are shown, which is
 * what screen shots and scanned or painted pictures consist of. Lines,
 * shapes and text are passed over, and so are QuickTime-compressed images.
 *
 * A picture may ask for no more work than its size accounts for. Packed
 * rows may unpack to 256 bytes for each byte of the file (PackBits itself
 * gives at most 128; a row that stops short is filled out, which costs the
 * file nothing). The bitmaps together may paint the frame once and 1024
 * pixels more for each byte of the file (a packed one-bit row holds 512
 * to the byte at most), and never more than 16 times the frame: one row
 * stretched over the whole frame is a few bytes, and a file may hold
 * hundreds of them. Past either, decoding stops and what was painted is
 * shown as a damaged picture.
 */
enum { PICT_UNPACK = 256, PICT_LAYERS = 16, PICT_PAINT = 1024, PICT_SLACK = 65536 };

typedef struct {
	const uint8_t *d;
	size_t n, pos;
	int bad;
	uint64_t unpack;	/* bytes that packed rows may still unpack to */
} Rd;

/* Are k more bytes there? The position never passes the end: once it
 * did, "n - pos" was huge and every later check passed. */
static int have(Rd *r, size_t k)
{
	if (r->bad || !span_ok(r->pos, k, r->n)) {
		r->bad = 1;
		r->pos = r->n;
		return 0;
	}
	return 1;
}
static unsigned r8(Rd *r) { return have(r, 1) ? r->d[r->pos++] : 0; }
static unsigned r16(Rd *r)
{
	if (!have(r, 2)) return 0;
	r->pos += 2;
	return pic_be16(r->d + r->pos - 2);
}
static uint32_t r32(Rd *r)
{
	uint32_t hi = r16(r);
	return hi << 16 | r16(r);
}
static void skip(Rd *r, size_t k)
{
	if (have(r, k)) r->pos += k;
}
typedef struct { int t, l, b, r; } QRect;
static QRect rd_rect(Rd *r)
{
	QRect q;
	q.t = (int16_t)r16(r);
	q.l = (int16_t)r16(r);
	q.b = (int16_t)r16(r);
	q.r = (int16_t)r16(r);
	return q;
}

typedef struct {
	int pixmap, rowbytes, packtype, pixelsize, cmpcount;
	QRect bounds;
	uint8_t pal[256][3];
} Pix;

static void rd_pixmap(Rd *r, Pix *x)
{
	x->pixmap = 1;
	x->rowbytes = r16(r) & 0x3fff;
	x->bounds = rd_rect(r);
	r16(r);			/* pmVersion */
	x->packtype = r16(r);
	skip(r, 12);		/* packSize, hRes, vRes */
	r16(r);			/* pixelType */
	x->pixelsize = r16(r);
	x->cmpcount = r16(r);
	r16(r);			/* cmpSize */
	skip(r, 12);		/* planeBytes, pmTable, pmReserved */
}

static int rd_ctab(Rd *r, Pix *x)
{
	skip(r, 4);		/* ctSeed */
	unsigned flags = r16(r), count = r16(r) + 1u;
	if (r->bad || count > 256) return -1;
	int max = x->pixelsize >= 1 && x->pixelsize <= 8 ? 1 << x->pixelsize : 256;
	for (int i = 0; i < max; i++) memset(x->pal[i], max > 1 ? 255 - i * 255 / (max - 1) : 0, 3);
	for (unsigned i = 0; i < count; i++) {
		unsigned v = r16(r), cr = r16(r), cg = r16(r), cb = r16(r);
		unsigned idx = flags & 0x8000 ? i : v;
		if ((int)idx < max) {
			x->pal[idx][0] = cr >> 8;
			x->pal[idx][1] = cg >> 8;
			x->pal[idx][2] = cb >> 8;
		}
	}
	return r->bad ? -1 : 0;
}

/* How a row of pixel data is laid out once unpacked. */
typedef struct {
	size_t raw;
	int packed, unit;
	int kind;		/* 0 indexed, 1 16-bit, 2 planes, 3 RGB, 4 xRGB */
} Layout;

static int layout(const Pix *x, Layout *l)
{
	int w = x->bounds.r - x->bounds.l, h = x->bounds.b - x->bounds.t, ps = x->pixelsize;
	if (w <= 0 || h < 0 || w > PIC_MAX_SIDE || h > PIC_MAX_SIDE) return -1;
	if (ps != 1 && ps != 2 && ps != 4 && ps != 8 && ps != 16 && ps != 32) return -1;
	if (x->rowbytes <= 0 || (size_t)x->rowbytes * 8 < (size_t)w * ps)
		/* a packed 32-bit row without the pad byte may be narrower */
		if (!(ps == 32 && x->rowbytes >= 8 && (size_t)x->rowbytes * 8 >= (size_t)w * 24)) return -1;
	l->unit = ps == 16 ? 2 : 1;
	l->raw = x->rowbytes;
	l->packed = x->rowbytes >= 8 && x->packtype != 1;
	l->kind = ps <= 8 ? 0 : ps == 16 ? 1 : 4;
	if (ps == 32 && l->packed) {
		if (x->packtype == 2) {
			l->packed = 0;
			l->kind = 3;
			l->raw = (size_t)w * 3;
		} else {
			if (x->cmpcount != 3 && x->cmpcount != 4) return -1;
			l->kind = 2;
			l->raw = (size_t)w * x->cmpcount;
		}
	}
	if (l->kind == 4 && (size_t)x->rowbytes < (size_t)w * 4) return -1;
	return 0;
}

static int pict_row(Rd *r, const Pix *x, const Layout *l, uint8_t *raw)
{
	if (!l->packed) {
		if (!have(r, l->raw)) return -1;
		memcpy(raw, r->d + r->pos, l->raw);
		r->pos += l->raw;
		return 0;
	}
	size_t k = x->rowbytes > 250 ? r16(r) : r8(r);
	if (!have(r, k) || r->unpack < l->raw) return -1;
	r->unpack -= l->raw;
	size_t got = unpackbits(r->d + r->pos, k, raw, l->raw, l->unit);
	r->pos += k;
	if (got < l->raw) memset(raw + got, 0, l->raw - got);
	return 0;
}

static inline uint16_t to565(unsigned r, unsigned g, unsigned b) { return (r >> 3) << 11 | (g >> 2) << 5 | b >> 3; }

/* The picture's own frame, where the bitmaps are placed. */
typedef struct {
	uint16_t *px;
	QRect frame;
	int w, h, drawn;
	uint64_t paint;		/* pixels that may still be painted */
} Canvas;

/* BitsRect, BitsRgn, PackBitsRect, PackBitsRgn, DirectBitsRect, DirectBitsRgn */
static int pict_bits(Rd *r, unsigned op, int version, Canvas *cv)
{
	int direct = op == 0x9a || op == 0x9b, rgn = op == 0x91 || op == 0x99 || op == 0x9b;
	Pix *x = calloc(1, sizeof *x);
	if (!x) return -1;
	int rc = -1;
	uint8_t *raw = NULL;
	int16_t *col = NULL;
	if (direct) {
		skip(r, 4);	/* baseAddr */
		rd_pixmap(r, x);
	} else if (!have(r, 2)) goto out;
	else if (version == 2 && (r->d[r->pos] & 0x80)) {
		rd_pixmap(r, x);
		if (rd_ctab(r, x)) goto out;
	} else {
		x->rowbytes = r16(r) & 0x7fff;
		x->bounds = rd_rect(r);
		x->pixelsize = 1;
	}
	QRect src = rd_rect(r), dst = rd_rect(r);
	int mode = r16(r) & 0x3f;
	if (rgn) {
		unsigned size = r16(r);
		if (size < 2) goto out;
		skip(r, size - 2);
	}
	Layout l;
	if (r->bad || layout(x, &l) || !(raw = malloc(l.raw + 8))) goto out;
	int w = x->bounds.r - x->bounds.l, h = x->bounds.b - x->bounds.t;
	int sw = src.r - src.l, sh = src.b - src.t, dw = dst.r - dst.l, dh = dst.b - dst.t;
	/* A one-bit bitmap drawn with srcOr and its kin paints only its ink. */
	int ink_only = !x->pixmap && (mode == 1 || mode == 2 || mode == 3);
	/* Where the destination lies on the canvas. Only that part of it is
	 * walked: the rectangle is the file's and may be 65535 a side. */
	int ox = dst.l - cv->frame.l, oy = dst.t - cv->frame.t;
	int tx0 = ox < 0 ? -ox : 0, tx1 = dw < cv->w - ox ? dw : cv->w - ox;
	rc = 0;
	for (int y = 0; y < h; y++) {
		if (pict_row(r, x, &l, raw)) { rc = -1; break; }
		int sy = y + x->bounds.t - src.t;
		if (sy < 0 || sy >= sh || sw <= 0 || dw <= 0 || dh <= 0 || tx0 >= tx1) continue;
		/* The rows of the destination this source row covers. */
		int y0 = (int)((long long)sy * dh / sh), y1 = (int)((long long)(sy + 1) * dh / sh);
		if (y0 < -oy) y0 = -oy;
		if (y1 > cv->h - oy) y1 = cv->h - oy;
		if (y0 >= y1) continue;
		uint64_t cost = (uint64_t)(y1 - y0) * (tx1 - tx0);
		if (cost > cv->paint) { rc = -1; break; }
		cv->paint -= cost;
		if (!col) {
			/* Which pixel of the row each column of the destination
			 * shows, or none: worked out once for the bitmap and not
			 * for every pixel, as it takes a division in 64 bits. A
			 * row has at most PIC_MAX_SIDE pixels, which fit. */
			if (!(col = malloc((size_t)(tx1 - tx0) * sizeof *col))) { rc = -1; break; }
			for (int tx = tx0; tx < tx1; tx++) {
				int px = (dw == sw ? tx : (int)((long long)tx * sw / dw)) + src.l - x->bounds.l;
				col[tx - tx0] = px < 0 || px >= w ? -1 : px;
			}
		}
		for (int ty = y0; ty < y1; ty++) {
			uint16_t *o = cv->px + (size_t)(oy + ty) * cv->w;
			for (int tx = tx0; tx < tx1; tx++) {
				int cx = ox + tx, px = col[tx - tx0];
				if (px < 0) continue;
				switch (l.kind) {
				case 0: {
					size_t bit = (size_t)px * x->pixelsize;
					unsigned v = raw[bit >> 3] >> (8 - x->pixelsize - (bit & 7)) & ((1 << x->pixelsize) - 1);
					if (x->pixmap) o[cx] = to565(x->pal[v][0], x->pal[v][1], x->pal[v][2]);
					else if (v) o[cx] = 0;
					else if (!ink_only) o[cx] = 0xffff;
					break;
				}
				case 1: {
					unsigned v = pic_be16(raw + 2 * px);
					o[cx] = (v >> 10 & 31) << 11 | (v >> 5 & 31) << 6 | (v >> 9 & 1) << 5 | (v & 31);
					break;
				}
				case 2: {
					const uint8_t *p = raw + (x->cmpcount == 4 ? w : 0) + px;
					o[cx] = to565(p[0], p[w], p[2 * w]);
					break;
				}
				case 3: o[cx] = to565(raw[3 * px], raw[3 * px + 1], raw[3 * px + 2]); break;
				default: o[cx] = to565(raw[4 * px + 1], raw[4 * px + 2], raw[4 * px + 3]);
				}
			}
		}
	}
	cv->drawn = 1;
out:
	free(col);
	free(raw);
	free(x);
	return r->bad ? -1 : rc;
}

/* A pixel pattern: only its length matters here. */
static int pict_pixpat(Rd *r)
{
	unsigned type = r16(r);
	skip(r, 8);
	if (type == 2) {
		skip(r, 6);
		return r->bad ? -1 : 0;
	}
	if (type != 1) return -1;
	Pix *x = calloc(1, sizeof *x);
	if (!x) return -1;
	Layout l;
	rd_pixmap(r, x);
	int rc = r->bad || rd_ctab(r, x) || layout(x, &l) ? -1 : 0;
	uint8_t *raw = rc ? NULL : malloc(l.raw + 8);
	if (!raw) rc = -1;
	for (int y = 0; !rc && y < x->bounds.b - x->bounds.t; y++) rc = pict_row(r, x, &l, raw);
	free(raw);
	free(x);
	return rc;
}

/* The data length of an opcode that is passed over: a count of bytes, or
 * -1 own size word, -2 a size word follows, -4 a size long follows. */
static int op_size(unsigned o, int version)
{
	static const int8_t t[0x30] = {
		0, -1, 8,  2,  1,  2,  4,  4,  2,  8,  8,  4,  4,  2,  4,  4,
		8, 0,  -3, -3, -3, 2,  2,  0,  0,  0,  6,  6,  0,  6,  0,  6,
		8, 4,  6,  2,  -2, -2, -2, -2, -5, -6, -6, -7, -2, -2, -2, -2,
	};
	if (o < 0x30) return o == 0x11 ? (version == 1 ? 1 : 2) : t[o];
	if (o < 0x70) {
		static const int8_t g[8] = { 8, 0, 8, 0, 8, 0, 12, 4 };
		return g[(o - 0x30) >> 3];
	}
	if (o < 0x78) return -1;
	if (o < 0x80) return 0;
	if (o < 0x88) return -1;
	if (o < 0x90) return 0;
	if (o < 0xa0) return -2;
	if (o == 0xa0) return 2;
	if (o == 0xa1) return -8;
	if (o < 0xb0) return -2;
	if (o < 0xd0) return 0;
	if (o < 0xff) return -4;
	if (o == 0xff) return 0;
	if (o == 0x0c00) return 24;
	if (o < 0x8000) return (o >> 8) * 2;
	if (o < 0x8100) return 0;
	return -4;
}

int pict_decode(const uint8_t *d, size_t n, PicSink *s)
{
	Rd r = { d, n, 0, 0, (uint64_t)n * PICT_UNPACK + PICT_SLACK };
	/* With or without the 512 bytes a picture file starts with. */
	if (n >= 526 && ((d[522] == 0 && d[523] == 0x11) || (d[522] == 0x11 && d[523] == 1))) r.pos = 512;
	else if (!(n >= 14 && ((d[10] == 0 && d[11] == 0x11) || (d[10] == 0x11 && d[11] == 1)))) r.pos = n > 512 ? 512 : 0;
	skip(&r, 2);
	Canvas cv = { 0 };
	cv.frame = rd_rect(&r);
	int version = 1;
	if (have(&r, 2) && d[r.pos] == 0x11 && d[r.pos + 1] == 1) r.pos += 2;
	else if (r16(&r) == 0x0011 && r16(&r) == 0x02ff) {
		version = 2;
		/* The extended header gives the frame at the picture's own
		 * resolution, which is what the bitmaps are placed in. */
		if (have(&r, 26) && pic_be16(d + r.pos) == 0x0c00 && pic_be16(d + r.pos + 2) == 0xfffe) {
			Rd h = { d, n, r.pos + 14, 0, 0 };
			QRect q = rd_rect(&h);
			if (q.r > q.l && q.b > q.t) cv.frame = q;
		}
	} else return -1;
	cv.w = cv.frame.r - cv.frame.l;
	cv.h = cv.frame.b - cv.frame.t;
	if (cv.w < 1 || cv.h < 1) return -1;
	/* The frame's sides are differences of 16-bit numbers, up to 65535.
	 * Refuse a frame no picture may have before its size is reported or
	 * a canvas is allocated for it: the bitmaps are written anywhere in
	 * w x h, so the canvas must really be that large. */
	if (cv.w > PIC_MAX_SIDE || cv.h > PIC_MAX_SIDE) {
		s->err = bad_size;
		return -1;
	}
	if (pic_size(s, cv.w, cv.h)) return 0;
	size_t held;
	if (!(cv.px = (uint16_t *)hold(s, cv.w, cv.h, 2, &held))) return -1;
	memset(cv.px, 0xff, held);
	uint64_t frame = (uint64_t)cv.w * cv.h, most = frame * PICT_LAYERS, mine = frame + (uint64_t)n * PICT_PAINT;
	cv.paint = (mine < most ? mine : most) + PICT_SLACK;
	int rc = 0;
	for (long ops = 0; ops < 4000000 && !r.bad; ops++) {
		unsigned o;
		if (version == 2) {
			if (r.pos & 1) skip(&r, 1);
			o = r16(&r);
		} else o = r8(&r);
		if (r.bad || o == 0xff) break;
		if (o == 0x90 || o == 0x91 || (o >= 0x98 && o <= 0x9b)) {
			if (pict_bits(&r, o, version, &cv)) { rc = -1; break; }
			continue;
		}
		int size = op_size(o, version);
		if (size >= 0) skip(&r, size);
		else if (size == -1) {
			unsigned k = r16(&r);
			if (k < 2) { rc = -1; break; }
			skip(&r, k - 2);
		} else if (size == -2) skip(&r, r16(&r));
		else if (size == -4) skip(&r, r32(&r));
		else if (size == -3) {
			if (pict_pixpat(&r)) { rc = -1; break; }
		} else if (size == -5) {	/* LongText: a point, then counted text */
			skip(&r, 4);
			skip(&r, r8(&r));
		} else if (size == -6) {	/* DHText, DVText */
			skip(&r, 1);
			skip(&r, r8(&r));
		} else if (size == -7) {	/* DHDVText */
			skip(&r, 2);
			skip(&r, r8(&r));
		} else {			/* LongComment: kind, size, data */
			skip(&r, 2);
			skip(&r, r16(&r));
		}
	}
	if (!cv.drawn) {
		if (!s->err) s->err = "This picture is made of lines, shapes or text,\nwhich Preview cannot show yet.";
		free(cv.px);
		return -1;
	}
	if (pic_begin(s, cv.w, cv.h, 0, 0)) {
		uint8_t *row = malloc((size_t)cv.w * 3);
		for (int y = 0; row && y < cv.h; y++) {
			const uint16_t *p = cv.px + (size_t)y * cv.w;
			for (int x = 0; x < cv.w; x++) {
				unsigned c = p[x], cr = c >> 11, cg = c >> 5 & 63, cb = c & 31;
				row[3 * x] = cr << 3 | cr >> 2;
				row[3 * x + 1] = cg << 2 | cg >> 4;
				row[3 * x + 2] = cb << 3 | cb >> 2;
			}
			pic_row(s, y, row);
		}
		free(row);
	} else rc = -1;
	free(cv.px);
	return r.bad && !rc ? -1 : rc;
}
