/*
 * inflate.c - Deflate decompression (inflate.h).
 */
#include <string.h>
#include "inflate.h"

enum { ST_HEAD, ST_STORED, ST_CODES, ST_MATCH, ST_DONE };

/* Make at least n bits available (n <= 16). Past the end of the input the
 * stream reads as zeros: the last code may be shorter than the look-ahead.
 * More than a few bytes of that is damage. */
static void need(Inflate *z, int n)
{
	while (z->nbits < n) {
		if (z->in == z->end && !(z->more && z->more(z) && z->in < z->end)) {
			if (++z->pad > 4) z->err = 1;
			z->nbits += 8;
			continue;
		}
		z->bits |= (uint32_t)*z->in++ << z->nbits;
		z->nbits += 8;
	}
}

static unsigned take(Inflate *z, int n)
{
	if (!n) return 0;
	need(z, n);
	unsigned v = z->bits & ((1u << n) - 1);
	z->bits >>= n;
	z->nbits -= n;
	return v;
}

/* Canonical Huffman codes from code lengths. Returns -1 for an
 * over-subscribed set, 0 for a complete one, 1 for an incomplete one. */
static int build(InflateCodes *h, const uint8_t *len, int n)
{
	uint16_t offs[16];
	memset(h->count, 0, sizeof h->count);
	memset(h->fast, 0, sizeof h->fast);
	for (int i = 0; i < n; i++) h->count[len[i]]++;
	h->count[0] = 0;
	int left = 1;
	for (int l = 1; l < 16; l++) {
		left = (left << 1) - h->count[l];
		if (left < 0) return -1;
	}
	offs[1] = 0;
	for (int l = 1; l < 15; l++) offs[l + 1] = offs[l] + h->count[l];
	for (int i = 0; i < n; i++)
		if (len[i]) h->sym[offs[len[i]]++] = i;
	unsigned code = 0, index = 0;
	for (int l = 1; l <= 10; l++) {
		for (unsigned k = 0; k < h->count[l]; k++, code++) {
			unsigned rev = 0;
			for (int b = 0; b < l; b++)
				if (code & (1u << b)) rev |= 1u << (l - 1 - b);
			for (unsigned j = rev; j < 1024; j += 1u << l)
				h->fast[j] = l << 9 | h->sym[index + k];
		}
		index += h->count[l];
		code <<= 1;
	}
	return left > 0;
}

static int decode(Inflate *z, const InflateCodes *h)
{
	need(z, 15);
	unsigned e = h->fast[z->bits & 1023];
	if (e) {
		z->bits >>= e >> 9;
		z->nbits -= e >> 9;
		return e & 511;
	}
	int code = 0, first = 0, index = 0;
	for (int l = 1; l <= 15; l++) {
		code |= (z->bits >> (l - 1)) & 1;
		int count = h->count[l];
		if (code - count < first) {
			z->bits >>= l;
			z->nbits -= l;
			return h->sym[index + (code - first)];
		}
		index += count;
		first = (first + count) << 1;
		code <<= 1;
	}
	z->err = 1;
	return -1;
}

static void fixed_codes(Inflate *z)
{
	uint8_t len[288];
	int i = 0;
	for (; i < 144; i++) len[i] = 8;
	for (; i < 256; i++) len[i] = 9;
	for (; i < 280; i++) len[i] = 7;
	for (; i < 288; i++) len[i] = 8;
	build(&z->lit, len, 288);
	for (i = 0; i < 30; i++) len[i] = 5;
	build(&z->dst, len, 30);
}

