/*
 * pic_jpeg.c - JPEG (ITU T.81): baseline, extended sequential and
 * progressive Huffman-coded pictures with 8-bit samples; gray, YCbCr, RGB
 * and Adobe CMYK/YCCK; restart intervals; the EXIF orientation.
 *
 * A baseline picture in one interleaved scan (nearly all of them) is
 * decoded a band of blocks at a time and never held whole. When the sink
 * wants the picture reduced by 2, 4 or 8, the inverse transform produces
 * 4x4, 2x2 or single samples a block from the low coefficients, which is
 * also several times faster. Other pictures need all their coefficients
 * in memory first (three bytes a pixel at 4:2:0).
 *
 * Not supported: arithmetic coding, lossless and hierarchical modes, 12-bit
 * samples. Integer arithmetic only.
 *
 * Work is bounded by the picture and by the file, not by what the file
 * asks for. A scan ends when its data has run out (64 bytes of nothing),
 * and a restart marker that is not there does not start that count again.
 * What costs a file nothing is a run of blocks with nothing more in them,
 * two bytes for 32767 blocks, so the blocks that all the scans together
 * decode or pass over are counted. Any file may have JPEG_FREE times the
 * picture's blocks, and JPEG_PER_BYTE blocks more for each of its bytes,
 * but never more than JPEG_PASSES times the blocks. A real progressive
 * picture's ten scans are five or six times its blocks, and its first
 * scan alone takes a bit for each block, also when the picture is one
 * flat colour: that is eight times the blocks from its bytes. Past the
 * count the scans that were read are shown, as a damaged picture. A
 * block passed over in such a run costs one test: the store keeps where
 * each block's last coefficient is.
 */
#include <stdlib.h>
#include <string.h>
#include "bounds.h"
#include "pic.h"

enum { JPEG_PASSES = 32, JPEG_FREE = 2, JPEG_PER_BYTE = 64 };

typedef struct {
	uint8_t vals[256];
	uint16_t fast[512];	/* by the next 9 bits: length << 8 | value */
	int32_t maxcode[17];
	uint16_t mincode[17], valptr[17];
} Codes;

typedef struct {
	int id, h, v, tq, td, ta;
	int bw, bh;		/* blocks across and down, whole MCUs */
	int rw, rh;		/* blocks that hold picture */
	int pred;
	int16_t *coef;		/* buffered: bw * bh blocks, natural order */
	uint8_t *last;		/* buffered: no AC coefficient of a block is set above this zigzag index */
	uint8_t *line;		/* samples of one MCU row */
	int lw;
} Comp;

typedef struct {
	const uint8_t *d;
	size_t n, pos;
	uint32_t bits;
	int nbits, marker, starved, bad;
	uint16_t qt[4][64];	/* natural order */
	Codes dc[4], ac[4];
	Comp comp[4];
	int ncomp, w, h, hmax, vmax, mcux, mcuy;
	int progressive, restart, adobe, transform, turn;
	uint32_t work;		/* blocks that may still be decoded */
	int ss, se, ah, al, eobrun;
	int bs;			/* samples a block side after reduction */
	int outw, outh;
} J;

static const uint8_t zz[64] = { 0,  1,	8,  16, 9,  2,	3,  10, 17, 24, 32, 25, 18, 11, 4,  5,
				12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6,	7,  14, 21, 28,
				35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51,
				58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63 };

/* ---------------------------------------------------------------- bits */

/* Entropy-coded data: FF 00 is a data byte FF; FF and anything else is a
 * marker, where the data ends and zeros follow. */
static void fill(J *j)
{
	while (j->nbits <= 24) {
		unsigned c = 0;
		if (!j->marker && j->pos < j->n) {
			c = j->d[j->pos++];
			if (c == 0xff) {
				unsigned m = j->pos < j->n ? j->d[j->pos] : 0xd9;
				if (m == 0) j->pos++;
				else {
					j->marker = m;
					j->pos--;
					c = 0;
				}
			}
		} else j->starved++;
		j->bits |= (uint32_t)c << (24 - j->nbits);
		j->nbits += 8;
	}
}

static inline unsigned getbits(J *j, int n)
{
	if (j->nbits < n) fill(j);
	unsigned v = j->bits >> (32 - n);
	j->bits <<= n;
	j->nbits -= n;
	return v;
}

