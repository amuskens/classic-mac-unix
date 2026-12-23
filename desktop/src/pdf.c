/*
 * pdf.c - the structure of a PDF file (pdf.h): objects, the
 * cross-reference table in its old and new forms, object streams, stream
 * filters and the page tree. Follows ISO 32000-1.
 *
 * Objects are not copied out of the file: a PdfObj points at its text, in
 * the mapped file or in an unpacked object stream, and dictionaries and
 * arrays are read again each time they are asked. That keeps a large file
 * from costing more memory than its table of object positions.
 */
#define _GNU_SOURCE
#include <stdlib.h>
#include <string.h>
#include "bounds.h"
#include "inflate.h"
#include "lzw.h"
#include "pdf.h"

enum { MAX_OBJECTS = 2000000, MAX_DEPTH = 24, MAX_WORK = 1 << 30 };

typedef struct {
	uint32_t off;		/* in the file, or the number of the object stream */
	uint16_t idx;		/* place in the object stream */
	uint8_t type;		/* 0 not seen, 1 in the file, 2 in an object stream, 3 free */
} Xref;

typedef struct {
	int num, first;
	uint8_t *buf;
	size_t n;
} ObjStm;

struct Pdf {
	const uint8_t *d;
	size_t n;
	long max_work, used;
	Xref *x;
	int nx, cap;
	ObjStm *os;
	int nos;
	PdfObj root;
	int have_root, encrypted, pages, depth, walked;
};

/* ------------------------------------------------------------- objects */

static int ws(int c)
{
	return c == 0 || c == 9 || c == 10 || c == 12 || c == 13 || c == 32;
}

static int delim(int c)
{
	return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' || c == '%';
}

static const uint8_t *skip_ws(const uint8_t *p, const uint8_t *end)
{
	for (;;) {
		while (p < end && ws(*p)) p++;
		if (p >= end || *p != '%') return p;
		while (p < end && *p != '\n' && *p != '\r') p++;
	}
}

