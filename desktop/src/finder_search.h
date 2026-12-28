/* Included by finder.c. Search (docs/search.md): the search window
 * (Command-F, the toolbar's search field) and Quick Search's top hits.
 *
 * Both query the index deskindex keeps in ~/.cache/finder/index. Finder
 * maps it read-only and learns of a new one through inotify on that
 * folder (desk_extra_fd), so an idle Finder does no search work at all.
 * Without an index, or for a folder outside it, a child process walks
 * the folders instead and sends its matches through a pipe. Results live
 * in memory: thousands of rows cost 8 bytes each from the index. */
#include "findindex.h"
#include <sys/resource.h>
#ifdef __linux__
#include <sys/inotify.h>
#endif

/* ------------------------------------------------------------ the index */

static FidxIndex ixslot[2];	/* the newest map and, while still shown, the one before */
static int ixcur, ix_stale = 1, ix_watch = -1;
/* The same inotify descriptor also watches desk's folder for the quiet
 * hint's removal (finder.c, finder_quiet_ms): quiet_gone says it went. */
static int quiet_wd = -1, quiet_gone;
static unsigned ix_gen;		/* bumps with each new map */
static char ix_file[FIND_PATH], ix_pidfile[FIND_PATH];
static void index_init(void)
{
	char dir[FIND_PATH];
	if (find_join(dir, home, ".cache")) return;
	mkdir(dir, 0700);
	if (find_join(dir, home, ".cache/finder")) return;
	mkdir(dir, 0700);
	if (find_join(ix_file, dir, "index") || find_join(ix_pidfile, dir, "indexer.pid")) return;
#ifdef __linux__
	ix_watch = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (ix_watch >= 0 && inotify_add_watch(ix_watch, dir, IN_MOVED_TO | IN_CLOSE_WRITE) < 0) {
		close(ix_watch);
		ix_watch = -1;
	}
	desk_extra_fd[0] = ix_watch;
#endif
}
/* The indexer replaced the file: map it when next needed. 1 if so. */
static int index_event(void)
{
	int any = 0;
#ifdef __linux__
	char buf[1024] __attribute__((aligned(__alignof__(struct inotify_event))));
	ssize_t n;
	while (ix_watch >= 0 && (n = read(ix_watch, buf, sizeof buf)) > 0)
		for (char *p = buf; p < buf + n;) {
			struct inotify_event *ev = (void *)p;
			p += sizeof *ev + ev->len;
			if (quiet_wd >= 0 && ev->wd == quiet_wd) {
				if (ev->len && !strcmp(ev->name, "quiet")) quiet_gone = 1;
				continue;
			}
			if (ev->len && !strcmp(ev->name, "index")) any = 1;
		}
#endif
	if (any) ix_stale = 1;
	return any;
}
static FidxIndex *index_now(void) { return ixslot[ixcur].h ? &ixslot[ixcur] : NULL; }
static int index_busy(const FidxIndex *ix);
/* Map a newer index if there is one. A map that the search window still
 * shows, or still searches, stays mapped until its results are replaced;
 * Quick Search's hits only check the generation. */
static FidxIndex *index_fresh(void)
{
	if (!ix_stale && index_now()) return index_now();
	struct stat st;
	FidxIndex *now = &ixslot[ixcur];
	if (!*ix_file || stat(ix_file, &st) || (now->h && now->ino == st.st_ino && now->dev == st.st_dev)) {
		ix_stale = 0;
		return index_now();
	}
	/* Replace the slot nobody uses: the older one, else the newest. */
	int slot = !index_busy(&ixslot[!ixcur]) ? !ixcur : !index_busy(now) ? ixcur : -1;
	if (slot < 0) return index_now();	/* both in use: later */
	ix_stale = 0;
	FidxIndex fresh;
	if (!fidx_open(&fresh, ix_file)) {
		fidx_close(&ixslot[slot]);
		ixslot[slot] = fresh;
		ixcur = slot;
		ix_gen++;
	}
	return index_now();
}
/* Folders past the indexer's inotify budget are checked when a search
 * starts (the indexer answers SIGUSR1). */
static void index_freshen(void)
{
	FidxIndex *ix = index_now();
	if (!ix || !(ix->h->flags & FIDX_UNWATCHED)) return;
	FILE *f = fopen(ix_pidfile, "re");
	long pid = 0;
	if (f) {
		if (fscanf(f, "%ld", &pid) != 1) pid = 0;
		fclose(f);
	}
	if (pid > 1) kill(pid, SIGUSR1);
}

/* An Item for a path, held in v (Quick Look and open_item use it). */
static Item *hold_item(View *v, const char *path, char *keep)
{
	free_items(v->items, v->count);
	v->items = NULL;
	v->count = v->capacity = 0;
	v->hidden = 1;
	snprintf(keep, FIND_PATH, "%s", path);
	const char *leaf = strrchr(keep, '/');
	if (!leaf || !leaf[1] || add(v, leaf + 1, keep) || !v->count) return NULL;
	v->items[0].selected = 1;
	return v->items;
}
/* Open a result: folders in a Finder window, files as Finder would. */
static int open_path(View *holder, const char *path, char *keep, char *why, size_t n)
{
	struct stat st;
	*why = 0;
	if (stat(path, &st)) {
		snprintf(why, n, "The item could not be found.");
		return -1;
	}
	if (S_ISDIR(st.st_mode)) {
		if (open_folder(path, 0)) {
			snprintf(why, n, "%s", strerror(errno));
			return -1;
		}
		return 0;
	}
	Item *i = hold_item(holder, path, keep);
	if (!i) {
		snprintf(why, n, "The item could not be found.");
		return -1;
	}
	int dialog = holder->dialog;
	holder->dialog = 0;
	open_item(holder, i);
	if (holder->dialog) {
		/* A message for the user: the first line of it. */
		snprintf(why, n, "%.*s", (int)strcspn(holder->prompt, "\n"), holder->prompt);
		holder->dialog = dialog;
		return -1;
	}
	holder->dialog = dialog;
	return 0;
}
/* Select an item in its enclosing folder's window. */
static int reveal_path(const char *path)
{
	char dir[FIND_PATH], leaf[256];
	snprintf(dir, sizeof dir, "%s", path);
	char *slash = strrchr(dir, '/');
	if (!slash) return -1;
	snprintf(leaf, sizeof leaf, "%s", slash + 1);
	if (slash == dir) dir[1] = 0;
	else *slash = 0;
	View *to = NULL;
	if (locate_view(dir, 0, 0, &to) || !to) return -1;
	select_named(to, leaf);
	return 0;
}
static uint32_t local_midnight(time_t now)
{
	struct tm tm;
	if (!localtime_r(&now, &tm)) return now - now % 86400;
	tm.tm_hour = tm.tm_min = tm.tm_sec = 0;
	return mktime(&tm);
}

