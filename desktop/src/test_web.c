/*
 * test_web.c - host test of Expedition (web.h) without a desktop or a
 * network: test_web PAGES PICS [SHOTS]. Reads the pages in
 * desktop/tests/web, drives the view with events, plays the
 * application's part by handing it replies, and checks what it draws.
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include "finder.h"
#include "web.h"
#include "web_css.h"
#include "web_confine.h"
#include "web_local.h"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

enum { SW = 640, SH = 480, W = 520, H = 360 };
static uint8_t pix[SW * SH];
static const char *shots;
static Web web;
static Surface surf;

static void shot(const char *name)
{
	if (!shots) return;
	char path[1024];
	snprintf(path, sizeof path, "%s/web-%s.ppm", shots, name);
	FILE *f = fopen(path, "wb");
	if (!f) return;
	fprintf(f, "P6\n%d %d\n255\n", web.w, web.h);
	for (int y = 0; y < web.h; y++)
		for (int x = 0; x < web.w; x++) fwrite(desk_palette[pix[y * SW + x]], 1, 3, f);
	fclose(f);
}

static char *slurp(const char *dir, const char *name, size_t *n)
{
	char path[1024];
	snprintf(path, sizeof path, "%s/%s", dir, name);
	FILE *f = fopen(path, "rb");
	if (!f) {
		printf("FAIL: cannot read %s\n", path);
		exit(1);
	}
	fseek(f, 0, SEEK_END);
	long size = ftell(f);
	fseek(f, 0, SEEK_SET);
	char *buf = malloc((size_t)size + 1);
	*n = fread(buf, 1, (size_t)size, f);
	buf[*n] = 0;
	fclose(f);
	return buf;
}

static int send(int kind, int x, int y, int code, int mods, int value, int ch)
{
	struct desk_event e = { .kind = kind, .x = x, .y = y, .code = code, .mods = mods, .value = value, .ch = ch };
	Rect damage;
	return web_event(&web, &surf, &e, &damage);
}

static int click(int x, int y)
{
	int flags = send(DESK_EV_MOUSE_DOWN, x, y, 0, 0, 0, 0);
	flags |= send(DESK_EV_MOUSE_UP, x, y, 0, 0, 0, 0);
	return flags;
}

static int key(int code, int mods) { return send(DESK_EV_KEY, 0, 0, code, mods, 1, 0); }

static int type(const char *text)
{
	int flags = 0;
	for (; *text; text++) flags |= send(DESK_EV_KEY, 0, 0, 0, 0, 1, (unsigned char)*text);
	return flags;
}

/* The middle of the first fragment of a link or a control, in the window. */
static int where(int link, int control, int *x, int *y)
{
	for (int i = 0; i < web.lay.n_frags; i++) {
		const WebFrag *f = &web.lay.frags[i];
		const WebItem *it = &web.doc.items[f->item];
		if ((link >= 0 && it->link == link) || (control >= 0 && it->kind == WI_CONTROL && it->ref == control)) {
			/* bring it into view first, as a reader would */
			int view = web.h - WEB_TOOLBAR_H - WEB_STATUS_H, max = web.lay.height - view;
			if (f->y < web.sy || f->y + f->h > web.sy + view) web.sy = f->y - 40 > max ? max : f->y - 40;
			if (web.sy < 0) web.sy = 0;
			*x = f->x + f->w / 2;
			*y = WEB_TOOLBAR_H + f->y - web.sy + f->h / 2;
			return 1;
		}
	}
	return 0;
}

static int link_named(const char *href)
{
	for (int i = 0; i < web.doc.n_links; i++)
		if (!strcmp(web_str(&web.doc, web.doc.links[i]), href)) return i;
	return -1;
}

/* All of a document's text, items parted by '|'. */
static char *all_text(const WebDoc *d)
{
	static char text[20000];
	size_t n = 0;
	for (int i = 0; i < d->n_items; i++) {
		const WebItem *it = &d->items[i];
		if (it->kind != WI_TEXT && it->kind != WI_MARK) continue;
		if (n + it->len + 2 >= sizeof text) break;
		memcpy(text + n, d->pool + it->text, it->len);
		n += it->len;
		text[n++] = '|';
	}
	text[n] = 0;
	return text;
}

static void test_urls(void)
{
	static const struct { const char *base, *ref, *want; } cases[] = {
		{ "http://a.test/b/c/d?q#f", "g", "http://a.test/b/c/g" },
		{ "http://a.test/b/c/d?q#f", "./g/", "http://a.test/b/c/g/" },
		{ "http://a.test/b/c/d?q#f", "/g", "http://a.test/g" },
		{ "http://a.test/b/c/d?q#f", "//H.test/x", "http://h.test/x" },
		{ "http://a.test/b/c/d?q#f", "?y", "http://a.test/b/c/d?y" },
		{ "http://a.test/b/c/d?q#f", "#s", "http://a.test/b/c/d?q#s" },
		{ "http://a.test/b/c/d?q#f", "", "http://a.test/b/c/d?q" },
		{ "http://a.test/b/c/d?q#f", "../g", "http://a.test/b/g" },
		{ "http://a.test/b/c/d?q#f", "../../../../g", "http://a.test/g" },
		{ "http://a.test/b/c/d?q#f", "g/../h/./i", "http://a.test/b/c/h/i" },
		{ "http://a.test", "x y", "http://a.test/x%20y" },
		{ "http://a.test/", " \n https://B.Test \t", "https://b.test/" },
		{ "http://a.test/", "HTTPS://b.test/A?B=c d", "https://b.test/A?B=c%20d" },
		{ "http://a.test/", "caf\xc3\xa9", "http://a.test/caf%C3%A9" },
		{ "http://a.test/p", "mailto:x@y.test", "mailto:x@y.test" },
		{ "about:home", "#x", "about:home#x" },
		{ "file:///usr/share/doc/a.html", "b.html", "file:///usr/share/doc/b.html" },
		{ NULL, "http://a.test/x/../y", "http://a.test/y" },
	};
	char out[WEB_URL_MAX];
	for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		int r = web_url_resolve(cases[i].base, cases[i].ref, out, sizeof out);
		CHECK(!r && !strcmp(out, cases[i].want), "resolve \"%s\" on %s: %s", cases[i].ref, cases[i].base ? cases[i].base : "-", r ? "(none)" : out);
	}
	CHECK(web_url_resolve("about:home", "page", out, sizeof out), "about: pages have no relative links");
	CHECK(web_url_resolve(NULL, "page", out, sizeof out), "a relative address needs a base");
	CHECK(web_url_resolve("http://a.test/", "http:///nohost", out, sizeof out), "http needs a host");
	CHECK(web_url_resolve("http://a.test/", "http:relative", out, sizeof out), "http: without //");
	char small[12];
	CHECK(web_url_resolve("http://a.test/", "a-long-name", small, sizeof small), "an address that does not fit");

	int guessed;
	web_url_typed("example.org/x", out, sizeof out, &guessed);
	CHECK(!strcmp(out, "https://example.org/x") && guessed, "typed name: %s", out);
	web_url_typed("  http://example.org  ", out, sizeof out, &guessed);
	CHECK(!strcmp(out, "http://example.org/") && !guessed, "typed address: %s", out);
	web_url_typed("localhost:8080/a", out, sizeof out, &guessed);
	CHECK(!strcmp(out, "https://localhost:8080/a") && guessed, "typed host and port: %s", out);
	web_url_typed("/usr/share/doc/a b.html", out, sizeof out, &guessed);
	CHECK(!strcmp(out, "file:///usr/share/doc/a%20b.html"), "typed path: %s", out);
	web_url_typed("two words & more", out, sizeof out, &guessed);
	CHECK(!strcmp(out, WEB_SEARCH "?q=two+words+%26+more") && !guessed, "typed words: %s", out);
	web_url_typed("caf\x8e", out, sizeof out, &guessed);
	CHECK(!strcmp(out, WEB_SEARCH "?q=caf%C3%A9"), "typed MacRoman: %s", out);
	web_url_typed("view-source:example.test/a", out, sizeof out, &guessed);
	CHECK(!strcmp(out, "view-source:https://example.test/a"), "typed source: %s", out);
	web_url_typed("about:home", out, sizeof out, &guessed);
	CHECK(!strcmp(out, "about:home"), "typed about: %s", out);
	CHECK(web_url_same_page("http://a/b#c", "http://a/b") && !web_url_same_page("http://a/b", "http://a/c"), "same page");

	/* Finder hands Expedition a file's path: the address must name that
	 * file even when its name holds what an address would read as a
	 * place (#), a query (?) or an escape (%). */
	CHECK(!web_url_file("/home/a/My Page #2?.html", out, sizeof out) &&
	      !strcmp(out, "file:///home/a/My%20Page%20%232%3F.html"), "file path as address: %s", out);
	CHECK(!web_url_file("/x/100%25 caf\xc3\xa9.htm", out, sizeof out) &&
	      !strcmp(out, "file:///x/100%2525%20caf%C3%A9.htm"), "file path escapes: %s", out);
	char typed[WEB_URL_MAX];
	web_url_file("/home/a/My Page #2?.html", out, sizeof out);
	web_url_typed(out, typed, sizeof typed, &guessed);
	CHECK(!strcmp(typed, out) && !guessed, "a file address stays as it is when opened: %s", typed);
	CHECK(web_url_file("relative.html", out, sizeof out) && !out[0], "only an absolute path");
	CHECK(web_url_file("/a-long-path", small, sizeof small) && !small[0], "a path that does not fit");
	/* And the file is read back by that address (web_fetch.c). */
	char dir[] = "/tmp/test-web-XXXXXX", path[256];
	if (mkdtemp(dir)) {
		snprintf(path, sizeof path, "%s/My Page #2?%%41.html", dir);
		FILE *f = fopen(path, "w");
		if (f) {
			fputs("<p>found", f);
			fclose(f);
		}
		WebFetch fetch;
		web_url_file(path, out, sizeof out);
		web_url_typed(out, typed, sizeof typed, &guessed);
		int r = web_fetch_start(&fetch, typed, NULL, NULL, 1 << 16, WEB_NO_COOKIES, NULL);
		CHECK(!r && fetch.done && fetch.n == 8 && !memcmp(fetch.buf, "<p>found", 8),
		      "a file with # ? and %% in its name opens: %s", r ? fetch.error : "");
		web_fetch_stop(&fetch);
		unlink(path);
		rmdir(dir);
	} else CHECK(0, "make a folder for the file test");
}

static void check_layout(const WebLayout *l, const WebDoc *d, int width, const char *what)
{
	int y = 0, bad = 0;
	for (int i = 0; i < l->n_lines; i++) {
		const WebLine *ln = &l->lines[i];
		int end = i + 1 < l->n_lines ? (int)l->lines[i + 1].first : l->n_frags;
		if (ln->y < y || ln->h <= 0 || (int)ln->first >= end) bad++;
		y = ln->y + ln->h;
		int x = -1000, row = 0;
		/* a table's row: its cells' lines are side by side */
		if (end > (int)ln->first)
			for (uint32_t j = 0; j < l->frags[ln->first].item; j++)
				row += d->items[j].kind == WI_TABLE ? 1 : d->items[j].kind == WI_TABLE_END ? -1 : 0;
		for (int k = (int)ln->first; k < end; k++) {
			const WebFrag *f = &l->frags[k];
			const WebItem *it = &d->items[f->item];
			if (f->y < ln->y || f->y + f->h > ln->y + ln->h || f->w < 0) bad++;
			if (it->kind == WI_MARK) continue;
			if ((f->x < x && !row) || f->x < WEB_MARGIN || f->x + f->w > width) bad++;
			x = f->x + f->w;
			if ((it->kind == WI_TEXT) && (f->text < it->text || f->text + f->len > it->text + it->len)) bad++;
		}
	}
	CHECK(!bad && l->height >= y, "%s at %d: %d lines or fragments out of place", what, width, bad);
}

static void test_parse(const char *pages)
{
	size_t n;
	char *body = slurp(pages, "basic.html", &n);
	WebDoc d;
	web_parse(&d, "http://example.test/dir/page.html", "text/html; charset=utf-8", body, n, 1 << 20, NULL);
	const char *t = all_text(&d);
	CHECK(d.kind == 1 && !d.partial, "kind %d", d.kind);
	CHECK(!strcmp(d.title, "A test page"), "title \"%s\"", d.title);
	CHECK(!strstr(t, "never") && !strstr(t, "idden") && !strstr(t, "color") && !strstr(t, "script's") && !strstr(t, "Not the"),
	      "scripts, styles, hidden elements and script buttons leave no text: %s", t);
	CHECK(strstr(t, "caf\x8e & \xd2quotes\xd3 \xd1 na\x95ve &notanentity; a&b."), "entities and UTF-8 as MacRoman: %s", t);
	CHECK(strstr(t, "\xa5|One|\xa5|Two|"), "list marks: %s", t);
	CHECK(strstr(t, "3.|Three|4.|Four|"), "numbered list from 3: %s", t);
	CHECK(strstr(t, "line 1|  line 2        tab|"), "pre keeps blanks and sets tabs: %s", t);
	CHECK(strstr(t, "Name|Value|alpha|1|"), "table cells: %s", t);
	CHECK(d.n_links == 5 && !strcmp(web_str(&d, d.links[0]), "next.html") && !strcmp(web_str(&d, d.links[3]), "/abs?q=1&r=2"),
	      "%d links, the first \"%s\"", d.n_links, d.n_links ? web_str(&d, d.links[0]) : "");
	CHECK(d.n_images == 2 && !strcmp(web_str(&d, d.images[0].alt), "A picture") && d.images[1].state == WIMG_BAD,
	      "%d pictures (the tracker left out, the drawing not fetched)", d.n_images);
	CHECK(d.n_forms == 1 && d.n_controls == 8, "%d forms, %d controls", d.n_forms, d.n_controls);
	if (d.n_controls == 8) {
		CHECK(d.controls[0].type == WC_HIDDEN && d.controls[1].type == WC_TEXT && !strcmp(d.controls[1].edit, "start"), "the field");
		CHECK(d.controls[5].type == WC_SELECT && d.controls[5].opt_count == 2 && d.controls[5].opt_sel == 1, "the menu");
		CHECK(d.controls[7].type == WC_SUBMIT && !strcmp(web_str(&d, d.controls[7].label), "Send it"), "the button: \"%s\"",
		      web_str(&d, d.controls[7].label));
		char url[WEB_URL_MAX], *post;
		CHECK(!web_form_submit(&d, 0, 6, url, sizeof url, &post) && !post &&
		      !strcmp(url, "http://example.test/search?h=x+y&q=start&c=1&r=one&s=b&go=Go"), "form by Go: %s", url);
		CHECK(!web_form_submit(&d, 0, -1, url, sizeof url, &post) &&
		      !strcmp(url, "http://example.test/search?h=x+y&q=start&c=1&r=one&s=b"), "form by Return: %s", url);
		d.forms[0].post = 1;
		CHECK(!web_form_submit(&d, 0, 7, url, sizeof url, &post) && post && !strcmp(url, "http://example.test/search") &&
		      !strcmp(post, "h=x+y&q=start&c=1&r=one&s=b&b=sent"), "form by POST: %s", post ? post : "(none)");
		free(post);
	}
	int far = -1;
	for (int i = 0; i < d.n_anchors; i++)
		if (!strcmp(web_str(&d, d.anchors[i].name), "far")) far = d.anchors[i].item;
	CHECK(far > 0, "the anchor #far");

	/* Lines at three widths: everything in its line, nothing past the edge. */
	WebLayout l = { 0 };
	int h[3], widths[3] = { 600, 300, 150 };
	for (int i = 0; i < 3; i++) {
		web_layout(&l, &d, widths[i]);
		check_layout(&l, &d, widths[i], "basic.html");
		h[i] = l.height;
	}
	CHECK(h[0] < h[1] && h[1] < h[2], "narrower is longer: %d %d %d", h[0], h[1], h[2]);
	/* The comma after the link stays with the link's last word. */
	web_layout(&l, &d, 300);
	for (int i = 1; i < l.n_frags; i++) {
		const WebItem *it = &d.items[l.frags[i].item];
		if (it->kind == WI_TEXT && d.pool[l.frags[i].text] == ',' && l.frags[i].text == it->text && it->len > 3)
			CHECK(l.frags[i - 1].y == l.frags[i].y && l.frags[i - 1].x + l.frags[i - 1].w == l.frags[i].x, "a glued comma");
	}
	web_layout_free(&l);
	web_doc_free(&d);
	free(body);

	body = slurp(pages, "latin1.html", &n);
	web_parse(&d, "http://example.test/", "text/html", body, n, 1 << 20, NULL);
	CHECK(strstr(all_text(&d), "caf\x8e \xd2quoted\xd3"), "Latin-1 from <meta>: %s", all_text(&d));
	web_doc_free(&d);
	web_parse(&d, "http://example.test/", "text/html; charset=utf-8", body, n, 1 << 20, NULL);
	CHECK(strstr(all_text(&d), "caf\x8e"), "a stray Latin-1 byte in UTF-8");
	web_doc_free(&d);
	free(body);

	/* Other kinds of reply. */
	static const char plain[] = "a < b\n\tand &amp; so on\n";
	web_parse(&d, "http://example.test/a.txt", "text/plain", plain, sizeof plain - 1, 1 << 20, NULL);
	CHECK(d.kind == 2 && strstr(all_text(&d), "a < b|        and &amp; so on|"), "plain text: %s", all_text(&d));
	web_doc_free(&d);
	web_parse(&d, "http://example.test/a.zip", "application/zip", "PK\3\4\0\0", 6, 1 << 20, NULL);
	CHECK(d.kind == 0 && strstr(all_text(&d), "cannot show"), "a file that is no page");
	web_doc_free(&d);
	CHECK(web_content_kind(NULL, "<!DOCTYPE html><p>x", 19, "file:///a") == 1, "a file sniffed as HTML");
	CHECK(web_content_kind(NULL, "just text", 9, "file:///a") == 2, "a file sniffed as text");
	CHECK(web_content_kind("text/html", "\x89PNG\r\n\x1a\n....", 12, "http://a/") == 1, "the type decides");

	/* A page far larger than its allowance ends with a note. */
	size_t big_n = 0, cap = 400000;
	char *big = malloc(cap);
	while (big_n + 64 < cap) big_n += (size_t)snprintf(big + big_n, cap - big_n, "<p>Paragraph <a href=x%zu>%zu</a></p>\n", big_n, big_n);
	web_parse(&d, "http://example.test/", "text/html", big, big_n, 64 << 10, NULL);
	const WebItem *end = &d.items[d.n_items - 1];
	CHECK(d.partial && d.used <= (64 << 10) + 2048 && end->kind == WI_TEXT && end->len > 20 &&
	      !strncmp(d.pool + end->text, "[The rest of this page was left out", 35), "memory limit: partial %d, %ld bytes", d.partial, d.used);
	web_doc_free(&d);
	free(big);
}

/* Any bytes at all must leave a document that can be set and drawn. */
/* The first text item that holds `text`, or NULL. */
static const WebItem *item_with(const WebDoc *d, const char *text)
{
	size_t n = strlen(text);
	for (int i = 0; i < d->n_items; i++) {
		const WebItem *it = &d->items[i];
		if (it->kind != WI_TEXT) continue;
		for (uint32_t k = 0; k + n <= it->len; k++)
			if (!memcmp(d->pool + it->text + k, text, n)) return it;
	}
	return NULL;
}

/* The fragment that starts the text item holding `text`, or NULL. */
static const WebFrag *frag_with(const WebLayout *l, const WebDoc *d, const char *text)
{
	const WebItem *it = item_with(d, text);
	if (!it) return NULL;
	for (int i = 0; i < l->n_frags; i++)
		if (&d->items[l->frags[i].item] == it) return &l->frags[i];
	return NULL;
}

/* Tables in columns: spans, widths, wrapping in a cell, nesting, and
 * tables too wide to set or broken. */
static void test_tables(const char *pages)
{
	size_t n;
	char *body = slurp(pages, "table.html", &n);
	WebDoc d;
	WebLayout l = { 0 };
	web_parse(&d, "http://example.test/t.html", "text/html", body, n, 1 << 20, NULL);
	web_layout(&l, &d, 560);
	check_layout(&l, &d, 560, "table.html");
	const WebFrag *name = frag_with(&l, &d, "Name"), *guns = frag_with(&l, &d, "Guns"), *notes = frag_with(&l, &d, "Notes");
	const WebFrag *vic = frag_with(&l, &d, "Victory"), *gun = frag_with(&l, &d, "104"), *flag = frag_with(&l, &d, "Flagship");
	const WebFrag *both = frag_with(&l, &d, "Both"), *after = frag_with(&l, &d, "Text after");
	CHECK(name && guns && notes && vic && gun && flag && both && after, "the table's cells are set");
	if (name && guns && notes && vic && gun && flag && both && after) {
		CHECK(name->y == guns->y && guns->y == notes->y && name->x < guns->x && guns->x < notes->x, "a row in columns");
		CHECK(flag->x > guns->x + guns->w && flag->x <= notes->x && flag->y > notes->y, "a cell under its column's head");
		CHECK(gun->x + gun->w > guns->x + guns->w - 2, "a cell set to the right");
		CHECK(vic->y > flag->y, "a short cell in the middle of a tall row");
		CHECK(both->x == vic->x, "a spanning cell");
		CHECK(after->y > both->y + both->h && after->x == WEB_MARGIN, "text after the table");
	}
	const WebFrag *side = frag_with(&l, &d, "Side"), *main = frag_with(&l, &d, "The main"), *inner = frag_with(&l, &d, "inner"),
		      *tab = frag_with(&l, &d, "cells"), *end = frag_with(&l, &d, "no end");
	CHECK(side && main && inner && tab && end, "a page laid out with tables");
	if (side && main && inner && tab && end) {
		CHECK(side->y <= main->y && main->x >= side->x + 110, "the side column: %d %d", side->x, main->x);
		CHECK(inner->x >= main->x && inner->y > main->y && tab->y == inner->y && tab->x > inner->x, "a table in a cell");
		CHECK(end->y > inner->y, "a table without its end");
	}
	/* too narrow for the columns: the cells follow each other */
	web_layout(&l, &d, 104);
	check_layout(&l, &d, 104, "table.html");
	web_layout_free(&l);
	web_doc_free(&d);
	free(body);

	/* deep, wide and broken tables */
	char *page = malloc(200000);
	int k = 0;
	for (int i = 0; i < 40; i++) k += sprintf(page + k, "<table border><tr><td>%d<td>", i);
	k += sprintf(page + k, "<tr>");
	for (int i = 0; i < 100; i++) k += sprintf(page + k, "<td colspan=%d>w%d", i % 3 ? 1 : 70, i);
	for (int i = 0; i < 300; i++) k += sprintf(page + k, "<tr><td>row %d<td width=9999>x</table>", i);
	for (int i = 0; i < 3000; i++) k += sprintf(page + k, "<tr>");
	k += sprintf(page + k, "<table><caption>only a caption</caption></table><table></table><td>lost cell");
	web_parse(&d, "http://example.test/", "text/html", page, (size_t)k, 1 << 20, NULL);
	int widths[] = { 640, 300, 104 };
	for (int i = 0; i < 3; i++) {
		web_layout(&l, &d, widths[i]);
		check_layout(&l, &d, widths[i], "deep tables");
	}
	web_layout_free(&l);
	web_doc_free(&d);
	free(page);
}

/* The fragment of the text item that holds `text` exactly, or NULL. */
static const WebFrag *frag_is(const WebLayout *l, const WebDoc *d, const char *text)
{
	size_t n = strlen(text);
	for (int i = 0; i < l->n_frags; i++) {
		const WebItem *it = &d->items[l->frags[i].item];
		if (it->kind == WI_TEXT && it->len == n && !memcmp(d->pool + it->text, text, n)) return &l->frags[i];
	}
	return NULL;
}

/* Pages made up for a test, in a buffer of PAGE bytes. */
#define PAGE 400000
#define PUT(...) (k += snprintf(page + k, (size_t)(PAGE - k), __VA_ARGS__))

/* Tables at the ends of what the layout keeps: a row taller than 32767
 * pixels, thousands of rows, a caption wider than the cells, and tables
 * nested deeper than are set in columns. */

