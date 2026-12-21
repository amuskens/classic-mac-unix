/* Included by finder.c. Modern Finder commands: selection rectangle, list
 * disclosure, Quick Look, Recents, search, Eject, Show Original, Finder
 * Preferences and the keyboard shortcut list (docs/finder-spec.md). */
#include <sys/mount.h>

static void select_named(View *v, const char *name)
{
	if (!v || !v->win) return;
	for (int n = 0; n < v->count; n++)
		if (!v->items[n].rel && !v->items[n].shortcut && !strcmp(v->items[n].name, name)) {
			select_one(v, n);
			v->anchor = n;
			reveal(v, n);
			break;
		}
	draw(v);
}

/* ------------------------------------------------------ disclosure */

static const char *open_all;	/* Option-click: open every level below this row */
static int add_opened(View *v, const char *rel)
{
	if (opened_index(v, rel) >= 0) return 0;
	if (v->nopened >= 256) return -1;
	char **more = realloc(v->opened, (v->nopened + 1) * sizeof *more);
	if (!more) return -1;
	v->opened = more;
	if (!(v->opened[v->nopened] = strdup(rel))) return -1;
	v->nopened++;
	return 0;
}
static void toggle_row(View *v, int n, int all)
{
	if (n < 0 || n >= v->count || !expandable(v, v->items + n)) return;
	char rel[FIND_PATH];
	snprintf(rel, sizeof rel, "%s", row_rel(v->items + n));
	int k = opened_index(v, rel);
	if (k >= 0) {
		/* Close the row and forget every open level below it. */
		size_t len = strlen(rel);
		int out = 0;
		for (int j = 0; j < v->nopened; j++) {
			char *o = v->opened[j];
			if (!strcmp(o, rel) || (!strncmp(o, rel, len) && o[len] == '/')) free(o);
			else v->opened[out++] = o;
		}
		v->nopened = out;
	} else {
		if (add_opened(v, rel)) return;
		if (all) open_all = rel;
	}
	scan(v);
	open_all = NULL;
	draw(v);
}

/* ------------------------------------------------ selection rectangle */

/* The part of a cell that a rectangle must touch: icon and name in icon
 * views, the whole row in lists. */
/* A selection rectangle takes an item when it touches its icon or name. */
static Rect item_box(View *v, int n)
{
	Rect parts[2];
	int np = item_parts(v, n, parts);
	return np == 2 ? rect_union(parts[0], parts[1]) : parts[0];
}
static Rect content_area(View *v)
{
	Surface *s = &v->win->s;
	if (v == views) return rect_make(0, 0, s->w, s->h);
	return rect_make(left(v), heading(v), s->w - 16 - left(v), bottom(v) - heading(v));
}
static void draw_edges(View *v, Rect r)
{
	if (rect_empty(r)) return;
	draw_region(v, rect_make(r.x0, r.y0, r.x1 - r.x0, 1));
	draw_region(v, rect_make(r.x0, r.y1 - 1, r.x1 - r.x0, 1));
	draw_region(v, rect_make(r.x0, r.y0, 1, r.y1 - r.y0));
	draw_region(v, rect_make(r.x1 - 1, r.y0, 1, r.y1 - r.y0));
}
static void marquee_start(View *v, struct desk_event e, int x, int y, Rect *dirty)
{
	int extend = e.mods & (DESK_MOD_SHIFT | DESK_MOD_META);
	*dirty = (Rect){0};
	for (int k = 0; k < v->count; k++) {
		Item *i = v->items + k;
		if (!extend && i->selected) {
			i->selected = 0;
			*dirty = rect_union(*dirty, cell(v, k));
		}
		i->was = i->selected;
	}
	v->marquee = 1;
	v->mx = v->x = x;
	v->my = v->y = y;
}
static void marquee_move(View *v, struct desk_event e)
{
	Rect area = content_area(v);
	int x = e.x, y = e.y;
	if (x < area.x0) x = area.x0;
	if (x >= area.x1) x = area.x1 - 1;
	if (y < area.y0) y = area.y0;
	if (y >= area.y1) y = area.y1 - 1;
	if (x == v->x && y == v->y) return;
	Rect old = marquee_rect(v);
	v->x = x;
	v->y = y;
	Rect now = marquee_rect(v), changed = {0};
	int toggle = e.mods & DESK_MOD_META;
	for (int k = 0; k < v->count; k++) {
		Item *i = v->items + k;
		int inside = !rect_empty(rect_isect(item_box(v, k), now));
		int want = toggle ? i->was ^ inside : i->was | inside;
		if (want != i->selected) {
			i->selected = want;
			changed = rect_union(changed, cell(v, k));
		}
	}
	draw_edges(v, old);
	if (!rect_empty(changed)) draw_region(v, changed);
	draw_edges(v, now);
}
static void marquee_end(View *v)
{
	Rect old = marquee_rect(v);
	v->marquee = 0;
	draw_edges(v, old);
	if (v->win && status_h(v)) draw_region(v, rect_make(0, v->win->s.h - status_h(v), v->win->s.w, status_h(v)));
}

/* ------------------------------------------------------- Recents */

static int below_or_at(const char *p, const char *dir) { return !strcmp(p, dir) || below(p, dir); }
/* ~/.recent holds aliases to recently opened documents and applications,
 * like System 7.5's Recent Documents and Recent Applications folders.
 * ~/.recent/.apps names the aliases that are applications. Apple Menu
 * Options sets how many of each to keep; the desktop shows them in the
 * Apple menu's Recent submenus (DESK_RECENT_ITEM). */
