/*
 * web.h - Expedition, the desktop's web browser (docs/expedition.md).
 *
 * A page is read once into a flat list of items (web_html.c): runs of
 * text with a style, breaks, pictures and form controls. There is no
 * document tree and there are no scripts. web_layout.c breaks the
 * items into lines as wide as the window and draws them; web_css.c reads
 * style sheets and tells the reader how each element looks; web.c is the
 * window's contents: the toolbar, the address, scrolling, links, history.
 * web_reader.c holds what the reader view and lean fetching go by.
 * web_app.c is the application, and web_fetch.c runs the helper that does
 * the network's work (tools/expedition/fetch.c: libcurl and Mbed TLS).
 *
 * Text in the document is MacRoman, as the desktop's fonts are. Addresses
 * are UTF-8. Every page is untrusted: each length and index is checked.
 */
#ifndef DESK_WEB_H
#define DESK_WEB_H

#include <stddef.h>
#include <stdint.h>
#include "deskproto.h"
#include "gfx.h"
#include "pic.h"

#define WEB_NAME "Expedition"
#define WEB_URL_MAX 2048
#define WEB_HOME "about:home"
/* Expedition's own page about itself (File > About Expedition) */
#define WEB_ABOUT_PAGE "about:expedition"
/* what the helper is linked with (tools/linux-apps/git.sh) */
#define WEB_LIBCURL "8.23.0"
#define WEB_MBEDTLS "3.6.8"
#define WEB_ZLIB "1.4"
/* Expedition's menu items (web_app.c sends them, web_menu takes them):
 * File's, and About, which the desktop puts in the Apple menu. */
enum { WEB_MENU_LOCATION = 1, WEB_MENU_SAVE, WEB_MENU_SAVE_AS, WEB_MENU_ABOUT };
/* the longest name Save As takes, in bytes of UTF-8 */
#define WEB_SAVE_NAME 256
/* FrogFind answers in plain HTML made for old computers, over plain
 * http: other search services turn away a browser that runs no scripts. */
#define WEB_SEARCH "http://frogfind.com/"

/* ------------------------------------------------- addresses (web_url.c) */

enum { WEB_SCHEME_NONE, WEB_HTTP, WEB_HTTPS, WEB_FILE, WEB_ABOUT, WEB_FTP, WEB_SCHEME_OTHER };
int web_url_scheme(const char *url);
/* The address `ref` on a page at `base`, complete and escaped. base may be
 * NULL for an address that must stand alone. 0, or -1 if there is none. */
int web_url_resolve(const char *base, const char *ref, char *out, size_t size);
/* What was typed in the address field as an address: a name gets
 * https:// (*guessed is then 1: plain http is worth a try if that
 * fails, and a search if there is no server of that name), a name that
 * begins with "ftp." ftp://, a path file://, and anything else becomes a
 * search. */
void web_url_typed(const char *typed, char *out, size_t size, int *guessed);
/* MacRoman text as a form submits it: UTF-8, percent-escaped, + for a
 * blank. Returns the length, without the NUL it always writes. */
size_t web_url_escape(const char *text, char *out, size_t size);
/* An absolute path as a file: address that names that file: every byte
 * that would mean something else in an address (#, ?, %, blanks, what is
 * not ASCII) is escaped. 0, or -1 if it is not absolute or does not fit. */
int web_url_file(const char *path, char *out, size_t size);
/* The part after #, or NULL. */
const char *web_url_fragment(const char *url);
/* 1 if a and b name the same page (they differ at most after #). */
int web_url_same_page(const char *a, const char *b);
/* Is a reply a file to keep rather than a page to show? 1 if its
 * Content-Disposition says "attachment", or it is of a kind Expedition
 * cannot show (web_content_kind 0); body is its first n bytes. */
int web_download_wanted(const char *type, const char *disposition, const char *body, size_t n, const char *url);
/* The name to keep a download under: the file name the server gives
 * (filename*= before filename=), else the last part of the address, else
 * its host; in letters a file name may have, at most 63 bytes, no leading
 * dot. Always a name, "download" at worst. */