static void test_table_limits(void)
{
	WebDoc d;
	WebLayout l = { 0 };
	char *page = malloc(PAGE);
	int k;

	/* a whole article in one cell: a row about 45000 pixels tall */
	k = 0;
	PUT("<table border><tr><td>");
	for (int i = 0; i < 3000; i++) PUT("Line of text %d<br>", i);
	PUT("</table><p>After the table");
	web_parse(&d, "http://example.test/", "text/html", page, (size_t)k, 1 << 20, NULL);
	web_layout(&l, &d, 600);
	check_layout(&l, &d, 600, "a tall row");
	const WebFrag *mid = frag_is(&l, &d, "Line of text 2500"), *after = frag_with(&l, &d, "After the table");
	CHECK(mid && mid->y > 30000 && after && after->y > mid->y, "the tall row is set: %d", mid ? (int)mid->y : -1);
	CHECK(l.n_lines && l.lines[0].h > 40000, "the row's line is as tall as the row: %d", l.n_lines ? (int)l.lines[0].h : 0);
	if (mid) {
		int f = web_layout_hit(&l, mid->x + 2, mid->y + 2);
		CHECK(f >= 0 && &l.frags[f] == mid, "a click deep in the tall row finds its text");
		int at = web_layout_item_at(&l, mid->y + 1);
		CHECK(at >= 0 && at <= (int)mid->item, "the item at a place deep in the row: %d, not after %u", at, mid->item);
		/* drawn there, with the cell's frame down its whole height */
		Surface s;
		WebMarks m = { .press_link = -1, .press_control = -1, .focus = -1 };
		surface_init(&s, pix, SW, SH, SW);
		int oy = -(mid->y - 100), drawn = 0, framed = 0;
		web_layout_draw(&l, &d, &s, 0, oy, rect_make(0, 0, SW, SH), &m);
		for (int y = 0; y < SH; y++)
			for (int x = 0; x < SW; x++) drawn += pix[y * SW + x] != d.bg;
		for (int y = 0; y < SH; y++) framed += pix[y * SW + WEB_MARGIN] != d.bg;
		CHECK(drawn > 200 && framed == SH, "the tall row is drawn: %d pixels, frame %d of %d", drawn, framed, SH);
	}
	web_doc_free(&d);

	/* text right in a row, outside any cell, is set in the table too */
	k = 0;
	PUT("<table border><tr><td>first cell</td><td>second cell</td></tr><tr>stray text</tr>"
	    "<tr>before <td>beside</td></tr><tr></tr><tr><table><tr><td>inner</table></tr></table><p>After the stray");
	web_parse(&d, "http://example.test/", "text/html", page, (size_t)k, 1 << 20, NULL);
	web_layout(&l, &d, 600);
	check_layout(&l, &d, 600, "a row without cells");
	{
		const WebFrag *a = frag_with(&l, &d, "first cell"), *st = frag_with(&l, &d, "stray text"), *bf = frag_with(&l, &d, "before"),
			      *bs = frag_with(&l, &d, "beside"), *in = frag_with(&l, &d, "inner"), *af = frag_with(&l, &d, "After the stray");
		CHECK(a && st && st->y > a->y, "text in a row without cells is set under the row before");
		CHECK(st && bf && bs && bf->y > st->y && bs->y == bf->y && bs->x > bf->x, "text before a row's first cell stands beside it");
		CHECK(bs && in && af && in->y > bs->y && af->y > in->y, "a table right in a row, and what follows");
	}
	web_doc_free(&d);

	/* more rows than a grid once held */
	k = 0;
	PUT("<table>");
	for (int i = 0; i < 2100; i++) PUT("<tr><td>r%d<td>c%d", i, i);
	PUT("</table><p>After the rows");
	web_parse(&d, "http://example.test/", "text/html", page, (size_t)k, 1 << 20, NULL);
	web_layout(&l, &d, 600);
	check_layout(&l, &d, 600, "2100 rows");
	const WebFrag *r0 = frag_is(&l, &d, "r0"), *r2047 = frag_is(&l, &d, "r2047"), *r2099 = frag_is(&l, &d, "r2099"),
		      *c2099 = frag_is(&l, &d, "c2099");
	after = frag_with(&l, &d, "After the rows");
	CHECK(r0 && r2047 && r2099 && c2099 && after, "every row is set: %p %p", (void *)r2099, (void *)c2099);
	if (r0 && r2047 && r2099 && c2099 && after)
		CHECK(r2099->x == r0->x && c2099->y == r2099->y && c2099->x > r2099->x && r2099->y > r2047->y && after->y > r2099->y,
		      "the last rows in columns");
	web_doc_free(&d);

	/* A caption wider than the cells: the table is as wide as its widest
	 * word, so that it breaks only between words, as in a browser. */
	k = 0;
	PUT("<table border=1><caption>Population of the largest cities</caption><tr><td>1</td><td>2</td></tr></table>"
	    "<table><b>Search results for walnut</b><tr><td>1<td>2</table>");
	web_parse(&d, "http://example.test/", "text/html", page, (size_t)k, 1 << 20, NULL);
	web_layout(&l, &d, 600);
	check_layout(&l, &d, 600, "captions");
	static const char *const caps[] = { "Population of the largest cities", "Search results for walnut" };
	for (int c = 0; c < 2; c++) {
		const WebItem *it = item_with(&d, caps[c]);
		int pieces = 0, cut = 0;
		for (int i = 0; it && i < l.n_frags; i++) {
			const WebFrag *f = &l.frags[i];
			if (&d.items[f->item] != it) continue;
			uint32_t e = f->text + f->len, end = it->text + it->len;
			pieces++;
			cut += (f->text > it->text && d.pool[f->text - 1] != ' ') || (e < end && d.pool[e] != ' ' && d.pool[e - 1] != ' ');
		}
		CHECK(pieces && !cut, "\"%s\" broken only between words: %d of %d pieces cut", caps[c], cut, pieces);
	}
	const WebFrag *one = frag_is(&l, &d, "1"), *two = frag_is(&l, &d, "2");
	CHECK(one && two && one->y == two->y && two->x > one->x, "the cells under the caption in columns");
	web_doc_free(&d);

	/* Tables in tables, the innermost a level too deep for columns: its
	 * cells are measured as the lines it is set in. If it were measured
	 * as columns the outer table would seem too wide for 420 pixels. */
	k = 0;
	PUT("<table><tr><td>");
	for (int i = 0; i < 6; i++) PUT("<table><tr><td>");
	PUT("Aaaaaaaaaaaaaaaaaaaaaaa<td>Bbbbbbbbbbbbbbbbbbbbbbb");
	for (int i = 0; i < 6; i++) PUT("</table>");
	PUT("<td valign=top>Zzzzzzzzzzzzzzzzzzzzzzz</table>");
	web_parse(&d, "http://example.test/", "text/html", page, (size_t)k, 1 << 20, NULL);
	web_layout(&l, &d, 420);
	check_layout(&l, &d, 420, "deep tables");
	const WebFrag *a = frag_is(&l, &d, "Aaaaaaaaaaaaaaaaaaaaaaa"), *b = frag_is(&l, &d, "Bbbbbbbbbbbbbbbbbbbbbbb"),
		      *z = frag_is(&l, &d, "Zzzzzzzzzzzzzzzzzzzzzzz");
	CHECK(a && b && z, "the deep table is set");
	if (a && b && z)
		CHECK(z->x > a->x + a->w && z->x > b->x + b->w && z->y < b->y + b->h, "the outer table in columns: %d %d %d", a->x, b->x,
		      z->x);
	web_doc_free(&d);

	/* Tables in captions are tables in tables too: the innermost of 30,
	 * framed, is set as lines, so its cells have no frames. */
	k = 0;
	for (int i = 0; i < 30; i++) PUT("<table width=300><caption>cap%d", i);
	PUT("<table border><tr><td>in<td>side</table>");
	for (int i = 0; i < 30; i++) PUT("<tr><td>x<td>y</table>");
	web_parse(&d, "http://example.test/", "text/html", page, (size_t)k, 1 << 20, NULL);
	web_layout(&l, &d, 600);
	check_layout(&l, &d, 600, "tables in captions");
	const WebItem *in = item_with(&d, "in");
	int inner = -1, framed = 0;
	for (int i = 0; in && &d.items[i] < in; i++)
		if (d.items[i].kind == WI_TABLE) inner = i;
	for (int i = 0; inner >= 0 && i < l.n_frags; i++)
		framed += l.frags[i].asc < 0 && (int)l.frags[i].item > inner && &d.items[l.frags[i].item] < in + 4;
	CHECK(in && inner >= 0 && frag_with(&l, &d, "side"), "the innermost table is set");
	CHECK(!framed, "a table 30 captions deep is set as lines: %d frames", framed);
	web_layout_free(&l);
	web_doc_free(&d);
	free(page);
}

/* A table opened where the parser keeps no more open elements has no
 * frame: each WI_TABLE still has its WI_TABLE_END, at every depth. */
static void test_table_depth(void)
{
	char *page = malloc(PAGE);
	for (int divs = 190; divs <= 205; divs++) {
		int k = 0;
		PUT("<body>");
		for (int i = 0; i < divs; i++) PUT("<div>");
		PUT("<table><table><tr><td>a<td>b</table></table><table><tr><td>c</table>");
		WebDoc d;
		web_parse(&d, "http://example.test/", "text/html", page, (size_t)k, 1 << 20, NULL);
		int open = 0, bad = 0;
		for (int i = 0; i < d.n_items; i++) {
			if (d.items[i].kind == WI_TABLE) open++;
			else if (d.items[i].kind == WI_TABLE_END && --open < 0) bad++;
		}
		CHECK(!open && !bad, "%d divs deep: %d tables left open, %d ends too many", divs, open, bad);
		web_doc_free(&d);
	}
	free(page);
}

/* Style sheets: what they hide, how text looks, @media, var(), and sheets
 * fetched for a page and kept for the next. */
static void test_css(const char *pages)
{
	size_t n;
	char *body = slurp(pages, "style.html", &n);
	WebStyles ws = { .width = 600, .max = 1 << 20 };
	WebDoc d;
	web_parse(&d, "http://example.test/s.html", "text/html", body, n, 1 << 20, &ws);
	const char *t = all_text(&d);
	static const char *const hidden[] = { "gone by", "screen reader", "hidden note", "advert", "narrow only", "lost",
					      "inline hidden" };
	for (unsigned i = 0; i < sizeof hidden / sizeof hidden[0]; i++) CHECK(!strstr(t, hidden[i]), "\"%s\" hidden: %s", hidden[i], t);
	static const char *const shown[] = { "Seen text", "kept note", "real link", "wide only", "screen words", "Old green" };
	for (unsigned i = 0; i < sizeof shown / sizeof shown[0]; i++) CHECK(strstr(t, shown[i]), "\"%s\" shown: %s", shown[i], t);
	CHECK(d.sheets == 1 && !d.n_need, "%d sheets, %d to fetch", d.sheets, d.n_need);
	CHECK(d.bg == C_WHITE, "the page is white");

	/* The menu: no marks, no breaks, the second item in capitals. */
	const WebItem *a = item_with(&d, "Alpha"), *g = item_with(&d, "Gamma");
	CHECK(a && g && item_with(&d, "BETA"), "the menu's items: %s", t);
	for (const WebItem *it = a; a && g && it < g; it++)
		CHECK(it->kind != WI_MARK && it->kind != WI_BREAK, "an inline list keeps to its line");

	const WebItem *it = item_with(&d, "Card title");
	CHECK(it && it->style & WS_BOLD && desk_palette[it->ink][0] > 150 && desk_palette[it->ink][1] < 60, "child selector and var(): bold red");
	it = item_with(&d, "Not a card title");
	CHECK(it && !(it->style & WS_BOLD) && it->ink == C_BLACK, "the same class outside the card is plain");
	it = item_with(&d, "deep");
	CHECK(it && it->style & WS_ITALIC, "descendant selector");
	it = item_with(&d, "Centred after");
	CHECK(it && it->style & WS_CENTER, "h2 + p is centred");
	it = item_with(&d, "Not centred");
	CHECK(it && !(it->style & WS_CENTER), "the next paragraph is not");
	it = item_with(&d, "Large words");
	CHECK(it && it->style & WS_BIG, "2em is large");
	it = item_with(&d, "Pale words");
	CHECK(it && it->ink == C_BLACK, "text as pale as the page is shown in black");
	it = item_with(&d, "Dark words");
	CHECK(it && it->style & WS_BG && web_lum(it->bg) < 40 && web_lum(it->ink) > 200, "white on black");
	it = item_with(&d, "inline red");
	CHECK(it && it->style & WS_BOLD && desk_palette[it->ink][0] > 200 && desk_palette[it->ink][2] < 60, "a style attribute");
	it = item_with(&d, "plain link");
	CHECK(it && it->link >= 0 && it->style & WS_NOUNDER, "a link without its line");
	it = item_with(&d, "real link");
	CHECK(it && it->ink == C_BLUE && !(it->style & WS_NOUNDER), "an ordinary link");
	it = item_with(&d, "right words");
	CHECK(it && it->style & WS_RIGHT, "text-align: right");
	it = item_with(&d, "Old green");
	CHECK(it && it->style & WS_BIG && desk_palette[it->ink][1] > 100 && desk_palette[it->ink][0] < 60, "<font color size>");
	WebLayout l = { 0 };
	web_layout(&l, &d, 400);
	check_layout(&l, &d, 400, "style.html");
	web_layout_free(&l);
	web_doc_free(&d);

	/* A narrow window takes the other @media rules. */
	ws.width = 300;
	web_parse(&d, "http://example.test/s.html", "text/html", body, n, 1 << 20, &ws);
	t = all_text(&d);
	CHECK(strstr(t, "narrow only") && !strstr(t, "wide only"), "@media by width: %s", t);
	web_doc_free(&d);
	free(body);

	/* A sheet the page names is asked for, kept, and used. */
	static const char page[] = "<link rel=stylesheet href=\"/site.css\"><link rel=stylesheet media=print href=p.css>"
				   "<link rel=\"alternate stylesheet\" href=alt.css><p class=x>styled</p><p class=y>gone</p>";
	static const char sheet[] = "@import url(\"more.css\");\n.x { color: #0000ff; font-weight: 700 }";
	static const char more[] = ".y { display: none }";
	ws.width = 600;
	web_parse(&d, "http://example.test/dir/a.html", "text/html", page, sizeof page - 1, 1 << 20, &ws);
	CHECK(d.n_need == 1 && !strcmp(web_str(&d, d.need[0]), "http://example.test/site.css"), "%d sheets to fetch", d.n_need);
	web_doc_free(&d);
	web_styles_add(&ws, "http://example.test/site.css", sheet, sizeof sheet - 1);
	web_parse(&d, "http://example.test/dir/a.html", "text/html", page, sizeof page - 1, 1 << 20, &ws);
	CHECK(d.n_need == 1 && !strcmp(web_str(&d, d.need[0]), "http://example.test/more.css"), "the import is wanted next");
	it = item_with(&d, "styled");
	CHECK(it && it->style & WS_BOLD, "the fetched sheet is used");
	web_doc_free(&d);
	web_styles_add(&ws, "http://example.test/more.css", more, sizeof more - 1);
	web_parse(&d, "http://example.test/dir/a.html", "text/html", page, sizeof page - 1, 1 << 20, &ws);
	CHECK(!d.n_need && !strstr(all_text(&d), "gone") && d.sheets == 2, "the import is used: %s", all_text(&d));
	web_doc_free(&d);
	/* One that could not be had is not asked for again. */
	static const char page2[] = "<link rel=stylesheet href=missing.css><p>text</p>";
	web_styles_add(&ws, "http://example.test/dir/missing.css", NULL, 0);
	web_parse(&d, "http://example.test/dir/b.html", "text/html", page2, sizeof page2 - 1, 1 << 20, &ws);
	CHECK(!d.n_need, "a failed sheet is remembered");
	web_doc_free(&d);
	/* A page from the network does not get the computer's files. */
	static const char page3[] = "<link rel=stylesheet href=\"file:///etc/x.css\"><p>text</p>";
	web_parse(&d, "http://example.test/", "text/html", page3, sizeof page3 - 1, 1 << 20, &ws);
	CHECK(!d.n_need, "no file: sheets for a page from the network");
	web_doc_free(&d);
	web_styles_free(&ws);

	/* Damaged sheets of any bytes at all. */
	srand(7);
	for (int round = 0; round < 300; round++) {
		char junk[600];
		static const char bits[] = "{}();:,.#[]=\"'*>+~@ \n/!-_azAZ09%\\";
		int m = rand() % (int)sizeof junk;
		for (int i = 0; i < m; i++) junk[i] = round & 1 ? bits[rand() % (int)(sizeof bits - 1)] : (char)rand();
		char html[800];
		int hn = snprintf(html, sizeof html, "<style>%.*s</style><p class=a id=b style=\"%.*s\">x</p>", m, junk, m > 80 ? 80 : m, junk);
		WebStyles w2 = { .width = 500 };
		web_parse(&d, "http://example.test/", "text/html", html, (size_t)(hn < (int)sizeof html ? hn : (int)sizeof html - 1), 1 << 20, &w2);
		web_doc_free(&d);
	}
}

/* Parse a page from a string with the sheets in ws (may be NULL). */
static void parse_str(WebDoc *d, const char *url, const char *html, long max, WebStyles *ws)
{
	web_parse(d, url, "text/html", html, strlen(html), max, ws);
}

/* Sheets that pages wrote to do harm or that test the edges of the
 * arithmetic, and the window read again at another width. */
static void test_css_edges(const char *pics)
{
	WebDoc d;
	const WebItem *it;
	WebStyles ws = { .width = 600, .max = 1 << 20 };

	/* A long value before a comment fills the value's buffer exactly
	 * (ASan finds the byte written past it). */
	{
		static char html[2048];
		int n = snprintf(html, sizeof html, "<style>p{color:");
		for (int i = 0; i < 420; i++) html[n++] = 'a';
		n += snprintf(html + n, sizeof html - (size_t)n, "/*x*/}</style><p style=\"color:");
		for (int i = 0; i < 420; i++) html[n++] = 'a';
		snprintf(html + n, sizeof html - (size_t)n, "/*x*/\">long value</p>");
		parse_str(&d, "http://example.test/", html, 1 << 20, &ws);
		CHECK(item_with(&d, "long value"), "a long value with a comment after it");
		web_doc_free(&d);
	}

	/* background-color through var() in a sheet. */
	parse_str(&d, "http://example.test/", "<style>:root{--bg:#000080}p{background-color:var(--bg)}</style><p>navy</p>", 1 << 20, &ws);
	it = item_with(&d, "navy");
	CHECK(it && it->style & WS_BG && web_lum(it->bg) < 60, "background-color: var(): style %x bg %d", it ? it->style : 0, it ? it->bg : -1);
	web_doc_free(&d);

	/* :nth-child() with numbers at the ends of 32 bits: n-2147483647
	 * is every element, -n-2147483647 none. */
	parse_str(&d, "http://example.test/",
		  "<style>li:nth-child(n-2147483647){font-weight:bold} li:nth-child(-n-2147483647){font-style:italic}"
		  "li:nth-child(-2147483647n+2){text-decoration:underline}</style><ul><li>one<li>two<li>three</ul>", 1 << 20, &ws);
	{
		const WebItem *one = item_with(&d, "one"), *two = item_with(&d, "two"), *three = item_with(&d, "three");
		CHECK(one && two && three && one->style & WS_BOLD && three->style & WS_BOLD && !(two->style & WS_ITALIC),
		      ":nth-child() at the ends of 32 bits");
		CHECK(one && two && three && !(one->style & WS_UNDER) && two->style & WS_UNDER && !(three->style & WS_UNDER),
		      ":nth-child(-2147483647n+2) is the second alone");
	}
	web_doc_free(&d);

	/* Numbers far past any screen: kept within 32 bits (m68k) and still
	 * read for what they mean. */
	parse_str(&d, "http://example.test/",
		  "<style>.a{text-indent:-999999in}.b{font-size:50000000px}.c{color:hsl(0,-50000000%,20%)}"
		  ".d{color:rgb(100000000000,0,0)}.e{margin-left:-99999999cm}.f{color:rgba(0,0,255,90000000000%)}</style>"
		  "<p class=a>far off</p><p class=b>huge</p><p class=c>gray</p><p class=d>red</p><p class=e>edge</p><p class=f>blue</p>",
		  1 << 20, &ws);
	CHECK(!strstr(all_text(&d), "far off"), "text-indent far to the left hides");
	it = item_with(&d, "huge");
	CHECK(it && it->style & WS_BIG, "a huge font-size is large");
	it = item_with(&d, "gray");
	CHECK(it && desk_palette[it->ink][0] == desk_palette[it->ink][1] && desk_palette[it->ink][1] == desk_palette[it->ink][2],
	      "a saturation below 0 is gray: %d %d %d", it ? desk_palette[it->ink][0] : -1, it ? desk_palette[it->ink][1] : -1,
	      it ? desk_palette[it->ink][2] : -1);
	it = item_with(&d, "red");
	CHECK(it && desk_palette[it->ink][0] > 200 && desk_palette[it->ink][1] < 60, "rgb() past 255 is red");
	it = item_with(&d, "blue");
	CHECK(it && desk_palette[it->ink][2] > 200 && desk_palette[it->ink][0] < 60, "an alpha past 100%% is opaque");
	CHECK(item_with(&d, "edge"), "a margin far to the left");
	web_doc_free(&d);

	/* Selectors that make the matcher go back and forth: bounded, and the
	 * ones that need it still match. */
	{
		size_t cap = 64 << 10, n = 0;
		char *html = malloc(cap);
		n += (size_t)snprintf(html + n, cap - n, "<style>");
		for (int i = 0; i < 200; i++)
			n += (size_t)snprintf(html + n, cap - n, "%sspan div div div div div div div, span>div div>div div>div div div",
					      i ? "," : "");
		n += (size_t)snprintf(html + n, cap - n, "{color:red} .a > .b .c{font-weight:bold} .a .b .c{font-style:italic}</style>");
		n += (size_t)snprintf(html + n, cap - n, "<div class=a><div class=b><div class=b><p class=c>backtrack</p></div></div></div>");
		for (int i = 0; i < 190; i++) n += (size_t)snprintf(html + n, cap - n, "<div>");
		n += (size_t)snprintf(html + n, cap - n, "deep text");
		clock_t t0 = clock();
		parse_str(&d, "http://example.test/", html, 1 << 20, &ws);
		double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
		CHECK(secs < 2.0, "hostile selectors took %.2f s", secs);
		CHECK(item_with(&d, "deep text"), "the deep text is there");
		it = item_with(&d, "backtrack");
		CHECK(it && it->style & WS_BOLD && it->style & WS_ITALIC, ".a > .b .c: the outer .b");
		web_doc_free(&d);
		free(html);
	}

	/* Many rules about enclosing elements that are not there cost one
	 * test each, not one for every enclosing element: a long ordinary
	 * page keeps its rules to the end. */
	{
		size_t cap = 400 << 10, n = 0;
		char *html = malloc(cap);
		n += (size_t)snprintf(html + n, cap - n, "<style>");
		for (int i = 0; i < 200; i++) n += (size_t)snprintf(html + n, cap - n, ".nav%d a{color:red}", i);
		n += (size_t)snprintf(html + n, cap - n, ".hide{display:none} .wrap p.last{font-weight:bold}</style><div class=wrap>");
		for (int i = 0; i < 12; i++) n += (size_t)snprintf(html + n, cap - n, "<div>");
		for (int i = 0; i < 4000; i++) n += (size_t)snprintf(html + n, cap - n, "<a href=x>l</a> ");
		n += (size_t)snprintf(html + n, cap - n, "<p class=hide>tail hidden</p><p class=last>tail shown</p>");
		parse_str(&d, "http://example.test/", html, 4 << 20, &ws);
		CHECK(!item_with(&d, "tail hidden"), "a long page keeps its rules to the end");
		it = item_with(&d, "tail shown");
		CHECK(it && it->style & WS_BOLD, "and those about what encloses");
		web_doc_free(&d);

		/* A page that does use up its share keeps the rules of one
		 * compound: what they hide stays hidden. */
		n = (size_t)snprintf(html, cap, "<style>");
		for (int i = 0; i < 200; i++) n += (size_t)snprintf(html + n, cap - n, ".wrap a.k%d{color:red}", i % 7);
		n += (size_t)snprintf(html + n, cap - n, ".hide{display:none}</style><div class=wrap>");
		for (int i = 0; i < 40; i++) n += (size_t)snprintf(html + n, cap - n, "<div>");
		for (int i = 0; i < 4000; i++) n += (size_t)snprintf(html + n, cap - n, "<a class=\"k0 k1 k2 k3 k4 k5 k6\" href=x>l</a> ");
		n += (size_t)snprintf(html + n, cap - n, "<p class=hide>spent hidden</p><p>spent shown</p>");
		clock_t t0 = clock();
		parse_str(&d, "http://example.test/", html, 4 << 20, &ws);
		double secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
		CHECK(secs < 3.0, "a page past its share took %.2f s", secs);
		CHECK(!item_with(&d, "spent hidden") && item_with(&d, "spent shown"), "past its share, simple rules still hide");
		web_doc_free(&d);

		/* Searches through long attributes are paid for by their size. */
		n = (size_t)snprintf(html, cap, "<style>");
		for (int i = 0; i < 100; i++) {
			n += (size_t)snprintf(html + n, cap - n, "span");
			for (int k = 0; k < 30; k++)
				n += (size_t)snprintf(html + n, cap - n, ":not([title*=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaab%d])", k);
			n += (size_t)snprintf(html + n, cap - n, "{color:red}");
		}
		n += (size_t)snprintf(html + n, cap - n, "[title*=needle]{font-weight:bold}</style>");
		for (int i = 0; i < 40 && n + 4200 < cap; i++) {
			n += (size_t)snprintf(html + n, cap - n, "<span title=\"");
			memset(html + n, 'a', 4000);
			n += 4000;
			n += (size_t)snprintf(html + n, cap - n, "\">s</span>");
		}
		n += (size_t)snprintf(html + n, cap - n, "<p title=\"a needle here\">found</p>");
		t0 = clock();
		parse_str(&d, "http://example.test/", html, 4 << 20, &ws);
		secs = (double)(clock() - t0) / CLOCKS_PER_SEC;
		CHECK(secs < 2.0, "searches in long attributes took %.2f s", secs);
		it = item_with(&d, "found");
		CHECK(it && it->style & WS_BOLD, "[title*=needle] still matches");
		web_doc_free(&d);
		free(html);
	}

	/* The page's own sheets share one allowance: a quarter of the page's. */
	{
		size_t cap = 800 << 10, n = 0;
		char *html = malloc(cap);
		n += (size_t)snprintf(html + n, cap - n, "<style>.early{display:none}</style>");
		for (int k = 0; k < 14; k++) {
			n += (size_t)snprintf(html + n, cap - n, "<style>");
			for (int i = 0; i < 4000; i++) n += (size_t)snprintf(html + n, cap - n, ".c%d,", i);
			n += (size_t)snprintf(html + n, cap - n, "b{color:red}</style>");
		}
		n += (size_t)snprintf(html + n, cap - n, "<style>.late{display:none}</style><p class=early>early</p><p class=late>late</p>");
		parse_str(&d, "http://example.test/", html, 1 << 20, &ws);
		CHECK(!strstr(all_text(&d), "early") && strstr(all_text(&d), "late") && d.sheets < 15,
		      "the page's sheets past a quarter of its memory are left out: %d sheets", d.sheets);
		web_doc_free(&d);
		free(html);
	}

	/* A sheet of this computer that an earlier page left in the cache is
	 * not used by a page from the network. */
	web_styles_add(&ws, "file:///home/u/s.css", ".secret{display:none}", 21);
	static const char local[] = "<link rel=stylesheet href=\"file:///home/u/s.css\"><p class=secret>secret</p><p>open</p>";
	parse_str(&d, "file:///home/u/notes.html", local, 1 << 20, &ws);
	CHECK(!strstr(all_text(&d), "secret") && d.sheets == 1, "a local page has its local sheet");
	web_doc_free(&d);
	parse_str(&d, "http://example.test/", local, 1 << 20, &ws);
	CHECK(strstr(all_text(&d), "secret") && !d.sheets && !d.n_need, "a network page does not: %s", all_text(&d));
	web_doc_free(&d);
	web_styles_free(&ws);

	/* @media again when the window's width crosses one the sheet asks
	 * about, keeping a picture that came. */
	static Web v;
	web_init(&v, 2 << 20);
	web_resize(&v, 620, 400);
	static const char page[] = "<style>@media (max-width:400px){.wide{display:none}} @media (min-width:401px){.narrow{display:none}}"
				   "@media (min-width:900px){.huge{display:none}}</style>"
				   "<p class=wide>wide words</p><p class=narrow>narrow words</p><img src=pic.png width=20 height=20><p>always</p>";
	const char *url = "http://example.test/m.html";
	web_open(&v, url);
	web_page(&v, url, "text/html", strdup(page), sizeof page - 1, 0);
	CHECK(strstr(all_text(&v.doc), "wide words") && !strstr(all_text(&v.doc), "narrow words"), "wide: %s", all_text(&v.doc));
	CHECK(v.doc.width_lo == 401 && v.doc.width_hi == 899, "the widths the page holds at: %d to %d", v.doc.width_lo, v.doc.width_hi);
	char purl[WEB_URL_MAX];
	int image = web_next_image(&v, purl, sizeof purl);
	size_t pn;
	char *png = slurp(pics, "smooth.rgb.png", &pn);
	CHECK(image == 0 && web_image(&v, image, (const uint8_t *)png, pn) >= 0 && v.doc.images[0].state == WIMG_OK, "the picture");
	free(png);
	CHECK(!web_resize(&v, 560, 400) && v.doc.width_lo == 401, "a width on the same side: no new reading");
	int flags = web_resize(&v, 300, 400);
	CHECK(flags & WEB_IMAGES && !strstr(all_text(&v.doc), "wide words") && strstr(all_text(&v.doc), "narrow words") &&
	      strstr(all_text(&v.doc), "always"), "narrow: %s", all_text(&v.doc));
	CHECK(v.doc.n_images == 1 && v.doc.images[0].state == WIMG_OK && v.doc.images[0].pic.px && v.pic_bytes > 0 &&
	      web_next_image(&v, purl, sizeof purl) < 0, "the picture is kept, not fetched again");
	flags = web_resize(&v, 620, 400);
	CHECK(flags & WEB_IMAGES && strstr(all_text(&v.doc), "wide words"), "wide again");
	web_close(&v);
}

static void test_garbage(const char *pages)
{
	static const char *const names[] = { "basic.html", "broken.html" };
	WebLayout l = { 0 };
	WebMarks m = { -1, -1, -1, 0, 0, 0 };
	Surface s;
	surface_init(&s, pix, 300, 200, SW);
	unsigned seed = 12345;
	for (int f = 0; f < 2; f++) {
		size_t n;
		char *body = slurp(pages, names[f], &n);
		WebDoc d;
		for (size_t cut = 0; cut <= n; cut += cut < 200 ? 1 : 37) {
			char *part = malloc(cut + 1);
			memcpy(part, body, cut);
			web_parse(&d, "http://example.test/", "text/html", part, cut, 1 << 20, NULL);
			web_layout(&l, &d, 300);
			check_layout(&l, &d, 300, "a page cut short");
			web_layout_draw(&l, &d, &s, 0, 0, rect_make(0, 0, 300, 200), &m);
			web_doc_free(&d);
			free(part);
		}
		for (int round = 0; round < 300; round++) {
			char *mut = malloc(n + 1);
			memcpy(mut, body, n);
			for (int k = 0; k < 12; k++) {
				seed = seed * 1103515245 + 12345;
				size_t at = (seed >> 8) % n;
				seed = seed * 1103515245 + 12345;
				mut[at] = (char)("<>&\"'=/ \0\xff#;-!a"[(seed >> 8) % 16]);
			}
			web_parse(&d, "http://example.test/", round & 1 ? "text/html" : NULL, mut, n, round & 2 ? 20000 : 1 << 20, NULL);
			web_layout(&l, &d, 60 + round);
			check_layout(&l, &d, 60 + round > 104 ? 60 + round : 104, "a damaged page");
			web_layout_draw(&l, &d, &s, 0, -(round * 7), rect_make(0, 0, 300, 200), &m);
			char url[WEB_URL_MAX], *post = NULL;
			for (int form = 0; form < d.n_forms; form++)
				if (!web_form_submit(&d, form, -1, url, sizeof url, &post)) free(post);
			web_doc_free(&d);
			free(mut);
		}
		free(body);
	}
	web_layout_free(&l);
}