/* ------------------------------------------------------------ live walk */

/* Without an index: walk the folders in a child, as the old Find did, but
 * send matches through a pipe instead of making aliases. */
typedef struct {
	char *path;
	uint32_t mtime;
	uint8_t kind, cls, recent, app;
} WalkHit;
static void walk_dir(FILE *out, char *path, size_t len, int depth, long *budget, const FidxQuery *q, int group,
                     uint32_t since, uint32_t now)
{
	if (depth > 16 || *budget <= 0) return;
	DIR *d = opendir(path);
	if (!d) return;
	struct dirent *e;
	while ((e = readdir(d)) && --*budget > 0) {
		const char *name = e->d_name;
		size_t n = strlen(name);
		if (*name == '.' || !find_name_ok(name) || len + n + 2 >= FIND_PATH) continue;
		path[len] = '/';
		memcpy(path + len + 1 - (len == 1), name, n + 1);
		size_t sub = len + n + 1 - (len == 1);
		if (below_or_at(path, trash) || !strcmp(path, "/proc") || !strcmp(path, "/sys") ||
		    !strcmp(path, "/dev") || !strcmp(path, "/run")) {
			path[len] = 0;
			continue;
		}
		struct stat st;
		if (!lstat(path, &st) && (S_ISDIR(st.st_mode) || S_ISREG(st.st_mode) || S_ISLNK(st.st_mode))) {
			int kind = fidx_kind(name, NULL, S_ISDIR(st.st_mode), S_ISLNK(st.st_mode));
			int cls = fidx_match(q, name, n);
			if (cls && (!group || fidx_in_group(kind, group)) && (!since || (uint32_t)st.st_mtime >= since))
				fprintf(out, "%d %d %lu %s\n", cls, kind, (unsigned long)st.st_mtime, path);
			if (S_ISDIR(st.st_mode)) walk_dir(out, path, sub, depth + 1, budget, q, group, since, now);
		}
		path[len] = 0;
	}
	closedir(d);
}

/* ------------------------------------------------------------ the window */

enum { SC_MAC, SC_HOME, SC_FOLDER };
enum { SR_FIELD = 1, SR_KIND, SR_DATE };	/* UiControl ids */
static const char *kind_items[KF_GROUPS], *date_items[KD_GROUPS];
static struct {
	View view;		/* the window; view.input is the search field */
	char folder[FIND_PATH];	/* the third scope */
	char keep[FIND_PATH];	/* path of the held Item */
	char msg[160];		/* a one-line message in the status bar */
	int scope, group, date, focus, order, reverse;
	int sel, top, last, thumb;
	unsigned when;
	UiState ui;
	/* index results: cur is shown, run is in progress */
	FidxSearch cur, run;
	int running, pending, gen;
	long long due;
	/* walk results */
	int walking;		/* 1 while the child runs */
	pid_t pid;
	int fd, used;
	char buf[4096];
	WalkHit *walk;
	int nwalk, capwalk, use_walk, walk_sorted;
	char selpath[FIND_PATH];	/* keep the selection across a refresh */
} srch = {.fd = -1, .sel = -1};

static long long mono_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
}
static int srch_count(void) { return srch.use_walk ? srch.nwalk : (int)srch.cur.n; }
/* What a row shows. 0, or -1 if the row is gone. */
typedef struct {
	char name[256], where[256];
	int kind, flags;
	uint32_t mtime;
} Row;
static void where_of(const char *dir, char *out)
{
	const char *leaf = strrchr(dir, '/');
	snprintf(out, 256, "%s", !strcmp(dir, home) ? "Home" : !strcmp(dir, APPS) ? "Applications" :
	         !strcmp(dir, MAC_VOLUME) ? "Classic Mac HD" : leaf && leaf[1] ? leaf + 1 : dir);
}
static int srch_row(int k, Row *r, char *path)
{
	if (k < 0 || k >= srch_count()) return -1;
	if (srch.use_walk) {
		WalkHit *w = srch.walk + k;
		const char *leaf = strrchr(w->path, '/');
		snprintf(r->name, sizeof r->name, "%s", leaf ? leaf + 1 : w->path);
		char dir[FIND_PATH];
		snprintf(dir, sizeof dir, "%s", w->path);
		char *slash = strrchr(dir, '/');
		if (slash) *slash = 0;
		where_of(*dir ? dir : "/", r->where);
		r->kind = w->kind;
		r->flags = 0;
		r->mtime = w->mtime;
		if (path) snprintf(path, FIND_PATH, "%s", w->path);
		return 0;
	}
	const FidxIndex *ix = srch.cur.ix;
	uint32_t id = srch.cur.hit[k].id;
	const FidxEntry *e = ix->e + id;
	snprintf(r->name, sizeof r->name, "%.*s", e->len, ix->names + e->name);
	const FidxEntry *p = ix->e + e->parent;
	if (e->parent < ix->h->roots) {
		char root[256];
		snprintf(root, sizeof root, "%.*s", p->len, ix->names + p->name);
		where_of(root, r->where);
	} else snprintf(r->where, sizeof r->where, "%.*s", p->len, ix->names + p->name);
	r->kind = e->kind;
	r->flags = e->flags;
	r->mtime = e->mtime;
	if (path && fidx_path(ix, id, path, FIND_PATH)) return -1;
	return 0;
}