static const uint8_t *token(const uint8_t *p, const uint8_t *end, PdfObj *o, int depth)
{
	memset(o, 0, sizeof *o);
	o->type = P_END;
	p = skip_ws(p, end);
	if (p >= end) return NULL;
	int c = *p;
	if (c == '/') {
		o->type = P_NAME;
		o->p = ++p;
		while (p < end && !ws(*p) && !delim(*p)) p++;
		o->end = p;
		return p;
	}
	if (c == '(') {
		int level = 1;
		o->type = P_STR;
		o->p = ++p;
		for (; p < end; p++) {
			if (*p == '\\') p++;
			else if (*p == '(') level++;
			else if (*p == ')' && !--level) break;
		}
		if (p > end) p = end;
		o->end = p;
		return p < end ? p + 1 : p;
	}
	if (c == '[' || (c == '<' && p + 1 < end && p[1] == '<')) {
		int dict = c == '<';
		if (depth > 48) return NULL;
		p += dict ? 2 : 1;
		o->type = dict ? P_DICT : P_ARRAY;
		o->p = p;
		for (;;) {
			p = skip_ws(p, end);
			if (p >= end) {
				o->end = end;
				return end;
			}
			if (dict ? p[0] == '>' && p + 1 < end && p[1] == '>' : p[0] == ']') {
				o->end = p;
				return p + (dict ? 2 : 1);
			}
			PdfObj t;
			const uint8_t *q = token(p, end, &t, depth + 1);
			if (!q || q <= p) {
				o->type = P_END;
				return NULL;
			}
			p = q;
		}
	}
	if (c == '<') {
		o->type = P_HEX;
		o->p = ++p;
		while (p < end && *p != '>') p++;
		o->end = p;
		return p < end ? p + 1 : p;
	}
	if ((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.') {
		const uint8_t *q = p;
		int neg = 0, digits = 0;
		int64_t ip = 0;
		if (*q == '+' || *q == '-') neg = *q++ == '-';
		for (; q < end && *q >= '0' && *q <= '9'; q++, digits++)
			if (ip < 100000000000LL) ip = ip * 10 + *q - '0';
		if (q < end && *q == '.') {
			uint32_t f = 0, scale = 1;
			for (q++; q < end && *q >= '0' && *q <= '9'; q++, digits++)
				if (scale < 100000) {
					f = f * 10 + *q - '0';
					scale *= 10;
				}
			if (digits) {
				if (ip > 32767) ip = 32767;
				int32_t v = (int32_t)(ip << 16) + (int32_t)(((uint64_t)f << 16) / scale);
				if (ip == 32767) v = 0x7fffffff;
				o->type = P_REAL;
				o->num = neg ? -v : v;
				return q;
			}
		} else if (digits) {
			if (ip > 0x7fffffff) ip = 0x7fffffff;
			o->type = P_INT;
			o->num = neg ? -ip : ip;
			/* "12 0 R" is a reference to object 12. */
			if (!neg && q < end && ws(*q)) {
				const uint8_t *r = q, *g;
				while (r < end && ws(*r)) r++;
				for (g = r; r < end && *r >= '0' && *r <= '9'; r++) ;
				if (r > g && r < end && ws(*r)) {
					while (r < end && ws(*r)) r++;
					if (r < end && *r == 'R' && (r + 1 == end || ws(r[1]) || delim(r[1]))) {
						o->type = P_REF;
						return r + 1;
					}
				}
			}
			return q;
		}
	}
	o->type = P_OP;
	o->p = p;
	if (delim(c)) p++;
	else
		while (p < end && !ws(*p) && !delim(*p)) p++;
	if (p == o->p) p++;
	o->end = p;
	if (pdf_is(o, "true") || pdf_is(o, "false")) {
		o->type = P_BOOL;
		o->num = *o->p == 't';
	} else if (pdf_is(o, "null"))
		o->type = P_NULL;
	return p;
}

const uint8_t *pdf_token(const uint8_t *p, const uint8_t *end, PdfObj *o)
{
	return token(p, end, o, 0);
}

int pdf_is(const PdfObj *o, const char *name)
{
	size_t n = strlen(name);
	return (o->type == P_NAME || o->type == P_OP) && (size_t)(o->end - o->p) == n && !memcmp(o->p, name, n);
}

int32_t pdf_fix(const PdfObj *o)
{
	if (o->type == P_REAL) return o->num;
	if (o->type != P_INT) return 0;
	return o->num > 32767 ? 0x7fffffff : o->num < -32767 ? -0x7fffffff : o->num * 65536;
}

int pdf_int(const PdfObj *o)
{
	return o->type == P_INT ? o->num : o->type == P_REAL ? o->num / 65536 : 0;
}

static int hex(int c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

int pdf_string(const PdfObj *o, uint8_t *out, int max)
{
	const uint8_t *p = o->p, *end = o->end;
	int n = 0;
	if (o->type == P_HEX) {
		int half = -1;
		for (; p < end && n < max; p++) {
			int v = hex(*p);
			if (v < 0) continue;
			if (half < 0) half = v;
			else {
				out[n++] = half << 4 | v;
				half = -1;
			}
		}
		if (half >= 0 && n < max) out[n++] = half << 4;
		return n;
	}
	if (o->type != P_STR) return 0;
	while (p < end && n < max) {
		int c = *p++;
		if (c != '\\') {
			out[n++] = c;
			continue;
		}
		if (p >= end) break;
		c = *p++;
		if (c >= '0' && c <= '7') {
			int v = c - '0';
			for (int k = 0; k < 2 && p < end && *p >= '0' && *p <= '7'; k++) v = v * 8 + *p++ - '0';
			out[n++] = v;
		} else if (c == '\r') {
			if (p < end && *p == '\n') p++;
		} else if (c != '\n')
			out[n++] = c == 'n' ? '\n' : c == 'r' ? '\r' : c == 't' ? '\t' : c == 'b' ? 8 : c == 'f' ? 12 : c;
	}
	return n;
}

int pdf_get_raw(const PdfObj *dict, const char *key, PdfObj *out)
{
	const uint8_t *p = dict->p;
	if (dict->type != P_DICT && dict->type != P_STREAM) return 0;
	for (;;) {
		PdfObj k;
		p = pdf_token(p, dict->end, &k);
		if (!p) return 0;
		if (k.type != P_NAME) continue;
		int match = pdf_is(&k, key);
		p = pdf_token(p, dict->end, match ? out : &k);
		if (!p) return 0;
		if (match) return 1;
	}
}

int pdf_get(Pdf *pdf, const PdfObj *dict, const char *key, PdfObj *out)
{
	if (!pdf_get_raw(dict, key, out)) return 0;
	pdf_resolve(pdf, out);
	return out->type != P_NULL && out->type != P_END;
}

int pdf_next(Pdf *pdf, const PdfObj *array, const uint8_t **at, PdfObj *out)
{
	if (array->type != P_ARRAY) return 0;
	const uint8_t *p = pdf_token(*at, array->end, out);
	if (!p) return 0;
	*at = p;
	pdf_resolve(pdf, out);
	return 1;
}

/* ----------------------------------------------------- finding objects */

static int grow(Pdf *pdf, int n)
{
	if (n <= pdf->nx) return 0;
	if (n > MAX_OBJECTS) return -1;
	if (n > pdf->cap) {
		int cap = pdf->cap ? pdf->cap : 256;
		while (cap < n) cap *= 2;
		if ((long)cap * (long)sizeof(Xref) > pdf->max_work) return -1;
		Xref *x = realloc(pdf->x, cap * sizeof *x);
		if (!x) return -1;
		memset(x + pdf->cap, 0, (cap - pdf->cap) * sizeof *x);
		pdf->x = x;
		pdf->cap = cap;
	}
	pdf->nx = n;
	return 0;
}

/* The newest section of the table is read first and wins. num is a
 * number from the file, or the sum of two. */
static void set(Pdf *pdf, int64_t num, int type, uint32_t off, int idx, int force)
{
	if (num < 0 || num >= MAX_OBJECTS || grow(pdf, (int)num + 1)) return;
	if (pdf->x[num].type && !force) return;
	pdf->x[num].type = type;
	pdf->x[num].off = off;
	pdf->x[num].idx = idx;
}

static int parse_at(Pdf *pdf, size_t off, int num, PdfObj *o)
{
	const uint8_t *end = pdf->d + pdf->n, *p = pdf->d + off;
	PdfObj t;
	if (off >= pdf->n) return 0;
	if (!(p = pdf_token(p, end, &t)) || t.type != P_INT || (num >= 0 && t.num != num)) return 0;
	if (!(p = pdf_token(p, end, &t)) || t.type != P_INT) return 0;
	if (!(p = pdf_token(p, end, &t)) || !pdf_is(&t, "obj")) return 0;
	if (!(p = pdf_token(p, end, o))) return 0;
	if (o->type != P_DICT) return 1;
	const uint8_t *q = skip_ws(p, end);
	if (end - q < 6 || memcmp(q, "stream", 6)) return 1;
	q += 6;
	if (q < end && *q == '\r') q++;
	if (q < end && *q == '\n') q++;
	o->type = P_STREAM;
	o->data = q;
	PdfObj len;
	if (pdf_get(pdf, o, "Length", &len) && len.type == P_INT && len.num >= 0 && (size_t)len.num <= (size_t)(end - q)) {
		const uint8_t *e = skip_ws(q + len.num, end);
		if (end - e >= 9 && !memcmp(e, "endstream", 9)) {
			o->data_end = q + len.num;
			return 1;
		}
	}
	/* A wrong length: the data runs to the word that ends it. */
	const uint8_t *e = memmem(q, end - q, "endstream", 9);
	if (!e) e = end;
	if (e > q && e[-1] == '\n') e--;
	if (e > q && e[-1] == '\r') e--;
	o->data_end = e;
	return 1;
}

/* The unpacked object stream number num, or NULL. The pointer is good
 * until the next call.
 *
 * Reading a stream resolves references (its /Length, its filters), and
 * one to an object kept in another object stream comes back here and
 * grows the list, which moves it. So the new entry is filled in only at
 * the end, through the list as it is then, and nothing here keeps a
 * pointer into the list across those calls. Until then the entry has no
 * data, which makes a stream that needs itself come to nothing. */
static ObjStm *objstm(Pdf *pdf, int num)
{
	for (int i = 0; i < pdf->nos; i++)
		if (pdf->os[i].num == num) return pdf->os[i].buf ? &pdf->os[i] : NULL;
	ObjStm *list = realloc(pdf->os, (pdf->nos + 1) * sizeof *list);
	if (!list) return NULL;
	pdf->os = list;
	int at = pdf->nos++;
	memset(&list[at], 0, sizeof *list);
	list[at].num = num;
	PdfObj s, v;
	size_t n = 0;
	if (num < 0 || num >= pdf->nx || pdf->x[num].type != 1 || !parse_at(pdf, pdf->x[num].off, num, &s) || s.type != P_STREAM) return NULL;
	if (!pdf_get(pdf, &s, "First", &v) || v.type != P_INT || v.num < 0) return NULL;
	if (pdf->used >= pdf->max_work) return NULL;
	uint8_t *buf = pdf_stream_all(pdf, &s, &n, pdf->max_work - pdf->used);
	if (!buf) return NULL;
	/* The object streams it needed were read meanwhile and count too:
	 * a chain of them must not hold the allowance once each. */
	if (pdf->used >= pdf->max_work || n > pdf->max_work - pdf->used) {
		free(buf);
		return NULL;
	}
	ObjStm *os = &pdf->os[at];
	os->first = (size_t)v.num > n ? (int)n : v.num;
	os->buf = buf;
	os->n = n;
	pdf->used += n;
	return os;
}

static int load(Pdf *pdf, int num, PdfObj *o)
{
	int ok = 0;
	memset(o, 0, sizeof *o);
	if (num < 0 || num >= pdf->nx || pdf->depth >= MAX_DEPTH) return 0;
	Xref *x = &pdf->x[num];
	pdf->depth++;
	if (x->type == 1) ok = parse_at(pdf, x->off, num, o);
	else if (x->type == 2) {
		ObjStm *os = objstm(pdf, x->off);
		if (os) {
			/* The stream starts with pairs: object number, offset. */
			const uint8_t *p = os->buf, *end = os->buf + os->first;
			PdfObj a, b;
			for (int i = 0;; i++) {
				if (!(p = pdf_token(p, end, &a)) || !(p = pdf_token(p, end, &b))) break;
				if (a.type != P_INT || b.type != P_INT) break;
				if (a.num != num || (i != x->idx && x->idx != 0xffff)) continue;
				if (b.num >= 0 && (size_t)b.num < os->n - os->first)
					ok = pdf_token(os->buf + os->first + b.num, os->buf + os->n, o) != NULL;
				break;
			}
		}
	}
	pdf->depth--;
	if (!ok) memset(o, 0, sizeof *o);
	return ok;
}

void pdf_resolve(Pdf *pdf, PdfObj *o)
{
	for (int i = 0; i < 8 && o->type == P_REF; i++) {
		int num = o->num;
		load(pdf, num, o);
	}
	if (o->type == P_REF) o->type = P_NULL;
}

/* -------------------------------------------------------------- filters */

static uint8_t *read_all(PdfStream *s, size_t *n, size_t max)
{
	size_t cap = 8192, got = 0;
	uint8_t *buf = malloc(cap);
	while (buf) {
		long r = pdf_stream_read(s, buf + got, cap - got < max - got ? cap - got : max - got);
		if (r <= 0) break;
		got += r;
		if (got >= max) break;
		if (got == cap) {
			/* No further than max: twice a large size wraps to nothing. */
			cap = cap > max / 2 ? max : cap * 2;
			uint8_t *more = realloc(buf, cap);
			if (!more) break;
			buf = more;
		}
	}
	*n = got;
	return buf;
}

/* The filters that are small enough to undo in one go. */
static uint8_t *unwrap(int id, const uint8_t *in, size_t n, size_t *outn, size_t max)
{
	/* max is at most MAX_WORK, so nothing here can wrap. */
	size_t lim = max + 256, cap = id == 3 ? n / 5 * 4 + 8 : id == 4 ? n / 2 + 2 : n < lim ? n * 2 + 256 : lim, got = 0;
	if (cap > lim) cap = lim;
	uint8_t *out = malloc(cap);
	if (!out) return NULL;
	if (id == 3) {		/* ASCII85 */
		uint32_t v = 0;
		int k = 0;
		for (size_t i = 0; i < n && got + 4 <= cap; i++) {
			int c = in[i];
			if (c == '~') break;
			if (c == 'z' && !k) {
				memset(out + got, 0, 4);
				got += 4;
				continue;
			}
			if (c < '!' || c > 'u') continue;
			v = v * 85 + (c - '!');
			if (++k == 5) {
				out[got++] = v >> 24;
				out[got++] = v >> 16;
				out[got++] = v >> 8;
				out[got++] = v;
				v = 0;
				k = 0;
			}
		}
		if (k > 1 && got + 4 <= cap) {
			for (int j = k; j < 5; j++) v = v * 85 + 84;
			for (int j = 0; j < k - 1; j++) out[got++] = v >> (24 - 8 * j);
		}
	} else if (id == 4) {	/* ASCIIHex */
		int half = -1;
		for (size_t i = 0; i < n && in[i] != '>' && got < cap; i++) {
			int v = hex(in[i]);
			if (v < 0) continue;
			if (half < 0) half = v;
			else {
				out[got++] = half << 4 | v;
				half = -1;
			}
		}
		if (half >= 0 && got < cap) out[got++] = half << 4;
	} else {		/* RunLength */
		for (size_t i = 0; i < n && in[i] != 128;) {
			int c = in[i++], run = c < 128 ? c + 1 : 257 - c;
			if (got + run > max) break;
			if (got + run > cap) {
				cap = cap * 2 < lim ? cap * 2 : lim;
				uint8_t *more = realloc(out, cap);
				if (!more) break;
				out = more;
			}
			if (c < 128) {
				if (run > (long)(n - i)) run = n - i;
				memcpy(out + got, in + i, run);
				i += run;
			} else if (i < n)
				memset(out + got, in[i++], run);
			got += run;
		}
	}
	*outn = got;
	return out;
}

static int filter_id(const PdfObj *o)
{
	static const struct {
		const char *name, *abbr;
		int id;
	} list[] = { { "FlateDecode", "Fl", 1 }, { "LZWDecode", "LZW", 2 }, { "ASCII85Decode", "A85", 3 }, { "ASCIIHexDecode", "AHx", 4 },
		     { "RunLengthDecode", "RL", 5 }, { "DCTDecode", "DCT", 'D' }, { "JPXDecode", "JPX", 'J' }, { "CCITTFaxDecode", "CCF", 'C' },
		     { "JBIG2Decode", "JBIG2", 'B' }, { "Crypt", "Crypt", 0 } };
	for (unsigned i = 0; i < sizeof list / sizeof list[0]; i++)
		if (pdf_is(o, list[i].name) || pdf_is(o, list[i].abbr)) return list[i].id;
	return -1;
}

static long raw_read(PdfStream *s, uint8_t *out, long n)
{
	if (s->kind == 1) return inflate_read(s->z, out, n);
	if (s->kind == 2) return lzw_read(s->lzw, out, n);
	if (n > s->end - s->in) n = s->end - s->in;
	memcpy(out, s->in, n);
	s->in += n;
	return n;
}

static long raw_fill(PdfStream *s, uint8_t *out, long n)
{
	long got = 0;
	while (got < n) {
		long r = raw_read(s, out + got, n - got);
		if (r <= 0) break;
		got += r;
	}
	return got;
}

/* The next row of a stream with a predictor, as it is stored: up to
 * rowbytes bytes into s->row. Returns how many there were.
 *
 * The two rows are as long as the file says, up to a quarter of the
 * reader's allowance each, but a stream may hold far less than one row
 * and a page may name thousands of such streams. So the rows are given
 * room as bytes really arrive, twice as much each time, and nothing is
 * cleared or gone over beyond what was read. The row before the first
 * reads as zeros. */
static long row_fill(PdfStream *s)
{
	long got = 0;
	while (got < s->rowbytes) {
		if (got == s->room) {
			/* A row is a quarter of a gigabyte at most (see
			 * pdf_stream_open), so twice the room fits a long. */
			long room = s->room ? s->room * 2 : 4096;
			if (room > s->rowbytes) room = s->rowbytes;
			uint8_t *row = realloc(s->row, room), *prev = row ? realloc(s->prev, room) : NULL;
			if (row) s->row = row;
			if (prev) s->prev = prev;
			if (!row || !prev) {
				s->err = 1;
				return 0;
			}
			memset(prev + s->room, 0, room - s->room);
			s->room = room;
		}
		long r = raw_fill(s, s->row + got, s->room - got);
		got += r;
		if (got < s->room) break;
	}
	return got;
}

long pdf_stream_read(PdfStream *s, uint8_t *out, long n)
{
	if (n <= 0 || s->err) return 0;
	if (s->predictor <= 1) return raw_read(s, out, n);
	long done = 0;
	while (done < n) {
		if (s->pos == s->have) {
			int tag = 0, bpp = s->bpp;
			uint8_t t;
			if (s->ended) break;
			if (s->predictor >= 10) {
				if (raw_fill(s, &t, 1) != 1) break;
				tag = t;
			}
			long got = row_fill(s);
			if (got <= 0) break;
			/* A short row is the stream's last: the row kept for the
			 * next one holds only what was read. */
			if (got < s->rowbytes) s->ended = 1;
			uint8_t *row = s->row, *prev = s->prev;
			if (s->predictor == 2) tag = 1;
			for (long i = 0; i < got; i++) {
				int a = i >= bpp ? row[i - bpp] : 0, b = prev[i], c = i >= bpp ? prev[i - bpp] : 0, add = 0;
				if (tag == 1) add = a;
				else if (tag == 2) add = b;
				else if (tag == 3) add = (a + b) / 2;
				else if (tag == 4) {
					int pa = abs(b - c), pb = abs(a - c), pc = abs(a + b - 2 * c);
					add = pa <= pb && pa <= pc ? a : pb <= pc ? b : c;
				}
				row[i] += add;
			}
			memcpy(prev, row, got);
			s->have = got;
			s->pos = 0;
		}
		long take = s->have - s->pos < n - done ? s->have - s->pos : n - done;
		memcpy(out + done, s->row + s->pos, take);
		s->pos += take;
		done += take;
	}
	return done;
}

void pdf_stream_close(PdfStream *s)
{
	free(s->z);
	free(s->lzw);
	free(s->own);
	free(s->row);
	free(s->prev);
	memset(s, 0, sizeof *s);
}

int pdf_stream_open(Pdf *pdf, const PdfObj *o, PdfStream *s)
{
	PdfObj filters[8], parms[8], f, dp, t;
	int n = 0;
	memset(s, 0, sizeof *s);
	memset(parms, 0, sizeof parms);
	if (!o->data || o->data_end < o->data) return -1;
	s->in = o->data;
	s->end = o->data_end;
	if (pdf_get(pdf, o, "Filter", &f) || (o->type == P_DICT && pdf_get(pdf, o, "F", &f))) {
		if (f.type == P_NAME) filters[n++] = f;
		else if (f.type == P_ARRAY)
			for (const uint8_t *at = f.p; n < 8 && pdf_next(pdf, &f, &at, &t);) filters[n++] = t;
		if (pdf_get(pdf, o, "DecodeParms", &dp) || (o->type == P_DICT && pdf_get(pdf, o, "DP", &dp))) {
			if (dp.type == P_DICT) parms[0] = dp;
			else if (dp.type == P_ARRAY) {
				int k = 0;
				for (const uint8_t *at = dp.p; k < n && pdf_next(pdf, &dp, &at, &t); k++) parms[k] = t;
			}
		}
	}
	for (int i = 0; i < n; i++) {
		int id = filter_id(&filters[i]), last = i == n - 1;
		if (id == 0) continue;
		if (id < 0) goto fail;
		if (id >= 'A') {
			if (!last) goto fail;
			s->image = id;
			break;
		}
		if (id == 1) {
			if (!(s->z = malloc(sizeof *s->z))) goto fail;
			inflate_init(s->z, s->in, s->end - s->in, 1);
			s->kind = 1;
		} else if (id == 2) {
			int early = 1;
			if (!(s->lzw = malloc(sizeof(Lzw)))) goto fail;
			if (pdf_get(pdf, &parms[i], "EarlyChange", &t)) early = pdf_int(&t) != 0;
			lzw_init(s->lzw, s->in, s->end - s->in, early);
			s->kind = 2;
		}
		if (id <= 2 && pdf_get(pdf, &parms[i], "Predictor", &t) && pdf_int(&t) > 1) {
			int colors = 1, bpc = 8, columns = 1;
			if (pdf_get(pdf, &parms[i], "Colors", &f)) colors = pdf_int(&f);
			if (pdf_get(pdf, &parms[i], "BitsPerComponent", &f)) bpc = pdf_int(&f);
			if (pdf_get(pdf, &parms[i], "Columns", &f)) columns = pdf_int(&f);
			if (colors < 1 || colors > 32 || bpc < 1 || bpc > 16 || columns < 1 || columns > 1000000) goto fail;
			s->predictor = pdf_int(&t);
			if (s->predictor == 2 && bpc != 8) s->predictor = 1;
			s->rowbytes = (colors * bpc * columns + 7) / 8;
			s->bpp = (colors * bpc + 7) / 8;
			/* Two rows are kept: they come out of the reader's
			 * allowance, a quarter each at most, not out of whatever
			 * the file asks (64 MB). pdf_stream_read gives them room
			 * as the stream's bytes arrive. */
			if (s->predictor > 1 && s->rowbytes > pdf->max_work / 4) goto fail;
		}
		if (last) break;
		/* More filters follow: undo this one whole. What is left is
		 * still packed by the next, so it is not large. */
		size_t got = 0;
		uint8_t *buf = id <= 2 ? read_all(s, &got, pdf->max_work) : unwrap(id, s->in, s->end - s->in, &got, pdf->max_work);
		if (!buf) goto fail;
		pdf_stream_close(s);
		s->own = buf;
		s->in = buf;
		s->end = buf + got;
	}
	/* The last filter of these is undone whole too: nothing large is
	 * stored this way. */
	if (n && !s->image && !s->kind) {
		int id = filter_id(&filters[n - 1]);
		if (id >= 3 && id <= 5) {
			size_t got = 0;
			uint8_t *buf = unwrap(id, s->in, s->end - s->in, &got, pdf->max_work);
			if (!buf) goto fail;
			free(s->own);
			s->own = buf;
			s->in = buf;
			s->end = buf + got;
		}
	}
	return 0;
fail:
	pdf_stream_close(s);
	return -1;
}

uint8_t *pdf_stream_all(Pdf *pdf, const PdfObj *o, size_t *n, size_t max)
{
	PdfStream s;
	*n = 0;
	if (pdf_stream_open(pdf, o, &s)) return NULL;
	uint8_t *buf = s.image ? NULL : read_all(&s, n, max);
	pdf_stream_close(&s);
	return buf;
}

long pdf_max_work(const Pdf *pdf)
{
	return pdf->max_work;
}

/* ------------------------------------------------- the table of objects */

static void trailer(Pdf *pdf, const PdfObj *dict)
{
	PdfObj v;
	if (!pdf->have_root && pdf_get_raw(dict, "Root", &v) && v.type == P_REF) {
		pdf->root = v;
		pdf->have_root = 1;
	}
	if (pdf_get_raw(dict, "Encrypt", &v) && v.type != P_NULL) pdf->encrypted = 1;
}

static uint32_t be(const uint8_t *p, int n)
{
	uint32_t v = 0;
	while (n-- > 0) v = v << 8 | *p++;
	return v;
}

/* One section of the table at off. Returns where the one before it is,
 * or -1. stream_only: the section is the one a table's /XRefStm names,
 * which can only be a stream. A stream names no further one, so this
 * goes one level deep and no deeper; a table whose /XRefStm led to a
 * table again (itself, say) went on until the stack ran out. */
static long read_xref(Pdf *pdf, size_t off, int stream_only)
{
	const uint8_t *end = pdf->d + pdf->n, *p;
	PdfObj a, b, c, o, v;
	long prev = -1;
	if (off >= pdf->n) return -1;
	p = skip_ws(pdf->d + off, end);
	if (end - p > 4 && !memcmp(p, "xref", 4)) {
		if (stream_only) return -1;
		p += 4;
		for (;;) {
			if (!(p = pdf_token(p, end, &a))) return -1;
			if (pdf_is(&a, "trailer")) break;
			if (a.type != P_INT || !(p = pdf_token(p, end, &b)) || b.type != P_INT) return -1;
			if (b.num < 0 || (size_t)b.num > (size_t)(end - p) / 16) return -1;
			for (int i = 0; i < b.num; i++) {
				if (!(p = pdf_token(p, end, &o)) || !(p = pdf_token(p, end, &v)) || !(p = pdf_token(p, end, &c))) return -1;
				if (o.type != P_INT || c.type != P_OP) return -1;
				set(pdf, (int64_t)a.num + i, *c.p == 'n' ? 1 : 3, o.num, 0, 0);
			}
		}
		if (!pdf_token(p, end, &o) || o.type != P_DICT) return -1;
		trailer(pdf, &o);
		/* A file for old and new readers keeps more in a stream. */
		if (pdf_get_raw(&o, "XRefStm", &v) && v.type == P_INT && v.num > 0) read_xref(pdf, v.num, 1);
		if (pdf_get_raw(&o, "Prev", &v) && v.type == P_INT) prev = v.num;
		return prev;
	}
	if (!parse_at(pdf, off, -1, &o) || o.type != P_STREAM) return -1;
	int w[3] = { 0, 0, 0 }, k = 0, size = 0;
	if (!pdf_get(pdf, &o, "W", &a) || a.type != P_ARRAY) return -1;
	for (const uint8_t *at = a.p; k < 3 && pdf_next(pdf, &a, &at, &v); k++) w[k] = pdf_int(&v);
	if (k < 3 || w[0] < 0 || w[0] > 4 || w[1] < 0 || w[1] > 8 || w[2] < 0 || w[2] > 4 || w[0] + w[1] + w[2] == 0) return -1;
	if (pdf_get(pdf, &o, "Size", &v)) size = pdf_int(&v);
	size_t n = 0;
	uint8_t *buf = pdf_stream_all(pdf, &o, &n, pdf->max_work), *q = buf;
	if (!buf) return -1;
	int step = w[0] + w[1] + w[2], have_index = pdf_get(pdf, &o, "Index", &b) && b.type == P_ARRAY;
	const uint8_t *at = have_index ? b.p : NULL;
	for (int section = 0;; section++) {
		int first = 0, count = size;
		if (have_index) {
			if (!pdf_next(pdf, &b, &at, &v)) break;
			first = pdf_int(&v);
			if (!pdf_next(pdf, &b, &at, &v)) break;
			count = pdf_int(&v);
		} else if (section)
			break;
		for (int i = 0; i < count && span_ok(q - buf, step, n); i++, q += step) {
			int type = w[0] ? be(q, w[0]) : 1;
			uint32_t f2 = be(q + w[0] + (w[1] > 4 ? w[1] - 4 : 0), w[1] > 4 ? 4 : w[1]), f3 = be(q + w[0] + w[1], w[2]);
			set(pdf, (int64_t)first + i, type == 1 ? 1 : type == 2 ? 2 : 3, f2, type == 2 && f3 < 0xffff ? f3 : 0xffff, 0);
		}
	}
	free(buf);
	trailer(pdf, &o);
	if (pdf_get_raw(&o, "Prev", &v) && v.type == P_INT) prev = v.num;
	return prev;
}

/* No usable table: find every "n g obj" in the file. */
static void rebuild(Pdf *pdf)
{
	const uint8_t *d = pdf->d;
	size_t n = pdf->n;
	PdfObj o, v;
	memset(pdf->x, 0, pdf->cap * sizeof *pdf->x);
	pdf->have_root = 0;
	for (size_t i = 4; i + 3 <= n; i++) {
		if (d[i] != 'o' || d[i + 1] != 'b' || d[i + 2] != 'j' || !ws(d[i - 1]) || (i + 3 < n && !ws(d[i + 3]) && !delim(d[i + 3]))) continue;
		size_t k = i - 1, e;
		while (k > 0 && ws(d[k])) k--;
		for (e = k; k > 0 && d[k] >= '0' && d[k] <= '9'; k--) ;
		if (k == e || !ws(d[k])) continue;
		while (k > 0 && ws(d[k])) k--;
		for (e = k; k > 0 && d[k] >= '0' && d[k] <= '9'; k--) ;
		if (d[k] < '0' || d[k] > '9') k++;
		if (k > e || (k > 0 && !ws(d[k - 1]))) continue;
		if (e - k > 8) continue;
		set(pdf, atoi((const char *)d + k), 1, k, 0, 1);
	}
	int count = pdf->nx, catalog = -1;
	for (int num = 0; num < count; num++) {
		if (pdf->x[num].type != 1 || !parse_at(pdf, pdf->x[num].off, num, &o)) continue;
		if (!pdf_get(pdf, &o, "Type", &v)) continue;
		if (pdf_is(&v, "Catalog")) catalog = num;
		else if (pdf_is(&v, "XRef")) trailer(pdf, &o);
		else if (pdf_is(&v, "ObjStm")) {
			ObjStm *os = objstm(pdf, num);
			if (!os) continue;
			const uint8_t *p = os->buf, *end = os->buf + os->first;
			PdfObj a, b;
			/* The numbers are the file's: one below zero is no place in
			 * the table to look at. */
			while ((p = pdf_token(p, end, &a)) && (p = pdf_token(p, end, &b)) && a.type == P_INT && b.type == P_INT)
				if (a.num >= 0 && (a.num >= count || !pdf->x[a.num].type)) set(pdf, a.num, 2, num, 0xffff, 0);
		}
	}
	for (const uint8_t *t = d; (t = memmem(t, d + n - t, "trailer", 7)); t += 7)
		if (pdf_token(t + 7, d + n, &o) && o.type == P_DICT) {
			pdf->have_root = 0;
			trailer(pdf, &o);
		}
	if (!pdf->have_root && catalog >= 0) {
		memset(&pdf->root, 0, sizeof pdf->root);
		pdf->root.type = P_REF;
		pdf->root.num = catalog;
		pdf->have_root = 1;
	}
}

/* ---------------------------------------------------------------- pages */

typedef struct {
	PdfObj resources, media, crop, rotate;
} Inherit;

static void inherit(Pdf *pdf, const PdfObj *node, Inherit *in)
{
	PdfObj v;
	if (pdf_get(pdf, node, "Resources", &v)) in->resources = v;
	if (pdf_get(pdf, node, "MediaBox", &v)) in->media = v;
	if (pdf_get(pdf, node, "CropBox", &v)) in->crop = v;
	if (pdf_get(pdf, node, "Rotate", &v)) in->rotate = v;
}

/* Find page *left (counted down) under node. count: only count pages. */
static int walk(Pdf *pdf, const PdfObj *node, int *left, int depth, PdfObj *out, Inherit *in, int count)
{
	PdfObj kids, kid, v;
	if (depth > 40 || ++pdf->walked > 400000) return 0;
	if (in) inherit(pdf, node, in);
	if (!pdf_get(pdf, node, "Kids", &kids) || kids.type != P_ARRAY) {
		/* A page. */
		if (count) {
			(*left)++;
			return 0;
		}
		if (*left) {
			(*left)--;
			return 0;
		}
		*out = *node;
		return 1;
	}
	for (const uint8_t *at = kids.p; pdf_next(pdf, &kids, &at, &kid);) {
		if (kid.type != P_DICT) continue;
		if (!count && pdf_get_raw(&kid, "Kids", &v) && pdf_get(pdf, &kid, "Count", &v) && v.type == P_INT && v.num > 0 && *left >= v.num) {
			*left -= v.num;
			continue;
		}
		Inherit below;
		if (in) below = *in;
		if (walk(pdf, &kid, left, depth + 1, out, in ? &below : NULL, count)) {
			if (in) *in = below;
			return 1;
		}
	}
	return 0;
}

static int box_of(Pdf *pdf, const PdfObj *a, int32_t box[4])
{
	PdfObj v;
	int k = 0;
	if (a->type != P_ARRAY) return 0;
	for (const uint8_t *at = a->p; k < 4 && pdf_next(pdf, a, &at, &v); k++) box[k] = pdf_fix(&v);
	if (k < 4) return 0;
	if (box[0] > box[2]) { int32_t t = box[0]; box[0] = box[2]; box[2] = t; }
	if (box[1] > box[3]) { int32_t t = box[1]; box[1] = box[3]; box[3] = t; }
	return box[2] - box[0] >= 65536 && box[3] - box[1] >= 65536;
}

int pdf_page(Pdf *pdf, int page, PdfObj *dict, PdfObj *resources, int32_t box[4], int *rotate)
{
	PdfObj pages;
	Inherit in;
	int left = page;
	memset(&in, 0, sizeof in);
	pdf->walked = 0;
	if (page < 0 || page >= pdf->pages || !pdf_get(pdf, &pdf->root, "Pages", &pages) || !walk(pdf, &pages, &left, 0, dict, &in, 0)) return -1;
	*resources = in.resources;
	int32_t media[4] = { 0, 0, 612 << 16, 792 << 16 }, crop[4];
	box_of(pdf, &in.media, media) || (media[0] = media[1] = 0, media[2] = 612 << 16, media[3] = 792 << 16);
	memcpy(box, media, sizeof media);
	if (box_of(pdf, &in.crop, crop)) {
		/* The part of the page that is shown, within the sheet. */
		for (int i = 0; i < 2; i++) {
			if (crop[i] < media[i]) crop[i] = media[i];
			if (crop[i + 2] > media[i + 2]) crop[i + 2] = media[i + 2];
		}
		if (crop[2] - crop[0] >= 65536 && crop[3] - crop[1] >= 65536) memcpy(box, crop, sizeof crop);
	}
	int r = pdf_int(&in.rotate) % 360;
	*rotate = (r < 0 ? r + 360 : r) / 90 * 90;
	return 0;
}

int pdf_page_size(Pdf *pdf, int page, int *w, int *h)
{
	PdfObj dict, res;
	int32_t box[4];
	int rotate;
	if (pdf_page(pdf, page, &dict, &res, box, &rotate)) return -1;
	int bw = (box[2] - box[0] + 65535) >> 16, bh = (box[3] - box[1] + 65535) >> 16;
	*w = rotate % 180 ? bh : bw;
	*h = rotate % 180 ? bw : bh;
	return 0;
}

int pdf_pages(const Pdf *pdf)
{
	return pdf->pages;
}

void pdf_close(Pdf *pdf)
{
	if (!pdf) return;
	for (int i = 0; i < pdf->nos; i++) free(pdf->os[i].buf);
	free(pdf->os);
	free(pdf->x);
	free(pdf);
}

static int usable(Pdf *pdf)
{
	PdfObj pages, v;
	if (!pdf->have_root) return 0;
	if (pdf->root.type == P_REF) pdf_resolve(pdf, &pdf->root);
	if (pdf->root.type != P_DICT || !pdf_get(pdf, &pdf->root, "Pages", &pages) || pages.type != P_DICT) return 0;
	pdf->pages = pdf_get(pdf, &pages, "Count", &v) && v.type == P_INT ? v.num : 0;
	if (pdf->pages <= 0 || pdf->pages > 100000) {
		/* No count to trust: count the pages there are. */
		int count = 0;
		pdf->walked = 0;
		walk(pdf, &pages, &count, 0, &v, NULL, 1);
		pdf->pages = count;
	}
	return pdf->pages > 0;
}

Pdf *pdf_open(const uint8_t *d, size_t n, long max_work, const char **err)
{
	const uint8_t *head = n > 8 ? memmem(d, n < 1024 ? n : 1024, "%PDF-", 5) : NULL;
	*err = "This is not a PDF document.";
	if (!head) return NULL;
	Pdf *pdf = calloc(1, sizeof *pdf);
	*err = "There is not enough memory to open the document.";
	if (!pdf) return NULL;
	pdf->d = d;
	pdf->n = n;
	/* At most a gigabyte, so that sizes worked out from it fit 32 bits. */
	pdf->max_work = max_work < (256L << 10) ? 256L << 10 : max_work > MAX_WORK ? MAX_WORK : max_work;
	if (grow(pdf, 1)) goto fail;
	pdf->nx = 0;
	/* The table is found from the end of the file. */
	size_t tail = n > 2048 ? n - 2048 : 0;
	const uint8_t *sx = NULL, *t = d + tail;
	while ((t = memmem(t, d + n - t, "startxref", 9))) sx = t, t += 9;
	PdfObj v;
	if (sx && pdf_token(sx + 9, d + n, &v) && v.type == P_INT) {
		long off = v.num;
		for (int i = 0; i < 64 && off >= 0; i++) off = read_xref(pdf, off, 0);
	}
	if (!usable(pdf)) {
		rebuild(pdf);
		*err = "The PDF document is damaged.";
		if (!usable(pdf) && !pdf->encrypted) goto fail;
	}
	if (pdf->encrypted) {
		*err = "The PDF document is encrypted, which Preview cannot read.";
		goto fail;
	}
	*err = NULL;
	return pdf;
fail:
	pdf_close(pdf);
	return NULL;
}
