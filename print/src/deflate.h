// A small streaming zlib (RFC 1950/1951) compressor: LZ77 with hash chains
// and fixed Huffman codes, falling back to stored blocks for data that does
// not compress (photographs). Written for this project because the m68k
// build image has no zlib; see docs/printing.md.
#ifndef MP_DEFLATE_H
#define MP_DEFLATE_H

#include <stddef.h>
#include <stdint.h>

typedef void (*DeflateSink)(void* ctx, const uint8_t* p, size_t n);

struct Deflater;
// max_chain: hash chain length tried per position (speed/size trade-off)
Deflater* deflate_new(DeflateSink sink, void* ctx, int max_chain);
void deflate_write(Deflater* d, const void* p, size_t n);
// Ends the stream (final block and Adler-32). The object is freed.
void deflate_finish(Deflater* d);
// Frees without finishing (error paths)
void deflate_free(Deflater* d);

#endif
