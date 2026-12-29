/*
 * web.c - Expedition's window contents (web.h): the toolbar and the
 * address, the page with its scroll bar, links, form fields and history.
 * It asks the application (web_app.c) for what the network must bring,
 * so that the tests can drive it without a network or a desktop.
 */
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "doc.h"
#include "finder.h"
#include "web.h"
#include "web_local.h"
#include "web_toolbar.h"

/* Linux input key codes (linux/input.h), so that this file also builds
 * for the host tests on other systems. */
enum {
	KEY_ESC = 1, KEY_BACKSPACE = 14, KEY_TAB = 15, KEY_R = 19, KEY_U = 22, KEY_LEFTBRACE = 26, KEY_RIGHTBRACE = 27,
	KEY_ENTER = 28, KEY_S = 31, KEY_D = 32, KEY_F = 33, KEY_G = 34, KEY_L = 38, KEY_B = 48, KEY_DOT = 52, KEY_SPACE = 57, KEY_KPENTER = 96, KEY_HOME = 102, KEY_UP = 103,
	KEY_PAGEUP = 104, KEY_LEFT = 105, KEY_RIGHT = 106, KEY_END = 107, KEY_DOWN = 108, KEY_PAGEDOWN = 109,
	KEY_DELETE = 111
};

enum { KEY_E = 18, KEY_I = 23 };

enum { STEP = 30 };

static const char home_top[] =
	"<title>Expedition</title>"
	"<h1>Expedition</h1>"
	"<p>Type an address in the field above and press Return. Words that are not an address are looked up.</p>"
	"<form action=\"" WEB_SEARCH "\"><input name=q size=36> <input type=submit value=Search></form>";
static const char home_page[] =
	"<h3>Places that suit a small Mac</h3>"
	"<ul>"
	"<li><a href=\"https://en.wikipedia.org/wiki/Main_Page\">Wikipedia</a>"
	"<li><a href=\"https://text.npr.org/\">NPR, text only</a>"
	"<li><a href=\"https://lite.cnn.com/\">CNN Lite</a>"
	"<li><a href=\"https://news.ycombinator.com/\">Hacker News</a>"
	"<li><a href=\"http://68k.news/\">68k.news</a>"
	"<li><a href=\"http://frogfind.com/\">FrogFind</a>"
	"<li><a href=\"https://www.gutenberg.org/\">Project Gutenberg</a>"
	"</ul>"
	"<p>Expedition shows a page's text, links, pictures, tables and simple forms, in the colours its style "
	"sheets give. It runs no scripts, so pages that are built by a script stay empty.</p>"
	"<p><b>Reading:</b> Command-E is the reader view: the page without its menus, side bars and footers, "
	"for every page until it is pressed again. A page that scripts were to build offers a link to read it "
	"through FrogFind, and Shift-Command-E sends any page of the public network there. Command-I turns pictures off and on; "
	"while they are off, a click on a picture's box fetches that one.</p>"
	"<p><b>Keys:</b> Command-L address, Command-R reload, Command-[ back, Command-] forward, "
	"Command-F find, Command-G find again, Command-D bookmark the page, Command-B bookmarks, "
	"Command-U the page's source, Command-S save in Downloads/Expedition (Shift-Command-S under another name). "
	"Space and the arrows scroll, Esc stops. Drag across text to select it.</p>";

/* about:expedition, File > About Expedition (Apple menu). The libraries
 * are those tools/linux-apps/git.sh builds (test_web checks the versions). */
static const char about_page[] =
	"<title>About Expedition</title>"
	"<h1>Expedition</h1>"
	"<p>A small web browser for the Copland OS desktop. It shows a page's text, links, pictures, tables and "
	"simple forms, in the colours and sizes its style sheets give.</p>"
	"<p>It runs no JavaScript and no other scripts, plug-ins or video: a page that a script builds stays "
	"empty (Shift-Command-E reads it through FrogFind).</p>"
	"<p>It is confined: before it reads a page it shuts itself in, so that it can write only in "
	"~/Downloads/Expedition and its own folders in ~/.config, start no program, and reach the network only through "
	"its helper.</p>";
static const char about_end[] =
	"<p>Its helper fetches with libcurl " WEB_LIBCURL ", Mbed TLS " WEB_MBEDTLS " and zlib " WEB_ZLIB
	" (licences: <a href=\"file:///usr/share/doc/curl/COPYING\">libcurl</a>, "
	"<a href=\"file:///usr/share/doc/mbedtls/LICENSE\">Mbed TLS</a>, "
	"<a href=\"file:///usr/share/doc/zlib/LICENSE\">zlib</a>).</p>"
	"<p>Expedition is free software under the GNU General Public License, version 2 or later. "
	"Its manual is docs/expedition.md in the Copland OS source.</p>"
	"<p><a href=\"about:home\">Home</a></p>";

/* ------------------------------------------------------------ geometry */

static Rect content(const Web *w)
{
	return rect_make(0, WEB_TOOLBAR_H, w->w - WEB_BAR, w->h - WEB_TOOLBAR_H - WEB_STATUS_H);
}

static int max_scroll(const Web *w)
{
	Rect a = content(w);
	int m = w->lay.height - (a.y1 - a.y0);
	return m > 0 ? m : 0;
}

static void clamp_scroll(Web *w)
{
	int m = max_scroll(w);
	if (w->sy > m) w->sy = m;
	if (w->sy < 0) w->sy = 0;
}

enum { B_BACK = 1, B_FWD, B_RELOAD, B_HOME, B_COUNT };

static Rect button(int id)
{
	return rect_make(6 + (id-1)*30, 2, 26, 22);
}

static Rect addr_rect(const Web *w)
{
	int x = 132, r = w->w - 8;
	return rect_make(x, 4, r - x > 40 ? r - x : 40, 18);
}

/* While finding, the address field gives way to the find field; while
 * saving under another name, to the Save As field. */
enum { FIND_LABEL = 34, SAVE_LABEL = 58 };
static Rect find_rect(const Web *w)
{
	Rect r = addr_rect(w);
	r.x0 += w->focus == -3 ? SAVE_LABEL : FIND_LABEL;
	if (r.x1 - r.x0 < 40) r.x1 = r.x0 + 40;
	return r;
}

static int enabled(const Web *w, int id)
{
	if (id == B_BACK) return w->hist_at > 0;
	if (id == B_FWD) return w->hist_at + 1 < w->hist_n;
	return 1;
}

/* ------------------------------------------------------------- drawing */

static void draw_toolbar(const Web *w, Surface *s)
{
	Rect bar = rect_make(0, 0, w->w, WEB_TOOLBAR_H);
	gfx_set_clip(s, bar);
	gfx_fill(s, bar, gfx_screen_bits == 1 ? C_WHITE : C_GRAY1);
	gfx_hline(s, 0, w->w, WEB_TOOLBAR_H - 1, C_BLACK);
	for (int id = 1; id < B_COUNT; id++)
		web_toolbar_button(s, button(id), id == B_RELOAD && w->loading ? WEB_ICON_STOP : id-1,
		                   w->pressed == id && w->press_in, !enabled(w, id));
	if (w->focus == -2 || w->focus == -3) {
		Rect r = addr_rect(w);
		gfx_text(s, r.x0, r.y0 + 13, w->focus == -3 ? "Save as:" : "Find:", C_BLACK, 1);
		web_field_draw(&w->lay, s, find_rect(w), w->focus == -3 ? w->save_as : w->find, 0, 1, w->caret, w->first,
			       w->select_all);
		return;
	}
	web_field_draw(&w->lay, s, addr_rect(w), w->addr, 0, w->focus == -1, w->caret, w->focus == -1 ? w->first : 0,
		       w->focus == -1 && w->select_all);
}

static WebMarks marks(const Web *w)
{
	WebMarks m = { .press_link = w->press_in ? w->press_link : -1, .press_control = w->press_in ? w->press_control : -1,
		       .focus = w->focus > 0 ? w->focus - 1 : -1, .caret = w->caret, .first = w->first,
		       .select_all = w->select_all };
	return m;
}

/* Invert the text between two offsets where it is in view: the
 * selection is drawn so, and changes to it by inverting the difference.
 * Every piece in view must be inverted, or a change drawn as a
 * difference would not match the window drawn afresh: a strip of the
 * view with more pieces than r holds is done in two halves, each
 * inverted only inside itself so that a piece in both is done once. */
enum { INVERT_MAX = 128 };
static Rect invert_text(const Web *w, Surface *s, uint32_t from, uint32_t to, Rect clip)
{
	Rect a = content(w), c = rect_isect(a, clip), box = rect_make(0, 0, 0, 0), r[INVERT_MAX];
	if (from > to) {
		uint32_t t = from;
		from = to;
		to = t;
	}
	if (!s || from == to || rect_empty(c)) return box;
	for (int y = c.y0, h = c.y1 - c.y0; y < c.y1;) {
		if (h > c.y1 - y) h = c.y1 - y;
		int n = web_layout_range(&w->lay, &w->doc, from, to, y - a.y0 + w->sy, y + h - a.y0 + w->sy, r, INVERT_MAX);
		if (n == INVERT_MAX && h > 1) {
			h /= 2;
			continue;
		}
		Rect band = rect_make(c.x0, y, c.x1 - c.x0, h);
		for (int i = 0; i < n; i++) {
			Rect p = rect_isect(band, rect_make(a.x0 + r[i].x0, a.y0 + r[i].y0 - w->sy, r[i].x1 - r[i].x0, r[i].y1 - r[i].y0));
			if (rect_empty(p)) continue;
			gfx_invert(s, p);
			box = rect_empty(box) ? p : rect_union(box, p);
		}
		y += h;
		h = c.y1 - y;
	}
	return box;
}

static void draw_content(const Web *w, Surface *s, Rect clip)
{
	Rect a = content(w);
	WebMarks m = marks(w);
	web_layout_draw(&w->lay, &w->doc, s, a.x0, a.y0 - w->sy, rect_isect(a, clip), &m);
	invert_text(w, s, w->sel_a, w->sel_b, clip);
}

static void draw_status(const Web *w, Surface *s);
Rect web_draw_status(const Web *w, Surface *s)
{
	draw_status(w, s);
	gfx_set_clip(s, rect_make(0, 0, w->w, w->h));
	return rect_make(0, w->h - WEB_STATUS_H, w->w - WEB_BAR, WEB_STATUS_H);
}

static void draw_status(const Web *w, Surface *s)
{
	Rect r = rect_make(0, w->h - WEB_STATUS_H, w->w - WEB_BAR, WEB_STATUS_H);
	char text[sizeof w->status];
	const char *status = web_status(w);
	int n = 0;
	gfx_set_clip(s, r);
	gfx_fill(s, r, gfx_screen_bits == 1 ? C_WHITE : C_GRAY1);
	gfx_hline(s, r.x0, r.x1, r.y0, C_BLACK);
	for (; status[n] && n < (int)sizeof text - 1; n++)
		text[n] = (char)(w->lay.rom ? status[n] : doc_ascii(status[n]));
	text[n] = 0;
	gfx_text(s, 6, r.y0 + 11, text, C_BLACK, 0);
}

/* The scroll bar, as Preview draws its own (preview.c). */
static Rect bar_rect(const Web *w)
{
	return rect_make(w->w - WEB_BAR, WEB_TOOLBAR_H, WEB_BAR, w->h - WEB_TOOLBAR_H - WEB_BAR);
}

static int bar_travel(const Web *w)
{
	Rect r = bar_rect(w);
	return r.y1 - r.y0 - 3 * WEB_BAR;
}

