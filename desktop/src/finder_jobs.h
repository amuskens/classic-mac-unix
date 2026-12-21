/* Included by finder.c. Name conflicts (Replace, Keep Both, Skip, Stop)
 * and copies that run in a child process with a progress window, so
 * Finder keeps answering while a large folder copies. */
#include <sys/wait.h>

enum { HOW_NONE, HOW_REPLACE, HOW_KEEP, HOW_SKIP, HOW_ASK };
static struct {
	int active, ready, clip, cmd, x, y, at, all;
	char dir[FIND_PATH];
	signed char *how;	/* per item (or per clipboard file) */
	int n;
	View *v;
} pend;
static void apply_at(View *v, int cmd, const char *dir, int x, int y);
static int run_selection(View *v, int cmd, const char *dir, char *created, const signed char *how);
static const char *file_clip_path(int k);
static int file_clip_count(void);
static void total_clip(long long *bytes, int *items);
static void clip_resume(View *v);
static int clip_transfer(const signed char *how, const char *dir);

static int asks_left(void)
{
	int n = 0;
	for (int k = 0; k < pend.n; k++) n += pend.how[k] == HOW_ASK;
	return n;
}
static void pend_clear(void)
{
	free(pend.how);
	pend.how = NULL;
	pend.active = pend.ready = pend.clip = pend.all = 0;
	pend.v = NULL;
}
static const char *pend_name(int k);

static void conflict_next(View *v)
{
	for (int k = 0; k < pend.n; k++)
		if (pend.how[k] == HOW_ASK) {
			pend.at = k;
			v->dialog = D_CONFLICT;
			free_open_with(v);
			int left = asks_left();
			snprintf(v->prompt, sizeof v->prompt, "\"%s\" already exists here.\nReplace it with the one you are %s?%s",
			         pend_name(k), pend.cmd == F_PASTE ? "copying" : "moving",
			         left > 1 ? "" : "");
			draw(v);
			return;
		}
	/* Every conflict has an answer: do the work. */
	v->dialog = 0;
	pend.ready = 1;
	if (pend.clip) clip_resume(v);
	else apply_at(v, pend.cmd, pend.dir, pend.x, pend.y);
	if (pend.ready) pend_clear();	/* the resumed call did not take it */
	if (v->win) draw(v);
}
static void conflict_choose(View *v, int how)
{
	if (!how) {	/* Stop */
		pend_clear();
		v->dialog = 0;
		draw(v);
		return;
	}
	if (pend.all) {
		for (int k = 0; k < pend.n; k++)
			if (pend.how[k] == HOW_ASK) pend.how[k] = how;
	} else pend.how[pend.at] = how;
	conflict_next(v);
}
/* Buttons, relative to the dialog panel. */
static const struct { int x, w, how; const char *label; } conflict_buttons[] = {
	{15, 58, HOW_NONE, "Stop"}, {79, 58, HOW_SKIP, "Skip"},
	{143, 92, HOW_KEEP, "Keep Both"}, {241, 100, HOW_REPLACE, "Replace"},
};
static void draw_conflict(View *v, Surface *s, Rect r)
{
	(void)v;
	if (asks_left() > 1) {
		gfx_toggle(s, r.x0 + 15, r.y0 + 62, 0, pend.all, 0, C_BLACK);
		gfx_text(s, r.x0 + 35, r.y0 + 75, "Apply to all", C_BLACK, 0);
	}
	for (int k = 0; k < 4; k++)
		gfx_button(s, rect_make(r.x0 + conflict_buttons[k].x, r.y0 + 90, conflict_buttons[k].w, 22),
		           conflict_buttons[k].label, conflict_buttons[k].how == HOW_KEEP ? BUTTON_DEFAULT : 0);
}
static void conflict_click(View *v, int x, int y)
{
	if (y >= 60 && y < 82 && x >= 15 && x < 130 && asks_left() > 1) {
		pend.all = !pend.all;
		draw(v);
		return;
	}
	if (y < 90 || y >= 112) return;
	for (int k = 0; k < 4; k++)
		if (x >= conflict_buttons[k].x && x < conflict_buttons[k].x + conflict_buttons[k].w) {
			conflict_choose(v, conflict_buttons[k].how);
			return;
		}
}
static void conflict_key(View *v, struct desk_event e)
{
	if (e.code == KEY_ESC || (e.code == KEY_DOT && (e.mods & DESK_MOD_META))) conflict_choose(v, HOW_NONE);
	else if (e.code == KEY_ENTER) conflict_choose(v, HOW_KEEP);
	else if (e.code == KEY_R && !e.mods) conflict_choose(v, HOW_REPLACE);
	else if (e.code == KEY_S && !e.mods) conflict_choose(v, HOW_SKIP);
	else if (e.code == KEY_A && !e.mods && asks_left() > 1) {
		pend.all = !pend.all;
		draw(v);
	}
}

