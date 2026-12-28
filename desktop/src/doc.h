/*
 * doc.h - the text of word processor documents for Preview (preview.h):
 * RTF, Word (.doc), Word 2007 (.docx) and OpenDocument (.odt).
 *
 * Only the running text is read: paragraphs, tabs and bold. Fonts, sizes,
 * pictures, page layout, headers, footers and notes are left out.
 *
 * The input is untrusted.
 */
#ifndef DESK_DOC_H
#define DESK_DOC_H

#include <stddef.h>
#include <stdint.h>

enum { DOC_RTF = 1, DOC_WORD, DOC_DOCX, DOC_ODT };

/* Bytes in Doc.text that are not characters. */
enum { DOC_BOLD_ON = 1, DOC_BOLD_OFF = 2 };

typedef struct {
	/* MacRoman, as the desktop's fonts are. '\n' ends a paragraph or a
	 * line, '\t' is a tab, DOC_BOLD_* switch bold. No other byte is below
	 * 32, and the text ends with a 0 that n does not count. */
	char *text;
	size_t n;
	int partial;		/* cut short: damaged, or longer than allowed */
	const char *err;	/* why there is no text */
	/* private */
	size_t cap, max;
	int bold, blank;
} Doc;

/* 0 or DOC_*, from the first bytes, the name and the Mac type (or NULL). */
int doc_sniff(const uint8_t *d, size_t n, const char *name, const char *mactype);
const char *doc_kind_name(int kind);
/* Reads at most max_text bytes of text, using at most about max_work
 * bytes besides for unpacking. 0, or -1 with out->err set. */
int doc_load(int kind, const uint8_t *d, size_t n, long max_text, long max_work, Doc *out);
void doc_free(Doc *doc);

/* A Unicode character as the nearest thing MacRoman has: its byte, '\n',
 * '\t', or 0 for a character that leaves no mark. */
int doc_macroman(uint32_t c);
/* A MacRoman byte as Unicode. */
unsigned doc_unicode(int ch);
/* A Windows-1252 byte as Unicode. */
unsigned doc_cp1252(int b);
/* A MacRoman byte as plain ASCII, for the font without the Mac's letters. */
int doc_ascii(int ch);

#endif
