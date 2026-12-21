/* Included by finder.c. Browsing in place with Back and Forward, per-folder
 * view memory and Finder Preferences (docs/finder-spec.md section 3). */

/* ~/.finder-prefs: "toolbar status sidebar spatial folders_first". */
static void prefs_path(char *out) { find_join(out, home, ".finder-prefs"); }
static void prefs_load(void)
{
	/* System 7 by default on 68k: no toolbar or sidebar, and each folder
	 * opens in a window of its own. Preferences offer the modern style. */
#ifdef __mc68000__
	prefs.toolbar = 0;
	prefs.sidebar = 0;
#else
	prefs.toolbar = conn.screen_w >= 600;
	prefs.sidebar = conn.screen_w >= 800;
#endif
	prefs.status = 0;
	prefs.spatial = 1;
	prefs.folders_first = 0;
	char path[FIND_PATH];
	prefs_path(path);
	FILE *f = fopen(path, "r");
	if (!f) return;
	int t, st, sb, sp, ff = 0;
	if (fscanf(f, "%d %d %d %d %d", &t, &st, &sb, &sp, &ff) >= 4) {
		prefs.toolbar = !!t;
		prefs.status = !!st;
		prefs.sidebar = !!sb;
		prefs.spatial = !!sp;
		prefs.folders_first = !!ff;
	}
	fclose(f);
}
static void prefs_save(void)
{
	char path[FIND_PATH], tmp[FIND_PATH + 8];
	prefs_path(path);
	snprintf(tmp, sizeof tmp, "%s.new", path);
	FILE *f = fopen(tmp, "w");
	if (!f) return;
	fprintf(f, "%d %d %d %d %d\n", prefs.toolbar, prefs.status, prefs.sidebar, prefs.spatial, prefs.folders_first);
	if (fclose(f) || rename(tmp, path)) unlink(tmp);
}

/* Per-folder view: user.finder.view on the folder where the filesystem
 * allows, else a line in ~/.finder-views. Bytes: mode, reverse, path bar. */
enum { VIEW_COLUMNS = 7, VIEW_LINES = 200 };
static int view_code(int mode) { return mode == F_COLUMNS ? VIEW_COLUMNS : mode - F_ICONS; }
static int view_mode(int code) { return code == VIEW_COLUMNS ? F_NAME : code >= 0 && code <= F_LABEL - F_ICONS ? F_ICONS + code : F_ICONS; }
static void views_file(char *out) { find_join(out, home, ".finder-views"); }
static void view_load(View *v)
{
	if (v == views || v->volume) return;
	/* Recents and search results start as lists, newest first for Recents. */
	if (!strcmp(v->path, recents)) v->mode = F_DATE;
	else if (*searches && below(v->path, searches)) v->mode = F_NAME;
	unsigned char b[3];
	if (lgetxattr(v->path, "user.finder.view", b, sizeof b) == sizeof b) {
		v->mode = view_mode(b[0]);
		v->reverse = b[1] & 1;
		v->bar = b[2] & 1;
		v->free_layout = !!(b[2] & 2);
		return;
	}
	char file[FIND_PATH], line[FIND_PATH + 32];
	views_file(file);
	FILE *f = fopen(file, "r");
	if (!f) return;
	while (fgets(line, sizeof line, f)) {
		int mode, rev, bar, at = 0;
		line[strcspn(line, "\n")] = 0;
		if (sscanf(line, "%d %d %d %n", &mode, &rev, &bar, &at) == 3 && at && !strcmp(line + at, v->path)) {
			v->mode = view_mode(mode);
			v->reverse = !!rev;
			v->bar = bar & 1;
			v->free_layout = !!(bar & 2);
		}
	}
	fclose(f);
}
static void view_save(View *v)
{
	if (v == views || v->volume || !v->win) return;
	unsigned char b[3] = {view_code(v->mode), v->reverse, v->bar | v->free_layout << 1};
	if (!lsetxattr(v->path, "user.finder.view", b, sizeof b, 0)) return;
	/* Rewrite the fallback list with this folder last, newest kept. */
	char file[FIND_PATH], tmp[FIND_PATH + 8], line[FIND_PATH + 32];
	views_file(file);
	snprintf(tmp, sizeof tmp, "%s.new", file);
	char **keep = calloc(VIEW_LINES, sizeof *keep);
	if (!keep) return;
	int n = 0;
	FILE *f = fopen(file, "r");
	while (f && fgets(line, sizeof line, f)) {
		int mode, rev, bar, at = 0;
		line[strcspn(line, "\n")] = 0;
		if (sscanf(line, "%d %d %d %n", &mode, &rev, &bar, &at) != 3 || !at || !strcmp(line + at, v->path))
			continue;
		if (n == VIEW_LINES - 1) {
			free(keep[0]);
			memmove(keep, keep + 1, (n - 1) * sizeof *keep);
			n--;
		}
		keep[n] = strdup(line);
		if (keep[n]) n++;
	}
	if (f) fclose(f);
	FILE *out = fopen(tmp, "w");
	if (out) {
		for (int k = 0; k < n; k++) fprintf(out, "%s\n", keep[k]);
		fprintf(out, "%d %d %d %s\n", b[0], b[1], b[2], v->path);
		if (fclose(out) || rename(tmp, file)) unlink(tmp);
	}
	for (int k = 0; k < n; k++) free(keep[k]);
	free(keep);
}