/* Geometry. Everything scales with the Accessibility text size. */
static int sr_top(void) { return 62 + extra(); }		/* column titles */
static int sr_rows_y(void) { return sr_top() + 16 + extra() / 2; }
static int sr_row_h(void) { return 20 + extra(); }
static int sr_status_h(void) { return 18 + extra() / 2; }
static int sr_bottom(void) { return srch.view.win->s.h - sr_status_h(); }
static int sr_page(void)
{
	int n = (sr_bottom() - sr_rows_y()) / sr_row_h();
	return n > 0 ? n : 1;
}
static int sr_limit(void)
{
	int m = srch_count() - sr_page();
	return m > 0 ? m : 0;
}
static Rect sr_field(void) { return rect_make(8, 6, srch.view.win->s.w - 16, 20 + extra()); }
typedef struct { int name, kind, date, where, end; } SrCols;
static SrCols sr_cols(void)
{
	int w = srch.view.win->s.w, room = w - 16;
	SrCols c = {.name = 34, .end = w - 16, .kind = -1, .date = -1, .where = -1};
	int x = c.end;
	if (room >= scaled(250)) c.where = x -= scaled(100);
	if (room >= scaled(330)) c.date = x -= scaled(84);
	if (room >= scaled(420)) c.kind = x -= scaled(88);
	return c;
}
static const char *scope_label(int k)
{
	if (k == SC_MAC) return "This Mac";
	if (k == SC_HOME) return "Home";
	const char *leaf = strrchr(srch.folder, '/');
	return !strcmp(srch.folder, home) ? "Home" : leaf && leaf[1] ? leaf + 1 : srch.folder;
}
static int scope_count(void) { return *srch.folder && strcmp(srch.folder, home) ? 3 : 2; }
static Rect scope_button(int k)
{
	int x = 8 + finder_width("Search:") + 8;
	for (int j = 0; j < k; j++) x += finder_width(scope_label(j)) + 24 + 4;
	char name[256];
	finder_fit(name, scope_label(k), 110);
	return rect_make(x, 34 + extra() / 2, finder_width(name) + 24, 20);
}
static int sr_controls(UiControl *c)
{
	int w = srch.view.win->s.w, y = 34 + extra() / 2;
	for (int k = 0; k < KF_GROUPS; k++) kind_items[k] = fidx_group_name(k);
	for (int k = 0; k < KD_GROUPS; k++) date_items[k] = fidx_date_name(k);
	int pw = scaled(108);
	c[0] = (UiControl){.id = SR_DATE, .kind = UI_POPUP, .r = rect_make(w - 8 - pw, y, pw, 20),
	                   .items = date_items, .count = KD_GROUPS, .value = srch.date};
	c[1] = (UiControl){.id = SR_KIND, .kind = UI_POPUP, .r = rect_make(w - 16 - 2 * pw, y, pw, 20),
	                   .items = kind_items, .count = KF_GROUPS, .value = srch.group};
	/* Narrow windows keep the scope buttons and drop the date menu. */
	Rect last = scope_button(scope_count() - 1);
	if (c[1].r.x0 < last.x1 + 8) {
		c[1].r = c[0].r;
		c[0] = c[1];
		return 1;
	}
	return 2;
}