/* ------------------------------------------------ reading and fetching */

static int has(const WebDoc *d, const char *text) { return strstr(all_text(d), text) != NULL; }

/* The middle of a picture's box, in the window. */
static int where_image(int image, int *x, int *y)
{
	for (int i = 0; i < web.lay.n_frags; i++) {
		const WebFrag *f = &web.lay.frags[i];
		const WebItem *it = &web.doc.items[f->item];
		if (it->kind != WI_IMAGE || it->ref != image) continue;
		int view = web.h - WEB_TOOLBAR_H - WEB_STATUS_H, max = web.lay.height - view;
		if (f->y < web.sy || f->y + f->h > web.sy + view) web.sy = f->y - 40 > max ? max : f->y - 40;
		if (web.sy < 0) web.sy = 0;
		*x = f->x + f->w / 2;
		*y = WEB_TOOLBAR_H + f->y - web.sy + f->h / 2;
		return 1;
	}
	return 0;
}

static int image_named(const WebDoc *d, const char *src)
{
	for (int i = 0; i < d->n_images; i++)
		if (!strcmp(web_str(d, d->images[i].src), src)) return i;
	return -1;
}

#define ARTICLE "https://gazette.test/news/long-reach"
#define APP_READ "https://frogfind.com/read?a=https%3A%2F%2Fapp.example.org%2Fharbour%3Ftab%3D1"
#define PLAIN "http://club.test/notes/rigging.html"

/* The reader view as the page is read: what it keeps and leaves out of a
 * page that marks its main part and of one that does not, when it gives
 * the whole page instead, and pages that need scripts. */
static void test_reader(const char *pages)
{
	size_t n;
	WebStyles ws = { .width = 600, .max = 1 << 20, .reader = 1 }, off = { .width = 600, .max = 1 << 20 };
	WebDoc d;

	/* the names that mark furniture */
	static const char *const is[] = { "nav", "main-nav", "navbar", "site-footer", "siteFooter", "cookie-banner", "social share",
					  "related-posts", "col sidebar", "Menu", "newsletter_signup", "advertisement", "promo-box",
					  "consent-dialog", "sharing-tools", "cookie-law-info-bar", "cookieConsent", "main-menu",
					  "top-banner", "related-inline", "sd-social", "wp-block-social-links", "sharedaddy",
					  "social-media-links", "post type-post sidebar", "tagged related", "advertisements-and-more" };
	/* and those that mark none: about furniture elsewhere, filed under a
	 * word, or with a word of the text's own beside the topic */
	static const char *const not[] = { "", "content", "has-sidebar", "no-banner", "menu-open", "with-footer", "naval-history",
					   "mwAdE", "story-body", "is-related", "cabanner", "note", "shadow", "category-cookies",
					   "category-navigation", "tag-social-media", "shares", "shareholder", "socialism", "promotion",
					   "related-work", "menu-item", "hero-banner", "consented", "bannerless", "cookie-recipe recipe-card",
					   "menu-section", "share-price", "post-7 post type-post status-publish format-standard hentry "
					   "category-sponsored tag-newsletter", "term-footer", "category", "cookiesandmuchmorethanthat" };
	for (unsigned i = 0; i < sizeof is / sizeof is[0]; i++) CHECK(web_furniture(is[i], strlen(is[i])), "\"%s\" names furniture", is[i]);
	for (unsigned i = 0; i < sizeof not / sizeof not[0]; i++) CHECK(!web_furniture(not[i], strlen(not[i])), "\"%s\" names none", not[i]);

	/* A page with <main> and <article>: only that, without the furniture in it. */
	char *body = slurp(pages, "reader-article.html", &n);
	web_parse(&d, ARTICLE, "text/html", body, n, 1 << 20, &ws);
	const char *t = all_text(&d);
	static const char *const kept[] = { "The Long Reach", "Ada Mast", "First words", "long reach", "Caption words", "Cay",
					    "Navigation at night", "Second words", "Table words", "Port", "Lisbon", "Horta",
					    "Last words", "to see the comments" };
	static const char *const gone[] = { "Cookie words", "Masthead words", "Weather", "Crumb words", "Share words", "Aside words",
					    "Related words", "Another story", "Article footer words", "Newsletter words",
					    "Sidebar words", "Teaser words", "Footer words", "Terms" };
	CHECK(d.reader == 1 && !d.scripted && !strcmp(d.title, "The Long Reach - Harbour Gazette"), "the article in the reader view: %d %d \"%s\"",
	      d.reader, d.scripted, d.title);
	for (unsigned i = 0; i < sizeof kept / sizeof kept[0]; i++) CHECK(strstr(t, kept[i]), "reader view keeps \"%s\": %s", kept[i], t);
	for (unsigned i = 0; i < sizeof gone / sizeof gone[0]; i++) CHECK(!strstr(t, gone[i]), "reader view leaves out \"%s\": %s", gone[i], t);
	CHECK(!strstr(t, "Script words"), "no script's words");
	CHECK(d.n_images == 4 && image_named(&d, "/pictures/brig.png") == 0 && image_named(&d, "/pictures/side.png") < 0,
	      "the article's pictures and not the side bar's: %d", d.n_images);
	CHECK(d.n_need == 2, "its style sheets are still wanted: %d", d.n_need);
	const WebItem *it = item_with(&d, "Lisbon");
	CHECK(it && it->link >= 0, "a table of data keeps its links");
	WebLayout l = { 0 };
	web_layout(&l, &d, 400);
	check_layout(&l, &d, 400, "reader-article.html");
	web_doc_free(&d);
	/* all of it, when the view is off; and the trackers are in neither */
	web_parse(&d, ARTICLE, "text/html", body, n, 1 << 20, &off);
	t = all_text(&d);
	CHECK(!d.reader && !d.scripted, "the whole article page: %d %d", d.reader, d.scripted);
	for (unsigned i = 0; i < sizeof kept / sizeof kept[0]; i++) CHECK(strstr(t, kept[i]), "the whole page has \"%s\"", kept[i]);
	for (unsigned i = 0; i < sizeof gone / sizeof gone[0]; i++) CHECK(strstr(t, gone[i]), "the whole page has \"%s\": %s", gone[i], t);
	CHECK(d.n_images == 5 && image_named(&d, "/pictures/side.png") == 4, "five pictures on the whole page: %d", d.n_images);
	for (int i = 0; i < d.n_images; i++) {
		const char *src = web_str(&d, d.images[i].src);
		CHECK(!strstr(src, "analytics") && !strstr(src, "pixel") && !strstr(src, "counter"), "a tracking picture is listed: %s", src);
	}
	CHECK(!has(&d, "Counter words") && !has(&d, "Tiny words"), "nor is its description shown");
	web_doc_free(&d);
	free(body);
	static const char *const counts[] = { "https://www.google-analytics.com/collect?v=1", "//stats.wp.com/g.gif?x", "/img/PIXEL.GIF",
					      "https://ad.doubleclick.net/x.png", "//www.facebook.com/tr?id=1", "https://FaceBook.com/tr/",
					      "/a/pixel.gif?x=1", "http://user@bat.bing.com:80/action/0", "pixel.gif/../1x1.gif#f" };
	static const char *const shows[] = { "/pictures/brig.png", "https://example.com/pixels/art.gif", "/gifts/pixel.gift.png",
					     "https://example.com/doubleclick.net/x.png", "https://notdoubleclick.net/a.png",
					     "https://www.facebook.com/trending.png", "https://facebook.com.example.net/tr?id=1",
					     "show?u=x://doubleclick.net/", "/go?to=https://stats.wp.com/", "" };
	for (unsigned i = 0; i < sizeof counts / sizeof counts[0]; i++) CHECK(web_tracker(counts[i]), "%s only counts readers", counts[i]);
	for (unsigned i = 0; i < sizeof shows / sizeof shows[0]; i++) CHECK(!web_tracker(shows[i]), "%s is a picture to show", shows[i]);

	/* A page with no such marks: menus, lists of links, the search form
	 * and what is named a side bar or a footer go; the rest stays. */
	body = slurp(pages, "reader-plain.html", &n);
	web_parse(&d, PLAIN, "text/html", body, n, 1 << 20, &ws);
	t = all_text(&d);
	static const char *const kept2[] = { "Notes on rigging", "Tagline words", "The menu of sails", "Body words one", "gaff",
					     "The cutter", "the ketch", "Related rigs", "Section words", "Rig", "Yawl", "spars",
					     "Body words two" };
	static const char *const gone2[] = { "Home words", "Menu words", "Search words", "Cell words", "Next words", "Sidebar words",
					     "Footer words" };
	CHECK(d.reader == 1, "the plain page in the reader view: %d", d.reader);
	for (unsigned i = 0; i < sizeof kept2 / sizeof kept2[0]; i++) CHECK(strstr(t, kept2[i]), "reader view keeps \"%s\": %s", kept2[i], t);
	for (unsigned i = 0; i < sizeof gone2 / sizeof gone2[0]; i++) CHECK(!strstr(t, gone2[i]), "reader view leaves out \"%s\": %s", gone2[i], t);
	CHECK(d.n_images == 1 && !strcmp(web_str(&d, d.images[0].alt), "Plate one"), "the plate and not the side bar's picture: %d", d.n_images);
	int controls = 0, tables = 0;
	for (int i = 0; i < d.n_items; i++) {
		controls += d.items[i].kind == WI_CONTROL;
		tables += d.items[i].kind == WI_TABLE ? 1 : d.items[i].kind == WI_TABLE_END ? -1 : 0;
	}
	CHECK(!controls && !tables, "no field of the search form is left, and the tables have their ends: %d %d", controls, tables);
	for (int width = 520; width >= 120; width -= 200) {
		web_layout(&l, &d, width);
		check_layout(&l, &d, width, "reader-plain.html");
	}
	web_doc_free(&d);
	web_parse(&d, PLAIN, "text/html", body, n, 1 << 20, &off);
	t = all_text(&d);
	for (unsigned i = 0; i < sizeof gone2 / sizeof gone2[0]; i++) CHECK(strstr(t, gone2[i]), "the whole page has \"%s\"", gone2[i]);
	CHECK(d.n_images == 2 && !d.reader, "both pictures on the whole page");
	web_doc_free(&d);
	free(body);

	/* A page that is all links: the view would leave a heading, so the
	 * whole page is given, and marked so. */
	body = slurp(pages, "reader-links.html", &n);
	web_parse(&d, "http://club.test/links.html", "text/html", body, n, 1 << 20, &off);
	char *whole = strdup(all_text(&d));
	int items = d.n_items;
	web_doc_free(&d);
	web_parse(&d, "http://club.test/links.html", "text/html", body, n, 1 << 20, &ws);
	CHECK(d.reader == 2 && d.n_items == items && !strcmp(all_text(&d), whole) && strstr(whole, "Tide tables") && strstr(whole, "Signals"),
	      "a page of links falls back to all of it: %d, %s", d.reader, all_text(&d));
	web_doc_free(&d);
	free(whole);
	free(body);
	/* so does a main part that is nearly empty, and one inside a menu */
	static const char thin[] = "<nav><p>A long menu of words that are not links, to be more than the little there is in the main "
				   "part of this page, which a script was to fill in when it ran.</p></nav><main><p>Loading</p></main>"
				   "<p>And more words after it, so that the page is not short: one, two, three, four, five, six, seven, "
				   "eight, nine, ten, eleven, twelve, thirteen, fourteen, fifteen, sixteen, seventeen, eighteen, nineteen, "
				   "twenty, and on to thirty, forty, fifty, sixty, seventy, eighty, ninety and a hundred.</p>";
	web_parse(&d, "http://example.test/thin", "text/html", thin, sizeof thin - 1, 1 << 20, &ws);
	CHECK(d.reader == 1 && has(&d, "And more words") && has(&d, "Loading") && !has(&d, "A long menu"),
	      "a thin main part: the page without its menu instead: %d, %s", d.reader, all_text(&d));
	web_doc_free(&d);
	static const char aside[] = "<aside><article>A teaser in the side bar</article></aside><div><p>The page's own words.</p></div>";
	web_parse(&d, "http://example.test/aside", "text/html", aside, sizeof aside - 1, 1 << 20, &ws);
	CHECK(d.reader == 2 && has(&d, "own words") && has(&d, "teaser"), "an article in a side bar is no main part: %d, %s", d.reader, all_text(&d));
	web_doc_free(&d);
	/* The view is never empty while the page has something. A frame that
	 * is left out is not counted as text, pictures and fields are, so
	 * only the empty view itself tells: in a menu, beside an empty main
	 * part, and in a side bar by its name. */
	static const struct { const char *page; int reader; } empties[] = {
		{ "<nav><iframe src=/map.html></iframe></nav>", 2 },
		{ "<main></main><iframe src=/map.html></iframe>", 1 },
		{ "<div id=sidebar><iframe src=/map.html></iframe></div>", 2 },
		{ "<main><nav><iframe src=/map.html></iframe></nav></main>", 2 },
		{ "<nav><hr><br></nav><aside><iframe src=/map.html></iframe></aside><hr>", 2 },
	};
	for (unsigned i = 0; i < sizeof empties / sizeof empties[0]; i++) {
		web_parse(&d, "http://example.test/empty", "text/html", empties[i].page, strlen(empties[i].page), 1 << 20, &ws);
		it = item_with(&d, "[Frame]");
		CHECK(d.reader == empties[i].reader && it && it->link >= 0 && !strcmp(web_str(&d, d.links[it->link]), "/map.html"),
		      "a view with nothing in it falls back: %d, \"%s\" from %s", d.reader, all_text(&d), empties[i].page);
		web_doc_free(&d);
	}
	/* a page with nothing at all is its own view, read once */
	static const char *const nothing[] = { "", "<html><body></body></html>", "<main></main>", "<div id=app></div>" };
	for (unsigned i = 0; i < sizeof nothing / sizeof nothing[0]; i++) {
		web_parse(&d, "http://example.test/nothing", "text/html", nothing[i], strlen(nothing[i]), 1 << 20, &ws);
		CHECK(d.reader == 1 && !d.n_items, "an empty page is no failure of the view: %d, %s", d.reader, nothing[i]);
		web_doc_free(&d);
	}
	/* a short page with nothing to leave out is its own reader view */
	static const char brief[] = "<h1>Brief</h1><p>Only this.</p>";
	web_parse(&d, "http://example.test/brief", "text/html", brief, sizeof brief - 1, 1 << 20, &ws);
	CHECK(d.reader == 1 && has(&d, "Only this"), "a short page: %d", d.reader);
	web_doc_free(&d);
	/* Expedition's own pages and plain text are not read so */
	web_parse(&d, "about:home", "text/html", thin, sizeof thin - 1, 1 << 20, &ws);
	CHECK(!d.reader && has(&d, "A long menu"), "about: pages are shown whole");
	web_doc_free(&d);
	web_parse(&d, "http://example.test/a.txt", "text/plain", thin, sizeof thin - 1, 1 << 20, &ws);
	CHECK(!d.reader && d.kind == 2, "plain text has no reader view");
	web_doc_free(&d);

	/* A page built by scripts: its <noscript> is shown, under a notice
	 * with a link to FrogFind's reader for the page. */
	body = slurp(pages, "reader-script.html", &n);
	for (int reader = 0; reader < 2; reader++) {
		web_parse(&d, "https://app.example.org/harbour?tab=1#top", "text/html", body, n, 1 << 20, reader ? &ws : &off);
		t = all_text(&d);
		CHECK(d.scripted && !strncmp(t, "This page seems to be built by scripts", 38) && strstr(t, "|Read this page through FrogFind|") &&
		      strstr(t, "someone else's service, and it sees this page's address") && strstr(t, "You need to enable JavaScript to run this app."),
		      "the notice, then the page's <noscript>: %s", t);
		it = item_with(&d, "Read this page through FrogFind");
		CHECK(it && it->link >= 0 && !strcmp(web_str(&d, d.links[it->link]), APP_READ),
		      "the notice's link: %s", it && it->link >= 0 ? web_str(&d, d.links[it->link]) : "(none)");
		it = item_with(&d, "You need to enable");
		CHECK(it && it->link < 0 && it->ink == C_BLACK, "<noscript> is ordinary text");
		web_layout(&l, &d, 300);
		check_layout(&l, &d, 300, "reader-script.html");
		web_doc_free(&d);
	}
	/* not for a file or a page of the local network, which FrogFind
	 * cannot fetch, nor for FrogFind */
	static const char *const unread[] = { "file:///home/me/app.html", "http://192.168.1.1/admin?session=42", "http://localhost:631/",
					      "http://intranet/wiki", "https://printer.local/", "http://app.test/", "http://[::1]/" };
	for (unsigned i = 0; i < sizeof unread / sizeof unread[0]; i++) {
		web_parse(&d, unread[i], "text/html", body, n, 1 << 20, &off);
		CHECK(!d.scripted && has(&d, "You need to enable") && !has(&d, "FrogFind"), "no notice on %s", unread[i]);
		web_doc_free(&d);
	}
	web_parse(&d, "http://www.frogfind.com/app", "text/html", body, n, 1 << 20, &off);
	CHECK(!d.scripted, "no notice on FrogFind's own pages");
	web_doc_free(&d);
	free(body);
	/* Google Tag Manager's lines for a reader without scripts, as it gives them out */
#define GTM "<noscript><iframe src=\"https://www.googletagmanager.com/ns.html?id=GTM-AB12\" height=\"0\" width=\"0\" " \
	    "style=\"display:none;visibility:hidden\"></iframe></noscript>"
	static const struct { const char *page; int scripted; } cases[] = {
		{ "<div id=app></div><script src=a.js></script>", 1 },
		{ "<div id=app>Loading...</div><script>var a = '<p>not text</p>';</script>", 1 },
		{ "<h1>JavaScript is not available.</h1><p>Please enable JavaScript or switch to a supported browser to continue.</p>"
		  "<script src=a.js></script>", 1 },
		{ "<noscript><h1>Sorry</h1><p>This site does not work without scripts.</p></noscript><div id=root></div>", 1 },
		/* short answers that are pages of their own, with a script that counts readers */
		{ "<p>Thank you. Your message was sent.</p><script src=count.js></script>", 0 },
		{ "<h1>404 Not Found</h1><script src=count.js></script>", 0 },
		{ "<p>Moved <a href=/new>here</a></p><script src=count.js></script>", 0 },
		{ "<img src=only.png alt=One><script src=count.js></script>", 0 },
		{ "<frameset><frame src=a.html><frame src=b.html></frameset><script src=count.js></script>", 0 },
		/* and pages about scripts that have none */
		{ "<h1>JavaScript basics</h1><p>You need a text editor to write JavaScript.</p>", 0 },
		{ "<p>How do I enable dark mode? I write JavaScript all day.</p>", 0 },
		{ "<h1>JavaScript is not available.</h1><p>Please enable JavaScript or switch to a supported browser to continue.</p>", 0 },
		{ "<p>Hello.</p>", 0 },
		{ "", 0 },
		{ "<p>Hello.</p><img src=a.png alt=A><img src=b.png alt=B><script src=a.js></script>", 0 },
		{ "<form action=/in>Name <input name=n></form><script src=a.js></script>", 0 },
		{ "<p>A short page of its own words, which says all it has to say in a line or two and needs nothing more.</p><script src=a.js></script>", 0 },
		{ "<p>JavaScript is a language for scripts in pages.</p>", 0 },
		/* What a tag manager leaves in <noscript> for readers without
		 * scripts is a frame or a picture that nobody is to see: it
		 * is no word of the page's, and a short answer with it is
		 * still a page of its own. */
		{ "<p>Thank you. Your message was sent.</p><script>(function(w,d,s,l,i){w[l]=w[l]||[];})(window,document,'script','dataLayer','GTM-AB12');</script>" GTM, 0 },
		{ "<h1>Thanks</h1><p>Your message was sent. <a href=/>Back to the start</a></p><script src=gtm.js></script>" GTM, 0 },
		{ "<h1>404 Not Found</h1>" GTM, 0 },
		{ "<p>Thank you. Your message was sent.</p><script src=fb.js></script><noscript><img height=\"1\" width=\"1\" "
		  "style=\"display:none\" src=\"https://www.facebook.com/tr?id=1&ev=PageView&noscript=1\"/></noscript>", 0 },
		/* the same from a service the tables do not know: hidden, or of no size */
		{ "<p>Thank you. Your message was sent.</p><script src=t.js></script><noscript><iframe src=\"https://tags.example.net/ns.html\" "
		  "height=\"0\" width=\"0\" style=\"display:none;visibility:hidden\"></iframe></noscript>", 0 },
		{ "<p>Thank you. Your message was sent.</p><script src=t.js></script><noscript><iframe src=\"https://tags.example.net/ns.html\" "
		  "height=0 width=0></iframe></noscript>", 0 },
		{ "<p>Thank you. Your message was sent.</p><script src=t.js></script><noscript><iframe hidden src=\"https://tags.example.net/ns.html\">"
		  "</iframe></noscript>", 0 },
		/* a frame for readers without scripts is a way on, not a page to be built */
		{ "<p>Thank you. Your message was sent.</p><script src=t.js></script><noscript><iframe src=/plain.html></iframe></noscript>", 0 },
		/* but a page that scripts were to build is one with the tag manager too */
		{ "<div id=app></div><script src=a.js></script>" GTM, 1 },
		{ GTM "<div id=root></div><noscript>You need to enable JavaScript to run this app.</noscript><script src=a.js></script>", 1 },
		/* A script beside ordinary sentences that name JavaScript and,
		 * somewhere else, a word such as need or enable: a page about
		 * scripts, not one that asks for them. */
		{ "<h1>JavaScript basics</h1><p>You need a text editor to write JavaScript.</p><script src=count.js></script>", 0 },
		{ "<p>How do I enable dark mode? I write JavaScript all day.</p><script src=count.js></script>", 0 },
		{ "<h1>Need help?</h1><p>Our JavaScript course starts in May.</p><script src=count.js></script>", 0 },
		{ "<p>JavaScript basics you need to know before the course.</p><script src=count.js></script>", 0 },
		{ "<p>Cookies are disabled in this example. The JavaScript below reads none.</p><script src=count.js></script>", 0 },
		/* and the ways pages do ask */
		{ "<p>This app requires JavaScript.</p><script src=a.js></script>", 1 },
		{ "<p>JavaScript must be enabled to view this page.</p><script src=a.js></script>", 1 },
		{ "<p>We're sorry but shop doesn't work properly without JavaScript enabled. Please enable it to continue.</p><script src=a.js></script>", 1 },
		{ "<p>It looks like you have JavaScript disabled, or your browser does not know it.</p><script src=a.js></script>", 1 },
		{ "<p>Please enable cookies and JavaScript to go on to the shop.</p><script src=a.js></script>", 1 },
		{ "<p>Please turn on JavaScript and load the page again to see the map.</p><script src=a.js></script>", 1 },
		{ "<p>Try enabling JavaScript in the settings of your browser.</p><script src=a.js></script>", 1 },
		{ "<p>JavaScript is unavailable in this browser, so the map cannot be drawn.</p><script src=a.js></script>", 1 },
		{ "<p>JavaScript seems to be switched off. The map needs it.</p><script src=a.js></script>", 1 },
	};
	/* The words themselves, as docs/expedition.md lists them ("Pages
	 * built by scripts"): each one asks, before or after the name. A
	 * word added here or there belongs in both. */
	static const char *const before[] = { "enable", "enabling", "require", "need", "turn on", "switch on", "activate", "without" };
	static const char *const after[] = { "disabled", "enabled", "required", "needed", "not available", "unavailable", "turned off", "switched off" };
	char says[120];
	for (unsigned i = 0; i < sizeof before / sizeof before[0]; i++) {
		snprintf(says, sizeof says, "this page will %s javascript here", before[i]);
		CHECK(web_wants_scripts(says), "asks for scripts: %s", says);
		snprintf(says, sizeof says, "javascript, they say. %s it is", before[i]);
		CHECK(!web_wants_scripts(says), "the word after the name, in another sentence, does not: %s", says);
	}
	for (unsigned i = 0; i < sizeof after / sizeof after[0]; i++) {
		snprintf(says, sizeof says, "javascript is %s here", after[i]);
		CHECK(web_wants_scripts(says), "asks for scripts: %s", says);
		snprintf(says, sizeof says, "%s is the door. javascript is a language", after[i]);
		CHECK(!web_wants_scripts(says), "the word before the name, in another sentence, does not: %s", says);
	}
	CHECK(!web_wants_scripts("javascript is a language for scripts in pages"), "the name alone asks for nothing");
	for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		web_parse(&d, "https://example.org/", "text/html", cases[i].page, strlen(cases[i].page), 1 << 20, &off);
		CHECK(d.scripted == cases[i].scripted, "built by scripts or not: %s", cases[i].page);
		web_doc_free(&d);
	}
	/* A frame that only counts readers, or that nobody is to see, is no
	 * way on either: no "[Frame]" for it, in <noscript> or out of it.
	 * One that shows something keeps its link. */
	static const char frames[] = "<p>Tide tables for the week.</p>" GTM
				     "<iframe src=\"https://www.googletagmanager.com/ns.html?id=GTM-AB12\"></iframe>"
				     "<iframe src=/unseen.html style=\"display:none\"></iframe><iframe src=/nosize.html width=0 height=0></iframe>"
				     "<iframe src=/hidden.html hidden></iframe><iframe src=/map.html width=300 height=200></iframe>"
				     "<noscript><iframe src=/plain.html></iframe></noscript>";
	web_parse(&d, "https://example.org/", "text/html", frames, sizeof frames - 1, 1 << 20, &off);
	t = all_text(&d);
	CHECK(d.n_links == 2 && !strcmp(web_str(&d, d.links[0]), "/map.html") && !strcmp(web_str(&d, d.links[1]), "/plain.html") &&
	      !strcmp(t, "Tide tables for the week.|[Frame]|[Frame]|"), "only frames with something to see are offered: %d, %s", d.n_links, t);
	web_doc_free(&d);
	static const char frameset[] = "<frameset><frame src=menu.html><frame src=\"//stats.wp.com/frame.html\"></frameset>";
	web_parse(&d, "https://example.org/", "text/html", frameset, sizeof frameset - 1, 1 << 20, &off);
	CHECK(d.n_links == 1 && !strcmp(web_str(&d, d.links[0]), "menu.html"), "nor is a counting frame of a frameset: %d", d.n_links);
	web_doc_free(&d);