#define RECENTS 64
typedef struct { char leaf[256]; time_t when; long nsec; int app; } Recent;
static struct { char link[2][32][FIND_PATH]; int n[2]; uint16_t generation; } recent_menu;

static int recent_newest(const void *a, const void *b)
{
	const Recent *x = a, *y = b;
	if (x->when != y->when) return x->when < y->when ? 1 : -1;
	return x->nsec < y->nsec ? 1 : x->nsec > y->nsec ? -1 : strcmp(x->leaf, y->leaf);
}

/* The aliases in ~/.recent, newest first, each marked from .apps. */
static int recent_scan(Recent *list)
{
	char apps[4096] = "", path[FIND_PATH];
	if (!find_join(path, recents, ".apps")) {
		int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
		if (fd >= 0) {
			ssize_t n = read(fd, apps + 1, sizeof apps - 2);
			apps[0] = '\n';
			if (n > 0) apps[n + 1] = 0;
			close(fd);
		}
	}
	DIR *d = opendir(recents);
	int count = 0;
	struct dirent *e;
	while (d && count < RECENTS && (e = readdir(d))) {
		struct stat st;
		if (*e->d_name == '.' || strlen(e->d_name) >= sizeof list->leaf || find_join(path, recents, e->d_name) ||
		    lstat(path, &st) || !S_ISLNK(st.st_mode))
			continue;
		Recent *r = &list[count++];
		strcpy(r->leaf, e->d_name);
		r->when = st.st_mtime;
		r->nsec = st.st_mtim.tv_nsec;
		char line[260];
		snprintf(line, sizeof line, "\n%s\n", e->d_name);
		r->app = strstr(apps, line) != NULL;
	}
	if (d) closedir(d);
	qsort(list, count, sizeof *list, recent_newest);
	return count;
}

/* Keep the newest of each kind up to its limit, rewrite .apps and send
 * the lists to the desktop. */
static void recent_update(void)
{
	if (!*recents) return;
	Recent list[RECENTS];
	int count = recent_scan(list), kept[2] = {0, 0};
	char apps[4096], path[FIND_PATH];
	size_t used = 0;
	recent_menu.n[0] = recent_menu.n[1] = 0;
	recent_menu.generation++;
	for (int i = 0; i < count; i++) {
		Recent *r = &list[i];
		if (find_join(path, recents, r->leaf)) continue;
		if (kept[r->app] >= prefs_recent_limit(r->app)) {
			unlink(path);
			continue;
		}
		kept[r->app]++;
		if (r->app && used + strlen(r->leaf) + 2 < sizeof apps)
			used += snprintf(apps + used, sizeof apps - used, "%s\n", r->leaf);
		if (recent_menu.n[r->app] < 32)
			strcpy(recent_menu.link[r->app][recent_menu.n[r->app]++], path);
	}
	if (!find_join(path, recents, ".apps")) {
		char tmp[FIND_PATH];
		if (!find_join(tmp, recents, ".apps.new")) {
			int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
			if (fd >= 0) {
				int ok = write(fd, apps, used) == (ssize_t)used;
				close(fd);
				if (!ok || rename(tmp, path)) unlink(tmp);
			}
		}
	}
	if (!views->win) return;
	struct desk_recent_item m = {.h = {DESK_RECENT_ITEM, sizeof m, views->win->id},
				     .kind = DESK_RECENT_CLEAR, .generation = recent_menu.generation};
	send(conn.fd, &m, sizeof m, MSG_NOSIGNAL);
	for (int app = 1; app >= 0; app--)
		for (int i = 0; i < recent_menu.n[app]; i++) {
			m.kind = app ? DESK_RECENT_APP : DESK_RECENT_DOC;
			snprintf(m.name, sizeof m.name, "%s", base(recent_menu.link[app][i]));
			send(conn.fd, &m, sizeof m, MSG_NOSIGNAL);
		}
}

static void recent_add(const char *target, int app)
{
	if (!*recents || below_or_at(target, recents) || below_or_at(target, searches)) return;
	if (!prefs_recent_limit(app)) return;
	mkdir(recents, 0700);
	DIR *d = opendir(recents);
	if (!d) return;
	char link[FIND_PATH], to[FIND_PATH], leaf[300];
	struct dirent *e;
	int found = 0;
	while (!found && (e = readdir(d))) {
		struct stat st;
		if (*e->d_name == '.' || find_join(link, recents, e->d_name) || lstat(link, &st) || !S_ISLNK(st.st_mode))
			continue;
		ssize_t n = readlink(link, to, sizeof to - 1);
		if (n > 0) {
			to[n] = 0;
			if (!strcmp(to, target)) {
				/* Opened again: move it to the front. */
				struct timespec times[2] = {{0, UTIME_NOW}, {0, UTIME_NOW}};
				utimensat(AT_FDCWD, link, times, AT_SYMLINK_NOFOLLOW);
				snprintf(leaf, sizeof leaf, "%s", e->d_name);
				found = 1;
			}
		}
	}
	closedir(d);
	struct stat st;
	if (!found) {
		snprintf(leaf, sizeof leaf, "%s", base(target));
		if (find_join(link, recents, leaf) || (!lstat(link, &st) && find_free_name(recents, base(target), "alias", leaf)) ||
		    find_join(link, recents, leaf) || symlink(target, link))
			return;
	}
	/* Mark an application in .apps before recent_update() reads it. */
	char path[FIND_PATH];
	if (app && !find_join(path, recents, ".apps")) {
		int fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
		if (fd >= 0) {
			dprintf(fd, "%s\n", leaf);
			close(fd);
		}
	}
	recent_update();
}