void web_download_name(const char *url, const char *disposition, char *name, size_t size);

/* ------------------------------------------- FTP folders (web_ftp.c) */

/* The type the helper gives what an FTP server lists of a folder. */
#define WEB_FTP_LISTING "text/x-ftp-listing"
/* No folder's page is made larger than this. */
#define WEB_FTP_PAGE_MAX (2u << 20)
/* The listing of the folder at url (n bytes) as a page of links: malloc,
 * *out_n its length; NULL if there is no memory for it. */
char *web_ftp_page(const char *url, const char *list, size_t n, size_t *out_n);

/* ------------------------------------------------ the page (web_html.c) */

enum {
	WI_TEXT, WI_BREAK, WI_RULE, WI_IMAGE, WI_CONTROL, WI_MARK, WI_GAP,
	/* A table's frame: what lies between a WI_CELL and the next WI_CELL,
	 * WI_ROW or WI_TABLE_END of the same table is one cell. WI_TABLE:
	 * ref is the width the page asks for (pixels, or minus a percentage),
	 * space the padding of its cells. WI_CELL: ref is how many columns
	 * it spans, len the width it asks for. */
	WI_TABLE, WI_ROW, WI_CELL, WI_TABLE_END
};
enum {
	WS_BOLD = 1, WS_ITALIC = 2, WS_UNDER = 4, WS_STRIKE = 8,
	WS_PRE = 16,	/* text: kept as written, lines not broken at blanks. A break: one the page asked for (<br>) */
	WS_CENTER = 32, WS_BIG = 64, WS_RIGHT = 128,
	WS_NOUNDER = 256,	/* a link the page wants without its line */
	WS_BG = 512,		/* bg is painted behind the text */
	/* The family, of the faces Expedition has (web_font.c): neither
	 * is sans, which in body text is the desktop's own font. */
	WS_SERIF = 1024, WS_MONO = 2048
};
#define WS_FAMILY (WS_SERIF | WS_MONO)

typedef struct {
	uint8_t kind;
	uint8_t indent;		/* left margin, in units of WEB_INDENT pixels */
	uint8_t space;		/* WI_BREAK: blank pixels before the next line */
	uint8_t ink, bg;	/* palette entries: the text, and what is behind it */
	uint16_t style;
	uint32_t text, len;	/* in WebDoc.pool */
	int32_t link;		/* index into WebDoc.links, or -1 */
	int32_t ref;		/* WI_IMAGE, WI_CONTROL: which one */
} WebItem;

enum { WEB_LOGINS = 4 };	/* servers whose names and passwords are kept at once */
enum { WEB_INDENT = 4, WEB_MARGIN = 8 };

/* How light a palette entry is, 0 to 255. */
static inline int web_lum(int c)
{
	return (desk_palette[c][0] * 299 + desk_palette[c][1] * 587 + desk_palette[c][2] * 114) / 1000;
}

enum {
	WIMG_WAIT, WIMG_OK, WIMG_BAD,
	WIMG_OFF	/* not fetched because pictures are off: a click fetches it */
};
typedef struct {
	uint32_t src, alt;	/* pool strings: UTF-8 address, MacRoman text */
	int16_t attr_w, attr_h;	/* what the page says, or 0 */
	uint8_t state;
	Pic pic;
} WebImage;

enum { WC_TEXT, WC_PASSWORD, WC_HIDDEN, WC_SUBMIT, WC_CHECK, WC_RADIO, WC_SELECT };
enum { WEB_FIELD_MAX = 512 };
typedef struct {
	uint8_t type, checked;
	int16_t form;		/* index into WebDoc.forms, or -1 */
	int16_t width;		/* pixels */
	uint32_t name;		/* pool string, UTF-8 */
	uint32_t value;		/* pool string, MacRoman: what it sends */
	uint32_t label;		/* WC_SUBMIT: what the button says */
	char *edit;		/* WC_TEXT, WC_PASSWORD: WEB_FIELD_MAX bytes of MacRoman, in place of value */
	int32_t opt_first, opt_count, opt_sel;	/* WC_SELECT: its WebDoc.options */
} WebControl;