#undef GTM
	char out[WEB_URL_MAX], tiny[40];
	CHECK(!web_frogfind("http://a.example.com/b c?d=e&f#g", out, sizeof out) &&
	      !strcmp(out, "http://frogfind.com/read?a=http%3A%2F%2Fa.example.com%2Fb%20c%3Fd%3De%26f"), "FrogFind's reader: %s", out);
	/* a page that came over TLS is asked for over TLS, so that its address is not read on the way */
	CHECK(!web_frogfind("https://a.example.com/100%?q=\xc3\xa9", out, sizeof out) &&
	      !strcmp(out, "https://frogfind.com/read?a=https%3A%2F%2Fa.example.com%2F100%25%3Fq%3D%C3%A9"), "FrogFind's reader over TLS: %s", out);
	/* a name and password in the address are not FrogFind's to know */
	CHECK(!web_frogfind("https://user:secret@example.com/private?token=abc", out, sizeof out) &&
	      !strcmp(out, "https://frogfind.com/read?a=https%3A%2F%2Fexample.com%2Fprivate%3Ftoken%3Dabc"), "without the name and password: %s", out);
	CHECK(!web_frogfind("http://me@example.com:8080/a@b", out, sizeof out) &&
	      !strcmp(out, "http://frogfind.com/read?a=http%3A%2F%2Fexample.com%3A8080%2Fa%40b"), "an @ in the path stays: %s", out);
	CHECK(web_frogfind("file:///a", out, sizeof out) && web_frogfind("about:home", out, sizeof out) &&
	      web_frogfind("http://frogfind.com/?q=x", out, sizeof out) && web_frogfind("https://www.frogfind.com/read?a=x", out, sizeof out) &&
	      web_frogfind("http://a.example.com/a-long-address", tiny, sizeof tiny),
	      "no reader for files, Expedition's pages, FrogFind or an address that does not fit");
	CHECK(!web_frogfind("http://frogfind.com.evil.example.net/", out, sizeof out) && !web_frogfind("http://frogfind.com@evil.example.net/", out, sizeof out) &&
	      !strcmp(out, "http://frogfind.com/read?a=http%3A%2F%2Fevil.example.net%2F"), "a host that only looks like FrogFind's: %s", out);
	static const char *const local[] = { "http://192.168.1.1/admin?session=42", "http://localhost:631/", "http://intranet/wiki",
					     "https://nas.local/", "http://[fe80::1]/", "http://user:pw@10.0.0.2/", "http://dev.test/",
					     "http://router.lan./", "http://box.home.arpa/", "http://127.0.0.1:8000/", "http://x.internal/y" };
	for (unsigned i = 0; i < sizeof local / sizeof local[0]; i++)
		CHECK(web_frogfind(local[i], out, sizeof out), "FrogFind is not told of %s", local[i]);

	/* Pictures off: listed, and waiting for a click. */
	WebStyles nopics = { .width = 600, .max = 1 << 20, .no_pics = 1 };
	body = slurp(pages, "basic.html", &n);
	web_parse(&d, "http://example.test/dir/page.html", "text/html", body, n, 1 << 20, &nopics);
	CHECK(d.n_images == 2 && d.images[0].state == WIMG_OFF && d.images[1].state == WIMG_BAD, "pictures off: %d %d", d.images[0].state, d.images[1].state);
	web_doc_free(&d);
	free(body);

	/* Which addresses are one site. */
	static const struct { const char *a, *b; int same; } sites[] = {
		{ "https://www.example.com/a", "http://img.example.com:8080/b.png", 1 },
		{ "https://example.com/", "https://example.org/", 0 },
		{ "https://example.com/", "https://notexample.com/", 0 },
		{ "https://news.example.co.uk/", "https://static.example.co.uk/x", 1 },
		{ "https://one.co.uk/", "https://two.co.uk/", 0 },
		{ "https://a.example.com.au/", "https://b.other.com.au/", 0 },
		{ "https://a.example.com.au/", "https://example.com.au/", 1 },
		{ "https://t.co/x", "https://a.co/x", 0 },
		{ "http://192.168.1.10/", "http://192.168.1.11/", 0 },
		{ "http://192.168.1.10/", "http://192.168.1.10:8080/x", 1 },
		{ "http://[::1]:80/", "http://[::1]/x", 1 },
		{ "http://localhost/", "http://localhost:8000/", 1 },
		{ "https://user@example.com/", "https://EXAMPLE.com./", 1 },
		{ "https://example.com/", "https://example.com.evil.test/", 0 },
		{ "https://example.com@evil.test/", "https://example.com/", 0 },
		/* under names that many register sites under */
		{ "https://alice.or.jp/", "https://bob.or.jp/", 0 },
		{ "https://img.alice.or.jp/", "https://alice.or.jp/", 1 },
		{ "https://a.me.uk/", "https://b.me.uk/", 0 },
		{ "https://x.id.au/", "https://y.id.au/", 0 },
		{ "https://one.sch.uk/", "https://two.sch.uk/", 0 },
		{ "https://a.github.io/", "https://b.github.io/", 0 },
		{ "https://www.a.github.io/", "https://a.github.io/x", 1 },
		{ "https://github.io/", "https://a.github.io/", 0 },
		{ "https://a.blogspot.com/", "https://b.blogspot.com/", 0 },
		{ "https://a.s3.amazonaws.com/", "https://b.s3.amazonaws.com/", 0 },
		{ "https://a.s3.amazonaws.com/", "https://a.s3.amazonaws.com/x.png", 1 },
		{ "https://one.pages.dev/", "https://two.pages.dev/", 0 },
		{ "https://www.example.com/", "https://or.example.com/", 1 },
		{ "file:///a/b.html", "https://example.com/", 0 },
		{ "file:///a/b.html", "file:///a/c.png", 0 },
		{ "about:home", "about:home", 0 },
	};
	for (unsigned i = 0; i < sizeof sites / sizeof sites[0]; i++)
		CHECK(web_same_site(sites[i].a, sites[i].b) == sites[i].same && web_same_site(sites[i].b, sites[i].a) == sites[i].same,
		      "%s and %s: %s", sites[i].a, sites[i].b, sites[i].same ? "one site" : "two sites");

	/* Pages cut short or damaged, read for the reader view with pictures
	 * off, must be as safe as any. */
	static const char *const names[] = { "reader-article.html", "reader-plain.html", "reader-script.html", "reader-links.html", "table.html",
					     "broken.html" };
	WebStyles both = { .width = 400, .max = 1 << 20, .reader = 1, .no_pics = 1 };
	WebMarks m = { -1, -1, -1, 0, 0, 0 };
	Surface s;
	surface_init(&s, pix, 300, 200, SW);
	unsigned seed = 4242;
	for (unsigned f = 0; f < sizeof names / sizeof names[0]; f++) {
		body = slurp(pages, names[f], &n);
		for (size_t cut = 0; cut <= n; cut += 13) {
			char *part = malloc(cut + 1);
			memcpy(part, body, cut);
			web_parse(&d, "http://example.test/", "text/html", part, cut, 1 << 20, &both);
			web_layout(&l, &d, 300);
			check_layout(&l, &d, 300, "a page cut short, in the reader view");
			web_layout_draw(&l, &d, &s, 0, 0, rect_make(0, 0, 300, 200), &m);
			web_doc_free(&d);
			free(part);
		}
		for (int round = 0; round < 200; round++) {
			char *mut = malloc(n + 1);
			memcpy(mut, body, n);
			for (int k = 0; k < 10; k++) {
				seed = seed * 1103515245 + 12345;
				size_t at = (seed >> 8) % n;
				seed = seed * 1103515245 + 12345;
				mut[at] = (char)("<>&\"'=/ \0\xff#;-!a"[(seed >> 8) % 16]);
			}
			web_parse(&d, "http://example.test/", "text/html", mut, n, round & 2 ? 20000 : 1 << 20, &both);
			web_layout(&l, &d, 104 + round);
			check_layout(&l, &d, 104 + round, "a damaged page, in the reader view");
			web_layout_draw(&l, &d, &s, 0, -(round * 5), rect_make(0, 0, 300, 200), &m);
			web_doc_free(&d);
			free(mut);
		}
		free(body);
	}
	web_layout_free(&l);
}

/* Two paragraphs' worth of a page's own words, in the pages below. */
#define PARA "<p>The harbour was quiet when the ferry came in, and the men on the quay watched it without much interest. " \
	     "It had been a long winter and the boats had stayed in.</p>"
#define STORY PARA PARA PARA

static void read_page(WebDoc *d, const char *page, int reader)
{
	WebStyles ws = { .width = 600, .max = 1 << 20, .reader = reader };
	web_parse(d, "https://example.org/page", "text/html", page, strlen(page), 1 << 20, &ws);
}

/* What the reader view must not get wrong: pages where a mark or a name
 * misleads it, titles, forms and links that reach into the main part,
 * and the page's colours. */
static void test_reader_rules(const char *pages)
{
	size_t n;
	WebDoc d, whole;
	WebLayout l = { 0 };
	char url[WEB_URL_MAX], *post = NULL;

	/* <article> around each teaser or comment is no main part: the text is in none. */
	static const char teasers[] =
		"<div class=essay><h1>Essay title</h1>" STORY "</div><div class=more><h2>You may also like</h2>"
		"<article><h3><a href=/a>Card one</a></h3><p>Teaser words one, which run on for a sentence or two.</p></article>"
		"<article><h3><a href=/b>Card two</a></h3><p>Teaser words two, which run on for a sentence or two.</p></article></div>";
	read_page(&d, teasers, 1);
	CHECK(d.reader == 1 && d.read_as == 1 && has(&d, "Essay title") && has(&d, "harbour"), "teasers in <article> do not hide the essay: %d %d, %s",
	      d.reader, d.read_as, all_text(&d));
	web_doc_free(&d);
	static const char comments[] =
		"<div id=post-7 class='post type-post category-navigation tag-newsletter'><h2>Post title</h2>" PARA "</div><ol>"
		"<li><article class=comment-body><b>Mara</b> says: Comment words one. " PARA PARA "</article>"
		"<li><article class=comment-body><b>Jon</b> says: Comment words two. " PARA PARA "</article></ol>"
		"<div id=sidebar><p>Sidebar words</p></div>";
	read_page(&d, comments, 1);
	CHECK(d.reader == 1 && has(&d, "Post title") && has(&d, "Comment words two") && !has(&d, "Sidebar words"),
	      "comments in <article> do not hide the post: %s", all_text(&d));
	web_doc_free(&d);
	/* One <article> that holds less than the text beside it is none either. */
	static const char beside[] =
		"<div>" STORY "</div><article><p>Teaser words: a piece of some length, more than two hundred characters of it, so that the "
		"view does not fall back for the piece being short: one two three four five six seven eight nine ten eleven twelve "
		"thirteen fourteen fifteen sixteen.</p></article><footer>Footer words</footer>";
	read_page(&d, beside, 1);
	CHECK(d.reader == 1 && d.read_as == 1 && has(&d, "harbour") && has(&d, "Teaser words") && !has(&d, "Footer words"),
	      "an <article> smaller than the text beside it: %d, %s", d.read_as, all_text(&d));
	web_doc_free(&d);
	/* but a menu of links beside the main part does not count against it */
	static const char menu[] =
		"<div><a href=1>A long list of links that is no text of the page</a> <a href=2>and goes on for as long as the story does</a> "
		"<a href=3>with one link after another to other pages of the site</a> <a href=4>and more of them than a reader would want "
		"to see before the story that the page is there for begins at last</a></div><article><h1>Story</h1>" PARA PARA "</article>";
	read_page(&d, menu, 1);
	CHECK(d.reader == 1 && d.read_as == 2 && has(&d, "harbour") && !has(&d, "A long list") && !d.n_links,
	      "links beside the main part: %d, %d links, %s", d.read_as, d.n_links, all_text(&d));
	web_doc_free(&d);
	/* <main> is the main part where there is one, and an <article> outside it is not. */
	static const char both[] = "<article>Teaser words outside</article><main><h1>Main title</h1>" STORY "</main>";
	read_page(&d, both, 1);
	CHECK(d.reader == 1 && d.read_as == 2 && has(&d, "Main title") && !has(&d, "Teaser words"), "<main> and an <article> outside it: %s", all_text(&d));
	web_doc_free(&d);
	/* Elements and attributes that only look like the mark of a main part. */
	static const char looks[] = "<main-nav>Custom words</main-nav><div data-role=main>Data words</div><nav>Menu words</nav>" STORY;
	read_page(&d, looks, 1);
	CHECK(d.reader == 1 && d.read_as == 1 && has(&d, "Custom words") && has(&d, "harbour") && !has(&d, "Menu words"),
	      "<main-nav> and data-role=main mark no main part: %d, %s", d.read_as, all_text(&d));
	web_doc_free(&d);

	/* A name with a topic in it that is the text's own, inside the main part. */
	static const char recipe[] =
		"<main><article class='post type-post category-cookies'><h1>Brown butter cookies</h1>" STORY
		"<div id=recipe class='cookie-recipe recipe-card'><h3>Ingredients</h3><ul><li>225 g butter<li>300 g flour</ul>"
		"<h3>Method</h3><ol><li>Brown the butter.<li>Bake for 12 minutes.</ol></div>"
		"<div class=cookie-notice>Cookie words</div><div class='sharedaddy sd-sharing-enabled'>Share words</div></article></main>";
	read_page(&d, recipe, 1);
	CHECK(d.reader == 1 && has(&d, "225 g butter") && has(&d, "Bake for 12 minutes") && !has(&d, "Cookie words") && !has(&d, "Share words"),
	      "a recipe card named for cookies stays: %s", all_text(&d));
	web_doc_free(&d);
	/* An id made from a section's title. */
	static const char sections[] =
		"<div class=body><h1>Guide</h1>" STORY "<div class=section id=cookies><h2>Cookies</h2><p>Section words one.</p></div>"
		"<div id=related-work class='section level2'><h2>Related work</h2><p>Section words two.</p></div>"
		"<div id=footer><p>Footer words</p></div></div>";
	read_page(&d, sections, 1);
	CHECK(d.reader == 1 && has(&d, "Section words one") && has(&d, "Section words two") && !has(&d, "Footer words"),
	      "sections with ids made from their titles stay: %s", all_text(&d));
	web_doc_free(&d);
	/* A frame around the whole page whose name speaks of the side bar: it
	 * is let be, and the side bar in it still goes. */
	static const char frame[] =
		"<div class='container sidebar-left'><div class=bs-sidebar><p>Sidebar words</p></div>"
		"<div class=col><h1>Install</h1>" STORY "</div></div><div class=footer-fixed>Footer words</div>";
	read_page(&d, frame, 1);
	CHECK(d.reader == 1 && d.read_as == 1 && has(&d, "Install") && has(&d, "harbour") && !has(&d, "Sidebar words") && !has(&d, "Footer words"),
	      "a frame named for its side bar: %d, %s", d.reader, all_text(&d));
	web_doc_free(&d);
	/* the same inside a main part, and left open at the end of the page */
	static const char named[] = "<nav>Menu words</nav><main><div class=sponsored-content><h1>Title</h1>" STORY "<p>End words.";
	read_page(&d, named, 1);
	CHECK(d.reader == 1 && d.read_as == 2 && has(&d, "End words") && !has(&d, "Menu words"), "a main part in a misnamed element: %d %d, %s",
	      d.reader, d.read_as, all_text(&d));
	web_doc_free(&d);
	/* A real side bar with more words than the text, but most of them links, still goes. */
	static const char sidebar[] =
		"<div class=post><h1>Short post</h1>" PARA PARA "</div><div class=sidebar><h3>Archives</h3>"
		"<ul><li><a href=1>A long title of an older post in the archives of the site</a><li><a href=2>Another long title of a post "
		"that was written some years ago</a><li><a href=3>And a third one, as long as the others, about nothing much</a>"
		"<li><a href=4>The fourth and last of them, to make the side bar the longer part</a></ul><p>Sidebar words.</p></div>";
	read_page(&d, sidebar, 1);
	CHECK(d.reader == 1 && has(&d, "Short post") && !has(&d, "Sidebar words") && !has(&d, "Archives"), "a long side bar of links goes: %s", all_text(&d));
	web_doc_free(&d);

	/* Titles: the headings of a header, the first heading of what is
	 * named as furniture, a linked title over a line of links, and a
	 * headline that is the page's <title>. */
	static const char titles[] =
		"<title>Why will my diesel not start in the cold? | Harbour talk</title>"
		"<header><h1><a href=/>Site name</a></h1><p>Tagline words</p><nav><h2>Menu heading</h2></nav></header>"
		"<div class=page-banner><h1>Rope work</h1><p>Banner words</p><h2>Banner second</h2></div>"
		"<div class=post><header class=post-header><h2>Post title</h2><p>Byline words</p></header>"
		"<div class=post-head><h3><a href=/log>On keeping a proper ship's log at sea</a></h3><small>by <a href=/t>Tom</a> in "
		"<a href=/c/logs>Logs</a>, <a href=/c/boats>Boats</a> | <a href=#c>2 Comments</a></small></div>" STORY "</div>"
		"<table><tr><td><a href=item>Why will my diesel not start in the cold?</a><tr><td>120 points by <a href=u>joe</a> "
		"<a href=i>5 hours ago</a> | <a href=h>hide</a> | <a href=p>past</a> | <a href=f>favorite</a></table>"
		"<ul><li><a href=1>Menu one</a><li><a href=2>Menu two</a><li><a href=3>Menu three</a></ul>";
	read_page(&d, titles, 1);
	const char *t = all_text(&d);
	static const char *const kept[] = { "Site name", "Rope work", "Post title", "On keeping a proper", "2 Comments", "harbour",
					    "Why will my diesel", "5 hours ago" };
	static const char *const gone[] = { "Tagline words", "Menu heading", "Banner words", "Banner second", "Byline words", "Menu one" };
	CHECK(d.reader == 1, "the page of titles in the reader view: %d", d.reader);
	for (unsigned i = 0; i < sizeof kept / sizeof kept[0]; i++) CHECK(strstr(t, kept[i]), "reader view keeps the title \"%s\": %s", kept[i], t);
	for (unsigned i = 0; i < sizeof gone / sizeof gone[0]; i++) CHECK(!strstr(t, gone[i]), "reader view leaves out \"%s\": %s", gone[i], t);
	const WebItem *it = item_with(&d, "Site name");
	CHECK(it && it->link >= 0 && it->style & WS_BIG, "a heading kept from a header is a heading, with its link");
	web_layout(&l, &d, 400);
	check_layout(&l, &d, 400, "titles");
	/* each on a line of its own */
	int y = -1, lines = 0;
	for (int i = 0; i < l.n_frags; i++) {
		const WebItem *fi = &d.items[l.frags[i].item];
		if (fi->kind == WI_TEXT && fi->style & WS_BIG && l.frags[i].y != y) lines++, y = l.frags[i].y;
	}
	CHECK(lines >= 3, "the kept headings stand on lines of their own: %d", lines);
	web_doc_free(&d);

	/* A view that would be empty, though no text was left out. */
	static const char fields[] = "<title>Sign in</title><nav><form action=/in><input name=u><input type=password name=p>"
				     "<input type=submit value=Go></form></nav>";
	read_page(&d, fields, 1);
	CHECK(d.reader == 2 && d.n_controls == 3 && d.n_items >= 3, "a page of fields only is shown whole: %d, %d items", d.reader, d.n_items);
	web_doc_free(&d);

	/* A form around the whole page, as ASP.NET writes it: the fields in
	 * the main part are the form's, and its hidden ones are sent. */
	static const char around[] =
		"<form method=post action=/board><input type=hidden name=__VIEWSTATE value=abc><div>Menu words <input name=menu></div>"
		"<main><h1>Notice board</h1>" STORY "<p>Search: <input name=q value=tide> <input type=submit name=go value=Find></p></main>"
		"<input type=hidden name=__EVENT value=x></form>";
	read_page(&d, around, 1);
	int find = -1;
	for (int i = 0; i < d.n_controls; i++)
		if (d.controls[i].type == WC_SUBMIT) find = i;
	CHECK(d.reader == 1 && !has(&d, "Menu words") && d.n_forms == 1 && find >= 0 && d.controls[find].form == 0,
	      "a form around the main part: %d forms, control %d", d.n_forms, find);
	CHECK(find >= 0 && !web_form_submit(&d, 0, find, url, sizeof url, &post) && post && !strcmp(url, "https://example.org/board") &&
	      !strcmp(post, "__VIEWSTATE=abc&q=tide&go=Find&__EVENT=x"), "it is sent with its hidden fields: %s", post ? post : "(none)");
	free(post);
	web_doc_free(&d);
	/* A link around the main part. */
	static const char linked[] = "<a href=/out>Out words</a> <a href=/story><article><h2>Story title</h2>" STORY "</article></a>";
	read_page(&d, linked, 1);
	it = item_with(&d, "harbour");
	CHECK(d.reader == 1 && !has(&d, "Out words") && d.n_links == 1 && it && it->link == 0 && !strcmp(web_str(&d, d.links[0]), "/story"),
	      "a link around the main part: %d links", d.n_links);
	web_doc_free(&d);

	/* The page's colours reach into the main part from outside it. */
	static const char colours[] =
		"<style>.wrap { color: #cc0000 } body { background: #000080 }</style><body text=#ffffff link=#ffff00>"
		"<div class=wrap><p>Out words</p><main><p>Red words. <a href=x>Link words</a></p>" STORY "</main></div>";
	read_page(&d, colours, 1);
	read_page(&whole, colours, 0);
	const WebItem *a = item_with(&d, "Red words"), *b = item_with(&whole, "Red words");
	CHECK(d.reader == 1 && !has(&d, "Out words") && d.bg == whole.bg && d.bg != C_WHITE && a && b && a->ink == b->ink && a->ink != C_BLACK,
	      "the main part in the page's colours: background %d and %d", d.bg, whole.bg);
	a = item_with(&d, "Link words");
	b = item_with(&whole, "Link words");
	CHECK(a && b && a->ink == b->ink && a->ink != C_BLUE, "and its links in the colour <body> gives them");
	web_doc_free(&d);
	web_doc_free(&whole);

	/* How far the view went, and no further when the same page is read again. */
	static const struct { const char *name; int as; } went[] = {
		{ "reader-article.html", 2 }, { "reader-plain.html", 1 }, { "reader-links.html", 0 }
	};
	for (unsigned i = 0; i < sizeof went / sizeof went[0]; i++) {
		char *body = slurp(pages, went[i].name, &n);
		for (int again = 0; again <= 3; again++) {
			WebStyles ws = { .width = 600, .max = 1 << 20, .reader = 1, .read_as = again };
			int want = again && again - 1 < went[i].as ? again - 1 : went[i].as;
			web_parse(&d, ARTICLE, "text/html", body, n, 1 << 20, &ws);
			CHECK(d.read_as == want && d.reader == (want ? 1 : 2), "%s read again from %d: %d, %d", went[i].name, again - 1, d.read_as, d.reader);
			web_doc_free(&d);
		}
		free(body);
	}

	/* A picture that is off has a box of its own look: wider by its heavier frame. */
	static const char pic[] = "<p><img src=a.png alt=Plate></p>";
	WebStyles nopics = { .width = 600, .max = 1 << 20, .no_pics = 1 };
	web_parse(&d, "https://example.org/", "text/html", pic, sizeof pic - 1, 1 << 20, &nopics);
	web_layout(&l, &d, 300);
	int off_w = l.n_frags ? l.frags[0].w : 0;
	CHECK(d.n_images == 1 && d.images[0].state == WIMG_OFF, "a picture that is off");
	d.images[0].state = WIMG_BAD;
	web_layout(&l, &d, 300);
	CHECK(l.n_frags && off_w == l.frags[0].w + 2, "its box is not that of a picture that cannot be shown: %d and %d", off_w, l.n_frags ? l.frags[0].w : 0);
	web_doc_free(&d);
	web_layout_free(&l);
}

/* The view's part: the reader view as a state of the window, FrogFind by
 * a click or a key only, pictures off with one fetched by a click, and
 * which fetches may carry cookies. */