/* Apple menu > Recent: open the alias as a Dock item is opened. */
static void recent_open(View *v, int32_t value)
{
	int app = value >> 8 & 1, i = value & 0xff;
	if ((uint16_t)(value >> 16) != recent_menu.generation || i >= recent_menu.n[app]) return;
	const char *path = recent_menu.link[app][i];
	Item item = {.shortcut = path};
	snprintf(item.name, sizeof item.name, "%s", base(path));
	if (lstat(path, &item.st) || stat(path, &item.st)) { message(v, "The item could not be found."); return; }
	mac_info(path, &item.st, &item.mac);
	open_item(v, &item);
	free(item.mac.icon);
}

/* ------------------------------------------------------- Search */

/* Find by name below a folder in a child process. Results are aliases in
 * ~/.search/NAME, which Finder shows as a list that fills in while the
 * search runs (the folder's mtime changes with each result). */
static int search_found;
static void search_walk(const char *dir, const char *query, const char *out, int depth, int *visited)
{
	if (depth > 12 || search_found >= 200 || ++*visited > 20000) return;
	DIR *d = opendir(dir);
	if (!d) return;
	struct dirent *e;
	while (search_found < 200 && (e = readdir(d))) {
		const char *name = e->d_name;
		char path[FIND_PATH];
		if (*name == '.' || !find_name_ok(name) || find_join(path, dir, name)) continue;
		if (below_or_at(path, searches) || below_or_at(path, recents) || below_or_at(path, trash) ||
		    !strncmp(path, "/proc", 5) || !strncmp(path, "/sys", 4) || !strncmp(path, "/dev", 4))
			continue;
		if (strcasestr(name, query)) {
			char leaf[300], link[FIND_PATH];
			struct stat st;
			snprintf(leaf, sizeof leaf, "%s", name);
			if (!find_join(link, out, leaf) && !lstat(link, &st))
				find_free_name(out, name, "alias", leaf);
			if (!find_join(link, out, leaf) && !symlink(path, link)) search_found++;
		}
		struct stat st;
		if (!lstat(path, &st) && S_ISDIR(st.st_mode)) search_walk(path, query, out, depth + 1, visited);
	}
	closedir(d);
}
static int search_fd = -1;
static char search_dir[FIND_PATH];
static void search_poll(void)
{
	char c;
	if (search_fd < 0 || read(search_fd, &c, 1) != 0) return;
	close(search_fd);
	search_fd = -1;
	for (View *v = views; v < views + WINDOWS; v++)
		if (v->win && !strcmp(v->path, search_dir)) {
			scan(v);
			draw(v);
		}
}
static void search_start(View *v, const char *query)
{
	if (!*query || strchr(query, '/') || !find_name_ok(query)) {
		message(v, "Enter part of a name to find.");
		return;
	}
	char out[FIND_PATH], from[FIND_PATH];
	snprintf(from, sizeof from, "%s", v == views || v->volume ? home : v->path);
	mkdir(searches, 0700);
	if (find_join(out, searches, query)) {
		failure(v);
		return;
	}
	/* Start each search with an empty results folder. */
	DIR *d = opendir(out);
	if (d) {
		struct dirent *e;
		while ((e = readdir(d))) {
			char link[FIND_PATH];
			struct stat st;
			if (!find_join(link, out, e->d_name) && !lstat(link, &st) && S_ISLNK(st.st_mode)) unlink(link);
		}
		closedir(d);
	} else if (mkdir(out, 0700)) {
		failure(v);
		return;
	}
	/* The child's exit closes the pipe, telling search_poll to rescan:
	 * directory times alone miss a search that ends within a second. */
	int fd[2];
	if (pipe(fd)) {
		failure(v);
		return;
	}
	pid_t pid = fork();
	if (pid < 0) {
		close(fd[0]);
		close(fd[1]);
		failure(v);
		return;
	}
	if (!pid) {
		close(conn.fd);
		close(fd[0]);
		int visited = 0;
		search_walk(from, query, out, 0, &visited);
		_exit(0);
	}
	close(fd[1]);
	if (search_fd >= 0) close(search_fd);
	search_fd = fd[0];
	fcntl(search_fd, F_SETFL, O_NONBLOCK);
	snprintf(search_dir, sizeof search_dir, "%s", out);
	View *to = v;
	if (browsing(v)) navigate(v, out, 0, 1);
	else if (locate_view(out, 0, 0, &to)) failure(v);
	if (to && to->win && !listing(to)) {
		to->mode = F_NAME;
		scan(to);
		draw(to);
	}
}

/* ---------------------------------------------------------- Quick Look */

static struct {
	View view;
	View *src;
	char path[FIND_PATH];
	uint8_t *lut;		/* 12-bit RGB to palette, filled on demand */
	uint8_t *known;
} look;

