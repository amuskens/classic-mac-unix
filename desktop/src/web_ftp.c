/*
 * web_ftp.c - an FTP server's folder as a page (web.h, docs/expedition.md).
 *
 * The helper (tools/expedition/fetch.c) answers an ftp:// address that
 * ends in '/' with what the server's LIST command sent, as the type
 * WEB_FTP_LISTING. That is text meant for people, in no standard form;
 * most servers write it as Unix's ls -l does, and Microsoft's as DOS did.
 * Both are read here. A line in neither form is shown as it is, without a
 * link. The page is made of the server's words: each is escaped, so a name
 * can make neither markup nor an address other than its own.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "web.h"

typedef struct {
	char *p;
	size_t n, cap;
	int over;
} Buf;

static void add_n(Buf *b, const char *s, size_t n)
{
	if (b->over) return;
	if (b->n + n + 1 > b->cap) {
		size_t cap = b->cap ? b->cap : 4096;
		while (b->n + n + 1 > cap) cap *= 2;
		char *p = cap <= WEB_FTP_PAGE_MAX ? realloc(b->p, cap) : NULL;
		if (!p) {
			b->over = 1;
			return;
		}
		b->p = p;
		b->cap = cap;
	}
	memcpy(b->p + b->n, s, n);
	b->n += n;
	b->p[b->n] = 0;
}

static void add(Buf *b, const char *s) { add_n(b, s, strlen(s)); }

/* As text of the page: <, & and " can begin nothing. */
static void add_text(Buf *b, const char *s, size_t n)
{
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)s[i];
		if (c == '<') add(b, "&lt;");
		else if (c == '&') add(b, "&amp;");
		else if (c == '"') add(b, "&quot;");
		else if (c < 32 || c == 127) add(b, "?");
		else add_n(b, (const char *)&c, 1);
	}
}

/* As one part of a path: every byte but letters, digits and -._~ escaped,
 * so that a name with '/', '?', '#' or ':' in it is that name. */
