/* findindex.h - the Finder's file index and its queries (docs/search.md).
 *
 * deskindex writes the index; Finder maps it read-only and queries it.
 * The file is native-endian and is only read on the machine that wrote it:
 *
 *   FidxHeader | FidxMask[count] | FidxEntry[count] | name text
 *
 * A complete index also ranks every name in Finder's order, so sorting
 * thousands of results compares integers, not names: a 68030 cannot
 * afford hundreds of thousands of name comparisons per keystroke.
 *
 * Entries come parent first, so one pass in file order can carry facts
 * from a folder to everything below it. Entries 0..roots-1 are the roots;
 * their names are absolute paths. Other names are leaf names. Names are
 * not terminated: each entry gives its length (1..255 bytes).
 *
 * The masks are what make a query affordable on a 68030: a query first
 * compares two 32-bit words per entry and reads a name only when every
 * character it needs is there. Portable C, no allocation per entry. */
#ifndef FINDINDEX_H
#define FINDINDEX_H
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define FIDX_MAGIC 0x46494458u	/* "FIDX" */
#define FIDX_VERSION 2
#define FIDX_NONE 0xffffffffu
enum {
	FIDX_COMPLETE = 1,
	FIDX_UNWATCHED = 2,	/* the inotify budget ran out */
	FIDX_RANKED = 4,	/* entries carry their place in name order */
};

typedef struct {
	uint32_t magic, version, flags, count;
	uint32_t names;		/* bytes of name text */
	uint32_t built;		/* when written (time_t, seconds) */
	uint32_t roots;
	uint32_t reserved;
} FidxHeader;

typedef struct {
	uint32_t chars;		/* every character class in the name */
	uint32_t words;		/* the classes that start a word */
} FidxMask;

typedef struct {
	uint32_t parent;	/* FIDX_NONE for a root */
	uint32_t name;		/* offset in the name text */
	uint32_t size;		/* bytes of the data fork, saturated */
	uint32_t mtime;
	uint32_t rank;		/* place in Finder's name order (FIDX_RANKED) */
	char type[4];		/* Mac file type, or zeros */
	uint8_t len, kind, flags, pad;
} FidxEntry;

/* What an entry is. The search window's Kind menu groups these. */
enum {
	FK_FOLDER, FK_APP, FK_DOCUMENT, FK_IMAGE, FK_TEXT, FK_ARCHIVE,
	FK_MOVIE, FK_MUSIC, FK_PDF, FK_ALIAS, FK_KINDS
};
enum { FF_INVISIBLE = 1, FF_LINK = 2 };
const char *fidx_kind_name(int kind);
/* Classify a regular file, folder or link by its name and Mac type.
 * isdir/islink describe the entry itself (lstat). */
int fidx_kind(const char *name, const char type[4], int isdir, int islink);

uint32_t fidx_class(unsigned char c);
void fidx_mask(const char *name, int len, FidxMask *m);

/* A mapped index (read-only). */
typedef struct {
	void *map;
	size_t size;
	const FidxHeader *h;
	const FidxMask *masks;
	const FidxEntry *e;
	const char *names;
	unsigned long dev, ino;	/* the file mapped, to notice a new one */
} FidxIndex;
/* 0 on success. Checks every offset, so a damaged file is refused. */
int fidx_open(FidxIndex *ix, const char *path);
int fidx_attach(FidxIndex *ix, const void *data, size_t size);	/* in memory (tests) */
void fidx_close(FidxIndex *ix);
static inline const char *fidx_name(const FidxIndex *ix, uint32_t id) { return ix->names + ix->e[id].name; }
/* Full path of an entry; 0, or -1 if it does not fit. */
int fidx_path(const FidxIndex *ix, uint32_t id, char *out, size_t size);
/* The entry for an absolute path, or FIDX_NONE. Linear: call it once
 * per scope, not per result. */
uint32_t fidx_lookup(const FidxIndex *ix, const char *path);

/* ------------------------------------------------------------ queries */

/* How a name matched, best last. Word prefixes are the modern Mac rule:
 * "rep" finds "Annual Report" and "MyReport". Substrings inside a word
 * count only for terms of three or more characters. */
enum { FM_NONE, FM_SUBSTRING, FM_WORD, FM_PREFIX, FM_EXACT };
#define FIDX_TERMS 8
typedef struct {
	char text[256];			/* folded, single spaces */
	char term[FIDX_TERMS][64];
	uint8_t tlen[FIDX_TERMS];
	int nterms, len;
	FidxMask need;			/* prefilter: classes a match must have */
} FidxQuery;
/* 0, or -1 for an empty query. */
int fidx_parse(FidxQuery *q, const char *text);
int fidx_match(const FidxQuery *q, const char *name, int len);

/* Kind menu groups. KF_DOCUMENT is every file that is not an application. */
enum { KF_ANY, KF_APP, KF_FOLDER, KF_DOCUMENT, KF_IMAGE, KF_TEXT, KF_ARCHIVE, KF_MOVIE, KF_MUSIC, KF_PDF, KF_GROUPS };
const char *fidx_group_name(int group);
int fidx_in_group(int kind, int group);
/* Date menu: any, today, 7 days, 30 days. */
enum { KD_ANY, KD_TODAY, KD_WEEK, KD_MONTH, KD_GROUPS };
const char *fidx_date_name(int d);
/* The oldest mtime a date choice accepts, given the local midnight. */
uint32_t fidx_since(int d, uint32_t now, uint32_t midnight);

typedef struct {
	uint32_t id, rank;
	uint8_t cls, recent, app, pad;
} FidxHit;
/* Result orders: relevance, or a column. */
enum { FO_RELEVANCE, FO_NAME, FO_KIND, FO_DATE, FO_WHERE };

typedef struct {
	const FidxIndex *ix;
	FidxQuery q;
	int group;		/* KF_* */
	uint32_t since;		/* mtime at least this, 0 for any date */
	uint32_t scope;		/* only below this entry; FIDX_NONE for all */
	int hidden;		/* include invisible items */
	int apps_first;		/* Quick Search: applications lead */
	uint32_t now;
	/* progress */
	uint32_t next;		/* next entry (or candidate) to look at */
	const uint32_t *cand;	/* refine: look only at these ids */
	uint32_t ncand;
	uint8_t *inside;	/* scope bitmap, one bit per entry */
	FidxHit *hit;
	uint32_t n, cap;
	int done, failed;
} FidxSearch;
/* Start a search. With prev (a finished search of the same index, scope
 * and filters whose query this one extends), look only at its hits. */
int fidx_search_start(FidxSearch *s, const FidxIndex *ix, const char *text, const FidxSearch *prev);
/* Look at up to budget entries. 1 when the search is complete. */
int fidx_search_step(FidxSearch *s, uint32_t budget);
void fidx_search_sort(FidxSearch *s, int order, int reverse);
void fidx_search_free(FidxSearch *s);
/* Can a search for text reuse prev's hits? */
int fidx_refines(const FidxSearch *prev, const char *text);

/* Natural, case-insensitive order of two counted names (Track 9 < Track 10). */
int fidx_name_cmp(const char *a, int la, const char *b, int lb);
#endif
