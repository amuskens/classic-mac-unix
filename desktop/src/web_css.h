/*
 * web_css.h - style sheets for Expedition, between web_css.c and the
 * reader of pages (web_html.c). See docs/expedition.md.
 *
 * Only what can change the flat list of items is kept: whether an element
 * is seen, whether it is a block, its colours, weight, slant, size,
 * family (of the three Expedition has), alignment, decoration, list marks and left margin. A rule whose
 * declarations are all of other kinds is dropped as it is read, and so is
 * a selector Expedition cannot test: one about the pointer or the focus,
 * about what comes after the element, or ::before and ::after.
 */
#ifndef DESK_WEB_CSS_H
#define DESK_WEB_CSS_H

#include <stddef.h>
#include <stdint.h>

/* The properties, as the cascade gives them. */
enum {
	CP_DISPLAY, CP_VIS, CP_COLOR, CP_BG, CP_WEIGHT, CP_SLANT, CP_DECO, CP_ALIGN, CP_SIZE,
	CP_WHITE, CP_LIST, CP_MARGIN, CP_PADDING, CP_TRANSFORM,
	CP_POS, CP_TINY_W, CP_TINY_H, CP_OVERFLOW, CP_CLIP, CP_OFF, CP_INDENT_OFF,
	CP_FAMILY,
	CP_N,
	CP_VAR = 200		/* a custom property (--name): only for var() */
};
enum { D_BLOCK = 1, D_INLINE, D_LIST, D_NONE };
enum { CSS_TRANSPARENT = -1 };
enum { A_LEFT, A_CENTER, A_RIGHT };
enum { DECO_UNDER = 1, DECO_STRIKE = 2 };
enum { FAM_SANS, FAM_SERIF, FAM_MONO };

typedef struct CssSheet CssSheet;

/* An element as selectors see it. Names are hashed (css_hash). */
enum { CSS_CLASSES = 8, CSS_NODE_ATTRS = 4, CSS_PREV = 4 };
typedef struct { uint32_t name, val; } CssPair;	/* hashes, both in lower case */
typedef struct {
	uint16_t tag;		/* web_tag_id */
	uint16_t index;		/* among its parent's elements, from 1 */
	uint8_t ncls, link;	/* link: an <a> with an href */
	uint8_t nattr;
	uint32_t id;
	uint32_t cls[CSS_CLASSES];
	CssPair attr[CSS_NODE_ATTRS];	/* some others, for [name=value] on what encloses */
} CssNode;

/* The element's own attributes: hashed, and as written for [a^=b]. */
typedef struct {
	uint32_t name, val;
	const char *raw;
	int rawn;
} CssAttr;

/* Where the element stands: what encloses it, anc[0] the outermost and
 * anc[depth-1] its parent, and before each of those and before it the
 * elements next to them, nearest first (prev[depth] are its own). */
typedef struct {
	const CssNode *anc;
	int depth;
	const CssNode (*prev)[CSS_PREV];
	const uint8_t *nprev;
} CssTree;

typedef struct {
	uint32_t set;		/* 1 << CP_ for each property given */
	int16_t v[CP_N];
	uint64_t prio[CP_N];
} CssStyle;

/* The sheets that apply to a page, in the order of the page. */
enum { CSS_USES = 24, CSS_VARS = 512 };
typedef struct {
	const CssSheet *use[CSS_USES];
	int n;
	int width;		/* of the window, for @media */
	int width_lo, width_hi;	/* the widths at which the sheets read as at width (0 and CSS_WIDE: any) */
	struct { uint32_t name; const char *val; } var[CSS_VARS];
	int n_var;
	long spent;		/* matching work done for the page (css_match) */
} CssCascade;
enum { CSS_WIDE = 32767 };

uint32_t css_hash(const char *s, size_t n);
uint32_t css_hash_lower(const char *s, size_t n);
int web_tag_id(const char *name);	/* web_html.c */

/* Read a sheet. Uses at most about max_bytes; a longer one is cut short,
 * keeping the rules read so far. Never NULL unless out of memory. */
CssSheet *css_parse(const char *url, const char *text, size_t n, long max_bytes);
/* A sheet that could not be had: remembered so as not to ask again. */
CssSheet *css_failed(const char *url);
void css_free(CssSheet *s);
const char *css_url(const CssSheet *s);
long css_bytes(const CssSheet *s);
int css_rules(const CssSheet *s);
int css_is_failed(const CssSheet *s);
/* The sheets it imports (@import), as written. */
int css_imports(const CssSheet *s);
const char *css_import(const CssSheet *s, int i);

/* After the cascade's sheets are in place: gather :root's custom
 * properties for var(), and narrow width_lo and width_hi by their @media
 * rules. */
void css_cascade_ready(CssCascade *c);
/* The style the sheets give an element. The work is bounded, for each
 * element and for the page (c->spent): an element past that gets no more
 * of the rules. */
void css_match(CssCascade *c, const CssNode *node, const CssAttr *attrs, int n_attrs,
	       const CssTree *tree, CssStyle *out);
/* A style attribute, which outweighs any sheet. */
void css_inline(const CssCascade *c, const char *text, size_t n, CssStyle *out);
/* A colour as HTML attributes write it (bgcolor="#ffcc00", "red"): a
 * palette entry, or -1. */
int css_color_attr(const char *text);
/* A list of font families (font-family, <font face>): the first that is
 * known, as FAM_SANS, FAM_SERIF or FAM_MONO, or -1 if none is. */
int css_family(const char *list);
/* Does a media list (<link media=...>) hold in a window this wide? If
 * lo and hi are given, [*lo, *hi] is narrowed to the widths at which the
 * answer stays the same. */
int css_media_ok(const char *text, int width, int *lo, int *hi);

#endif