static int look_color(int r, int g, int b)
{
	if (!look.lut) {
		look.lut = malloc(4096);
		look.known = calloc(512, 1);
		if (!look.lut || !look.known) return palette_nearest(r, g, b);
	}
	int key = (r >> 4) << 8 | (g >> 4) << 4 | (b >> 4);
	if (!(look.known[key >> 3] & (1 << (key & 7)))) {
		look.lut[key] = palette_nearest((r & 0xf0) | 8, (g & 0xf0) | 8, (b & 0xf0) | 8);
		look.known[key >> 3] |= 1 << (key & 7);
	}
	return look.lut[key];
}
static void look_fit(int w, int h, Rect area, Rect *out)
{
	int aw = area.x1 - area.x0, ah = area.y1 - area.y0, dw = w, dh = h;
	if (dw > aw) { dh = dh * aw / dw; dw = aw; }
	if (dh > ah) { dw = dw * ah / dh; dh = ah; }
	if (dw < 1) dw = 1;
	if (dh < 1) dh = 1;
	*out = rect_make(area.x0 + (aw - dw) / 2, area.y0 + (ah - dh) / 2, dw, dh);
}
static int ppm_number(FILE *f)
{
	int c, n = 0;
	do {
		c = getc(f);
		if (c == '#') while (c != '\n' && c != EOF) c = getc(f);
	} while (c == ' ' || c == '\t' || c == '\r' || c == '\n');
	if (c < '0' || c > '9') return -1;
	while (c >= '0' && c <= '9') {
		if (n > 100000) return -1;
		n = n * 10 + c - '0';
		c = getc(f);
	}
	return n;
}
/* Binary PPM and PGM, streamed one source row at a time. */
static int look_ppm(Surface *s, FILE *f, Rect area)
{
	int kind = getc(f) == 'P' ? getc(f) : 0;
	if (kind != '6' && kind != '5') return 0;
	int w = ppm_number(f), h = ppm_number(f), max = ppm_number(f);
	if (w <= 0 || h <= 0 || max != 255) return 0;
	int bpp = kind == '6' ? 3 : 1;
	uint8_t *row = malloc((size_t)w * bpp);
	if (!row) return 0;
	Rect d;
	look_fit(w, h, area, &d);
	int have = -1;
	for (int y = d.y0; y < d.y1; y++) {
		int sy = (y - d.y0) * h / (d.y1 - d.y0);
		while (have < sy) {
			if (fread(row, bpp, w, f) != (size_t)w) { free(row); return 1; }
			have++;
		}
		uint8_t *dst = s->pix + y * s->stride;
		for (int x = d.x0; x < d.x1; x++) {
			const uint8_t *p = row + (size_t)((x - d.x0) * w / (d.x1 - d.x0)) * bpp;
			dst[x] = bpp == 3 ? look_color(p[0], p[1], p[2]) : look_color(p[0], p[0], p[0]);
		}
	}
	free(row);
	return 1;
}

