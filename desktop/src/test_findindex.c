/* Host test of the Finder's file index: matching and ranking, the
 * indexer's crawl and rescans, the file format, and query time on a
 * synthetic 50,000-item index (docs/search.md). */
#include "deskindex.c"
#include <assert.h>
#include <sys/time.h>

static int checks;
#define CHECK(x) do { checks++; if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); abort(); } } while (0)

static int cls(const char *query, const char *name)
{
	FidxQuery q;
	if (fidx_parse(&q, query)) return -1;
	return fidx_match(&q, name, strlen(name));
}

static void test_match(void)
{
	CHECK(cls("rep", "Annual Report") == FM_WORD);
	CHECK(cls("REP", "annual report") == FM_WORD);
	CHECK(cls("rep", "MyReport.txt") == FM_WORD);		/* camel case starts a word */
	CHECK(cls("rep", "Report") == FM_PREFIX);
	CHECK(cls("report", "Report") == FM_EXACT);
	CHECK(cls("report", "report.txt") == FM_EXACT);
	CHECK(cls("report", "report.old.txt") == FM_PREFIX);
	CHECK(cls("por", "Annual Report") == FM_SUBSTRING);	/* three characters: substrings too */
	CHECK(cls("po", "Annual Report") == FM_NONE);		/* two: word prefixes only */
	CHECK(cls("ann rep", "Annual Report") == FM_WORD);
	CHECK(cls("rep ann", "Annual Report") == FM_WORD);	/* any order */
	CHECK(cls("annual rep", "Annual Report") == FM_PREFIX);
	CHECK(cls("ann xyz", "Annual Report") == FM_NONE);
	CHECK(cls("10", "Track10.aiff") == FM_WORD);
	CHECK(cls("  simple   text ", "SimpleText") == FM_WORD);
	CHECK(cls("", "x") == -1);
	FidxQuery q;
	CHECK(!fidx_parse(&q, "a  b") && q.nterms == 2 && !strcmp(q.text, "a b"));
	/* The prefilter never rejects a match. */
	const char *names[] = {"Annual Report", "MyReport.txt", "Track10.aiff", "x-ray_photo.JPG", "Ünïcode file"};
	const char *queries[] = {"rep", "port", "10", "ray", "photo", "jpg", "ünï", "file", "t"};
	for (unsigned a = 0; a < 5; a++)
		for (unsigned b = 0; b < 9; b++) {
			FidxMask m;
			fidx_parse(&q, queries[b]);
			fidx_mask(names[a], strlen(names[a]), &m);
			if (fidx_match(&q, names[a], strlen(names[a])))
				CHECK((m.chars & q.need.chars) == q.need.chars && (m.words & q.need.words) == q.need.words);
		}
	CHECK(fidx_kind("a.JPG", NULL, 0, 0) == FK_IMAGE);
	CHECK(fidx_kind("SimpleText", "APPL", 0, 0) == FK_APP);
	CHECK(fidx_kind("Word.macapp", NULL, 0, 0) == FK_APP);
	CHECK(fidx_kind("notes", "TEXT", 0, 0) == FK_TEXT);
	CHECK(fidx_kind("x.sit", NULL, 0, 0) == FK_ARCHIVE);
	CHECK(fidx_kind("x", NULL, 1, 0) == FK_FOLDER);
	CHECK(fidx_name_cmp("Track 9", 7, "Track 10", 8) < 0);
	CHECK(fidx_name_cmp("abc", 3, "ABC", 3) == 0);
	CHECK(fidx_name_cmp("ab", 2, "abc", 3) < 0);
}

static void put(const char *dir, const char *name, const char *text)
{
	char p[1024];
	snprintf(p, sizeof p, "%s/%s", dir, name);
	FILE *f = fopen(p, "w");
	assert(f);
	fputs(text, f);
	fclose(f);
}
static void reset(void)
{
	free(node);
	free(pool);
	free(queue);
	free(order);
	node = NULL;
	pool = NULL;
	queue = NULL;
	order = NULL;
	nnodes = capnodes = nlive = poolused = poolcap = garbage = qhead = qtail = qcap = norder = 0;
	freelist = roots = FIDX_NONE;
	changed = full = 0;
}
static uint32_t count(FidxIndex *ix, const char *text, int group, uint32_t scope, FidxSearch *keep)
{
	FidxSearch s = {.scope = scope, .group = group, .now = time(NULL)};
	fidx_search_start(&s, ix, text, NULL);
	while (!fidx_search_step(&s, 7)) {}
	fidx_search_sort(&s, FO_RELEVANCE, 0);
	uint32_t n = s.n;
	if (keep) *keep = s;
	else fidx_search_free(&s);
	return n;
}