static void srch_status(char *text, size_t n)
{
	const FidxIndex *ix = index_now();
	int count = srch_count();
	if (*srch.msg) snprintf(text, n, "%s", srch.msg);
	else if (!*srch.view.input) snprintf(text, n, "%s", ix && !(ix->h->flags & FIDX_COMPLETE) ? "Indexing..." :
	                                     "Type a name to search");
	else if (srch.running || srch.walking) snprintf(text, n, "Searching... %d found", count);
	else snprintf(text, n, "%d item%s", count, count == 1 ? "" : "s");
	if (*srch.view.input && !*srch.msg) {
		size_t used = strlen(text);
		if (!srch.use_walk && ix && !(ix->h->flags & FIDX_COMPLETE))
			snprintf(text + used, n - used, ", indexing...");
		else if (srch.use_walk && !srch.walking)
			snprintf(text + used, n - used, " (folders read directly)");
	}
}
static void srch_draw_region(Rect dirty);
static void srch_draw(void) { srch_draw_region(rect_make(0, 0, srch.view.win->s.w, srch.view.win->s.h)); }
static void srch_draw_region(Rect dirty)
{
	if (!srch.view.win) return;
	Surface *s = &srch.view.win->s;
	int w = s->w, h = s->h;
	Rect all = rect_make(0, 0, w, h);
	dirty = rect_isect(dirty, all);
	if (rect_empty(dirty)) return;
	gfx_set_clip(s, dirty);
	/* The search field and scope bar on the toolbar's grey. */
	int bar = sr_top() - 2;
	gfx_fill(s, rect_make(0, 0, w, bar), C_GRAY1);
	gfx_hline(s, 0, w, 0, C_WHITE);
	gfx_hline(s, 0, w, bar - 1, C_BLACK);
	Rect f = sr_field();
	box(s, f.x0, f.y0, f.x1 - f.x0, f.y1 - f.y0, C_WHITE);
	int cy = (f.y0 + f.y1) / 2;
	gfx_circle(s, f.x0 + 9, cy - 1, 4, C_GRAY5);
	gfx_line(s, f.x0 + 12, cy + 2, f.x0 + 15, cy + 5, C_GRAY5);
	int tx = f.x0 + 21, base = cy + 5 + extra() / 4;
	if (*srch.view.input) {
		const char *t = gfx_text_tail(srch.view.input, f.x1 - tx - 24, 0);
		int end = finder_label(s, tx, base, t, C_BLACK);
		if (srch.focus == 0) gfx_vline(s, end + 1, f.y0 + 3, f.y1 - 3, C_BLACK);
		/* The clear button. */
		gfx_disc(s, f.x1 - 11, cy, 6, C_GRAY4);
		gfx_line(s, f.x1 - 13, cy - 2, f.x1 - 9, cy + 2, C_WHITE);
		gfx_line(s, f.x1 - 13, cy + 2, f.x1 - 9, cy - 2, C_WHITE);
	} else {
		finder_label(s, tx, base, "Search", C_GRAY4);
		if (srch.focus == 0) gfx_vline(s, tx - 1, f.y0 + 3, f.y1 - 3, C_BLACK);
	}
	finder_label(s, 8, 34 + extra() / 2 + 14, "Search:", C_BLACK);
	for (int k = 0; k < scope_count(); k++) {
		char name[256];
		finder_fit(name, scope_label(k), 110);
		gfx_button(s, scope_button(k), name, k == srch.scope ? BUTTON_DOWN : 0);
	}
	/* Column titles, as in a Finder list: click to sort, again to reverse. */
	SrCols c = sr_cols();
	gfx_fill(s, rect_make(0, bar, w, sr_rows_y() - bar), C_WHITE);
	int ty = sr_top() + 11 + extra() / 2;
	static const char *titles[] = {"Name", "Kind", "Date Modified", "Where"};
	int xs[] = {c.name, c.kind, c.date, c.where}, orders[] = {FO_NAME, FO_KIND, FO_DATE, FO_WHERE};
	for (int k = 0; k < 4; k++) {
		if (xs[k] < 0) continue;
		int on = srch.order == orders[k];
		int end = gfx_text(s, xs[k], ty, titles[k], on ? C_BLACK : C_GRAY5, on);
		if (on)
			for (int j = 0; j < 3; j++)
				gfx_hline(s, end + 4 + j, end + 9 - j, ty - (srch.reverse ? 2 + j : 6 - j), C_BLACK);
	}
	gfx_hline(s, 0, w - 16, sr_rows_y() - 1, C_GRAY4);
	/* Rows. */
	int count = srch_count(), rh = sr_row_h();
	if (srch.top > sr_limit()) srch.top = sr_limit();
	if (srch.top < 0) srch.top = 0;
	Rect list = rect_make(0, sr_rows_y(), w - 16, sr_bottom() - sr_rows_y());
	gfx_set_clip(s, rect_isect(dirty, list));
	gfx_fill(s, list, C_WHITE);
	for (int j = 0; j * rh < list.y1 - list.y0; j++) {
		int k = srch.top + j;
		Row r;
		char text[256], label[256];
		if (k >= count || srch_row(k, &r, NULL)) break;
		Rect row = rect_make(0, list.y0 + j * rh, w - 16, rh);
		if (rect_empty(rect_isect(row, s->clip))) continue;
		int hi = k == srch.sel, fg = hi ? gfx_select_ink() : C_BLACK;
		if (hi) gfx_fill(s, rect_make(34, row.y0, row.x1 - 34, rh), C_SELECT);
		Item it = {0};
		it.st.st_mode = r.kind == FK_FOLDER ? S_IFDIR : (r.flags & FF_LINK) || r.kind == FK_ALIAS ? S_IFLNK : S_IFREG;
		it.app = r.kind == FK_APP;
		icon_at(s, &it, 14, row.y0 + 2 + extra() / 2, 1, hi);
		int y = row.y0 + 14 + scaled(10) - 10;
		int next = c.kind >= 0 ? c.kind : c.date >= 0 ? c.date : c.where >= 0 ? c.where : c.end;
		const char *shown = r.name;
		if (launcher(r.name) && r.kind == FK_APP && !(r.flags & FF_LINK)) {
			snprintf(label, sizeof label, "%.*s", (int)strlen(r.name) - 7, r.name);
			shown = label;
		}
		field_text(s, c.name, y, next - c.name - 8, shown, fg);
		if (c.kind >= 0)
			field_text(s, c.kind, y, c.date - c.kind - 6, r.flags & FF_LINK ? "Alias" : fidx_kind_name(r.kind), fg);
		if (c.date >= 0) {
			stamp_text(text, sizeof text, r.mtime, 0);
			field_text(s, c.date, y, c.where - c.date - 6, text, fg);
		}
		if (c.where >= 0) field_text(s, c.where, y, c.end - c.where - 4, r.where, fg);
	}
	gfx_set_clip(s, dirty);
	/* The scroll bar, as in Finder windows. */
	int top = sr_rows_y() - 1, lim = sr_limit();
	int plat = gfx_platinum && gfx_screen_bits > 1;
	gfx_sb_track(s, rect_make(w - 16, top, 16, h - top - DESK_GROW_SIZE), lim > 0, 0);
	for (int k = 0; k < 2; k++)
		gfx_sb_arrow(s, w - 16, k ? h - 16 - DESK_GROW_SIZE : top, k, 0,
		             !lim || (plat && (k ? srch.top >= lim : !srch.top)));
	int travel = h - top - 32 - DESK_GROW_SIZE - 16;
	if (lim && travel > 0) gfx_sb_thumb(s, w - 16, top + 16 + travel * srch.top / lim, 16, 0);
	/* Status bar: what was found, or where the selection is. */
	int sy = h - sr_status_h();
	char text[FIND_PATH + 64], fitted[256];
	gfx_fill(s, rect_make(0, sy, w - 16, sr_status_h()), C_GRAY1);
	gfx_hline(s, 0, w - 16, sy, C_BLACK);
	srch_status(text, sizeof text);
	char path[FIND_PATH];
	Row r;
	int left = finder_width(text);
	finder_fit(fitted, text, w - 40);
	finder_label(s, 8, sy + 13 + extra() / 4, fitted, C_BLACK);
	if (srch.sel >= 0 && !srch_row(srch.sel, &r, path) && w - 16 - left - 40 > 60) {
		const char *tail = gfx_text_tail(path, w - 16 - left - 40, 0);
		finder_label(s, w - 24 - finder_width(tail), sy + 13 + extra() / 4, tail, C_GRAY5);
	}
	gfx_grow_box(s);
	UiControl ctl[2];
	int nctl = sr_controls(ctl);
	ui_draw(s, &srch.ui, ctl, nctl);
	gfx_set_clip(s, all);
	desk_damage(srch.view.win, dirty);
}

/* ------------------------------------------------------------ running */