/* GIF (87a and 89a): the first image, LZW-decoded into indices. */
typedef struct { FILE *f; int left, bits, nbits; } GifBits;
static int gif_code(GifBits *g, int size)
{
	while (g->nbits < size) {
		if (!g->left) {
			int n = getc(g->f);
			if (n <= 0) return -1;
			g->left = n;
		}
		int c = getc(g->f);
		if (c == EOF) return -1;
		g->left--;
		g->bits |= c << g->nbits;
		g->nbits += 8;
	}
	int code = g->bits & ((1 << size) - 1);
	g->bits >>= size;
	g->nbits -= size;
	return code;
}
static int look_gif(Surface *s, FILE *f, Rect area)
{
	uint8_t hdr[13], pal[768];
	if (fread(hdr, 1, 13, f) != 13 || memcmp(hdr, "GIF8", 4)) return 0;
	int colors = hdr[10] & 0x80 ? 2 << (hdr[10] & 7) : 0;
	if (colors && fread(pal, 3, colors, f) != (size_t)colors) return 0;
	int c;
	while ((c = getc(f)) == '!') {	/* skip extensions */
		getc(f);
		int n;
		while ((n = getc(f)) > 0) fseek(f, n, SEEK_CUR);
	}
	if (c != ',') return 0;
	uint8_t id[9];
	if (fread(id, 1, 9, f) != 9) return 0;
	int w = id[4] | id[5] << 8, h = id[6] | id[7] << 8, interlaced = id[8] & 0x40;
	if (id[8] & 0x80) {
		colors = 2 << (id[8] & 7);
		if (fread(pal, 3, colors, f) != (size_t)colors) return 0;
	}
	if (!colors || w <= 0 || h <= 0 || (long)w * h > 1024L * 768) return 0;
	int min = getc(f);
	if (min < 2 || min > 8) return 0;
	uint8_t *pix = calloc((size_t)w * h, 1);
	uint16_t *prefix = malloc(4096 * sizeof *prefix);
	uint8_t *suffix = malloc(4096), *stack = malloc(4097);
	if (!pix || !prefix || !suffix || !stack) goto out;
	GifBits g = {f, 0, 0, 0};
	int clear = 1 << min, end = clear + 1, next = clear + 2, size = min + 1, old = -1, first = 0;
	long at = 0, total = (long)w * h;
	for (int k = 0; k < clear; k++) { prefix[k] = 0xffff; suffix[k] = k; }
	while (at < total) {
		int code = gif_code(&g, size);
		if (code < 0 || code == end) break;
		if (code == clear) { next = clear + 2; size = min + 1; old = -1; continue; }
		int in = code, sp = 0;
		if (old < 0) {
			if (code >= clear) break;
			pix[at++] = first = code;
			old = code;
			continue;
		}
		if (code >= next) {
			if (code > next) break;
			stack[sp++] = first;
			code = old;
		}
		while (code >= clear && sp < 4096) {
			stack[sp++] = suffix[code];
			code = prefix[code];
		}
		stack[sp++] = first = suffix[code];
		while (sp && at < total) pix[at++] = stack[--sp];
		if (next < 4096) {
			prefix[next] = old;
			suffix[next] = first;
			next++;
			if (next == 1 << size && size < 12) size++;
		}
		old = in;
	}
	/* Interlaced rows arrive in passes of 8, 8, 4 and 2. */
	int *rows = interlaced ? malloc(h * sizeof *rows) : NULL;
	if (rows) {
		int k = 0;
		static const int start[] = {0, 4, 2, 1}, step[] = {8, 8, 4, 2};
		for (int p = 0; p < 4; p++)
			for (int y = start[p]; y < h; y += step[p]) rows[y] = k++;
	}
	uint8_t map[256];
	for (int k = 0; k < colors; k++) map[k] = look_color(pal[3 * k], pal[3 * k + 1], pal[3 * k + 2]);
	Rect d;
	look_fit(w, h, area, &d);
	for (int y = d.y0; y < d.y1; y++) {
		int sy = (y - d.y0) * h / (d.y1 - d.y0);
		if (rows) sy = rows[sy];
		const uint8_t *src = pix + (size_t)sy * w;
		uint8_t *dst = s->pix + y * s->stride;
		for (int x = d.x0; x < d.x1; x++) dst[x] = map[src[(x - d.x0) * w / (d.x1 - d.x0)] % colors];
	}
	free(rows);
out:
	free(pix);
	free(prefix);
	free(suffix);
	free(stack);
	return 1;
}
/* Plain text: the first lines that fit, tabs as spaces. */
static int look_text(Surface *s, FILE *f, Rect area, int force)
{
	char buf[4096];
	size_t n = fread(buf, 1, sizeof buf - 1, f);
	buf[n] = 0;
	if (!force) {
		size_t odd = 0;
		for (size_t k = 0; k < n; k++)
			if (!buf[k]) return 0;
			else if ((unsigned char)buf[k] < 32 && !strchr("\t\r\n\f", buf[k])) odd++;
		if (odd * 20 > n) return 0;
	}
	gfx_set_clip(s, area);
	int y = area.y0 + 12;
	char line[256];
	size_t used = 0;
	for (size_t k = 0; k <= n && y < area.y1 + 12; k++) {
		char c = k < n ? buf[k] : '\n';
		if (c == '\r' && k + 1 < n && buf[k + 1] == '\n') continue;
		if (c == '\n' || c == '\r' || used >= sizeof line - 5) {
			line[used] = 0;
			gfx_text(s, area.x0, y, line, C_BLACK, 0);
			y += 14;
			used = 0;
			continue;
		}
		if (c == '\t') {
			do line[used++] = ' '; while (used % 4 && used < sizeof line - 5);
		} else line[used++] = (unsigned char)c < 32 ? ' ' : c;
	}
	gfx_set_clip(s, rect_make(0, 0, s->w, s->h));
	return 1;
}
static void look_info(Surface *s, View *v, Item *i, Rect area)
{
	/* A large icon (32x32 drawn twice the size) and what Get Info knows. */
	uint8_t tile[32 * 32];
	Surface t;
	memset(tile, C_WHITE, sizeof tile);
	surface_init(&t, tile, 32, 32, 32);
	icon_at(&t, i, 0, 0, 0, 0);
	int cx = (area.x0 + area.x1) / 2, top = area.y0 + 20;
	for (int y = 0; y < 64; y++)
		for (int x = 0; x < 64; x++) {
			int px = cx - 32 + x, py = top + y;
			if (rect_contains(s->clip, px, py)) s->pix[py * s->stride + px] = tile[(y / 2) * 32 + x / 2];
		}
	char text[300], name[256], label[256], size[32];
	const char *shown = display_name(i, label);
	fit(name, shown, area.x1 - area.x0 - 20);
	gfx_text(s, cx - gfx_text_width(name, 1) / 2, top + 84, name, C_BLACK, 1);
	if (S_ISDIR(i->st.st_mode)) snprintf(text, sizeof text, "%s", kind(i));
	else {
		human(size, sizeof size, (unsigned long long)i->st.st_size + i->mac.size);
		snprintf(text, sizeof text, "%s, %s", kind(i), size);
	}
	gfx_text(s, cx - gfx_text_width(text, 0) / 2, top + 102, text, C_GRAY5, 0);
	strftime(size, sizeof size, "%d %b %Y, %H:%M", localtime(&i->st.st_mtime));
	snprintf(text, sizeof text, "Modified %s", size);
	gfx_text(s, cx - gfx_text_width(text, 0) / 2, top + 118, text, C_GRAY5, 0);
	(void)v;
}
static void look_draw(void)
{
	View *v = look.src;
	Item *i = v && v->win ? selected(v) : NULL;
	Surface *s = &look.view.win->s;
	Rect all = rect_make(0, 0, s->w, s->h), area = rect_inset(all, 8);
	gfx_set_clip(s, all);
	gfx_fill(s, all, C_WHITE);
	if (i && !path_of(v, i, look.path)) {
		char title[256], label[256];
		snprintf(title, sizeof title, "%s", display_name(i, label));
		desk_set_title(look.view.win, title);
		int done = 0;
		struct stat st;
		if (S_ISREG(i->st.st_mode) && !stat(look.path, &st) && S_ISREG(st.st_mode)) {
			FILE *f = fopen(look.path, "rb");
			if (f) {
				done = look_ppm(s, f, area);
				if (!done) { rewind(f); done = look_gif(s, f, area); }
				if (!done) {
					rewind(f);
					done = look_text(s, f, area, !memcmp(i->mac.type, "TEXT", 4));
				}
				fclose(f);
			}
		}
		if (!done) look_info(s, v, i, area);
	} else gfx_text(s, 20, 30, "Nothing selected.", C_GRAY5, 0);
	desk_damage(look.view.win, all);
}
static void look_close(void)
{
	if (look.view.win) close_view(&look.view);
	look.src = NULL;
}
static void look_open(View *v)
{
	if (look.view.win) {
		look_close();
		return;
	}
	if (!selected(v)) return;
	int w = conn.screen_w - 120, h = conn.screen_h - 140;
	if (w > 520) w = 520;
	if (h > 380) h = 380;
	look.view.win = desk_window(&conn, w, h, -1, -1, "Quick Look", 0);
	if (!look.view.win) return;
	look.src = v;
	look_draw();
}
/* The selection moved in the source window: show the new item. */
static void look_follow(View *v)
{
	if (look.view.win && look.src == v) look_draw();
}
static int look_event(struct desk_event e)
{
	if (!look.view.win || e.h.win != look.view.win->id) return 0;
	if (e.kind == DESK_EV_CLOSE) look_close();
	else if (e.kind == DESK_EV_KEY && e.value) {
		int meta = e.mods & DESK_MOD_META;
		if (e.code == KEY_ESC || (e.code == KEY_SPACE && !meta) || (meta && (e.code == KEY_W || e.code == KEY_Y)))
			look_close();
		else if (look.src && look.src->win &&
		         (e.code == KEY_UP || e.code == KEY_DOWN || e.code == KEY_LEFT || e.code == KEY_RIGHT)) {
			/* Arrows step through the source window's items. */
			View *v = look.src;
			Item *i = selected(v);
			int c = v == views ? 1 : columns(v);
			int n = i ? (int)(i - v->items) + (e.code == KEY_UP ? -c : e.code == KEY_DOWN ? c :
			                                   e.code == KEY_LEFT ? -1 : 1) : 0;
			Rect dirty;
			if (n >= 0 && n < v->count) {
				choose(v, n, &dirty);
				if (!rect_empty(dirty)) draw_region(v, dirty);
			}
		}
	}
	return 1;
}