typedef struct { uint32_t label, value; } WebOption;	/* pool strings, MacRoman */
typedef struct { uint32_t action; int post; } WebForm;
typedef struct { uint32_t name; int32_t item; } WebAnchor;

typedef struct {
	char *pool;
	size_t pool_n, pool_cap;
	WebItem *items;
	int n_items, cap_items;
	uint32_t *links;	/* pool strings: the address as the page wrote it */
	int n_links, cap_links;
	WebImage *images;
	int n_images, cap_images;
	WebControl *controls;
	int n_controls, cap_controls;
	WebOption *options;
	int n_options, cap_options;
	WebForm *forms;
	int n_forms, cap_forms;
	WebAnchor *anchors;
	int n_anchors, cap_anchors;
	char title[96];		/* MacRoman */
	char base[WEB_URL_MAX];	/* what relative addresses start from */
	char refresh[WEB_URL_MAX];	/* <meta http-equiv=refresh>: go there, or empty */
	uint32_t need[8];	/* pool strings: style sheets the page names that are not at hand */
	int n_need;
	int sheets;		/* style sheets that were used */
	int width_lo, width_hi;	/* the window widths at which the sheets read the same (web_css.h) */
	uint8_t bg;		/* the page's background, a palette entry */
	int kind;		/* web_content_kind of the reply */
	int partial;		/* the page was longer than the memory allowed */
	long used, max;		/* bytes */
	uint8_t reader;		/* the reader view: 1 this is it, 2 it left too little, so this is the whole page */
	uint8_t read_as;	/* how far the reader view went: 2 the page's main part, 1 the page without furniture, 0 all of it */
	uint8_t scripted;	/* the page is built by scripts: a notice at its top offers FrogFind */
} WebDoc;

/* Style sheets fetched for pages, kept by address for the next page of the
 * same site. Each is read once (web_css.c). */
struct CssSheet;
enum { WEB_SHEETS = 10 };
typedef struct {
	struct CssSheet *sheet[WEB_SHEETS];
	unsigned used[WEB_SHEETS];	/* the page that last used it */
	unsigned page;
	long max;		/* bytes for all of them */
	int width;		/* the window's, for @media */
	int off;		/* show pages without their style sheets */
	/* How the window reads its pages, which web_parse learns with the
	 * sheets. */
	int reader;		/* the reader view: leave the page's furniture out */
	int read_as;		/* 0, or for the page in hand read again: 1 + its WebDoc.read_as, to begin there */
	int no_pics;		/* pictures are off: they wait for a click (WIMG_OFF) */
} WebStyles;
struct CssSheet *web_styles_find(WebStyles *ws, const char *url);
/* Keep a sheet (read from data, or NULL: it could not be had). */
void web_styles_add(WebStyles *ws, const char *url, const char *data, size_t n);
void web_styles_free(WebStyles *ws);

/* Read a page. type is the Content-Type header (may be NULL). Uses at
 * most about max_bytes of memory. Always leaves a document to show. The
 * style sheets the page names come from ws (may be NULL); those not there
 * are listed in d->need. */
void web_parse(WebDoc *d, const char *url, const char *type, const char *body, size_t n, long max_bytes, WebStyles *ws);
void web_doc_free(WebDoc *d);
static inline const char *web_str(const WebDoc *d, uint32_t at) { return at < d->pool_n ? d->pool + at : ""; }
/* What kind of page a reply is: 1 a page of HTML, 2 plain text, 3 a
 * picture, 0 none that Expedition shows. */
int web_content_kind(const char *type, const char *body, size_t n, const char *url);
/* The form's submission when control `by` is pressed (-1: Return in a
 * field). Writes the address to go to; *post is the body to send, to
 * free, or NULL. 0, or -1 if the form cannot be sent. */
int web_form_submit(const WebDoc *d, int form, int by, char *url, size_t size, char **post);
/* ------------------------------- reading and fetching (web_reader.c) */

