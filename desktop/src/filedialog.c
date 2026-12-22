/*
 * filedialog.c - the desktop's own Open and Save dialogs for Mac
 * applications (docs/native-file-dialogs.md).
 *
 * A server window over the Mac's window, built from the shared controls:
 * a folder menu (the path up to the Mac's shared folder), a list, a name
 * field for Save, and the buttons. It looks like System 7's Standard File
 * on purpose, so a Mac user finds the same parts in the same places.
 *
 * Trust: the request comes from a Mac, whose code runs in macbox's address
 * space, so nothing in it is believed but the kind, the file types and the
 * names to show. The folder it may show is the shared folder the server
 * found itself. Every folder is read by a short-lived child that has become
 * the session's user (plat_file_user), never by root: the child opens the
 * shared folder and then each name below it with O_NOFOLLOW, so a symbolic
 * link in the share cannot lead the dialog anywhere else, and it lists no
 * symbolic links or devices. The answer is a path relative to the shared
 * folder that the user picked; macbox finds the Mac's file from it.
 *
 * History: the dialog remembers, for each Mac and application, the folder
 * and the file of the last choice, and keeps that in the user's home
 * (plat_file_history). The next dialog of that application starts there
 * with the file selected, unless the Mac names a start folder of its own.
 * Without either it starts at the top of the shared folder, the part of
 * the user's home the Mac can reach.
 */
#define _GNU_SOURCE
#include "filedialog.h"
#include "controls.h"
#include "../../macbox/extfs_types.h"
#include <errno.h>
#include <fcntl.h>
#include <dirent.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_ENTRIES 512
#define POOL (32 * 1024)
#define MAX_DEPTH 32
#define LIST_ROWS_OPEN 8
#define LIST_ROWS_SAVE 7
#define ROW 20

enum { POPUP = 1, LIST, FIELD, OK, CANCEL, REPLACE, KEEP, ALLOW, DENY };
enum { ASK_REPLACE = 1, ASK_ALLOW };	/* Dlg.confirm */

typedef struct {
	const char *name;	/* in pool */
	uint32_t type;		/* files: the Mac type ExtFS would give it */
	uint8_t folder, usable;	/* usable: the Mac can open or make it by this name */
} Entry;

typedef struct Dlg {
	Win *win, *owner;
	void *cookie;
	uint32_t id;
	int kind;		/* DESK_FILE_OPEN / DESK_FILE_SAVE */
	int ntypes;
	uint32_t types[DESK_FILE_TYPES];
	char root[DESK_FILE_REL];	/* the Mac's shared folder */
	/* Other places the user can grant this Mac (grants.c): the home's
	 * folders, other volumes. The Mac sees a granted one in the shared
	 * folder as Volumes/NAME. */
	FilePlace places[FDLG_PLACES];
	int nplaces;
	int place;		/* the place shown: -1 the shared folder */
	char skip[256];		/* a folder of Home not shown there: the shared folder itself */
	char who[40];		/* whom a grant is for, in the question */
	char rel[DESK_FILE_REL];	/* the folder shown, relative to the place */
	char prompt[128], name[32];
	char app[32];		/* the application's name: the history's key */
	Entry entries[MAX_ENTRIES];
	const char *names[MAX_ENTRIES];
	int count, first, selected;
	char pool[POOL];
	/* the folder menu: this folder first, up to its place, then the
	 * other places (roots[] says which: -1 the shared folder) */
	const char *crumbs[MAX_DEPTH + 2 + FDLG_PLACES];
	char crumb_pool[DESK_FILE_REL + MAX_DEPTH + 8];
	int ncrumbs, nroots, roots[FDLG_PLACES + 1];
	UiState ui;
	int whole;		/* the name field's text is selected (typing replaces it) */
	int confirm;		/* ASK_REPLACE the file called name, ASK_ALLOW the place */
	const char *error;
	uint32_t last_click_ms;
	int last_click_row;
	int W, H;
} Dlg;

static Dlg *dialogs[FDLG_MAX];

/* -------------------------------------------------------------- names */

int fdlg_mac_name_ok(const char *name)
{
	size_t n = strlen(name);
	if (n == 0 || n > 31 || name[0] == '.')
		return 0;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = name[i];
		if (c < 0x20 || c == 0x7f || c == ':' || c == '/')
			return 0;
	}
	return 1;
}

static int component_ok(const char *s, size_t n)
{
	if (n == 0 || n > 255 || (n == 1 && s[0] == '.') || (n == 2 && s[0] == '.' && s[1] == '.'))
		return 0;
	for (size_t i = 0; i < n; i++)
		if (s[i] == 0 || s[i] == '/')
			return 0;
	return 1;
}

int fdlg_rel_ok(const char *rel)
{
	size_t len = strnlen(rel, DESK_FILE_REL);
	if (len == DESK_FILE_REL)
		return 0;
	int depth = 0;
	for (const char *p = rel; *p; ) {
		const char *slash = strchr(p, '/');
		size_t n = slash ? (size_t)(slash - p) : strlen(p);
		if (!component_ok(p, n) || ++depth > MAX_DEPTH)
			return 0;
		p += n;
		if (*p == '/' && !*++p)
			return 0;	/* a trailing slash */
	}
	return 1;
}

static uint32_t be32(const unsigned char *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* ------------------------------------------------------------ history
 * One line for each Mac and application, the newest first:
 *   ROOT <tab> APPLICATION <tab> FOLDER <tab> NAME <newline>
 * ROOT is the Mac's shared folder, FOLDER is relative to it (empty: the
 * top) and NAME is the file chosen there. The text is the user's own file,
 * so nothing in it is believed: a folder must pass fdlg_rel_ok and is
 * opened like any other, and a name only selects a row that is listed. */