static void walk_stop(void)
{
	if (srch.pid > 0) kill(srch.pid, SIGKILL);
	srch.pid = 0;
	if (srch.fd >= 0) close(srch.fd);
	srch.fd = -1;
	desk_extra_fd[1] = -1;
	srch.walking = 0;
	srch.used = 0;
}
static void walk_clear(void)
{
	for (int k = 0; k < srch.nwalk; k++) free(srch.walk[k].path);
	srch.nwalk = 0;
}
static int walk_order;
static int walk_cmp(const void *l, const void *r)
{
	const WalkHit *a = l, *b = r;
	int c = 0;
	const char *la = strrchr(a->path, '/') + 1, *lb = strrchr(b->path, '/') + 1;
	switch (walk_order) {
	case FO_RELEVANCE:
		if (a->cls != b->cls) return b->cls - a->cls;
		if (a->recent != b->recent) return b->recent - a->recent;
		break;
	case FO_KIND: c = strcmp(fidx_kind_name(a->kind), fidx_kind_name(b->kind)); break;
	case FO_DATE: c = a->mtime == b->mtime ? 0 : a->mtime > b->mtime ? -1 : 1; break;
	case FO_WHERE: c = strcmp(a->path, b->path); break;
	}
	if (!c) c = find_name_cmp(la, lb);
	if (!c) c = strcmp(a->path, b->path);
	return srch.reverse && walk_order != FO_RELEVANCE ? -c : c;
}
static void srch_select_path(void);
static void walk_sort(void)
{
	walk_order = srch.order;
	if (srch.nwalk > 1) qsort(srch.walk, srch.nwalk, sizeof *srch.walk, walk_cmp);
	srch.walk_sorted = 1;
}
static int walk_start(const char *from, const FidxQuery *q)
{
	int fd[2];
	if (pipe(fd)) return -1;
	uint32_t now = time(NULL), since = fidx_since(srch.date, now, local_midnight(now));
	pid_t pid = fork();
	if (pid < 0) {
		close(fd[0]);
		close(fd[1]);
		return -1;
	}
	if (!pid) {
		close(conn.fd);
		close(fd[0]);
		if (setpriority(PRIO_PROCESS, 0, 10)) {}
		FILE *out = fdopen(fd[1], "w");
		if (!out) _exit(1);
		char path[FIND_PATH];
		snprintf(path, sizeof path, "%s", from);
		long budget = 200000;
		walk_dir(out, path, strlen(path), 0, &budget, q, srch.group, since, now);
		fclose(out);
		_exit(0);
	}
	close(fd[1]);
	fcntl(fd[0], F_SETFL, O_NONBLOCK);
	srch.pid = pid;
	srch.fd = fd[0];
	desk_extra_fd[1] = fd[0];
	srch.walking = 1;
	srch.used = 0;
	return 0;
}
/* Read what the walk found. 1 when the window should be redrawn. */
static int walk_read(void)
{
	if (srch.fd < 0) return 0;
	int changed = 0, eof = 0;
	uint32_t now = time(NULL);
	for (;;) {
		ssize_t n = read(srch.fd, srch.buf + srch.used, sizeof srch.buf - 1 - srch.used);
		if (n == 0) eof = 1;
		if (n <= 0) break;
		srch.used += n;
		srch.buf[srch.used] = 0;
		char *line = srch.buf, *nl;
		while ((nl = memchr(line, '\n', srch.buf + srch.used - line))) {
			*nl = 0;
			int cls, kind;
			unsigned long mtime;
			int at = 0;
			if (sscanf(line, "%d %d %lu %n", &cls, &kind, &mtime, &at) == 3 && at && line[at] == '/') {
				if (srch.nwalk == srch.capwalk) {
					int cap = srch.capwalk ? srch.capwalk * 2 : 256;
					WalkHit *more = realloc(srch.walk, cap * sizeof *more);
					if (more) {
						srch.walk = more;
						srch.capwalk = cap;
					}
				}
				char *p = srch.nwalk < srch.capwalk ? strdup(line + at) : NULL;
				if (p) {
					uint32_t t = mtime;
					int recent = t >= now || now - t < 86400 ? 3 : now - t < 7 * 86400 ? 2 : now - t < 30 * 86400;
					srch.walk[srch.nwalk++] = (WalkHit){p, t, kind, cls, recent, kind == FK_APP};
					srch.walk_sorted = 0;
					changed = 1;
				}
			}
			line = nl + 1;
		}
		srch.used -= line - srch.buf;
		memmove(srch.buf, line, srch.used);
		if (srch.used >= (int)sizeof srch.buf - 1) srch.used = 0;	/* a line too long: drop it */
	}
	if (eof) {
		walk_stop();
		changed = 1;
	}
	if (changed && (!srch.walking || srch.nwalk < 400)) {
		/* Sort as rows arrive while few, then once at the end. */
		walk_sort();
		srch_select_path();
	}
	return changed;
}

