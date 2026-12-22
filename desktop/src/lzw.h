/*
 * lzw.h - the LZW of TIFF and PDF: codes of 9 to 12 bits, most significant
 * bit first, 256 clears the table and 257 ends the data. (GIF's differs
 * and lives with GIF.) Output is pulled a piece at a time.
 */
#ifndef DESK_LZW_H
#define DESK_LZW_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
	const uint8_t *in, *end;
	uint32_t bits;
	int nbits, width, next, old, early, done, err;
	int sp;			/* bytes waiting on the stack */
	uint16_t prefix[4096];
	uint8_t suffix[4096], first[4096], stack[4097];
} Lzw;

/* early: the code width grows one code early (TIFF, and PDF by default). */
void lzw_init(Lzw *z, const uint8_t *in, size_t n, int early);
long lzw_read(Lzw *z, uint8_t *out, long n);

#endif
