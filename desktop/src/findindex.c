/* findindex.c - reading and querying the Finder's file index
 * (findindex.h, docs/search.md). Portable C: the host tests build it too. */
#include "findindex.h"
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

/* ------------------------------------------------------------ kinds */

static const char *const kind_names[FK_KINDS] = {
	"Folder", "Application", "Document", "Picture", "Text", "Archive",
	"Movie", "Sound", "PDF document", "Alias",
};
const char *fidx_kind_name(int kind) { return kind >= 0 && kind < FK_KINDS ? kind_names[kind] : "Document"; }

static const char *const group_names[KF_GROUPS] = {
	"Any Kind", "Applications", "Folders", "Documents", "Pictures", "Text",
	"Archives", "Movies", "Music", "PDF",
};
const char *fidx_group_name(int g) { return g >= 0 && g < KF_GROUPS ? group_names[g] : ""; }
int fidx_in_group(int kind, int g)
{
	switch (g) {
	case KF_ANY: return 1;
	case KF_APP: return kind == FK_APP;
	case KF_FOLDER: return kind == FK_FOLDER;
	case KF_DOCUMENT: return kind != FK_FOLDER && kind != FK_APP;
	case KF_IMAGE: return kind == FK_IMAGE;
	case KF_TEXT: return kind == FK_TEXT;
	case KF_ARCHIVE: return kind == FK_ARCHIVE;
	case KF_MOVIE: return kind == FK_MOVIE;
	case KF_MUSIC: return kind == FK_MUSIC;
	case KF_PDF: return kind == FK_PDF;
	}
	return 0;
}
static const char *const date_names[KD_GROUPS] = {"Any Date", "Today", "Last 7 Days", "Last 30 Days"};
const char *fidx_date_name(int d) { return d >= 0 && d < KD_GROUPS ? date_names[d] : ""; }
uint32_t fidx_since(int d, uint32_t now, uint32_t midnight)
{
	switch (d) {
	case KD_TODAY: return midnight;
	case KD_WEEK: return now > 7 * 86400u ? now - 7 * 86400u : 1;
	case KD_MONTH: return now > 30 * 86400u ? now - 30 * 86400u : 1;
	}
	return 0;
}

/* Extensions, then Mac types, for each kind. Lists end with "". */
static const char *const ext_image[] = {"png", "jpg", "jpeg", "gif", "bmp", "ppm", "pgm", "pbm", "pnm", "tif",
	"tiff", "pict", "pct", "pic", "xpm", "xbm", "ico", "psd", "tga", "pcx", "pntg", "mac", ""};
static const char *const ext_text[] = {"txt", "text", "md", "markdown", "c", "h", "cc", "cpp", "hpp", "py",
	"sh", "pl", "rb", "js", "css", "htm", "html", "xml", "json", "csv", "tsv", "log", "conf", "cfg",
	"ini", "rtf", "tex", "nfo", "s", "asm", "java", "go", "rs", "p", "pas", "diff", "patch", ""};
static const char *const ext_archive[] = {"zip", "tar", "gz", "tgz", "bz2", "tbz", "xz", "txz", "7z", "rar",
	"sit", "sitx", "sea", "hqx", "bin", "cpt", "z", "lha", "lzh", "dmg", "img", "iso", "dsk", "toast",
	"smi", "image", "hfv", "cpio", "deb", ""};
static const char *const ext_movie[] = {"mov", "qt", "mp4", "m4v", "avi", "mpg", "mpeg", "mkv", "webm", "flv", ""};
static const char *const ext_music[] = {"mp3", "wav", "aif", "aiff", "aifc", "flac", "ogg", "m4a", "mid",
	"midi", "snd", "au", "mod", ""};
static const char *const type_image[] = {"PICT", "GIFf", "JPEG", "TIFF", "PNGf", "BMP ", "8BPS", "PNTG", ""};
static const char *const type_text[] = {"TEXT", "ttro", ""};
static const char *const type_archive[] = {"SIT!", "SITD", "SIT5", "ZIP ", "BINA", "dImg", "rohd", "Gzip", ""};
static const char *const type_movie[] = {"MooV", "MPEG", ""};
static const char *const type_music[] = {"AIFF", "AIFC", "Midi", "sfil", "MP3 ", "WAVE", ""};