static inline int extend(unsigned v, int t)
{
	return v < (1u << (t - 1)) ? (int)v - (1 << t) + 1 : (int)v;
}

static int build(Codes *c, const uint8_t *counts, const uint8_t *vals, int nvals)
{
	memset(c, 0, sizeof *c);
	memcpy(c->vals, vals, nvals);
	unsigned code = 0, k = 0;
	for (int l = 1; l <= 16; l++) {
		c->mincode[l] = code;
		c->valptr[l] = k;
		for (int i = 0; i < counts[l - 1]; i++, code++, k++) {
			if (k >= (unsigned)nvals || code >= (1u << l)) return -1;
			if (l <= 9)
				for (unsigned f = code << (9 - l), e = f + (1u << (9 - l)); f < e; f++)
					c->fast[f] = l << 8 | vals[k];
		}
		c->maxcode[l] = counts[l - 1] ? (int32_t)code - 1 : -1;
		code <<= 1;
	}
	return 0;
}

static int huff(J *j, const Codes *c)
{
	if (j->nbits < 16) fill(j);
	unsigned e = c->fast[j->bits >> 23];
	if (e) {
		j->bits <<= e >> 8;
		j->nbits -= e >> 8;
		return e & 255;
	}
	for (int l = 10; l <= 16; l++) {
		int32_t code = j->bits >> (32 - l);
		if (code <= c->maxcode[l]) {
			j->bits <<= l;
			j->nbits -= l;
			return c->vals[(c->valptr[l] + code - c->mincode[l]) & 255];
		}
	}
	j->bad = 1;
	return 0;
}

/* ------------------------------------------------------- inverse transform */

/*
 * f(x) = 1/2 * sum of C(u) F(u) cos((2x + 1) u pi / 2N) over the first N
 * coefficients, in both directions, for N = 8, 4, 2 and 1: the N-point
 * transform of the low coefficients is the block reduced by 8/N.
 * Constants are cosines times 4096. The first pass keeps two extra bits.
 */
#define K_SQRT1_2 2896	/* cos(pi/4) */
#define K_C1_8 3784	/* cos(pi/8) */
#define K_C3_8 1567	/* cos(3pi/8) */
#define K_C1 4017	/* cos(pi/16) */
#define K_C3 3406
#define K_C5 2276
#define K_C7 799

static inline uint8_t clamp8(int32_t v) { return v < 0 ? 0 : v > 255 ? 255 : v; }

/* Four values, stride apart, from four even-numbered coefficients. */
static inline void even4(int32_t f0, int32_t f2, int32_t f4, int32_t f6, int32_t *e)
{
	int32_t a = (f0 + f4) * K_SQRT1_2, b = (f0 - f4) * K_SQRT1_2;
	int32_t c = f2 * K_C1_8 + f6 * K_C3_8, d = f2 * K_C3_8 - f6 * K_C1_8;
	e[0] = a + c;
	e[1] = b + d;
	e[2] = b - d;
	e[3] = a - c;
}