#define HIST_LINES 16
#define HIST_TEXT 4096		/* the whole file, at most */

static char hist[HIST_TEXT + 1];
static int hist_loaded;

static void hist_load(void)
{
	if (hist_loaded)
		return;
	hist_loaded = 1;
	int n = plat_file_history(hist, HIST_TEXT, 0);
	hist[n > 0 && n <= HIST_TEXT ? n : 0] = 0;
	n = strlen(hist);
	while (n > 0 && hist[n - 1] != '\n')
		n--;		/* whole lines only */
	hist[n] = 0;
}

/* The fields of the line at P. Returns the next line, NULL at the end.
 * len[0] is 0 for a line that is not one of ours. */
static const char *hist_next(const char *p, const char *f[4], size_t len[4])
{
	const char *end = strchr(p, '\n');
	if (!end)
		return NULL;
	int i;
	for (i = 0; i < 4; i++) {
		const char *t = i < 3 ? memchr(p, '\t', end - p) : end;
		if (!t)
			break;
		f[i] = p;
		len[i] = t - p;
		p = t + 1;
	}
	if (i < 4)
		len[0] = 0;
	return end + 1;
}

static int hist_is(const char *const f[4], const size_t len[4], const char *root, const char *app)
{
	return len[0] && len[0] == strlen(root) && !memcmp(f[0], root, len[0]) &&
	       len[1] == strlen(app) && !memcmp(f[1], app, len[1]);
}

/* The last choice of APP in the Mac that shares ROOT: its folder in REL
 * (DESK_FILE_REL bytes) and its name in NAME (256 bytes). 0 if none. */
static int hist_find(const char *root, const char *app, char *rel, char *name)
{
	const char *f[4];
	size_t len[4];
	hist_load();
	for (const char *p = hist; (p = hist_next(p, f, len)) != NULL; ) {
		if (!hist_is(f, len, root, app))
			continue;
		if (len[2] >= DESK_FILE_REL || len[3] > 255)
			return 0;
		memcpy(rel, f[2], len[2]);
		rel[len[2]] = 0;
		memcpy(name, f[3], len[3]);
		name[len[3]] = 0;
		return fdlg_rel_ok(rel);
	}
	return 0;
}

/* No tabs, newlines or other control characters: it fits on a line */
static int hist_plain(const char *s)
{
	for (; *s; s++)
		if ((unsigned char)*s < 0x20 || *s == 0x7f)
			return 0;
	return 1;
}

/* APP chose NAME in the folder REL of the Mac that shares ROOT */
static void hist_record(const char *root, const char *app, const char *rel, const char *name)
{
	static char next[HIST_TEXT + 1];
	const char *f[4];
	size_t len[4];
	hist_load();
	if (!hist_plain(root) || !hist_plain(app) || !hist_plain(rel) || !hist_plain(name))
		return;
	int n = snprintf(next, sizeof next, "%s\t%s\t%s\t%s\n", root, app, rel, name);
	if (n <= 0 || n > HIST_TEXT)
		return;
	if (!strncmp(hist, next, n))
		return;		/* the same as last time: nothing to write */
	int lines = 1;
	for (const char *p = hist, *q; (q = hist_next(p, f, len)) != NULL; p = q) {
		if (!len[0] || hist_is(f, len, root, app))
			continue;
		if (lines == HIST_LINES || n + (q - p) > HIST_TEXT)
			break;	/* the oldest are dropped */
		memcpy(next + n, p, q - p);
		n += q - p;
		lines++;
	}
	next[n] = 0;
	memcpy(hist, next, n + 1);
	plat_file_history(hist, n, 1);
}

void fdlg_history_forget(void)
{
	hist_loaded = 0;
	hist[0] = 0;
}

/* ------------------------------------------------- reading a folder */