static int listed(const char *const *list, const char *s, int type)
{
	for (; **list; list++)
		if (type ? !memcmp(*list, s, 4) : !strcasecmp(*list, s)) return 1;
	return 0;
}
int fidx_kind(const char *name, const char type[4], int isdir, int islink)
{
	if (islink) return FK_ALIAS;
	if (isdir) return FK_FOLDER;
	if (type && type[0]) {
		if (!memcmp(type, "APPL", 4) || !memcmp(type, "adrp", 4) || !memcmp(type, "appe", 4)) return FK_APP;
		if (!memcmp(type, "PDF ", 4)) return FK_PDF;
		if (listed(type_image, type, 1)) return FK_IMAGE;
		if (listed(type_text, type, 1)) return FK_TEXT;
		if (listed(type_archive, type, 1)) return FK_ARCHIVE;
		if (listed(type_movie, type, 1)) return FK_MOVIE;
		if (listed(type_music, type, 1)) return FK_MUSIC;
	}
	const char *dot = strrchr(name, '.');
	if (!dot || dot == name || !dot[1] || strlen(dot) > 10) return FK_DOCUMENT;
	dot++;
	if (!strcasecmp(dot, "macapp")) return FK_APP;
	if (!strcasecmp(dot, "pdf")) return FK_PDF;
	if (listed(ext_image, dot, 0)) return FK_IMAGE;
	if (listed(ext_text, dot, 0)) return FK_TEXT;
	if (listed(ext_archive, dot, 0)) return FK_ARCHIVE;
	if (listed(ext_movie, dot, 0)) return FK_MOVIE;
	if (listed(ext_music, dot, 0)) return FK_MUSIC;
	return FK_DOCUMENT;
}

/* ------------------------------------------------------------ masks */

static unsigned char fold_table[256];
static void fold_init(void)
{
	if (fold_table['A']) return;
	for (int c = 0; c < 256; c++) fold_table[c] = c >= 'A' && c <= 'Z' ? c + 32 : c;
}
#define FOLD(c) fold_table[(unsigned char)(c)]
static int alnum(unsigned char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c >= 128;
}
static int digit(unsigned char c) { return c >= '0' && c <= '9'; }
/* A word starts after punctuation or a space, at a lower-to-upper case
 * change (MacPaint) and between letters and digits (Track10). */
static int word_start(const char *n, int i)
{
	if (!i) return 1;
	unsigned char p = n[i - 1], c = n[i];
	if (!alnum(c)) return 0;
	if (!alnum(p)) return 1;
	if (p >= 'a' && p <= 'z' && c >= 'A' && c <= 'Z') return 1;
	if (c < 128 && p < 128 && digit(p) != digit(c)) return 1;
	return 0;
}
uint32_t fidx_class(unsigned char c)
{
	fold_init();
	c = FOLD(c);
	if (c >= 'a' && c <= 'z') return 1u << (c - 'a');
	if (digit(c)) return 1u << (26 + (c - '0') / 4);
	if (c == '.') return 1u << 29;
	return 1u << (c < 128 ? 30 : 31);
}
void fidx_mask(const char *name, int len, FidxMask *m)
{
	m->chars = m->words = 0;
	for (int i = 0; i < len; i++) {
		uint32_t b = fidx_class(name[i]);
		m->chars |= b;
		if (word_start(name, i)) m->words |= b;
	}
}

/* ------------------------------------------------------------ the file */