static int bar_thumb(const Web *w)
{
	int t = bar_travel(w), m = max_scroll(w);
	return WEB_BAR + (m > 0 && t > 0 ? (int)((long long)w->sy * t / m) : 0);
}

static void draw_bar(const Web *w, Surface *s)
{
	Rect r = bar_rect(w);
	int len = r.y1 - r.y0, on = max_scroll(w) > 0 && bar_travel(w) > 0;
	uint8_t ink = on || gfx_screen_bits == 1 ? C_BLACK : C_GRAY4;
	gfx_set_clip(s, r);
	gfx_fill(s, r, C_WHITE);
	if (on) {
		static const uint8_t gray[8] = { 0xaa, 0x55, 0xaa, 0x55, 0xaa, 0x55, 0xaa, 0x55 };
		Rect track = rect_make(r.x0, r.y0 + WEB_BAR, WEB_BAR, len - 2 * WEB_BAR);
		if (gfx_screen_bits == 1) gfx_pattern(s, track, gray, C_BLACK, C_WHITE);
		else gfx_fill(s, track, C_GRAY2);
		Rect thumb = rect_make(r.x0, r.y0 + bar_thumb(w), WEB_BAR, WEB_BAR);
		gfx_fill(s, thumb, C_WHITE);
		gfx_frame(s, rect_make(thumb.x0, thumb.y0, WEB_BAR, WEB_BAR + 1), C_BLACK);
	}
	gfx_vline(s, r.x0, r.y0, r.y1, C_BLACK);
	gfx_hline(s, r.x0, r.x1, r.y0 + WEB_BAR - 1, C_BLACK);
	gfx_hline(s, r.x0, r.x1, r.y1 - WEB_BAR, C_BLACK);
	gfx_hline(s, r.x0, r.x1, r.y1 - 1, C_BLACK);
	for (int i = 0; i < 5; i++) {
		gfx_hline(s, r.x0 + 7 - i, r.x0 + 8 + i, r.y0 + 4 + i, ink);
		gfx_hline(s, r.x0 + 7 - i, r.x0 + 8 + i, r.y1 - 5 - i, ink);
	}
}

void web_draw(Web *w, Surface *s)
{
	draw_toolbar(w, s);
	draw_content(w, s, content(w));
	draw_bar(w, s);
	draw_status(w, s);
	gfx_set_clip(s, rect_make(0, 0, w->w, w->h));
	gfx_grow_box(s);
}

/* Scroll to ny. The lines in view move and only the strip that comes
 * into view is drawn. Returns 1 if anything changed. */
static int scroll_to(Web *w, Surface *s, int ny, Rect *damage)
{
	int m = max_scroll(w);
	ny = ny < 0 ? 0 : ny > m ? m : ny;
	int dy = ny - w->sy;
	if (!dy) return 0;
	w->sy = ny;
	Rect a = content(w);
	int ah = a.y1 - a.y0, n = a.x1 - a.x0;
	if (!s) return 1;
	*damage = rect_make(0, WEB_TOOLBAR_H, w->w, w->h - WEB_TOOLBAR_H - WEB_STATUS_H);
	if (abs(dy) >= ah || n <= 0) draw_content(w, s, a);
	else {
		if (dy > 0)
			for (int y = a.y0; y < a.y1 - dy; y++)
				memmove(s->pix + (size_t)y * s->stride + a.x0, s->pix + (size_t)(y + dy) * s->stride + a.x0, (size_t)n);
		else
			for (int y = a.y1 - 1; y >= a.y0 - dy; y--)
				memmove(s->pix + (size_t)y * s->stride + a.x0, s->pix + (size_t)(y + dy) * s->stride + a.x0, (size_t)n);
		if (dy > 0) draw_content(w, s, rect_make(a.x0, a.y1 - dy, n, dy));
		else draw_content(w, s, rect_make(a.x0, a.y0, n, -dy));
	}
	draw_bar(w, s);
	gfx_set_clip(s, rect_make(0, 0, w->w, w->h));
	return 1;
}

/* ----------------------------------------------------------- the page */

void web_set_status(Web *w, const char *text)
{
	snprintf(w->status, sizeof w->status, "%s", text);
}

const char *web_title(const Web *w)
{
	return w->doc.title[0] ? w->doc.title : WEB_NAME;
}

static void scroll_to_fragment(Web *w, const char *url)
{
	const char *frag = web_url_fragment(url);
	if (!frag || !frag[0]) return;
	for (int i = 0; i < w->doc.n_anchors; i++)
		if (!strcmp(web_str(&w->doc, w->doc.anchors[i].name), frag)) {
			w->sy = web_layout_item_y(&w->lay, w->doc.anchors[i].item) - 4;
			clamp_scroll(w);
			return;
		}
}

static long pic_bytes(const Pic *p) { return p->px ? (long)p->w * p->h * (p->gray ? 1 : 2) : 0; }

static int decode_image(Web *w, int image, const uint8_t *data, size_t n)
{
	WebImage *im = &w->doc.images[image];
	int kind = data && n ? pic_sniff(data, n, NULL, NULL) : PIC_NONE;
	long left = w->budget / 2 - w->pic_bytes;
	im->state = WIMG_BAD;
	if (kind < PIC_PNG || kind > PIC_BMP || left < 4096) return -1;
	int page = w->lay.width - 2 * WEB_MARGIN;
	if (page < 64) page = 64;
	PicSink sink = { .max_bytes = left < w->budget / 4 ? left : w->budget / 4, .want_w = page, .want_h = 4000 };
	if (im->attr_w > 0 && im->attr_h > 0) pic_fit(im->attr_w, im->attr_h, page, 4000, &sink.want_w, &sink.want_h);
	if (pic_decode(kind, data, n, 0, &sink) || !sink.pic.px) {
		pic_free(&sink.pic);
		return -1;
	}
	im->pic = sink.pic;
	im->state = WIMG_OK;
	w->pic_bytes += pic_bytes(&im->pic);
	return 0;
}

/* Show a reply. The body stays the caller's (a history entry's). */
static void set_doc(Web *w, const char *url, const char *type, const char *body, size_t n)
{
	web_doc_free(&w->doc);
	w->pic_bytes = 0;
	w->img_next = 0;
	w->sheet_next = 0;
	w->restyles = 0;
	w->gen++;
	w->styles.page++;
	w->styles.width = w->w - WEB_BAR;
	snprintf(w->url, sizeof w->url, "%s", url);
	snprintf(w->addr, sizeof w->addr, "%s", url);
	web_parse(&w->doc, url, type, body, n, w->budget / 2, &w->styles);
	if (w->doc.kind == 3 && w->doc.n_images == 1) {
		decode_image(w, 0, (const uint8_t *)body, n);
		w->img_next = 1;
	}
	web_layout(&w->lay, &w->doc, w->w - WEB_BAR);
	w->sy = 0;
	w->focus = w->first = w->select_all = 0;
	w->press_link = w->press_control = -1;
	w->press_in = w->grab = 0;
	w->sel_a = w->sel_b = 0;
	w->selecting = 0;
}

static void entry_free(WebEntry *e)
{
	free(e->url);
	free(e->body);
	memset(e, 0, sizeof *e);
}

/* Keep the bodies of the pages nearest in history: never more than three
 * steps away, and fewer when they are large. */
static void trim_history(Web *w)
{
	for (int far = WEB_HISTORY; far >= 1; far--) {
		long total = 0;
		for (int i = 0; i < w->hist_n; i++) total += (long)w->hist[i].n;
		if (far <= 3 && total <= w->budget / 2) break;
		for (int i = 0; i < w->hist_n; i++)
			if (abs(i - w->hist_at) >= far && w->hist[i].body) {
				free(w->hist[i].body);
				w->hist[i].body = NULL;
				w->hist[i].n = 0;
			}
	}
}

/* A new entry after the page shown; what lay ahead is forgotten. */
static void hist_push(Web *w, const char *url)
{
	if (w->hist_at >= 0 && w->hist_at < w->hist_n) w->hist[w->hist_at].sy = w->sy;
	while (w->hist_n > w->hist_at + 1) entry_free(&w->hist[--w->hist_n]);
	if (w->hist_n == WEB_HISTORY) {
		entry_free(&w->hist[0]);
		memmove(&w->hist[0], &w->hist[1], (WEB_HISTORY - 1) * sizeof w->hist[0]);
		memset(&w->hist[--w->hist_n], 0, sizeof w->hist[0]);
	}
	w->hist[w->hist_n].url = strdup(url);
	w->hist_at = w->hist_n++;
}

/* Put a reply in history at req.at (or as a new entry) and show it. */
static int show(Web *w, const char *url, const char *type, char *body, size_t n, int keep)
{
	w->req.source = 0;
	int at = w->req.at;
	if (at < 0 || at >= w->hist_n) {
		hist_push(w, url);
		at = w->hist_at;
	} else {
		if (w->hist_at >= 0 && w->hist_at < w->hist_n && w->hist_at != at) w->hist[w->hist_at].sy = w->sy;
		w->hist_at = at;
	}
	WebEntry *e = &w->hist[at];
	int sy = w->req.at >= 0 ? e->sy : 0;
	free(e->url);
	free(e->body);
	e->url = strdup(url);
	e->body = NULL;
	e->n = 0;
	snprintf(e->type, sizeof e->type, "%s", type ? type : "");
	e->partial = 0;
	set_doc(w, url, type, body, n);
	if (keep) {
		e->body = body;
		e->n = n;
	} else free(body);
	w->sy = sy;
	clamp_scroll(w);
	if (!sy) scroll_to_fragment(w, url);
	free(w->req.post);
	w->req.post = NULL;
	w->req.at = -1;
	w->loading = 0;
	trim_history(w);
	return WEB_REDRAW | WEB_TITLE | WEB_IMAGES;
}

static void html_text(char *out, size_t size, const char *text)
{
	size_t n = 0;
	for (; *text && n + 8 < size; text++) {
		if (*text == '<') n += (size_t)snprintf(out + n, size - n, "&lt;");
		else if (*text == '&') n += (size_t)snprintf(out + n, size - n, "&amp;");
		else out[n++] = *text;
	}
	out[n] = 0;
}

static int go(Web *w, const char *url, char *post, int at, int guessed);

/* A page's source is shown as text, in the page's character set. */
static void source_type(char *out, size_t size, const char *type)
{
	const char *cs = type ? strcasestr(type, "charset=") : NULL;
	if (cs) snprintf(out, size, "text/plain; %.40s", cs);
	else snprintf(out, size, "text/plain");
}

/* ------------------------------------------------------------ bookmarks */

static void attr_text(char *out, size_t size, const char *text, size_t n)
{
	size_t k = 0;
	for (size_t i = 0; i < n && text[i] && k + 8 < size; i++) {
		const char *rep = text[i] == '<' ? "&lt;" : text[i] == '&' ? "&amp;" : text[i] == '"' ? "&quot;" : NULL;
		if (rep) k += (size_t)snprintf(out + k, size - k, "%s", rep);
		else out[k++] = text[i];
	}
	out[k] = 0;
}

/* A short check that a removal names the bookmark it was shown for. */
static unsigned mark_hash(const char *s, size_t n)
{
	unsigned h = 5381;
	for (size_t i = 0; i < n; i++) h = h * 33 + (unsigned char)s[i];
	return h & 0xffffff;
}

/* A page of Expedition's own being made: it grows as text is added,
 * and p is NULL once memory has run out. */
typedef struct {
	char *p;
	size_t n, cap;
} PageText;