static void test_reading(const char *pages, const char *pics)
{
	size_t n, pn;
	int flags, x = 0, y = 0, i;
	char url[WEB_URL_MAX], prefs[64];
	surface_init(&surf, pix, W, H, SW);
	web_init(&web, 2 << 20);
	web_resize(&web, W, H);
	CHECK(has(&web.doc, "Command-E") && has(&web.doc, "Command-I") && has(&web.doc, "FrogFind"), "the home page tells of reading");
	CHECK(!strcmp(web_status(&web), ""), "nothing in the status line");

	/* The article, whole. Its sheets and pictures: only those of its own
	 * site may be fetched with cookies, and the trackers are not fetched. */
	web_open(&web, ARTICLE);
	flags = web_page(&web, ARTICLE, "text/html", slurp(pages, "reader-article.html", &n), n, 0);
	CHECK(!web.doc.reader && has(&web.doc, "Masthead words"), "the page as it is");
	i = web_next_sheet(&web, url, sizeof url);
	CHECK(i == 0 && !strcmp(url, "https://gazette.test/site.css") && web_wants_cookies(&web, url), "its own sheet, with cookies: %s", url);
	web_sheet(&web, 0, NULL, 0);
	i = web_next_sheet(&web, url, sizeof url);
	CHECK(i == 1 && !strcmp(url, "https://cdn.fonts.test/type.css") && !web_wants_cookies(&web, url), "another site's sheet, without: %s", url);
	web_sheet(&web, 1, NULL, 0);
	static const struct { const char *url; int cookies; } want[] = {
		{ "https://gazette.test/pictures/brig.png", 1 }, { "https://gazette.test/pictures/deck.png", 1 },
		{ "https://img.gazette.test/pictures/chart.png", 1 }, { "https://ads.other.test/banner.png", 0 },
		{ "https://gazette.test/pictures/side.png", 1 },
	};
	for (unsigned k = 0; k < sizeof want / sizeof want[0]; k++) {
		i = web_next_image(&web, url, sizeof url);
		CHECK(i == (int)k && !strcmp(url, want[k].url) && web_wants_cookies(&web, url) == want[k].cookies,
		      "picture %u is %s, %s cookies: %d %s", k, want[k].url, want[k].cookies ? "with" : "without", i, url);
		web_image(&web, i, NULL, 0);
	}
	CHECK(web_next_image(&web, url, sizeof url) < 0, "and no tracking picture after them: %s", url);

	/* Command-E: the page again from the copy in hand, as the reader
	 * view; the address stays the page's own. */
	flags = key(18, DESK_MOD_META);
	CHECK(flags & WEB_REDRAW && !(flags & WEB_GO) && web.styles.reader && web.doc.reader == 1 && !has(&web.doc, "Masthead words") &&
	      has(&web.doc, "First words"), "Command-E: the reader view: %d", web.doc.reader);
	CHECK(!strcmp(web.url, ARTICLE) && !strcmp(web.addr, ARTICLE) && web.hist_n == 2, "the address is the page's own: %s", web.addr);
	CHECK(strstr(web_status(&web), "Reader view") && !web.status[0], "the status line says so: %s", web_status(&web));
	CHECK(web_next_sheet(&web, url, sizeof url) < 0, "the sheets that failed are not asked for again");
	CHECK(web_next_image(&web, url, sizeof url) < 0, "nor the pictures: %s", url);
	web_draw(&web, &surf);
	shot("14-reader");
	/* It stays on for the next page, by a link, */
	CHECK(where(link_named("/glossary/reach"), -1, &x, &y), "a link in the article");
	flags = click(x, y);
	CHECK(flags & WEB_GO && !strcmp(web.req.url, "https://gazette.test/glossary/reach"), "the link: %s", web.req.url);
	CHECK(!strcmp(web_status(&web), web.status) && strstr(web.status, "Opening"), "loading has the status line: %s", web_status(&web));
	web_page(&web, PLAIN, "text/html", slurp(pages, "reader-plain.html", &n), n, 0);
	CHECK(web.doc.reader == 1 && !has(&web.doc, "Menu words") && has(&web.doc, "Body words one") && !strcmp(web.addr, PLAIN),
	      "the next page is in the reader view too");
	web_draw(&web, &surf);
	shot("15-reader-plain");
	/* says when it gives all of a page, */
	web_open(&web, "http://club.test/links.html");
	web_page(&web, "http://club.test/links.html", "text/html", slurp(pages, "reader-links.html", &n), n, 0);
	CHECK(web.doc.reader == 2 && has(&web.doc, "Tide tables") && strstr(web_status(&web), "too little"), "a page of links, whole: %s", web_status(&web));
	web_draw(&web, &surf);
	shot("16-reader-whole");
	/* holds for the page before, */
	flags = key(26, DESK_MOD_META);
	CHECK(!(flags & WEB_GO) && web.doc.reader == 1 && !has(&web.doc, "Menu words") && strstr(web_status(&web), "Command-E"), "Back, in the reader view");
	/* leaves Expedition's own pages alone, */
	web_open(&web, "about:home");
	CHECK(!web.doc.reader && has(&web.doc, "Places that suit") && !strcmp(web_status(&web), ""), "the home page is whole");
	key(26, DESK_MOD_META);
	/* and is turned off by the same key. */
	flags = key(18, DESK_MOD_META);
	CHECK(!web.styles.reader && !web.doc.reader && has(&web.doc, "Menu words") && strstr(web_status(&web), "off"), "Command-E again: %s", web_status(&web));
	/* What was typed in a field stays through the change. */
	web_open(&web, "http://example.test/dir/page.html");
	web_page(&web, "http://example.test/dir/page.html", "text/html; charset=utf-8", slurp(pages, "basic.html", &n), n, 0);
	CHECK(where(-1, 1, &x, &y), "the field");
	click(x, y);
	type("!");
	key(18, DESK_MOD_META);
	CHECK(web.doc.reader && web.doc.n_controls == 8 && !strcmp(web.doc.controls[1].edit, "start!"), "a field keeps what was typed");
	key(18, DESK_MOD_META);
	/* also where the reader view shows fewer fields than the page has */
	static const char two[] = "<form action=/a><input name=top value=one></form><main><h1>Fields</h1>" STORY
				  "<form action=/b><input name=q value=two> <input type=submit value=Go></form></main>";
	web_open(&web, "http://example.com/fields");
	web_page(&web, "http://example.com/fields", "text/html", strdup(two), sizeof two - 1, 0);
	CHECK(web.doc.n_controls == 3 && where(-1, 1, &x, &y), "the second field");
	click(x, y);
	type("!");
	key(18, DESK_MOD_META);
	CHECK(web.doc.reader == 1 && web.doc.n_controls == 2 && !strcmp(web.doc.controls[0].edit, "two!"), "the field of the main part keeps what was typed: %s",
	      web.doc.n_controls ? web.doc.controls[0].edit : "");
	key(18, DESK_MOD_META);
	CHECK(web.doc.n_controls == 3 && !strcmp(web.doc.controls[0].edit, "one") && !strcmp(web.doc.controls[1].edit, "two!"),
	      "and has it still on the whole page");

	/* A page built by scripts is shown with its notice and nothing is
	 * fetched; the click on the notice goes to FrogFind. */
	web_open(&web, "https://app.example.org/harbour?tab=1");
	flags = web_page(&web, "https://app.example.org/harbour?tab=1", "text/html", slurp(pages, "reader-script.html", &n), n, 0);
	CHECK(!(flags & WEB_GO) && !web.loading && web.doc.scripted && !strcmp(web.url, "https://app.example.org/harbour?tab=1"),
	      "a page built by scripts is shown, and Expedition goes nowhere by itself");
	CHECK(strstr(web_status(&web), "Shift-Command-E") && !web.status[0], "the status line offers FrogFind too: %s", web_status(&web));
	CHECK(web_next_sheet(&web, url, sizeof url) < 0 && web_next_image(&web, url, sizeof url) < 0, "nor does it fetch anything for it");
	web_draw(&web, &surf);
	shot("17-scripts");
	CHECK(where(link_named(APP_READ), -1, &x, &y), "the notice's link");
	flags = click(x, y);
	CHECK(flags & WEB_GO && !strcmp(web.req.url, APP_READ), "the click goes to FrogFind's reader: %s", web.req.url);
	web_stopped(&web);
	/* Shift-Command-E: any page of the public network, and no other. */
	web_open(&web, "http://news.example.com/long-reach#navigation");
	web_page(&web, "http://news.example.com/long-reach#navigation", "text/html", slurp(pages, "reader-article.html", &n), n, 0);
	CHECK(!web.doc.scripted && !has(&web.doc, "Read this page through") && !strcmp(web_status(&web), ""), "no notice on a page with its text");
	flags = key(18, DESK_MOD_META | DESK_MOD_SHIFT);
	CHECK(flags & WEB_GO && !strcmp(web.req.url, "http://frogfind.com/read?a=http%3A%2F%2Fnews.example.com%2Flong-reach") && !web.styles.reader,
	      "Shift-Command-E: %s", web.req.url);
	web_stopped(&web);
	web_open(&web, ARTICLE);
	web_page(&web, ARTICLE, "text/html", slurp(pages, "reader-article.html", &n), n, 0);
	flags = key(18, DESK_MOD_META | DESK_MOD_SHIFT);
	CHECK(!(flags & WEB_GO) && !web.loading && strstr(web.status, "public network"), "not for a host of the local network: %s", web.status);
	web_open(&web, "about:home");
	flags = key(18, DESK_MOD_META | DESK_MOD_SHIFT);
	CHECK(!(flags & WEB_GO) && !web.loading && strstr(web.status, "public network"), "not for Expedition's own pages: %s", web.status);
	web_open(&web, "http://frogfind.com/?q=sailing");
	web_page(&web, "http://frogfind.com/?q=sailing", "text/html", strdup("<p>Results</p>"), 14, 0);
	flags = key(18, DESK_MOD_META | DESK_MOD_SHIFT);
	CHECK(!(flags & WEB_GO) && strstr(web.status, "FrogFind's own"), "nor for FrogFind's: %s", web.status);

	/* Command-I: pictures off. None is fetched; each has its box. */
	flags = key(23, DESK_MOD_META);
	CHECK(flags & WEB_PREFS && web.styles.no_pics && web_prefs(&web, prefs, sizeof prefs) == 13 && !strcmp(prefs, "pictures off\n"),
	      "Command-I: %s", prefs);
	web_open(&web, ARTICLE);
	web_page(&web, ARTICLE, "text/html", slurp(pages, "reader-article.html", &n), n, 0);
	CHECK(web.doc.n_images == 5 && web.doc.images[0].state == WIMG_OFF && web.doc.images[4].state == WIMG_OFF &&
	      web_next_image(&web, url, sizeof url) < 0, "pictures off: none to fetch");
	web_draw(&web, &surf);
	shot("18-pictures-off");
	/* A click on a box fetches that picture and no other. */
	char *png = slurp(pics, "smooth.rgb.png", &pn);
	CHECK(where_image(0, &x, &y), "the first picture's box");
	flags = click(x, y);
	CHECK(flags & WEB_IMAGES && !(flags & WEB_GO) && web.doc.images[0].state == WIMG_WAIT, "a click asks for the picture");
	i = web_next_image(&web, url, sizeof url);
	CHECK(i == 0 && !strcmp(url, "https://gazette.test/pictures/brig.png"), "that one is fetched: %d %s", i, url);
	CHECK(web_next_image(&web, url, sizeof url) < 0, "and no other");
	web_image(&web, 0, (const uint8_t *)png, pn);
	CHECK(web.doc.images[0].state == WIMG_OK && web.doc.images[1].state == WIMG_OFF, "it came; the rest wait");
	/* In a link, the first click fetches the picture and the next follows the link. */
	CHECK(where_image(1, &x, &y), "the linked picture's box");
	flags = click(x, y);
	i = web_next_image(&web, url, sizeof url);
	CHECK(flags & WEB_IMAGES && !(flags & WEB_GO) && i == 1 && !strcmp(url, "https://gazette.test/pictures/deck.png"), "a linked picture is fetched first: %s", url);
	web_image(&web, 1, (const uint8_t *)png, pn);
	CHECK(where_image(1, &x, &y), "the linked picture");
	flags = click(x, y);
	CHECK(flags & WEB_GO && !strcmp(web.req.url, "https://gazette.test/gallery"), "then its link is followed: %s", web.req.url);
	web_stopped(&web);
	web_draw(&web, &surf);
	shot("19-one-picture");
	/* The reader view keeps pictures off, too. */
	key(18, DESK_MOD_META);
	CHECK(web.doc.reader == 1 && web.doc.n_images == 4 && web.doc.images[2].state == WIMG_OFF && web_next_image(&web, url, sizeof url) < 0,
	      "the reader view with pictures off");
	/* and the pictures that were fetched by a click: they are not fetched again */
	CHECK(web.doc.images[0].state == WIMG_OK && web.doc.images[0].pic.px && web.doc.images[1].state == WIMG_OK && web.pic_bytes > 0,
	      "the reader view keeps the pictures that came: %d %d", web.doc.images[0].state, web.doc.images[1].state);
	key(18, DESK_MOD_META);
	CHECK(web.doc.n_images == 5 && web.doc.images[0].state == WIMG_OK && web.doc.images[1].state == WIMG_OK && web.doc.images[4].state == WIMG_OFF,
	      "and so does the whole page after it");
	/* On again: those that wait are fetched. */
	flags = key(23, DESK_MOD_META);
	CHECK(flags & WEB_PREFS && flags & WEB_IMAGES && !web.styles.no_pics && web_prefs(&web, prefs, sizeof prefs) && !strcmp(prefs, "pictures on\n"),
	      "Command-I again: %s", prefs);
	i = web_next_image(&web, url, sizeof url);
	CHECK(i == 2 && web.doc.images[4].state == WIMG_WAIT, "the pictures that did not come are wanted: %d", i);
	/* Command-E fetches no picture again that has come, nor one that could not be had. */
	web_image(&web, 2, (const uint8_t *)png, pn);
	web_image(&web, web_next_image(&web, url, sizeof url), NULL, 0);
	web_image(&web, web_next_image(&web, url, sizeof url), (const uint8_t *)png, pn);
	long held = web.pic_bytes;
	CHECK(web_next_image(&web, url, sizeof url) < 0 && web.doc.images[3].state == WIMG_BAD && web.doc.images[4].state == WIMG_OK, "all five have come or failed");
	key(18, DESK_MOD_META);
	CHECK(web.doc.reader == 1 && web.doc.n_images == 4 && web.doc.images[0].state == WIMG_OK && web.doc.images[2].pic.px &&
	      web.doc.images[3].state == WIMG_BAD && web_next_image(&web, url, sizeof url) < 0 && web.pic_bytes > 0 && web.pic_bytes < held,
	      "Command-E keeps the pictures in hand: %ld of %ld bytes", web.pic_bytes, held);
	web_draw(&web, &surf);
	key(18, DESK_MOD_META);
	i = web_next_image(&web, url, sizeof url);
	CHECK(!web.doc.reader && web.doc.images[2].state == WIMG_OK && i == 4 && !strcmp(url, "https://gazette.test/pictures/side.png"),
	      "only the side bar's picture, which the reader view let go, is fetched again: %d", i);
	web_image(&web, 4, NULL, 0);
	free(png);
	/* The prefs file as it is read at the start. */
	web_set_prefs(&web, "# mine\npictures off \r\nsomething else\n", 36);
	CHECK(web.styles.no_pics, "prefs: pictures off");
	web_set_prefs(&web, "pictures on", 11);
	CHECK(!web.styles.no_pics, "prefs: pictures on, with no line end");
	web_set_prefs(&web, "pictures offside\npictures\n\n", 27);
	CHECK(!web.styles.no_pics, "prefs: other lines change nothing");
	CHECK(!web_prefs(&web, prefs, 4), "prefs that do not fit are not written in part");
	web_close(&web);
}

static void test_view(const char *pages, const char *pics)
{
	size_t n;
	int x, y, flags;
	surface_init(&surf, pix, W, H, SW);
	web_init(&web, 2 << 20);
	web_resize(&web, W, H);
	web_draw(&web, &surf);
	shot("1-home");
	CHECK(!strcmp(web.url, "about:home") && !strcmp(web_title(&web), "Expedition") && web.hist_n == 1, "the home page: %s", web.url);
	CHECK(pix[(WEB_TOOLBAR_H + 2) * SW + 2] == C_WHITE && pix[(WEB_TOOLBAR_H - 1) * SW + 2] == C_BLACK, "the toolbar's line");

	/* Type a name: https is tried, then http, then the failure is shown. */
	flags = key(38, DESK_MOD_META);	/* Command-L */
	CHECK(web.focus == -1 && web.select_all && web_edit(&web) & DESK_EDIT_PASTE, "Command-L selects the address");
	type("example.org/x");
	CHECK(!strcmp(web.addr, "example.org/x"), "typing replaces the selection: %s", web.addr);
	key(14, 0);	/* Backspace */
	type("y");
	flags = key(28, 0);	/* Return */
	CHECK(flags & WEB_GO && !strcmp(web.req.url, "https://example.org/y") && web.loading, "Return: %s", web.req.url);
	web_draw(&web, &surf);
	shot("2-loading");
	flags = web_failed(&web, web.req.url, "no TLS here");
	CHECK(flags & WEB_GO && !strcmp(web.req.url, "http://example.org/y"), "plain http is tried next: %s", web.req.url);
	flags = web_failed(&web, web.req.url, "No server named example.org could be found.");
	CHECK(!(flags & WEB_GO) && !web.loading && !strcmp(web_title(&web), "Page not opened") && web.hist_n == 2 &&
	      strstr(all_text(&web.doc), "No server named"), "the failure page: %s", web_title(&web));
	web_draw(&web, &surf);
	shot("3-failed");

	/* A page arrives. */
	flags = web_open(&web, "http://example.test/dir/page.html");
	CHECK(flags & WEB_GO, "open");
	char *body = slurp(pages, "basic.html", &n);
	flags = web_page(&web, "http://example.test/dir/page.html", "text/html; charset=utf-8", body, n, 0);
	CHECK(flags & WEB_TITLE && flags & WEB_IMAGES && !web.loading && web.hist_n == 3 && web.hist_at == 2, "the page is shown");
	CHECK(!strcmp(web.addr, "http://example.test/dir/page.html"), "the address field follows");
	web_draw(&web, &surf);
	shot("4-page");

	/* Its picture: asked for once, then drawn. */
	char url[WEB_URL_MAX];
	int image = web_next_image(&web, url, sizeof url);
	CHECK(image == 0 && !strcmp(url, "http://example.test/dir/pic.png"), "the picture to fetch: %d %s", image, url);
	size_t pn;
	char *png = slurp(pics, "smooth.rgb.png", &pn);
	int before = web.lay.height;
	CHECK(web_image(&web, image, (const uint8_t *)png, pn) == 1 && web.doc.images[0].state == WIMG_OK &&
	      web.lay.height > before, "the picture came and the lines made room");
	CHECK(web_next_image(&web, url, sizeof url) < 0, "no more pictures");
	free(png);
	web_draw(&web, &surf);
	shot("5-picture");

	/* A scrolled window equals a redrawn one. */
	static uint8_t moved[SW * SH];
	send(DESK_EV_SCROLL, 100, 100, 0, 0, 2, 0);
	CHECK(web.sy == 60, "wheel: %d", web.sy);
	key(108, 0);	/* Down */
	key(57, 0);	/* Space */
	key(103, 0);	/* Up */
	memcpy(moved, pix, sizeof pix);
	web_draw(&web, &surf);
	CHECK(!memcmp(moved, pix, sizeof pix), "scrolling equals a redraw");
	key(107, 0);	/* End */
	CHECK(web.sy == web.lay.height - (H - WEB_TOOLBAR_H - WEB_STATUS_H) && web.sy > 0, "End: %d of %d", web.sy, web.lay.height);
	shot("6-end");
	key(102, 0);	/* Home */

	/* A link to a place on the page only scrolls. */
	CHECK(where(link_named("#far"), -1, &x, &y), "the #far link");
	flags = click(x, y);
	CHECK(!(flags & WEB_GO) && web.sy > 100 && !strcmp(web.url, "http://example.test/dir/page.html#far") && web.hist_n == 3,
	      "#far scrolls: %d", web.sy);
	key(102, 0);
	/* A page from the network may not open a file. */
	CHECK(where(link_named("file:///etc/passwd"), -1, &x, &y), "the file link");
	flags = click(x, y);
	CHECK(!(flags & WEB_GO) && strstr(web.status, "may not"), "file: from http is refused: %s", web.status);
	/* Leaving the link with the button down gives it up. */
	CHECK(where(link_named("next.html"), -1, &x, &y), "the next link");
	send(DESK_EV_MOUSE_DOWN, x, y, 0, 0, 0, 0);
	CHECK(web.press_link >= 0 && strstr(web.status, "http://example.test/dir/next.html"), "a held link shows where it leads: %s", web.status);
	send(DESK_EV_MOUSE_MOVE, x, y + 60, 0, 0, 0, 0);
	flags = send(DESK_EV_MOUSE_UP, x, y + 60, 0, 0, 0, 0);
	CHECK(!(flags & WEB_GO), "released off the link");

	/* The form: type in the field, tick, choose, send. */
	CHECK(where(-1, 1, &x, &y), "the field");
	click(x, y);
	CHECK(web.focus == 2, "the field takes the keys: %d", web.focus);
	key(107, 0);
	type("\x8e 1");
	CHECK(!strcmp(web.doc.controls[1].edit, "start\x8e 1"), "typed: %s", web.doc.controls[1].edit);
	CHECK(where(-1, 2, &x, &y), "the check box");
	click(x, y);
	CHECK(!web.doc.controls[2].checked && !web.focus, "unticked");
	CHECK(where(-1, 4, &x, &y), "the second radio button");
	click(x, y);
	CHECK(web.doc.controls[4].checked && !web.doc.controls[3].checked, "one radio button of a group");
	CHECK(where(-1, 5, &x, &y), "the menu");
	click(x, y);
	CHECK(web.doc.controls[5].opt_sel == 0, "the menu's next choice: %d", web.doc.controls[5].opt_sel);
	web_draw(&web, &surf);
	shot("7-form");
	CHECK(where(-1, 6, &x, &y), "the Go button");
	flags = click(x, y);
	CHECK(flags & WEB_GO && !strcmp(web.req.url, "http://example.test/search?h=x+y&q=start%C3%A9+1&r=two&s=a&go=Go"),
	      "the form is sent: %s", web.req.url);
	flags = send(DESK_EV_KEY, 0, 0, 1, 0, 1, 0);	/* Esc */
	CHECK(flags & WEB_STOP, "Esc stops");
	web_stopped(&web);
	CHECK(!web.loading && !strcmp(web.addr, web.url), "stopped");

	/* Follow the link; the reply came from elsewhere (a redirection). */
	CHECK(where(link_named("next.html"), -1, &x, &y), "the next link again");
	flags = click(x, y);
	CHECK(flags & WEB_GO && !strcmp(web.req.url, "http://example.test/dir/next.html"), "the link: %s", web.req.url);
	static const char next[] = "<title>Next</title><p>The next page, with a <a href='/deeper'>link</a>.</p>";
	flags = web_page(&web, "http://example.test/moved/next.html", "text/html", strdup(next), sizeof next - 1, 0);
	CHECK(web.hist_n == 4 && !strcmp(web.url, "http://example.test/moved/next.html") && !strcmp(web_title(&web), "Next"), "the next page");

	/* Back needs no network: the page is kept. Forward too. */
	flags = click(12, 12);
	CHECK(!(flags & WEB_GO) && flags & WEB_TITLE && web.hist_at == 2 && !strcmp(web_title(&web), "A test page"), "Back: %s", web_title(&web));
	CHECK(web.doc.images[0].state == WIMG_WAIT && web_next_image(&web, url, sizeof url) == 0, "its picture is wanted again");
	flags = key(27, DESK_MOD_META);	/* Command-] */
	CHECK(!(flags & WEB_GO) && web.hist_at == 3 && !strcmp(web_title(&web), "Next"), "Forward");
	/* Back twice, then a new page: what lay ahead is forgotten. */
	key(26, DESK_MOD_META);
	key(26, DESK_MOD_META);
	CHECK(web.loading && !strcmp(web.req.url, "http://example.org/y") && web.req.at == 1, "a page that was not kept is fetched again: %s", web.req.url);
	flags = web_page(&web, "http://example.org/y", "text/plain", strdup("plain"), 5, 0);
	CHECK(web.hist_at == 1 && web.hist_n == 4 && web.doc.kind == 2, "it takes its old place");
	flags = click(109, 12);	/* Home */
	CHECK(!(flags & WEB_GO) && web.hist_n == 3 && web.hist_at == 2 && !strcmp(web.url, "about:home"), "Home: %d entries", web.hist_n);

	/* A page that only sends the reader on. */
	web_open(&web, "http://example.test/old");
	static const char moved_page[] = "<meta http-equiv=refresh content='0; url=/new'><p>Moved.</p>";
	flags = web_page(&web, "http://example.test/old", "text/html", strdup(moved_page), sizeof moved_page - 1, 0);
	CHECK(flags & WEB_GO && !strcmp(web.req.url, "http://example.test/new") && web.req.at == web.hist_at, "meta refresh: %s", web.req.url);
	flags = web_page(&web, "http://example.test/new", "text/html", strdup("<p>New.</p>"), 11, 0);
	CHECK(web.hist_n == 4 && !strcmp(web.hist[3].url, "http://example.test/new"), "the new page replaces the old one in history");

	/* A picture on its own. */
	web_open(&web, "http://example.test/smooth.png");
	png = slurp(pics, "smooth.rgb.png", &pn);
	flags = web_page(&web, "http://example.test/smooth.png", "image/png", png, pn, 0);
	CHECK(web.doc.kind == 3 && web.doc.n_images == 1 && web.doc.images[0].state == WIMG_OK && web_next_image(&web, url, sizeof url) < 0,
	      "a picture as a page");
	web_draw(&web, &surf);
	shot("8-picture-page");

	/* Copy takes the address; the menu commands reach the field. */
	size_t cn = 0;
	char *copy = web_copy(&web, &cn);
	CHECK(copy && !strcmp(copy, "http://example.test/smooth.png"), "Copy with nothing selected");
	free(copy);
	key(38, DESK_MOD_META);
	struct desk_event menu = { .kind = DESK_EV_MENU, .code = F_PASTE };
	Rect damage;
	CHECK(web_event(&web, &surf, &menu, &damage) & WEB_PASTE, "Paste asks for the clipboard");
	web_paste(&web, "pasted.test\rrest", 16);
	CHECK(!strcmp(web.addr, "pasted.test"), "pasted up to the line end: %s", web.addr);

	/* A window as small as it gets, and a one-bit screen. */
	surface_init(&surf, pix, 200, 120, SW);
	web_resize(&web, 200, 120);
	web_open(&web, "about:home");
	web_draw(&web, &surf);
	check_layout(&web.lay, &web.doc, 200 - WEB_BAR, "the home page");
	shot("9-small");
	surface_init(&surf, pix, W, H, SW);
	web_resize(&web, W, H);
	gfx_screen_bits = 1;
	web_draw(&web, &surf);
	shot("10-one-bit");
	gfx_screen_bits = 8;
	web_close(&web);
}

/* The selected text, as the clipboard gets it. */
static char *copied(void)
{
	size_t n = 0;
	char *t = web_copy(&web, &n);
	if (!t) return strdup("");
	char *z = realloc(t, n + 1);
	z[n] = 0;
	return z;
}

/* Finding, selecting, the source, bookmarks and saving. */
static void test_browse(const char *pages)
{
	size_t n;
	int flags, x = 0, y = 0;
	static uint8_t drawn[SW * SH];
	surface_init(&surf, pix, W, H, SW);
	web_init(&web, 2 << 20);
	web_resize(&web, W, H);
	web_set_bookmarks(&web, "# mine\nhttp://a.test/\tFirst site\n\nhttp://b.test/x\n", 49);
	CHECK(!strcmp(web_bookmarks(&web), "http://a.test/\tFirst site\nhttp://b.test/x\n"), "bookmarks read: %s", web_bookmarks(&web));
	web_open(&web, "about:home");
	CHECK(strstr(all_text(&web.doc), "First site") && strstr(all_text(&web.doc), "http://b.test/x"), "the home page lists them");
	web_open(&web, "http://example.test/dir/page.html");
	char *body = slurp(pages, "basic.html", &n);
	char *keep = malloc(n);
	memcpy(keep, body, n);
	size_t keep_n = n;
	web_page(&web, "http://example.test/dir/page.html", "text/html; charset=utf-8", body, n, 0);
	web_draw(&web, &surf);

	/* Find: as typed, again, back, and past the end round to the start. */
	key(33, DESK_MOD_META);
	CHECK(web.focus == -2, "Command-F: the find field");
	flags = type("FILLER");
	char *t = copied();
	CHECK(web.focus == -2 && web.sel_b - web.sel_a == 6 && !strncasecmp(web.doc.pool + web.sel_a, "filler", 6), "found as typed");
	uint32_t first = web.sel_a;
	free(t);
	type(" t");
	uint32_t two = web.sel_a;
	CHECK(two > first && !strncmp(web.doc.pool + two, "Filler two", 10), "more typed: the next that fits");
	key(28, 0);	/* Return: again */
	CHECK(!strncmp(web.doc.pool + web.sel_a, "Filler three", 12), "Return finds the next");
	key(34, DESK_MOD_META);	/* Command-G */
	CHECK(!strncmp(web.doc.pool + web.sel_a, "Filler ten", 10), "Command-G finds the next");
	key(34, DESK_MOD_META);
	CHECK(web.sel_a == two, "and goes round to the first: %u %u", web.sel_a, two);
	key(34, DESK_MOD_META | DESK_MOD_SHIFT);
	CHECK(!strncmp(web.doc.pool + web.sel_a, "Filler ten", 10), "Shift-Command-G goes back round: %.12s", web.doc.pool + web.sel_a);
	web_draw(&web, &surf);
	shot("11-find");
	type("zzz");
	CHECK(strstr(web.status, "is not on this page"), "not found: %s", web.status);
	key(1, 0);	/* Esc */
	CHECK(!web.focus && !strcmp(web.addr, web.url), "Esc ends finding");
	t = copied();
	CHECK(!strcmp(t, "Filler t"), "what was found is copied: %s", t);
	free(t);

	/* Drag across text: the window equals one drawn afresh. */
	key(102, 0);	/* Home */
	web_draw(&web, &surf);
	const WebFrag *f = frag_with(&web.lay, &web.doc, "Heading one");
	CHECK(f != NULL, "the heading is set");
	if (f) {
		Rect a = rect_make(0, WEB_TOOLBAR_H, W - WEB_BAR, 0);
		x = a.x0 + f->x + 3;
		y = a.y0 + f->y - web.sy + 4;
		send(DESK_EV_MOUSE_DOWN, x, y, 0, 0, 0, 0);
		for (int k = 1; k <= 6; k++) send(DESK_EV_MOUSE_MOVE, x + k * 40, y + k * 14, 0, 0, 0, 0);
		send(DESK_EV_MOUSE_MOVE, x + 30, y + 30, 0, 0, 0, 0);	/* back a little */
		send(DESK_EV_MOUSE_UP, x + 30, y + 30, 0, 0, 0, 0);
		memcpy(drawn, pix, sizeof pix);
		web_draw(&web, &surf);
		CHECK(!memcmp(drawn, pix, sizeof pix), "a selection drawn as it grew equals one drawn whole");
		t = copied();
		CHECK(!strncmp(t, "Heading one", 11), "the selection copied: %.40s", t);
		free(t);
		shot("12-selected");
		/* Shift extends it; a click takes it away */
		const WebFrag *three = frag_with(&web.lay, &web.doc, "Three");
		CHECK(three != NULL, "a list item to reach");
		int tx = three ? three->x + 6 : 0, ty = three ? WEB_TOOLBAR_H + three->y - web.sy + 4 : 0;
		send(DESK_EV_MOUSE_DOWN, tx, ty, 0, DESK_MOD_SHIFT, 0, 0);
		send(DESK_EV_MOUSE_UP, tx, ty, 0, DESK_MOD_SHIFT, 0, 0);
		memcpy(drawn, pix, sizeof pix);
		web_draw(&web, &surf);
		CHECK(!memcmp(drawn, pix, sizeof pix), "Shift-click draws as a redraw");
		t = copied();
		CHECK(!strncmp(t, "Heading one\rFirst paragraph", 26) && strstr(t, "\rT"), "extended to the list: %.60s", t);
		free(t);
		click(x, y);
		CHECK(web.sel_a == web.sel_b, "a click chooses nothing");
	}
	struct desk_event all = { .kind = DESK_EV_MENU, .code = F_ALL };
	Rect damage;
	web_event(&web, &surf, &all, &damage);
	t = copied();
	CHECK(!strncmp(t, "A test page", 0) && strstr(t, "Heading one\rFirst paragraph") && strstr(t, "Name\tValue") &&
	      strstr(t, "longword"), "Select All copies the page: %.60s", t);
	free(t);

	/* The source of the page in hand, without fetching; and back. */
	flags = key(22, DESK_MOD_META);
	CHECK(!(flags & WEB_GO) && !strcmp(web.url, "view-source:http://example.test/dir/page.html") && web.doc.kind == 2 &&
	      strstr(all_text(&web.doc), "<title>"), "Command-U shows the source: %s", web.url);
	web_draw(&web, &surf);
	shot("13-source");
	char name[96];
	const char *data = web_saved(&web, &n, name, sizeof name);
	CHECK(data && n == keep_n && !memcmp(data, keep, n) && !strcmp(name, "page.html"), "the source is saved as the page: %s", name);
	flags = key(22, DESK_MOD_META);
	CHECK(flags & WEB_GO && !strcmp(web.req.url, "http://example.test/dir/page.html") && !web.req.source, "and Command-U again: the page");
	web_stopped(&web);
	/* a source fetched */
	flags = web_open(&web, "view-source:example.test/a");
	CHECK(flags & WEB_GO && web.req.source && !strcmp(web.req.url, "https://example.test/a"), "a typed source: %s", web.req.url);
	char *src = strdup("<html><title>T</title><p>x</p></html>");
	web_page(&web, "https://example.test/a", "text/html", src, strlen(src), 0);
	CHECK(!strcmp(web.url, "view-source:https://example.test/a") && web.doc.kind == 2, "a fetched source is text");
	data = web_saved(&web, &n, name, sizeof name);
	CHECK(data && !strcmp(name, "a.txt"), "a source without a kind is saved as text: %s", name);

	/* Bookmarks: added once, listed, removed by their own link only. */
	char *page = strdup("<title>The\tExample</title><p>hello");
	web_open(&web, "http://example.test/");
	web_page(&web, "http://example.test/", "text/html", page, strlen(page), 0);
	flags = key(32, DESK_MOD_META);
	CHECK(flags & WEB_BOOKMARKS && strstr(web_bookmarks(&web), "http://example.test/\tThe Example\n"), "Command-D: %s", web_bookmarks(&web));
	flags = key(32, DESK_MOD_META);
	CHECK(!(flags & WEB_BOOKMARKS) && strstr(web.status, "already"), "not twice");
	data = web_saved(&web, &n, name, sizeof name);
	CHECK(data && !strcmp(name, "example.test.html"), "a site is saved by its name: %s", name);
	static const char *const folders[][2] = {
		{ "http://example.test/news/", "news.html" }, { "ftp://example.test/pub/mac//", "mac.html" },
		{ "http://example.test//", "example.test.html" }, { "http://example.test:8080/?q=a/b/", "example.test.html" },
	};
	for (int i = 0; i < 4; i++) {
		web_open(&web, folders[i][0]);
		web_page(&web, folders[i][0], "text/html", strdup("<p>x"), 4, 0);
		data = web_saved(&web, &n, name, sizeof name);
		CHECK(data && !strcmp(name, folders[i][1]), "%s is saved as %s: %s", folders[i][0], folders[i][1], name);
	}
	flags = key(48, DESK_MOD_META);
	CHECK(!strcmp(web.url, "about:bookmarks") && strstr(all_text(&web.doc), "The Example"), "Command-B: the bookmarks");
	int remove0 = -1;
	for (int i = 0; i < web.doc.n_links; i++)
		if (strstr(web_str(&web.doc, web.doc.links[i]), "remove=0-")) remove0 = i;
	CHECK(remove0 >= 0, "a link removes the first");
	char removal[WEB_URL_MAX];
	snprintf(removal, sizeof removal, "%s", remove0 >= 0 ? web_str(&web.doc, web.doc.links[remove0]) : "");
	flags = web_open(&web, removal);
	CHECK(flags & WEB_BOOKMARKS && !strstr(web_bookmarks(&web), "First site") && !strcmp(web.url, "about:bookmarks"),
	      "removed: %s", web_bookmarks(&web));
	flags = web_open(&web, removal);
	CHECK(!(flags & WEB_BOOKMARKS) && strstr(web_bookmarks(&web), "http://b.test/x"), "an old removal removes nothing else");
	web_open(&web, "about:home");
	CHECK(strstr(all_text(&web.doc), "The Example") && !strstr(all_text(&web.doc), "First site"), "the home page follows");
	CHECK(!(key(32, DESK_MOD_META) & WEB_BOOKMARKS), "Expedition's own pages are not bookmarked");

	/* A file it cannot show, saved; one cut short, not. */
	web_open(&web, "http://x.test/files/a%20b.zip?dl=1");
	char *zip = malloc(4);
	memcpy(zip, "PK\3\4", 4);
	web_page(&web, "http://x.test/files/a%20b.zip?dl=1", "application/zip", zip, 4, 0);
	CHECK(strstr(all_text(&web.doc), "Command-S saves it"), "the hint to save");
	CHECK(key(31, DESK_MOD_META) & WEB_SAVE, "Command-S");
	data = web_saved(&web, &n, name, sizeof name);
	CHECK(data && n == 4 && !strcmp(name, "a_20b.zip"), "saved as %s", name);
	web_open(&web, "http://x.test/big.zip");
	zip = malloc(4);
	memcpy(zip, "PK\3\4", 4);
	web_page(&web, "http://x.test/big.zip", "application/zip", zip, 4, 1);
	CHECK(!web_saved(&web, &n, name, sizeof name) && strstr(web.status, "Only part"), "a file cut short is not saved");
	free(keep);
	web_close(&web);
}