static int check(FidxIndex *ix, const void *data, size_t size)
{
	const FidxHeader *h = data;
	if (size < sizeof *h || h->magic != FIDX_MAGIC || h->version != FIDX_VERSION) return -1;
	uint64_t want = sizeof *h + (uint64_t)h->count * (sizeof(FidxMask) + sizeof(FidxEntry)) + h->names;
	if (want != size || h->roots > h->count) return -1;
	ix->h = h;
	ix->masks = (const FidxMask *)(h + 1);
	ix->e = (const FidxEntry *)(ix->masks + h->count);
	ix->names = (const char *)(ix->e + h->count);
	for (uint32_t k = 0; k < h->count; k++) {
		const FidxEntry *e = ix->e + k;
		if ((k < h->roots) != (e->parent == FIDX_NONE)) return -1;
		if (k >= h->roots && e->parent >= k) return -1;
		if (!e->len || (uint64_t)e->name + e->len > h->names || e->kind >= FK_KINDS) return -1;
		if ((h->flags & FIDX_RANKED) && e->rank >= h->count) return -1;
	}
	return 0;
}
int fidx_attach(FidxIndex *ix, const void *data, size_t size)
{
	memset(ix, 0, sizeof *ix);
	fold_init();
	if (check(ix, data, size)) {
		memset(ix, 0, sizeof *ix);
		errno = EINVAL;
		return -1;
	}
	return 0;
}
int fidx_open(FidxIndex *ix, const char *path)
{
	memset(ix, 0, sizeof *ix);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return -1;
	struct stat st;
	void *map = MAP_FAILED;
	if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size >= (off_t)sizeof(FidxHeader))
		map = mmap(NULL, st.st_size, PROT_READ, MAP_SHARED, fd, 0);
	close(fd);
	if (map == MAP_FAILED) {
		if (!errno) errno = EINVAL;
		return -1;
	}
	if (fidx_attach(ix, map, st.st_size)) {
		munmap(map, st.st_size);
		return -1;
	}
	ix->map = map;
	ix->size = st.st_size;
	ix->dev = st.st_dev;
	ix->ino = st.st_ino;
	return 0;
}
void fidx_close(FidxIndex *ix)
{
	if (ix->map) munmap(ix->map, ix->size);
	memset(ix, 0, sizeof *ix);
}
int fidx_path(const FidxIndex *ix, uint32_t id, char *out, size_t size)
{
	uint32_t chain[64];
	int depth = 0;
	if (!ix->h || id >= ix->h->count) return -1;
	for (uint32_t k = id; k != FIDX_NONE; k = ix->e[k].parent) {
		if (depth == 64) return -1;
		chain[depth++] = k;
	}
	size_t used = 0;
	while (depth--) {
		const FidxEntry *e = ix->e + chain[depth];
		int slash = used && out[used - 1] != '/';
		if (used + slash + e->len + 1 > size) return -1;
		if (slash) out[used++] = '/';
		memcpy(out + used, ix->names + e->name, e->len);
		used += e->len;
	}
	out[used] = 0;
	return 0;
}
uint32_t fidx_lookup(const FidxIndex *ix, const char *path)
{
	if (!ix->h) return FIDX_NONE;
	uint32_t best = FIDX_NONE;
	size_t blen = 0;
	for (uint32_t r = 0; r < ix->h->roots; r++) {
		const FidxEntry *e = ix->e + r;
		size_t n = e->len;
		const char *name = ix->names + e->name;
		if (n > blen && !strncmp(path, name, n) && (path[n] == '/' || !path[n] || (n == 1 && *name == '/'))) {
			best = r;
			blen = n;
		}
	}
	if (best == FIDX_NONE) return best;
	const char *p = path + blen;
	uint32_t cur = best;
	while (*p) {
		while (*p == '/') p++;
		if (!*p) break;
		const char *end = strchr(p, '/');
		size_t n = end ? (size_t)(end - p) : strlen(p);
		uint32_t found = FIDX_NONE;
		for (uint32_t k = cur + 1; k < ix->h->count; k++) {
			const FidxEntry *e = ix->e + k;
			if (e->parent == cur && e->len == n && !memcmp(ix->names + e->name, p, n)) {
				found = k;
				break;
			}
		}
		if (found == FIDX_NONE) return found;
		cur = found;
		p += n;
	}
	return cur;
}

/* ------------------------------------------------------------ matching */

int fidx_parse(FidxQuery *q, const char *text)
{
	fold_init();
	memset(q, 0, sizeof *q);
	int n = 0;
	for (const char *p = text; *p && n < (int)sizeof q->text - 1; p++) {
		unsigned char c = FOLD(*p);
		if (c < 32) c = ' ';
		if (c == ' ' && (!n || q->text[n - 1] == ' ')) continue;
		q->text[n++] = c;
	}
	while (n && q->text[n - 1] == ' ') n--;
	q->text[n] = 0;
	q->len = n;
	if (!n) return -1;
	for (const char *p = q->text; *p && q->nterms < FIDX_TERMS;) {
		int len = strcspn(p, " ");
		if (len > 63) len = 63;
		memcpy(q->term[q->nterms], p, len);
		q->term[q->nterms][len] = 0;
		q->tlen[q->nterms] = len;
		for (int k = 0; k < len; k++) q->need.chars |= fidx_class(p[k]);
		if (len < 3) q->need.words |= fidx_class(p[0]);
		q->nterms++;
		p += strcspn(p, " ");
		while (*p == ' ') p++;
	}
	return 0;
}