static void page_start(PageText *b)
{
	b->n = 0;
	b->cap = 4096;
	b->p = malloc(b->cap);
	if (b->p) b->p[0] = 0;
}

static void page_add(PageText *b, const char *fmt, ...)
{
	while (b->p) {
		va_list ap;
		va_start(ap, fmt);
		int m = vsnprintf(b->p + b->n, b->cap - b->n, fmt, ap);
		va_end(ap);
		if (m < 0) return;
		if (b->n + (size_t)m < b->cap) {
			b->n += (size_t)m;
			return;
		}
		size_t cap = b->cap * 2;
		while (cap <= b->n + (size_t)m) cap *= 2;
		char *q = realloc(b->p, cap);
		if (!q) {
			free(b->p);
			b->p = NULL;
			return;
		}
		b->p = q;
		b->cap = cap;
	}
}

/* The bookmarks as a list: with links to remove them, or not. */
static void mark_list(const Web *w, PageText *b, int remove)
{
	const char *p = w->bookmarks ? w->bookmarks : "";
	int i = 0;
	page_add(b, "<ul>");
	while (*p) {
		size_t ln = strcspn(p, "\n"), un = strcspn(p, "\t\n");
		const char *title = un < ln ? p + un + 1 : p;
		size_t tn = un < ln ? ln - un - 1 : un;
		if (!tn) title = p, tn = un;	/* no title: the address */
		char u[WEB_URL_MAX * 2], t[600];
		attr_text(u, sizeof u, p, un);
		attr_text(t, sizeof t, title, tn);
		page_add(b, "<li><a href=\"%s\">%s</a>", u, t);
		if (remove) page_add(b, " <small><a href=\"about:bookmarks?remove=%d-%x\">remove</a></small>", i, mark_hash(p, un));
		p += ln + (p[ln] == '\n');
		i++;
	}
	page_add(b, "</ul>");
}

/* Take out bookmark i if it is still the one with hash h. */
static int mark_remove(Web *w, int i, unsigned h)
{
	char *p = w->bookmarks;
	if (!p) return 0;
	for (; *p && i > 0; i--) {
		p += strcspn(p, "\n");
		if (*p) p++;
	}
	if (!*p || i) return 0;
	size_t ln = strcspn(p, "\n"), un = strcspn(p, "\t\n");
	if (mark_hash(p, un) != h) return 0;
	memmove(p, p + ln + (p[ln] == '\n'), strlen(p + ln + (p[ln] == '\n')) + 1);
	return 1;
}

void web_set_bookmarks(Web *w, const char *text, size_t n)
{
	free(w->bookmarks);
	/* room for a newline after a last line that has none */
	w->bookmarks = malloc(n + 2);
	if (!w->bookmarks) return;
	/* lines with an address in them, ending in a newline */
	size_t k = 0;
	for (size_t i = 0; i < n;) {
		size_t e = i;
		while (e < n && text[e] != '\n') e++;
		if (e > i && text[i] != '\t' && text[i] != '#') {
			memcpy(w->bookmarks + k, text + i, e - i);
			k += e - i;
			w->bookmarks[k++] = '\n';
		}
		i = e + 1;
	}
	w->bookmarks[k] = 0;
}

const char *web_bookmarks(const Web *w)
{
	return w->bookmarks ? w->bookmarks : "";
}

static int bookmark(Web *w)
{
	int s = web_url_scheme(w->url);
	if (s != WEB_HTTP && s != WEB_HTTPS && s != WEB_FTP && s != WEB_FILE) {
		web_set_status(w, "Only a page from the network or a file can be bookmarked.");
		return WEB_REDRAW;
	}
	size_t un = strlen(w->url);
	for (const char *p = web_bookmarks(w); *p;) {
		size_t ln = strcspn(p, "\n"), n = strcspn(p, "\t\n");
		if (n == un && !memcmp(p, w->url, un)) {
			web_set_status(w, "The page is already among the bookmarks.");
			return WEB_REDRAW;
		}
		p += ln + (p[ln] == '\n');
	}
	/* the page's own title, on one line; a page without one is listed
	 * by its address */
	char title[200];
	size_t k = 0;
	for (const char *t = w->doc.title; *t && k + 1 < sizeof title; t++) {
		char c = *t == '\t' || *t == '\n' || *t == '\r' ? ' ' : *t;
		if (k || c != ' ') title[k++] = c;
	}
	while (k && title[k - 1] == ' ') k--;
	title[k] = 0;
	size_t have = strlen(web_bookmarks(w));
	if (have + un + k > 64000) {
		web_set_status(w, "There are too many bookmarks. Remove some first (Command-B).");
		return WEB_REDRAW;
	}
	char *b = realloc(w->bookmarks, have + un + k + 3);
	if (!b) return 0;
	w->bookmarks = b;
	if (k) snprintf(b + have, un + k + 3, "%s\t%s\n", w->url, title);
	else snprintf(b + have, un + 2, "%s\n", w->url);
	char text[sizeof w->status];
	snprintf(text, sizeof text, "Bookmarked \"%.120s\".", title[0] ? title : w->url);
	web_set_status(w, text);
	return WEB_REDRAW | WEB_BOOKMARKS;
}

const char *web_home_notice;

/* Expedition's own pages: about:home (the home page with the bookmarks),
 * about:bookmarks, about:blank. */
static int show(Web *w, const char *url, const char *type, char *body, size_t n, int keep);
static int signin_page(Web *w);
static int about(Web *w, const char *url)
{
	int flags = 0;
	if (!strcmp(url, "about:blank")) return show(w, url, "text/html", strdup(""), 0, 1);
	if (!strcmp(url, "about:signin") && w->ask.url[0]) return signin_page(w);
	PageText b;
	if (!strncmp(url, "about:bookmarks", 15)) {
		int i;
		unsigned h;
		/* Only the remove links of the list in view remove: a page from
		 * the network must not, by a link or by sending the reader on. */
		if (!strcmp(w->url, "about:bookmarks") && sscanf(url + 15, "?remove=%d-%x", &i, &h) == 2 && mark_remove(w, i, h))
			flags = WEB_BOOKMARKS;
		page_start(&b);
		page_add(&b, "<title>Bookmarks</title><h1>Bookmarks</h1>");
		if (!*web_bookmarks(w)) page_add(&b, "<p>None yet. Command-D bookmarks the page in view.</p>");
		else mark_list(w, &b, 1);
		page_add(&b, "<p>They are kept in ~/.config/expedition/bookmarks, an address and a title on each line.</p>");
		if (!b.p) return flags;
		/* shown as about:bookmarks: reloading must not remove again */
		return flags | show(w, "about:bookmarks", "text/html", b.p, b.n, 1);
	}
	if (!strcmp(url, WEB_ABOUT_PAGE)) {
		/* read-only: a link to it from anywhere does nothing but show it */
		page_start(&b);
		page_add(&b, "%s", about_page);
		if (web_home_notice) {
			size_t size = strlen(web_home_notice) * 5 + 16;
			char *notice = malloc(size);
			if (notice) {
				html_text(notice, size, web_home_notice);
				page_add(&b, "<p><b>%s</b></p>", notice);
				free(notice);
			}
		}
		page_add(&b, "%s", about_end);
		if (!b.p) return 0;
		return show(w, WEB_ABOUT_PAGE, "text/html", b.p, b.n, 1);
	}
	page_start(&b);
	page_add(&b, "%s", home_top);
	if (web_home_notice) {
		/* why Expedition is not confined, or has no network */
		size_t size = strlen(web_home_notice) * 5 + 16;
		char *notice = malloc(size);
		if (notice) {
			html_text(notice, size, web_home_notice);
			page_add(&b, "<p><b>%s</b></p>", notice);
			free(notice);
		}
	}
	if (*web_bookmarks(w)) {
		page_add(&b, "<h3>Bookmarks</h3>");
		mark_list(w, &b, 0);
	}
	page_add(&b, "%s", home_page);
	if (!b.p) return 0;
	return show(w, WEB_HOME, "text/html", b.p, b.n, 1);
}

/* A page of Expedition's own, for an address that could not be opened. */
static int show_failure(Web *w, const char *url, const char *why)
{
	char u[WEB_URL_MAX * 2], y[1200], to[WEB_URL_MAX], t[WEB_URL_MAX * 2], *page;
	size_t size = sizeof u + sizeof y + sizeof t + 400;
	if (!(page = malloc(size))) return 0;
	html_text(u, sizeof u, url);
	html_text(y, sizeof y, why);
	/* A server that hung up in the handshake: FrogFind, on a fast
	 * computer, can still fetch the page. Only when it is clicked. */
	t[0] = 0;
	if (!strncmp(why, WEB_HUNG_UP, strlen(WEB_HUNG_UP)) && !web_frogfind(url, to, sizeof to))
		html_text(t, sizeof t, to);
	int n = snprintf(page, size,
			 "<title>Page not opened</title><h2>Expedition could not open the page</h2>"
			 "<p>%s</p><p>%s</p>%s%s%s<p><a href=\"about:home\">Home</a></p>", u, y,
			 t[0] ? "<p><a href=\"" : "", t,
			 t[0] ? "\">Read it through FrogFind</a>: FrogFind fetches the page and sends its text. "
				"It learns the address.</p>" : "");
	return show(w, url, "text/html", page, (size_t)n, 0);
}

/* The scheme of an address, or of the one a view-source: address shows. */
static int inner_scheme(const char *url)
{
	if (!strncmp(url, "view-source:", 12)) url += 12;
	return web_url_scheme(url);
}

/* May the page in view send the reader to url, by a link or a refresh?
 * Not to a file on this computer, nor to its source, unless the page is
 * a file itself or one of Expedition's own (the bookmarks). A form is
 * only ever sent by http or https (web_form_submit). */
static int may_open(Web *w, const char *url)
{
	int from = inner_scheme(w->url);
	if (inner_scheme(url) != WEB_FILE || from == WEB_FILE || from == WEB_ABOUT) return 1;
	web_set_status(w, "A page from the network may not open a file on this computer.");
	return 0;
}

static int go(Web *w, const char *url, char *post, int at, int guessed)
{
	int scheme = web_url_scheme(url);
	free(w->req.post);
	w->req.post = post;
	w->req.at = at;
	w->req.guessed = guessed;
	w->req.source = 0;	/* a source asked for before is given up */
	snprintf(w->req.url, sizeof w->req.url, "%s", url);
	int was = w->loading ? WEB_STOP : 0;
	w->loading = 0;
	if (scheme == WEB_ABOUT) return was | about(w, url);
	if (!strncmp(url, "view-source:", 12)) {
		const char *inner = url + 12;
		int s = web_url_scheme(inner);
		if (s != WEB_HTTP && s != WEB_HTTPS && s != WEB_FTP && s != WEB_FILE) {
			w->req.at = -1;
			return was | show_failure(w, url, "Expedition shows the source of pages that come by http, https, ftp or file.");
		}
		/* the page in view: its source is at hand */
		const WebEntry *e = w->hist_at >= 0 && w->hist_at < w->hist_n ? &w->hist[w->hist_at] : NULL;
		if (at < 0 && !post && e && e->body && e->url && !strcmp(e->url, inner)) {
			char *copy = malloc(e->n + 1);
			if (copy) {
				memcpy(copy, e->body, e->n);
				char type[sizeof e->type];
				source_type(type, sizeof type, e->type);
				int partial = e->partial;	/* e may move as history grows */
				int flags = show(w, url, type, copy, e->n, 1);
				w->hist[w->hist_at].partial = partial;
				return was | flags;
			}
		}
		w->req.source = 1;
		snprintf(w->req.url, sizeof w->req.url, "%s", inner);
		scheme = s;
	}
	if (scheme != WEB_HTTP && scheme != WEB_HTTPS && scheme != WEB_FTP && scheme != WEB_FILE) {
		w->req.at = -1;
		return was | show_failure(w, url, "Expedition opens addresses that start with http://, https://, ftp:// or file://.");
	}
	w->loading = 1;
	char text[sizeof w->status];
	snprintf(text, sizeof text, "Opening %.150s", url);
	web_set_status(w, text);
	return was | WEB_GO | WEB_REDRAW;
}