/* An event as the application handles it: what web_event did not draw
 * (an empty damage) is drawn whole. */
static int present(int kind, int x, int y, int code, int mods, int ch)
{
	struct desk_event e = { .kind = kind, .x = x, .y = y, .code = code, .mods = mods, .value = kind == DESK_EV_KEY, .ch = ch };
	Rect damage;
	int flags = web_event(&web, &surf, &e, &damage);
	if (flags & WEB_REDRAW && rect_empty(damage)) web_draw(&web, &surf);
	return flags;
}

/* Does the window equal one drawn afresh? */
static int as_drawn(void)
{
	static uint8_t now[SW * SH];
	memcpy(now, pix, sizeof pix);
	web_draw(&web, &surf);
	return !memcmp(now, pix, sizeof pix);
}

/* Drive the icon toolbar through the same partial redraw path as the app. */
static void test_toolbar(void)
{
	int saved_bits = gfx_screen_bits;
	static uint8_t resting[sizeof pix];
	for (int mono = 0; mono < 2; mono++) {
		gfx_screen_bits = mono ? 1 : 8;
		surface_init(&surf, pix, W, H, SW);
		web_init(&web, 2 << 20);
		web_resize(&web, W, H);
		web_draw(&web, &surf);
		shot(mono ? "toolbar-disabled-mono" : "toolbar-disabled");
		CHECK(!present(DESK_EV_MOUSE_DOWN, 19, 12, 0, 0, 0) && !web.pressed,
		      "disabled Back cannot be pressed");
		CHECK(!present(DESK_EV_MOUSE_DOWN, 49, 12, 0, 0, 0) && !web.pressed,
		      "disabled Forward cannot be pressed");
		web_open(&web, "https://example.org/one");
		web_page(&web, "https://example.org/one", "text/plain", strdup("one"), 3, 0);
		web_open(&web, "https://example.org/two");
		web_page(&web, "https://example.org/two", "text/plain", strdup("two"), 3, 0);
		CHECK(click(19, 12) & WEB_TITLE && !strcmp(web.url, "https://example.org/one"), "Back icon navigates");
		CHECK(click(49, 12) & WEB_TITLE && !strcmp(web.url, "https://example.org/two"), "Forward icon navigates");
		click(19, 12);
		web_draw(&web, &surf);
		shot(mono ? "toolbar-normal-mono" : "toolbar-normal");
		memcpy(resting, pix, sizeof pix);
		present(DESK_EV_MOUSE_DOWN, 19, 12, 0, 0, 0);
		CHECK(web.pressed && web.press_in && memcmp(resting, pix, sizeof pix) && as_drawn(),
		      "pressed toolbar artwork repaints consistently");
		shot(mono ? "toolbar-pressed-mono" : "toolbar-pressed");
		present(DESK_EV_MOUSE_MOVE, 200, 50, 0, 0, 0);
		CHECK(!web.press_in && !memcmp(resting, pix, sizeof pix), "dragging out restores the raised button");
		present(DESK_EV_MOUSE_MOVE, 19, 12, 0, 0, 0);
		CHECK(web.press_in && as_drawn(), "dragging back in depresses the same button");
		present(DESK_EV_MOUSE_UP, 109, 12, 0, 0, 0);
		CHECK(!web.pressed && !strcmp(web.url, "https://example.org/one") && as_drawn(),
		      "release over another button cancels without navigating");
		present(DESK_EV_MOUSE_DOWN, 19, 12, 0, 0, 0);
		send(DESK_EV_MOUSE_UP, 19, 12, 0, 0, DESK_CANCEL, 0);
		CHECK(!web.pressed && !strcmp(web.url, "https://example.org/one"), "cancelled press does not navigate");
		present(DESK_EV_MOUSE_DOWN, 19, 12, 0, 0, 0);
		present(DESK_EV_DEACTIVATE, 0, 0, 0, 0, 0);
		CHECK(!web.pressed && as_drawn(), "deactivation releases the toolbar");
		CHECK(click(79, 12) & WEB_GO && web.loading, "Reload icon starts a request");
		web_draw(&web, &surf);
		shot(mono ? "toolbar-stop-mono" : "toolbar-stop");
		if (mono) {
			int bw = 1;
			for (int y = 0; y < WEB_TOOLBAR_H; y++)
				for (int x = 0; x < W; x++)
					if (pix[y*SW+x] != C_BLACK && pix[y*SW+x] != C_WHITE) bw = 0;
			CHECK(bw, "one-bit toolbar contains only black and white");
		}
		CHECK(click(79, 12) & WEB_STOP, "same button stops the request while loading");
		web_stopped(&web);
		web_draw(&web, &surf);
		CHECK(!web.loading && click(109, 12) & WEB_TITLE && !strcmp(web.url, "about:home"), "Home icon navigates");
		present(DESK_EV_MOUSE_DOWN, 140, 12, 0, 0, 0);
		CHECK(web.focus == -1, "the expanded address field accepts clicks");
		web_close(&web);
	}
	gfx_screen_bits = saved_bits;
}

/* Is every piece of text in view drawn inverted in `on` against `off`? */
static int all_inverted(const uint8_t *off, const uint8_t *on, int *pieces)
{
	int view = web.h - WEB_TOOLBAR_H - WEB_STATUS_H, bad = 0;
	*pieces = 0;
	for (int i = 0; i < web.lay.n_frags; i++) {
		const WebFrag *f = &web.lay.frags[i];
		const WebItem *it = &web.doc.items[f->item];
		if (f->asc < 0 || it->kind != WI_TEXT || !f->len || f->w < 2) continue;
		if (f->y < web.sy || f->y + f->h > web.sy + view || f->x + f->w > web.w - WEB_BAR) continue;
		int x = f->x + f->w / 2, y = WEB_TOOLBAR_H + f->y - web.sy + f->h / 2;
		(*pieces)++;
		if (on[y * SW + x] != (off[y * SW + x] ^ 0xff)) bad++;
	}
	return !bad;
}

static void select_all(void)
{
	struct desk_event all = { .kind = DESK_EV_MENU, .code = F_ALL };
	Rect damage;
	web_event(&web, &surf, &all, &damage);
}

/* Show a page made here as if it had come from the network. */
static int arrive(const char *url, const char *html, int partial)
{
	web_open(&web, url);
	return web_page(&web, url, "text/html", strdup(html), strlen(html), partial);
}

static unsigned djb2(const char *s)
{
	unsigned h = 5381;
	for (; *s; s++) h = h * 33 + (unsigned char)*s;
	return h & 0xffffff;
}

/* Selecting and copying at the edges: long pages, crowded views, style
 * sheets that come late, the fields while they do. */
static void test_select_edges(void)
{
	static uint8_t off[SW * SH], on[SW * SH];
	int pieces, x, y;
	surface_init(&surf, pix, W, H, SW);
	web_init(&web, 2 << 20);
	web_resize(&web, W, H);

	/* More text than the clipboard holds: Copy takes what fits. */
	size_t cap = 3200 * 40 + 64, k = 0;
	char *big = malloc(cap);
	for (int i = 0; i < 3200; i++) k += (size_t)snprintf(big + k, cap - k, "<p>Paragraph %d of the long page.", i);
	arrive("http://long.test/", big, 0);
	free(big);
	select_all();
	size_t n = 0;
	char *t = web_copy(&web, &n);
	CHECK(t && n > 60000 && n <= DESK_CLIP_MSG_MAX - 4096 && !memcmp(t, "Paragraph 0 ", 12), "a long page copied: %zu bytes", n);
	free(t);

	/* One table cell holding the page, as old sites have it: a row is
	 * one tall line, and its pieces below and above the view do not
	 * crowd out those in it. */
	cap = 200 * 120 + 64, k = 0;
	big = malloc(cap);
	k += (size_t)snprintf(big + k, cap - k, "<table><tr><td>");
	for (int i = 0; i < 200; i++) k += (size_t)snprintf(big + k, cap - k, "<p>Paragraph %d in a cell, with <b>bold</b> words and <i>more</i> of it.", i);
	snprintf(big + k, cap - k, "</table>");
	arrive("http://table.test/", big, 0);
	free(big);
	CHECK(web.lay.n_lines < 10 && web.lay.n_frags > 400, "the page is one tall row: %d lines, %d pieces", web.lay.n_lines, web.lay.n_frags);
	web.sy = web.lay.height / 2;
	web_draw(&web, &surf);
	memcpy(off, pix, sizeof pix);
	select_all();
	web_draw(&web, &surf);
	memcpy(on, pix, sizeof pix);
	CHECK(all_inverted(off, on, &pieces) && pieces > 20, "Select All in a tall row is drawn: %d pieces", pieces);
	Rect r[8];
	int got = web_layout_range(&web.lay, &web.doc, 0, web.doc.pool_n, web.sy, web.sy + 40, r, 8);
	int outside = 0;
	for (int i = 0; i < got; i++) outside += r[i].y1 <= web.sy || r[i].y0 >= web.sy + 40;
	CHECK(got > 0 && !outside, "web_layout_range keeps to the band: %d, %d outside", got, outside);
	/* a drag that runs off the bottom, so the page scrolls under it */
	present(DESK_EV_KEY, 0, 0, 102, 0, 0);	/* Home */
	const WebFrag *f = frag_with(&web.lay, &web.doc, "Paragraph 0 ");
	CHECK(f != NULL, "the first paragraph");
	if (f) {
		x = f->x + 3;
		y = WEB_TOOLBAR_H + f->y + 4;
		present(DESK_EV_MOUSE_DOWN, x, y, 0, 0, 0);
		for (int i = 0; i < 40; i++) present(DESK_EV_MOUSE_MOVE, x + 100, H - WEB_STATUS_H + 4, 0, 0, 0);
		present(DESK_EV_MOUSE_UP, x + 100, H - WEB_STATUS_H + 4, 0, 0, 0);
		CHECK(web.sy >= 1000 && web.sel_a != web.sel_b, "the drag scrolled: %d", web.sy);
		CHECK(as_drawn(), "a drag that scrolls a tall row equals a redraw");
	}

	/* A view crowded with links: more pieces than one call returns. */
	cap = 1500 * 24 + 64, k = 0;
	big = malloc(cap);
	for (int i = 0; i < 1500; i++) k += (size_t)snprintf(big + k, cap - k, "<a href=/%d>w%d</a> ", i, i % 10);
	arrive("http://links.test/", big, 0);
	free(big);
	web_draw(&web, &surf);
	memcpy(off, pix, sizeof pix);
	select_all();
	web_draw(&web, &surf);
	memcpy(on, pix, sizeof pix);
	CHECK(all_inverted(off, on, &pieces) && pieces > 400, "Select All among many links is drawn: %d pieces", pieces);
	/* a drag from the bottom corner, off the links, up across them all */
	present(DESK_EV_MOUSE_DOWN, W - WEB_BAR - 2, H - WEB_STATUS_H - 2, 0, 0, 0);
	present(DESK_EV_MOUSE_MOVE, W / 2, WEB_TOOLBAR_H + 40, 0, 0, 0);
	present(DESK_EV_MOUSE_MOVE, 2, WEB_TOOLBAR_H + 2, 0, 0, 0);
	present(DESK_EV_MOUSE_UP, 2, WEB_TOOLBAR_H + 2, 0, 0, 0);
	CHECK(web.sel_a != web.sel_b && as_drawn(), "a drag across many links equals a redraw");

	/* A link pressed inside the selection shows the press. */
	present(DESK_EV_KEY, 0, 0, 102, 0, 0);
	CHECK(where(0, -1, &x, &y), "the first link");
	web.sel_a = web.sel_b = 0;
	web_draw(&web, &surf);
	memcpy(off, pix, sizeof pix);
	select_all();
	present(DESK_EV_MOUSE_DOWN, x, y, 0, 0, 0);
	CHECK(web.press_link == 0 && web.sel_a == web.sel_b, "pressing a link takes the selection away");
	CHECK(pix[y * SW + x] == (off[y * SW + x] ^ 0xff), "the pressed link is drawn pressed");
	send(DESK_EV_DEACTIVATE, 0, 0, 0, 0, 0, 0);

	/* The find field and the address are drawn as they change. */
	web_draw(&web, &surf);
	present(DESK_EV_KEY, 0, 0, 33, DESK_MOD_META, 0);	/* Command-F */
	present(DESK_EV_KEY, 0, 0, 0, 0, 'w');
	present(DESK_EV_KEY, 0, 0, 0, 0, '1');
	present(DESK_EV_KEY, 0, 0, 102, 0, 0);	/* Home */
	CHECK(web.caret == 0 && as_drawn(), "Home in the find field is drawn");
	present(DESK_EV_KEY, 0, 0, 106, 0, 0);	/* Right */
	CHECK(web.caret == 1 && as_drawn(), "Right in the find field is drawn");
	present(DESK_EV_KEY, 0, 0, 1, 0, 0);	/* Esc */
	present(DESK_EV_KEY, 0, 0, 38, DESK_MOD_META, 0);	/* Command-L */
	present(DESK_EV_KEY, 0, 0, 0, 0, 'q');
	CHECK(!strcmp(web.addr, "q") && as_drawn(), "typing in the address is drawn");
	present(DESK_EV_KEY, 0, 0, 105, 0, 0);	/* Left */
	CHECK(web.caret == 0 && as_drawn(), "Left in the address is drawn");
	present(DESK_EV_KEY, 0, 0, 1, 0, 0);

	/* Style sheets that come after something was found. */
	static const char styled[] = "<link rel=stylesheet href=s.css><p class=x>Cookie banner text that a sheet hides</p>"
				     "<p>Target words to copy</p>";
	arrive("http://styled.test/", styled, 0);
	char url[WEB_URL_MAX];
	int sheet = web_next_sheet(&web, url, sizeof url);
	CHECK(sheet == 0, "the sheet is wanted");
	key(33, DESK_MOD_META);
	type("Target words");
	CHECK(web.sel_b - web.sel_a == 12 && !strncmp(web.doc.pool + web.sel_a, "Target words", 12), "found before the sheet");
	web_sheet(&web, sheet, ".x{display:none}", 16);
	CHECK(web.sel_a == web.sel_b, "the sheet takes the selection away: %u..%u", web.sel_a, web.sel_b);
	CHECK(web.focus == -2 && !strcmp(web.find, "Target words"), "the find field stays open: %d", web.focus);
	type(" to");
	CHECK(!strcmp(web.find, "Target words to"), "and takes what is typed: %s", web.find);
	key(1, 0);	/* Esc */
	t = copied();
	CHECK(!strcmp(t, "Target words to"), "found in the page as it is now: %s", t);
	free(t);
	/* Command-L, then a sheet: the address field stays too */
	arrive("http://styled.test/2", "<link rel=stylesheet href=t.css><p class=x>Hidden</p><p>Shown", 0);
	sheet = web_next_sheet(&web, url, sizeof url);
	CHECK(sheet == 0, "another sheet is wanted");
	key(38, DESK_MOD_META);
	web_sheet(&web, sheet, ".x{display:none}", 16);
	CHECK(web.focus == -1, "the address stays open: %d", web.focus);
	key(1, 0);
	web_close(&web);
}

/* Bookmarks, the source and files, from pages that may not be trusted. */
static void test_files_edges(void)
{
	char name[96], url[WEB_URL_MAX];
	size_t n;
	int flags, x, y;
	surface_init(&surf, pix, W, H, SW);
	web_init(&web, 2 << 20);
	web_resize(&web, W, H);

	/* A file edited by hand, without a newline at its end. */
	web_set_bookmarks(&web, "http://a.test/\tA", 16);
	CHECK(!strcmp(web_bookmarks(&web), "http://a.test/\tA\n"), "the last line: %s", web_bookmarks(&web));
	/* A line without a title is listed by its address. */
	web_set_bookmarks(&web, "http://bbbb.test/\tB\nhttp://a.test/\t\nhttp://c.test/\tC\n", 52);
	web_open(&web, "about:bookmarks");
	int a = link_named("http://a.test/"), named = 0;
	for (int i = 0; i < web.doc.n_items; i++) {
		const WebItem *it = &web.doc.items[i];
		if (it->link == a && it->kind == WI_TEXT && it->len == 14 && !memcmp(web.doc.pool + it->text, "http://a.test/", 14)) named = 1;
	}
	CHECK(a >= 0 && named, "a bookmark without a title shows its address");

	/* Many bookmarks, and titles that grow when written in HTML: the
	 * pages hold them all and say how long they are. */
	size_t cap = 220 * 40, k = 0;
	char *marks = malloc(cap);
	for (int i = 0; i < 200; i++) k += (size_t)snprintf(marks + k, cap - k, "http://a%d.co/\tx\n", i);
	web_set_bookmarks(&web, marks, k);
	free(marks);
	web_open(&web, "about:bookmarks");
	const WebEntry *e = &web.hist[web.hist_at];
	int removes = 0;
	for (int i = 0; i < web.doc.n_links; i++) removes += strstr(web_str(&web.doc, web.doc.links[i]), "remove=") != NULL;
	CHECK(e->body && e->n == strlen(e->body) && removes == 200, "about:bookmarks holds 200: %d, %zu", removes, e->n);
	web_set_bookmarks(&web, "", 0);
	char quotes[700];
	k = (size_t)snprintf(quotes, sizeof quotes, "<title>");
	for (int i = 0; i < 95; i++) k += (size_t)snprintf(quotes + k, sizeof quotes - k, "&quot;");
	snprintf(quotes + k, sizeof quotes - k, "</title><p>quoted");
	arrive("http://e.test/?&&&&&&&&&&&&&&&&&&&&", quotes, 0);
	flags = key(32, DESK_MOD_META);	/* Command-D */
	CHECK(flags & WEB_BOOKMARKS, "a title of quotes bookmarked");
	web_open(&web, "about:home");
	e = &web.hist[web.hist_at];
	CHECK(e->body && e->n == strlen(e->body) && strstr(all_text(&web.doc), "Project Gutenberg"), "about:home holds it all: %zu", e->n);
	web_open(&web, "about:bookmarks");
	e = &web.hist[web.hist_at];
	CHECK(e->body && e->n == strlen(e->body) && strstr(all_text(&web.doc), "They are kept"), "about:bookmarks too: %zu", e->n);
	/* The notice that Expedition is not confined (web_confine.c) stands on
	 * the home page as text, before the bookmarks and whatever it holds. */
	web_home_notice = "Not confined: <b>a & b</b> <a href=\"file:///etc/passwd\">x</a>";
	web_open(&web, "about:home");
	e = &web.hist[web.hist_at];
	CHECK(e->body && e->n == strlen(e->body) && strstr(e->body, "<p><b>Not confined: &lt;b>a &amp; b&lt;/b> &lt;a href") &&
	      strstr(all_text(&web.doc), "Not confined: <b>a & b</b>") && strstr(all_text(&web.doc), "Project Gutenberg") &&
	      link_named("file:///etc/passwd") < 0,
	      "the home page says why Expedition is not confined, as text: %zu", e->n);
	web_home_notice = NULL;
	web_open(&web, "about:home");
	CHECK(!strstr(all_text(&web.doc), "Not confined"), "and says nothing when it is");

	/* A page without a title is bookmarked under its address. */
	web_set_bookmarks(&web, "", 0);
	arrive("http://untitled.test/", "<p>No title here.", 0);
	flags = key(32, DESK_MOD_META);
	CHECK(flags & WEB_BOOKMARKS && !strcmp(web_bookmarks(&web), "http://untitled.test/\n") && strstr(web.status, "untitled.test"),
	      "untitled: %s / %s", web_bookmarks(&web), web.status);

	/* A bookmarked file opens from the bookmarks and from the home page. */
	web_set_bookmarks(&web, "file:///tmp/x.html\tX\n", 21);
	web_open(&web, "about:bookmarks");
	CHECK(where(link_named("file:///tmp/x.html"), -1, &x, &y), "the file's bookmark");
	flags = click(x, y);
	CHECK(flags & WEB_GO && !strcmp(web.req.url, "file:///tmp/x.html"), "a file opens from the bookmarks: %s", web.status);
	web_stopped(&web);
	web_open(&web, "about:home");
	CHECK(where(link_named("file:///tmp/x.html"), -1, &x, &y), "the file on the home page");
	flags = click(x, y);
	CHECK(flags & WEB_GO && !strcmp(web.req.url, "file:///tmp/x.html"), "and from the home page: %s", web.status);
	web_stopped(&web);

	/* A page from the network may not reach a file, nor its source, by a
	 * link or a refresh. */
	arrive("http://evil.test/", "<a href='view-source:file:///etc/passwd'>source</a>", 0);
	CHECK(where(link_named("view-source:file:///etc/passwd"), -1, &x, &y), "the source link");
	flags = click(x, y);
	CHECK(!(flags & WEB_GO) && strstr(web.status, "may not"), "view-source:file: from http is refused: %s", web.status);
	flags = arrive("http://evil.test/r", "<meta http-equiv=refresh content='0; url=view-source:file:///etc/passwd'>", 0);
	CHECK(!(flags & WEB_GO) && !web.loading && strstr(web.status, "may not"), "a refresh to a file's source is refused: %s", web.req.url);
	flags = arrive("http://evil.test/r2", "<meta http-equiv=refresh content='0; url=file:///etc/passwd'>", 0);
	CHECK(!(flags & WEB_GO) && !web.loading, "a refresh to a file is refused: %s", web.req.url);
	/* a file may open its own source */
	flags = arrive("file:///tmp/a.html", "<a href='view-source:file:///tmp/a.html'>me</a>", 0);
	CHECK(where(link_named("view-source:file:///tmp/a.html"), -1, &x, &y), "a file's own source link");
	flags = click(x, y);
	CHECK(!(flags & WEB_GO) && !strcmp(web.url, "view-source:file:///tmp/a.html"), "a file shows its source: %s", web.url);

	/* Nor may it remove a bookmark. */
	web_set_bookmarks(&web, "http://a.test/\tA\n", 17);
	char page[300];
	snprintf(page, sizeof page, "<meta http-equiv=refresh content='0; url=about:bookmarks?remove=0-%x'>", djb2("http://a.test/"));
	flags = arrive("http://evil.test/m", page, 0);
	CHECK(!(flags & WEB_BOOKMARKS) && strstr(web_bookmarks(&web), "http://a.test/"), "a refresh removes no bookmark");
	snprintf(page, sizeof page, "<a href='about:bookmarks?remove=0-%x'>free prize</a>", djb2("http://a.test/"));
	arrive("http://evil.test/l", page, 0);
	CHECK(where(0, -1, &x, &y), "the removing link");
	flags = click(x, y);
	CHECK(!(flags & WEB_BOOKMARKS) && strstr(web_bookmarks(&web), "http://a.test/"), "nor does a link");
	snprintf(url, sizeof url, "about:bookmarks?remove=0-%x", djb2("http://a.test/"));
	CHECK(!strcmp(web.url, "about:bookmarks"), "on the bookmarks now");
	flags = web_open(&web, url);
	CHECK(flags & WEB_BOOKMARKS && !*web_bookmarks(&web), "the list's own link does");

	/* A source asked for, then something else: that is shown as it is. */
	flags = web_open(&web, "view-source:http://a.test/");
	CHECK(flags & WEB_GO && web.req.source, "a source to fetch");
	flags = web_open(&web, "http://b.test/");
	CHECK(flags & WEB_GO && !web.req.source, "another address given up the source");
	web_page(&web, "http://b.test/", "text/html", strdup("<p>b"), 4, 0);
	CHECK(!strcmp(web.url, "http://b.test/") && web.doc.kind == 1, "the next page is a page: %s", web.url);
	web_open(&web, "view-source:http://a.test/");
	web_stopped(&web);
	CHECK(!web.req.source, "stopped");
	arrive("http://c.test/", "<p>c", 0);
	CHECK(!strcmp(web.url, "http://c.test/") && web.doc.kind == 1, "after a stop too: %s", web.url);

	/* A source cut short is not saved, fetched or in hand. */
	web_open(&web, "view-source:http://big.test/a.zip");
	web_page(&web, "http://big.test/a.zip", "application/zip", strdup("PK\3\4"), 4, 1);
	CHECK(!web_saved(&web, &n, name, sizeof name) && strstr(web.status, "Only part"), "a fetched source cut short");
	arrive("http://big.test/b.html", "<p>cut", 1);
	key(22, DESK_MOD_META);	/* Command-U */
	CHECK(!strcmp(web.url, "view-source:http://big.test/b.html"), "the source in hand: %s", web.url);
	CHECK(!web_saved(&web, &n, name, sizeof name), "a source in hand cut short");
	web_close(&web);
}