/* --------------------------------------------- Preferences and Help */

static View prefs_win, help_win;
static UiState prefs_ui;
enum { P_TOOLBAR = 1, P_STATUS, P_SIDEBAR, P_SPATIAL, P_FOLDERS };
static void prefs_controls(UiControl *c)
{
	static const char *labels[] = {"Show the toolbar in new windows", "Show the status bar in new windows",
	                               "Show the sidebar in new windows", "Open folders in the same window",
	                               "Keep folders on top when sorting"};
	int values[] = {prefs.toolbar, prefs.status, prefs.sidebar, !prefs.spatial, prefs.folders_first};
	for (int k = 0; k < 5; k++)
		c[k] = (UiControl){.id = k + 1, .kind = UI_CHECK, .r = rect_make(16, 34 + 24 * k, 300, 18),
		                   .label = labels[k], .value = values[k]};
}
static void prefs_draw(void)
{
	Surface *s = &prefs_win.win->s;
	gfx_set_clip(s, rect_make(0, 0, s->w, s->h));
	gfx_fill(s, s->clip, C_WHITE);
	gfx_text(s, 16, 22, "Finder Preferences", C_BLACK, 1);
	UiControl c[5];
	prefs_controls(c);
	ui_draw(s, &prefs_ui, c, 5);
	gfx_text(s, 16, 168, "Otherwise each folder opens a new", C_GRAY5, 0);
	gfx_text(s, 16, 184, "window, as in System 7.", C_GRAY5, 0);
	desk_damage(prefs_win.win, s->clip);
}
static void prefs_open(void)
{
	if (prefs_win.win) { request(&prefs_win, DESK_SELECT); return; }
	prefs_ui = (UiState){0};
	prefs_win.win = desk_window(&conn, 332, 200, -1, -1, "Finder Preferences", 0);
	if (prefs_win.win) prefs_draw();
}
static int prefs_event(struct desk_event e)
{
	if (!prefs_win.win || e.h.win != prefs_win.win->id) return 0;
	UiControl c[5];
	prefs_controls(c);
	int hit = ui_event(&prefs_ui, c, 5, rect_make(0, 0, 332, 200), &e);
	if (hit > 0) {
		int value = prefs_ui.value;
		if (hit == P_TOOLBAR) prefs.toolbar = value;
		else if (hit == P_STATUS) prefs.status = value;
		else if (hit == P_SIDEBAR) prefs.sidebar = value;
		else if (hit == P_SPATIAL) prefs.spatial = !value;
		else if (hit == P_FOLDERS) {
			prefs.folders_first = value;
			for (View *v = views + 1; v < views + WINDOWS; v++)
				if (v->win) { scan(v); draw(v); }
		}
		prefs_save();
		prefs_draw();
	} else if (e.kind == DESK_EV_CLOSE ||
	           (!hit && e.kind == DESK_EV_KEY && e.value &&
	            (e.code == KEY_ESC || (e.code == KEY_W && (e.mods & DESK_MOD_META)))))
		close_view(&prefs_win);
	else if (hit) prefs_draw();
	return 1;
}