static void idct8(const int16_t *blk, uint8_t *out, int stride)
{
	int32_t ws[64], e[4], o[4];
	for (int x = 0; x < 8; x++) {
		const int16_t *p = blk + x;
		int32_t *w = ws + x;
		if (!(p[8] | p[16] | p[24] | p[32] | p[40] | p[48] | p[56])) {
			int32_t v = (p[0] * K_SQRT1_2) >> 10;
			for (int y = 0; y < 8; y++) w[y * 8] = v;
			continue;
		}
		even4(p[0], p[16], p[32], p[48], e);
		int32_t f1 = p[8], f3 = p[24], f5 = p[40], f7 = p[56];
		o[0] = f1 * K_C1 + f3 * K_C3 + f5 * K_C5 + f7 * K_C7;
		o[1] = f1 * K_C3 - f3 * K_C7 - f5 * K_C1 - f7 * K_C5;
		o[2] = f1 * K_C5 - f3 * K_C1 + f5 * K_C7 + f7 * K_C3;
		o[3] = f1 * K_C7 - f3 * K_C5 + f5 * K_C3 - f7 * K_C1;
		for (int y = 0; y < 4; y++) {
			w[y * 8] = (e[y] + o[y]) >> 10;
			w[(7 - y) * 8] = (e[y] - o[y]) >> 10;
		}
	}
	for (int y = 0; y < 8; y++, out += stride) {
		const int32_t *w = ws + y * 8;
		const int32_t round = (128 << 16) + (1 << 15);
		if (!(w[1] | w[2] | w[3] | w[4] | w[5] | w[6] | w[7])) {
			memset(out, clamp8((w[0] * K_SQRT1_2 + round) >> 16), 8);
			continue;
		}
		even4(w[0], w[2], w[4], w[6], e);
		int32_t f1 = w[1], f3 = w[3], f5 = w[5], f7 = w[7];
		o[0] = f1 * K_C1 + f3 * K_C3 + f5 * K_C5 + f7 * K_C7;
		o[1] = f1 * K_C3 - f3 * K_C7 - f5 * K_C1 - f7 * K_C5;
		o[2] = f1 * K_C5 - f3 * K_C1 + f5 * K_C7 + f7 * K_C3;
		o[3] = f1 * K_C7 - f3 * K_C5 + f5 * K_C3 - f7 * K_C1;
		for (int x = 0; x < 4; x++) {
			out[x] = clamp8((e[x] + o[x] + round) >> 16);
			out[7 - x] = clamp8((e[x] - o[x] + round) >> 16);
		}
	}
}

static void idct4(const int16_t *blk, uint8_t *out, int stride)
{
	int32_t ws[16], e[4];
	for (int x = 0; x < 4; x++) {
		even4(blk[x], blk[8 + x], blk[16 + x], blk[24 + x], e);
		for (int y = 0; y < 4; y++) ws[y * 4 + x] = e[y] >> 10;
	}
	for (int y = 0; y < 4; y++, out += stride) {
		even4(ws[y * 4], ws[y * 4 + 1], ws[y * 4 + 2], ws[y * 4 + 3], e);
		for (int x = 0; x < 4; x++) out[x] = clamp8((e[x] + (128 << 16) + (1 << 15)) >> 16);
	}
}

/* last: the highest zigzag index that is not zero. */
static void idct(const int16_t *blk, int last, uint8_t *out, int stride, int bs)
{
	if (!last || bs == 1) {
		int v = clamp8(((blk[0] + 4) >> 3) + 128);
		for (int y = 0; y < bs; y++, out += stride) memset(out, v, bs);
	} else if (bs == 8) idct8(blk, out, stride);
	else if (bs == 4) idct4(blk, out, stride);
	else {
		int a = blk[0], b = blk[1], c = blk[8], d = blk[9];
		out[0] = clamp8(((a + b + c + d + 4) >> 3) + 128);
		out[1] = clamp8(((a - b + c - d + 4) >> 3) + 128);
		out[stride] = clamp8(((a + b - c - d + 4) >> 3) + 128);
		out[stride + 1] = clamp8(((a - b - c + d + 4) >> 3) + 128);
	}
}

static inline int16_t dequant(int v, unsigned q)
{
	long r = (long)v * (long)q;
	return r > 4095 ? 4095 : r < -4095 ? -4095 : r;
}

/* ----------------------------------------------------------- the blocks */

/* A sequential block, multiplied out, into a cleared blk. Returns the
 * highest zigzag index that was set. */
static int block_baseline(J *j, Comp *c, int16_t *blk)
{
	const uint16_t *q = j->qt[c->tq];
	int t = huff(j, &j->dc[c->td]) & 15;
	if (t) c->pred += extend(getbits(j, t), t);
	blk[0] = dequant(c->pred, q[0]);
	const Codes *ac = &j->ac[c->ta];
	int last = 0;
	for (int k = 1; k < 64;) {
		int rs = huff(j, ac), r = rs >> 4, s = rs & 15;
		if (!s) {
			if (r != 15) break;
			k += 16;
			continue;
		}
		k += r;
		if (k > 63) { j->bad = 1; break; }
		blk[zz[k]] = dequant(extend(getbits(j, s), s), q[zz[k]]);
		last = k++;
	}
	return last;
}

/* Progressive scans, and sequential ones that had to be buffered: the
 * coefficients stay as coded until every scan has been read. */