/* The reader view together with what the other work on Expedition
 * brought: finding, selecting and copying, bookmarks, the source, a file
 * a network page may not open, the page read again at another width, and
 * pictures kept through that. Both views must behave. */
static void test_together(const char *pics)
{
	static const char page[] =
		"<title>The quay</title><style>@media (max-width:400px){.wide{display:none}} @media (min-width:401px){.narrow{display:none}}</style>"
		"<nav><a href=/a>Menu words</a> <a href=/b>More of the menu</a> <img src=/logo.png alt=Logo width=40 height=20></nav>"
		"<form action=/search><input name=top value=above></form>"
		"<main><h1>The quay</h1>" STORY "<p class=wide>Wide words about the ferry.</p><p class=narrow>Narrow words about the ferry.</p>"
		"<p><img src=/quay.png alt=Quay width=60 height=40> <a href=file:///etc/passwd>a file</a> <a href=/next>onward</a></p>"
		"<form action=/f><input name=q value=one></form></main><footer>Footer words</footer>";
	static const char url[] = "http://harbour.test/quay";
	char to[WEB_URL_MAX], name[96];
	size_t pn, n;
	int x = 0, y = 0, flags, i;
	char *png = slurp(pics, "smooth.rgb.png", &pn), *t;
	surface_init(&surf, pix, W, H, SW);
	web_init(&web, 2 << 20);
	web_resize(&web, W, H);
	web_set_bookmarks(&web, "http://a.test/\tFirst site\n", 26);
	arrive(url, page, 0);
	while ((i = web_next_image(&web, to, sizeof to)) >= 0) web_image(&web, i, (const uint8_t *)png, pn);
	CHECK(web.doc.n_images == 2 && web.doc.images[0].state == WIMG_OK && web.doc.images[1].state == WIMG_OK, "both pictures came");

	for (int reader = 0; reader < 2; reader++) {
		const char *view = reader ? "reader view" : "whole page";
		if (reader) {
			/* a selection made in the whole page goes with the change of view */
			select_all();
			CHECK(web.sel_a != web.sel_b, "something is selected");
			flags = key(18, DESK_MOD_META);
			CHECK(web.doc.reader == 1 && !has(&web.doc, "Menu words") && web.sel_a == web.sel_b && !web.selecting,
			      "Command-E: the reader view, and nothing selected in it");
			CHECK(web_next_image(&web, to, sizeof to) < 0 && web.doc.n_images == 1 && web.doc.images[0].state == WIMG_OK,
			      "the picture of the main part stays: %d", web.doc.n_images);
		}
		/* Find: what the view shows, and only that. */
		key(33, DESK_MOD_META);
		type("ferry came");
		CHECK(web.focus == -2 && web.sel_b - web.sel_a == 10 && !strncmp(web.doc.pool + web.sel_a, "ferry came", 10), "%s: found as typed", view);
		key(1, 0);
		key(33, DESK_MOD_META);
		type("more of the menu");
		if (reader) CHECK(strstr(web.status, "is not on this page"), "reader view: the menu is not there to find: %s", web.status);
		else CHECK(web.sel_b - web.sel_a == 16, "whole page: the menu is found");
		key(1, 0);
		/* Select All and Copy */
		select_all();
		t = copied();
		CHECK(strstr(t, "The quay") && strstr(t, "It had been a long winter") && strstr(t, "Wide words") && !strstr(t, "Narrow words") &&
		      (strstr(t, "Menu words") == NULL) == reader && (strstr(t, "Footer words") == NULL) == reader, "%s: Select All copies what is shown: %.80s", view, t);
		free(t);
		/* a field keeps what is typed while the window crosses an @media
		 * width and back; the view stays what it was, and no picture is
		 * asked for again */
		CHECK(where(-1, reader ? 0 : 1, &x, &y), "%s: the field of the main part", view);
		click(x, y);
		type(reader ? "R" : "W");
		flags = web_resize(&web, 300, H);
		CHECK(flags & WEB_IMAGES && has(&web.doc, "Narrow words") && !has(&web.doc, "Wide words") && web.doc.reader == reader &&
		      has(&web.doc, "Menu words") != reader, "%s: read again for a narrow window: %d", view, web.doc.reader);
		CHECK(web.sel_a == web.sel_b, "%s: the selection goes when the page is read again", view);
		CHECK(web_next_image(&web, to, sizeof to) < 0 && web.doc.images[web.doc.n_images - 1].state == WIMG_OK,
		      "%s: no picture is fetched again for it: %s", view, to);
		web_resize(&web, W, H);
		CHECK(has(&web.doc, "Wide words") && web.doc.reader == reader && web.doc.n_controls == (reader ? 1 : 2) &&
		      !strcmp(web.doc.controls[web.doc.n_controls - 1].edit, reader ? "oneR" : "oneW"),
		      "%s: wide again, with the field as typed: %s", view, web.doc.controls[web.doc.n_controls - 1].edit);
		CHECK(web_next_image(&web, to, sizeof to) < 0, "%s: nor after the way back", view);
		key(1, 0);
		/* a network page may not open a file, in either view */
		CHECK(where(link_named("file:///etc/passwd"), -1, &x, &y), "%s: the file link", view);
		flags = click(x, y);
		CHECK(!(flags & WEB_GO) && strstr(web.status, "may not"), "%s: file: from http is refused: %s", view, web.status);
		/* the source is all of the page, and the way back is to the view */
		flags = key(22, DESK_MOD_META);
		CHECK(!(flags & WEB_GO) && !strncmp(web.url, "view-source:", 12) && web.doc.kind == 2 && !web.doc.reader &&
		      has(&web.doc, "<nav>") && has(&web.doc, "Footer words"), "%s: Command-U shows the source whole", view);
		CHECK(web_saved(&web, &n, name, sizeof name) && n == sizeof page - 1, "%s: and it is saved whole: %zu", view, n);
		flags = key(22, DESK_MOD_META);
		CHECK(flags & WEB_GO && !strcmp(web.req.url, url), "%s: Command-U again asks for the page: %s", view, web.req.url);
		web_page(&web, url, "text/html", strdup(page), sizeof page - 1, 0);
		CHECK(!strcmp(web.url, url) && web.doc.reader == reader && web.styles.reader == reader && has(&web.doc, "Menu words") != reader,
		      "%s: and it comes back in the same view: %d", view, web.doc.reader);
		while ((i = web_next_image(&web, to, sizeof to)) >= 0) web_image(&web, i, (const uint8_t *)png, pn);
		/* what is saved is the page as it came */
		CHECK(web_saved(&web, &n, name, sizeof name) && n == sizeof page - 1 && !strcmp(name, "quay.html"), "%s: saved whole as %s", view, name);
	}

	/* Bookmarks while the reader view is on: the page's own address and
	 * title, the list whole with its remove links, which still work. */
	flags = key(32, DESK_MOD_META);
	CHECK(flags & WEB_BOOKMARKS && strstr(web_bookmarks(&web), "http://harbour.test/quay\tThe quay\n"), "Command-D in the reader view: %s", web_bookmarks(&web));
	key(48, DESK_MOD_META);
	CHECK(!strcmp(web.url, "about:bookmarks") && !web.doc.reader && web.styles.reader && has(&web.doc, "First site") && has(&web.doc, "The quay"),
	      "Command-B: the list is whole, the view still on");
	int remove0 = -1;
	for (i = 0; i < web.doc.n_links; i++)
		if (strstr(web_str(&web.doc, web.doc.links[i]), "remove=0-")) remove0 = i;
	CHECK(remove0 >= 0 && where(remove0, -1, &x, &y), "its remove links are there");
	flags = click(x, y);
	CHECK(flags & WEB_BOOKMARKS && !strstr(web_bookmarks(&web), "First site") && strstr(web_bookmarks(&web), "The quay"), "and remove: %s", web_bookmarks(&web));
	i = link_named(url);
	CHECK(i >= 0 && where(i, -1, &x, &y), "the bookmark of the page");
	flags = click(x, y);
	CHECK(flags & WEB_GO && !strcmp(web.req.url, url), "a bookmark is followed");
	web_page(&web, url, "text/html", strdup(page), sizeof page - 1, 0);
	CHECK(web.doc.reader == 1 && !has(&web.doc, "Menu words"), "to the page in the reader view");

	/* Pictures off, then another width: the boxes stay boxes, and one
	 * that was fetched by a click is not fetched again. */
	key(23, DESK_MOD_META);
	CHECK(web.styles.no_pics && web.doc.images[0].state == WIMG_OFF && web_next_image(&web, to, sizeof to) < 0, "Command-I: the picture waits");
	CHECK(where_image(0, &x, &y), "its box");
	click(x, y);
	i = web_next_image(&web, to, sizeof to);
	CHECK(i == 0 && !strcmp(to, "http://harbour.test/quay.png"), "a click asks for it: %s", to);
	web_image(&web, i, (const uint8_t *)png, pn);
	web_resize(&web, 300, H);
	CHECK(web.doc.images[0].state == WIMG_OK && web_next_image(&web, to, sizeof to) < 0, "read again for a narrow window: it is not fetched again");
	key(18, DESK_MOD_META);
	CHECK(!web.doc.reader && web.doc.n_images == 2 && web.doc.images[0].state == WIMG_OFF && web.doc.images[1].state == WIMG_OK &&
	      web_next_image(&web, to, sizeof to) < 0, "the whole page: the logo waits for a click, pictures being off");
	key(23, DESK_MOD_META);
	web_resize(&web, W, H);

	/* A page of which the reader view would show nothing says so. */
	key(18, DESK_MOD_META);
	arrive("http://harbour.test/map", "<title>Map</title><nav><iframe src=/chart.html></iframe></nav>", 0);
	CHECK(web.styles.reader && web.doc.reader == 2 && has(&web.doc, "[Frame]") && strstr(web_status(&web), "too little"),
	      "a view with nothing in it is not shown: %d, %s", web.doc.reader, web_status(&web));
	key(18, DESK_MOD_META);
	free(png);
	web_close(&web);
}

/* Downloads (web_url.c, web_fetch.c): what is a file to keep, the name it
 * is kept under, and a body that is written to a file as it comes. */
static void test_downloads(void)
{
	char name[80];
	CHECK(web_download_wanted("application/zip", "", "PK\3\4", 4, "http://a.test/x.zip"), "a zip archive is downloaded");
	CHECK(web_download_wanted("text/html", "attachment; filename=\"x.html\"", "<p>x", 4, "http://a.test/"), "an attachment is downloaded, even a page");
	CHECK(web_download_wanted("text/plain", " Attachment", "x", 1, "http://a.test/"), "attachment in any case");
	CHECK(!web_download_wanted("text/html", "inline; filename=\"x.html\"", "<p>x", 4, "http://a.test/"), "inline is shown");
	CHECK(!web_download_wanted("text/html", "attachments-are-not-this", "<p>x", 4, "http://a.test/"), "only the word attachment");
	CHECK(!web_download_wanted("text/plain", NULL, "hello", 5, "http://a.test/a.txt"), "text is shown");
	CHECK(!web_download_wanted("image/png", "", "\x89PNG\r\n\x1a\n", 8, "http://a.test/a.png"), "a picture is shown");
	CHECK(web_download_wanted("image/webp", "", "RIFF....WEBP", 12, "http://a.test/a.webp"), "a picture Expedition cannot show is kept");
	CHECK(web_download_wanted("application/octet-stream", "", "\0\1\2\3", 4, "http://a.test/a.bin"), "bytes are kept");
	CHECK(!web_download_wanted("application/octet-stream", "", "<html><p>x", 10, "http://a.test/"), "a page sent as bytes is shown");

	static const struct { const char *url, *disp, *want; } names[] = {
		{ "http://a.test/files/Stuffit%20Expander.sit?x=1", "", "Stuffit Expander.sit" },
		{ "http://a.test/get.php?id=4", "attachment; filename=\"Disk Copy 6.3.img\"", "Disk Copy 6.3.img" },
		{ "http://a.test/get", "attachment; filename=plain.hqx; size=3", "plain.hqx" },
		{ "http://a.test/get", "attachment; filename=\"old.txt\"; filename*=UTF-8''caf%C3%A9%20menu.txt", "caf__ menu.txt" },
		{ "http://a.test/get", "attachment; filename=\"../../.ssh/authorized_keys\"", "authorized_keys" },
		{ "http://a.test/get", "attachment; filename=\"..\"", "get" },
		{ "http://a.test/.profile", "", "profile" },
		{ "http://a.test/a%2Fb%2F..%2Fc", "", "c" },
		{ "http://a.test/", "", "a.test" },
		{ "https://user@b.test:8080/", "", "b.test" },
		{ "", "", "download" },
		{ "http://a.test/q\x01x", "attachment; filename=\"a\\\"b\"", "a_b" },
	};
	for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
		web_download_name(names[i].url, names[i].disp, name, sizeof name);
		CHECK(!strcmp(name, names[i].want), "download name for %s / %s: \"%s\", not \"%s\"", names[i].url, names[i].disp, name, names[i].want);
	}
	char longname[200];
	snprintf(longname, sizeof longname, "attachment; filename=\"%0120d.tar.gz\"", 0);
	web_download_name("http://a.test/", longname, name, sizeof name);
	CHECK(strlen(name) == 63 && !strcmp(name + 60, ".gz"), "a long name keeps its ending: %s", name);
	web_download_name("http://a.test/abcdef", "", name, 5);
	CHECK(!strcmp(name, "abcd"), "a name fits what it is given: %s", name);

	/* The fetch itself, with a helper that is a shell script, unconfined. */
	char dir[] = "/tmp/test_web_dl.XXXXXX", helper[200], out[200], buf[8192];
	if (!mkdtemp(dir)) {
		CHECK(0, "no folder for the download test");
		return;
	}
	snprintf(helper, sizeof helper, "%s/helper", dir);
	FILE *f = fopen(helper, "w");
	fprintf(f, "#!/bin/sh\nprintf 'stage Looking...\\nstatus 200\\nurl http://a.test/x.zip\\ntype application/zip\\n"
		   "length 300000\\ndisposition attachment; filename=\"x.zip\"\\n\\n'\n"
		   "head -c 300000 /dev/zero | tr '\\0' 'z'\n");
	fclose(f);
	chmod(helper, 0755);
	setenv("EXPEDITION_FETCH", helper, 1);
	setenv("EXPEDITION_NOSANDBOX", "1", 1);
	setenv("HOME", dir, 1);
	web_fetch_init();
	web_confine_start(web_fetch_helper(), web_fetch_jar());
	WebFetch fetch;
	CHECK(!web_fetch_start(&fetch, "http://a.test/x.zip", NULL, NULL, 4096, WEB_COOKIES, NULL), "the helper starts: %s", fetch.error);
	fetch.sniff = 1;
	int r = 0, sniffed = 0, fd = -1;
	snprintf(out, sizeof out, "%s/x.zip.part", dir);
	for (int spins = 0; spins < 200000 && r != 1; spins++) {
		struct pollfd pf = { fetch.fd, POLLIN, 0 };
		if (fetch.fd >= 0) poll(&pf, 1, 1000);
		r = web_fetch_read(&fetch);
		if (r == 2) {
			sniffed++;
			CHECK(fetch.head && fetch.n - fetch.body >= WEB_SNIFF && fetch.length == 300000 &&
			      !strcmp(fetch.disposition, "attachment; filename=\"x.zip\"") && !strcmp(fetch.type, "application/zip"),
			      "the head and the first of the body: %zu, %lld, %s", fetch.n - fetch.body, fetch.length, fetch.disposition);
			CHECK(web_download_wanted(fetch.type, fetch.disposition, fetch.buf + fetch.body, fetch.n - fetch.body, fetch.url), "it is a download");
			fd = open(out, O_WRONLY | O_CREAT | O_EXCL, 0644);
			CHECK(!web_fetch_sink(&fetch, fd), "the sink takes what came");
		}
	}
	CHECK(sniffed == 1 && r == 1 && !fetch.error[0] && !fetch.truncated && !fetch.sink_error,
	      "all of it came, past the page limit: sniffed %d, %s", sniffed, fetch.error);
	CHECK(fetch.got == 300000 && fetch.cap <= 32768, "written as it came, not kept: %lld bytes, a buffer of %zu", fetch.got, fetch.cap);
	web_fetch_stop(&fetch);
	if (fd >= 0) close(fd);
	struct stat st;
	CHECK(!stat(out, &st) && st.st_size == 300000, "the file holds all of it: %lld", (long long)st.st_size);
	fd = open(out, O_RDONLY);
	ssize_t got = fd >= 0 ? read(fd, buf, sizeof buf) : -1;
	CHECK(got == (ssize_t)sizeof buf && buf[0] == 'z' && buf[sizeof buf - 1] == 'z', "the body, and not the head, is in the file");
	if (fd >= 0) close(fd);

	/* A reply shorter than WEB_SNIFF: no pause, and all of it in buf. */
	f = fopen(helper, "w");
	fprintf(f, "#!/bin/sh\nprintf 'status 200\\ntype application/zip\\n\\nPK'\n");
	fclose(f);
	web_fetch_start(&fetch, "http://a.test/y.zip", NULL, NULL, 4096, WEB_COOKIES, NULL);
	fetch.sniff = 1;
	r = 0;
	for (int spins = 0; spins < 100000 && r != 1; spins++) {
		struct pollfd pf = { fetch.fd, POLLIN, 0 };
		if (fetch.fd >= 0) poll(&pf, 1, 1000);
		r = web_fetch_read(&fetch);
		CHECK(r != 2, "no pause for a short reply");
	}
	CHECK(r == 1 && fetch.n - fetch.body == 2 && fetch.length == -1 && !fetch.disposition[0], "a short reply whole: %zu", fetch.n - fetch.body);
	web_fetch_stop(&fetch);

	/* A sink that cannot be written: the fetch ends, with the reason. */
	f = fopen(helper, "w");
	fprintf(f, "#!/bin/sh\nprintf 'status 200\\ntype application/zip\\n\\n'\nhead -c 100000 /dev/zero\n");
	fclose(f);
	web_fetch_start(&fetch, "http://a.test/z.zip", NULL, NULL, 4096, WEB_COOKIES, NULL);
	fetch.sniff = 1;
	r = 0;
	for (int spins = 0; spins < 100000 && r != 1; spins++) {
		struct pollfd pf = { fetch.fd, POLLIN, 0 };
		if (fetch.fd >= 0) poll(&pf, 1, 1000);
		r = web_fetch_read(&fetch);
		if (r == 2) {
			fd = open(out, O_RDONLY);	/* read-only: every write fails */
			web_fetch_sink(&fetch, fd);
		}
	}
	CHECK(r == 1 && fetch.sink_error == EBADF && fetch.fd < 0 && fetch.pid < 0, "a write that fails ends it: %d", fetch.sink_error);
	web_fetch_stop(&fetch);
	if (fd >= 0) close(fd);
	unlink(out);
	unlink(helper);
	char sub[300];
	static const char *const made[] = { ".config/expedition-cookies", ".config" };	/* WEB_COOKIE_DIR */
	for (int i = 0; i < 2; i++) {
		snprintf(sub, sizeof sub, "%s/%s", dir, made[i]);
		rmdir(sub);
	}
	rmdir(dir);
	unsetenv("EXPEDITION_FETCH");
	unsetenv("EXPEDITION_NOSANDBOX");
}

/* FTP (web_url.c, web_ftp.c, web.c): addresses, a server's listing as a
 * page, and names typed without a scheme. */
static void test_ftp(void)
{
	char out[WEB_URL_MAX];
	int guessed = 1;
	CHECK(web_url_scheme("FTP://a.test/") == WEB_FTP, "ftp: is a scheme of its own");
	web_url_typed("ftp.example.org/pub", out, sizeof out, &guessed);
	CHECK(!strcmp(out, "ftp://ftp.example.org/pub") && !guessed, "a name that begins with ftp. is FTP: %s", out);
	web_url_typed("ftp://user:pw@a.test:2121/x y", out, sizeof out, &guessed);
	CHECK(!strcmp(out, "ftp://user:pw@a.test:2121/x%20y"), "an ftp address typed whole: %s", out);
	CHECK(!web_url_resolve("ftp://a.test/pub/mac/", "../../incoming/", out, sizeof out) && !strcmp(out, "ftp://a.test/incoming/"),
	      "links resolve on an ftp page: %s", out);
	CHECK(!web_url_resolve("ftp://a.test/pub/", "Disk%20Copy.sit", out, sizeof out) && !strcmp(out, "ftp://a.test/pub/Disk%20Copy.sit"),
	      "a file in the folder: %s", out);

	static const char unix_list[] =
		"total 24\r\n"
		"drwxr-xr-x    2 ftp      ftp          4096 Jan 01  2020 .\r\n"
		"drwxr-xr-x    9 ftp      ftp          4096 Jan 01  2020 ..\r\n"
		"drwxr-xr-x    2 ftp      ftp          4096 Mar 14 09:26 info-mac\r\n"
		"-rw-r--r--    1 ftp      ftp        349184 Feb  3  1997 MacsBug 6.6.3.sit\r\n"
		"-rw-r--r--    1 owner   2048 Dec 31 23:59 no-group.txt\r\n"
		"lrwxrwxrwx    1 ftp      ftp            11 Jan 01  2020 latest -> info-mac/new\r\n"
		"-rw-r--r--    1 ftp      ftp            12 Jan 01  2020 <b>\"bold\"</b>&x#y?z\r\n"
		"-rw-r--r--    1 ftp      ftp      52428800 Jan 01  2020 big.img\r\n"
		"a line the server meant for people <i>\r\n";
	size_t n = 0;
	char *page = web_ftp_page("ftp://a.test/pub/", unix_list, sizeof unix_list - 1, &n);
	CHECK(page && n == strlen(page), "a listing makes a page");
	if (page) {
		CHECK(strstr(page, "<a href=\"info-mac/\">info-mac/</a>"), "a folder links to itself with a slash");
		CHECK(strstr(page, "<a href=\"MacsBug%206.6.3.sit\">MacsBug 6.6.3.sit</a></td><td align=right>341 K</td><td>Feb 3 1997</td>"),
		      "a file, its size and its date: %s", strstr(page, "MacsBug") ? strstr(page, "MacsBug") : page);
		CHECK(strstr(page, "<a href=\"no-group.txt\">no-group.txt</a></td><td align=right>2 K"), "a line without a group");
		CHECK(strstr(page, "<a href=\"latest\">latest</a>") && !strstr(page, "info-mac/new"), "a link by its own name only");
		CHECK(strstr(page, "<a href=\"%3Cb%3E%22bold%22%3C%2Fb%3E%26x%23y%3Fz\">&lt;b>&quot;bold&quot;&lt;/b>&amp;x#y?z</a>"),
		      "a name makes neither markup nor another address");
		CHECK(strstr(page, ">50 MB<"), "large sizes in MB");
		CHECK(strstr(page, "<td colspan=3>a line the server meant for people &lt;i></td>"), "a line in no form stays, as text");
		CHECK(!strstr(page, "href=\".\"") && !strstr(page, "href=\"..\"") && !strstr(page, "total 24"), "no . or .. or total");
		CHECK(strstr(page, "<a href=\"../\">Up to the folder above</a>") && strstr(page, "<title>Index of /pub/</title>"), "the way up, and a title");
		free(page);
	}
	static const char dos_list[] =
		"01-31-20  09:26AM       <DIR>          Mac Software\r\n"
		"12-01-2019  11:05PM            1234 readme.txt\r\n";
	page = web_ftp_page("ftp://b.test/", dos_list, sizeof dos_list - 1, &n);
	CHECK(page && strstr(page, "<a href=\"Mac%20Software/\">Mac Software/</a>") &&
	      strstr(page, "<a href=\"readme.txt\">readme.txt</a></td><td align=right>1 K</td><td>12-01-2019 11:05PM") &&
	      !strstr(page, "Up to the folder above"), "a listing as DOS wrote it, at the top of the server");
	free(page);
	page = web_ftp_page("ftp://b.test/empty/", "total 0\n", 8, &n);
	CHECK(page && strstr(page, "The folder is empty."), "an empty folder says so");
	free(page);
	page = web_ftp_page("ftp://b.test/u/", "-rw-r--r-- 1 a a 3 Jan 1 2020 caf\xc3\xa9\n", 37, &n);
	CHECK(page && strstr(page, "charset=\"utf-8\"") && strstr(page, "caf%C3%A9"), "UTF-8 names are UTF-8");
	free(page);
	page = web_ftp_page("ftp://b.test/l/", "-rw-r--r-- 1 a a 3 Jan 1 2020 caf\xe9\n", 35, &n);
	CHECK(page && strstr(page, "iso-8859-1") && strstr(page, "caf%E9"), "and the rest Latin-1");
	free(page);
	/* garbage of every length must not break it */
	char junk[600];
	for (int round = 0; round < 300; round++) {
		size_t jn = (size_t)(rand() % (int)sizeof junk);
		for (size_t i = 0; i < jn; i++) junk[i] = (char)(round & 1 ? "drwx- 0123456789 JanFeb:<>\n\r"[rand() % 27] : rand());
		page = web_ftp_page("ftp://c.test/x/", junk, jn, &n);
		CHECK(page && n == strlen(page), "a damaged listing, round %d", round);
		free(page);
	}

	/* The view: the helper's listing is shown as a page of links. */
	web_init(&web, 2 << 20);
	web_resize(&web, W, H);
	web_open(&web, "ftp://a.test/pub/");
	CHECK(web.loading && !strcmp(web.req.url, "ftp://a.test/pub/"), "an ftp address is fetched");
	web_page(&web, "ftp://a.test/pub/", WEB_FTP_LISTING, strdup(unix_list), sizeof unix_list - 1, 0);
	/* (links as the page wrote them: web.c resolves them on its base) */
	CHECK(!strcmp(web_title(&web), "Index of /pub/") && link_named("info-mac/") >= 0 &&
	      link_named("MacsBug%206.6.3.sit") >= 0 && link_named("../") >= 0 && !strcmp(web.doc.base, "ftp://a.test/pub/"),
	      "the folder's page: %s on %s", web_title(&web), web.doc.base);
	CHECK(strstr(all_text(&web.doc), "MacsBug 6.6.3.sit") && strstr(all_text(&web.doc), "<b>\"bold\"</b>&x#y?z"),
	      "its text, names as they are");
	/* a page of the web that calls itself a listing is not made one */
	web_open(&web, "http://a.test/fake");
	web_page(&web, "http://a.test/fake", WEB_FTP_LISTING, strdup(unix_list), sizeof unix_list - 1, 0);
	CHECK(link_named("info-mac/") < 0, "only an ftp address has its listing made a page");

	/* Words that look like a name: searched for when there is no server. */
	web_open(&web, "node.js");
	CHECK(web.loading && !strcmp(web.req.url, "https://node.js/"), "a dotted word is tried as a name first: %s", web.req.url);
	int flags = web_failed(&web, web.req.url, WEB_NO_SERVER "node.js could be found. Check the address and the network.");
	CHECK(flags & WEB_GO && !strcmp(web.req.url, WEB_SEARCH "?q=node.js"), "and searched for when there is no such server: %s", web.req.url);
	web_open(&web, "example.org");
	flags = web_failed(&web, web.req.url, "The server example.org did not answer.");
	CHECK(flags & WEB_GO && !strcmp(web.req.url, "http://example.org/"), "a server that is there but silent: plain http next: %s", web.req.url);
	flags = web_failed(&web, web.req.url, WEB_NO_SERVER "example.org could be found.");
	CHECK(!(flags & WEB_GO) && !strcmp(web_title(&web), "Page not opened"), "a whole address is not searched for: %s", web_title(&web));
	web_open(&web, "http://typo.test/");
	flags = web_failed(&web, web.req.url, WEB_NO_SERVER "typo.test could be found.");
	CHECK(!(flags & WEB_GO), "nor one typed with its scheme");

	/* A server that hung up in the TLS handshake (Cloudflare's, after
	 * about 15 s): its page can still be read through FrogFind. */
	web_open(&web, "https://www.example.com/news/today");
	web_failed(&web, web.req.url, WEB_HUNG_UP " (www.example.com). Some servers give a computer about 15 seconds.");
	const char *reader = "https" WEB_FROGFIND_READ "https%3A%2F%2Fwww.example.com%2Fnews%2Ftoday";
	CHECK(link_named(reader) >= 0, "a server that hung up in the handshake: FrogFind's reader is offered: %s", all_text(&web.doc));
	CHECK(!web.loading, "and only offered: nothing is sent to FrogFind unasked");
	web_open(&web, "https://www.example.com/");
	web_failed(&web, web.req.url, "A secure connection to www.example.com could not be made (x).");
	CHECK(link_named("https" WEB_FROGFIND_READ "https%3A%2F%2Fwww.example.com%2F") < 0, "not for another failure");
	web_open(&web, "https://printer.local/");
	web_failed(&web, web.req.url, WEB_HUNG_UP " (printer.local).");
	CHECK(!strstr(all_text(&web.doc), "FrogFind"), "nor for a server of the local network");
}

