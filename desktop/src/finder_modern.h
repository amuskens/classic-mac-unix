/* Included by finder.c. Modern Finder commands: selection rectangle, list
 * disclosure, Quick Look, Recents, Eject, Show Original, Finder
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

/* ---------------------------------------------------------- Quick Look */

static struct {
	View view;
	View *src;
	char path[FIND_PATH];
} look;

/*
 * Pictures (and whatever else Preview shows) are drawn by Preview's code
 * in a child process: the file is untrusted and a large one takes a 68030
 * seconds. The child sends a status byte and then the pixels of the
 * area. Until they arrive the window shows the item's icon and details.
 */
static struct {
	pid_t pid;
	int fd, w, h;
	size_t got;
	uint8_t *buf;
} look_job = { .fd = -1 };

static void look_job_stop(void)
{
	if (look_job.fd >= 0) {
		close(look_job.fd);
		desk_extra_fd[2] = look_job.fd = -1;
		/* SIGCHLD is ignored: nothing to wait for. */
		if (look_job.pid > 0) kill(look_job.pid, SIGKILL);
	}
	look_job.pid = 0;
	free(look_job.buf);
	look_job.buf = NULL;
	look_job.got = 0;
}

static void look_job_start(const char *path, const char *type, int w, int h)
{
	look_job_stop();
	int fd[2];
	if (w < 1 || h < 1 || !(look_job.buf = malloc((size_t)w * h + 1))) return;
	if (pipe2(fd, O_CLOEXEC)) { look_job_stop(); return; }
	pid_t pid = fork();
	if (pid < 0) {
		close(fd[0]);
		close(fd[1]);
		look_job_stop();
		return;
	}
	if (!pid) {
		close(fd[0]);
		close(conn.fd);
		signal(SIGALRM, SIG_DFL);
		signal(SIGPIPE, SIG_DFL);
		alarm(120);	/* a file made to take forever */
		if (nice(5)) {}
		uint8_t *pix = look_job.buf;
		Surface s;
		surface_init(&s, pix + 1, w, h, w);
		gfx_fill(&s, s.clip, C_WHITE);
		pix[0] = preview_render(path, type, &s, s.clip) > 0;
		size_t n = pix[0] ? (size_t)w * h + 1 : 1, at = 0;
		while (at < n) {
			ssize_t k = write(fd[1], pix + at, n - at);
			if (k <= 0) break;
			at += k;
		}
		_exit(0);
	}
	close(fd[1]);
	fcntl(fd[0], F_SETFL, O_NONBLOCK);
	look_job.pid = pid;
	look_job.fd = fd[0];
	look_job.w = w;
	look_job.h = h;
	desk_extra_fd[2] = fd[0];
}

/* Called whenever the event loop wakes: take what the child has sent. */
static void look_work(void)
{
	if (look_job.fd < 0) return;
	size_t want = (size_t)look_job.w * look_job.h + 1;
	while (look_job.got < want) {
		ssize_t k = read(look_job.fd, look_job.buf + look_job.got, want - look_job.got);
		if (k > 0) look_job.got += k;
		else if (k < 0 && (errno == EAGAIN || errno == EINTR)) return;
		else break;
	}
	Surface *s = look.view.win ? &look.view.win->s : NULL;
	if (s && look_job.got == want && look_job.buf[0] && s->w == look_job.w + 16 && s->h == look_job.h + 16) {
		Rect all = rect_make(0, 0, s->w, s->h);
		gfx_set_clip(s, all);
		gfx_fill(s, all, C_WHITE);
		gfx_blit(s, 8, 8, look_job.buf + 1, look_job.w, look_job.w, look_job.h, NULL);
		desk_damage(look.view.win, all);
	}
	look_job.pid = 0;	/* it has finished: do not signal a stranger */
	look_job_stop();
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
	look_job_stop();
	gfx_set_clip(s, all);
	gfx_fill(s, all, C_WHITE);
	if (i && !path_of(v, i, look.path)) {
		char title[256], label[256];
		snprintf(title, sizeof title, "%s", display_name(i, label));
		desk_set_title(look.view.win, title);
		int done = 0;
		struct stat st;
		if (S_ISREG(i->st.st_mode) && !stat(look.path, &st) && S_ISREG(st.st_mode)) {
			if (preview_file_kind(look.path, i->mac.type)) {
				/* The details now, the picture when the child has it. */
				look_info(s, v, i, area);
				desk_damage(look.view.win, all);
				look_job_start(look.path, i->mac.type, area.x1 - area.x0, area.y1 - area.y0);
				return;
			}
			FILE *f = fopen(look.path, "rb");
			if (f) {
				done = look_text(s, f, area, !memcmp(i->mac.type, "TEXT", 4));
				fclose(f);
			}
		}
		if (!done) look_info(s, v, i, area);
	} else gfx_text(s, 20, 30, "Nothing selected.", C_GRAY5, 0);
	desk_damage(look.view.win, all);
}
static void look_close(void)
{
	look_job_stop();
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
		else if ((e.code == KEY_UP || e.code == KEY_DOWN || e.code == KEY_LEFT || e.code == KEY_RIGHT) &&
		         search_look_step(look.src, e.code)) {
			/* the search window steps through its results */
		} else if (look.src && look.src->win &&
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
