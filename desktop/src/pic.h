/*
 * pic.h - still pictures for Preview and Quick Look (docs/preview.md).
 *
 * A decoder reads a whole file from memory (the caller maps it) and hands
 * rows to a PicSink. The sink keeps the picture in a form that suits a
 * small Mac: one byte a pixel for gray pictures, RGB565 otherwise, and
 * reduced by a whole factor while it arrives if it would not fit the
 * memory allowed or is far larger than the place it will be shown.
 * pic_draw scales, turns and dithers it into a window. No floating point.
 *
 * Every file is untrusted: decoders check each length and offset (with
 * bounds.h, where the arithmetic cannot wrap in 32 bits), and a damaged
 * file ends with what was decoded so far. So does one that asks for more
 * work than its size accounts for (pic_jpeg.c, the PICT part of
 * pic_formats.c).
 */
#ifndef DESK_PIC_H
#define DESK_PIC_H

#include <stddef.h>
#include <stdint.h>
#include "gfx.h"

#define PIC_MAX_SIDE 30000

typedef struct {
	int w, h;		/* stored pixels */
	int full_w, full_h;	/* the file's own size */
	int gray;		/* one byte a pixel; otherwise a uint16_t, RGB565 */
	int turn;		/* quarter turns clockwise the file asks for (EXIF) */
	uint8_t *px;
} Pic;

typedef struct {
	/* Set before decoding. */
	long max_bytes;		/* memory for the stored picture */
	int want_w, want_h;	/* 0, or the area it will be fitted into */
	int probe;		/* only the size is wanted (pic.full_w, full_h, turn) */
	/* The result. err is a sentence for the user, or NULL. */
	Pic pic;
	const char *err;
	int partial;		/* the file was damaged part of the way */
	int pages;		/* pictures in the file (TIFF), at least 1 */
	/* private */
	int in_w, in_h, n, row, rows, got;
	uint32_t *acc;
} PicSink;

enum { PIC_NONE, PIC_PNG, PIC_JPEG, PIC_GIF, PIC_BMP, PIC_PNM, PIC_TIFF, PIC_PICT, PIC_PAINT, PIC_KINDS };

/* What the first bytes of a file are. name (may be NULL) and mactype (four
 * bytes, may be NULL) settle the formats that have no signature. */
int pic_sniff(const uint8_t *d, size_t n, const char *name, const char *mactype);
const char *pic_kind_name(int kind);
/* Decode picture number `page` (from 0). 0, or -1 with s->err set. A
 * damaged file that gave some rows returns 0 with s->partial. */
int pic_decode(int kind, const uint8_t *d, size_t n, int page, PicSink *s);
void pic_free(Pic *p);
/* A copy reduced by the whole factor k (for zooming far out). 0 or -1. */
int pic_reduce(const Pic *p, int k, Pic *out);
/* Draw the picture scaled to dw x dh (its size after `turn` quarter turns
 * clockwise) with its top-left corner at ox, oy; only inside clip. */
void pic_draw(Surface *s, const Pic *p, int ox, int oy, int dw, int dh, int turn, Rect clip);
/* The size after fitting w x h into aw x ah without enlarging. */
void pic_fit(int w, int h, int aw, int ah, int *dw, int *dh);

/* ---- for the decoders ---- */

/* Announce the size. dct: the decoder can deliver the picture already
 * reduced by 2, 4 or 8 (JPEG). Returns that divisor (1 otherwise); rows
 * are then (w + divisor - 1) / divisor wide. 0 = refused, s->err is set. */
int pic_begin(PicSink *s, int w, int h, int gray, int dct);
/* The size, for decoders that know it long before pic_begin. Nonzero:
 * stop, nothing more is wanted. */
int pic_size(PicSink *s, int w, int h);
/* One row, gray bytes or R, G, B bytes. Rows come in order, top to bottom
 * or bottom to top. */
void pic_row(PicSink *s, int y, const uint8_t *row);
/* After the last row, for a caller that fills a sink itself and not
 * through pic_decode: stores the last reduced row and frees what the sink
 * worked with. The picture stays, to be freed with pic_free. */
void pic_end(PicSink *s);

int png_decode(const uint8_t *d, size_t n, PicSink *s);
int jpeg_decode(const uint8_t *d, size_t n, PicSink *s);
int gif_decode(const uint8_t *d, size_t n, PicSink *s);
int bmp_decode(const uint8_t *d, size_t n, PicSink *s);
int pnm_decode(const uint8_t *d, size_t n, PicSink *s);
int tiff_decode(const uint8_t *d, size_t n, int page, PicSink *s);
int pict_decode(const uint8_t *d, size_t n, PicSink *s);
int paint_decode(const uint8_t *d, size_t n, PicSink *s);

static inline unsigned pic_be16(const uint8_t *p) { return p[0] << 8 | p[1]; }
static inline uint32_t pic_be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static inline unsigned pic_le16(const uint8_t *p) { return p[1] << 8 | p[0]; }
static inline uint32_t pic_le32(const uint8_t *p) { return (uint32_t)p[3] << 24 | p[2] << 16 | p[1] << 8 | p[0]; }

#endif