int web_home_again(Web *w)
{
	if (w->loading || strcmp(w->url, WEB_HOME) || w->hist_at < 0 || w->hist_at >= w->hist_n) return 0;
	w->hist[w->hist_at].sy = w->sy;
	return go(w, WEB_HOME, NULL, w->hist_at, 0);
}

int web_open(Web *w, const char *typed)
{
	char url[WEB_URL_MAX];
	int guessed = 0;
	web_url_typed(typed, url, sizeof url, &guessed);
	if (!url[0]) return 0;
	w->refreshes = 0;
	snprintf(w->req.typed, sizeof w->req.typed, "%s", guessed && strlen(typed) < sizeof w->req.typed ? typed : "");
	return go(w, url, NULL, -1, guessed);
}

int web_page(Web *w, const char *url, const char *type, char *body, size_t n, int partial)
{
	if (w->req.source) {
		char src[WEB_URL_MAX + 12], t[64];
		snprintf(src, sizeof src, "view-source:%s", url);
		source_type(t, sizeof t, type);
		int flags = show(w, src, t, body, n, 1);
		if (w->hist_at >= 0) w->hist[w->hist_at].partial = partial;	/* not saved in part */
		web_set_status(w, partial ? "The page was cut short." : "");
		return flags;
	}
	/* An FTP server's folder: its listing becomes a page of links. */
	if (web_url_scheme(url) == WEB_FTP && type && !strncasecmp(type, WEB_FTP_LISTING, strlen(WEB_FTP_LISTING))) {
		size_t pn = 0;
		char *page = web_ftp_page(url, body, n, &pn);
		if (page) {
			free(body);
			body = page;
			n = pn;
			type = "text/html";
		}
	}
	int flags = show(w, url, type, body, n, 1);
	if (w->hist_at >= 0) w->hist[w->hist_at].partial = partial;
	web_set_status(w, partial ? "The page was cut short." : w->doc.partial ? "Not all of the page fits in memory." : "");
	if (w->doc.refresh[0] && w->refreshes < 5 && !web_url_same_page(w->doc.refresh, url) && may_open(w, w->doc.refresh)) {
		char to[WEB_URL_MAX];
		snprintf(to, sizeof to, "%s", w->doc.refresh);
		w->refreshes++;
		return flags | go(w, to, NULL, w->hist_at, 0);
	}
	w->refreshes = 0;
	return flags;
}

int web_failed(Web *w, const char *url, const char *why)
{
	w->req.source = 0;
	/* "node.js" looks like the name of a server: if there is none of that
	 * name, it was words to look up */
	if (w->req.guessed && w->req.typed[0] && !strncmp(why, WEB_NO_SERVER, strlen(WEB_NO_SERVER))) {
		char search[WEB_URL_MAX];
		int at = snprintf(search, sizeof search, WEB_SEARCH "?q=");
		web_url_escape(w->req.typed, search + at, sizeof search - at);
		w->req.typed[0] = 0;
		return go(w, search, NULL, w->req.at, 0);
	}
	if (w->req.guessed && !strncmp(url, "https://", 8)) {
		/* The name was typed without a scheme: an old server may only
		 * speak plain http. */
		char plain[WEB_URL_MAX];
		snprintf(plain, sizeof plain, "http://%s", url + 8);
		return go(w, plain, NULL, w->req.at, 0);
	}
	web_set_status(w, "");
	return show_failure(w, url, why);
}

void web_stopped(Web *w)
{
	w->loading = 0;
	free(w->req.post);
	w->req.post = NULL;
	w->req.at = -1;
	w->req.source = 0;
	snprintf(w->addr, sizeof w->addr, "%s", w->url);
	web_set_status(w, "Stopped.");
}

static int hist_go(Web *w, int at)
{
	if (at < 0 || at >= w->hist_n || at == w->hist_at) return 0;
	WebEntry *e = &w->hist[at];
	w->refreshes = 5;	/* a page that sends the reader on would undo the step back */
	/* Expedition's own pages are made again: the bookmarks may have changed */
	if (!e->body || web_url_scheme(e->url) == WEB_ABOUT) return go(w, e->url, NULL, at, 0);
	int was = w->loading ? WEB_STOP : 0;
	w->loading = 0;
	w->hist[w->hist_at].sy = w->sy;
	w->hist_at = at;
	set_doc(w, e->url, e->type, e->body, e->n);
	w->sy = e->sy;
	clamp_scroll(w);
	web_set_status(w, "");
	return was | WEB_REDRAW | WEB_TITLE | WEB_IMAGES;
}

static uint32_t name_hash(const char *s)
{
	uint32_t h = 2166136261u;
	for (; *s; s++) h = (h ^ (unsigned char)*s) * 16777619u;
	return h;
}

/* A picture of the page before it was read again. */
typedef struct {
	char *src;
	int16_t attr_w, attr_h;
	uint8_t state;
	Pic pic;
} KeptImage;

/* The page read again from the copy in hand, with the style sheets that
 * have come and the window's width now. `again`: it is read the way it
 * was read before (new sheets, another width); otherwise the reader view
 * was turned on or off and its fallback is found anew. Fields keep what
 * was typed in them, and pictures that came or could not be had stay,
 * found by their address; the selection goes. 0 if the page is not at
 * hand. The caller lays it out. */
static int reread(Web *w, int again)
{
	WebEntry *e = w->hist_at >= 0 && w->hist_at < w->hist_n ? &w->hist[w->hist_at] : NULL;
	if (!e || !e->body || !e->url || strcmp(e->url, w->url)) return 0;
	int nc = w->doc.n_controls, ni = 0;
	WebControl *keep = nc ? malloc((size_t)nc * sizeof *keep) : NULL;
	if (keep) {
		memcpy(keep, w->doc.controls, (size_t)nc * sizeof *keep);
		for (int i = 0; i < nc; i++) {
			w->doc.controls[i].edit = NULL;
			/* the names are in the page that goes: what is left of them */
			keep[i].name = keep[i].name ? name_hash(web_str(&w->doc, keep[i].name)) : 0;
		}
	}
	/* the pictures that came, and those that could not be had, by address */
	KeptImage *pics = w->doc.n_images ? calloc((size_t)w->doc.n_images, sizeof *pics) : NULL;
	for (int i = 0; pics && i < w->doc.n_images; i++) {
		WebImage *im = &w->doc.images[i];
		if ((im->state != WIMG_OK && im->state != WIMG_BAD) || !im->src || !(pics[ni].src = strdup(web_str(&w->doc, im->src)))) continue;
		pics[ni].attr_w = im->attr_w;
		pics[ni].attr_h = im->attr_h;
		pics[ni].state = im->state;
		pics[ni++].pic = im->pic;
		memset(&im->pic, 0, sizeof im->pic);
	}
	w->styles.read_as = again && w->doc.reader ? w->doc.read_as + 1 : 0;
	web_doc_free(&w->doc);
	w->pic_bytes = 0;
	w->img_next = 0;
	w->sheet_next = 0;
	w->gen++;
	web_parse(&w->doc, e->url, e->type, e->body, e->n, w->budget / 2, &w->styles);
	w->styles.read_as = 0;
	/* The text is laid out anew: what is hidden or changed by the sheets,
	 * or left out by the reader view, moves the rest, so a selection
	 * would land on other words. */
	w->sel_a = w->sel_b = 0;
	w->selecting = 0;
	int same = w->doc.n_controls == nc && (keep || !nc);
	for (int i = 0; same && i < nc; i++) same = w->doc.controls[i].type == keep[i].type;
	/* The same fields: each keeps its own. Else the page shows more or
	 * fewer of them, and each takes what the next one of its kind and
	 * name held. */
	for (int i = 0, from = 0; keep && i < w->doc.n_controls; i++) {
		WebControl *c = &w->doc.controls[i];
		int k = same ? i : -1;
		uint32_t name = c->name ? name_hash(web_str(&w->doc, c->name)) : 0;
		for (int j = from; k < 0 && name && j < nc; j++)
			if (keep[j].type == c->type && keep[j].name == name) k = j;
		if (k < 0) continue;
		from = k + 1;
		if (c->edit && keep[k].edit) memcpy(c->edit, keep[k].edit, WEB_FIELD_MAX);
		c->checked = keep[k].checked;
		if (keep[k].opt_sel < c->opt_count) c->opt_sel = keep[k].opt_sel;
	}
	for (int i = 0; keep && i < nc; i++) free(keep[i].edit);
	free(keep);
	/* the address and the find field are not the page's: they stay */
	if (!same && w->focus > 0) w->focus = 0;
	for (int i = 0; i < w->doc.n_images; i++) {
		WebImage *im = &w->doc.images[i];
		if (im->state != WIMG_WAIT && im->state != WIMG_OFF) continue;
		const char *src = web_str(&w->doc, im->src);
		for (int k = 0; k < ni; k++) {
			if (!pics[k].src || pics[k].attr_w != im->attr_w || pics[k].attr_h != im->attr_h || strcmp(pics[k].src, src)) continue;
			/* one that failed is not asked for again, unless by a click */
			if (pics[k].state == WIMG_BAD && im->state == WIMG_OFF) break;
			im->state = pics[k].state;
			im->pic = pics[k].pic;
			w->pic_bytes += pic_bytes(&im->pic);
			memset(&pics[k].pic, 0, sizeof pics[k].pic);
			free(pics[k].src);
			pics[k].src = NULL;
			break;
		}
	}
	for (int k = 0; k < ni; k++) {
		pic_free(&pics[k].pic);
		free(pics[k].src);
	}
	free(pics);
	return 1;
}

/* The page again: now that its style sheets are at hand (`again`), or for
 * the reader view. The window keeps its place. */
static void restyle(Web *w, int again)
{
	if (!reread(w, again)) return;
	web_layout(&w->lay, &w->doc, w->w - WEB_BAR);
	clamp_scroll(w);
	/* A sheet that imports others: a few more rounds at most. */
	if (++w->restyles >= 3) w->doc.n_need = 0;
}

int web_next_sheet(Web *w, char *url, size_t size)
{
	if (w->loading || w->sheet_next >= w->doc.n_need) return -1;
	snprintf(url, size, "%s", web_str(&w->doc, w->doc.need[w->sheet_next]));
	return w->sheet_next++;
}

int web_sheet(Web *w, int sheet, const char *data, size_t n)
{
	if (sheet < 0 || sheet >= w->doc.n_need) return 0;
	web_styles_add(&w->styles, web_str(&w->doc, w->doc.need[sheet]), data, n);
	if (w->sheet_next < w->doc.n_need) return 0;
	restyle(w, 1);
	return WEB_REDRAW | WEB_IMAGES;
}

/* ------------------------------------------------------------- reading */

/* What the status line shows: with nothing else to say, that the page
 * was to be built by scripts, that it is in the reader view, or that the
 * view was of no use for it. */