/* Does a class or an id (names parted by blanks) say that its element is
 * furniture of the page and not what the page is about: a menu, a side
 * bar, a footer, a cookie notice, advertising? */
int web_furniture(const char *names, size_t n);
/* 1 if the text of a short page (lower case) says that it needs scripts. */
int web_wants_scripts(const char *text);
/* 1 for the address of a picture that is only there to count readers. */
int web_tracker(const char *src);
/* 1 if two addresses belong to one site: their hosts end in the same
 * registered name, which is the last two labels, or one more under a
 * two-letter country's co, com, org, ac and the like (example.co.uk) and
 * under the commonest hosts that give their users names (a.github.io).
 * An approximation: there is no list of public suffixes here. */
int web_same_site(const char *a, const char *b);
/* The address of FrogFind's reader for a page: WEB_FROGFIND_READ after
 * the page's own scheme, then the page's address without a name and
 * password. 0, or -1 for a page FrogFind could not fetch (a file, a host
 * that is a number or of the local network), FrogFind's own, or one whose
 * address is too long. */
int web_frogfind(const char *url, char *out, size_t size);
#define WEB_FROGFIND_READ "://frogfind.com/read?a="

/* The application: deskweb [ADDRESS or FILE] */
int desk_web_main(int argc, char **argv);
int web_html_selfcheck(void);

/* --------------------------------------------- the lines (web_layout.c) */

typedef struct {
	int32_t y;		/* top, from the top of the page */
	int16_t x, w, h, asc;	/* asc < 0: a row's or a cell's background */
	uint32_t item, text, len;	/* a background: its height in full (h stops at 32767), and its frame */
} WebFrag;

/* How tall a fragment is: a background may be taller than h holds. */
static inline int32_t web_frag_h(const WebFrag *f) { return f->asc < 0 ? (int32_t)f->text : f->h; }

typedef struct {
	int32_t y;
	int32_t h;		/* a table's row is one line, and may be very tall */
	uint32_t first;		/* its first WebFrag */
} WebLine;

/* The faces text is drawn in: family (sans, serif, mono), then WS_BIG,
 * then WS_BOLD. Sans that is not big is the desktop's font (gfx.c); the
 * others are bundled (web_font.c). */
enum { WEB_FACES = 12 };
static inline int web_face(int style)
{
	return (style & WS_MONO ? 8 : style & WS_SERIF ? 4 : 0) + (style & WS_BIG ? 2 : 0) + (style & WS_BOLD ? 1 : 0);
}
int web_face_bundled(int face);
/* Each character's advance in a bundled face (0 below a blank). */
void web_face_widths(int face, uint8_t cw[256]);
/* Draw n characters of MacRoman in a bundled face, going by the advances
 * cw (web_face_widths). Returns the x after them. */
int web_face_draw(Surface *s, int face, int x, int base, const unsigned char *t, int n, uint8_t ink, const uint8_t *cw);

typedef struct {
	WebFrag *frags;
	int n_frags, cap_frags;
	WebLine *lines;
	int n_lines, cap_lines;
	int width, height;
	uint8_t cw[WEB_FACES][256];	/* the advance of each character in each face (web_face), in pixels */
	int rom;		/* the Mac's own fonts: all of MacRoman can be drawn */
} WebLayout;

/* What the view adds to the page as it is drawn. */
typedef struct {
	int press_link;		/* shown pressed, or -1 */
	int press_control;	/* a button held down, or -1 */
	int focus;		/* the control being typed in, or -1 */
	int caret, first;	/* in the focused field: byte offset, and pixels scrolled */
	int select_all;
} WebMarks;

void web_layout(WebLayout *l, const WebDoc *d, int width);
void web_layout_free(WebLayout *l);
/* Draw what lies in clip. The page's top-left corner is at ox, oy. */
void web_layout_draw(const WebLayout *l, const WebDoc *d, Surface *s, int ox, int oy, Rect clip, const WebMarks *m);
/* The fragment at a point of the page, or -1. */
int web_layout_hit(const WebLayout *l, int x, int y);
/* The top of the line that holds an item, for #anchors and for keeping
 * the place when the lines change. */