static void dynamic_codes(Inflate *z)
{
	static const uint8_t order[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
	uint8_t len[320];
	int nlen = take(z, 5) + 257, ndist = take(z, 5) + 1, ncode = take(z, 4) + 4;
	if (nlen > 286 || ndist > 30) { z->err = 1; return; }
	memset(len, 0, 19);
	for (int i = 0; i < ncode; i++) len[order[i]] = take(z, 3);
	/* The code length code may be incomplete only in degenerate files;
	 * decode() then fails on a code that does not exist. */
	if (build(&z->lit, len, 19) < 0) { z->err = 1; return; }
	int i = 0;
	while (i < nlen + ndist && !z->err) {
		int sym = decode(z, &z->lit), rep, val = 0;
		if (sym < 0) return;
		if (sym < 16) { len[i++] = sym; continue; }
		if (sym == 16) {
			if (!i) { z->err = 1; return; }
			val = len[i - 1];
			rep = 3 + take(z, 2);
		} else if (sym == 17) rep = 3 + take(z, 3);
		else rep = 11 + take(z, 7);
		if (i + rep > nlen + ndist) { z->err = 1; return; }
		while (rep--) len[i++] = val;
	}
	if (z->err || !len[256]) { z->err = 1; return; }
	uint8_t dlen[30];
	memcpy(dlen, len + nlen, ndist);
	/* Incomplete codes pass: decode() fails on a code that is not there. */
	if (build(&z->lit, len, nlen) < 0 || build(&z->dst, dlen, ndist) < 0) z->err = 1;
}

void inflate_init(Inflate *z, const uint8_t *in, size_t n, int zlib)
{
	z->in = in;
	z->end = in + n;
	z->more = NULL;
	z->user = NULL;
	z->bits = 0;
	z->nbits = z->pad = 0;
	z->state = ST_HEAD;
	z->last = z->err = 0;
	z->left = z->dist = 0;
	z->total = 0;
	if (zlib) {
		if (n < 2 || (in[0] & 15) != 8 || (in[1] & 0x20)) z->err = 1;
		else z->in += 2;
	}
}

long inflate_read(Inflate *z, uint8_t *out, long n)
{
	static const uint16_t lbase[29] = { 3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59,
					    67, 83, 99, 115, 131, 163, 195, 227, 258 };
	static const uint8_t lext[29] = { 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3,
					  4, 4, 4, 4, 5, 5, 5, 5, 0 };
	static const uint16_t dbase[30] = { 1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513,
					    769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577 };
	static const uint8_t dext[30] = { 0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8,
					  9, 9, 10, 10, 11, 11, 12, 12, 13, 13 };
	long got = 0;
	while (got < n && !z->err) {
		switch (z->state) {
		case ST_HEAD: {
			if (z->last) { z->state = ST_DONE; break; }
			z->last = take(z, 1);
			unsigned type = take(z, 2);
			if (type == 0) {
				/* A stored block starts at a byte boundary. */
				z->bits >>= z->nbits & 7;
				z->nbits &= ~7;
				unsigned len = take(z, 16), inv = take(z, 16);
				if ((len ^ inv) != 0xffff) { z->err = 1; break; }
				z->left = len;
				z->state = ST_STORED;
			} else if (type == 1) {
				fixed_codes(z);
				z->state = ST_CODES;
			} else if (type == 2) {
				dynamic_codes(z);
				z->state = ST_CODES;
			} else z->err = 1;
			break;
		}
		case ST_STORED:
			while (z->left && got < n && !z->err) {
				uint8_t c = take(z, 8);
				if (z->pad) { z->err = 1; break; }
				z->win[z->total++ & 32767] = c;
				out[got++] = c;
				z->left--;
			}
			if (!z->left) z->state = ST_HEAD;
			break;
		case ST_CODES: {
			int sym = decode(z, &z->lit);
			if (sym < 0) break;
			if (sym < 256) {
				z->win[z->total++ & 32767] = sym;
				out[got++] = sym;
			} else if (sym == 256) z->state = ST_HEAD;
			else {
				sym -= 257;
				if (sym >= 29) { z->err = 1; break; }
				z->left = lbase[sym] + take(z, lext[sym]);
				int d = decode(z, &z->dst);
				if (d < 0 || d >= 30) { z->err = 1; break; }
				z->dist = dbase[d] + take(z, dext[d]);
				if (z->dist > z->total) { z->err = 1; break; }
				z->state = ST_MATCH;
			}
			break;
		}
		case ST_MATCH:
			while (z->left && got < n) {
				uint8_t c = z->win[(z->total - z->dist) & 32767];
				z->win[z->total++ & 32767] = c;
				out[got++] = c;
				z->left--;
			}
			if (!z->left) z->state = ST_CODES;
			break;
		default:
			return got;
		}
	}
	return got;
}