static void srch_remember(void)
{
	*srch.selpath = 0;
	Row r;
	if (srch.sel >= 0 && srch_row(srch.sel, &r, srch.selpath)) *srch.selpath = 0;
}
/* After new results: select the row that was selected, if it is there. */
static void srch_select_path(void)
{
	srch.sel = -1;
	if (!*srch.selpath) return;
	char path[FIND_PATH];
	Row r;
	int n = srch_count();
	if (n > 5000) return;
	for (int k = 0; k < n; k++)
		if (!srch_row(k, &r, path) && !strcmp(path, srch.selpath)) {
			srch.sel = k;
			if (k < srch.top || k >= srch.top + sr_page()) srch.top = k - sr_page() / 2;
			return;
		}
}
static void srch_finish(void)
{
	/* The search that just finished replaces the one shown. */
	fidx_search_sort(&srch.run, srch.order, srch.reverse);
	fidx_search_free(&srch.cur);
	srch.cur = (FidxSearch){0};
	srch.cur = srch.run;
	memset(&srch.run, 0, sizeof srch.run);
	srch.running = 0;
	srch.gen = ix_gen;
	srch_select_path();
	/* An older map nobody shows can go. */
	FidxIndex *old = &ixslot[!ixcur];
	if (old->h && srch.cur.ix != old) fidx_close(old);
}
/* Start the query for what is in the field now. */
static void srch_run(void)
{
	srch.pending = 0;
	*srch.msg = 0;
	srch_remember();
	walk_stop();
	fidx_search_free(&srch.run);
	srch.running = 0;
	if (!*srch.view.input) {
		fidx_search_free(&srch.cur);
		srch.cur = (FidxSearch){0};
		walk_clear();
		srch.use_walk = 0;
		srch.sel = -1;
		srch.top = 0;
		return;
	}
	FidxQuery q;
	if (fidx_parse(&q, srch.view.input)) return;
	const char *from = srch.scope == SC_MAC ? "/" : srch.scope == SC_HOME ? home : srch.folder;
	FidxIndex *ix = index_fresh();
	/* The scope folder's entry: a linear lookup, so once per map. */
	static unsigned scope_gen;
	static uint32_t scope_id;
	static char scope_path[FIND_PATH];
	uint32_t scope = FIDX_NONE;
	if (ix && srch.scope != SC_MAC) {
		if (scope_gen != ix_gen + 1 || strcmp(scope_path, from)) {
			scope_id = fidx_lookup(ix, from);
			scope_gen = ix_gen + 1;
			snprintf(scope_path, sizeof scope_path, "%s", from);
		}
		scope = scope_id;
	}
	if (ix && (srch.scope == SC_MAC || scope != FIDX_NONE)) {
		uint32_t now = time(NULL);
		srch.run = (FidxSearch){.group = srch.group, .since = fidx_since(srch.date, now, local_midnight(now)),
		                        .scope = scope, .now = now};
		const FidxSearch *prev = !srch.use_walk && srch.cur.ix == ix && srch.gen == (int)ix_gen ? &srch.cur : NULL;
		fidx_search_start(&srch.run, ix, srch.view.input, prev);
		srch.running = 1;
		if (srch.use_walk) {
			walk_clear();
			srch.use_walk = 0;
			fidx_search_free(&srch.cur);
		srch.cur = (FidxSearch){0};
		}
		return;
	}
	/* No index, or a folder it does not cover: read the folders. */
	fidx_search_free(&srch.cur);
	srch.cur = (FidxSearch){0};
	walk_clear();
	srch.use_walk = 1;
	srch.top = 0;
	if (walk_start(srch.scope == SC_MAC ? home : from, &q))
		snprintf(srch.msg, sizeof srch.msg, "%s", strerror(errno));
}
static int index_busy(const FidxIndex *ix)
{
	return ix->h && srch.view.win && (srch.cur.ix == ix || (srch.running && srch.run.ix == ix));
}
static void srch_changed(int delay)
{
	srch.pending = 1;
	srch.due = mono_ms() + delay;
}
/* The main loop: how long it may sleep, and the work to do when it wakes. */
static int search_timeout(int timeout)
{
	if (srch.running) return 0;
	if (srch.pending) {
		long long left = srch.due - mono_ms();
		return left <= 0 ? 0 : left < timeout ? (int)left : timeout;
	}
	return timeout;
}
static void quick_index_changed(void);
static void search_work(void)
{
	if (index_event()) {
		quick_index_changed();
		/* Live results: query again when the index changes. */
		if (srch.view.win && *srch.view.input && !srch.use_walk) srch_changed(200);
		else if (srch.view.win) srch_draw();
	}
	int redraw = 0;
	if (srch.fd >= 0) redraw |= walk_read();
	if (srch.pending && mono_ms() >= srch.due && srch.view.win) {
		srch_run();
		redraw = 1;
	}
	if (srch.running) {
		/* A slice at a time so typing stays responsive. */
		if (fidx_search_step(&srch.run, 3000)) {
			srch_finish();
			redraw = 1;
		}
	}
	if (redraw && srch.view.win) srch_draw();
}

/* ------------------------------------------------------------ events */

