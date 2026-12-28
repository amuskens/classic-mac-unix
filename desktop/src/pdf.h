/*
 * pdf.h - PDF pages for Preview (docs/preview.md).
 *
 * pdf.c reads the file's structure: objects, cross-reference tables and
 * streams, object streams, filters and the page tree. pdf_page.c draws a
 * page into a Pic. Integer arithmetic only. The file is untrusted.
 */
#ifndef DESK_PDF_H
#define DESK_PDF_H

#include <stddef.h>
#include <stdint.h>
#include "pic.h"

typedef struct Pdf Pdf;

/* d must stay mapped while the Pdf is open. max_work: bytes it may use
 * for its tables and for unpacked streams. NULL with *err set. */
Pdf *pdf_open(const uint8_t *d, size_t n, long max_work, const char **err);
void pdf_close(Pdf *pdf);
int pdf_pages(const Pdf *pdf);
/* A page's size in points as it is to be seen (after /Rotate). 0 or -1. */
int pdf_page_size(Pdf *pdf, int page, int *w, int *h);
/* Draw a page scaled to w x h pixels into a new picture, gray or RGB565.
 * 0, or -1 with *err set. *skipped counts what could not be drawn. */
int pdf_render(Pdf *pdf, int page, int w, int h, int gray, Pic *out, const char **err, int *skipped);

/* ---- between pdf.c and pdf_page.c ---- */

enum { P_NULL, P_BOOL, P_INT, P_REAL, P_STR, P_HEX, P_NAME, P_ARRAY, P_DICT, P_REF, P_STREAM, P_OP, P_END };

typedef struct {
	uint8_t type;
	int32_t num;			/* P_INT, P_BOOL, P_REF; P_REAL in 1/65536 */
	const uint8_t *p, *end;		/* what lies inside the delimiters; a stream's dictionary */
	const uint8_t *data, *data_end;	/* P_STREAM: its bytes as stored */
} PdfObj;

/* The next object at p. Returns where it ends, or NULL at the end. */
const uint8_t *pdf_token(const uint8_t *p, const uint8_t *end, PdfObj *o);
int pdf_is(const PdfObj *o, const char *name);		/* a name or operator with this spelling */
int32_t pdf_fix(const PdfObj *o);			/* a number in 1/65536 */
int pdf_int(const PdfObj *o);
/* A string's bytes. Returns their count, at most max. */
int pdf_string(const PdfObj *o, uint8_t *out, int max);
/* Follow a reference. */
void pdf_resolve(Pdf *pdf, PdfObj *o);
/* A dictionary's (or stream's) entry, resolved. 0 if there is none. */
int pdf_get(Pdf *pdf, const PdfObj *dict, const char *key, PdfObj *out);
/* The same, not resolved (to learn the object number). */
int pdf_get_raw(const PdfObj *dict, const char *key, PdfObj *out);
/* Walk an array: *at starts at the array's p. 0 at the end. */
int pdf_next(Pdf *pdf, const PdfObj *array, const uint8_t **at, PdfObj *out);
/* A page's dictionary, its box in 1/65536 point and its rotation. */
int pdf_page(Pdf *pdf, int page, PdfObj *dict, PdfObj *resources, int32_t box[4], int *rotate);

struct Inflate;
typedef struct {
	const uint8_t *in, *end;	/* stored bytes, after the filters before the last */
	int kind;			/* the last filter: 0 none, 1 Flate, 2 LZW */
	int image;			/* 'D' DCT, 'J' JPEG 2000, 'C' fax, 'B' JBIG2: in..end is that file */
	struct Inflate *z;
	void *lzw;
	uint8_t *own;			/* a buffer in..end points into */
	int predictor, bpp, rowbytes, have, pos, err;
	long room;			/* bytes the two rows have room for: grows to rowbytes */
	int ended;			/* a short row was read: the stream's last */
	uint8_t *row, *prev;		/* this row and the one before it */
} PdfStream;

/* Open a stream's data for reading through its filters. o is a P_STREAM,
 * or a dictionary with data/data_end set (an inline image). 0 or -1. */
int pdf_stream_open(Pdf *pdf, const PdfObj *o, PdfStream *s);
long pdf_stream_read(PdfStream *s, uint8_t *out, long n);
void pdf_stream_close(PdfStream *s);
/* All of a stream, at most max bytes: to free. NULL if it cannot be read. */
uint8_t *pdf_stream_all(Pdf *pdf, const PdfObj *o, size_t *n, size_t max);
long pdf_max_work(const Pdf *pdf);

#endif
