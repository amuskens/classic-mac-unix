/*
 * filedialog.c - the desktop's own Open and Save dialogs for Mac
 * applications (docs/native-file-dialogs.md).
 *
 * A server window over the Mac's window, built from the shared controls.
 * It is laid out as System 7's Standard File dialogs are (the item
 * rectangles of DLOG/DITL -6042 for Open and -6043 for Save, from Inside
 * Macintosh: Files): a modal dialog box without a title bar, the folder
 * menu centred over the list, the volume's name, Eject, Desktop, New
 * Folder, Cancel and the default button on the right, 16-pixel rows in
 * Chicago. Questions (Replace, Allow) are alert boxes over it. The
 * Desktop level lists the places a file can be in: the shared folder (the
 * Mac's "Unix" volume) and those the user can grant (grants.c).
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
#define LIST_ROWS_SAVE 6
#define ROW 16
#define M 7			/* the dialog box's own border, inside our buffer */
#define DLG_W 344		/* Standard File's dialogs: 344 x 166 (Open), 344 x 188 (Save) */
#define DLG_H_OPEN 166
#define DLG_H_SAVE 188
#define UNIX "Unix"		/* the Mac's name for its shared folder's volume */
#define DESKTOP_LEVEL (-2)	/* Dlg.place: the list of places, as System 7's Desktop lists volumes */

enum { POPUP = 1, LIST, FIELD, OK, CANCEL, REPLACE, KEEP, ALLOW, DENY, EJECT, DESKTOP, NEWFOLDER,
       NOTED, CREATE, NOCREATE, FOLDERNAME };
/* Dlg.confirm: the alert box over the dialog */
enum { ASK_REPLACE = 1, ASK_ALLOW, ASK_NOTE, ASK_FOLDER };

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
	char who[48];		/* whom a grant is for, in the question */
	char rel[DESK_FILE_REL];	/* the folder shown, relative to the place */
	char prompt[128], name[32];
	char app[32];		/* the application's name: the history's key */
	Entry entries[MAX_ENTRIES];
	const char *names[MAX_ENTRIES];
	int count, first, selected;
	char pool[POOL];
	/* the folder menu: this folder first, up to its place, then Desktop */
	const char *crumbs[MAX_DEPTH + 3];
	char crumb_pool[DESK_FILE_REL + MAX_DEPTH + 8];
	int ncrumbs;
	UiState ui;
	int whole;		/* the name field's text is selected (typing replaces it) */
	int confirm;		/* ASK_REPLACE the file called name, ASK_ALLOW the place, ... */
	uint32_t asked_ms;	/* ASK_ALLOW: when the question was put up (plat_now_ms) */
	/* Where Standard File's items 1 to 12 are (it[0] unused; an empty
	 * rectangle: not there), and the items an application added to its
	 * customised dialog (fdlg_layout) */
	Rect it[13];
	struct sfl_layout ext;	/* cleaned (sfl_clean) */
	int custom;		/* the application's layout is used */
	char told[DESK_FILE_REL];	/* the selected file the Mac knows of */
	const char *mitems[SFL_ITEMS][SFL_MENU_ITEMS];
	char folder[32];	/* ASK_FOLDER: the new folder's name */
	int folder_whole;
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
	if (place == DESKTOP_LEVEL) {
		/* the places themselves: the shared folder first */
		d->count = 0;
		for (int i = -1; i < d->nplaces; i++) {
			Entry *e = &d->entries[d->count];
			e->name = d->names[d->count] = i < 0 ? UNIX : d->places[i].name;
			e->type = 0;
			e->folder = e->usable = 1;
			d->count++;
		}
		d->rel[0] = 0;
		d->place = place;
		d->first = 0;
		d->selected = d->kind == DESK_FILE_OPEN ? 0 : -1;
		d->crumbs[0] = "Desktop";
		d->ncrumbs = 1;
		return 0;
	}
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
	d->crumbs[d->ncrumbs++] = place < 0 ? UNIX : d->places[place].name;
	d->crumbs[d->ncrumbs++] = "Desktop";
	return 0;
}

/* ------------------------------------------------------------ drawing */

static const Dlg *painting;

/* Small icons, 16 x 16 at (x, y), as in Standard File's list */
static void folder_icon(Surface *s, int x, int y, uint8_t ink, uint8_t fill)
{
	gfx_fill(s, rect_make(x + 1, y + 4, 14, 10), fill);
	gfx_frame(s, rect_make(x + 1, y + 4, 14, 10), ink);
	gfx_hline(s, x + 2, x + 7, y + 2, ink);
	gfx_vline(s, x + 1, y + 3, y + 5, ink);
	gfx_vline(s, x + 7, y + 3, y + 5, ink);
}

static void document_icon(Surface *s, int x, int y, uint8_t ink, uint8_t fill)
{
	gfx_fill(s, rect_make(x + 3, y + 1, 10, 14), fill);
	gfx_frame(s, rect_make(x + 3, y + 1, 10, 14), ink);
	gfx_line(s, x + 9, y + 1, x + 12, y + 4, ink);
	gfx_hline(s, x + 9, x + 13, y + 4, ink);
	gfx_vline(s, x + 9, y + 1, y + 5, ink);
}