const char *web_status(const Web *w)
{
	if (w->status[0] || w->loading) return w->status;
	/* said here as well as in the page, where a page could say the same */
	if (w->doc.scripted) return "Built by scripts: Shift-Command-E reads this page through FrogFind.";
	if (!w->styles.reader) return w->status;
	if (w->doc.reader == 1) return "Reader view: the page without its menus and side bars. Command-E shows all of it.";
	if (w->doc.reader == 2) return "Reader view would leave too little of this page, so all of it is shown.";
	return w->status;
}

/* The lines again after pictures changed their boxes; what is at the top
 * of the window stays there. */
static void relayout(Web *w)
{
	int item = web_layout_item_at(&w->lay, w->sy);
	int off = item < 0 ? 0 : w->sy - web_layout_item_y(&w->lay, item);
	web_layout(&w->lay, &w->doc, w->w - WEB_BAR);
	if (item >= 0 && w->sy) w->sy = web_layout_item_y(&w->lay, item) + off;
	clamp_scroll(w);
}

/* The reader view, on or off for this window: the page is read again
 * from the copy in hand. */
static int toggle_reader(Web *w)
{
	unsigned gen = w->gen;
	w->styles.reader = !w->styles.reader;
	w->restyles = 0;
	restyle(w, 0);
	w->restyles = 0;
	if (w->gen != gen) {
		w->sy = 0;
		w->sel_a = w->sel_b = 0;
		w->selecting = 0;
		if (w->focus > 0) w->focus = 0;
	}
	web_set_status(w, !w->styles.reader ? "Reader view is off." :
			  w->doc.reader ? "" : "Reader view is on. It is for pages of the network and for files.");
	return WEB_REDRAW | WEB_TITLE | WEB_IMAGES;
}

/* The page in view through FrogFind's reader, which fetches it and sends
 * its text as plain HTML. FrogFind learns the address: only a key or a
 * click on the notice of a page built by scripts leads here. */
static int through_frogfind(Web *w)
{
	char to[WEB_URL_MAX];
	const char *url = strncmp(w->url, "view-source:", 12) ? w->url : w->url + 12;
	if (web_frogfind(url, to, sizeof to)) {
		web_set_status(w, web_same_site(url, WEB_SEARCH) ? "This page is FrogFind's own." :
				  "FrogFind reads only pages of the public network.");
		return WEB_REDRAW;
	}
	w->refreshes = 0;
	return go(w, to, NULL, -1, 0);
}

/* Pictures on or off. Off, those not yet fetched wait for a click. */
static void set_pictures(Web *w, int on)
{
	w->styles.no_pics = !on;
	for (int i = 0; i < w->doc.n_images; i++) {
		WebImage *im = &w->doc.images[i];
		if (on && im->state == WIMG_OFF) im->state = WIMG_WAIT;
		else if (!on && im->state == WIMG_WAIT) im->state = WIMG_OFF;
	}
	w->img_next = 0;
}

static int toggle_pictures(Web *w)
{
	set_pictures(w, w->styles.no_pics);
	relayout(w);
	web_set_status(w, w->styles.no_pics ? "Pictures are off. A click on a picture's box fetches that one." : "Pictures are on.");
	return WEB_REDRAW | WEB_PREFS | WEB_IMAGES;
}

/* A click on the box of a picture that was not fetched asks for it. */
static int ask_picture(Web *w, int image)
{
	w->doc.images[image].state = WIMG_WAIT;
	if (w->img_next > image) w->img_next = image;
	relayout(w);
	return WEB_REDRAW | WEB_IMAGES;
}

void web_set_prefs(Web *w, const char *text, size_t n)
{
	for (size_t i = 0; i < n;) {
		size_t e = i, len;
		while (e < n && text[e] != '\n') e++;
		for (len = e - i; len && (text[i + len - 1] == ' ' || text[i + len - 1] == '\r'); len--) {}
		if (len == 12 && !memcmp(text + i, "pictures off", 12)) set_pictures(w, 0);
		else if (len == 11 && !memcmp(text + i, "pictures on", 11)) set_pictures(w, 1);
		i = e + 1;
	}
}

size_t web_prefs(const Web *w, char *out, size_t size)
{
	int n = snprintf(out, size, "pictures %s\n", w->styles.no_pics ? "off" : "on");
	return n < 0 || (size_t)n >= size ? 0 : (size_t)n;
}

int web_wants_cookies(const Web *w, const char *url)
{
	return web_same_site(url, w->url);
}

/* ------------------------------------------------------------ signing in */

/* scheme://host:port of an http or https address, in small letters,
 * without a name and password in it; 0, or -1 for another address. */
static int origin_of(const char *url, char *out, size_t size)
{
	int scheme = web_url_scheme(url);
	if ((scheme != WEB_HTTP && scheme != WEB_HTTPS) || size < 16) return -1;
	const char *h = strstr(url, "://") + 3;
	size_t hn = strcspn(h, "/?#");
	const char *at = memchr(h, '@', hn);
	if (at) {
		hn -= (size_t)(at + 1 - h);
		h = at + 1;
	}
	int n = snprintf(out, size, "%s://", scheme == WEB_HTTPS ? "https" : "http");
	for (size_t i = 0; i < hn && (size_t)n + 1 < size; i++) out[n++] = (char)tolower((unsigned char)h[i]);
	out[n] = 0;
	return hn && (size_t)n + 1 < size ? 0 : -1;
}

const char *web_login_for(const Web *w, const char *url)
{
	char origin[256];
	if (origin_of(url, origin, sizeof origin)) return NULL;
	for (int i = 0; i < WEB_LOGINS; i++)
		if (w->logins[i].cred[0] && !strcmp(w->logins[i].origin, origin)) return w->logins[i].cred;
	return NULL;
}

/* MacRoman as UTF-8, without a line end: what a field holds, as sent. */
static size_t utf8_of(const char *text, char *out, size_t size)
{
	size_t k = 0;
	for (const unsigned char *p = (const unsigned char *)text; *p && k + 4 < size; p++) {
		unsigned c = doc_unicode(*p);
		if (c == '\n' || c == '\r') continue;
		if (c < 0x80) out[k++] = (char)c;
		else if (c < 0x800) {
			out[k++] = (char)(0xc0 | c >> 6);
			out[k++] = (char)(0x80 | (c & 63));
		} else {
			out[k++] = (char)(0xe0 | c >> 12);
			out[k++] = (char)(0x80 | (c >> 6 & 63));
			out[k++] = (char)(0x80 | (c & 63));
		}
	}
	out[k] = 0;
	return k;
}

static void login_keep(Web *w, const char *url, int digest, const char *user, const char *pass)
{
	char origin[256], u[256], p[256];
	if (origin_of(url, origin, sizeof origin)) return;
	int slot = -1;
	for (int i = 0; i < WEB_LOGINS && slot < 0; i++)
		if (!strcmp(w->logins[i].origin, origin)) slot = i;
	if (slot < 0) {
		slot = w->login_next;
		w->login_next = (w->login_next + 1) % WEB_LOGINS;
	}
	utf8_of(user, u, sizeof u);
	utf8_of(pass, p, sizeof p);
	snprintf(w->logins[slot].origin, sizeof w->logins[slot].origin, "%s", origin);
	snprintf(w->logins[slot].cred, sizeof w->logins[slot].cred, "%s\n%s\n%s\n", digest ? "digest" : "basic", u, p);
}

/* about:signin, of Expedition's own: a page from the network cannot make
 * it, and its form is read here (submit), never sent anywhere. */
static int signin_page(Web *w)
{
	char host[300], realm[sizeof w->ask.realm * 5], h[sizeof host * 5];
	const char *u = strstr(w->ask.url, "://");
	u = u ? u + 3 : w->ask.url;
	size_t hn = strcspn(u, "/?#");
	const char *at = memchr(u, '@', hn);
	if (at) {
		hn -= (size_t)(at + 1 - u);
		u = at + 1;
	}
	snprintf(host, sizeof host, "%.*s", (int)(hn < sizeof host ? hn : sizeof host - 1), u);
	html_text(h, sizeof h, host);
	html_text(realm, sizeof realm, w->ask.realm);
	PageText b;
	page_start(&b);
	page_add(&b, "<title>Sign in to %s</title><h2>Sign in to %s</h2>", h, h);
	page_add(&b, "<p>The server asks for a name and a password for \"%s\".</p>", realm);
	if (w->ask.failed) page_add(&b, "<p><b>It did not take the name and password that were sent.</b></p>");
	if (web_url_scheme(w->ask.url) != WEB_HTTPS)
		page_add(&b, "<p><b>The connection is not secure: anyone on the way can read the name and password.</b></p>");
	page_add(&b, "<form action=\"about:signin\"><p>Name: <input name=\"user\" size=\"24\"></p>"
		     "<p>Password: <input type=\"password\" name=\"pass\" size=\"24\"></p>"
		     "<p><input type=\"submit\" value=\"Sign In\"></p></form>"
		     "<p>Expedition keeps them until it quits, for this server only.</p>");
	if (!b.p) return 0;
	return show(w, "about:signin", "text/html", b.p, b.n, 1);
}

int web_login_asked(Web *w, const char *url, const char *realm, int digest)
{
	w->req.source = 0;
	w->loading = 0;
	free(w->req.post);
	w->req.post = NULL;
	w->ask.failed = web_login_for(w, url) != NULL;
	snprintf(w->ask.url, sizeof w->ask.url, "%s", url);
	snprintf(w->ask.realm, sizeof w->ask.realm, "%s", realm);
	w->ask.digest = digest;
	int flags = signin_page(w);
	/* the name field has the keys */
	for (int i = 0; i < w->doc.n_controls; i++)
		if (w->doc.controls[i].type == WC_TEXT) {
			w->focus = 1 + i;
			w->caret = 0;
			break;
		}
	web_set_status(w, "");
	return flags | WEB_REDRAW | WEB_TITLE;
}

int web_next_image(Web *w, char *url, size_t size)
{
	if (!w->show_images || w->loading || w->sheet_next < w->doc.n_need) return -1;
	int page = web_url_scheme(w->url);
	for (; w->img_next < w->doc.n_images; w->img_next++) {
		WebImage *im = &w->doc.images[w->img_next];
		if (im->state != WIMG_WAIT) continue;
		if (w->pic_bytes >= w->budget / 2 - 4096) return -1;
		int scheme = web_url_resolve(w->doc.base, web_str(&w->doc, im->src), url, size) ? WEB_SCHEME_NONE : web_url_scheme(url);
		if (scheme == WEB_HTTP || scheme == WEB_HTTPS || (scheme == WEB_FILE && page == WEB_FILE)) return w->img_next++;
		im->state = WIMG_BAD;
	}
	return -1;
}

int web_image(Web *w, int image, const uint8_t *data, size_t n)
{
	if (image < 0 || image >= w->doc.n_images) return 0;
	WebImage *im = &w->doc.images[image];
	int sized = im->attr_w > 0 && im->attr_h > 0;
	if (!decode_image(w, image, data, n) && sized) return 0;
	/* The lines change: keep what is at the top of the window there. */
	int item = web_layout_item_at(&w->lay, w->sy);
	int off = item < 0 ? 0 : w->sy - web_layout_item_y(&w->lay, item);
	web_layout(&w->lay, &w->doc, w->w - WEB_BAR);
	if (item >= 0 && w->sy) w->sy = web_layout_item_y(&w->lay, item) + off;
	clamp_scroll(w);
	return 1;
}