static void srch_close(void)
{
	walk_stop();
	walk_clear();
	free(srch.walk);
	srch.walk = NULL;
	srch.capwalk = 0;
	fidx_search_free(&srch.cur);
	srch.cur = (FidxSearch){0};
	fidx_search_free(&srch.run);
	srch.running = srch.pending = 0;
	if (look.view.win && look.src == &srch.view) look_close();
	close_view(&srch.view);
}
static void srch_show(int k)
{
	int n = srch_count();
	if (!n) return;
	if (k < 0) k = 0;
	if (k >= n) k = n - 1;
	srch.sel = k;
	if (k < srch.top) srch.top = k;
	if (k >= srch.top + sr_page()) srch.top = k - sr_page() + 1;
	if (look.view.win && look.src == &srch.view) {
		char path[FIND_PATH];
		Row r;
		if (!srch_row(k, &r, path) && hold_item(&srch.view, path, srch.keep)) look_draw();
	}
}
static void srch_open(void)
{
	char path[FIND_PATH], why[160];
	Row r;
	if (srch_row(srch.sel, &r, path)) return;
	if (open_path(&srch.view, path, srch.keep, why, sizeof why)) snprintf(srch.msg, sizeof srch.msg, "%s", why);
}
static void srch_reveal(void)
{
	char path[FIND_PATH];
	Row r;
	if (srch_row(srch.sel, &r, path)) return;
	if (reveal_path(path)) snprintf(srch.msg, sizeof srch.msg, "%s", strerror(errno));
}
static void srch_look(void)
{
	char path[FIND_PATH];
	Row r;
	if (look.view.win) {
		look_close();
		return;
	}
	if (srch_row(srch.sel, &r, path) || !hold_item(&srch.view, path, srch.keep)) return;
	look_open(&srch.view);
}
/* Quick Look's arrows step through the results. */
static int search_look_step(View *v, int code)
{
	if (v != &srch.view || !srch.view.win) return 0;
	if (code == KEY_UP || code == KEY_LEFT) srch_show(srch.sel - 1);
	else if (code == KEY_DOWN || code == KEY_RIGHT) srch_show(srch.sel + 1);
	srch_draw();
	return 1;
}
static void srch_resort(int order)
{
	srch.reverse = srch.order == order && order != FO_RELEVANCE ? !srch.reverse : 0;
	srch.order = order;
	srch_remember();
	if (srch.use_walk) walk_sort();
	else fidx_search_sort(&srch.cur, srch.order, srch.reverse);
	srch_select_path();
}
static void srch_command(int cmd)
{
	switch (cmd) {
	case F_OPEN: srch_open(); break;
	case F_ORIGINAL: srch_reveal(); break;
	case F_LOOK: srch_look(); break;
	case F_FIND: srch.focus = 0; break;
	case F_PATH: {
		char path[FIND_PATH];
		Row r;
		if (!srch_row(srch.sel, &r, path)) copy_path(&srch.view, path);
		break;
	}
	case F_NAME: srch_resort(FO_NAME); break;
	case F_KIND: srch_resort(FO_KIND); break;
	case F_DATE: srch_resort(FO_DATE); break;
	}
}
static void srch_key(struct desk_event e)
{
	int meta = e.mods & DESK_MOD_META, alt = e.mods & DESK_MOD_ALT;
	size_t n = strlen(srch.view.input);
	*srch.msg = 0;
	if (meta) {
		switch (e.code) {
		case KEY_W: srch_close(); return;
		case KEY_O: case KEY_DOWN: srch_open(); break;
		case KEY_R: srch_reveal(); break;
		case KEY_Y: srch_look(); break;
		case KEY_F: srch.focus = 0; break;
		case KEY_C: if (alt) srch_command(F_PATH); break;
		case KEY_A: srch.view.input[0] = 0; srch_changed(0); srch.focus = 0; break;
		case KEY_V:
			paste_path(&srch.view);
			srch.focus = 0;
			srch_changed(0);
			break;
		default: return;
		}
		if (srch.view.win) srch_draw();
		return;
	}
	switch (e.code) {
	case KEY_ESC:
		if (!n) {
			srch_close();
			return;
		}
		srch.view.input[0] = 0;
		srch.focus = 0;
		srch_changed(0);
		break;
	case KEY_ENTER:
		if (srch.sel >= 0) srch_open();
		else srch_show(0);
		break;
	case KEY_TAB: srch.focus = !srch.focus; break;
	case KEY_UP: srch_show(srch.sel < 0 ? srch_count() - 1 : srch.sel - 1); break;
	case KEY_DOWN: srch_show(srch.sel + 1); break;
	case KEY_PAGEUP: srch_show(srch.sel - sr_page()); break;
	case KEY_PAGEDOWN: srch_show(srch.sel < 0 ? sr_page() - 1 : srch.sel + sr_page()); break;
	case KEY_HOME: srch_show(0); break;
	case KEY_END: srch_show(srch_count() - 1); break;
	case KEY_BACKSPACE:
		if (!n) return;
		do n--;
		while (n && (srch.view.input[n] & 0xc0) == 0x80);
		srch.view.input[n] = 0;
		srch.focus = 0;
		srch_changed(250);
		break;
	default:
		if (e.code == KEY_SPACE && srch.focus == 1) {
			srch_look();
			break;
		}
		if (e.ch < 32 || e.ch >= 127 || n + 2 >= 256) return;
		srch.view.input[n] = e.ch;
		srch.view.input[n + 1] = 0;
		srch.focus = 0;
		/* Wait for a pause in typing; the first letters cost the most. */
		srch_changed(n < 2 ? 400 : 250);
	}
	if (srch.view.win) srch_draw();
}
static void srch_mouse(struct desk_event e)
{
	Surface *s = &srch.view.win->s;
	int x = e.x, y = e.y, w = s->w, h = s->h;
	if (e.kind == DESK_EV_MOUSE_UP) {
		srch.thumb = 0;
		return;
	}
	if (e.kind == DESK_EV_MOUSE_MOVE) {
		if (!srch.thumb) return;
		int top = sr_rows_y() - 1, travel = h - top - 32 - DESK_GROW_SIZE - 16, lim = sr_limit();
		if (travel <= 0 || !lim) return;
		int d = y - top - 16 - (srch.thumb - 1);
		if (d < 0) d = 0;
		if (d > travel) d = travel;
		int next = (d * lim + travel / 2) / travel;
		if (next != srch.top) {
			srch.top = next;
			srch_draw();
		}
		return;
	}
	*srch.msg = 0;
	Rect f = sr_field();
	if (rect_contains(f, x, y)) {
		if (*srch.view.input && x >= f.x1 - 18) {
			srch.view.input[0] = 0;
			srch_changed(0);
		}
		srch.focus = 0;
	} else if (y < sr_top()) {
		for (int k = 0; k < scope_count(); k++)
			if (rect_contains(scope_button(k), x, y) && k != srch.scope) {
				srch.scope = k;
				srch_changed(0);
			}
	} else if (y < sr_rows_y() && x < w - 16) {
		SrCols c = sr_cols();
		srch_resort(c.where >= 0 && x >= c.where - 4 ? FO_WHERE : c.date >= 0 && x >= c.date - 4 ? FO_DATE :
		            c.kind >= 0 && x >= c.kind - 4 ? FO_KIND : FO_NAME);
	} else if (x >= w - 16 && y >= sr_rows_y() - 1) {
		int top = sr_rows_y() - 1, lim = sr_limit();
		if (y < top + 16) srch.top--;
		else if (y >= h - 16 - DESK_GROW_SIZE) srch.top++;
		else {
			int travel = h - top - 32 - DESK_GROW_SIZE - 16;
			if (travel > 0 && lim) {
				int thumb = top + 16 + travel * srch.top / lim;
				if (y >= thumb && y < thumb + 16) srch.thumb = y - thumb + 1;
				else srch.top += y < thumb ? -sr_page() : sr_page();
			}
		}
	} else if (y >= sr_rows_y() && y < sr_bottom()) {
		int k = srch.top + (y - sr_rows_y()) / sr_row_h();
		srch.focus = 1;
		if (k < srch_count()) {
			if (srch.last == k && e.time_ms - srch.when < wm_click_ms(500)) {
				srch.last = -1;
				srch_open();
			} else {
				srch.last = k;
				srch.when = e.time_ms;
				srch_show(k);
			}
		} else srch.sel = -1;
	}
	if (srch.view.win) srch_draw();
}
static int search_event(struct desk_event e)
{
	if (!srch.view.win || e.h.win != srch.view.win->id) return 0;
	Surface *s = &srch.view.win->s;
	UiControl ctl[2];
	int nctl = sr_controls(ctl);
	if (e.kind == DESK_EV_KEY && e.code == KEY_KPENTER) e.code = KEY_ENTER;
	/* The Kind and Date menus first, while one is open or pressed. */
	int popup_event = srch.ui.popup || srch.ui.pressed ||
	                  (e.kind == DESK_EV_MOUSE_DOWN && !e.code &&
	                   (rect_contains(ctl[0].r, e.x, e.y) || (nctl > 1 && rect_contains(ctl[1].r, e.x, e.y))));
	if (popup_event && e.kind != DESK_EV_CLOSE) {
		int hit = ui_event(&srch.ui, ctl, nctl, rect_make(0, 0, s->w, s->h), &e);
		if (hit == SR_KIND || hit == SR_DATE) {
			if (hit == SR_KIND) srch.group = srch.ui.value;
			else srch.date = srch.ui.value;
			srch.ui.focus = 0;
			srch_changed(0);
		}
		if (hit) {
			srch_draw();
			return 1;
		}
	}
	switch (e.kind) {
	case DESK_EV_CLOSE: srch_close(); break;
	case DESK_EV_RESIZE:
		surface_init(s, s->pix, e.x, e.y, s->stride);
		srch_draw();
		break;
	case DESK_EV_MENU: srch_command(e.code); if (srch.view.win) srch_draw(); break;
	case DESK_EV_KEY: if (e.value) srch_key(e); break;
	case DESK_EV_SCROLL:
		srch.top += e.value;
		srch_draw();
		break;
	case DESK_EV_MOUSE_DOWN:
	case DESK_EV_MOUSE_UP:
	case DESK_EV_MOUSE_MOVE: srch_mouse(e); break;
	default: break;
	}
	return 1;
}
/* Command-F: the search window, scoped to the folder it came from. */
static void search_open(View *from)
{
	const char *folder = from && from != views && !from->volume && !results_view(from) ? from->path : "";
	if (srch.view.win) {
		if (*folder && strcmp(folder, srch.folder)) {
			snprintf(srch.folder, sizeof srch.folder, "%s", folder);
			srch.scope = strcmp(folder, home) ? SC_FOLDER : SC_HOME;
			if (*srch.view.input) srch_changed(0);
		}
		srch.focus = 0;
		request(&srch.view, DESK_SELECT);
		srch_draw();
		return;
	}
	int w = conn.screen_w - 40, h = conn.screen_h - conn.menubar_h - 60;
	if (w > 600) w = 600;
	if (h > 360) h = 360;
	srch.view.win = desk_window(&conn, w, h, -1, -1, "Search", DESK_WF_FINDER | DESK_WF_ZOOM | DESK_WF_GROW);
	if (!srch.view.win) {
		if (from) failure(from);
		return;
	}
	snprintf(srch.folder, sizeof srch.folder, "%s", folder);
	srch.scope = *folder && strcmp(folder, home) ? SC_FOLDER : SC_HOME;
	srch.view.input[0] = 0;
	srch.group = KF_ANY;	/* a new search starts with no filters */
	srch.date = KD_ANY;
	srch.focus = 0;
	srch.sel = srch.last = -1;
	srch.top = 0;
	srch.ui = (UiState){0};
	*srch.msg = 0;
	index_fresh();
	index_freshen();
	srch_draw();
}