static void disk_icon(Surface *s, int x, int y, uint8_t ink, uint8_t fill)
{
	gfx_fill(s, rect_make(x + 1, y + 4, 14, 9), fill);
	gfx_frame(s, rect_make(x + 1, y + 4, 14, 9), ink);
	gfx_hline(s, x + 2, x + 14, y + 9, ink);
	gfx_hline(s, x + 3, x + 5, y + 11, ink);
}

static void desktop_icon(Surface *s, int x, int y, uint8_t ink, uint8_t fill)
{
	gfx_fill(s, rect_make(x + 1, y + 3, 14, 11), fill);
	gfx_frame(s, rect_make(x + 1, y + 3, 14, 11), ink);
	gfx_hline(s, x + 2, x + 14, y + 5, ink);
	gfx_frame(s, rect_make(x + 10, y + 7, 3, 3), ink);
}

/* The icon of what the folder menu or the volume label names */
static void level_icon(Surface *s, const Dlg *d, int level, int x, int y)
{
	int from_end = d->ncrumbs - 1 - level;	/* 0: Desktop, 1: the place */
	if (from_end == 0) desktop_icon(s, x, y, C_BLACK, C_WHITE);
	else if (from_end == 1) disk_icon(s, x, y, C_BLACK, C_WHITE);
	else folder_icon(s, x, y, C_BLACK, C_WHITE);
}

static void paint_row(Surface *s, Rect r, int i, int selected)
{
	const Entry *e = &painting->entries[i];
	int chosen = selected && e->usable;
	uint8_t ink = !e->usable ? C_GRAY4 : chosen ? C_WHITE : C_BLACK;
	uint8_t fill = chosen ? C_BLACK : C_WHITE;
	gfx_fill(s, r, fill);		/* System 7's list: black on white, inverted when chosen */
	if (painting->place == DESKTOP_LEVEL) disk_icon(s, r.x0 + 2, r.y0, ink, fill);
	else if (e->folder) folder_icon(s, r.x0 + 2, r.y0, ink, fill);
	else document_icon(s, r.x0 + 2, r.y0, ink, fill);
	gfx_text(s, r.x0 + 22, r.y0 + 12, e->name, ink, 1);
}

static Rect whole(const Dlg *d) { return rect_make(0, 0, d->W, d->H); }

/* Standard File's item numbers */
enum { I_OK = 1, I_CANCEL, I_HELP, I_VOLUME, I_EJECT, I_DESKTOP, I_LIST, I_POPUP, I_LINE, I_NAME, I_PROMPT, I_NEW };
#define EXTRA 100		/* control ids of the application's items, from here */

/* The items of Standard File's own dialogs (top, left, bottom, right):
 * DITL -6042 (Open) and -6043 (Save) */
static const struct sfl_rect std_open[12] = {
	{135, 252, 155, 332}, {104, 252, 124, 332}, {0}, {8, 235, 24, 337}, {32, 252, 52, 332}, {60, 252, 80, 332},
	{29, 12, 159, 230}, {6, 12, 25, 230}, {91, 251, 92, 333},
};
static const struct sfl_rect std_save[12] = {
	{161, 252, 181, 332}, {130, 252, 150, 332}, {0}, {8, 235, 24, 337}, {32, 252, 52, 332}, {60, 252, 80, 332},
	{29, 12, 127, 230}, {6, 12, 25, 230}, {119, 250, 120, 334}, {157, 15, 173, 227}, {136, 15, 152, 227},
	{88, 252, 108, 332},
};

static Rect mac_rect(struct sfl_rect r)
{
	return rect_make(M + r.left, M + r.top, r.right - r.left, r.bottom - r.top);
}

static void set_items(Dlg *d, const struct sfl_rect std[12], int w, int h)
{
	for (int i = 0; i < 12; i++)
		d->it[i + 1] = mac_rect(std[i]);
	d->W = w + 2 * M;
	d->H = h + 2 * M;
}

static int there(const Dlg *d, int i) { return !rect_empty(d->it[i]); }

/* The application's items from L: what cannot be drawn is left out. The
 * dialog keeps its size. */
static void set_extras(Dlg *d, const struct sfl_layout *l)
{
	d->ext = *l;
	d->ext.width = d->W - 2 * M;
	d->ext.height = d->H - 2 * M;
	sfl_clean(&d->ext);
	for (int i = 0; i < d->ext.nitems; i++)
		for (int k = 1; k <= d->ext.items[i].nmenu; k++)
			d->mitems[i][k - 1] = sfl_menu_text(&d->ext, &d->ext.items[i], k);
}

static Rect extra_rect(const struct sfl_item *x)
{
	return mac_rect(x->r);
}

static Rect list_rect(const Dlg *d)
{
	/* whole rows, as the List Manager shows them */
	Rect r = d->it[I_LIST];
	r.y1 = r.y0 + 2 + (r.y1 - r.y0 - 2) / ROW * ROW;
	return r;
}