/* Signing in (web.c, web_fetch.c): a server that asks for a name and a
 * password gets them from Expedition's own page, and from then on gets
 * them, and no other server does. */
static void test_signin(void)
{
	web_init(&web, 2 << 20);
	web_resize(&web, W, H);
	web_open(&web, "http://router.test/admin/");
	int flags = web_login_asked(&web, "http://router.test/admin/", "Router \"admin\" <b>", 0);
	CHECK(!strcmp(web.url, "about:signin") && !strcmp(web_title(&web), "Sign in to router.test") && !web.loading,
	      "the sign-in page: %s, %s", web.url, web_title(&web));
	CHECK(strstr(all_text(&web.doc), "Router \"admin\" <b>") && strstr(all_text(&web.doc), "not secure"),
	      "it names what the server asked for, as text, and that the connection is not secure");
	CHECK(web.focus > 0 && web.doc.controls[web.focus - 1].type == WC_TEXT, "the name field has the keys");
	CHECK(!web_login_for(&web, "http://router.test/admin/"), "nothing is kept before it is given");
	type("anders");
	key(15, 0)	/* Tab */;
	type("s\x8e""cret");	/* MacRoman e acute */
	CHECK(web.focus > 0 && web.doc.controls[web.focus - 1].type == WC_PASSWORD, "Tab: the password field");
	key(15, DESK_MOD_SHIFT);
	CHECK(web.doc.controls[web.focus - 1].type == WC_TEXT && !strcmp(web.doc.controls[web.focus - 1].edit, "anders"), "Shift-Tab: back to the name");
	key(15, 0);
	flags = key(28, 0)	/* Return */;
	CHECK(flags & WEB_GO && !strcmp(web.req.url, "http://router.test/admin/") && !web.req.post,
	      "Return asks for the page again: %s", web.req.url);
	const char *cred = web_login_for(&web, "http://router.test/other/page?x");
	CHECK(cred && !strcmp(cred, "basic\nanders\ns\xc3\xa9" "cret\n"), "kept for the server, in UTF-8: %s", cred ? cred : "(none)");
	CHECK(web_login_for(&web, "http://ROUTER.test/") && web_login_for(&web, "http://user@router.test/"), "whatever the case of its name");
	CHECK(!web_login_for(&web, "https://router.test/") && !web_login_for(&web, "http://router.test:8080/") &&
	      !web_login_for(&web, "http://other.test/") && !web_login_for(&web, "ftp://router.test/"),
	      "and for no other scheme, port or server");
	web_page(&web, "http://router.test/admin/", "text/html", strdup("<title>Admin</title><p>in"), 25, 0);
	CHECK(!strcmp(web_title(&web), "Admin") && web.hist_n == 2 && !strcmp(web.hist[1].url, "http://router.test/admin/"),
	      "the page takes the sign-in page's place in history: %d %s", web.hist_n, web.hist[web.hist_n - 1].url);
	/* not taken: asked again, saying so */
	web_open(&web, "http://router.test/admin/");
	web_login_asked(&web, "http://router.test/admin/", "Router", 0);
	CHECK(strstr(all_text(&web.doc), "did not take"), "a second refusal says the name and password were not taken");
	/* a secure server's page does not warn */
	web_open(&web, "https://files.test/");
	web_login_asked(&web, "https://files.test/", "Files", 1);
	CHECK(!strstr(all_text(&web.doc), "not secure"), "no warning over https");
	key(28, 0)	/* Return */;
	CHECK(web_login_for(&web, "https://files.test/") && !strncmp(web_login_for(&web, "https://files.test/"), "digest\n\n\n", 9),
	      "kept to be sent as the server asked, by Digest");
	/* the page is Expedition's own: a network page's form cannot reach it */
	web_open(&web, "http://evil.test/");
	web_page(&web, "http://evil.test/", "text/html",
		 strdup("<form action=\"about:signin\"><input name=user value=x><input name=pass value=y><input type=submit></form>"), 96, 0);
	web.focus = 1;
	flags = key(28, 0)	/* Return */;
	CHECK(!strstr(web.req.url, "about:") && !web_login_for(&web, "http://evil.test/"), "a page's form to about:signin keeps nothing");
	for (int i = 0; i < WEB_LOGINS + 2; i++) {
		char u[64];
		snprintf(u, sizeof u, "http://h%d.test/", i);
		web_login_asked(&web, u, "x", 0);
		flags = key(28, 0)	/* Return */;
	}
	CHECK(web_login_for(&web, "http://h5.test/") && !web_login_for(&web, "http://h0.test/"), "the oldest is forgotten when there are too many");

	/* The helper gets them on its standard input, before a form's body. */
	char dir[] = "/tmp/test_web_auth.XXXXXX", helper[200];
	if (!mkdtemp(dir)) return;
	snprintf(helper, sizeof helper, "%s/helper", dir);
	FILE *f = fopen(helper, "w");
	fprintf(f, "#!/bin/sh\nprintf 'status 401\\nauth digest Router\\n\\n'\necho \"args $*\"\ncat\n");
	fclose(f);
	chmod(helper, 0755);
	setenv("EXPEDITION_FETCH", helper, 1);
	setenv("EXPEDITION_NOSANDBOX", "1", 1);
	setenv("HOME", dir, 1);
	web_fetch_init();
	web_confine_start(web_fetch_helper(), web_fetch_jar());
	WebFetch fetch;
	CHECK(!web_fetch_start(&fetch, "http://router.test/", "a=1", NULL, 4096, WEB_NO_COOKIES, "basic\nanders\npw\n"), "started: %s", fetch.error);
	for (int spins = 0; spins < 100000 && !web_fetch_read(&fetch); spins++) {
		struct pollfd pf = { fetch.fd, POLLIN, 0 };
		poll(&pf, 1, 1000);
	}
	CHECK(fetch.status == 401 && !strcmp(fetch.realm, "Router") && fetch.digest, "the reply asks, by Digest: %d %s", fetch.status, fetch.realm);
	CHECK(fetch.n - fetch.body == strlen("args -p -u http://router.test/\nbasic\nanders\npw\na=1") &&
	      !memcmp(fetch.buf + fetch.body, "args -p -u http://router.test/\nbasic\nanders\npw\na=1", fetch.n - fetch.body),
	      "-u, and the name and password first on standard input: %.*s", (int)(fetch.n - fetch.body), fetch.buf + fetch.body);
	web_fetch_stop(&fetch);
	CHECK(web_fetch_start(&fetch, "ftp://router.test/", NULL, NULL, 4096, WEB_NO_COOKIES, "a\nb\n"), "none to an FTP server");
	unlink(helper);
	char sub[300];
	static const char *const made[] = { ".config/expedition-cookies", ".config" };
	for (int i = 0; i < 2; i++) {
		snprintf(sub, sizeof sub, "%s/%s", dir, made[i]);
		rmdir(sub);
	}
	rmdir(dir);
	unsetenv("EXPEDITION_FETCH");
	unsetenv("EXPEDITION_NOSANDBOX");
}

/* The order the application starts in (web_app.c): the window and its home
 * page first, then the confinement, and only then the bookmarks and the
 * reason Expedition is not confined, if there is one. */
static void test_start_order(void)
{
	web_init(&web, 2 << 20);
	web_resize(&web, 620, 440);
	CHECK(!strcmp(web.url, "about:home") && link_named("http://first.test/") < 0, "the home page before the bookmarks are read");
	web_set_bookmarks(&web, "http://first.test/\tFirst site\n", 30);
	web_home_notice = "Expedition is not confined: no Landlock.";
	int flags = web_home_again(&web);
	CHECK(flags & WEB_REDRAW && !(flags & WEB_GO), "the home page is made again: %x", flags);
	CHECK(!strcmp(web.url, "about:home") && web.hist_n == 1 && web.hist_at == 0 && !web.loading,
	      "in its place in history: %d entries, at %d", web.hist_n, web.hist_at);
	CHECK(link_named("http://first.test/") >= 0 && strstr(all_text(&web.doc), "First site"),
	      "the first home page lists the bookmarks that were read after it was made");
	CHECK(strstr(all_text(&web.doc), "is not confined: no Landlock"), "and says why Expedition is not confined");
	web_home_notice = NULL;
	/* scrolled, it stays where it is (in a window too low for the page) */
	web_resize(&web, 300, 120);
	web.sy = 40;
	web_home_again(&web);
	CHECK(web.sy == 40 && web.hist_n == 1 && !strstr(all_text(&web.doc), "not confined"), "made again where it was scrolled to: %d", web.sy);
	web.sy = 0;
	web_resize(&web, 620, 440);

	/* An address or a file on the command line is being opened: that
	 * request stands, and Back makes the home page with the bookmarks. */
	flags = web_open(&web, "http://asked.test/");
	CHECK(flags & WEB_GO && web.loading, "an address asked for at the start");
	web_set_bookmarks(&web, "http://second.test/\tSecond\n", 27);
	flags = web_home_again(&web);
	CHECK(!flags && web.loading && !strcmp(web.req.url, "http://asked.test/") && web.req.at < 0,
	      "the page on its way is left alone: %x %s", flags, web.req.url);
	web_page(&web, "http://asked.test/", "text/html", strdup("<p>asked"), 8, 0);
	CHECK(!strcmp(web.url, "http://asked.test/") && web.hist_n == 2, "it arrives as the second entry: %d", web.hist_n);
	CHECK(!web_home_again(&web) && !strcmp(web.url, "http://asked.test/"), "another page in view is not replaced by the home page");
	key(26, DESK_MOD_META);	/* Command-[ */
	CHECK(!strcmp(web.url, "about:home") && link_named("http://second.test/") >= 0, "Back shows the home page with the bookmarks: %s", web.url);
	web_close(&web);
}

/* Expedition's File menu items (web_app.c sends them, the desktop puts
 * them in its File menu and About in the Apple menu): each pick does what
 * its key does, once; Save As is a field of its own with rules for the
 * name; about:expedition is Expedition's own page. */
static int menu(int item)
{
	struct desk_event e = { .kind = DESK_EV_MENU, .code = DESK_MENU_APP + item };
	Rect damage;
	return web_event(&web, &surf, &e, &damage);
}
static int save_name_ok(const char *typed, char *out, size_t size)
{
	snprintf(web.save_as, sizeof web.save_as, "%s", typed);
	return web_save_as_name(&web, out, size);
}
static void test_menus(void)
{
	surface_init(&surf, pix, W, H, SW);
	web_init(&web, 2 << 20);
	web_resize(&web, W, H);
	char name[WEB_SAVE_NAME];
	/* a page to save */
	char *page = strdup("<title>Quay</title><p>The quay.");
	web_open(&web, "http://example.test/dir/quay.html");
	web_page(&web, "http://example.test/dir/quay.html", "text/html", page, strlen(page), 0);
	int flags = menu(WEB_MENU_LOCATION);
	CHECK(flags & WEB_REDRAW && web.focus == -1 && web.select_all, "Open Location... is Command-L: the address, chosen");
	key(1, 0);
	CHECK((menu(WEB_MENU_SAVE) & (WEB_SAVE | WEB_SAVE_AS)) == WEB_SAVE, "Save is Command-S");
	CHECK((key(31, DESK_MOD_META) & (WEB_SAVE | WEB_SAVE_AS)) == WEB_SAVE, "and Command-S still saves from the keyboard");
	/* Save As: the field, with the name Save would use */
	flags = menu(WEB_MENU_SAVE_AS);
	CHECK(!(flags & (WEB_SAVE | WEB_SAVE_AS)) && web.focus == -3 && !strcmp(web.save_as, "quay.html") &&
	      strstr(web.status, "Downloads/Expedition"), "Save As... opens a name field with Save's name: %s", web.save_as);
	web_draw(&web, &surf);
	shot("30-save-as");
	CHECK(!(type("x") & (WEB_SAVE | WEB_SAVE_AS)) && !strcmp(web.save_as, "quay.htmlx"), "typing edits the name, saves nothing");
	flags = key(14, 0);	/* Backspace */
	flags = key(28, 0);	/* Return */
	CHECK(flags & WEB_SAVE_AS && web.focus == -3, "Return asks to save under the name; the field stays until it is saved");
	CHECK(web_save_as_name(&web, name, sizeof name) && !strcmp(name, "quay.html"), "under the name typed: %s", name);
	web_saved_as(&web);
	CHECK(web.focus == 0 && !strcmp(web.addr, web.url), "once saved the address is back");
	/* the rules for a name */
	CHECK(!save_name_ok("", name, sizeof name) && strstr(web.status, "Type a name"), "an empty name is refused");
	CHECK(!save_name_ok("   ", name, sizeof name), "and one of spaces");
	CHECK(!save_name_ok("../x", name, sizeof name) && strstr(web.status, "/"), "a name with a / is refused");
	CHECK(!save_name_ok("a/b", name, sizeof name), "anywhere in it");
	CHECK(!save_name_ok(".profile", name, sizeof name) && strstr(web.status, "hidden"), "a hidden name is refused");
	CHECK(!save_name_ok("..", name, sizeof name), "and so are . and ..");
	CHECK(!save_name_ok("a\tb", name, sizeof name), "and control characters");
	CHECK(save_name_ok("My page.html", name, sizeof name) && !strcmp(name, "My page.html"), "a plain name is taken as it is");
	CHECK(save_name_ok("Caf\x8e", name, sizeof name) && !strcmp(name, "Caf\xc3\xa9"), "MacRoman becomes UTF-8: %s", name);
	char small[4];
	CHECK(!save_name_ok("abcdef", small, sizeof small), "a name too long for the buffer is refused");
	/* Escape cancels, Shift-Command-S opens it too */
	flags = key(31, DESK_MOD_META | DESK_MOD_SHIFT);
	CHECK(!(flags & (WEB_SAVE | WEB_SAVE_AS)) && web.focus == -3, "Shift-Command-S is Save As");
	key(1, 0);
	CHECK(web.focus == 0 && !strcmp(web.addr, web.url), "Esc cancels Save As");
	/* a Save As field and a dot at the start: Return refuses, the field stays */
	menu(WEB_MENU_SAVE_AS);
	snprintf(web.save_as, sizeof web.save_as, ".x");
	flags = key(28, 0);
	CHECK(!(flags & WEB_SAVE_AS) && web.focus == -3 && strstr(web.status, "hidden"), "Return with a refused name says why and stays");
	key(1, 0);
	/* About */
	flags = menu(WEB_MENU_ABOUT);
	CHECK(!(flags & WEB_GO) && !strcmp(web.url, WEB_ABOUT_PAGE) && has(&web.doc, "no JavaScript") && has(&web.doc, "confined") &&
	      has(&web.doc, "libcurl " WEB_LIBCURL) && has(&web.doc, "Mbed TLS " WEB_MBEDTLS) && has(&web.doc, "zlib " WEB_ZLIB) &&
	      has(&web.doc, "version 2 or later"), "About Expedition shows about:expedition");
	CHECK(!strcmp(web_title(&web), "About Expedition"), "titled About Expedition: %s", web_title(&web));
	CHECK(link_named("file:///usr/share/doc/curl/COPYING") >= 0, "with the licences in /usr/share/doc");
	web_draw(&web, &surf);
	shot("31-about");
	/* a page from the network may link to it: it only shows itself */
	page = strdup("<a href=\"about:expedition\">about</a>");
	web_open(&web, "http://evil.test/");
	web_page(&web, "http://evil.test/", "text/html", page, strlen(page), 0);
	flags = web_open(&web, "about:expedition");
	CHECK(!(flags & (WEB_GO | WEB_SAVE | WEB_SAVE_AS | WEB_BOOKMARKS | WEB_PREFS)) && !strcmp(web.url, WEB_ABOUT_PAGE),
	      "a link to it changes nothing");
	/* the versions are those the helper is built with */
	FILE *f = fopen("../tools/linux-apps/git.sh", "r");
	if (f) {
		static char sh[16384];
		size_t n = fread(sh, 1, sizeof sh - 1, f);
		sh[n] = 0;
		fclose(f);
		CHECK(strstr(sh, "curl-" WEB_LIBCURL ".tar") && strstr(sh, "mbedtls-" WEB_MBEDTLS ".tar") &&
		      strstr(sh, "zlib-" WEB_ZLIB ".tar"), "about:expedition names the libraries git.sh builds");
	}
	web_close(&web);
}

/* The faces: families from style sheets, <font face> and elements, and
 * each face measured as it is drawn. */
static int family_of(const WebItem *it) { return it ? it->style & WS_FAMILY : -1; }

static void test_fonts(const char *pages)
{
	static const struct { const char *list; int fam; } lists[] = {
		{ "Georgia, serif", FAM_SERIF }, { "\"Times New Roman\", Times", FAM_SERIF }, { "'Palatino Linotype'", FAM_SERIF },
		{ "Garamond", FAM_SERIF }, { "Cambria", FAM_SERIF }, { "Book Antiqua", FAM_SERIF }, { "serif", FAM_SERIF },
		{ "Noto Serif, Georgia", FAM_SERIF }, { "Consolas, monospace", FAM_MONO }, { "Courier New", FAM_MONO },
		{ "ui-monospace, SFMono-Regular", FAM_MONO }, { "Lucida Console", FAM_MONO }, { "Menlo", FAM_MONO },
		{ "Monaco", FAM_MONO }, { "Fira Code", FAM_MONO }, { "DejaVu Sans Mono", FAM_MONO },
		{ "Arial, Helvetica, sans-serif", FAM_SANS }, { "Verdana", FAM_SANS }, { "system-ui", FAM_SANS },
		{ "-apple-system, BlinkMacSystemFont, 'Segoe UI'", FAM_SANS }, { "Source Sans Pro", FAM_SANS },
		{ "Unheard Of, Tahoma", FAM_SANS }, { "  TIMES  ,  arial", FAM_SERIF }, { "Fancy Script, cursive", -1 },
		{ "", -1 }, { ",,,", -1 }, { "\"\"", -1 },
	};
	for (unsigned i = 0; i < sizeof lists / sizeof lists[0]; i++)
		CHECK(css_family(lists[i].list) == lists[i].fam, "font-family %s: %d", lists[i].list, css_family(lists[i].list));

	size_t n;
	char *body = slurp(pages, "fonts.html", &n);
	WebStyles ws = { .width = 600, .max = 1 << 20 };
	WebDoc d;
	web_parse(&d, "http://example.test/fonts.html", "text/html", body, n, 1 << 20, &ws);
	static const struct { const char *text; int fam; } want[] = {
		{ "Serif heading", WS_SERIF }, { "Serif body", WS_SERIF }, { "Bold serif", WS_SERIF }, { "Italic serif", WS_SERIF },
		{ "Sans heading", 0 }, { "Sans body", 0 }, { "code words", WS_MONO }, { "kbd", WS_MONO }, { "samp", WS_MONO },
		{ "tt words", WS_MONO }, { "var words", 0 }, { "Mono heading", WS_MONO }, { "Mono body", WS_MONO },
		{ "Bold mono", WS_MONO }, { "pre text", WS_MONO }, { "Sans by its list", 0 }, { "Shorthand words", WS_SERIF },
		{ "Spaced shorthand", WS_MONO }, { "Unknown family", WS_SERIF }, { "Font face words", WS_SERIF },
		{ "Courier face", WS_MONO }, { "span words", WS_SERIF }, { "serif code", WS_MONO }, { "Proportional pre", WS_SERIF },
	};
	for (unsigned i = 0; i < sizeof want / sizeof want[0]; i++)
		CHECK(family_of(item_with(&d, want[i].text)) == want[i].fam, "\"%s\" in family %x: %x", want[i].text, want[i].fam,
		      family_of(item_with(&d, want[i].text)));
	const WebItem *it = item_with(&d, "Serif heading");
	CHECK(it && it->style & WS_BIG && it->style & WS_BOLD, "the serif heading is big and bold");
	it = item_with(&d, "Shorthand words");
	CHECK(it && it->style & WS_BOLD && it->style & WS_ITALIC && !(it->style & WS_BIG), "font: italic bold 12px/1.5 ...");
	it = item_with(&d, "pre text");
	CHECK(it && it->style & WS_PRE, "<pre> is kept as written");
	it = item_with(&d, "var words");
	CHECK(it && it->style & WS_ITALIC, "<var> is slanted");

	/* Measured as drawn: each fragment is as wide as its characters' advances
	 * in its face, and drawing them moves the pen exactly that far. */
	WebLayout l = { 0 };
	web_layout(&l, &d, 560);
	check_layout(&l, &d, 560, "fonts.html");
	int bad = 0, faces = 0;
	for (int i = 0; i < l.n_frags; i++) {
		const WebFrag *f = &l.frags[i];
		const WebItem *fi = &d.items[f->item];
		if (f->asc < 0 || fi->kind != WI_TEXT) continue;
		int face = web_face(fi->style), w = 0;
		for (uint32_t k = 0; k < f->len; k++) w += l.cw[face][(unsigned char)d.pool[f->text + k]];
		if (w != f->w) bad++;
		if (web_face_bundled(face)) {
			faces |= 1 << face;
			uint8_t tmp[64 * 40];
			Surface t;
			memset(tmp, 0, sizeof tmp);
			surface_init(&t, tmp, 64, 40, 64);
			if (web_face_draw(&t, face, 3, 30, (const unsigned char *)d.pool + f->text, (int)f->len, 1, l.cw[face]) - 3 != w) bad++;
		}
	}
	CHECK(!bad, "%d fragments measured otherwise than drawn", bad);
	CHECK(faces == (1 << 3 | 1 << 4 | 1 << 5 | 1 << 7 | 1 << 8 | 1 << 9 | 1 << 10),
	      "the page uses the faces it asks for: %x", faces);
	/* <pre> in Mono: its columns line up by whole characters */
	const WebFrag *a = frag_with(&l, &d, "pre text"), *b = frag_with(&l, &d, "columns");
	CHECK(a && b && a->x == b->x && a->w == b->w && a->w == 34 * l.cw[8]['0'], "<pre> lines up in columns");
	web_layout_free(&l);
	web_doc_free(&d);

	/* Every bundled face: the tables agree with the strike, Mono is of one
	 * width, every character has ink but the blanks, and the ink stays in
	 * the line that the layout gives the face. */
	for (int face = 0; face < WEB_FACES; face++) {
		if (!web_face_bundled(face)) continue;
		uint8_t cw[256], tmp[80 * 60];
		web_face_widths(face, cw);
		int big = face & 2, asc = big ? 20 : 10, h = big ? 30 : 15, wide = 0, blank = 0, out = 0;
		for (int c = 32; c < 256; c++) {
			if (face >= 8 && cw[c] != cw['0']) wide++;
			unsigned char ch = (unsigned char)c;
			Surface t;
			memset(tmp, 0, sizeof tmp);
			surface_init(&t, tmp, 80, 60, 80);
			web_face_draw(&t, face, 20, 20 + asc, &ch, 1, 1, cw);
			int ink = 0;
			for (int y = 0; y < 60; y++)
				for (int x = 0; x < 80; x++)
					if (tmp[y * 80 + x]) {
						ink++;
						/* accents on capitals may reach above the line */
						if (y >= 20 + h || y < 20 - (big ? 8 : 4)) out++;
					}
			if (!ink && c != ' ' && c != 0xca) blank++;
		}
		CHECK(!wide && !blank && !out, "face %d: %d of other widths, %d blank, %d pixels off the line", face, wide, blank, out);
	}

	/* Plain text is in Mono */
	static const char plain[] = "plain text\nin two lines\n";
	web_parse(&d, "http://example.test/a.txt", "text/plain", plain, sizeof plain - 1, 1 << 20, NULL);
	it = item_with(&d, "plain text");
	CHECK(d.kind == 2 && it && it->style & WS_MONO && it->style & WS_PRE, "plain text in Mono: kind %d", d.kind);
	web_doc_free(&d);

	if (shots) {
		surface_init(&surf, pix, W, H, SW);
		web_init(&web, 2 << 20);
		web_resize(&web, W, H);
		web_open(&web, "http://example.test/fonts.html");
		web_page(&web, "http://example.test/fonts.html", "text/html", body, n, 0);
		web_draw(&web, &surf);
		shot("20-fonts");
		web.sy = web.lay.height - (H - WEB_TOOLBAR_H - WEB_STATUS_H);
		web_draw(&web, &surf);
		shot("21-fonts-end");
		body = NULL;
		web_close(&web);
	}
	free(body);
}

int main(int argc, char **argv)
{
	if (argc < 3) return 2;
	shots = argc > 3 ? argv[3] : NULL;
	palette_init();
	CHECK(!web_html_selfcheck(), "the tag table is out of order at entry %d", web_html_selfcheck());
	test_urls();
	test_parse(argv[1]);
	test_css(argv[1]);
	test_tables(argv[1]);
	test_css_edges(argv[2]);
	test_table_limits();
	test_table_depth();
	test_garbage(argv[1]);
	test_reader(argv[1]);
	test_reader_rules(argv[1]);
	test_reading(argv[1], argv[2]);
	test_view(argv[1], argv[2]);
	test_toolbar();
	test_browse(argv[1]);
	test_select_edges();
	test_files_edges();
	test_together(argv[2]);
	test_start_order();
	test_menus();
	test_fonts(argv[1]);
	test_downloads();
	test_ftp();
	test_signin();
	if (failures) {
		printf("test_web: %d failures\n", failures);
		return 1;
	}
	printf("test_web: ok\n");
	return 0;
}
