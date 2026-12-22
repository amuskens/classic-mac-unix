/*
 * lzw.c - LZW decompression for TIFF and PDF (lzw.h).
 */
#include "lzw.h"

void lzw_init(Lzw *z, const uint8_t *in, size_t n, int early)
{
	z->in = in;
	z->end = in + n;
	z->bits = 0;
	z->nbits = z->sp = z->done = z->err = 0;
	z->width = 9;
	z->next = 258;
	z->old = -1;
	z->early = early != 0;
	for (int i = 0; i < 256; i++) {
		z->suffix[i] = z->first[i] = i;
		z->prefix[i] = 0xffff;
	}
}

static int code(Lzw *z)
{
	while (z->nbits < z->width) {
		if (z->in == z->end) return 257;
		z->bits = z->bits << 8 | *z->in++;
		z->nbits += 8;
	}
	z->nbits -= z->width;
	return z->bits >> z->nbits & ((1 << z->width) - 1);
}

long lzw_read(Lzw *z, uint8_t *out, long n)
{
	long got = 0;
	while (got < n) {
		if (z->sp) {
			out[got++] = z->stack[--z->sp];
			continue;
		}
		if (z->done) break;
		int c = code(z);
		if (c == 257) { z->done = 1; break; }
		if (c == 256) {
			z->width = 9;
			z->next = 258;
			z->old = -1;
			continue;
		}
		if (z->old < 0) {
			if (c > 255) { z->err = z->done = 1; break; }
			z->stack[z->sp++] = c;
			z->old = c;
			continue;
		}
		int cur = c;
		if (c >= z->next) {
			/* The string being defined: the old one and its own first byte. */
			if (c > z->next || z->next >= 4096) { z->err = z->done = 1; break; }
			z->stack[z->sp++] = z->first[z->old];
			cur = z->old;
		}
		while (cur > 255 && z->sp < 4096) {
			z->stack[z->sp++] = z->suffix[cur];
			cur = z->prefix[cur];
		}
		z->stack[z->sp++] = cur;
		if (z->next < 4096) {
			z->prefix[z->next] = z->old;
			z->suffix[z->next] = cur;
			z->first[z->next] = z->first[z->old];
			z->next++;
			if (z->next + z->early == 1 << z->width && z->width < 12) z->width++;
		}
		z->old = c;
	}
	return got;
}