/* The name's frame: three pixels around the text item */
static Rect field_rect(const Dlg *d)
{
	return rect_inset(d->it[I_NAME], -3);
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
	if (d->kind != DESK_FILE_SAVE || d->place == -1)
		return NULL;
	if (d->place == DESKTOP_LEVEL)
		return "Open a disk to save on it.";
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

/* The alert box over the dialog, for the question in d->confirm */
static Rect alert_rect(const Dlg *d)
{
	int w = d->confirm == ASK_ALLOW ? 330 : 300;
	int h = d->confirm == ASK_ALLOW ? 122 : d->confirm == ASK_FOLDER ? 92 : 98;
	return rect_make((d->W - w) / 2, (d->H - h) / 2, w, h);
}

static int alert_controls(const Dlg *d, UiControl *c)
{
	Rect a = alert_rect(d);
	int n = 0, by = a.y1 - 32;
	switch (d->confirm) {
	case ASK_ALLOW:
		/* Don't Allow is the default; no key allows (fdlg_event) */
		c[n++] = (UiControl){DENY, UI_BUTTON, rect_make(a.x1 - 196, by, 96, 20), "Don't Allow", .flags = UI_DEFAULT};
		c[n++] = (UiControl){ALLOW, UI_BUTTON, rect_make(a.x1 - 86, by, 70, 20), "Allow"};
		break;
	case ASK_REPLACE:
		c[n++] = (UiControl){KEEP, UI_BUTTON, rect_make(a.x1 - 176, by, 70, 20), "Cancel", .flags = UI_DEFAULT};
		c[n++] = (UiControl){REPLACE, UI_BUTTON, rect_make(a.x1 - 86, by, 70, 20), "Replace"};
		break;
	case ASK_FOLDER:
		c[n++] = (UiControl){FOLDERNAME, UI_FIELD, rect_make(a.x0 + 16, a.y0 + 32, a.x1 - a.x0 - 32, 22)};
		c[n++] = (UiControl){NOCREATE, UI_BUTTON, rect_make(a.x1 - 176, by, 70, 20), "Cancel"};
		c[n++] = (UiControl){CREATE, UI_BUTTON, rect_make(a.x1 - 86, by, 70, 20), "Create",
				     .flags = UI_DEFAULT | (fdlg_mac_name_ok(d->folder) ? 0 : UI_DISABLED)};
		break;
	default:
		c[n++] = (UiControl){NOTED, UI_BUTTON, rect_make(a.x1 - 86, by, 70, 20), "OK", .flags = UI_DEFAULT};
	}
	return n;
}

/* The dialog's own items, at Standard File's places */
static int base_controls(Dlg *d, UiControl *c)
{
	int n = 0, save = d->kind == DESK_FILE_SAVE;
	/* the folder menu: as wide as its name, centred in its item */
	Rect pr = d->it[I_POPUP];
	int w = 22 + gfx_text_width(d->crumbs[0], 1) + 30;
	if (w > pr.x1 - pr.x0) w = pr.x1 - pr.x0;
	c[n++] = (UiControl){POPUP, UI_POPUP, rect_make((pr.x0 + pr.x1 - w) / 2, pr.y0, w, 19), .value = 0,
			     .items = d->crumbs, .count = d->ncrumbs, .flags = UI_BOLD | UI_CLASSIC, .inset = 16};
	c[n++] = (UiControl){LIST, UI_LIST, list_rect(d), .value = d->selected, .items = d->names,
			     .count = d->count, .first = &d->first, .row = paint_row, .rowh = ROW,
			     .flags = UI_CLASSIC};
	if (save)
		c[n++] = (UiControl){FIELD, UI_FIELD, field_rect(d)};
	if (there(d, I_EJECT))
		c[n++] = (UiControl){EJECT, UI_BUTTON, d->it[I_EJECT], "Eject", .flags = UI_DISABLED};
	if (there(d, I_DESKTOP))
		c[n++] = (UiControl){DESKTOP, UI_BUTTON, d->it[I_DESKTOP], "Desktop",
				     .flags = d->place == DESKTOP_LEVEL ? UI_DISABLED : 0};
	if (save && there(d, I_NEW))
		/* "New" and a folder, as System 7.5 labels it: draw() adds them */
		c[n++] = (UiControl){NEWFOLDER, UI_BUTTON, d->it[I_NEW], "",
				     .flags = no_save(d) ? UI_DISABLED : 0};
	const char *ok = opens_folder(d) || !save ? "Open" : "Save";
	c[n++] = (UiControl){CANCEL, UI_BUTTON, d->it[I_CANCEL], "Cancel"};
	c[n++] = (UiControl){OK, UI_BUTTON, d->it[I_OK], ok,
			     .flags = UI_DEFAULT | (ok_enabled(d) ? 0 : UI_DISABLED)};
	/* the application's own items */
	for (int i = 0; i < d->ext.nitems; i++) {
		const struct sfl_item *x = &d->ext.items[i];
		Rect r = extra_rect(x);
		int off = x->flags & SFL_DISABLED ? UI_DISABLED : 0;
		if (x->kind == SFL_CHECK || x->kind == SFL_RADIO) {
			c[n++] = (UiControl){EXTRA + i, x->kind == SFL_CHECK ? UI_CHECK : UI_RADIO,
					     rect_make(r.x0, (r.y0 + r.y1) / 2 - 9, r.x1 - r.x0, 18), x->text,
					     .value = x->value != 0, .flags = UI_BOLD | UI_CLASSIC | off};
		} else if (x->kind == SFL_POPUP && x->nmenu) {
			int tw = x->text[0] ? gfx_text_width(x->text, 1) + 8 : 0;
			unsigned long long dim = 0;
			for (int k = 1; k <= x->nmenu; k++)
				if (!sfl_menu_enabled(&d->ext, x, k)) dim |= 1ULL << (k - 1);
			c[n++] = (UiControl){EXTRA + i, UI_POPUP, rect_make(r.x0 + tw, r.y0, r.x1 - r.x0 - tw, 19),
					     .value = x->value - 1, .items = d->mitems[i], .count = x->nmenu,
					     .flags = UI_BOLD | UI_CLASSIC | off, .dim = dim};
		}
	}
	return n;
}

static int controls(Dlg *d, UiControl *c)
{
	return d->confirm ? alert_controls(d, c) : base_controls(d, c);
}

/* A modal dialog box's border, inside R: white, two black lines, white */
static void box_border(Surface *s, Rect r)
{
	gfx_fill(s, r, C_WHITE);
	gfx_frame(s, rect_inset(r, 2), C_BLACK);
	gfx_frame(s, rect_inset(r, 3), C_BLACK);
}

static void caution(Surface *s, int x, int y)
{
	for (int i = 0; i < 26; i++)
		gfx_hline(s, x + 16 - i / 2, x + 16 + i / 2 + 1, y + i, C_BLACK);
	gfx_fill(s, rect_make(x + 15, y + 7, 2, 10), C_WHITE);
	gfx_fill(s, rect_make(x + 15, y + 20, 2, 2), C_WHITE);
}

/* A line of editable text in frame F: selected whole, or with a caret */
static void edit_text(Surface *s, Rect f, const char *text, int active, int all)
{
	gfx_frame(s, f, C_BLACK);
	Rect clip = s->clip;
	gfx_set_clip(s, rect_isect(clip, rect_inset(f, 3)));
	int end = gfx_text(s, f.x0 + 3, f.y0 + 15, text, C_BLACK, 1);
	if (active && all && text[0]) gfx_invert(s, (Rect){f.x0 + 3, f.y0 + 3, end, f.y1 - 3});
	else if (active) gfx_vline(s, end, f.y0 + 4, f.y1 - 4, C_BLACK);
	gfx_set_clip(s, clip);
}

int fdlg_question(const char *who, const char *place, int room, char first[FDLG_QUESTION], char second[FDLG_QUESTION])
{
	second[0] = 0;
	for (int plain = 0; plain < 2; plain++) {
		const char *w = plain ? "this Mac" : who;
		snprintf(first, FDLG_QUESTION, "Allow %s to use \"%s\"?", w, place);
		if (gfx_text_width(first, 1) <= room)
			return 1;
		snprintf(first, FDLG_QUESTION, "Allow %s to use", w);
		if (gfx_text_width(first, 1) <= room)
			break;
	}
	int n = strlen(place);
	snprintf(second, FDLG_QUESTION, "\"%s\"?", place);
	while (n > 1 && gfx_text_width(second, 1) > room)
		snprintf(second, FDLG_QUESTION, "\"%.*s...\"?", --n, place);
	return 2;
}

static void draw_alert(Surface *s, Dlg *d)
{
	Rect a = alert_rect(d);
	char line[FDLG_QUESTION];
	gfx_frame(s, rect_inset(a, -1), C_BLACK);
	box_border(s, a);
	gfx_set_clip(s, rect_inset(a, 6));
	switch (d->confirm) {
	case ASK_ALLOW: {
		const FilePlace *pl = &d->places[d->place];
		char second[FDLG_QUESTION];
		/* (the text is clipped 6 pixels inside the box) */
		int x = a.x0 + 64, y = a.y0 + 26;
		int lines = fdlg_question(d->who, pl->name, a.x1 - 6 - x, line, second);
		caution(s, a.x0 + 16, a.y0 + 14);
		gfx_text(s, x, y, line, C_BLACK, 1);
		if (lines > 1)
			gfx_text(s, x, y += FONT_HEIGHT, second, C_BLACK, 1);
		wm_draw_text_block(s, x, y + 8, a.x1 - a.x0 - 80,
				   pl->readonly ? "It can then open the files on that disk, until you take this back."
				   : pl->home ? "It can then open and change the files in your home folders, until you take this back."
				   : "It can then open and change the files on that disk, until you take this back.",
				   C_BLACK);
		break;
	}
	case ASK_REPLACE:
		snprintf(line, sizeof line, "Replace existing \"%s\"?", d->name);
		caution(s, a.x0 + 16, a.y0 + 14);
		gfx_text(s, a.x0 + 64, a.y0 + 32, line, C_BLACK, 1);
		break;
	case ASK_FOLDER:
		gfx_text(s, a.x0 + 16, a.y0 + 24, "Name of new folder:", C_BLACK, 1);
		gfx_set_clip(s, whole(d));
		edit_text(s, rect_make(a.x0 + 16, a.y0 + 32, a.x1 - a.x0 - 32, 22), d->folder, 1, d->folder_whole);
		break;
	default:
		caution(s, a.x0 + 16, a.y0 + 14);
		wm_draw_text_block(s, a.x0 + 64, a.y0 + 16, a.x1 - a.x0 - 80, d->error ? d->error : "", C_BLACK);
	}
	gfx_set_clip(s, whole(d));
}

static void draw(Dlg *d)
{
	Surface s;
	surface_init(&s, d->win->buf, d->W, d->H, d->W);
	UiControl c[12 + SFL_ITEMS];
	if (d->kind == DESK_FILE_PLACE) {
		/* the question alone: the window is the alert box */
		draw_alert(&s, d);
		ui_draw(&s, &d->ui, c, alert_controls(d, c));
		wm_damage(d->win, whole(d));
		return;
	}
	box_border(&s, whole(d));
	int save = d->kind == DESK_FILE_SAVE;
	int n = base_controls(d, c);
	UiState quiet = {0};
	const UiState *ui = d->confirm ? &quiet : &d->ui;
	/* the volume: its icon and name, centred in their item */
	const char *vol = d->place >= 0 ? d->places[d->place].name : UNIX;
	Rect v = d->it[I_VOLUME];
	int vw = 18 + gfx_text_width(vol, 1);
	int vx = vw < v.x1 - v.x0 ? (v.x0 + v.x1 - vw) / 2 : v.x0;
	gfx_set_clip(&s, v);
	disk_icon(&s, vx, v.y0, C_BLACK, C_WHITE);
	gfx_text(&s, vx + 18, v.y0 + 12, vol, C_BLACK, 1);
	gfx_set_clip(&s, whole(d));
	/* the grey line over Cancel */
	Rect line = d->it[I_LINE];
	if (there(d, I_LINE))
		gfx_hline(&s, line.x0, line.x1, line.y0, C_GRAY4);
	/* the application's labels and lines */
	for (int i = 0; i < d->ext.nitems; i++) {
		const struct sfl_item *x = &d->ext.items[i];
		Rect r = extra_rect(x);
		uint8_t ink = x->flags & SFL_DISABLED ? C_GRAY4 : C_BLACK;
		gfx_set_clip(&s, r);
		if (x->kind == SFL_LINE)
			gfx_fill(&s, r, C_GRAY4);
		else if (x->kind == SFL_TEXT)
			gfx_text(&s, r.x0, r.y0 + 12, x->text, ink, 1);
		else if (x->kind == SFL_POPUP)
			gfx_text(&s, r.x0, r.y0 + 14, x->text, ink, 1);
		gfx_set_clip(&s, whole(d));
	}
	if (save) {
		/* the list or the name takes the keys: a thick frame, a caret */
		int typing = d->ui.focus == FIELD && !d->ui.popup && !d->confirm;
		if (d->ui.focus == LIST && !d->confirm) {
			gfx_frame(&s, rect_inset(list_rect(d), -3), C_BLACK);
			gfx_frame(&s, rect_inset(list_rect(d), -2), C_BLACK);
		}
		if (there(d, I_PROMPT)) {
			gfx_set_clip(&s, d->it[I_PROMPT]);
			gfx_text(&s, d->it[I_PROMPT].x0, d->it[I_PROMPT].y0 + 12, d->prompt[0] ? d->prompt : "Save as:",
				 C_BLACK, 1);
			gfx_set_clip(&s, whole(d));
		}
		edit_text(&s, field_rect(d), d->name, typing, d->whole);
	}
	painting = d;
	ui_draw(&s, ui, c, n);
	painting = NULL;
	if (!ui->popup)
		level_icon(&s, d, 0, c[0].r.x0 + 4, c[0].r.y0 + 1);
	if (save && there(d, I_NEW)) {
		Rect b = d->it[I_NEW];
		uint8_t ink = no_save(d) ? C_GRAY4 : C_BLACK;
		int w = gfx_text_width("New", 1) + 5 + 16;
		int x = gfx_text(&s, (b.x0 + b.x1 - w) / 2, b.y0 + 14, "New", ink, 1);
		folder_icon(&s, x + 5, b.y0 + 2, ink, C_WHITE);
	}
	if (d->confirm) {
		n = alert_controls(d, c);
		draw_alert(&s, d);
		ui_draw(&s, &d->ui, c, n);
	}
	wm_damage(d->win, whole(d));
}

/* ------------------------------------------------------------ actions */

/* Something went wrong: say so in an alert, as the Mac would */
static void fail(Dlg *d, const char *text)
{
	d->error = text;
	d->confirm = ASK_NOTE;
	d->ui = (UiState){0};
}

static int home_focus(const Dlg *d)
{
	return d->kind == DESK_FILE_SAVE ? FIELD : LIST;
}

/* REL: the file chosen, relative to the place shown */
static void finish(Dlg *d, int status, int replacing, uint32_t type, const char *rel)
{
	char full[DESK_FILE_REL] = "", dir[DESK_FILE_REL];
	if (status == DESK_FILE_OK && d->kind != DESK_FILE_PLACE) {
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

/* Into the folder (or, at the Desktop level, the place) in row I */
static void enter(Dlg *d, int i)
{
	char rel[DESK_FILE_REL];
	int ok;
	if (d->place == DESKTOP_LEVEL)
		ok = load(d, i - 1, "") == 0;
	else
		ok = join(rel, d->rel, d->entries[i].name) && load(d, d->place, rel) == 0;
	if (!ok) {
		fail(d, "That folder cannot be opened.");
		return;
	}
	d->error = NULL;
	if (d->kind == DESK_FILE_SAVE)
		d->ui.focus = FIELD;
}

static void to_desktop(Dlg *d)
{
	if (d->place != DESKTOP_LEVEL)
		load(d, DESKTOP_LEVEL, "");
	d->error = NULL;
	d->ui.focus = LIST;
}

static void up_to(Dlg *d, int levels)
{
	char rel[DESK_FILE_REL];
	if (d->place == DESKTOP_LEVEL)
		return;
	snprintf(rel, sizeof rel, "%s", d->rel);
	for (; levels > 0; levels--) {
		if (!*rel) {
			to_desktop(d);	/* above the place: the Desktop */
			return;
		}
		char *slash = strrchr(rel, '/');
		if (slash) *slash = 0;
		else *rel = 0;
	}
	if (load(d, d->place, rel) < 0 && load(d, d->place, "") < 0 && load(d, -1, "") < 0)
		fail(d, "The shared folder cannot be read.");
	else
		d->error = NULL;
	d->ui.focus = home_focus(d);
}

/* Put up the question that grants the place shown */
static void ask_allow(Dlg *d)
{
	d->confirm = ASK_ALLOW;
	d->ui = (UiState){0};
	d->asked_ms = plat_now_ms();
}

/* The user said no to it. 1 if the dialog answered (d is gone). */
static int refuse_place(Dlg *d)
{
	if (d->kind == DESK_FILE_PLACE) {
		/* the Mac asked by itself: it is not to ask again */
		plat_file_deny(d->cookie, d->places[d->place].name);
		finish(d, DESK_FILE_CANCELLED, 0, 0, "");
		return 1;
	}
	d->confirm = 0;
	d->ui = (UiState){ .focus = home_focus(d) };
	return 0;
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
		ask_allow(d);
		return 0;
	}
	if (plat_file_grant(d->cookie, pl->name) != 0) {
		fail(d, "That place could not be given to the Mac.");
		return 0;
	}
	pl->granted = 1;
	return 1;
}

/* The default button. ALLOWED: the user has just said the Mac may have
 * the place. 1 if the dialog answered (d is gone). */
/* A customised Open dialog: tell the Mac which file is selected, when that
 * changed. Its hook may look at it (Photoshop shows the file's format). */
static void tell_selection(Dlg *d)
{
	char rel[DESK_FILE_REL], full[DESK_FILE_REL] = "";
	if (!d->custom || d->kind != DESK_FILE_OPEN)
		return;
	if (d->selected >= 0 && d->selected < d->count && d->place != DESKTOP_LEVEL &&
	    (d->place < 0 || d->places[d->place].granted)) {
		const Entry *e = &d->entries[d->selected];
		if (e->folder || !e->usable || !join(rel, d->rel, e->name) || !mac_rel(d, d->place, rel, full))
			full[0] = 0;
	}
	if (!strcmp(full, d->told))
		return;
	snprintf(d->told, sizeof d->told, "%s", full);
	plat_file_hit(d->cookie, d->id, SFL_LIST, 0, full);
}

static int choose(Dlg *d, int allowed)
{
	char rel[DESK_FILE_REL], full[DESK_FILE_REL];
	if (opens_folder(d)) {
		enter(d, d->selected);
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
		fail(d, "Use a name of 1 to 31 characters without a colon.");
		return 0;
	}
	if (!place_ready(d, allowed))
		return 0;
	for (int i = 0; i < d->count; i++)
		if (!strcasecmp(d->entries[i].name, d->name)) {
			if (d->entries[i].folder) {
				fail(d, "A folder has that name. Choose another name.");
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

/* New Folder: made by a child that has become the user, in the folder
 * shown, without following a link; then the dialog goes into it. */
static void new_folder(Dlg *d)
{
	char rel[DESK_FILE_REL];
	if (no_save(d) || !fdlg_mac_name_ok(d->folder) || !join(rel, d->rel, d->folder)) {
		fail(d, "Use a name of 1 to 31 characters without a colon.");
		return;
	}
	pid_t pid = fork();
	if (pid == 0) {
		if (plat_file_user())
			_exit(1);
		int fd = open_folder(place_root(d, d->place), d->rel);
		_exit(fd < 0 ? 1 : mkdirat(fd, d->folder, 0755) < 0 ? (errno == EEXIST ? 2 : 1) : 0);
	}
	int status = 0;
	while (pid > 0 && waitpid(pid, &status, 0) < 0 && errno == EINTR)
		;
	if (pid < 0 || !WIFEXITED(status) || WEXITSTATUS(status)) {
		fail(d, pid > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 2
			? "That name is already taken. Choose another name." : "The folder could not be made.");
		return;
	}
	if (load(d, d->place, rel) < 0)
		load(d, d->place, d->rel);
	d->ui.focus = FIELD;
}

/* Typing in the name (Save) or in the new folder's name */
static int field_key(Dlg *d, const struct desk_event *e)
{
	char *text;
	int *all;
	if (d->confirm == ASK_FOLDER) {
		text = d->folder;
		all = &d->folder_whole;
	} else if (!d->confirm && d->kind == DESK_FILE_SAVE && d->ui.focus == FIELD && !d->ui.popup) {
		text = d->name;
		all = &d->whole;
	} else
		return 0;
	if (e->kind != DESK_EV_KEY || !e->value || (e->mods & (DESK_MOD_CTRL | DESK_MOD_META)))
		return 0;
	size_t len = *all ? 0 : strlen(text);
	if (e->ch == 8 || e->ch == 127) {
		if (len) text[len - 1] = 0;
		else text[0] = 0;
	} else if (e->ch >= 0x20 && e->ch < 0x7f && e->ch != ':' && e->ch != '/') {
		if (len >= 31) return 1;
		text[len] = e->ch;
		text[len + 1] = 0;
	} else
		return 0;
	*all = 0;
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
	int cmd = key && (e->mods & DESK_MOD_META);
	if (d->confirm == ASK_ALLOW) {
		/* The question that grants a place. A Mac can bring it at a
		 * moment of its choosing (DESK_FILE_PLACE, or a dialog that
		 * starts in a place) while the user types or clicks in the
		 * Mac, so a key or a click meant for the Mac must not answer
		 * it. Nothing counts until the question has been on the screen
		 * for a second: a second after it was put up, and a second
		 * after its window last came to be in front and painted
		 * (wm_shown_since), whichever is later. That is not when the
		 * Mac asked. The window zooms open first; and a click in the
		 * Mac's window puts that window in front of the question, the
		 * next one brings the question back (plat_event), and the one
		 * after that would land on a question nobody has looked at.
		 * The same after the overview, a private panel or a dark
		 * screen. The second is counted to the event's own time: the
		 * kernel's where the input device gives it, so a key pressed
		 * before the question came counts for nothing however late it
		 * is read. No key allows: Return, Enter and Escape refuse,
		 * when newly pressed. Allow takes a click, pressed and let go
		 * on the button, both after that second (a press that came
		 * too early never reaches the controls, so its release does
		 * nothing). */
		int input = e->kind == DESK_EV_KEY || e->kind == DESK_EV_MOUSE_DOWN || e->kind == DESK_EV_MOUSE_UP ||
			    e->kind == DESK_EV_MOUSE_MOVE || e->kind == DESK_EV_SCROLL;
		uint32_t since;
		if (input && (!wm_shown_since(d->win, &since) || (int32_t)(e->time_ms - since) < FDLG_ARM_MS ||
			      (int32_t)(e->time_ms - d->asked_ms) < FDLG_ARM_MS)) {
			/* nor does a press held from before the question
			 * was hidden count when it is let go */
			if (d->ui.pressed) {
				d->ui.pressed = 0;
				draw(d);
			}
			return;
		}
		if (e->kind == DESK_EV_KEY) {
			if (e->value == 1 && (e->ch == 27 || (e->ch == '.' && cmd) || e->code == 28 || e->code == 96) &&
			    !refuse_place(d))
				draw(d);
			return;
		}
	}
	if (key && (e->ch == 27 || (e->ch == '.' && cmd))) {
		if (d->confirm) {
			d->confirm = 0;
			d->ui = (UiState){ .focus = home_focus(d) };
			draw(d);
		} else
			finish(d, DESK_FILE_CANCELLED, 0, 0, "");
		return;
	}
	/* Standard File's keys: Command-D the Desktop, Command-Up the
	 * folder above, Command-N a new folder */
	if (cmd && !d->confirm && !d->ui.popup) {
		if (e->ch == 'd' || e->ch == 'D') {
			to_desktop(d);
			draw(d);
			tell_selection(d);
			return;
		}
		if (e->code == 103) {
			up_to(d, 1);
			draw(d);
			tell_selection(d);
			return;
		}
		if ((e->ch == 'n' || e->ch == 'N') && d->kind == DESK_FILE_SAVE && !no_save(d)) {
			e->kind = DESK_EV_KEY;
			goto folder_question;
		}
	}
	/* Tab: between the list and the name, and nowhere else */
	if (e->kind == DESK_EV_KEY && e->code == 15 && !d->confirm && !d->ui.popup) {
		if (e->value && d->kind == DESK_FILE_SAVE) {
			d->ui.focus = d->ui.focus == FIELD ? LIST : FIELD;
			d->whole = 1;
			draw(d);
		}
		return;
	}
	if (field_key(d, e)) {
		draw(d);
		return;
	}
	UiControl c[12 + SFL_ITEMS];
	int n = controls(d, c);
	int hit = ui_event(&d->ui, c, n, whole(d), e);
	if (hit >= EXTRA && hit < EXTRA + d->ext.nitems) {
		/* The application's item: its dialog hook, in the Mac, decides
		 * what that does, and the Mac sends the items again. A menu
		 * shows the choice at once. */
		struct sfl_item *x = &d->ext.items[hit - EXTRA];
		if (x->kind == SFL_POPUP)
			x->value = d->ui.value + 1;
		d->ui.focus = home_focus(d);
		plat_file_hit(d->cookie, d->id, x->number, x->kind == SFL_POPUP ? x->value : 0, d->name);
		draw(d);
		return;
	}
	switch (hit) {
	case 0:
		return;
	case -1:
		break;
	case POPUP:
		if (d->ui.value > 0)
			up_to(d, d->ui.value);
		break;
	case DESKTOP:
		to_desktop(d);
		break;
	case NEWFOLDER:
	folder_question:
		snprintf(d->folder, sizeof d->folder, "untitled folder");
		d->folder_whole = 1;
		d->confirm = ASK_FOLDER;
		d->ui = (UiState){ .focus = FOLDERNAME };
		break;
	case CREATE:
		d->confirm = 0;
		d->ui = (UiState){ .focus = FIELD };
		new_folder(d);
		break;
	case NOCREATE:
	case NOTED:
		d->confirm = 0;
		d->ui = (UiState){ .focus = home_focus(d) };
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
		if (d->kind == DESK_FILE_PLACE) {
			/* mounted before the answer: the Mac lists it at once */
			int err = plat_file_grant(d->cookie, d->places[d->place].name);
			finish(d, err ? DESK_FILE_CANCELLED : DESK_FILE_OK, 0, 0, "");
			return;
		}
		d->confirm = 0;
		d->ui = (UiState){ .focus = home_focus(d) };
		if (choose(d, 1)) return;
		break;
	case DENY:
		if (refuse_place(d)) return;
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
	tell_selection(d);
}

/* ------------------------------------------------------- the server's side */

static int text_ok(const char *s, size_t cap)
{
	return memchr(s, 0, cap) != NULL;
}

static struct {
	void *cookie;
	struct desk_file_layout l;
} pending;	/* a layout whose DESK_FILE_ASK has not come yet */

void fdlg_layout(void *cookie, const struct desk_file_layout *l)
{
	for (int i = 0; i < FDLG_MAX; i++)
		if (dialogs[i] && dialogs[i]->cookie == cookie && dialogs[i]->id == l->id) {
			/* an open dialog: its items changed; where they are does not */
			Dlg *d = dialogs[i];
			if (d->kind == DESK_FILE_PLACE || l->l.nitems > SFL_ITEMS)
				return;
			set_extras(d, &l->l);
			if (d->ui.popup >= EXTRA) d->ui.popup = 0;
			draw(d);
			return;
		}
	pending.cookie = cookie;
	pending.l = *l;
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
	if (ask->kind != DESK_FILE_OPEN && ask->kind != DESK_FILE_SAVE && ask->kind != DESK_FILE_PLACE)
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
	if (ask->kind == DESK_FILE_SAVE) set_items(d, std_save, DLG_W, DLG_H_SAVE);
	else set_items(d, std_open, DLG_W, DLG_H_OPEN);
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
	if (ask->kind == DESK_FILE_PLACE) {
		/* The Mac looked into a place it does not have: only the
		 * question. A place it has already is mounted and answered. */
		int at = -1;
		for (int i = 0; i < nplaces; i++)
			if (!strcmp(places[i].name, ask->name)) at = i;
		if (at < 0) {
			free(d);
			return ENOENT;
		}
		if (places[at].granted) {
			int err = plat_file_grant(cookie, places[at].name);
			plat_file_answer(cookie, ask->id, err ? DESK_FILE_CANCELLED : DESK_FILE_OK, 0, 0, "");
			free(d);
			return 0;
		}
		d->place = at;
		ask_allow(d);
		d->W = 330;
		d->H = 122;
		uint8_t *q = calloc(d->W, d->H);
		int qx = owner->content.x0 + (owner->content.x1 - owner->content.x0 - d->W) / 2;
		int qy = owner->content.y0 + (owner->content.y1 - owner->content.y0 - d->H) / 3;
		if (qx + d->W > wm_screen->w - 4) qx = wm_screen->w - 4 - d->W;
		if (qx < 4) qx = 4;
		if (qy < MENUBAR_H + 2) qy = MENUBAR_H + 2;
		if (q) d->win = wm_create(d->W, d->H, qx, qy, "Allow", DESK_WF_NOCLOSE, q, d->W, NULL, WK_FILE);
		if (!d->win) {
			free(q);
			free(d);
			return q ? EBUSY : ENOMEM;
		}
		dialogs[slot] = d;
		draw(d);
		return 0;
	}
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
	/* the application's customised dialog, if macbox sent one for this request */
	if (pending.cookie == cookie && pending.l.id == ask->id &&
	    sfl_ok(&pending.l.l, ask->kind == DESK_FILE_SAVE) && pending.l.l.width + 2 * M + 8 <= wm_screen->w &&
	    pending.l.l.height + 2 * M + MENUBAR_H + 6 <= wm_screen->h) {
		set_items(d, pending.l.l.std, pending.l.l.width, pending.l.l.height);
		set_extras(d, &pending.l.l);
		d->custom = 1;
	}
	pending.cookie = NULL;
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
	/* over the Mac's window as the Mac centres a dialog on its screen:
	 * in the middle, a third of the spare height above it */
	int x = owner->content.x0 + (owner->content.x1 - owner->content.x0 - d->W) / 2;
	int y = owner->content.y0 + (owner->content.y1 - owner->content.y0 - d->H) / 3;
	if (x + d->W > wm_screen->w - 4) x = wm_screen->w - 4 - d->W;
	if (x < 4) x = 4;
	if (y + d->H > wm_screen->h - 4) y = wm_screen->h - 4 - d->H;
	if (y < MENUBAR_H + 2) y = MENUBAR_H + 2;
	dialogs[slot] = d;
	d->win = wm_create(d->W, d->H, x, y, title, DESK_WF_NOCLOSE, buf, d->W, NULL, WK_FILE);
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
	tell_selection(d);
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
	if (cookie && pending.cookie == cookie)
		pending.cookie = NULL;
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