static int prefix_at(const char *name, int len, int i, const char *t, int m)
{
	if (i + m > len) return 0;
	for (int k = 0; k < m; k++)
		if (FOLD(name[i + k]) != (unsigned char)t[k]) return 0;
	return 1;
}
static int match_term(const char *t, int m, const char *name, int len)
{
	int best = FM_NONE;
	unsigned char first = t[0];
	for (int i = 0; i + m <= len; i++) {
		if (FOLD(name[i]) != first || !prefix_at(name, len, i, t, m)) continue;
		if (!i) return FM_PREFIX;
		if (word_start(name, i)) best = FM_WORD;
		else if (m >= 3 && best < FM_SUBSTRING) best = FM_SUBSTRING;
	}
	return best;
}
int fidx_match(const FidxQuery *q, const char *name, int len)
{
	if (!q->len) return FM_NONE;
	if (prefix_at(name, len, 0, q->text, q->len)) {
		if (len == q->len) return FM_EXACT;
		/* "report" is the exact name of "Report.txt" */
		if (name[q->len] == '.' && !memchr(name + q->len + 1, '.', len - q->len - 1) && len - q->len <= 8)
			return FM_EXACT;
		return FM_PREFIX;
	}
	int worst = FM_WORD;
	for (int k = 0; k < q->nterms; k++) {
		int c = match_term(q->term[k], q->tlen[k], name, len);
		if (c == FM_NONE) return FM_NONE;
		if (c == FM_SUBSTRING) worst = FM_SUBSTRING;
	}
	return worst;
}

/* ------------------------------------------------------------ searching */

