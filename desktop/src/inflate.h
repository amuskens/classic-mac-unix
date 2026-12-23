/*
 * inflate.h - Deflate (RFC 1951) and zlib (RFC 1950) decompression for
 * Preview: PNG, and later the streams inside PDF and zip documents.
 *
 * The input is untrusted. Output is pulled a piece at a time, so a caller
 * never holds more than it asked for; the state is about 36 KiB.
 */
#ifndef DESK_INFLATE_H
#define DESK_INFLATE_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
	uint16_t count[16], sym[288];
	uint16_t fast[1024];	/* length << 9 | symbol, 0 = a longer code */
} InflateCodes;

typedef struct Inflate Inflate;
struct Inflate {
	const uint8_t *in, *end;
	/* Optional: point in/end at the next piece of input (the next IDAT
	 * chunk) and return 1, or return 0 at the end. */
	int (*more)(Inflate *z);
	void *user;
	uint32_t bits;
	int nbits, pad;
	int state, last, err;
	unsigned left, dist;	/* stored bytes, or the rest of a match */
	unsigned long total;
	InflateCodes lit, dst;
	uint8_t win[32768];
};

/* zlib: the data has the two-byte zlib header (and a checksum, not checked). */
void inflate_init(Inflate *z, const uint8_t *in, size_t n, int zlib);
/* Up to n bytes. Fewer means the end of the data, or damage (z->err). */
long inflate_read(Inflate *z, uint8_t *out, long n);

#endif