void web_init(Web *w, long budget)
{
	memset(w, 0, sizeof *w);
	w->budget = budget < (256L << 10) ? 256L << 10 : budget;
	w->styles.max = w->budget / 4;
	w->show_images = 1;
	w->hist_at = -1;
	w->req.at = -1;
	w->press_link = w->press_control = -1;
	w->w = 480;
	w->h = 320;
	go(w, WEB_HOME, NULL, -1, 0);
}

void web_close(Web *w)
{
	free(w->bookmarks);
	w->bookmarks = NULL;
	for (int i = 0; i < w->hist_n; i++) entry_free(&w->hist[i]);
	free(w->req.post);
	web_doc_free(&w->doc);
	web_layout_free(&w->lay);
	web_styles_free(&w->styles);
	memset(w, 0, sizeof *w);
}

int web_resize(Web *w, int width, int height)
{
	int item = web_layout_item_at(&w->lay, w->sy);
	int off = item < 0 ? 0 : w->sy - web_layout_item_y(&w->lay, item);
	int was = w->doc.n_items, flags = 0;
	w->w = width;
	w->h = height;
	w->styles.width = w->w - WEB_BAR;
	if (w->styles.width < w->doc.width_lo || w->styles.width > w->doc.width_hi) {
		/* Other @media rules hold at this width: read the page again.
		 * Its items change, so the place is kept as a share of them. */
		w->restyles = 0;
		if (reread(w, 1)) {
			flags = WEB_IMAGES;
			if (item >= 0 && was) item = (int)((long long)item * w->doc.n_items / was);
			if (item >= w->doc.n_items) item = w->doc.n_items - 1;
		}
	}
	web_layout(&w->lay, &w->doc, w->w - WEB_BAR);
	if (item >= 0 && w->sy) w->sy = web_layout_item_y(&w->lay, item) + off;
	clamp_scroll(w);
	return flags;
}

/* ------------------------------------------------------------- fields */

/* The text being typed in, or NULL. */
static char *edit_buf(Web *w, int *cap, int *password)
{
	*password = 0;
	if (w->focus == -1) {
		*cap = sizeof w->addr;
		return w->addr;
	}
	if (w->focus == -2) {
		*cap = sizeof w->find;
		return w->find;
	}
	if (w->focus == -3) {
		*cap = sizeof w->save_as;
		return w->save_as;
	}
	if (w->focus > 0 && w->focus <= w->doc.n_controls && w->doc.controls[w->focus - 1].edit) {
		*cap = WEB_FIELD_MAX;
		*password = w->doc.controls[w->focus - 1].type == WC_PASSWORD;
		return w->doc.controls[w->focus - 1].edit;
	}
	return NULL;
}

/* Where the focused field is in the window. */
static Rect edit_rect(const Web *w)
{
	if (w->focus == -1) return addr_rect(w);
	if (w->focus == -2 || w->focus == -3) return find_rect(w);
	Rect a = content(w);
	for (int i = 0; i < w->lay.n_frags; i++) {
		const WebFrag *f = &w->lay.frags[i];
		const WebItem *it = &w->doc.items[f->item];
		if (it->kind == WI_CONTROL && it->ref == w->focus - 1) return rect_make(a.x0 + f->x, a.y0 + f->y - w->sy, f->w, f->h);
	}
	return rect_make(0, 0, 0, 0);
}

static void edit_insert(Web *w, const char *text, size_t n)
{
	int cap, password;
	char *buf = edit_buf(w, &cap, &password);
	if (!buf) return;
	if (w->select_all) {
		buf[0] = 0;
		w->caret = 0;
		w->select_all = 0;
	}
	int len = (int)strlen(buf);
	if (w->caret > len) w->caret = len;
	for (size_t i = 0; i < n && len + 1 < cap; i++) {
		unsigned char c = (unsigned char)text[i];
		if (c == '\r' || c == '\n') break;
		if (c < 32 || c == 127) continue;
		memmove(buf + w->caret + 1, buf + w->caret, (size_t)(len - w->caret) + 1);
		buf[w->caret++] = (char)c;
		len++;
	}
}

static void edit_show_caret(Web *w)
{
	int cap, password;
	char *buf = edit_buf(w, &cap, &password);
	if (buf) w->first = web_field_scroll(&w->lay, edit_rect(w), buf, password, w->caret, w->first);
}

unsigned web_edit(const Web *w)
{
	if (!w->focus) return DESK_EDIT_COPY | DESK_EDIT_ALL;	/* the page's text */
	return DESK_EDIT_COPY | DESK_EDIT_PASTE | DESK_EDIT_CLEAR | DESK_EDIT_ALL;
}

/* The selected text, with a return for each break and a tab between a
 * table's cells, as the clipboard has it. */
static char *selection(const Web *w, size_t *n)
{
	const WebDoc *d = &w->doc;
	uint32_t from = w->sel_a < w->sel_b ? w->sel_a : w->sel_b, to = w->sel_a < w->sel_b ? w->sel_b : w->sel_a;
	size_t cap = 1024, k = 0, max = DESK_CLIP_MSG_MAX - 4096;
	char *out = malloc(cap);
	int pending = 0;
	if (!out) return NULL;
	for (int i = 0; i < d->n_items; i++) {
		const WebItem *it = &d->items[i];
		if (it->kind == WI_TEXT && it->text + it->len <= d->pool_n) {
			uint32_t a = it->text, b = it->text + it->len;
			if (b <= from || a >= to) continue;
			uint32_t s = a > from ? a : from, e = b < to ? b : to;
			/* what the clipboard takes, and no more: the rest is left out */
			size_t sep = k && pending, len = e - s, room = max - k;
			if (room <= sep) break;
			int full = sep + len >= room;
			if (full) len = room - sep;
			size_t need = k + sep + len;
			if (need > cap) {
				while (cap < need) cap *= 2;
				char *p = realloc(out, cap);
				if (!p) break;
				out = p;
			}
			if (sep) out[k++] = pending == 2 ? '\r' : '\t';
			pending = 0;
			memcpy(out + k, d->pool + s, len);
			k += len;
			if (full) break;
		} else if (k && (it->kind == WI_BREAK || it->kind == WI_ROW || it->kind == WI_TABLE_END)) pending = 2;
		else if (k && (it->kind == WI_GAP || it->kind == WI_CELL) && pending < 2) pending = 1;
	}
	*n = k;
	if (!k) {
		free(out);
		return NULL;
	}
	return out;
}

char *web_copy(const Web *w, size_t *n)
{
	int cap, password;
	if (!w->focus && w->sel_a != w->sel_b) return selection(w, n);
	const char *text = edit_buf((Web *)w, &cap, &password);
	if (password) return NULL;
	if (!text) text = w->url;
	*n = strlen(text);
	return *n ? strdup(text) : NULL;
}

void web_paste(Web *w, const char *text, size_t n)
{
	edit_insert(w, text, n);
	edit_show_caret(w);
}

static void focus_field(Web *w, int focus, int select_all);

/* Save As: a field in place of the address, with the name Save would
 * use. Nothing is saved until Return. */
static int save_as(Web *w)
{
	size_t n;
	char name[sizeof w->save_as];
	if (!web_saved(w, &n, name, sizeof name)) return WEB_REDRAW;	/* the status says why */
	snprintf(w->save_as, sizeof w->save_as, "%s", name);
	focus_field(w, -3, 0);
	web_set_status(w, "Saves in Downloads/Expedition. Return saves, Esc cancels.");
	return WEB_REDRAW;
}

int web_menu(Web *w, int code)
{
	int cap, password;
	char *buf = edit_buf(w, &cap, &password);
	switch (code) {
	case DESK_MENU_APP + WEB_MENU_LOCATION:
		focus_field(w, -1, 1);
		return WEB_REDRAW;
	case DESK_MENU_APP + WEB_MENU_SAVE: return WEB_SAVE;
	case DESK_MENU_APP + WEB_MENU_SAVE_AS: return save_as(w);
	case DESK_MENU_APP + WEB_MENU_ABOUT:
		w->refreshes = 0;
		return go(w, WEB_ABOUT_PAGE, NULL, -1, 0) | WEB_REDRAW;
	case F_COPY: return WEB_COPY;
	case F_PASTE: return buf ? WEB_PASTE : 0;
	case F_ALL:
		if (!buf) {
			/* the whole page */
			w->sel_a = 0;
			w->sel_b = w->doc.pool_n;
			return WEB_REDRAW;
		}
		w->select_all = 1;
		return WEB_REDRAW;
	case F_CLEAR:
		if (!buf) return 0;
		buf[0] = 0;
		w->caret = w->first = w->select_all = 0;
		return WEB_REDRAW;
	}
	return 0;
}

static void focus_field(Web *w, int focus, int select_all)
{
	int cap, password;
	w->focus = focus;
	char *buf = edit_buf(w, &cap, &password);
	w->caret = buf ? (int)strlen(buf) : 0;
	w->first = 0;
	w->select_all = select_all && buf && buf[0];
	if (!select_all) edit_show_caret(w);
}

/* ------------------------------------------------------------- finding */

static int same_letter(unsigned char a, unsigned char b)
{
	return a == b || (a < 128 && b < 128 && tolower(a) == tolower(b));
}

/* The next place after `from` (or the last before it) where w->find is
 * in the text of one item, going round the page if need be; -1 if none. */
static long find_text(const Web *w, uint32_t from, int back)
{
	const WebDoc *d = &w->doc;
	size_t qn = strlen(w->find);
	long first = -1, last = -1, before = -1, after = -1;
	if (!qn) return -1;
	for (int i = 0; i < d->n_items; i++) {
		const WebItem *it = &d->items[i];
		if (it->kind != WI_TEXT || it->len < qn || it->text + it->len > d->pool_n) continue;
		const unsigned char *t = (const unsigned char *)d->pool + it->text;
		for (uint32_t k = 0; k + qn <= it->len; k++) {
			size_t j = 0;
			while (j < qn && same_letter(t[k + j], (unsigned char)w->find[j])) j++;
			if (j < qn) continue;
			long at = (long)(it->text + k);
			if (first < 0) first = at;
			last = at;
			if (at < (long)from) before = at;
			else if (after < 0 && (back || at >= (long)from)) after = at;
		}
		if (!back && after >= 0) return after;
	}
	if (back) return before >= 0 ? before : last;
	return after >= 0 ? after : first;
}

/* Select what is found and bring it into view. again: past the
 * selection (or before it, back); else from its start, as typing does. */
static int find(Web *w, int again, int back)
{
	uint32_t lo = w->sel_a < w->sel_b ? w->sel_a : w->sel_b, hi = w->sel_a < w->sel_b ? w->sel_b : w->sel_a;
	if (!w->find[0]) return 0;
	long at = find_text(w, back ? lo : again && hi > lo ? lo + 1 : lo, back);
	if (at < 0) {
		char text[sizeof w->status];
		snprintf(text, sizeof text, "\"%.60s\" is not on this page.", w->find);
		web_set_status(w, text);
		return WEB_REDRAW;
	}
	web_set_status(w, "");
	w->sel_a = (uint32_t)at;
	w->sel_b = (uint32_t)at + (uint32_t)strlen(w->find);
	Rect r;
	if (web_layout_range(&w->lay, &w->doc, w->sel_a, w->sel_b, 0, 1 << 30, &r, 1)) {
		Rect a = content(w);
		int h = a.y1 - a.y0;
		if (r.y0 < w->sy || r.y1 > w->sy + h) {
			w->sy = r.y0 - h / 3;
			clamp_scroll(w);
		}
	}
	return WEB_REDRAW;
}

/* ------------------------------------------------------------- saving */