static void block_dc(J *j, Comp *c, int16_t *blk)
{
	if (j->ah) {
		if (getbits(j, 1)) blk[0] |= 1 << j->al;
		return;
	}
	int t = huff(j, &j->dc[c->td]) & 15;
	if (t) c->pred += extend(getbits(j, t), t);
	blk[0] = c->pred * (1 << j->al);
}

static void block_ac(J *j, Comp *c, int16_t *blk, uint8_t *last)
{
	const Codes *ac = &j->ac[c->ta];
	int k = j->ss < 1 ? 1 : j->ss;
	if (!j->ah) {
		if (j->eobrun) { j->eobrun--; return; }
		while (k <= j->se) {
			int rs = huff(j, ac), r = rs >> 4, s = rs & 15;
			if (s) {
				k += r;
				if (k > 63) { j->bad = 1; return; }
				if (k > *last) *last = k;
				blk[zz[k++]] = extend(getbits(j, s), s) * (1 << j->al);
			} else if (r < 15) {
				j->eobrun = (1 << r) - 1;
				if (r) j->eobrun += getbits(j, r);
				break;
			} else k += 16;
		}
		return;
	}
	/* Refinement: one more bit of every coefficient that is already
	 * there, and new coefficients of magnitude one between them. */
	int p1 = 1 << j->al, m1 = -1 * (1 << j->al);
	if (!j->eobrun) {
		for (; k <= j->se; k++) {
			int rs = huff(j, ac), r = rs >> 4, s = rs & 15, val = 0;
			if (s) {
				if (s != 1) { j->bad = 1; return; }
				val = getbits(j, 1) ? p1 : m1;
			} else if (r != 15) {
				j->eobrun = 1 << r;
				if (r) j->eobrun += getbits(j, r);
				break;
			}
			for (; k <= j->se; k++) {
				int16_t *co = blk + zz[k];
				if (*co) {
					if (getbits(j, 1) && !(*co & p1)) *co += *co >= 0 ? p1 : m1;
				} else if (--r < 0) break;
			}
			if (val && k <= j->se) {
				blk[zz[k]] = val;
				if (k > *last) *last = k;
			}
			if (j->starved > 64) return;
		}
	}
	if (j->eobrun > 0) {
		/* Only as far as the block has coefficients: a run over empty
		 * blocks, which the file gets for nothing, is no work either. */
		int end = j->se < *last ? j->se : *last;
		for (; k <= end; k++) {
			int16_t *co = blk + zz[k];
			if (*co && getbits(j, 1) && !(*co & p1)) *co += *co >= 0 ? p1 : m1;
		}
		j->eobrun--;
	}
}

/* Between restart intervals: the bits end, a marker RSTn follows. Only
 * a marker that is there shows that the data goes on: without one the
 * count of missing bytes stands, or a restart after every block would
 * decode a picture of any size from no data at all. */
static void restart(J *j)
{
	j->bits = 0;
	j->nbits = 0;
	j->marker = 0;
	j->eobrun = 0;
	for (int i = 0; i < j->ncomp; i++) j->comp[i].pred = 0;
	while (j->pos + 1 < j->n) {
		if (j->d[j->pos] == 0xff && j->d[j->pos + 1] >= 0xd0 && j->d[j->pos + 1] <= 0xd7) {
			j->pos += 2;
			j->starved = 0;
			return;
		}
		if (j->d[j->pos] == 0xff && j->d[j->pos + 1] != 0 && j->d[j->pos + 1] != 0xff) return;
		j->pos++;
	}
}

/* --------------------------------------------------------------- output */

static uint8_t range_tab[768];	/* clamps -256 .. 511 */
static int16_t cr_r[256], cb_b[256];
static int32_t cr_g[256], cb_g[256];

static void color_tables(void)
{
	if (range_tab[767]) return;
	for (int i = 0; i < 768; i++) range_tab[i] = i < 256 ? 0 : i > 511 ? 255 : i - 256;
	for (int i = 0; i < 256; i++) {
		int x = i - 128;
		cr_r[i] = (91881 * x + 32768) >> 16;	/* 1.402 */
		cb_b[i] = (116130 * x + 32768) >> 16;	/* 1.772 */
		cr_g[i] = -46802 * x;			/* 0.71414 */
		cb_g[i] = -22554 * x + 32768;		/* 0.34414 */
	}
}