static const char *const help_lines[][2] = {
	{"Cmd-N", "New Finder window"},	{"Cmd-Shift-N", "New folder"},
	{"Cmd-Opt-N", "New folder with selection"}, {"Cmd-O", "Open"},
	{"Cmd-Up", "Enclosing folder"},	{"Cmd-[", "Back"},
	{"Cmd-]", "Forward"},		{"Cmd-W", "Close window"},
	{"Cmd-Opt-W", "Close all windows"}, {"Space", "Quick Look"},
	{"Cmd-I", "Get Info"},		{"Return", "Rename"},
	{"Cmd-D", "Duplicate"},		{"Cmd-L", "Make Alias"},
	{"Cmd-R", "Show Original"},	{"Cmd-Delete", "Move to Trash"},
	{"Cmd-Shift-Delete", "Empty Trash"}, {"Cmd-Z", "Undo"},
	{"Cmd-C", "Copy"},		{"Cmd-V", "Paste"},
	{"Cmd-Opt-V", "Move copied items here"}, {"Cmd-A", "Select All"},
	{"Cmd-F", "Find"},		{"Cmd-E", "Eject"},
	{"Cmd-1", "View as Icons"},	{"Cmd-2", "View as List"},
	{"Cmd-J", "View Options"},	{"Cmd-Opt-T", "Toolbar"},
	{"Cmd-Opt-S", "Sidebar"},	{"Cmd-/", "Status bar"},
	{"Cmd-Opt-P", "Path bar"},	{"Cmd-Shift-.", "Hidden files"},
	{"Cmd-Shift-F", "Recents"},	{"Cmd-Shift-H", "Home"},
	{"Cmd-Shift-G", "Go to Folder"}, {"Right, Left", "Open, close list folder"},
	{"Tab, letters", "Select by name"}, {"Cmd-,", "Finder Preferences"},
};
#define HELP_LINES (int)(sizeof help_lines / sizeof help_lines[0])
#define HELP_KEY_W 136
/* The ROM's Chicago has the Command symbol (character 17). */
static void help_key(char *out, const char *key)
{
	if (!gfx_rom_fonts() || strncmp(key, "Cmd-", 4)) {
		snprintf(out, 64, "%s", key);
		return;
	}
	snprintf(out, 64, "\021%s", key + 4);
}
static void help_draw(void)
{
	Surface *s = &help_win.win->s;
	gfx_set_clip(s, rect_make(0, 0, s->w, s->h));
	gfx_fill(s, s->clip, C_WHITE);
	int cols = s->w >= 560 ? 2 : 1, per = (HELP_LINES + cols - 1) / cols, cw = s->w / cols;
	for (int k = 0; k < HELP_LINES; k++) {
		int x = 12 + (k / per) * cw, y = 20 + (k % per) * 15;
		char name[256], keys[64];
		help_key(keys, help_lines[k][0]);
		gfx_text(s, x, y, keys, C_BLACK, 1);
		fit(name, help_lines[k][1], cw - HELP_KEY_W - 16);
		gfx_text(s, x + HELP_KEY_W, y, name, C_BLACK, 0);
	}
	desk_damage(help_win.win, s->clip);
}
static void help_open(void)
{
	if (help_win.win) { request(&help_win, DESK_SELECT); return; }
	int cols = conn.screen_w >= 600 ? 2 : 1;
	int w = cols == 2 ? 600 : conn.screen_w - 20, h = 14 + ((HELP_LINES + cols - 1) / cols) * 15;
	if (w > conn.screen_w - 20) w = conn.screen_w - 20;
	if (h > conn.screen_h - 60) h = conn.screen_h - 60;
	help_win.win = desk_window(&conn, w, h, -1, -1, "Finder Keyboard Shortcuts", 0);
	if (help_win.win) help_draw();
}
static int help_event(struct desk_event e)
{
	if (!help_win.win || e.h.win != help_win.win->id) return 0;
	if (e.kind == DESK_EV_CLOSE ||
	    (e.kind == DESK_EV_KEY && e.value &&
	     (e.code == KEY_ESC || e.code == KEY_ENTER || (e.code == KEY_W && (e.mods & DESK_MOD_META)))))
		close_view(&help_win);
	return 1;
}

/* ----------------------------------------------------------- commands */