const char *web_saved(Web *w, size_t *n, char *name, size_t size)
{
	const WebEntry *e = w->hist_at >= 0 && w->hist_at < w->hist_n ? &w->hist[w->hist_at] : NULL;
	if (!e || !e->body || !e->url) {
		web_set_status(w, "There is no page to save.");
		return NULL;
	}
	if (e->partial) {
		web_set_status(w, "Only part of this came, so it was not saved. Expedition keeps at most half its memory budget of one file.");
		return NULL;
	}
	/* the last part of the address, in letters a file name can have: a
	 * folder's (an address that ends in '/', as an FTP listing's does)
	 * its own name, and a site's top page the site's name */
	const char *u = e->url;
	if (!strncmp(u, "view-source:", 12)) u += 12;
	size_t end = strcspn(u, "?#"), start;
	const char *slashes = strstr(u, "//");
	size_t path = slashes && (size_t)(slashes - u) < end ? (size_t)(slashes + 2 - u) + strcspn(slashes + 2, "/?#") : 0;
	while (end > path && u[end - 1] == '/') end--;
	start = end;
	while (start > path && u[start - 1] != '/' && u[start - 1] != ':') start--;
	size_t k = 0;
	for (size_t i = start; i < end && k + 6 < size && k < 60; i++) {
		unsigned char c = (unsigned char)u[i];
		name[k++] = isalnum(c) || c == '.' || c == '-' || c == '_' ? (char)c : '_';
	}
	while (k && name[0] == '.') memmove(name, name + 1, k--);
	name[k] = 0;
	int site = !k;
	if (site) {
		/* a site's own address: its name */
		const char *h = strstr(u, "//");
		h = h ? h + 2 : u;
		size_t hn = strcspn(h, "/:?#");
		for (size_t i = 0; i < hn && k + 6 < size && k < 60; i++) name[k++] = isalnum((unsigned char)h[i]) || h[i] == '.' || h[i] == '-' ? h[i] : '_';
		name[k] = 0;
		if (!k) snprintf(name, size, "page");
	}
	int html = w->doc.kind == 1, src = !strncmp(e->url, "view-source:", 12);
	if ((html || src) && (site || !strchr(name, '.'))) snprintf(name + strlen(name), size - strlen(name), src ? ".txt" : ".html");
	*n = e->n;
	return e->body;
}

/* The name in the Save As field as UTF-8, if Expedition saves under it:
 * a name in Downloads/Expedition and nowhere else, which the folder's
 * listing shows. Else 0, with the reason in the status line. */
int web_save_as_name(Web *w, char *out, size_t size)
{
	const char *why = NULL;
	const unsigned char *n = (const unsigned char *)w->save_as;
	size_t k = 0, blank = 1;
	if (strchr(w->save_as, '/')) why = "A name may not have a \"/\" in it.";
	else if (n[0] == '.') why = "A name may not begin with \".\": the file would be hidden.";
	for (size_t i = 0; !why && n[i]; i++) {
		unsigned c = doc_unicode(n[i]);
		if (c < 32 || c == 127) why = "A name may not have control characters in it.";
		else if (k + 4 >= size) why = "The name is too long.";
		else if (c < 0x80) out[k++] = (char)c;
		else if (c < 0x800) out[k++] = (char)(0xc0 | c >> 6), out[k++] = (char)(0x80 | (c & 63));
		else out[k++] = (char)(0xe0 | c >> 12), out[k++] = (char)(0x80 | ((c >> 6) & 63)), out[k++] = (char)(0x80 | (c & 63));
		if (c != ' ') blank = 0;
	}
	if (!why && blank) why = "Type a name to save the page under.";
	if (why) {
		web_set_status(w, why);
		return 0;
	}
	out[k] = 0;
	return 1;
}

void web_saved_as(Web *w)
{
	if (w->focus != -3) return;
	w->focus = 0;
	snprintf(w->addr, sizeof w->addr, "%s", w->url);
}

/* ------------------------------------------------------------- events */

static int submit(Web *w, int form, int by)
{
	char url[WEB_URL_MAX], *post = NULL;
	/* the sign-in page: kept here, and the address asked for again */
	if (!strcmp(w->url, "about:signin") && w->ask.url[0]) {
		const char *user = "", *pass = "";
		for (int i = 0; i < w->doc.n_controls; i++) {
			const WebControl *c = &w->doc.controls[i];
			if (c->form != form || !c->edit) continue;
			if (!strcmp(web_str(&w->doc, c->name), "user")) user = c->edit;
			else if (!strcmp(web_str(&w->doc, c->name), "pass")) pass = c->edit;
		}
		login_keep(w, w->ask.url, w->ask.digest, user, pass);
		snprintf(url, sizeof url, "%s", w->ask.url);
		w->refreshes = 0;
		return go(w, url, NULL, w->hist_at, 0);
	}
	if (web_form_submit(&w->doc, form, by, url, sizeof url, &post)) {
		web_set_status(w, "This form cannot be sent.");
		return WEB_REDRAW;
	}
	w->refreshes = 0;
	return go(w, url, post, -1, 0);
}

static int follow(Web *w, int link)
{
	char url[WEB_URL_MAX];
	const char *href = web_str(&w->doc, w->doc.links[link]);
	if (web_url_resolve(w->doc.base, href, url, sizeof url)) {
		web_set_status(w, "This link leads nowhere.");
		return WEB_REDRAW;
	}
	if (!may_open(w, url)) return WEB_REDRAW;
	/* Another place on the page in view: only scroll there. */
	if (web_url_fragment(url) && web_url_same_page(url, w->url)) {
		snprintf(w->url, sizeof w->url, "%s", url);
		snprintf(w->addr, sizeof w->addr, "%s", url);
		if (w->hist_at >= 0) {
			free(w->hist[w->hist_at].url);
			w->hist[w->hist_at].url = strdup(url);
		}
		scroll_to_fragment(w, url);
		web_set_status(w, "");
		return WEB_REDRAW;
	}
	w->refreshes = 0;
	return go(w, url, NULL, -1, 0);
}

static int act(Web *w, int id)
{
	if (!enabled(w, id)) return 0;
	w->refreshes = 0;
	switch (id) {
	case B_BACK: return hist_go(w, w->hist_at - 1);
	case B_FWD: return hist_go(w, w->hist_at + 1);
	case B_RELOAD:
		if (w->loading) return WEB_STOP | WEB_REDRAW;
		return go(w, w->url, NULL, w->hist_at, 0);
	case B_HOME: return go(w, WEB_HOME, NULL, -1, 0);
	}
	return 0;
}

/* The fragment under a point of the window's content, or -1. */
static int frag_at(const Web *w, int x, int y)
{
	Rect a = content(w);
	if (!rect_contains(a, x, y)) return -1;
	return web_layout_hit(&w->lay, x - a.x0, y - a.y0 + w->sy);
}

/* Is the pointer still on what was pressed? */
static int press_inside(const Web *w, int x, int y)
{
	int f = frag_at(w, x, y);
	if (f < 0) return 0;
	const WebItem *it = &w->doc.items[w->lay.frags[f].item];
	if (w->press_link >= 0) return it->link == w->press_link;
	return it->kind == WI_CONTROL && it->ref == w->press_control;
}

static int release(Web *w)
{
	int link = w->press_link, control = w->press_control, in = w->press_in;
	w->press_link = w->press_control = -1;
	w->press_in = 0;
	if (!in) return WEB_REDRAW;
	if (link >= 0 && link < w->doc.n_links) return WEB_REDRAW | follow(w, link);
	if (control < 0 || control >= w->doc.n_controls) return WEB_REDRAW;
	WebControl *c = &w->doc.controls[control];
	switch (c->type) {
	case WC_SUBMIT: return WEB_REDRAW | submit(w, c->form, control);
	case WC_CHECK: c->checked = !c->checked; break;
	case WC_RADIO:
		for (int i = 0; i < w->doc.n_controls; i++) {
			WebControl *o = &w->doc.controls[i];
			if (o->type == WC_RADIO && o->form == c->form && !strcmp(web_str(&w->doc, o->name), web_str(&w->doc, c->name)))
				o->checked = 0;
		}
		c->checked = 1;
		break;
	case WC_SELECT:
		/* Each press shows the next choice. */
		if (c->opt_count > 0) c->opt_sel = (c->opt_sel < 0 ? 1 : c->opt_sel + 1) % c->opt_count;
		break;
	}
	return WEB_REDRAW;
}

/* A change to the address or the find field only: the toolbar is drawn
 * and presented alone. With no surface, all is drawn. */
static void toolbar_damage(const Web *w, Surface *s, Rect *damage)
{
	if (!s) return;
	draw_toolbar(w, s);
	gfx_set_clip(s, rect_make(0, 0, w->w, w->h));
	*damage = rect_make(0, 0, w->w, WEB_TOOLBAR_H);
}

static int key_in_field(Web *w, Surface *s, const struct desk_event *e, Rect *damage)
{
	int cap, password;
	char *buf = edit_buf(w, &cap, &password);
	if (!buf) return 0;
	int len = (int)strlen(buf), address = w->focus == -1;
	if (w->caret > len) w->caret = len;
	switch (e->code) {
	case KEY_ENTER: case KEY_KPENTER: {
		char name[WEB_SAVE_NAME];
		if (w->focus == -2) return find(w, 1, (e->mods & DESK_MOD_SHIFT) != 0);
		if (w->focus == -3) return (web_save_as_name(w, name, sizeof name) ? WEB_SAVE_AS : 0) | WEB_REDRAW;
		if (address) return web_open(w, buf) | WEB_REDRAW;
		if (w->doc.controls[w->focus - 1].form >= 0) return submit(w, w->doc.controls[w->focus - 1].form, -1);
		return 0;
	}
	case KEY_TAB:
		/* the page's next field, or the one before with Shift; past the
		 * last (or the first), the address field, as before */
		if (w->focus > 0) {
			int back = (e->mods & DESK_MOD_SHIFT) != 0, next = 0;
			for (int i = w->focus - 1 + (back ? -1 : 1); i >= 0 && i < w->doc.n_controls; i += back ? -1 : 1)
				if (w->doc.controls[i].edit) {
					next = i + 1;
					break;
				}
			if (next) {
				focus_field(w, next, 1);
				return WEB_REDRAW;
			}
		}
		w->focus = 0;
		return WEB_REDRAW;
	case KEY_BACKSPACE:
		if (w->select_all) buf[0] = 0, w->caret = 0;
		else if (w->caret) {
			memmove(buf + w->caret - 1, buf + w->caret, (size_t)(len - w->caret) + 1);
			w->caret--;
		}
		break;
	case KEY_DELETE:
		if (w->select_all) buf[0] = 0, w->caret = 0;
		else if (w->caret < len) memmove(buf + w->caret, buf + w->caret + 1, (size_t)(len - w->caret));
		break;
	case KEY_LEFT: w->caret = w->select_all ? 0 : w->caret ? w->caret - 1 : 0; break;
	case KEY_RIGHT: w->caret = w->select_all ? len : w->caret < len ? w->caret + 1 : len; break;
	case KEY_HOME: case KEY_UP: w->caret = 0; break;
	case KEY_END: case KEY_DOWN: w->caret = len; break;
	default: {
		if (e->ch < 32 || e->ch > 255 || e->ch == 127) return 0;
		char ch = (char)e->ch;
		edit_insert(w, &ch, 1);
	}
	}
	w->select_all = 0;
	edit_show_caret(w);
	if (w->focus == -2) {
		/* what is typed is looked for at once, from where the last was found */
		if (e->code == KEY_LEFT || e->code == KEY_RIGHT || e->code == KEY_HOME || e->code == KEY_END ||
		    e->code == KEY_UP || e->code == KEY_DOWN)
			toolbar_damage(w, s, damage);
		else if (w->find[0]) find(w, 0, 0);
		else w->sel_b = w->sel_a;
		return WEB_REDRAW;
	}
	if (address || w->focus == -3) toolbar_damage(w, s, damage);
	return WEB_REDRAW;
}