/* The samples of component c for output row ry of an MCU row, one for
 * every output pixel (the smaller components repeat theirs). */
static const uint8_t *samples(const J *j, const Comp *c, int ry, uint8_t *tmp)
{
	const uint8_t *src = c->line + (size_t)(ry * c->v / j->vmax) * c->lw;
	if (c->h == j->hmax) return src;
	if (c->h * 2 == j->hmax)
		for (int x = 0; x < j->outw; x++) tmp[x] = src[x >> 1];
	else
		for (int x = 0; x < j->outw; x++) tmp[x] = src[x * c->h / j->hmax];
	return tmp;
}

static void emit(J *j, PicSink *s, int my, uint8_t *row, uint8_t *tmp)
{
	int rows = j->vmax * j->bs;
	const uint8_t *clamp = range_tab + 256;
	for (int ry = 0; ry < rows; ry++) {
		int y = my * rows + ry;
		if (y >= j->outh) return;
		const uint8_t *a = samples(j, &j->comp[0], ry, tmp);
		if (j->ncomp == 1) {
			pic_row(s, y, a);
			continue;
		}
		const uint8_t *b = samples(j, &j->comp[1], ry, tmp + j->outw);
		const uint8_t *c = samples(j, &j->comp[2], ry, tmp + 2 * j->outw);
		uint8_t *o = row;
		int ycc = j->ncomp == 3 ? j->transform != 0 : j->transform == 2;
		if (ycc)
			for (int x = 0; x < j->outw; x++, o += 3) {
				int l = a[x], cb = b[x], cr = c[x];
				o[0] = clamp[l + cr_r[cr]];
				o[1] = clamp[l + ((cb_g[cb] + cr_g[cr]) >> 16)];
				o[2] = clamp[l + cb_b[cb]];
			}
		else
			for (int x = 0; x < j->outw; x++, o += 3) {
				o[0] = a[x];
				o[1] = b[x];
				o[2] = c[x];
			}
		if (j->ncomp == 4) {
			/* Adobe writes CMYK upside down: 255 is no ink. */
			const uint8_t *k = samples(j, &j->comp[3], ry, tmp + 3 * j->outw);
			o = row;
			for (int x = 0; x < j->outw; x++, o += 3) {
				unsigned kk = j->adobe ? k[x] : 255 - k[x];
				for (int i = 0; i < 3; i++) o[i] = (j->adobe ? o[i] : 255 - o[i]) * kk / 255;
			}
		}
		pic_row(s, y, row);
	}
}

/* ---------------------------------------------------------------- scans */

static int start_output(J *j, PicSink *s)
{
	int d = pic_begin(s, j->w, j->h, j->ncomp == 1, 1);
	if (!d) return -1;
	s->pic.turn = j->turn;
	j->bs = 8 / d;
	j->outw = (j->w + d - 1) / d;
	j->outh = (j->h + d - 1) / d;
	for (int i = 0; i < j->ncomp; i++) {
		Comp *c = &j->comp[i];
		c->lw = c->bw * j->bs;
		c->line = malloc((size_t)c->lw * c->v * j->bs);
		if (!c->line) {
			s->err = "There is not enough memory to show the picture.";
			return -1;
		}
	}
	color_tables();
	return 0;
}

/* The usual case: one scan with every component, straight to the sink. */
static int scan_stream(J *j, PicSink *s)
{
	if (start_output(j, s)) return -1;
	uint8_t *row = malloc((size_t)j->outw * 3), *tmp = malloc((size_t)j->outw * 4);
	int16_t blk[64];
	int rc = row && tmp ? 0 : -1, count = 0;
	uint32_t each = 0;	/* blocks in an MCU */
	for (int i = 0; i < j->ncomp; i++) each += j->comp[i].h * j->comp[i].v;
	for (int my = 0; my < j->mcuy && !rc; my++) {
		for (int mx = 0; mx < j->mcux; mx++) {
			if (j->restart && count && count % j->restart == 0) restart(j);
			count++;
			if (j->work < each) { rc = -1; break; }
			j->work -= each;
			for (int i = 0; i < j->ncomp; i++) {
				Comp *c = &j->comp[i];
				for (int by = 0; by < c->v; by++)
					for (int bx = 0; bx < c->h; bx++) {
						memset(blk, 0, sizeof blk);
						int last = block_baseline(j, c, blk);
						idct(blk, last, c->line + (size_t)by * j->bs * c->lw + (mx * c->h + bx) * j->bs,
						     c->lw, j->bs);
					}
			}
			if (j->bad || j->starved > 64) { rc = -1; break; }
		}
		if (!rc) emit(j, s, my, row, tmp);
	}
	free(row);
	free(tmp);
	return rc;
}