int fidx_refines(const FidxSearch *prev, const char *text)
{
	if (!prev || !prev->done || prev->failed || !prev->ix) return 0;
	FidxQuery q;
	if (fidx_parse(&q, text) || q.len < prev->q.len || memcmp(q.text, prev->q.text, prev->q.len)) return 0;
	if (prev->q.nterms == FIDX_TERMS) return 0;
	/* Every old term grew or stayed, and found substrings already: an
	 * old word-prefix-only term would miss the new term's substrings. */
	for (int k = 0; k < prev->q.nterms; k++)
		if (prev->q.tlen[k] < 3) return 0;
	return 1;
}
static int same_filters(const FidxSearch *a, const FidxSearch *b)
{
	return a->ix == b->ix && a->group == b->group && a->since == b->since && a->scope == b->scope &&
	       a->hidden == b->hidden;
}
int fidx_search_start(FidxSearch *s, const FidxIndex *ix, const char *text, const FidxSearch *prev)
{
	s->ix = ix;
	s->next = s->n = 0;
	s->done = s->failed = 0;
	s->cand = NULL;
	s->ncand = 0;
	s->inside = NULL;
	if (fidx_parse(&s->q, text) || !ix->h) {
		s->done = 1;
		return 0;
	}
	if (prev && same_filters(s, prev) && fidx_refines(prev, text)) {
		uint32_t *c = malloc((prev->n ? prev->n : 1) * sizeof *c);
		if (c) {
			for (uint32_t k = 0; k < prev->n; k++) c[k] = prev->hit[k].id;
			s->cand = c;
			s->ncand = prev->n;
			return 0;
		}
	}
	if (s->scope != FIDX_NONE) {
		uint32_t n = ix->h->count;
		if (s->scope >= n) {
			s->done = 1;
			return 0;
		}
		s->inside = calloc(n / 8 + 1, 1);
		if (!s->inside) {
			s->failed = s->done = 1;
			return -1;
		}
		/* Parents come first, so one pass marks every descendant. */
		s->inside[s->scope >> 3] |= 1 << (s->scope & 7);
		for (uint32_t k = s->scope + 1; k < n; k++) {
			uint32_t p = ix->e[k].parent;
			if (p != FIDX_NONE && (s->inside[p >> 3] & (1 << (p & 7)))) s->inside[k >> 3] |= 1 << (k & 7);
		}
	}
	return 0;
}
static int recency(uint32_t now, uint32_t t)
{
	if (t >= now || now - t < 86400) return 3;
	if (now - t < 7 * 86400) return 2;
	return now - t < 30 * 86400 ? 1 : 0;
}
int fidx_search_step(FidxSearch *s, uint32_t budget)
{
	if (s->done) return 1;
	const FidxIndex *ix = s->ix;
	uint32_t end = s->cand ? s->ncand : ix->h->count;
	uint32_t stop = end - s->next > budget ? s->next + budget : end;
	uint32_t wc = s->q.need.chars, ww = s->q.need.words;
	for (uint32_t j = s->next; j < stop; j++) {
		uint32_t k = s->cand ? s->cand[j] : j;
		const FidxMask *m = ix->masks + k;
		if ((m->chars & wc) != wc || (m->words & ww) != ww) continue;
		const FidxEntry *e = ix->e + k;
		if (k < ix->h->roots) continue;	/* a root is a place, not a result */
		if (!s->hidden && (e->flags & FF_INVISIBLE)) continue;
		if (s->since && e->mtime < s->since) continue;
		if (s->group && !fidx_in_group(e->kind, s->group)) continue;
		if (s->inside && (k == s->scope || !(s->inside[k >> 3] & (1 << (k & 7))))) continue;
		int cls = fidx_match(&s->q, ix->names + e->name, e->len);
		if (!cls) continue;
		if (s->n == s->cap) {
			uint32_t cap = s->cap ? s->cap * 2 : 256;
			FidxHit *more = realloc(s->hit, cap * sizeof *more);
			if (!more) {
				s->failed = s->done = 1;
				break;
			}
			s->hit = more;
			s->cap = cap;
		}
		s->hit[s->n++] = (FidxHit){k, e->rank, cls, recency(s->now, e->mtime), e->kind == FK_APP, 0};
	}
	s->next = stop;
	if (s->next >= end) s->done = 1;
	if (s->done) {
		free((void *)s->cand);
		s->cand = NULL;
		s->ncand = 0;
		free(s->inside);
		s->inside = NULL;
	}
	return s->done;
}
void fidx_search_free(FidxSearch *s)
{
	free((void *)s->cand);
	free(s->inside);
	free(s->hit);
	s->cand = NULL;
	s->inside = NULL;
	s->hit = NULL;
	s->n = s->cap = s->ncand = 0;
}

int fidx_name_cmp(const char *a, int la, const char *b, int lb)
{
	int i = 0, j = 0;
	fold_init();
	while (i < la && j < lb) {
		unsigned char x = a[i], y = b[j];
		if (digit(x) && digit(y)) {
			while (i < la - 1 && a[i] == '0' && digit(a[i + 1])) i++;
			while (j < lb - 1 && b[j] == '0' && digit(b[j + 1])) j++;
			int ni = 0, nj = 0;
			while (i + ni < la && digit(a[i + ni])) ni++;
			while (j + nj < lb && digit(b[j + nj])) nj++;
			if (ni != nj) return ni < nj ? -1 : 1;
			int c = memcmp(a + i, b + j, ni);
			if (c) return c < 0 ? -1 : 1;
			i += ni;
			j += nj;
			continue;
		}
		x = FOLD(x);
		y = FOLD(y);
		if (x != y) return x < y ? -1 : 1;
		i++;
		j++;
	}
	return (i < la) - (j < lb);
}