/* Open ROOT/REL as a folder, one name at a time without following links */
static int open_folder(const char *root, const char *rel)
{
	int fd = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	char comp[256];
	for (const char *p = rel; fd >= 0 && *p; ) {
		size_t n = strcspn(p, "/");
		if (!component_ok(p, n)) {
			close(fd);
			return -1;
		}
		memcpy(comp, p, n);
		comp[n] = 0;
		int next = openat(fd, comp, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		close(fd);
		fd = next;
		p += n;
		if (*p == '/') p++;
	}
	return fd;
}

/* The child: list ROOT/REL to OUT as records
 *   u8 folder, u8 name length, 4 bytes type, name */
static void list_child(int out, const char *root, const char *rel)
{
	int fd = open_folder(root, rel);
	DIR *d = fd >= 0 ? fdopendir(fd) : NULL;
	if (!d)
		_exit(2);
	int finf = openat(dirfd(d), ".finf", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	static unsigned char buf[POOL + 8 * MAX_ENTRIES];
	size_t used = 0;
	int count = 0;
	struct dirent *e;
	while ((e = readdir(d)) != NULL && count < MAX_ENTRIES) {
		const char *name = e->d_name;
		size_t n = strlen(name);
		if (name[0] == '.' || n > 255)
			continue;	/* ExtFS shows no dotfiles either (.finf, .rsrc) */
		struct stat st;
		if (fstatat(dirfd(d), name, &st, AT_SYMLINK_NOFOLLOW) < 0)
			continue;
		int folder = S_ISDIR(st.st_mode);
		if (!folder && !S_ISREG(st.st_mode))
			continue;	/* no links, devices, sockets or pipes */
		unsigned char type[4] = {0};
		if (!folder) {
			int got = 0;
			if (finf >= 0) {
				int f = openat(finf, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
				struct stat fs;
				if (f >= 0 && !fstat(f, &fs) && S_ISREG(fs.st_mode))
					got = read(f, type, 4) == 4;
				if (f >= 0) close(f);
			}
			if (!got) {
				const struct extfs_ext_type *t = extfs_ext_lookup(name);
				if (t) memcpy(type, t->type, 4);
				else memset(type, 0, 4);
			}
		}
		if (used + 6 + n > sizeof buf)
			break;
		buf[used++] = folder;
		buf[used++] = n;
		memcpy(buf + used, type, 4);
		used += 4;
		memcpy(buf + used, name, n);
		used += n;
		count++;
	}
	for (size_t off = 0; off < used; ) {
		ssize_t w = write(out, buf + off, used - off);
		if (w <= 0)
			_exit(3);
		off += w;
	}
	_exit(0);
}

static uint32_t now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000u + t.tv_nsec / 1000000;
}

static int wants(const Dlg *d, const Entry *e)
{
	if (e->folder || d->kind == DESK_FILE_SAVE || !d->ntypes)
		return 1;
	for (int i = 0; i < d->ntypes; i++)
		if (d->types[i] == e->type)
			return 1;
	return 0;
}

static int by_name(const void *a, const void *b)
{
	return strcasecmp(((const Entry *)a)->name, ((const Entry *)b)->name);
}

static const char *place_root(const Dlg *d, int place)
{
	return place < 0 ? d->root : d->places[place].path;
}

static const char *base_name(const char *path)
{
	const char *base = strrchr(path, '/');
	return base && base[1] ? base + 1 : path;
}

/* What the Mac calls the folder or file REL of PLACE: a path relative to
 * its shared folder, where a granted place is Volumes/NAME. 0 if too long. */
static int mac_rel(const Dlg *d, int place, const char *rel, char *out)
{
	int n = place < 0 ? snprintf(out, DESK_FILE_REL, "%s", rel)
			  : snprintf(out, DESK_FILE_REL, "Volumes/%s%s%s", d->places[place].name, *rel ? "/" : "", rel);
	return n >= 0 && n < DESK_FILE_REL;
}

/* The other way: the place of the Mac's path FULL, and the rest in *REL.
 * -2 if it names a place this dialog does not offer. */
static int place_of(const Dlg *d, const char *full, const char **rel)
{
	*rel = full;
	if (strncmp(full, "Volumes/", 8))
		return strcmp(full, "Volumes") ? -1 : -2;
	const char *name = full + 8;
	size_t n = strcspn(name, "/");
	for (int i = 0; i < d->nplaces; i++)
		if (strlen(d->places[i].name) == n && !memcmp(d->places[i].name, name, n)) {
			*rel = name[n] ? name + n + 1 : "";
			return i;
		}
	return -2;
}

/* Read the folder REL of PLACE into the dialog. 0, or -1 (it cannot be
 * read: gone, not the user's, a link). */
static int load(Dlg *d, int place, const char *rel)
{
	if (place < -1 || place >= d->nplaces)
		return -1;
	int p[2];
	if (pipe(p) < 0)
		return -1;
	pid_t pid = fork();
	if (pid < 0) {
		close(p[0]);
		close(p[1]);
		return -1;
	}
	if (pid == 0) {
		close(p[0]);
		signal(SIGPIPE, SIG_DFL);
		if (plat_file_user())
			_exit(1);
		list_child(p[1], place_root(d, place), rel);
	}
	close(p[1]);
	static unsigned char buf[POOL + 8 * MAX_ENTRIES];
	size_t got = 0;
	uint32_t deadline = now_ms() + 3000;
	for (;;) {
		int left = (int)(deadline - now_ms());
		struct pollfd pf = { p[0], POLLIN, 0 };
		if (left <= 0)
			break;
		/* the server's SIGCHLD handler has no SA_RESTART */
		int r = poll(&pf, 1, left);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			break;
		ssize_t n = read(p[0], buf + got, sizeof buf - got);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		got += n;
		if (got == sizeof buf)
			break;
	}
	close(p[0]);
	int status = 0;
	if (now_ms() >= deadline)
		kill(pid, SIGKILL);
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	if (!WIFEXITED(status) || WEXITSTATUS(status))
		return -1;
	/* parse */
	d->count = 0;
	size_t used = 0;
	for (size_t off = 0; off + 6 <= got && d->count < MAX_ENTRIES; ) {
		size_t n = buf[off + 1];
		if (off + 6 + n > got || used + n + 1 > POOL)
			break;
		Entry *e = &d->entries[d->count];
		e->folder = buf[off];
		e->type = be32(buf + off + 2);
		memcpy(d->pool + used, buf + off + 6, n);
		d->pool[used + n] = 0;
		e->name = d->pool + used;
		used += n + 1;
		off += 6 + n;
		if (!component_ok(e->name, n))
			continue;
		/* The top of the shared folder: not the folder the places
		 * are mounted in (empty out here). The top of Home: only
		 * the folders the Mac is given, never the loose files, the
		 * shared folder again or a name the Mac cannot show. */
		if (place < 0 && !*rel && !strcmp(e->name, "Volumes"))
			continue;
		if (place >= 0 && d->places[place].home && !*rel &&
		    (!e->folder || !fdlg_mac_name_ok(e->name) || !strcmp(e->name, d->skip)))
			continue;
		/* A folder is entered by its ID, whatever its name; a file is
		 * found by its name, which must not be cut short or hold ':' */
		e->usable = e->folder || fdlg_mac_name_ok(e->name);
		if (d->kind == DESK_FILE_SAVE && !e->folder)
			e->usable = 0;	/* files are shown, dimmed, as System 7 does */
		if (wants(d, e))
			d->count++;
	}
	qsort(d->entries, d->count, sizeof d->entries[0], by_name);
	for (int i = 0; i < d->count; i++)
		d->names[i] = d->entries[i].name;
	snprintf(d->rel, sizeof d->rel, "%s", rel);
	d->place = place;
	d->first = 0;
	d->selected = -1;
	/* Open starts on the first item it can open, as Standard File does */
	for (int i = 0; d->kind == DESK_FILE_OPEN && i < d->count && d->selected < 0; i++)
		if (d->entries[i].usable) d->selected = i;
	/* the folder menu: this folder, its parents, the shared folder */
	d->ncrumbs = 0;
	char *cp = d->crumb_pool;
	const char *end = d->rel + strlen(d->rel);
	while (end > d->rel && d->ncrumbs < MAX_DEPTH) {
		const char *start = end;
		while (start > d->rel && start[-1] != '/') start--;
		memcpy(cp, start, end - start);
		cp[end - start] = 0;
		d->crumbs[d->ncrumbs++] = cp;
		cp += end - start + 1;
		end = start > d->rel ? start - 1 : start;
	}
	snprintf(cp, d->crumb_pool + sizeof d->crumb_pool - cp, "%s",
		 place < 0 ? base_name(d->root) : d->places[place].name);
	d->crumbs[d->ncrumbs++] = cp;
	cp += strlen(cp) + 1;
	/* then the other places */
	d->nroots = 0;
	for (int i = -1; i < d->nplaces; i++) {
		if (i == place)
			continue;
		if (i < 0) {
			snprintf(cp, d->crumb_pool + sizeof d->crumb_pool - cp, "%s", base_name(d->root));
			d->crumbs[d->ncrumbs + d->nroots] = cp;
		} else
			d->crumbs[d->ncrumbs + d->nroots] = d->places[i].name;
		d->roots[d->nroots++] = i;
	}
	return 0;
}

/* ------------------------------------------------------------ drawing */

static const Dlg *painting;

static void folder_icon(Surface *s, int x, int y, uint8_t ink, uint8_t fill)
{
	gfx_fill(s, rect_make(x, y + 2, 14, 10), fill);
	gfx_frame(s, rect_make(x, y + 2, 14, 10), ink);
	gfx_hline(s, x + 1, x + 6, y + 1, ink);
	gfx_vline(s, x, y + 1, y + 3, ink);
	gfx_vline(s, x + 6, y + 1, y + 3, ink);
}

static void document_icon(Surface *s, int x, int y, uint8_t ink, uint8_t fill)
{
	gfx_fill(s, rect_make(x + 1, y, 10, 13), fill);
	gfx_frame(s, rect_make(x + 1, y, 10, 13), ink);
	gfx_line(s, x + 7, y, x + 10, y + 3, ink);
	gfx_hline(s, x + 7, x + 11, y + 3, ink);
	gfx_vline(s, x + 7, y, y + 4, ink);
}

static void paint_row(Surface *s, Rect r, int i, int selected)
{
	const Entry *e = &painting->entries[i];
	uint8_t ink = !e->usable ? C_GRAY4 : selected ? gfx_select_ink() : C_BLACK;
	uint8_t fill = selected && e->usable ? C_SELECT : C_WHITE;
	if (selected && !e->usable)
		gfx_fill(s, r, C_WHITE);	/* a dimmed row cannot look chosen */
	if (e->folder) folder_icon(s, r.x0 + 4, r.y0 + 3, ink, fill);
	else document_icon(s, r.x0 + 5, r.y0 + 3, ink, fill);
	gfx_text(s, r.x0 + 24, r.y0 + 14, e->name, ink, 0);
}

static Rect list_rect(const Dlg *d)
{
	int rows = d->kind == DESK_FILE_SAVE ? LIST_ROWS_SAVE : LIST_ROWS_OPEN;
	return rect_make(12, 40, 236, rows * ROW + 2);
}

static Rect field_rect(const Dlg *d)
{
	Rect l = list_rect(d);
	return rect_make(12, l.y1 + 28, 236, 22);
}

/* The default button opens a selected folder; otherwise Open or Save */
static int opens_folder(const Dlg *d)
{
	return d->selected >= 0 && d->selected < d->count && d->entries[d->selected].folder &&
	       (d->kind == DESK_FILE_OPEN || d->ui.focus == LIST);
}

/* Why nothing can be saved in the folder shown, or NULL */
static const char *no_save(const Dlg *d)
{
	if (d->kind != DESK_FILE_SAVE || d->place < 0)
		return NULL;
	if (d->places[d->place].readonly)
		return "This disk cannot be changed.";
	if (d->places[d->place].home && !d->rel[0])
		return "Open a folder to save in it.";
	return NULL;
}

static int ok_enabled(const Dlg *d)
{
	if (opens_folder(d))
		return 1;
	if (no_save(d))
		return 0;
	if (d->kind == DESK_FILE_SAVE)
		return fdlg_mac_name_ok(d->name);
	return d->selected >= 0 && d->selected < d->count && d->entries[d->selected].usable;
}

static int controls(Dlg *d, UiControl *c)
{
	int n = 0;
	if (d->confirm == ASK_ALLOW) {
		c[n++] = (UiControl){DENY, UI_BUTTON, rect_make(d->W - 206, d->H - 36, 102, 24), "Don't Allow"};
		c[n++] = (UiControl){ALLOW, UI_BUTTON, rect_make(d->W - 94, d->H - 36, 82, 24), "Allow",
				     .flags = UI_DEFAULT};
		return n;
	}
	if (d->confirm) {
		c[n++] = (UiControl){KEEP, UI_BUTTON, rect_make(d->W - 186, d->H - 36, 82, 24), "Cancel"};
		c[n++] = (UiControl){REPLACE, UI_BUTTON, rect_make(d->W - 94, d->H - 36, 82, 24), "Replace",
				     .flags = UI_DEFAULT};
		return n;
	}
	Rect l = list_rect(d);
	c[n++] = (UiControl){POPUP, UI_POPUP, rect_make(12, 10, 236, 22), .value = 0,
			     .items = d->crumbs, .count = d->ncrumbs + d->nroots};
	c[n++] = (UiControl){LIST, UI_LIST, l, .value = d->selected, .items = d->names,
			     .count = d->count, .first = &d->first, .row = paint_row};
	if (d->kind == DESK_FILE_SAVE)
		c[n++] = (UiControl){FIELD, UI_FIELD, field_rect(d)};
	const char *ok = opens_folder(d) ? "Open" : d->kind == DESK_FILE_SAVE ? "Save" : "Open";
	int by = d->kind == DESK_FILE_SAVE ? field_rect(d).y0 : l.y1 - 56;
	c[n++] = (UiControl){OK, UI_BUTTON, rect_make(262, by, 76, 24), ok,
			     .flags = UI_DEFAULT | (ok_enabled(d) ? 0 : UI_DISABLED)};
	c[n++] = (UiControl){CANCEL, UI_BUTTON, rect_make(262, by + 32 - (d->kind == DESK_FILE_SAVE ? 64 : 0), 76, 24),
			     "Cancel"};
	return n;
}

static void draw(Dlg *d)
{
	Surface s;
	surface_init(&s, d->win->buf, d->W, d->H, d->W);
	gfx_fill(&s, rect_make(0, 0, d->W, d->H), C_WHITE);
	UiControl c[8];
	int n = controls(d, c);
	if (d->confirm == ASK_ALLOW) {
		const FilePlace *pl = &d->places[d->place];
		char line[120];
		snprintf(line, sizeof line, "Allow %s to use \"%s\"?", d->who, pl->name);
		gfx_set_clip(&s, rect_make(64, 12, d->W - 76, 30));
		gfx_text(&s, 64, 34, line, C_BLACK, 1);
		gfx_set_clip(&s, rect_make(0, 0, d->W, d->H));
		wm_draw_text_block(&s, 64, 44, d->W - 80,
				   pl->readonly ? "It can then open the files on that disk, until you take this back."
				   : pl->home ? "It can then open and change the files in your home folders, until you take this back."
				   : "It can then open and change the files on that disk, until you take this back.",
				   C_BLACK);
		/* the caution sign */
		for (int i = 0; i < 26; i++)
			gfx_hline(&s, 32 - i / 2, 32 + i / 2 + 1, 18 + i, C_BLACK);
		gfx_fill(&s, rect_make(31, 25, 2, 10), C_WHITE);
		gfx_fill(&s, rect_make(31, 38, 2, 2), C_WHITE);
	} else if (d->confirm) {
		char line[80];
		snprintf(line, sizeof line, "\"%s\" already exists.", d->name);
		gfx_text(&s, 64, 34, line, C_BLACK, 1);
		gfx_text(&s, 64, 54, "Do you want to replace it?", C_BLACK, 0);
		/* the caution sign */
		for (int i = 0; i < 26; i++)
			gfx_hline(&s, 32 - i / 2, 32 + i / 2 + 1, 18 + i, C_BLACK);
		gfx_fill(&s, rect_make(31, 25, 2, 10), C_WHITE);
		gfx_fill(&s, rect_make(31, 38, 2, 2), C_WHITE);
	} else {
		if (d->kind == DESK_FILE_SAVE) {
			Rect f = field_rect(d);
			gfx_set_clip(&s, rect_make(12, f.y0 - 22, d->W - 24, 20));
			gfx_text(&s, 12, f.y0 - 8, d->prompt[0] ? d->prompt : "Save as:", C_BLACK, 0);
			gfx_set_clip(&s, rect_make(0, 0, d->W, d->H));
			int active = d->ui.focus == FIELD && !d->ui.popup;
			gfx_frame(&s, f, active ? C_BLUE : C_BLACK);
			if (active) gfx_frame(&s, rect_inset(f, 1), C_BLUE);
			gfx_set_clip(&s, rect_inset(f, 3));
			int end = gfx_text(&s, f.x0 + 5, f.y0 + 16, d->name, C_BLACK, 0);
			if (active && d->whole && d->name[0]) gfx_invert(&s, (Rect){f.x0 + 4, f.y0 + 4, end + 1, f.y1 - 4});
			else if (active) gfx_vline(&s, end, f.y0 + 5, f.y1 - 5, C_BLACK);
			gfx_set_clip(&s, rect_make(0, 0, d->W, d->H));
		}
		const char *note = d->error;
		if (!note && !opens_folder(d))
			note = no_save(d);
		if (!note && !d->count)
			note = d->kind == DESK_FILE_OPEN && d->ntypes ? "No documents of this kind here." : "This folder is empty.";
		if (note) {
			gfx_set_clip(&s, rect_make(262, 40, d->W - 270, 60));
			wm_draw_text_block(&s, 262, 44, d->W - 272, note, d->error ? C_RED : C_GRAY5);
			gfx_set_clip(&s, rect_make(0, 0, d->W, d->H));
		}
	}
	painting = d;
	ui_draw(&s, &d->ui, c, n);
	painting = NULL;
	wm_damage(d->win, rect_make(0, 0, d->W, d->H));
}

/* ------------------------------------------------------------ actions */

/* REL: the file chosen, relative to the place shown */
static void finish(Dlg *d, int status, int replacing, uint32_t type, const char *rel)
{
	char full[DESK_FILE_REL] = "", dir[DESK_FILE_REL];
	if (status == DESK_FILE_OK) {
		const char *name = strrchr(rel, '/');
		/* (choose() checked that both fit) */
		if (mac_rel(d, d->place, rel, full) && mac_rel(d, d->place, d->rel, dir))
			hist_record(d->root, d->app, dir, name ? name + 1 : rel);
	}
	plat_file_answer(d->cookie, d->id, status, replacing, type, full);
	Win *owner = d->owner, *w = d->win;
	for (int i = 0; i < FDLG_MAX; i++)
		if (dialogs[i] == d) dialogs[i] = NULL;
	free(d);
	if (w) wm_free_server_window(w);
	if (owner && wm_find(owner->id) == owner) wm_select(owner);
}

static int join(char *out, const char *rel, const char *name)
{
	int n = snprintf(out, DESK_FILE_REL, "%s%s%s", rel, *rel ? "/" : "", name);
	return n > 0 && n < DESK_FILE_REL && fdlg_rel_ok(out);
}

static void enter(Dlg *d, const char *name)
{
	char rel[DESK_FILE_REL];
	if (!join(rel, d->rel, name) || load(d, d->place, rel) < 0) {
		d->error = "That folder cannot be opened.";
		return;
	}
	d->error = NULL;
	if (d->kind == DESK_FILE_SAVE)
		d->ui.focus = FIELD;
}

static void up_to(Dlg *d, int levels)
{
	char rel[DESK_FILE_REL];
	snprintf(rel, sizeof rel, "%s", d->rel);
	while (levels-- > 0 && *rel) {
		char *slash = strrchr(rel, '/');
		if (slash) *slash = 0;
		else *rel = 0;
	}
	if (load(d, d->place, rel) < 0 && load(d, d->place, "") < 0 && load(d, -1, "") < 0)
		d->error = "The shared folder cannot be read.";
	else
		d->error = NULL;
}

/* Before a file in another place is answered: the Mac must have the
 * place. Asks the user the first time (0: the question is up, or it could
 * not be given); otherwise the platform mounts what is new in it. */
static int place_ready(Dlg *d, int allowed)
{
	if (d->place < 0)
		return 1;
	FilePlace *pl = &d->places[d->place];
	if (!pl->granted && !allowed) {
		d->confirm = ASK_ALLOW;
		d->ui = (UiState){0};
		return 0;
	}
	if (plat_file_grant(d->cookie, pl->name) != 0) {
		d->error = "That place could not be given to the Mac.";
		return 0;
	}
	pl->granted = 1;
	return 1;
}

/* The default button. ALLOWED: the user has just said the Mac may have
 * the place. 1 if the dialog answered (d is gone). */
static int choose(Dlg *d, int allowed)
{
	char rel[DESK_FILE_REL], full[DESK_FILE_REL];
	if (opens_folder(d)) {
		enter(d, d->entries[d->selected].name);
		return 0;
	}
	if (d->kind == DESK_FILE_OPEN) {
		if (d->selected < 0 || d->selected >= d->count)
			return 0;
		const Entry *e = &d->entries[d->selected];
		if (!e->usable || !join(rel, d->rel, e->name) || !mac_rel(d, d->place, rel, full))
			return 0;
		uint32_t type = e->type;
		if (!place_ready(d, allowed))
			return 0;
		finish(d, DESK_FILE_OK, 0, type, rel);
		return 1;
	}
	if (no_save(d))
		return 0;
	if (!fdlg_mac_name_ok(d->name) || !join(rel, d->rel, d->name) || !mac_rel(d, d->place, rel, full)) {
		d->error = "Use a name of 1 to 31 characters without a colon.";
		return 0;
	}
	if (!place_ready(d, allowed))
		return 0;
	for (int i = 0; i < d->count; i++)
		if (!strcasecmp(d->entries[i].name, d->name)) {
			if (d->entries[i].folder) {
				d->error = "A folder has that name. Choose another name.";
				return 0;
			}
			/* The file's own spelling: on a case-sensitive folder
			 * "letter.txt" would be a second file beside
			 * "Letter.txt", not the one the user agreed to replace */
			snprintf(d->name, sizeof d->name, "%s", d->entries[i].name);
			d->confirm = ASK_REPLACE;
			d->ui = (UiState){0};
			return 0;
		}
	finish(d, DESK_FILE_OK, 0, 0, rel);
	return 1;
}

static int field_key(Dlg *d, const struct desk_event *e)
{
	if (d->kind != DESK_FILE_SAVE || d->ui.focus != FIELD || d->ui.popup)
		return 0;
	if (e->kind != DESK_EV_KEY || !e->value || (e->mods & (DESK_MOD_CTRL | DESK_MOD_META)))
		return 0;
	size_t len = d->whole ? 0 : strlen(d->name);
	if (e->ch == 8 || e->ch == 127) {
		if (len) d->name[len - 1] = 0;
		else d->name[0] = 0;
	} else if (e->ch >= 0x20 && e->ch < 0x7f && e->ch != ':' && e->ch != '/') {
		if (len >= 31) return 1;
		d->name[len] = e->ch;
		d->name[len + 1] = 0;
	} else
		return 0;
	d->whole = 0;
	d->error = NULL;
	return 1;
}

void fdlg_event(Win *w, struct desk_event *e)
{
	Dlg *d = NULL;
	for (int i = 0; i < FDLG_MAX; i++)
		if (dialogs[i] && dialogs[i]->win == w) d = dialogs[i];
	if (!d)
		return;
	if (e->kind == DESK_EV_CLOSE) {
		/* the server frees the window after this */
		d->win = NULL;
		finish(d, DESK_FILE_CANCELLED, 0, 0, "");
		return;
	}
	if (e->kind == DESK_EV_MENU)
		return;
	int key = e->kind == DESK_EV_KEY && e->value;
	if (key && (e->ch == 27 || (e->ch == '.' && (e->mods & DESK_MOD_META)))) {
		if (d->confirm) {
			d->confirm = 0;
			d->ui = (UiState){ .focus = d->kind == DESK_FILE_SAVE ? FIELD : LIST };
			draw(d);
		} else
			finish(d, DESK_FILE_CANCELLED, 0, 0, "");
		return;
	}
	if (field_key(d, e)) {
		draw(d);
		return;
	}
	UiControl c[8];
	int n = controls(d, c);
	int hit = ui_event(&d->ui, c, n, rect_make(0, 0, d->W, d->H), e);
	switch (hit) {
	case 0:
		return;
	case -1:
		break;
	case POPUP:
		if (d->ui.value >= d->ncrumbs && d->ui.value < d->ncrumbs + d->nroots) {
			/* another place, from its top */
			if (load(d, d->roots[d->ui.value - d->ncrumbs], "") < 0)
				d->error = "That place cannot be opened.";
			else
				d->error = NULL;
		} else if (d->ui.value > 0)
			up_to(d, d->ui.value);
		else
			break;
		/* in the new folder, keys go to the list or the name again */
		d->ui.focus = d->kind == DESK_FILE_SAVE ? FIELD : LIST;
		break;
	case LIST: {
		int row = d->ui.value;
		int twice = e->kind == DESK_EV_MOUSE_UP && row == d->last_click_row &&
			    e->time_ms - d->last_click_ms < wm_click_ms(500);
		d->last_click_row = e->kind == DESK_EV_MOUSE_UP ? row : -1;
		d->last_click_ms = e->time_ms;
		if (row < 0 || row >= d->count)
			break;
		if (!d->entries[row].usable) {
			d->selected = -1;
			break;
		}
		d->selected = row;
		d->error = NULL;
		if (twice || (key && e->kind == DESK_EV_KEY && (e->code == 28 || e->code == 96))) {
			d->last_click_row = -1;
			if (choose(d, 0)) return;
		}
		break;
	}
	case OK:
		if (choose(d, 0)) return;
		break;
	case ALLOW:
		d->confirm = 0;
		d->ui = (UiState){ .focus = d->kind == DESK_FILE_SAVE ? FIELD : LIST };
		if (choose(d, 1)) return;
		break;
	case DENY:
		d->confirm = 0;
		d->ui = (UiState){ .focus = d->kind == DESK_FILE_SAVE ? FIELD : LIST };
		break;
	case CANCEL:
		finish(d, DESK_FILE_CANCELLED, 0, 0, "");
		return;
	case KEEP:
		d->confirm = 0;
		d->ui = (UiState){ .focus = FIELD };
		break;
	case REPLACE: {
		char rel[DESK_FILE_REL];
		if (join(rel, d->rel, d->name)) {
			finish(d, DESK_FILE_OK, 1, 0, rel);
			return;
		}
		d->confirm = 0;
		break;
	}
	}
	draw(d);
}

/* ------------------------------------------------------- the server's side */

static int text_ok(const char *s, size_t cap)
{
	return memchr(s, 0, cap) != NULL;
}

int fdlg_open(const struct desk_file_ask *ask, const char *root, Win *owner, void *cookie,
	      const FilePlace *places, int nplaces, const char *who)
{
	if (!owner || !root || root[0] != '/' || strlen(root) >= DESK_FILE_REL)
		return EINVAL;
	if (nplaces < 0 || nplaces > FDLG_PLACES || (nplaces && !places))
		return EINVAL;
	for (int i = 0; i < nplaces; i++)
		if (!text_ok(places[i].name, sizeof places[i].name) || !text_ok(places[i].path, sizeof places[i].path) ||
		    !fdlg_mac_name_ok(places[i].name) || places[i].path[0] != '/')
			return EINVAL;
	if (ask->kind != DESK_FILE_OPEN && ask->kind != DESK_FILE_SAVE)
		return EINVAL;
	if (ask->ntypes > DESK_FILE_TYPES || !text_ok(ask->prompt, sizeof ask->prompt) ||
	    !text_ok(ask->name, sizeof ask->name) || !text_ok(ask->app, sizeof ask->app) ||
	    !text_ok(ask->dir, sizeof ask->dir))
		return EINVAL;
	int slot = -1;
	for (int i = 0; i < FDLG_MAX; i++) {
		if (dialogs[i] && (dialogs[i]->cookie == cookie || dialogs[i]->owner == owner))
			return EBUSY;
		if (!dialogs[i] && slot < 0)
			slot = i;
	}
	if (slot < 0)
		return EBUSY;
	Dlg *d = calloc(1, sizeof *d);
	if (!d)
		return ENOMEM;
	d->owner = owner;
	d->cookie = cookie;
	d->id = ask->id;
	d->kind = ask->kind;
	d->ntypes = ask->kind == DESK_FILE_OPEN ? ask->ntypes : 0;
	memcpy(d->types, ask->types, sizeof d->types);
	snprintf(d->root, sizeof d->root, "%s", root);
	snprintf(d->prompt, sizeof d->prompt, "%s", ask->prompt);
	if (ask->kind == DESK_FILE_SAVE) {
		snprintf(d->name, sizeof d->name, "%s", ask->name);
		/* a default name the Mac could not use starts empty */
		if (d->name[0] && !fdlg_mac_name_ok(d->name))
			d->name[0] = 0;
	}
	snprintf(d->app, sizeof d->app, "%s", ask->app);
	d->nplaces = nplaces;
	if (nplaces)
		memcpy(d->places, places, nplaces * sizeof places[0]);
	d->place = -1;
	snprintf(d->who, sizeof d->who, "%s", who && *who ? who : "this Mac");
	/* the shared folder is not shown again inside Home */
	for (int i = 0; i < nplaces; i++) {
		size_t hl = strlen(places[i].path);
		if (places[i].home && !strncmp(root, places[i].path, hl) && root[hl] == '/' && !strchr(root + hl + 1, '/'))
			snprintf(d->skip, sizeof d->skip, "%s", root + hl + 1);
	}
	d->last_click_row = -1;
	/* Where to start: the folder the Mac names (Standard File's own, when
	 * the application or an earlier dialog of this session set it), else
	 * where this application last chose a file, else the top */
	char last_rel[DESK_FILE_REL], last_name[256], shown[DESK_FILE_REL];
	const char *in;
	int known = hist_find(d->root, d->app, last_rel, last_name), at;
	if (!(ask->dir[0] && fdlg_rel_ok(ask->dir) && (at = place_of(d, ask->dir, &in)) >= -1 && load(d, at, in) == 0) &&
	    !(known && last_rel[0] && (at = place_of(d, last_rel, &in)) >= -1 && load(d, at, in) == 0) &&
	    load(d, -1, "") < 0) {
		free(d);
		return ENOENT;
	}
	/* Open starts on the file chosen last, if it is still here */
	if (!mac_rel(d, d->place, d->rel, shown))
		known = 0;
	for (int i = 0; known && d->kind == DESK_FILE_OPEN && !strcmp(shown, last_rel) && i < d->count; i++)
		if (d->entries[i].usable && !strcmp(d->entries[i].name, last_name)) {
			d->selected = i;
			d->first = i >= LIST_ROWS_OPEN ? i - LIST_ROWS_OPEN / 2 : 0;
			break;
		}
	d->W = 350;
	d->H = ask->kind == DESK_FILE_SAVE ? 250 : 216;
	uint8_t *buf = calloc(d->W, d->H);
	if (!buf) {
		free(d);
		return ENOMEM;
	}
	char title[DESK_TITLE_LEN];
	const char *verb = ask->kind == DESK_FILE_SAVE ? "Save" : "Open";
	if (ask->app[0])
		snprintf(title, sizeof title, "%.30s: %s", ask->app, verb);
	else
		snprintf(title, sizeof title, "%s", verb);
	/* over the Mac's window, a little below its title, on the screen */
	int x = owner->content.x0 + (owner->content.x1 - owner->content.x0 - d->W) / 2;
	int y = owner->content.y0 + 24;
	if (x + d->W > wm_screen->w - 4) x = wm_screen->w - 4 - d->W;
	if (x < 4) x = 4;
	if (y + d->H > wm_screen->h - 4) y = wm_screen->h - 4 - d->H;
	if (y < MENUBAR_H + TITLE_H + 2) y = MENUBAR_H + TITLE_H + 2;
	dialogs[slot] = d;
	d->win = wm_create(d->W, d->H, x, y, title, 0, buf, d->W, NULL, WK_FILE);
	if (!d->win) {
		dialogs[slot] = NULL;
		free(buf);
		free(d);
		return EBUSY;
	}
	if (d->kind == DESK_FILE_SAVE) {
		d->ui.focus = FIELD;
		d->whole = 1;
	} else
		d->ui.focus = LIST;
	draw(d);
	return 0;
}

static void drop(Dlg *d)
{
	Win *w = d->win, *owner = d->owner;
	for (int i = 0; i < FDLG_MAX; i++)
		if (dialogs[i] == d) dialogs[i] = NULL;
	free(d);
	if (w) wm_free_server_window(w);
	if (owner && wm_find(owner->id) == owner) wm_select(owner);
}

void fdlg_cancel(void *cookie, uint32_t id)
{
	for (int i = 0; i < FDLG_MAX; i++)
		if (dialogs[i] && dialogs[i]->cookie == cookie && dialogs[i]->id == id)
			drop(dialogs[i]);
}

void fdlg_owner_gone(void *cookie, Win *owner)
{
	for (int i = 0; i < FDLG_MAX; i++)
		if (dialogs[i] && ((cookie && dialogs[i]->cookie == cookie) || (owner && dialogs[i]->owner == owner))) {
			dialogs[i]->owner = NULL;	/* it is going away: do not select it */
			drop(dialogs[i]);
		}
}

Win *fdlg_for_owner(const Win *owner)
{
	for (int i = 0; i < FDLG_MAX; i++)
		if (dialogs[i] && dialogs[i]->owner == owner)
			return dialogs[i]->win;
	return NULL;
}

int fdlg_entries(const Win *owner, const char **names, int *usable, int max)
{
	for (int i = 0; i < FDLG_MAX; i++)
		if (dialogs[i] && dialogs[i]->owner == owner) {
			const Dlg *d = dialogs[i];
			int n = d->count < max ? d->count : max;
			for (int k = 0; k < n; k++) {
				names[k] = d->entries[k].name;
				usable[k] = d->entries[k].usable;
			}
			return n;
		}
	return -1;
}