int web_event(Web *w, Surface *s, const struct desk_event *e, Rect *damage)
{
	Rect a = content(w);
	int page = a.y1 - a.y0 - STEP;
	*damage = rect_make(0, 0, 0, 0);
	switch (e->kind) {
	case DESK_EV_MOUSE_DOWN: {
		if (e->code) return 0;
		if (e->y < WEB_TOOLBAR_H) {
			for (int id = 1; id < B_COUNT; id++)
				if (rect_contains(button(id), e->x, e->y) && enabled(w, id)) {
					w->pressed = id;
					w->press_in = 1;
					toolbar_damage(w, s, damage);
					return WEB_REDRAW;
				}
			Rect r = addr_rect(w);
			if (w->focus == -2 || w->focus == -3) {
				Rect f = find_rect(w);
				if (rect_contains(f, e->x, e->y)) {
					w->caret = web_field_hit(&w->lay, f, w->focus == -3 ? w->save_as : w->find, 0, w->first, e->x);
					w->select_all = 0;
					return WEB_REDRAW;
				}
			}
			if (rect_contains(r, e->x, e->y)) {
				if (w->focus == -1) {
					w->caret = web_field_hit(&w->lay, r, w->addr, 0, w->first, e->x);
					w->select_all = 0;
				} else focus_field(w, -1, 1);
				return WEB_REDRAW;
			}
			return 0;
		}
		Rect bar = bar_rect(w);
		if (rect_contains(bar, e->x, e->y)) {
			int at = e->y - bar.y0, len = bar.y1 - bar.y0, t = bar_thumb(w), to = w->sy;
			if (max_scroll(w) <= 0 || bar_travel(w) <= 0) return 0;
			if (at < WEB_BAR) to -= STEP;
			else if (at >= len - WEB_BAR) to += STEP;
			else if (at < t) to -= page;
			else if (at >= t + WEB_BAR) to += page;
			else {
				w->grab = 1;
				w->grab_at = at - t;
				return 0;
			}
			return scroll_to(w, s, to, damage) ? WEB_REDRAW : 0;
		}
		int f = frag_at(w, e->x, e->y), was = w->focus;
		const WebItem *it = f >= 0 ? &w->doc.items[w->lay.frags[f].item] : NULL;
		if (it && it->kind == WI_CONTROL && it->ref >= 0 && it->ref < w->doc.n_controls) {
			WebControl *c = &w->doc.controls[it->ref];
			if (c->edit) {
				const WebFrag *fr = &w->lay.frags[f];
				Rect r = rect_make(a.x0 + fr->x, a.y0 + fr->y - w->sy, fr->w, fr->h);
				if (w->focus != it->ref + 1) focus_field(w, it->ref + 1, 0);
				w->caret = web_field_hit(&w->lay, r, c->edit, c->type == WC_PASSWORD, w->first, e->x);
				w->select_all = 0;
				return WEB_REDRAW;
			}
			w->focus = 0;
			w->press_control = it->ref;
			w->press_in = 1;
			return WEB_REDRAW;
		}
		if (it && it->kind == WI_IMAGE && it->ref >= 0 && it->ref < w->doc.n_images && w->doc.images[it->ref].state == WIMG_OFF) {
			/* pictures are off: this one is asked for, before its link is followed */
			w->focus = 0;
			return ask_picture(w, it->ref);
		}
		w->focus = 0;
		if (it && it->link >= 0 && it->link < w->doc.n_links) {
			char url[WEB_URL_MAX];
			w->press_link = it->link;
			w->press_in = 1;
			/* the press is shown by inverting: over selected text it would not show */
			w->sel_a = w->sel_b = 0;
			if (!web_url_resolve(w->doc.base, web_str(&w->doc, w->doc.links[it->link]), url, sizeof url)) web_set_status(w, url);
			return WEB_REDRAW;
		}
		if (!rect_contains(a, e->x, e->y)) return was ? WEB_REDRAW : 0;
		/* text: choose some, or with Shift more of it */
		long p = web_layout_text_at(&w->lay, &w->doc, e->x - a.x0, e->y - a.y0 + w->sy);
		int had = w->sel_a != w->sel_b;
		if (p >= 0 && had && e->mods & DESK_MOD_SHIFT) {
			Rect box = invert_text(w, s, w->sel_b, (uint32_t)p, a);
			w->sel_b = (uint32_t)p;
			w->selecting = 1;
			if (!was && s) *damage = box;
			return WEB_REDRAW;
		}
		w->sel_a = w->sel_b = p >= 0 ? (uint32_t)p : 0;
		w->selecting = p >= 0;
		return was || had ? WEB_REDRAW : 0;
	}
	case DESK_EV_MOUSE_MOVE:
		if (w->pressed) {
			int in = rect_contains(button(w->pressed), e->x, e->y);
			if (in == w->press_in) return 0;
			w->press_in = in;
			toolbar_damage(w, s, damage);
			return WEB_REDRAW;
		}
		if (w->grab) {
			Rect bar = bar_rect(w);
			int t = bar_travel(w), at = e->y - bar.y0 - w->grab_at - WEB_BAR;
			int to = t > 0 ? (int)((long long)(at < 0 ? 0 : at > t ? t : at) * max_scroll(w) / t) : 0;
			return scroll_to(w, s, to, damage) ? WEB_REDRAW : 0;
		}
		if (w->selecting) {
			/* past the top or bottom: the page moves under the pointer */
			int y = e->y, moved = 0;
			if (y < a.y0) moved = scroll_to(w, s, w->sy - STEP, damage), y = a.y0;
			else if (y >= a.y1) moved = scroll_to(w, s, w->sy + STEP, damage), y = a.y1 - 1;
			long p = web_layout_text_at(&w->lay, &w->doc, e->x - a.x0, y - a.y0 + w->sy);
			if (p < 0 || (uint32_t)p == w->sel_b) return moved ? WEB_REDRAW : 0;
			Rect box = invert_text(w, s, w->sel_b, (uint32_t)p, a);
			w->sel_b = (uint32_t)p;
			if (!s) return WEB_REDRAW;
			if (!moved) *damage = rect_empty(box) ? rect_make(0, 0, 0, 0) : box;
			return rect_empty(*damage) && !moved ? 0 : WEB_REDRAW;
		}
		if (w->press_link >= 0 || w->press_control >= 0) {
			int in = press_inside(w, e->x, e->y);
			if (in == w->press_in) return 0;
			w->press_in = in;
			return WEB_REDRAW;
		}
		return 0;
	case DESK_EV_MOUSE_UP: {
		int id = w->pressed, flags = 0;
		w->grab = w->pressed = 0;
		if (w->selecting) {
			w->selecting = 0;
			return 0;
		}
		if (id) {
			w->press_in = 0;
			if (e->value != DESK_CANCEL && enabled(w, id) && rect_contains(button(id), e->x, e->y)) flags = act(w, id);
			if (!flags) toolbar_damage(w, s, damage);
			return flags | WEB_REDRAW;
		}
		if (w->press_link < 0 && w->press_control < 0) return 0;
		if (e->value == DESK_CANCEL) w->press_in = 0;
		else w->press_in = press_inside(w, e->x, e->y);
		if (w->press_link >= 0 && !w->loading) web_set_status(w, "");
		return release(w);
	}
	case DESK_EV_DEACTIVATE:
		w->grab = w->selecting = 0;
		if (w->pressed || w->press_link >= 0 || w->press_control >= 0) {
			w->pressed = 0;
			w->press_link = w->press_control = -1;
			return WEB_REDRAW;
		}
		return 0;
	case DESK_EV_SCROLL:
		return scroll_to(w, s, w->sy + e->value * STEP, damage) ? WEB_REDRAW : 0;
	case DESK_EV_MENU:
		return web_menu(w, e->code);
	case DESK_EV_KEY: {
		if (!e->value) return 0;
		if (e->mods & DESK_MOD_META) {
			switch (e->code) {
			case KEY_L:
				focus_field(w, -1, 1);
				return WEB_REDRAW;
			case KEY_R: return act(w, B_RELOAD) | WEB_REDRAW;
			case KEY_LEFTBRACE: case KEY_LEFT: return act(w, B_BACK) | WEB_REDRAW;
			case KEY_RIGHTBRACE: case KEY_RIGHT: return act(w, B_FWD) | WEB_REDRAW;
			case KEY_DOT: return w->loading || w->downloading ? WEB_STOP | WEB_REDRAW : 0;
			case KEY_F:
				focus_field(w, -2, 1);
				return WEB_REDRAW;
			case KEY_G:
				if (!w->find[0]) {
					focus_field(w, -2, 0);
					return WEB_REDRAW;
				}
				return find(w, 1, (e->mods & DESK_MOD_SHIFT) != 0);
			case KEY_D: return bookmark(w);
			case KEY_B:
				w->refreshes = 0;
				return go(w, "about:bookmarks", NULL, -1, 0);
			case KEY_S: return e->mods & DESK_MOD_SHIFT ? web_menu(w, DESK_MENU_APP + WEB_MENU_SAVE_AS) : WEB_SAVE;
			case KEY_E: return e->mods & DESK_MOD_SHIFT ? through_frogfind(w) : toggle_reader(w);
			case KEY_I: return toggle_pictures(w);
			case KEY_U: {
				/* the source, or from the source back to the page */
				char to[WEB_URL_MAX + 12];
				if (!strncmp(w->url, "view-source:", 12)) snprintf(to, sizeof to, "%s", w->url + 12);
				else snprintf(to, sizeof to, "view-source:%s", w->url);
				w->refreshes = 0;
				return go(w, to, NULL, -1, 0);
			}
			}
			return 0;
		}
		if (e->code == KEY_ESC) {
			if (w->loading) return WEB_STOP | WEB_REDRAW;
			if (!w->focus) return WEB_STOP;	/* the pictures still on their way */
			if (w->focus == -2 || w->focus == -3) web_set_status(w, "");
			w->focus = 0;
			snprintf(w->addr, sizeof w->addr, "%s", w->url);
			return WEB_REDRAW;
		}
		if (w->focus) return key_in_field(w, s, e, damage);
		switch (e->code) {
		case KEY_UP: return scroll_to(w, s, w->sy - STEP, damage) ? WEB_REDRAW : 0;
		case KEY_DOWN: return scroll_to(w, s, w->sy + STEP, damage) ? WEB_REDRAW : 0;
		case KEY_PAGEUP: return scroll_to(w, s, w->sy - page, damage) ? WEB_REDRAW : 0;
		case KEY_PAGEDOWN: return scroll_to(w, s, w->sy + page, damage) ? WEB_REDRAW : 0;
		case KEY_SPACE:
			return scroll_to(w, s, w->sy + (e->mods & DESK_MOD_SHIFT ? -page : page), damage) ? WEB_REDRAW : 0;
		case KEY_HOME: return scroll_to(w, s, 0, damage) ? WEB_REDRAW : 0;
		case KEY_END: return scroll_to(w, s, max_scroll(w), damage) ? WEB_REDRAW : 0;
		case KEY_TAB:
			focus_field(w, -1, 1);
			return WEB_REDRAW;
		}
		return 0;
	}
	}
	return 0;
}