static void eject(View *v, Item *i)
{
	char p[FIND_PATH];
	if (!i || !i->badge || i->badge == B_COMPUTER || i->badge == B_NETWORK || path_of(v, i, p)) {
		message(v, "Select a disk or server volume to eject.");
		return;
	}
	if (!strcmp(p, MAC_VOLUME)) {
		message(v, "Classic Mac HD belongs to MacBox and cannot be ejected.");
		return;
	}
#ifdef __linux__
	if (!umount2(p, UMOUNT_NOFOLLOW)) {
		refresh();
		return;
	}
#else
	errno = ENOSYS;
#endif
	if (i->badge == B_SERVER) network_show(F_NETWORK);
	else failure(v);
}
static void show_original(View *v, Item *i)
{
	char p[FIND_PATH];
	if (!i || !S_ISLNK(i->st.st_mode) || path_of(v, i, p)) {
		message(v, "Select an alias first.");
		return;
	}
	char *target = realpath(p, NULL);
	if (!target) {
		message(v, "The original item could not be found.");
		return;
	}
	char dir[FIND_PATH], leaf[256];
	snprintf(dir, sizeof dir, "%s", target);
	char *slash = strrchr(dir, '/');
	snprintf(leaf, sizeof leaf, "%s", slash + 1);
	if (slash == dir) dir[1] = 0;
	else *slash = 0;
	free(target);
	View *to = NULL;
	if (browsing(v)) {
		if (navigate(v, dir, 0, 1)) { failure(v); return; }
		to = v;
	} else if (locate_view(dir, 0, 0, &to)) {
		failure(v);
		return;
	}
	select_named(to, leaf);
}

static void toggle_bar(View *v, int *field, int *pref)
{
	if (v == views) return;
	*field = !*field;
	*pref = *field;
	prefs_save();
	v->scroll = 0;
}

static int modern_action(View *v, int cmd)
{
	Item *i = selected(v);
	switch (cmd) {
	case F_NEW_WINDOW:
		new_window = 1;
		if (location(home, 0, 0)) failure(v);
		new_window = 0;
		return 1;
	case F_LOOK:
		look_open(v);
		return 1;
	case F_BACK:
	case F_FORWARD:
		history_step(v, cmd == F_BACK ? -1 : 1);
		return 1;
	case F_COLUMNS:	/* reserved for a column view */
		return 1;
	case F_EJECT:
		eject(v, i);
		return 1;
	case F_ORIGINAL:
		show_original(v, i);
		return 1;
	case F_STATUS:
		toggle_bar(v, &v->status, &prefs.status);
		return 1;
	case F_TOOLBAR:
		toggle_bar(v, &v->toolbar, &prefs.toolbar);
		return 1;
	case F_SIDEBAR:
		toggle_bar(v, &v->sidebar, &prefs.sidebar);
		return 1;
	case F_PREFS:
		prefs_open();
		return 1;
	case F_HELP:
		help_open();
		return 1;
	case F_RECENTS:
		mkdir(recents, 0700);
		if (go_to(v, recents, 0)) failure(v);
		return 1;
	case F_EMPTY_NOW:
		if (find_empty(is_bin(v->path) ? v->path : trash)) failure(v);
		refresh();
		return 1;
	case F_UNDO:
		if (!find_undo_label()) return 1;
		if (find_undo_run(trash)) failure(v);
		refresh();
		return 1;
	}
	return 0;
}

/* Toolbar, sidebar, list column titles and status bar. 1 if handled. */
static int furniture_click(View *v, struct desk_event e, int x, int y, Rect *dirty)
{
	Surface *s = &v->win->s;
	int popup = e.code == 1 || (e.mods & DESK_MOD_CTRL);
	Rect all = rect_make(0, 0, s->w, s->h);
	if (y < toolbar_h(v)) {
		*dirty = (Rect){0};
		if (popup) return 1;
		switch (tb_hit(v, x, y)) {
		case TB_BACK: action(v, F_BACK); break;
		case TB_FORWARD: action(v, F_FORWARD); break;
		case TB_ICONS: action(v, F_ICONS); break;
		case TB_LIST: if (!listing(v)) action(v, F_NAME); break;
		case TB_SEARCH: action(v, F_FIND); break;
		case TB_ACTION: {
			/* The Action menu is the shortcut menu for the selection. */
			Item *i = selected(v);
			struct desk_event press = e;
			press.code = 1;
			finder_context(v, press, i ? (int)(i - v->items) : -1);
			return 1;
		}
		default: return 1;
		}
		if (v->win) *dirty = all;
		return 1;
	}
	if (left(v) && x < left(v) && y < bottom(v)) {
		*dirty = (Rect){0};
		int row = side_hit(v, x, y);
		if (row < 0 || popup) return 1;
		int cmd = side_rows[row].cmd;
		if (cmd == F_NETWORK) {
			network_show(F_NETWORK);
			return 1;
		}
		const char *p = side_path(cmd);
		struct stat st;
		if (cmd == F_CLASSIC && (stat(MAC_VOLUME, &st) || !mac_volume(st.st_dev))) {
			errno = ENODEV;
			failure(v);
		} else if (p && navigate(v, p, cmd == F_HD, 1)) failure(v);
		if (v->win) *dirty = all;
		return 1;
	}
	if (status_h(v) && y >= s->h - status_h(v)) {
		*dirty = (Rect){0};
		return 1;
	}
	if (listing(v) && y >= info_bottom(v) && y < heading(v) && x < s->w - 16) {
		*dirty = (Rect){0};
		if (popup) return 1;
		Cols c = list_cols(v);
		int sort = c.date >= 0 && x >= c.date - 4 ? F_DATE
		         : c.kind >= 0 && x >= c.kind - 4 ? (v->mode == F_LABEL ? F_LABEL : F_KIND)
		         : c.size >= 0 && x >= c.size - 4 ? F_SIZE : F_NAME;
		sort_pick = 1;
		action(v, sort);
		sort_pick = 0;
		*dirty = all;
		return 1;
	}
	return 0;
}