static const FidxSearch *sorting;
static int sort_order, sort_reverse;
static int by_name(const FidxIndex *ix, uint32_t a, uint32_t b)
{
	const FidxEntry *x = ix->e + a, *y = ix->e + b;
	if (ix->h->flags & FIDX_RANKED) return x->rank < y->rank ? -1 : x->rank > y->rank;
	return fidx_name_cmp(ix->names + x->name, x->len, ix->names + y->name, y->len);
}
static int compare_hits(const void *l, const void *r)
{
	const FidxHit *a = l, *b = r;
	const FidxIndex *ix = sorting->ix;
	const FidxEntry *x = ix->e + a->id, *y = ix->e + b->id;
	int c = 0;
	switch (sort_order) {
	case FO_RELEVANCE:
		if (sorting->apps_first) {
			int ga = a->cls >= FM_WORD, gb = b->cls >= FM_WORD;
			if (ga != gb) return gb - ga;
			if (a->app != b->app) return b->app - a->app;
		}
		if (a->cls != b->cls) return b->cls - a->cls;
		if (a->recent != b->recent) return b->recent - a->recent;
		break;
	case FO_KIND:
		c = strcmp(fidx_kind_name(x->kind), fidx_kind_name(y->kind));
		break;
	case FO_DATE:
		if (x->mtime != y->mtime) c = x->mtime > y->mtime ? -1 : 1;
		break;
	case FO_WHERE:
		c = by_name(ix, x->parent, y->parent);
		break;
	}
	if (!c) c = by_name(ix, a->id, b->id);
	if (!c) c = a->id < b->id ? -1 : a->id > b->id;
	return sort_reverse && sort_order != FO_RELEVANCE ? -c : c;
}
/* The kinds in the alphabetical order of their names. */
static int kind_place(int kind)
{
	static int place[FK_KINDS], ready;
	if (!ready) {
		for (int k = 0; k < FK_KINDS; k++)
			for (int j = 0; j < FK_KINDS; j++)
				place[k] += strcmp(kind_names[j], kind_names[k]) < 0;
		ready = 1;
	}
	return place[kind];
}
/* One byte ahead of the rank: how good the match is, or the kind. */
static uint32_t hit_major(const FidxSearch *s, const FidxHit *h, int order)
{
	if (order == FO_KIND) return kind_place(s->ix->e[h->id].kind);
	if (order != FO_RELEVANCE) return 0;
	uint32_t m = (7 - h->cls) * 8 + (3 - h->recent);
	if (s->apps_first) m += (h->cls >= FM_WORD ? 0 : 128) + (h->app ? 0 : 64);
	return m;
}
/* Ranked index: an LSD radix sort of (major byte, 24-bit rank), four
 * passes over the hits and no comparisons at all. */
static int radix(FidxSearch *s, int order)
{
	uint32_t n = s->n;
	if (s->ix->h->count >= 1u << 24) return -1;
	uint32_t *key = malloc(2 * n * sizeof *key);
	FidxHit *tmp = malloc(n * sizeof *tmp);
	if (!key || !tmp) {
		free(key);
		free(tmp);
		return -1;
	}
	uint32_t *key2 = key + n;
	for (uint32_t k = 0; k < n; k++) key[k] = hit_major(s, s->hit + k, order) << 24 | s->hit[k].rank;
	FidxHit *from = s->hit, *to = tmp;
	for (int shift = 0; shift < 32; shift += 8) {
		uint32_t count[257] = {0};
		for (uint32_t k = 0; k < n; k++) count[(key[k] >> shift & 255) + 1]++;
		int one = 0;
		for (int b = 1; b <= 256; b++) one |= count[b] == n;
		if (one) continue;	/* every key has this byte: nothing moves */
		for (int b = 0; b < 256; b++) count[b + 1] += count[b];
		for (uint32_t k = 0; k < n; k++) {
			uint32_t at = count[key[k] >> shift & 255]++;
			to[at] = from[k];
			key2[at] = key[k];
		}
		FidxHit *t = from;
		from = to;
		to = t;
		uint32_t *kt = key;
		key = key2;
		key2 = kt;
	}
	if (from != s->hit) memcpy(s->hit, from, n * sizeof *from);
	free(key < key2 ? key : key2);
	free(tmp);
	return 0;
}
void fidx_search_sort(FidxSearch *s, int order, int reverse)
{
	if (s->n < 2) return;
	if ((s->ix->h->flags & FIDX_RANKED) && (order == FO_RELEVANCE || order == FO_NAME || order == FO_KIND) &&
	    !radix(s, order)) {
		if (reverse && order != FO_RELEVANCE)
			for (uint32_t a = 0, b = s->n - 1; a < b; a++, b--) {
				FidxHit t = s->hit[a];
				s->hit[a] = s->hit[b];
				s->hit[b] = t;
			}
		return;
	}
	sorting = s;
	sort_order = order;
	sort_reverse = reverse;
	qsort(s->hit, s->n, sizeof *s->hit, compare_hits);
	sorting = NULL;
}