static void test_indexer(const char *tmp)
{
	char home[512], index[512], p[1024], target[1024];
	snprintf(home, sizeof home, "%s/home", tmp);
	snprintf(index, sizeof index, "%s/index", tmp);
	mkdir(home, 0700);
	snprintf(p, sizeof p, "%s/Documents", home);
	mkdir(p, 0700);
	put(p, "Annual Report.txt", "x");
	put(p, "Budget.xls", "xy");
	snprintf(p, sizeof p, "%s/Documents/Old", home);
	mkdir(p, 0700);
	put(p, "Report 1999.txt", "old");
	snprintf(p, sizeof p, "%s/Mac", home);
	mkdir(p, 0700);
	put(p, "SimpleText", "app");
	snprintf(p, sizeof p, "%s/Mac/.finf", home);
	mkdir(p, 0700);
	snprintf(target, sizeof target, "%s/SimpleText", p);
	FILE *fi = fopen(target, "w");
	CHECK(fi && fwrite("APPLttxt\x01\0\0\0\0\0\0\0", 16, 1, fi) == 1 && !fclose(fi));
	snprintf(p, sizeof p, "%s/.Trash", home);
	mkdir(p, 0700);
	put(p, "Report in Trash", "x");
	snprintf(p, sizeof p, "%s/Mac/Applications", home);
	mkdir(p, 0700);
	snprintf(p, sizeof p, "%s/Mac/Applications/SimpleText alias", home);
	snprintf(target, sizeof target, "%s/Mac/SimpleText.macapp", home);
	put(home, "Mac/SimpleText.macapp", "launcher");
	CHECK(!symlink(target, p));

	const char *dirs[] = {home};
	CHECK(!fidx_build(index, dirs, 1));
	FidxIndex ix;
	CHECK(!fidx_open(&ix, index));
	CHECK(ix.h->roots == 1 && (ix.h->flags & FIDX_COMPLETE) && (ix.h->flags & FIDX_RANKED));
	/* Home, Documents, its 2 files and Old with 1, Mac with 2 files and Applications with 1 */
	CHECK(ix.h->count == 1 + 1 + 3 + 1 + 1 + 3 + 1);
	FidxSearch s;
	CHECK(count(&ix, "rep", KF_ANY, FIDX_NONE, &s) == 2);	/* never the Trash */
	char path[1024];
	CHECK(!fidx_path(&ix, s.hit[0].id, path, sizeof path));
	/* Equal matches: the newer first, then by name. */
	CHECK(strstr(path, "Report"));
	fidx_search_free(&s);
	CHECK(count(&ix, "simple", KF_APP, FIDX_NONE, &s) == 3);	/* type APPL, .macapp and the alias */
	fidx_search_free(&s);
	snprintf(p, sizeof p, "%s/Documents/Old", home);
	uint32_t old = fidx_lookup(&ix, p);
	CHECK(old != FIDX_NONE && ix.e[old].len == 3 && !memcmp(fidx_name(&ix, old), "Old", 3));
	CHECK(count(&ix, "rep", KF_ANY, old, NULL) == 1);
	snprintf(p, sizeof p, "%s/Documents", home);
	CHECK(count(&ix, "rep", KF_ANY, fidx_lookup(&ix, p), NULL) == 2);
	CHECK(count(&ix, "rep", KF_TEXT, FIDX_NONE, NULL) == 2);
	CHECK(count(&ix, "rep", KF_FOLDER, FIDX_NONE, NULL) == 0);
	snprintf(p, sizeof p, "%s/Nowhere", home);
	CHECK(fidx_lookup(&ix, p) == FIDX_NONE);
	fidx_close(&ix);

	/* A restart takes up the old index and reads changed folders only. */
	reset();
	uint32_t built = load_index(index);
	CHECK(built && nlive == 11 && !changed);
	snprintf(p, sizeof p, "%s/Documents", home);
	put(p, "Report Draft.txt", "new");
	snprintf(p, sizeof p, "%s/Documents/Old/Report 1999.txt", home);
	CHECK(!unlink(p));
	/* The folders changed within this second: verify by time too. */
	verify_since = built - 1;
	sync_roots(home);
	for (uint32_t r = roots; r != FIDX_NONE; r = node[r].next) enqueue(r, Q_VERIFY);
	while (queue_step()) {}
	CHECK(changed);
	CHECK(!write_index(index, 1));
	CHECK(!fidx_open(&ix, index));
	CHECK(count(&ix, "rep", KF_ANY, FIDX_NONE, NULL) == 2);	/* Annual Report and Report Draft */
	CHECK(count(&ix, "draft", KF_ANY, FIDX_NONE, NULL) == 1);
	/* The new name took its place in the kept order. */
	CHECK(ix.h->flags & FIDX_RANKED);
	for (uint32_t a = 0; a < ix.h->count; a++)
		for (uint32_t b = 0; b < ix.h->count; b++) {
			const FidxEntry *x = ix.e + a, *y = ix.e + b;
			int c = fidx_name_cmp(ix.names + x->name, x->len, ix.names + y->name, y->len);
			if (c) CHECK((c < 0) == (x->rank < y->rank));
		}
	CHECK(count(&ix, "1999", KF_ANY, FIDX_NONE, NULL) == 0);
	fidx_close(&ix);
	/* A damaged file is refused. */
	FILE *f = fopen(index, "r+");
	FidxHeader h;
	CHECK(fread(&h, sizeof h, 1, f) == 1);
	uint32_t bad = 0x7fffffff;
	fseek(f, sizeof h + h.count * sizeof(FidxMask) + 3 * sizeof(FidxEntry), SEEK_SET);
	fwrite(&bad, 4, 1, f);
	fclose(f);
	CHECK(fidx_open(&ix, index) < 0);
	reset();
}