int web_layout_item_y(const WebLayout *l, int item);
int web_layout_item_at(const WebLayout *l, int y);
/* A one-line text field, shared by the page's fields and the address. */
void web_field_draw(const WebLayout *l, Surface *s, Rect r, const char *text, int password,
		    int focus, int caret, int first, int select_all);
int web_field_hit(const WebLayout *l, Rect r, const char *text, int password, int first, int x);
int web_field_scroll(const WebLayout *l, Rect r, const char *text, int password, int caret, int first);
/* Where the text between two offsets in the pool is set, in the pieces
 * that reach between page heights y0 and y1: up to max rectangles in
 * page coordinates. */
int web_layout_range(const WebLayout *l, const WebDoc *d, uint32_t from, uint32_t to, int y0, int y1, Rect *out, int max);
/* The offset in the pool of the text nearest a point of the page, or -1. */
long web_layout_text_at(const WebLayout *l, const WebDoc *d, int x, int y);

/* ------------------------------------------------------ the view (web.c) */

enum { WEB_TOOLBAR_H = 26, WEB_BAR = 15, WEB_STATUS_H = 15, WEB_HISTORY = 24 };

typedef struct {
	char *url, *body;
	size_t n;
	char type[64];
	int sy;
	int partial;		/* the body was cut short */
} WebEntry;

typedef struct {
	WebDoc doc;
	WebLayout lay;
	char url[WEB_URL_MAX];	/* the page shown */
	int w, h, sy;
	long budget;		/* bytes for one page and its pictures */
	long pic_bytes;		/* held by the pictures of this page */
	int show_images;
	int img_next;		/* the first picture not yet asked for */
	WebStyles styles;
	int sheet_next;		/* the first of doc.need not yet asked for */
	int restyles;		/* times the page was read again for its sheets */
	unsigned gen;		/* changes when the document does */
	/* history: hist[at] is the page shown */
	WebEntry hist[WEB_HISTORY];
	int hist_n, hist_at;
	/* the address field, and whichever field has the keys */
	char addr[WEB_URL_MAX];
	int focus;		/* 0 none, -1 the address, -2 the find field, -3 Save As, else 1 + a control */
	int caret, first, select_all;
	/* Selected text, as offsets in doc.pool: from sel_a to sel_b,
	 * whichever way round. Found text is selected. */
	uint32_t sel_a, sel_b;
	int selecting;		/* the button is down and choosing it */
	char find[64];		/* the field shown in place of the address while focus is -2 */
	char save_as[96];	/* the Save As field, in its place while focus is -3 */
	/* bookmarks: lines of "address<Tab>title" */
	char *bookmarks;
	/* Names and passwords given on the sign-in page, for this run only:
	 * "basic\nname\npassword\n" (or "digest\n...", the way the server
	 * asked) for each server (scheme://host:port). */
	struct {
		char origin[256];
		char cred[530];
	} logins[WEB_LOGINS];
	int login_next;
	/* The sign-in page in view asks for this address's server. */
	struct {
		char url[WEB_URL_MAX];
		char realm[200];
		int digest;	/* it asked for HTTP Digest, not Basic */
		int failed;	/* a name and a password were sent and not taken */
	} ask;
	/* loading */
	int loading;
	int downloading;	/* the application has a download under way: Command-. stops it */
	int refreshes;		/* <meta refresh> followed in a row */
	char status[200];
	/* What web_event asks the application to fetch (WEB_GO). */
	struct {
		char url[WEB_URL_MAX];
		char *post;	/* to free, or NULL */
		int at;		/* the history entry it fills, or -1 for a new one */
		int guessed;	/* https was assumed: try http if it fails */
		char typed[256];	/* what was typed, when guessed: searched for if there is no such server */
		int source;	/* show the page's source as text (view-source:) */
	} req;
	/* presses */
	int pressed;		/* toolbar button */
	int press_link, press_control, press_in;
	int grab, grab_at;	/* 1: the scroll box */
} Web;