/* ------------------------------------------------------------ Quick Search */

/* Quick Search lists destinations, then Applications, then the index's
 * top hits with applications first. */
#define QUICK_HITS 40
static struct {
	FidxSearch s;
	unsigned gen;
	char keep[FIND_PATH];
	View holder;
} quick;
static void quick_index_changed(void)
{
	if (quick.s.ix) fidx_search_free(&quick.s);
	quick.s = (FidxSearch){0};
}
static int quick_count(void) { return quick.s.ix && quick.gen == ix_gen ? (int)(quick.s.n < QUICK_HITS ? quick.s.n : QUICK_HITS) : 0; }
static void quick_update(const char *text, const char *skip_dir)
{
	FidxSearch prev = quick.s;
	quick.s = (FidxSearch){0};
	FidxIndex *ix = index_fresh();
	if (!ix || !*text) {
		fidx_search_free(&prev);
		return;
	}
	uint32_t now = time(NULL);
	quick.s = (FidxSearch){.scope = FIDX_NONE, .apps_first = 1, .now = now};
	fidx_search_start(&quick.s, ix, text, prev.ix == ix && quick.gen == ix_gen ? &prev : NULL);
	while (!fidx_search_step(&quick.s, 1u << 30)) {}
	fidx_search_free(&prev);
	fidx_search_sort(&quick.s, FO_RELEVANCE, 0);
	quick.gen = ix_gen;
	/* Applications listed already: leave out what is in that folder. */
	uint32_t apps = skip_dir ? fidx_lookup(ix, skip_dir) : FIDX_NONE, out = 0;
	for (uint32_t k = 0; k < quick.s.n; k++)
		if (apps == FIDX_NONE || ix->e[quick.s.hit[k].id].parent != apps) quick.s.hit[out++] = quick.s.hit[k];
	quick.s.n = out;
}
static int quick_path(int k, char *path)
{
	if (k < 0 || k >= quick_count()) return -1;
	return fidx_path(quick.s.ix, quick.s.hit[k].id, path, FIND_PATH);
}
static void quick_name(int k, char *out)
{
	const FidxEntry *e = quick.s.ix->e + quick.s.hit[k].id;
	snprintf(out, 256, "%.*s", e->len, quick.s.ix->names + e->name);
	if (launcher(out) && e->kind == FK_APP) out[strlen(out) - 7] = 0;
}
static void quick_hint(int k, char *out)
{
	const FidxIndex *ix = quick.s.ix;
	const FidxEntry *e = ix->e + quick.s.hit[k].id, *p = ix->e + e->parent;
	char where[256];
	if (e->parent < ix->h->roots) {
		char root[256];
		snprintf(root, sizeof root, "%.*s", p->len, ix->names + p->name);
		where_of(root, where);
	} else snprintf(where, sizeof where, "%.*s", p->len, ix->names + p->name);
	snprintf(out, 300, "%s in %s", e->flags & FF_LINK ? "Alias" : fidx_kind_name(e->kind), where);
}
static int quick_open(int k, char *why, size_t n)
{
	char path[FIND_PATH];
	if (quick_path(k, path)) {
		snprintf(why, n, "The item could not be found.");
		return -1;
	}
	return open_path(&quick.holder, path, quick.keep, why, n);
}
