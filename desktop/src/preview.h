/*
 * preview.h - Preview: the desktop's viewer for documents that have no
 * application of their own (docs/preview.md), and what Finder's Quick Look
 * uses to show the same files.
 */
#ifndef DESK_PREVIEW_H
#define DESK_PREVIEW_H

#include <stddef.h>
#include <stdint.h>
#include "deskproto.h"
#include "gfx.h"
#include "doc.h"
#include "pdf.h"
#include "pic.h"

/* What Preview makes of a file: 0, or one of these. */
enum { PV_NONE, PV_PICTURE, PV_TEXT, PV_PDF };

/* From the first bytes (600 are enough), the name and the Mac type (four
 * bytes or NULL). *sub gets the picture format (PIC_*) or the document
 * format (DOC_*). */
int preview_kind(const uint8_t *d, size_t n, const char *name, const char *mactype, int *sub);
/* The same for a file. Reads only its start. */
int preview_file_kind(const char *path, const char *mactype);
const char *preview_kind_name(const char *path, const char *mactype);

/*
 * Quick Look: draw the file's first page or picture fitted into `area`
 * and centred there. Returns 1 if it drew, 0 if the file is not one
 * Preview shows or could not be read. Parses an untrusted file: call it in
 * a process that may die (finder_modern.h forks for it).
 */
int preview_render(const char *path, const char *mactype, Surface *s, Rect area);

/* Maps a whole file to read. NULL if it cannot be, or is empty. */
const uint8_t *preview_map(const char *path, size_t *size);

/* The application: deskpreview [-T TYPE] FILE */
int desk_preview_main(int argc, char **argv);

/* ---- the viewer, apart from its window (src/test_preview.c drives it) ---- */

enum { PV_TOOLBAR_H = 26, PV_BAR = 15 };
enum { PV_ZOOM_ONE = 1024 };	/* zoom is in 1/1024 of the file's own size */

typedef struct {
	const uint8_t *data;
	size_t size;
	char name[256];
	int kind, sub;
	Pic pic, small;		/* small: pic reduced by small_k, for zooming out */
	int small_k;
	int full_w, full_h;	/* the page in the file's own pixels, before turning */
	int pages, page;
	int partial;
	char message[160];	/* shown in place of the page */
	long budget;		/* bytes of memory for the stored picture */
	/* a PDF (PV_PDF): pic is the page drawn for one zoom */
	Pdf *pdf;
	int drawn_zoom, drawn_turn, skipped;
	/* a document's text (PV_TEXT), in lines as wide as the window */
	Doc doc;
	uint32_t *line;		/* where each starts in doc.text; bit 31: in bold */
	int lines, line_cap;
	int scale;		/* text size: 1 to 3 */
	uint8_t width[2][256];	/* of each character, plain and bold */
	size_t anchor, head;	/* the selection, from where it began */
	/* the view */
	int w, h;		/* window contents */
	int zoom, fit, turn;
	int sx, sy;		/* scroll position, in zoomed pixels */
	int pressed;		/* toolbar button held, or 0 */
	int grab, grab_x, grab_y;	/* 1 panning, 2 and 3 a scroll box, 4 selecting */
} Preview;

/* What an event asks of the caller. */
enum { PV_REDRAW = 1, PV_RELOAD = 2, PV_CLOSE = 4 };

void pv_init(Preview *p, const uint8_t *data, size_t size, const char *name, const char *mactype, long budget);
/* The page's size without decoding it all. 0 or -1 (p->message says why). */
int pv_probe(Preview *p);
/* Decode page p->page. 0 or -1 with the message set. */
int pv_load(Preview *p);
void pv_free(Preview *p);		/* what pv_load made */
void pv_close(Preview *p);		/* everything */
/* The page was drawn for another zoom: pv_load would sharpen it. */
int pv_stale(const Preview *p);
/* The window contents that show the page whole, within max_w x max_h. */
void pv_best_size(const Preview *p, int max_w, int max_h, int *w, int *h);
void pv_resize(Preview *p, int w, int h);
void pv_draw(Preview *p, Surface *s);
/* Returns PV_* flags. A scroll may already have drawn into s; *damage is
 * then what to present (empty: draw everything if PV_REDRAW is set). */
int pv_event(Preview *p, Surface *s, const struct desk_event *e, Rect *damage);
/* Edit menu: the DESK_EDIT_* that apply now. */
unsigned pv_edit(const Preview *p);
void pv_select_all(Preview *p);
/* The selected text as the clipboard wants it (MacRoman, CR), to free. */
char *pv_copy(const Preview *p, size_t *n);

#endif