/* What an event asks of the application. */
enum {
	WEB_REDRAW = 1,
	WEB_GO = 2,		/* fetch w->req, then web_page or web_failed */
	WEB_STOP = 4,		/* give up the fetch in hand */
	WEB_TITLE = 8,		/* the page changed: set the window's title */
	WEB_COPY = 16,		/* put web_copy on the clipboard */
	WEB_PASTE = 32,		/* call web_paste with the clipboard's text */
	WEB_IMAGES = 64,	/* pictures may be wanted: ask web_next_image */
	WEB_SAVE = 128,		/* save web_saved in Downloads */
	WEB_BOOKMARKS = 256,	/* the bookmarks changed: keep web_bookmarks */
	WEB_PREFS = 512,	/* the preferences changed: keep web_prefs */
	WEB_SAVE_AS = 1024	/* save web_saved under web_save_as_name, then web_saved_as */
};

/* A paragraph for the top of the home page, or NULL: the application's
 * word on how it runs (web_confine.c). */
extern const char *web_home_notice;
void web_init(Web *w, long budget);
void web_close(Web *w);
/* The window's new size. Returns WEB_IMAGES if the page was read again
 * for its @media rules (it may want other sheets and pictures now). */
int web_resize(Web *w, int width, int height);
void web_draw(Web *w, Surface *s);
/* Only the status line; returns what to present. */
Rect web_draw_status(const Web *w, Surface *s);
/* Returns WEB_* flags. *damage is what to present if WEB_REDRAW is set and
 * it is not empty (web_event has drawn it); empty: draw everything. */
int web_event(Web *w, Surface *s, const struct desk_event *e, Rect *damage);
/* Go to an address as if it had been typed. Returns WEB_* flags. */
int web_open(Web *w, const char *typed);
/* The application's answers to WEB_GO. web_page takes body (malloc). */
int web_page(Web *w, const char *url, const char *type, char *body, size_t n, int partial);
int web_failed(Web *w, const char *url, const char *why);
void web_set_status(Web *w, const char *text);
void web_stopped(Web *w);
/* Pictures: the next one to fetch (its address in url), or -1. Then
 * web_image with what came, or with NULL if nothing did. Returns 1 if the
 * lines changed and all is to be drawn, 0 if only the picture's place. */
int web_next_image(Web *w, char *url, size_t size);
int web_image(Web *w, int image, const uint8_t *data, size_t n);
/* Style sheets come first, in the same way: the page is read again with
 * them when the last has come. web_sheet returns WEB_* flags. */
int web_next_sheet(Web *w, char *url, size_t size);
int web_sheet(Web *w, int sheet, const char *data, size_t n);
/* Edit menu. */
unsigned web_edit(const Web *w);
int web_menu(Web *w, int code);		/* F_COPY, F_PASTE, F_ALL, F_CUT, F_CLEAR */
char *web_copy(const Web *w, size_t *n);	/* MacRoman, to free */
void web_paste(Web *w, const char *text, size_t n);
const char *web_title(const Web *w);
/* Bookmarks: the application reads them in at the start and writes them
 * out after WEB_BOOKMARKS. */
void web_set_bookmarks(Web *w, const char *text, size_t n);
const char *web_bookmarks(const Web *w);
/* Preferences, kept the same way after WEB_PREFS: lines of a name and a
 * value ("pictures off"). web_prefs writes them and returns the length. */
void web_set_prefs(Web *w, const char *text, size_t n);
size_t web_prefs(const Web *w, char *out, size_t size);
/* What the status line shows. */
const char *web_status(const Web *w);
/* 1 if a picture or style sheet at url may be fetched with the cookies:
 * it is of the site of the page in view (web_same_site). That holds for
 * the address asked for; where the server sends the fetch on to another
 * host it is asked again (WEB_COOKIES_HOST). */
int web_wants_cookies(const Web *w, const char *url);
/* The name and password given for url's server in this run, as a fetch
 * sends them (web_fetch_start), or NULL. */
const char *web_login_for(const Web *w, const char *url);
/* A reply 401 from url, whose server asks a name and a password for
 * realm (by HTTP Digest, or else Basic): the sign-in page, of
 * Expedition's own, in its place. Flags. */