/* One scan into the coefficient store. ns components, listed in which[]. */
static int scan_buffered(J *j, const int *which, int ns)
{
	int count = 0;
	if (ns == 1) {
		Comp *c = &j->comp[which[0]];
		for (int by = 0; by < c->rh; by++)
			for (int bx = 0; bx < c->rw; bx++) {
				if (j->restart && count && count % j->restart == 0) restart(j);
				count++;
				if (!j->work) return -1;
				j->work--;
				size_t at = (size_t)by * c->bw + bx;
				int16_t *blk = c->coef + at * 64;
				if (!j->ss) block_dc(j, c, blk);
				if (j->se) block_ac(j, c, blk, c->last + at);
				if (j->bad || j->starved > 64) return -1;
			}
		return 0;
	}
	uint32_t each = 0;
	for (int i = 0; i < ns; i++) each += j->comp[which[i]].h * j->comp[which[i]].v;
	for (int my = 0; my < j->mcuy; my++)
		for (int mx = 0; mx < j->mcux; mx++) {
			if (j->restart && count && count % j->restart == 0) restart(j);
			count++;
			if (j->work < each) return -1;
			j->work -= each;
			for (int i = 0; i < ns; i++) {
				Comp *c = &j->comp[which[i]];
				for (int by = 0; by < c->v; by++)
					for (int bx = 0; bx < c->h; bx++) {
						size_t at = (size_t)(my * c->v + by) * c->bw + mx * c->h + bx;
						int16_t *blk = c->coef + at * 64;
						block_dc(j, c, blk);
						if (j->se) block_ac(j, c, blk, c->last + at);
					}
			}
			if (j->bad || j->starved > 64) return -1;
		}
	return 0;
}

static int output_buffered(J *j, PicSink *s)
{
	if (start_output(j, s)) return -1;
	uint8_t *row = malloc((size_t)j->outw * 3), *tmp = malloc((size_t)j->outw * 4);
	int16_t blk[64];
	if (!row || !tmp) { free(row); free(tmp); return -1; }
	for (int my = 0; my < j->mcuy; my++) {
		for (int i = 0; i < j->ncomp; i++) {
			Comp *c = &j->comp[i];
			const uint16_t *q = j->qt[c->tq];
			for (int by = 0; by < c->v; by++)
				for (int bx = 0; bx < c->bw; bx++) {
					const int16_t *co = c->coef + ((size_t)(my * c->v + by) * c->bw + bx) * 64;
					int last = 0;
					for (int k = 0; k < 64; k++) {
						blk[k] = co[k] ? dequant(co[k], q[k]) : 0;
						if (k && co[k]) last = 1;
					}
					idct(blk, last, c->line + (size_t)by * j->bs * c->lw + bx * j->bs, c->lw, j->bs);
				}
		}
		emit(j, s, my, row, tmp);
	}
	free(row);
	free(tmp);
	return 0;
}

/* -------------------------------------------------------------- markers */

/* EXIF: the orientation tag of the first directory, as quarter turns. */
static int exif_turn(const uint8_t *p, size_t n)
{
	if (n < 14 || memcmp(p, "Exif\0\0", 6)) return 0;
	p += 6;
	n -= 6;
	int le = p[0] == 'I';
	#define RD16(q) (le ? pic_le16(q) : pic_be16(q))
	uint32_t off = le ? pic_le32(p + 4) : pic_be32(p + 4);
	if (off > n - 2) return 0;
	unsigned count = RD16(p + off);
	for (unsigned i = 0; i < count && off + 2 + (i + 1) * 12 <= n; i++) {
		const uint8_t *e = p + off + 2 + i * 12;
		if (RD16(e) == 0x0112) {
			static const uint8_t turns[9] = { 0, 0, 0, 2, 2, 1, 1, 3, 3 };
			unsigned v = RD16(e + 8);
			return v < 9 ? turns[v] : 0;
		}
	}
	#undef RD16
	return 0;
}