/* Selection drops and pastes: ask about each name that already exists,
 * except where Finder makes an alias instead (Applications, Desktop). */
static const char *pend_name(int k)
{
	if (pend.clip) return base(file_clip_path(k));
	return pend.v && k < pend.v->count ? pend.v->items[k].name : "";
}
static int conflicts_begin(View *v, int cmd, const char *dir, int x, int y)
{
	signed char *how = calloc(v->count ? v->count : 1, 1);
	if (!how) return 0;
	int asks = 0, keep = 0;
	for (int k = 0; k < v->count; k++) {
		Item *i = v->items + k;
		char src[FIND_PATH], dst[FIND_PATH];
		struct stat st;
		if (!i->selected || path_of(v, i, src) || find_join(dst, dir, i->name)) continue;
		if (S_ISREG(i->st.st_mode) && application(src, &i->mac) && (!strcmp(dir, APPS) || x >= 0)) continue;
		if (lstat(dst, &st)) continue;
		if (!strcmp(src, dst)) {
			if (cmd == F_PASTE) {	/* Option-drag within a folder copies beside it */
				how[k] = HOW_KEEP;
				keep++;
			}
			continue;
		}
		how[k] = HOW_ASK;
		asks++;
	}
	if (!asks && !keep) {
		free(how);
		return 0;
	}
	if (!asks) {
		/* No questions: run now with the free names. */
		pend_clear();
		pend.how = how;
		pend.n = v->count;
		pend.ready = pend.active = 1;
		apply_at(v, cmd, dir, x, y);
		pend_clear();
		return 1;
	}
	pend_clear();
	pend.how = how;
	pend.n = v->count;
	pend.active = 1;
	pend.cmd = cmd;
	pend.x = x;
	pend.y = y;
	pend.v = v;
	snprintf(pend.dir, sizeof pend.dir, "%s", dir);
	conflict_next(v);
	return 1;
}
/* Replace moves the existing item to the Trash, so it can be put back. */
static int replace_existing(View *v, Item *i, const char *dir)
{
	char src[FIND_PATH], dst[FIND_PATH], bin[FIND_PATH];
	if (path_of(v, i, src) || find_join(dst, dir, i->name)) return -1;
	size_t n = strlen(dst);
	if (!strncmp(src, dst, n) && src[n] == '/') {
		errno = EINVAL;	/* replacing the folder that holds the item */
		return -1;
	}
	if (trash_for(dst, bin) || find_trash(dst, bin)) return -1;
	record(FIND_UNDO_TRASH, dst, find_trashed);
	return 0;
}

/* ------------------------------------------------------------- jobs */

/* A copy is big past 1 MB or 50 items. Stop counting at the threshold. */
static int measure(const char *path, long long *bytes, int *items, int depth)
{
	struct stat st;
	if (lstat(path, &st)) return 0;
	(*items)++;
	if (S_ISREG(st.st_mode)) *bytes += st.st_size;
	if (*bytes > 1024 * 1024 || *items > 50) return 1;
	if (!S_ISDIR(st.st_mode) || depth > 16) return 0;
	DIR *d = opendir(path);
	if (!d) return 0;
	struct dirent *e;
	int big = 0;
	while (!big && (e = readdir(d))) {
		char p[FIND_PATH];
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || find_join(p, path, e->d_name)) continue;
		big = measure(p, bytes, items, depth + 1);
	}
	closedir(d);
	return big;
}
static void total(const char *path, long long *bytes, int *items, int depth)
{
	struct stat st;
	if (lstat(path, &st)) return;
	(*items)++;
	if (S_ISREG(st.st_mode)) *bytes += st.st_size;
	if (!S_ISDIR(st.st_mode) || depth > 32) return;
	DIR *d = opendir(path);
	if (!d) return;
	struct dirent *e;
	while ((e = readdir(d))) {
		char p[FIND_PATH];
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..") || find_join(p, path, e->d_name)) continue;
		total(p, bytes, items, depth + 1);
	}
	closedir(d);
}
static int big_selection(View *v, const signed char *how)
{
	long long bytes = 0;
	int items = 0;
	for (int k = 0; k < v->count; k++) {
		char p[FIND_PATH];
		if (!v->items[k].selected || (how && how[k] == HOW_SKIP) || path_of(v, v->items + k, p)) continue;
		if (measure(p, &bytes, &items, 0)) return 1;
	}
	return 0;
}

