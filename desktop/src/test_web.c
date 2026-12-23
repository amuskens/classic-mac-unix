/*
 * test_web.c - host test of Expedition (web.h) without a desktop or a
 * network: test_web PAGES PICS [SHOTS]. Reads the pages in
 * desktop/tests/web, drives the view with events, plays the
 * application's part by handing it replies, and checks what it draws.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "finder.h"
#include "web.h"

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
	web_url_typed("about:home", out, sizeof out, &guessed);
	CHECK(!strcmp(out, "about:home"), "typed about: %s", out);
	CHECK(web_url_same_page("http://a/b#c", "http://a/b") && !web_url_same_page("http://a/b", "http://a/c"), "same page");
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
	flags = click(130, 12);	/* Home */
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
	test_table_limits();
	test_table_depth();
	test_garbage(argv[1]);
	test_view(argv[1], argv[2]);
	if (failures) {
		printf("test_web: %d failures\n", failures);
		return 1;
	}
	printf("test_web: ok\n");
	return 0;
}