int jpeg_decode(const uint8_t *d, size_t n, PicSink *s)
{
	J *j = calloc(1, sizeof *j);
	if (!j) return -1;
	j->d = d;
	j->n = n;
	j->transform = -1;
	int rc = -1, buffered = 0, scans = 0, cut = 0;
	size_t pos = 2;
	while (span_ok(pos, 4, n)) {
		if (d[pos] != 0xff) { pos++; continue; }
		unsigned m = d[pos + 1];
		if (m == 0xff || m == 0) { pos++; continue; }
		if (m == 0xd8 || (m >= 0xd0 && m <= 0xd7) || m == 0x01) { pos += 2; continue; }
		if (m == 0xd9) break;
		size_t len = pic_be16(d + pos + 2);
		if (len < 2 || len > n - pos - 2) break;
		const uint8_t *p = d + pos + 4;
		size_t pn = len - 2;
		pos += 2 + len;
		if (m == 0xe1 && !j->turn) j->turn = exif_turn(p, pn);
		else if (m == 0xee && pn >= 12 && !memcmp(p, "Adobe", 5)) {
			j->adobe = 1;
			j->transform = p[11];
		} else if (m == 0xdb) {
			while (pn >= 65) {
				int wide = p[0] >> 4, t = p[0] & 15;
				size_t need = 1 + (wide ? 128 : 64);
				if (t > 3 || wide > 1 || pn < need) break;
				for (int k = 0; k < 64; k++) j->qt[t][zz[k]] = wide ? pic_be16(p + 1 + 2 * k) : p[1 + k];
				p += need;
				pn -= need;
			}
		} else if (m == 0xc4) {
			while (pn >= 17) {
				int cls = p[0] >> 4, t = p[0] & 15, total = 0;
				for (int k = 0; k < 16; k++) total += p[1 + k];
				if (cls > 1 || t > 3 || total > 256 || pn < 17 + (size_t)total) goto done;
				if (build(cls ? &j->ac[t] : &j->dc[t], p + 1, p + 17, total)) goto done;
				p += 17 + total;
				pn -= 17 + total;
			}
		} else if (m == 0xdd && pn >= 2) j->restart = pic_be16(p);
		else if (m == 0xc0 || m == 0xc1 || m == 0xc2) {
			if (j->ncomp || pn < 6 || p[0] != 8) {
				if (!j->ncomp && pn >= 1 && p[0] != 8) s->err = "JPEG pictures with 12-bit samples cannot be shown.";
				goto done;
			}
			j->progressive = m == 0xc2;
			j->h = pic_be16(p + 1);
			j->w = pic_be16(p + 3);
			j->ncomp = p[5];
			if ((j->ncomp != 1 && j->ncomp != 3 && j->ncomp != 4) || pn < 6 + 3 * (size_t)j->ncomp || !j->w || !j->h) {
				j->ncomp = 0;
				goto done;
			}
			/* Before its size is reported, or anything is sized by it. */
			if (j->w > PIC_MAX_SIDE || j->h > PIC_MAX_SIDE) {
				s->err = "The picture's size is not valid.";
				j->ncomp = 0;
				goto done;
			}
			for (int i = 0; i < j->ncomp; i++) {
				Comp *c = &j->comp[i];
				c->id = p[6 + 3 * i];
				c->h = p[7 + 3 * i] >> 4;
				c->v = p[7 + 3 * i] & 15;
				c->tq = p[8 + 3 * i] & 3;
				if (c->h < 1 || c->h > 4 || c->v < 1 || c->v > 4) { j->ncomp = 0; goto done; }
				if (j->ncomp == 1) c->h = c->v = 1;
				if (c->h > j->hmax) j->hmax = c->h;
				if (c->v > j->vmax) j->vmax = c->v;
			}
			j->mcux = (j->w + 8 * j->hmax - 1) / (8 * j->hmax);
			j->mcuy = (j->h + 8 * j->vmax - 1) / (8 * j->vmax);
			uint64_t blocks = 0;
			for (int i = 0; i < j->ncomp; i++) {
				Comp *c = &j->comp[i];
				c->bw = j->mcux * c->h;
				c->bh = j->mcuy * c->v;
				c->rw = ((j->w * c->h + j->hmax - 1) / j->hmax + 7) / 8;
				c->rh = ((j->h * c->v + j->vmax - 1) / j->vmax + 7) / 8;
				blocks += (uint64_t)c->bw * c->bh;
			}
			uint64_t most = blocks * JPEG_PASSES, mine = blocks * JPEG_FREE + (uint64_t)n * JPEG_PER_BYTE;
			if (mine < most) most = mine;
			most += 4096;
			j->work = most > UINT32_MAX ? UINT32_MAX : (uint32_t)most;
			s->pic.turn = j->turn;
			if (pic_size(s, j->w, j->h)) goto done;
			if (j->transform < 0)
				j->transform = j->ncomp == 3 && j->comp[0].id == 'R' && j->comp[1].id == 'G' && j->comp[2].id == 'B' ? 0 : 1;
		} else if ((m >= 0xc3 && m <= 0xcf) && m != 0xc8 && m != 0xcc) {
			s->err = "This kind of JPEG picture (lossless or arithmetic coded) cannot be shown.";
			goto done;
		} else if (m == 0xda) {
			if (!j->ncomp || pn < 1) goto done;
			int ns = p[0], which[4];
			if (ns < 1 || ns > 4 || pn < 4 + 2 * (size_t)ns) goto done;
			for (int i = 0; i < ns; i++) {
				int k = 0;
				while (k < j->ncomp && j->comp[k].id != p[1 + 2 * i]) k++;
				if (k == j->ncomp) goto done;
				which[i] = k;
				j->comp[k].td = p[2 + 2 * i] >> 4 & 3;
				j->comp[k].ta = p[2 + 2 * i] & 3;
				j->comp[k].pred = 0;
			}
			j->ss = p[1 + 2 * ns];
			j->se = p[2 + 2 * ns];
			j->ah = p[3 + 2 * ns] >> 4;
			j->al = p[3 + 2 * ns] & 15;
			if (j->ss > 63 || j->se > 63 || j->ss > j->se || j->al > 13) goto done;
			j->pos = pos;
			j->bits = 0;
			j->nbits = j->marker = j->eobrun = j->starved = 0;
			if (!j->progressive && ns == j->ncomp && !scans) {
				rc = scan_stream(j, s);
				goto done;
			}
			if (!j->progressive) {
				j->ss = 0;
				j->se = 63;
				j->ah = j->al = 0;
			} else if (j->ss && ns != 1) goto done;
			if (!buffered) {
				/* Every coefficient of the picture at once: a sum that
				 * does not fit 32 bits for a large picture. */
				uint64_t total = 0;
				for (int i = 0; i < j->ncomp; i++) total += (uint64_t)j->comp[i].bw * j->comp[i].bh * (64 * sizeof(int16_t) + 1);
				if (total > allowance(s->max_bytes, 3)) {
					s->err = "There is not enough memory to show this progressive JPEG picture.";
					goto done;
				}
				for (int i = 0; i < j->ncomp; i++) {
					Comp *c = &j->comp[i];
					c->coef = calloc((size_t)c->bw * c->bh, 64 * sizeof(int16_t));
					c->last = calloc((size_t)c->bw * c->bh, 1);
					if (!c->coef || !c->last) {
						s->err = "There is not enough memory to show this progressive JPEG picture.";
						goto done;
					}
				}
				buffered = 1;
			}
			scans++;
			/* A scan that is damaged, cut short or past the work allowed
			 * still leaves the coarser ones to show. */
			if (scan_buffered(j, which, ns)) {
				cut = 1;
				break;
			}
			pos = j->pos;
		}
	}
	if (buffered) {
		rc = output_buffered(j, s);
		/* Shown, and said to be damaged: it is not all of the picture. */
		if (!rc && cut) rc = -1;
	}
done:
	for (int i = 0; i < 4; i++) {
		free(j->comp[i].coef);
		free(j->comp[i].last);
		free(j->comp[i].line);
	}
	free(j);
	return rc;
}