/* Each folder opens its own window, as in System 7, unless Preferences
 * choose "Open folders in the same window" (Mac OS X). Then Back and
 * Forward work with or without a toolbar, and Command-double-click
 * still opens a new window. */
static int browsing(View *v) { return v && v != views && !prefs.spatial && !new_window; }

static void clear_opened(View *v)
{
	for (int k = 0; k < v->nopened; k++) free(v->opened[k]);
	free(v->opened);
	v->opened = NULL;
	v->nopened = 0;
}

static int navigate(View *v, const char *path, int hd, int record)
{
	char *p = realpath(path, NULL);
	if (!p) return -1;
	if (strlen(p) >= FIND_PATH) {
		free(p);
		errno = ENAMETOOLONG;
		return -1;
	}
	DIR *d = opendir(p);
	if (!d) {
		free(p);
		return -1;
	}
	closedir(d);
	if (!strcmp(p, v->path) && v->volume == hd) {
		free(p);
		return 0;
	}
	if (record && find_history_visit(&v->hist, v->volume ? everything : v->path)) {
		free(p);
		return -1;
	}
	free_open_with(v);
	v->dialog = 0;
	clear_opened(v);
	strcpy(v->path, p);
	free(p);
	v->volume = hd;
	v->mode = F_ICONS;
	v->reverse = 0;
	v->free_layout = v->mac_layout = v->spread = 0;
	view_load(v);
	v->scroll = 0;
	v->hover = 0;
	v->last = v->drag = -1;
	/* A new folder starts with nothing selected and default positions. */
	free_items(v->items, v->count);
	v->items = NULL;
	v->count = v->capacity = 0;
	scan(v);
	char title[256];
	title_of(v, title);
	desk_set_title(v->win, title);
	draw(v);
	return 0;
}

/* Open path for v: in place when browsing, else in a window. */
static int go_to(View *v, const char *path, int hd)
{
	if (browsing(v)) return navigate(v, path, hd, 1);
	return location(path, 0, hd);
}

static void history_step(View *v, int dir)
{
	char dest[FIND_PATH];
	if (v == views) return;
	if (find_history_step(&v->hist, dir, v->volume ? everything : v->path, dest)) return;
	int hd = !strcmp(dest, everything);
	/* Step without recording: the lists already moved. */
	if (navigate(v, hd ? "/" : dest, hd, 0)) {
		/* The folder went away. Undo the step so the lists stay true. */
		char back[FIND_PATH];
		find_history_step(&v->hist, -dir, dest, back);
		failure(v);
	}
}