static struct {
	pid_t pid;
	int fd, items, err, clip;
	long long bytes, done;
	View win, *v;
	char title[300], buf[3 * FIND_PATH + 64];
	size_t used;
	int ustep;	/* parsing a U record: 0 kind, 1 from, 2 to */
	int ukind;
	char ufrom[FIND_PATH];
	unsigned last_draw;
	/* The window opens after half a second, so quick copies do not
	 * flash one; a copy known to be big shows it at once. */
	unsigned show_at;
	/* A drop on the desktop places its first item where it landed. */
	int x, y;
	char created[256];
} job = {.fd = -1};
static void place_dropped(int x, int y, const char *created);
static unsigned job_now(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}
static volatile sig_atomic_t job_cancel;
static long long job_sent;
static void job_term(int sig) { (void)sig; job_cancel = 1; }
static int job_report(long long n)
{
	job_sent += n;
	static long long last;
	if (job_sent - last >= 65536) {
		dprintf(job_pipe, "P%lld\n", job_sent);
		last = job_sent;
	}
	return job_cancel;
}
static void draw_job(void)
{
	Surface *s = &job.win.win->s;
	gfx_set_clip(s, rect_make(0, 0, s->w, s->h));
	gfx_fill(s, s->clip, C_WHITE);
	char line[300], a[32], b[32];
	fit(line, job.title, s->w - 30);
	gfx_text(s, 15, 22, line, C_BLACK, 0);
	Rect bar = rect_make(15, 34, s->w - 30, 12);
	gfx_frame(s, bar, C_BLACK);
	long long all = job.bytes ? job.bytes : 1;
	int filled = (int)((long long)(bar.x1 - bar.x0 - 2) * (job.done > all ? all : job.done) / all);
	gfx_fill(s, rect_make(bar.x0 + 1, bar.y0 + 1, filled, 10), gfx_screen_bits == 1 ? C_BLACK : C_GRAY5);
	human(a, sizeof a, job.done > job.bytes ? job.bytes : job.done);
	human(b, sizeof b, job.bytes);
	snprintf(line, sizeof line, job.bytes ? "%s of %s" : "Preparing...", a, b);
	gfx_text(s, 15, 66, line, C_BLACK, 0);
	gfx_button(s, rect_make(s->w - 85, 52, 70, 22), "Stop", 0);
	desk_damage(job.win.win, s->clip);
}
static void job_show(void)
{
	job.win.win = desk_window(&conn, 340, 84, -1, -1, "Copy", 0);
	if (job.win.win) draw_job();
}
static void job_stop(void)
{
	if (job.pid > 0) kill(job.pid, SIGTERM);
}
/* Run the copy in a child. It reports T(otal), P(rogress), U(ndo), E(rror). */
static void start_job(View *v, int cmd, const char *dir, const signed char *how, const char *what, int big, int x,
                      int y)
{
	int fds[2];
	if (pipe(fds)) {
		failure(v);
		return;
	}
	pid_t pid = fork();
	if (pid < 0) {
		close(fds[0]);
		close(fds[1]);
		failure(v);
		return;
	}
	if (!pid) {
		close(fds[0]);
		close(conn.fd);
		signal(SIGTERM, job_term);
		signal(SIGPIPE, SIG_IGN);
		job_pipe = fds[1];
		long long bytes = 0;
		int items = 0;
		if (what) total_clip(&bytes, &items);
		else
			for (int k = 0; k < v->count; k++) {
				char p[FIND_PATH];
				if (v->items[k].selected && !(how && how[k] == HOW_SKIP) && !path_of(v, v->items + k, p))
					total(p, &bytes, &items, 0);
			}
		dprintf(job_pipe, "T%lld %d\n", bytes, items);
		find_progress = job_report;
		char created[256] = "";
		int rc = what ? clip_transfer(how, dir) : run_selection(v, cmd, dir, x >= 0 ? created : NULL, how);
		if (*created) dprintf(job_pipe, "C%s\n", created);
		if (rc) dprintf(job_pipe, "E%d\n", job_cancel ? ECANCELED : errno);
		_exit(0);
	}
	close(fds[1]);
	fcntl(fds[0], F_SETFL, O_NONBLOCK);
	job.pid = pid;
	job.fd = fds[0];
	job.v = v;
	job.bytes = job.done = 0;
	job.items = job.err = 0;
	job.clip = !!what;
	job.used = 0;
	job.ustep = -1;
	job.x = x;
	job.y = y;
	job.created[0] = 0;
	int n = 0;
	if (what) n = file_clip_count();
	else
		for (int k = 0; k < v->count; k++) n += v->items[k].selected;
	if (cmd == F_DUP)
		snprintf(job.title, sizeof job.title, "Duplicating %d item%s", n, n == 1 ? "" : "s");
	else
		snprintf(job.title, sizeof job.title, "Copying %d item%s to \"%s\"", n, n == 1 ? "" : "s", base(dir));
	find_undo_begin(cmd == F_DUP ? "Duplicate" : "Copy");
	job.show_at = job_now() + (big ? 0 : 500);
	if (big) job_show();
}
static void job_line(char *line)
{
	if (job.ustep >= 0) {
		if (job.ustep == 0) {
			snprintf(job.ufrom, sizeof job.ufrom, "%.1023s", line);
			job.ustep = 1;
		} else {
			find_undo_add(job.ukind, *job.ufrom ? job.ufrom : NULL, *line ? line : NULL);
			job.ustep = -1;
		}
		return;
	}
	switch (line[0]) {
	case 'T': sscanf(line + 1, "%lld %d", &job.bytes, &job.items); break;
	case 'P': job.done = atoll(line + 1); break;
	case 'E': job.err = atoi(line + 1); break;
	case 'U': job.ukind = atoi(line + 1); job.ustep = 0; break;
	case 'C': snprintf(job.created, sizeof job.created, "%s", line + 1); break;
	}
}
static void job_finish(void)
{
	close(job.fd);
	job.fd = -1;
	job.pid = 0;
	find_undo_end();
	if (job.win.win) close_view(&job.win);
	refresh();
	View *v = job.v;
	job.v = NULL;
	if (job.err && job.err != ECANCELED && v && v->win) {
		errno = job.err;
		failure(v);
		draw(v);
	}
	if (*job.created && job.x >= 0) place_dropped(job.x, job.y, job.created);
}
/* Called from the event loop: read what the child said. */
static void job_poll(unsigned now)
{
	if (job.fd < 0) return;
	for (;;) {
		ssize_t n = read(job.fd, job.buf + job.used, sizeof job.buf - 1 - job.used);
		if (n < 0 && errno == EINTR) continue;
		if (n < 0) break;
		if (!n) {
			job_finish();
			return;
		}
		job.used += n;
		job.buf[job.used] = 0;
		char *start = job.buf, *nl;
		while ((nl = memchr(start, '\n', job.buf + job.used - start))) {
			*nl = 0;
			job_line(start);
			start = nl + 1;
		}
		job.used -= start - job.buf;
		memmove(job.buf, start, job.used);
		if (job.used == sizeof job.buf - 1) job.used = 0;	/* overlong line: drop it */
	}
	if (!job.win.win && (int)(now - job.show_at) >= 0) job_show();
	if (job.win.win && now - job.last_draw >= 200) {
		job.last_draw = now;
		draw_job();
	}
}
static int job_event(struct desk_event e)
{
	if (!job.win.win || e.h.win != job.win.win->id) return 0;
	if (e.kind == DESK_EV_CLOSE ||
	    (e.kind == DESK_EV_KEY && e.value == 1 &&
	     (e.code == KEY_ESC || (e.code == KEY_DOT && (e.mods & DESK_MOD_META))))) job_stop();
	else if (e.kind == DESK_EV_MOUSE_DOWN && e.y >= 52 && e.y < 74 && e.x >= job.win.win->s.w - 85 &&
	         e.x < job.win.win->s.w - 15) job_stop();
	return 1;
}