/* ------------------------------------------------------- 50,000 items */

static const char *words[] = {"Annual", "Report", "Budget", "Photo", "Letter", "Invoice", "Notes",
	"Project", "Draft", "Final", "Summer", "Winter", "Meeting", "Plan", "Recipe", "Music", "Track",
	"Scan", "Backup", "Copy", "System", "Data", "Chart", "Memo", "Paper", "Studio", "Garden",
	"Travel", "Family", "Lesson", "Score", "Sonata", "Concerto", "Etude", "Prelude", "Fugue"};
static const char *exts[] = {".txt", ".jpg", ".doc", "", ".sit", ".aiff", ".pdf", ".gif", ".c", ""};
#define NWORDS (sizeof words / sizeof words[0])

static const FidxIndex *rank_ix;
static int by_rank_name(const void *a, const void *b)
{
	uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
	const FidxEntry *ex = rank_ix->e + x, *ey = rank_ix->e + y;
	int c = fidx_name_cmp(rank_ix->names + ex->name, ex->len, rank_ix->names + ey->name, ey->len);
	return c ? c : x < y ? -1 : x > y;
}
static double ms(struct timeval a, struct timeval b)
{
	return (b.tv_sec - a.tv_sec) * 1000.0 + (b.tv_usec - a.tv_usec) / 1000.0;
}
static void test_scale(int n)
{
	/* An index like a crawl's: folders of 20 items, about 6% folders. */
	size_t size = sizeof(FidxHeader) + (size_t)n * (sizeof(FidxMask) + sizeof(FidxEntry)) + (size_t)n * 64;
	char *buf = calloc(size, 1);
	FidxHeader *h = (void *)buf;
	FidxMask *m = (void *)(h + 1);
	FidxEntry *e = (void *)(m + n);
	char *names = (char *)(e + n);
	uint32_t used = 0, seed = 1, folders = 1;
	time_t now = time(NULL);
	for (int k = 0; k < n; k++) {
		char name[128];
		seed = seed * 1103515245 + 12345;
		if (!k) snprintf(name, sizeof name, "/home/mac");
		else
			snprintf(name, sizeof name, "%s %s %u%s", words[(seed >> 8) % NWORDS], words[(seed >> 16) % NWORDS],
			         (seed >> 4) % 1000, k % 16 == 0 ? "" : exts[(seed >> 20) % 10]);
		int len = strlen(name);
		memcpy(names + used, name, len);
		e[k] = (FidxEntry){k ? (uint32_t)((k / 20) / 16 * 16) : FIDX_NONE,
		                   used, 1000 + k, (uint32_t)(now - (seed % (400 * 86400))), 0, {0}, len,
		                   k % 16 == 0 ? FK_FOLDER : fidx_kind(name, NULL, 0, 0), 0, 0};
		if (k && e[k].parent >= (uint32_t)k) e[k].parent = 0;
		folders += k % 16 == 0;
		fidx_mask(name, len, m + k);
		used += len;
	}
	*h = (FidxHeader){FIDX_MAGIC, FIDX_VERSION, FIDX_COMPLETE, n, used, now, 1, 0};
	size = sizeof *h + (size_t)n * (sizeof *m + sizeof *e) + used;
	FidxIndex ix;
	CHECK(!fidx_attach(&ix, buf, size));
	/* Unranked (as while the first crawl runs): sorting compares names. */
	struct timeval u0, u1;
	FidxSearch us = {.scope = FIDX_NONE, .now = now};
	fidx_search_start(&us, &ix, "r", NULL);
	while (!fidx_search_step(&us, 4096)) {}
	gettimeofday(&u0, NULL);
	fidx_search_sort(&us, FO_RELEVANCE, 0);
	gettimeofday(&u1, NULL);
	printf("  unranked: \"r\": %u hits, sort by comparing names %.2f ms\n", us.n, ms(u0, u1));
	/* Ranked, as deskindex writes a complete index. */
	uint32_t *ids = malloc(n * sizeof *ids);
	for (int k = 0; k < n; k++) ids[k] = k;
	rank_ix = &ix;
	qsort(ids, n, sizeof *ids, by_rank_name);
	for (int k = 0; k < n; k++) e[ids[k]].rank = k;
	free(ids);
	h->flags |= FIDX_RANKED;
	CHECK(!fidx_attach(&ix, buf, size));
	/* The radix sort gives the order the comparisons give. */
	FidxSearch rs = {.scope = FIDX_NONE, .now = now};
	fidx_search_start(&rs, &ix, "r", NULL);
	while (!fidx_search_step(&rs, 4096)) {}
	fidx_search_sort(&rs, FO_RELEVANCE, 0);
	CHECK(rs.n == us.n);
	for (uint32_t k = 0; k < rs.n; k++) CHECK(rs.hit[k].id == us.hit[k].id);
	fidx_search_sort(&rs, FO_NAME, 1);
	for (uint32_t k = 1; k < rs.n; k++) CHECK(e[rs.hit[k - 1].id].rank > e[rs.hit[k].id].rank);
	fidx_search_free(&rs);
	fidx_search_free(&us);
	printf("test_findindex: synthetic index of %d items (%u folders), %zu bytes (%.1f per item)\n", n, folders,
	       size, (double)size / n);
	const char *queries[] = {"r", "rep", "report", "port", "annual rep", "son", "xyzzy", "pho 12"};
	for (unsigned q = 0; q < sizeof queries / sizeof *queries; q++) {
		struct timeval t0, t1, t2;
		FidxSearch s = {.scope = FIDX_NONE, .now = now};
		gettimeofday(&t0, NULL);
		for (int rep = 0; rep < 10; rep++) {
			fidx_search_free(&s);
			s = (FidxSearch){.scope = FIDX_NONE, .now = now};
			fidx_search_start(&s, &ix, queries[q], NULL);
			while (!fidx_search_step(&s, 4096)) {}
		}
		gettimeofday(&t1, NULL);
		fidx_search_sort(&s, FO_RELEVANCE, 0);
		gettimeofday(&t2, NULL);
		printf("  \"%s\": %u hits, search %.2f ms, sort %.2f ms\n", queries[q], s.n, ms(t0, t1) / 10, ms(t1, t2));
		/* Hits are in relevance order. */
		for (uint32_t k = 1; k < s.n; k++) CHECK(s.hit[k - 1].cls >= s.hit[k].cls);
		fidx_search_free(&s);
	}
	/* Typing on: the next letter looks only at the last hits. */
	FidxSearch a = {.scope = FIDX_NONE, .now = now}, b = {.scope = FIDX_NONE, .now = now},
	           c = {.scope = FIDX_NONE, .now = now};
	fidx_search_start(&a, &ix, "rep", NULL);
	while (!fidx_search_step(&a, 4096)) {}
	fidx_search_start(&b, &ix, "repo", &a);
	CHECK(b.cand && b.ncand == a.n);
	while (!fidx_search_step(&b, 4096)) {}
	fidx_search_start(&c, &ix, "repo", NULL);
	while (!fidx_search_step(&c, 4096)) {}
	CHECK(b.n == c.n);
	fidx_search_free(&a);
	fidx_search_free(&b);
	fidx_search_free(&c);
	FidxSearch r = {.scope = FIDX_NONE, .now = now};
	fidx_search_start(&r, &ix, "re", NULL);
	while (!fidx_search_step(&r, 4096)) {}
	CHECK(!fidx_refines(&r, "rep"));	/* "re" found word prefixes only */
	fidx_search_free(&r);
	/* A scope: everything below the first folder after the root. */
	FidxSearch sc = {.scope = 16, .now = now};
	fidx_search_start(&sc, &ix, "r", NULL);
	while (!fidx_search_step(&sc, 4096)) {}
	for (uint32_t k = 0; k < sc.n; k++) {
		uint32_t x = sc.hit[k].id;
		while (x != FIDX_NONE && x != 16) x = e[x].parent;
		CHECK(x == 16);
	}
	fidx_search_free(&sc);
	free(buf);
}

int main(void)
{
	char tmp[] = "/tmp/deskindex.XXXXXX";
	CHECK(mkdtemp(tmp));
	test_match();
	test_indexer(tmp);
	test_scale(50000);
	char cmd[600];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", tmp);
	if (system(cmd)) {}
	printf("test_findindex: %d checks: ok\n", checks);
	return 0;
}