int web_login_asked(Web *w, const char *url, const char *realm, int digest);
/* web_init made the home page before the application could read the
 * bookmarks or set web_home_notice (it confines itself in between). Make
 * it again where it stands, if it is the page in view and no other page
 * is on its way. Flags as from web_open, 0 if nothing was done. */
int web_home_again(Web *w);
/* The page shown, to be saved after WEB_SAVE, and a file name for it; or
 * NULL with the reason in the status line. */
const char *web_saved(Web *w, size_t *n, char *name, size_t size);
/* After WEB_SAVE_AS: the name typed in the Save As field, as UTF-8, or 0
 * with the reason in the status line (empty, a '/', a leading '.').
 * web_saved_as closes the field once the page is saved; until then it
 * stays open, for another name. */
int web_save_as_name(Web *w, char *out, size_t size);
void web_saved_as(Web *w);

/* -------------------------------------------- fetching (web_fetch.c) */

typedef struct {
	int pid, fd;		/* the helper and its pipe, or -1 */
	char *buf;
	size_t n, cap, max;
	size_t body;		/* where the body starts in buf, once head is 1 */
	size_t parsed;		/* how far the helper's lines have been read */
	int head;
	int status;		/* HTTP status */
	int done, truncated;
	char url[WEB_URL_MAX];	/* where the reply came from, after redirections */
	char moved[WEB_URL_MAX];	/* WEB_COOKIES_HOST: the address on another host that it was sent on to, not fetched */
	char type[64];
	char stage[96];		/* what the helper is doing, for the status line */
	char error[400];
	char disposition[300];	/* the Content-Disposition, or "" */
	char realm[200];	/* a reply 401: what the server asks a name and a password for, or "" */
	int digest;		/* and it asks by HTTP Digest, not Basic */
	long long length;	/* the Content-Length, or -1 */
	/* A download: the body goes to sink as it comes, not into buf, and
	 * max does not hold. got counts what was written; sink_error is the
	 * errno of a write that failed (the fetch is then ended). */
	int sink, sink_error;
	long long got;
	/* With sniff set, web_fetch_read returns 2 once, when the head and the
	 * first WEB_SNIFF bytes of the body (or all of a shorter one) are in
	 * buf: enough to tell a page from a file to keep. */
	int sniff, sniffed;
	int slot;		/* the starter's slot of the helper (web_confine.h) */
} WebFetch;

enum { WEB_SNIFF = 1024 };

/* Which cookies a fetch has. */
enum {
	WEB_NO_COOKIES,		/* none sent and none kept: the cookie jar is left out */
	WEB_COOKIES,		/* the jar, wherever the address leads: a page, or what a form sends */
	WEB_COOKIES_HOST	/* the jar, for the host of the address only: a redirection to another host is
				 * not followed but reported in f->moved (what belongs to a page) */
};
/* Start fetching. post, accept and auth may be NULL. auth is a name and a
 * password, "name\npassword\n" in UTF-8, for a server that asks for them
 * (web_login_for). 0, or -1 with f->error. */
int web_fetch_start(WebFetch *f, const char *url, const char *post, const char *accept, size_t max, int cookies, const char *auth);
/* Read what has arrived. 1 when the reply is complete (or failed: then
 * f->error is set), 0 while there is more to come, 2 (with f->sniff) when
 * there is enough of it to decide what it is. */
int web_fetch_read(WebFetch *f);
/* From here on write the body to fd, starting with what buf holds: the
 * fetch becomes a download. 0, or -1 with f->sink_error. */
int web_fetch_sink(WebFetch *f, int fd);
/* Move the helper of a page's fetch to the download slot, so that pages
 * can be fetched while it goes on. 0, or -1 (it is then ended). */
int web_fetch_keep(WebFetch *f);
void web_fetch_stop(WebFetch *f);
/* The body, handed over (malloc; the fetch forgets it). */
char *web_fetch_take(WebFetch *f, size_t *n);

#endif