static void add_part(Buf *b, const char *s, size_t n)
{
	static const char hex[] = "0123456789ABCDEF";
	for (size_t i = 0; i < n; i++) {
		unsigned char c = (unsigned char)s[i];
		if (isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~') add_n(b, (const char *)&c, 1);
		else {
			char e[3] = { '%', hex[c >> 4], hex[c & 15] };
			add_n(b, e, 3);
		}
	}
}

/* ------------------------------------------------------ reading a line */

typedef struct {
	const char *name;
	size_t name_n;
	int folder, link;
	long long size;		/* -1 if not known */
	char date[24];		/* as the server wrote it */
} Entry;

static const char *const months[] = { "jan", "feb", "mar", "apr", "may", "jun", "jul", "aug", "sep", "oct", "nov", "dec" };

static int is_month(const char *s, size_t n)
{
	if (n != 3) return 0;
	for (int i = 0; i < 12; i++)
		if (!strncasecmp(s, months[i], 3)) return 1;
	return 0;
}

static int all_digits(const char *s, size_t n)
{
	if (!n) return 0;
	for (size_t i = 0; i < n; i++)
		if (!isdigit((unsigned char)s[i])) return 0;
	return 1;
}

/* Up to 16 words of a line, by where each starts and how long it is. */
enum { WORDS = 16 };
static int words(const char *s, size_t n, const char *w[WORDS], size_t wn[WORDS])
{
	int k = 0;
	size_t i = 0;
	while (k < WORDS) {
		while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
		if (i >= n) break;
		w[k] = s + i;
		while (i < n && s[i] != ' ' && s[i] != '\t') i++;
		wn[k] = (size_t)(s + i - w[k]);
		k++;
	}
	return k;
}

/* What follows word k and the blanks after it: the rest of the line, a
 * name that may have blanks of its own. */
static const char *after_word(const char *w, size_t wn, const char *end)
{
	const char *p = w + wn;
	while (p < end && (*p == ' ' || *p == '\t')) p++;
	return p;
}

static long long number(const char *s, size_t n)
{
	long long v = 0;
	for (size_t i = 0; i < n && v < (1LL << 50); i++) v = v * 10 + (s[i] - '0');
	return v;
}

/* drwxr-xr-x  2 owner group  4096 Jan  1  2020 name
 * -rw-r--r--  1 owner  1234 Mar 14 09:26 name   (no group)
 * lrwxrwxrwx  1 owner group    11 Jan  1  2020 name -> target */
static int unix_line(const char *s, size_t n, Entry *e)
{
	const char *w[WORDS], *end = s + n;
	size_t wn[WORDS];
	int k = words(s, n, w, wn);
	if (k < 6 || wn[0] < 10 || !strchr("-dlbcps", w[0][0])) return 0;
	for (int m = 2; m + 2 < k; m++) {
		/* the month, the day, the time or the year, and a size before them */
		if (!is_month(w[m], wn[m]) || !all_digits(w[m + 1], wn[m + 1]) || wn[m + 1] > 2) continue;
		if (!all_digits(w[m - 1], wn[m - 1])) continue;
		if (m + 3 > k) return 0;
		const char *name = after_word(w[m + 2], wn[m + 2], end);
		if (name >= end) return 0;
		e->name = name;
		e->name_n = (size_t)(end - name);
		e->folder = w[0][0] == 'd';
		e->link = w[0][0] == 'l';
		e->size = e->folder ? -1 : number(w[m - 1], wn[m - 1]);
		snprintf(e->date, sizeof e->date, "%.*s %.*s %.*s", (int)wn[m], w[m], (int)wn[m + 1], w[m + 1],
			 (int)(wn[m + 2] > 8 ? 8 : wn[m + 2]), w[m + 2]);
		if (e->link) {
			/* the name before " -> ", where the link leads */
			for (size_t i = 0; i + 4 <= e->name_n; i++)
				if (!memcmp(e->name + i, " -> ", 4)) {
					e->name_n = i;
					break;
				}
		}
		return 1;
	}
	return 0;
}

/* 01-31-20  09:26AM       <DIR>          name
 * 01-31-2020  09:26PM            1234 name */
static int dos_line(const char *s, size_t n, Entry *e)
{
	const char *w[WORDS], *end = s + n;
	size_t wn[WORDS];
	int k = words(s, n, w, wn);
	if (k < 4 || (wn[0] != 8 && wn[0] != 10) || w[0][2] != '-' || w[0][5] != '-' || !isdigit((unsigned char)w[0][0]))
		return 0;
	if (wn[1] < 4 || !isdigit((unsigned char)w[1][0]) || !memchr(w[1], ':', wn[1])) return 0;
	int folder = wn[2] == 5 && !strncasecmp(w[2], "<DIR>", 5);
	if (!folder && !all_digits(w[2], wn[2])) return 0;
	const char *name = after_word(w[2], wn[2], end);
	if (name >= end) return 0;
	e->name = name;
	e->name_n = (size_t)(end - name);
	e->folder = folder;
	e->link = 0;
	e->size = folder ? -1 : number(w[2], wn[2]);
	snprintf(e->date, sizeof e->date, "%.*s %.*s", (int)wn[0], w[0], (int)(wn[1] > 8 ? 8 : wn[1]), w[1]);
	return 1;
}

static void add_size(Buf *b, long long size)
{
	char t[32];
	if (size < 0) return;
	if (size < 1024) snprintf(t, sizeof t, "%lld bytes", size);
	else if (size < (10LL << 20)) snprintf(t, sizeof t, "%lld K", (size + 512) >> 10);
	else snprintf(t, sizeof t, "%lld MB", (size + (1 << 19)) >> 20);
	add(b, t);
}

/* Is the listing UTF-8 throughout? Then the page says so; else the
 * reader takes it for Latin-1, as old servers wrote. */
static int utf8(const unsigned char *s, size_t n)
{
	for (size_t i = 0; i < n;) {
		unsigned char c = s[i];
		if (c < 0x80) {
			i++;
			continue;
		}
		size_t more = (c & 0xe0) == 0xc0 ? 1 : (c & 0xf0) == 0xe0 ? 2 : (c & 0xf8) == 0xf0 ? 3 : 0;
		if (!more || i + more >= n) return 0;
		for (size_t j = 1; j <= more; j++)
			if ((s[i + j] & 0xc0) != 0x80) return 0;
		i += more + 1;
	}
	return 1;
}

char *web_ftp_page(const char *url, const char *list, size_t n, size_t *out_n)
{
	Buf b = { 0 };
	/* the folder's path, as it stands in the address */
	const char *path = strstr(url, "://");
	path = path ? path + 3 : url;
	path += strcspn(path, "/");
	size_t pn = strcspn(path, "?#");
	add(&b, utf8((const unsigned char *)list, n) ? "<meta charset=\"utf-8\">" : "<meta charset=\"iso-8859-1\">");
	add(&b, "<title>Index of ");
	add_text(&b, pn ? path : "/", pn ? pn : 1);
	add(&b, "</title><h2>");
	add_text(&b, url, strcspn(url, "?#"));
	add(&b, "</h2>");
	if (pn > 1) add(&b, "<p><a href=\"../\">Up to the folder above</a></p>");
	add(&b, "<table cellpadding=2><tr><th align=left>Name</th><th align=right>Size</th><th align=left>Date</th></tr>");
	int rows = 0;
	for (size_t i = 0; i < n;) {
		size_t len = 0;
		while (i + len < n && list[i + len] != '\n') len++;
		const char *line = list + i;
		i += len + 1;
		if (len && line[len - 1] == '\r') len--;
		if (!len || (len > 6 && !strncasecmp(line, "total ", 6) && all_digits(line + 6, len - 6))) continue;
		Entry e;
		if (unix_line(line, len, &e) || dos_line(line, len, &e)) {
			if ((e.name_n == 1 && e.name[0] == '.') || (e.name_n == 2 && !memcmp(e.name, "..", 2))) continue;
			add(&b, "<tr><td><a href=\"");
			add_part(&b, e.name, e.name_n);
			if (e.folder) add(&b, "/");
			add(&b, "\">");
			add_text(&b, e.name, e.name_n);
			if (e.folder) add(&b, "/");
			add(&b, "</a></td><td align=right>");
			add_size(&b, e.size);
			add(&b, "</td><td>");
			add_text(&b, e.date, strlen(e.date));
			add(&b, "</td></tr>");
		} else {
			/* a line in neither form, as the server wrote it */
			add(&b, "<tr><td colspan=3>");
			add_text(&b, line, len);
			add(&b, "</td></tr>");
		}
		rows++;
	}
	add(&b, "</table>");
	if (!rows) add(&b, "<p>The folder is empty.</p>");
	if (b.over || !b.p) {
		free(b.p);
		return NULL;
	}
	*out_n = b.n;
	return b.p;
}
