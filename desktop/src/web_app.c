/*
 * web_app.c - Expedition, the application: one window on the web.
 *
 *   deskweb [ADDRESS or FILE]
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include "clip.h"
#include "deskc.h"
#include "web.h"
#include "web_confine.h"
#include "wm.h"

/* A quarter of what is free, so that a Mac started next still fits. */
static long memory_budget(void)
{
	long kb = 0;
	char line[128];
	FILE *f = fopen("/proc/meminfo", "r");
	if (f) {
		while (fgets(line, sizeof line, f))
			if (sscanf(line, "MemAvailable: %ld", &kb) == 1) break;
		fclose(f);
	}
	long bytes = kb ? kb * 256 : 2L << 20;
	return bytes < (512L << 10) ? 512L << 10 : bytes > (6L << 20) ? 6L << 20 : bytes;
}

enum { IDLE, PAGE, IMAGE, SHEET };

static Web web;
static WebFetch fetch;
static int what = IDLE, image, want_images;
static unsigned gen;	/* the document a picture or sheet is fetched for */
static int moves;	/* times that one was sent on to another host */
static DeskWin *win;

/* The download under way, if any: one at a time, beside the page's
 * fetches, written as it comes to a ".part" file in Downloads/Expedition
 * and renamed when all of it is there. */
static WebFetch dl;
static int dl_fd = -1;
static char dl_name[80], dl_part[640];
static long long dl_shown = -1, dl_checked;
/* A download stops when the disk it is written to would have less than
 * this left: the home folder is on the system's own disk. */
#define DL_RESERVE (8LL << 20)

static void paste(void)
{
	unsigned char *buf = malloc(DESK_CLIP_MSG_MAX);
	if (!buf) return;
	int n = desk_get_clip(win->conn, buf, DESK_CLIP_MSG_MAX);
	if (n > 0 && !clip_check(buf, n)) {
		struct desk_clip *m = (void *)buf;
		unsigned char *p = (void *)(m + 1);
		for (int j = 0; j < m->count; j++) {
			struct desk_flavor f;
			memcpy(&f, p, sizeof f);
			p += sizeof f;
			if (f.type == DESK_CLIP_TEXT) web_paste(&web, (const char *)p, f.len);
			p += (f.len + 3) & ~3u;
		}
	}
	free(buf);
}

/* The folders Expedition writes in, made at the start: once it is confined
 * it can make files in them and no folders anywhere. ~/.config/expedition
 * only the user can read. */
static void make_folders(void)
{
	char path[480];
	const char *home = getenv("HOME");
	if (!home || home[0] != '/' || strlen(home) > 400) return;
	snprintf(path, sizeof path, "%s/.config", home);
	mkdir(path, 0700);
	snprintf(path, sizeof path, "%s/.config/expedition", home);
	mkdir(path, 0700);
	snprintf(path, sizeof path, "%s/Downloads", home);
	mkdir(path, 0755);
	/* A folder of its own there: the one place of the user's it can read
	 * and write, so that it reaches no download of another program. */
	snprintf(path, sizeof path, "%s/" WEB_SAVE_DIR, home);
	mkdir(path, 0755);
}

/* ~/.config/expedition/NAME */
static int config_path(char *path, size_t size, const char *name)
{
	const char *home = getenv("HOME");
	if (!home || home[0] != '/' || strlen(home) > 400) return -1;
	snprintf(path, size, "%s/.config/expedition/%s", home, name);
	return 0;
}

/* The bookmarks file was not read whole (too large, or memory ran
 * out): it is not written over, or what was not read would be lost. */
static int bookmarks_part;
enum { BOOKMARKS_MAX = 256 << 10 };

/* Not read, and not written over, when Expedition should be confined and
 * is not: a page that took over an earlier run could have written the
 * file. */
static void load_bookmarks(void)
{
	char path[512];
	if (web_confine_state() == WEB_CONFINE_FAILED) return;
	if (config_path(path, sizeof path, "bookmarks")) return;
	FILE *f = fopen(path, "r");
	if (!f) return;
	size_t cap = 4096, n = 0;
	char *buf = malloc(cap);
	while (buf) {
		if (n == cap) {
			char *p = cap > BOOKMARKS_MAX ? NULL : realloc(buf, cap * 2);
			if (!p) break;
			buf = p;
			cap *= 2;
		}
		size_t got = fread(buf + n, 1, cap - n, f);
		if (!got) break;
		n += got;
	}
	if (!buf || n > BOOKMARKS_MAX || !feof(f)) bookmarks_part = 1;
	fclose(f);
	if (buf) web_set_bookmarks(&web, buf, n > BOOKMARKS_MAX ? BOOKMARKS_MAX : n);
	free(buf);
}

/* Written whole to a new file that then takes the old one's place. */
static void save_bookmarks(void)
{
	char path[512], tmp[540];
	if (web_confine_state() == WEB_CONFINE_FAILED) {
		web_set_status(&web, "Bookmarks are neither read nor kept while Expedition is not confined.");
		return;
	}
	if (bookmarks_part) {
		web_set_status(&web, "The bookmarks file is too large to be written again: the change lasts until Expedition quits.");
		return;
	}
	if (config_path(path, sizeof path, "bookmarks")) return;
	snprintf(tmp, sizeof tmp, "%s.new", path);
	FILE *f = fopen(tmp, "w");
	const char *text = web_bookmarks(&web);
	if (!f || fwrite(text, 1, strlen(text), f) != strlen(text) || fclose(f)) {
		if (f) unlink(tmp);
		web_set_status(&web, "The bookmarks could not be kept.");
		return;
	}
	rename(tmp, path);
}

/* ~/.config/expedition/prefs: a name and a value on each line. Today
 * there is one, "pictures off" or "pictures on". Like the bookmarks it is
 * a file this program wrote when it last ran: read only once Expedition
 * is confined, and neither read nor written when it should be and is
 * not. */
static void load_prefs(void)
{
	char path[512], buf[1024];
	if (web_confine_state() == WEB_CONFINE_FAILED) return;
	if (config_path(path, sizeof path, "prefs")) return;
	FILE *f = fopen(path, "r");
	if (!f) return;
	size_t n = fread(buf, 1, sizeof buf, f);
	fclose(f);
	web_set_prefs(&web, buf, n);
}

static void save_prefs(void)
{
	char path[512], tmp[540], buf[256];
	size_t n = web_prefs(&web, buf, sizeof buf);
	if (web_confine_state() == WEB_CONFINE_FAILED) return;	/* the choice holds until Expedition quits */
	if (config_path(path, sizeof path, "prefs")) return;
	snprintf(tmp, sizeof tmp, "%s.new", path);
	FILE *f = fopen(tmp, "w");
	if (!f || fwrite(buf, 1, n, f) != n || fclose(f)) {
		if (f) unlink(tmp);
		return;	/* the choice still holds until Expedition quits */
	}
	rename(tmp, path);
}

/* The page in view, into Expedition's folder in ~/Downloads: under a name
 * not yet taken there (Save), or under as (Save As), which must not be
 * taken. 0 once saved. */
static int save_page(const char *as)
{
	char name[WEB_SAVE_NAME], dir[480], path[800], text[sizeof web.status];
	size_t n = 0;
	const char *data = web_saved(&web, &n, name, sizeof name);
	if (!data) return -1;
	if (as) snprintf(name, sizeof name, "%s", as);
	const char *home = getenv("HOME");
	if (!home || home[0] != '/' || strlen(home) > 400) {
		web_set_status(&web, "There is no home folder to save in.");
		return -1;
	}
	snprintf(dir, sizeof dir, "%s/" WEB_SAVE_DIR, home);
	const char *dot = strrchr(name, '.');
	int stem = dot && dot != name ? (int)(dot - name) : (int)strlen(name);
	int fd = -1;
	for (int i = 1; i < (as ? 2 : 100) && fd < 0; i++) {
		if (i == 1) snprintf(path, sizeof path, "%s/%s", dir, name);
		else snprintf(path, sizeof path, "%s/%.*s %d%s", dir, stem, name, i, name + stem);
		fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0644);
		if (fd < 0 && errno != EEXIST) break;
	}
	if (fd < 0 && as && errno == EEXIST) {
		/* nothing is written over: the field stays open for another name */
		snprintf(text, sizeof text, "Downloads/Expedition already has \"%.100s\". Type another name, or Esc.", as);
		web_set_status(&web, text);
		return -1;
	}
	if (fd < 0) {
		snprintf(text, sizeof text, "Could not save in Downloads/Expedition: %s.", strerror(errno));
		web_set_status(&web, text);
		return -1;
	}
	size_t done = 0;
	while (done < n) {
		ssize_t k = write(fd, data + done, n - done);
		if (k <= 0) break;
		done += (size_t)k;
	}
	if (close(fd) || done < n) {
		unlink(path);
		web_set_status(&web, "Could not save: the disk may be full.");
		return -1;
	}
	snprintf(text, sizeof text, "Saved in Downloads/Expedition as \"%.100s\".", strrchr(path, '/') + 1);
	web_set_status(&web, text);
	return 0;
}

/* Downloads/Expedition/NAME, or NULL if there is no home folder. */
static const char *save_dir(char *dir, size_t size)
{
	const char *home = getenv("HOME");
	if (!home || home[0] != '/' || strlen(home) > 400) return NULL;
	snprintf(dir, size, "%s/" WEB_SAVE_DIR, home);
	return dir;
}

/* NAME, or "STEM 2.EXT" and so on: the i-th name to try for a file. */
static void nth_name(char *out, size_t size, const char *dir, const char *name, int i, const char *suffix)
{
	const char *dot = strrchr(name, '.');
	int stem = dot && dot != name ? (int)(dot - name) : (int)strlen(name);
	if (i == 1) snprintf(out, size, "%s/%s%s", dir, name, suffix);
	else snprintf(out, size, "%s/%.*s %d%s%s", dir, stem, name, i, name + stem, suffix);
}

static void dl_status(const char *fmt, const char *name, long long k)
{
	char text[sizeof web.status];
	snprintf(text, sizeof text, fmt, name, k);
	web_set_status(&web, text);
}

/* The status line during a download, when no page is on its way: every
 * 16 K at most, so that a slow Mac does not spend its time drawing. */
static int dl_progress(int force)
{
	char text[sizeof web.status];
	if (dl_fd < 0 || web.loading || (!force && dl.got - dl_shown < (16 << 10))) return 0;
	dl_shown = dl.got;
	long long k = (dl.got + 512) >> 10;
	if (dl.length > 0 && dl.got <= dl.length)
		snprintf(text, sizeof text, "Downloading \"%.60s\": %lld K of %lld K. Command-. stops it.", dl_name, k,
			 (dl.length + 512) >> 10);
	else snprintf(text, sizeof text, "Downloading \"%.60s\": %lld K. Command-. stops it.", dl_name, k);
	web_set_status(&web, text);
	return 1;
}

/* The download is over: kept under its name if all of it came, else
 * its part removed, and the status line says which. */
static void dl_end(int stopped)
{
	char dir[480], path[640];
	int ok = !stopped && !dl.error[0] && !dl.truncated && !dl.sink_error;
	if (dl_fd >= 0 && close(dl_fd) && ok) {
		dl.sink_error = errno;
		ok = 0;
	}
	dl_fd = -1;
	desk_extra_fd[1] = -1;
	web.downloading = 0;
	int kept = 0;
	if (ok && save_dir(dir, sizeof dir)) {
		/* the first name not yet taken: renameat2 replaces nothing */
		for (int i = 1; i < 100 && !kept; i++) {
			nth_name(path, sizeof path, dir, dl_name, i, "");
#ifdef SYS_renameat2
			if (!syscall(SYS_renameat2, AT_FDCWD, dl_part, AT_FDCWD, path, 1 /* RENAME_NOREPLACE */)) kept = 1;
			else if (errno == EEXIST) continue;
			else if (errno != EINVAL && errno != ENOSYS) break;
#endif
			struct stat st;
			if (lstat(path, &st) && errno == ENOENT && !rename(dl_part, path)) kept = 1;
		}
	}
	if (kept) dl_status("Downloaded \"%.100s\" into Downloads/Expedition (%lld K).", strrchr(path, '/') + 1, (dl.got + 512) >> 10);
	else {
		unlink(dl_part);
		if (stopped) dl_status("The download of \"%.100s\" was stopped.", dl_name, 0);
		else if (dl.sink_error == ENOSPC || dl.sink_error == EDQUOT)
			dl_status("The download of \"%.100s\" was stopped: the disk is almost full.", dl_name, 0);
		else if (dl.sink_error == EFBIG) dl_status("The download of \"%.100s\" was stopped: Expedition keeps no file larger than 1 GB.", dl_name, 0);
		else if (dl.sink_error) dl_status("The download of \"%.100s\" could not be written to the disk.", dl_name, 0);
		else if (dl.error[0]) {
			char text[sizeof web.status];
			snprintf(text, sizeof text, "The download of \"%.60s\" failed: %.120s", dl_name, dl.error);
			web_set_status(&web, text);
		} else if (ok) dl_status("The download of \"%.100s\" could not be kept in Downloads/Expedition.", dl_name, 0);
		else dl_status("The download of \"%.100s\" broke off before all of it came.", dl_name, 0);
	}
	web_fetch_stop(&dl);
}

/* Is there room on the disk for more? Asked every 256 K. A file system
 * that gives no size (ramfs, as when the Mac runs from its initramfs)
 * says nothing about its room, and is not taken to be full. */
static int dl_room(void)
{
	struct statfs fs;
	if (dl.got - dl_checked < (256 << 10)) return 1;
	dl_checked = dl.got;
	if (fstatfs(dl_fd, &fs) || !fs.f_blocks) return 1;
	return (long long)fs.f_bavail * (long long)fs.f_bsize > DL_RESERVE;
}

static void dl_read(void)
{
	if (dl_fd < 0) return;
	if (web_fetch_read(&dl)) {
		dl_end(0);
		return;
	}
	if (!dl_room()) {
		dl.sink_error = ENOSPC;
		dl_end(0);
	}
}

/* A file the page's fetch brought, to keep: its part file is made, what
 * came is written to it, and the rest follows there while pages are read.
 * The page in view stays. 0 if the fetch became a download (or ended, with
 * the reason in the status line). */
static void dl_begin(WebFetch *f)
{
	char dir[480], name[80];
	web_download_name(f->url, f->disposition, name, sizeof name);
	web_stopped(&web);
	if (dl_fd >= 0) {
		web_fetch_stop(f);
		dl_status("\"%.80s\" was not downloaded: another download is under way. Command-. stops that one.", name, 0);
		return;
	}
	if (!save_dir(dir, sizeof dir)) {
		web_fetch_stop(f);
		web_set_status(&web, "There is no home folder to download into.");
		return;
	}
	int fd = -1;
	for (int i = 1; i < 100 && fd < 0; i++) {
		nth_name(dl_part, sizeof dl_part, dir, name, i, ".part");
		fd = open(dl_part, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
		if (fd < 0 && errno != EEXIST) break;
	}
	if (fd < 0) {
		char text[sizeof web.status];
		snprintf(text, sizeof text, "Could not download into Downloads/Expedition: %s.", strerror(errno));
		web_fetch_stop(f);
		web_set_status(&web, text);
		return;
	}
	dl = *f;
	memset(f, 0, sizeof *f);
	f->pid = f->fd = f->sink = -1;
	f->done = 1;
	snprintf(dl_name, sizeof dl_name, "%s", name);
	dl_fd = fd;
	dl_shown = -1;
	dl_checked = 0;
	web.downloading = 1;
	if (web_fetch_sink(&dl, fd) || (!dl.done && web_fetch_keep(&dl))) {
		dl_end(0);
		return;
	}
	if (dl.done) {
		dl_end(0);
		return;
	}
	desk_extra_fd[1] = dl.fd;
	dl_progress(1);
}

/* Should the page's reply in hand be kept as a file? Not the source of a
 * page, a file of this computer, or an error the server sends. */
static int dl_wanted(const WebFetch *f)
{
	if (web.req.source || web_url_scheme(f->url) == WEB_FILE || f->error[0] || f->status >= 400 || f->moved[0]) return 0;
	return web_download_wanted(f->type, f->disposition, f->buf + f->body, f->n - f->body, f->url);
}

static void stop_fetch(void)
{
	if (what != IDLE) web_fetch_stop(&fetch);
	what = IDLE;
	desk_extra_fd[0] = -1;
}

/* Start fetching a style sheet or a picture of the page. Only one of the
 * page's own site is fetched with its cookies: another site learns that
 * the picture was asked for, but not by whom it has seen before. Such a
 * fetch does not follow a redirection to another host; deliver asks here
 * again for the address it was sent on to, which has the cookies only if
 * it is of the page's site too. 0, or -1 if it could not be started. */
static int start_part(int kind, const char *url)
{
	int own = web_wants_cookies(&web, url);
	/* a name and a password given for the server go with its pictures too */
	if (web_fetch_start(&fetch, url, NULL, kind == SHEET ? "text/css,*/*;q=0.1" : "image/png,image/jpeg,image/gif,image/bmp;q=0.8,*/*;q=0.1",
			    (size_t)web.budget / (kind == SHEET ? 8 : 4), own ? WEB_COOKIES_HOST : WEB_NO_COOKIES, web_login_for(&web, url)))
		return -1;
	what = kind;
	return 0;
}

/* Hand a finished fetch to the view. Returns WEB_* flags. */
static int deliver(void)
{
	int was = what, flags = WEB_REDRAW;
	char url[WEB_URL_MAX], moved[WEB_URL_MAX], type[sizeof fetch.type], why[sizeof fetch.error + 40];
	size_t n = 0;
	what = IDLE;
	desk_extra_fd[0] = -1;
	snprintf(url, sizeof url, "%s", fetch.url);
	snprintf(moved, sizeof moved, "%s", fetch.moved);
	snprintf(type, sizeof type, "%s", fetch.type);
	snprintf(why, sizeof why, "%s", fetch.error);
	int status = fetch.status, partial = fetch.truncated;
	if (was == PAGE && status == 401 && fetch.realm[0] && !web.req.source && !why[0]) {
		/* the server asks for a name and a password: Expedition's own
		 * page asks the user, for the server the reply came from */
		char realm[sizeof fetch.realm];
		snprintf(realm, sizeof realm, "%s", fetch.realm);
		int digest = fetch.digest;
		web_fetch_stop(&fetch);
		return flags | web_login_asked(&web, url, realm, digest);
	}
	if (was == PAGE && fetch.head && dl_wanted(&fetch)) {
		/* all of a file to keep came at once */
		dl_begin(&fetch);
		return flags;
	}
	char *body = why[0] ? NULL : web_fetch_take(&fetch, &n);
	web_fetch_stop(&fetch);
	if (was == IMAGE || was == SHEET) {
		/* the page may have changed meanwhile (Back to a page in hand) */
		if (gen == web.gen) {
			/* sent on to another host: fetched from there, a few times at most */
			int to = web_url_scheme(moved);
			if ((to == WEB_HTTP || to == WEB_HTTPS) && !why[0] && moves++ < 5 && !start_part(was, moved)) {
				free(body);
				if (fetch.done) return flags | deliver();
				desk_extra_fd[0] = fetch.fd;
				return flags;
			}
			int ok = status < 400 && !moved[0];
			if (was == IMAGE) web_image(&web, image, ok ? (const uint8_t *)body : NULL, n);
			else flags |= web_sheet(&web, image, ok ? body : NULL, n);
		}
		free(body);
		return flags;
	}
	if (!why[0] && status >= 400 && !n) snprintf(why, sizeof why, "The server answered with error %d.", status);
	if (why[0]) {
		free(body);
		return web_failed(&web, web.req.url, why);
	}
	return web_page(&web, url, type, body, n, partial);
}

static int start_page(void)
{
	stop_fetch();
	want_images = 0;
	if (web_fetch_start(&fetch, web.req.url, web.req.post, NULL, (size_t)web.budget / 2, WEB_COOKIES, web_login_for(&web, web.req.url)))
		return web_failed(&web, web.req.url, fetch.error);
	fetch.sniff = !web.req.source;
	what = PAGE;
	if (fetch.done) return deliver();	/* a file: it is all here */
	desk_extra_fd[0] = fetch.fd;
	return 0;
}

/* The next style sheet or picture of the page, if no fetch is under way.
 * A file is read at once: then on to the next. */
static int start_image(void)
{
	char url[WEB_URL_MAX];
	int flags = 0;
	while (what == IDLE && want_images) {
		/* Style sheets before pictures: they may hide some. */
		if ((image = web_next_sheet(&web, url, sizeof url)) >= 0) {
			gen = web.gen;
			moves = 0;
			if (start_part(SHEET, url)) {
				flags |= web_sheet(&web, image, NULL, 0);
				continue;
			}
			if (fetch.done) {
				flags |= deliver();
				continue;
			}
			desk_extra_fd[0] = fetch.fd;
			web_set_status(&web, "Fetching the style sheets...");
			return flags | WEB_REDRAW;
		}
		image = web_next_image(&web, url, sizeof url);
		gen = web.gen;
		if (image < 0) {
			want_images = 0;
			if (!dl_progress(1)) web_set_status(&web, "");
			return flags | WEB_REDRAW;
		}
		moves = 0;
		if (start_part(IMAGE, url)) {
			web_image(&web, image, NULL, 0);
			continue;
		}
		if (fetch.done) {
			flags |= deliver();
			continue;
		}
		desk_extra_fd[0] = fetch.fd;
		web_set_status(&web, "Fetching pictures...");
		return flags | WEB_REDRAW;
	}
	return flags;
}

/* What the helper is doing, for the status line. Returns 1 if it changed. */
static int progress(void)
{
	char text[sizeof web.status];
	if (what != PAGE) return 0;
	if (fetch.head) snprintf(text, sizeof text, "Receiving the page: %lu K", (unsigned long)((fetch.n - fetch.body + 512) >> 10));
	else if (fetch.stage[0]) snprintf(text, sizeof text, "%s", fetch.stage);
	else return 0;
	if (!strcmp(text, web.status)) return 0;
	web_set_status(&web, text);
	return 1;
}

/* A file named on the command line, as an address: a name that is not an
 * address but is a file here, wherever the program was started. Finder
 * opens web pages so. It is that file, whatever its name would mean in an
 * address (a '?', a '#', a '%'): web_url_file escapes them. */
static const char *named_file(const char *arg, char *url, size_t size)
{
	char real[PATH_MAX];
	struct stat st;
	if (strstr(arg, "://") || !strncmp(arg, "about:", 6) || !strncmp(arg, "view-source:", 12)) return arg;
	if (stat(arg, &st) || !S_ISREG(st.st_mode) || !realpath(arg, real) || web_url_file(real, url, size)) return arg;
	return url;
}

int desk_web_main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "--confine-test")) return web_confine_test(argc, argv);
	signal(SIGUSR1, SIG_IGN);
	signal(SIGPIPE, SIG_IGN);
	/* Confinement, part one (web_confine.c): the terminal it was started
	 * from is let go, and the process that will start the network helper
	 * is made, while this one has nothing for it to inherit. */
	web_confine_descriptors();
	make_folders();
	web_fetch_init();
	web_confine_start(web_fetch_helper(), web_fetch_jar());
	web_home_notice = web_confine_notice();
	DeskConn c;
	if (desk_connect(&c, WEB_NAME) < 0) return 1;
	/* The desktop is root and does much for its clients. This one gives
	 * up all of that but one window and the clipboard while it is in
	 * front (restrict.h), before it opens the window. */
	if (desk_restrict(&c) < 0) return 1;
	palette_init();
	desk_appearance_events = 1;
	int w = c.screen_w - 16, h = c.screen_h - c.menubar_h - TITLE_H - 50;
	if (w > 620) w = 620;
	if (h > 440) h = 440;
	win = desk_window(&c, w, h, -1, -1, WEB_NAME, DESK_WF_ZOOM | DESK_WF_GROW | DESK_WF_BROWSER);
	if (!win) return 1;
	/* File: the desktop puts these in its own File menu, after its New
	 * Window, and About in the Apple menu (docs/sdk.md, "Menus"). Sent
	 * once: picks come back as DESK_EV_MENU, to web_event. */
	static const DeskMenuItem file_menu[] = {
		{"Open Location...", WEB_MENU_LOCATION, 'L', DESK_MI_ENABLED},
		{"Save", WEB_MENU_SAVE, 'S', DESK_MI_ENABLED},
		{"Save As...", WEB_MENU_SAVE_AS, 0, DESK_MI_ENABLED},
		{"-"},
		{"About Expedition...", WEB_MENU_ABOUT, 0, DESK_MI_ENABLED | DESK_MI_ABOUT},
	};
	desk_menu(win, 0, "File", file_menu, (int)(sizeof file_menu / sizeof file_menu[0]));
	Surface *s = &win->s;
	web_init(&web, memory_budget());
	web_resize(&web, w, h);
	int flags = WEB_REDRAW | WEB_TITLE;
	char first[WEB_URL_MAX], path[WEB_URL_MAX];
	const char *file = NULL;
	if (argc > 1) {
		const char *address = named_file(argv[1], first, sizeof first);
		flags |= web_open(&web, address);
		/* The file as it was named, links and all: web_confine() decides
		 * from that how much of its folder may be read. */
		if (address == first) file = argv[1];
		else if ((flags & WEB_GO) && web_url_scheme(web.req.url) == WEB_FILE && !web_file_path(web.req.url, path, sizeof path)) file = path;
	}
	/* Part two, before anything is read that this program may have
	 * written when it last ran or that a server sends: this process. From
	 * here on it has the folders it was left and the two sockets it holds.
	 * The bookmarks and the preferences come after: a page that took an
	 * earlier Expedition over could have written those files. Nothing has
	 * been fetched yet, so "pictures off" still holds for the first page. */
	int unconfined = web_confine(file, web.budget) != WEB_CONFINED && web_confine_notice();
	if (unconfined) web_home_notice = web_confine_notice();
	load_bookmarks();
	load_prefs();
	/* web_init made the home page before any of these was known: the
	 * one in view is made again, so that the first home page lists the
	 * bookmarks and says why Expedition is not confined. Not while the
	 * page asked for on the command line is on its way. */
	flags |= web_home_again(&web);
	if (unconfined && !(flags & WEB_GO)) web_set_status(&web, "Expedition is not confined: see the home page.");
	unsigned edit = ~0u;
	char title[DESK_TITLE_LEN] = "";
	Rect damage = rect_make(0, 0, 0, 0);
	for (;;) {
		/* Each answer may ask for more: a redirection, the next picture. */
		while (flags & (WEB_STOP | WEB_GO | WEB_IMAGES | WEB_COPY | WEB_PASTE | WEB_SAVE | WEB_SAVE_AS | WEB_BOOKMARKS | WEB_PREFS)) {
			int now = flags;
			flags &= ~(WEB_STOP | WEB_GO | WEB_IMAGES | WEB_COPY | WEB_PASTE | WEB_SAVE | WEB_SAVE_AS | WEB_BOOKMARKS | WEB_PREFS);
			if (now & WEB_SAVE) {
				save_page(NULL);
				flags |= WEB_REDRAW;
			}
			if (now & WEB_SAVE_AS) {
				char as[WEB_SAVE_NAME];
				if (web_save_as_name(&web, as, sizeof as) && !save_page(as)) web_saved_as(&web);
				flags |= WEB_REDRAW;
			}
			if (now & WEB_BOOKMARKS) save_bookmarks();
			if (now & WEB_PREFS) save_prefs();
			if (now & WEB_STOP) {
				int page = what == PAGE;
				/* Command-. with nothing else on its way: the download */
				if (what == IDLE && !want_images && dl_fd >= 0 && !(now & WEB_GO)) dl_end(1);
				else {
					stop_fetch();
					want_images = 0;
					if (page && !(now & WEB_GO)) web_stopped(&web);
					else if (!(now & WEB_GO) && !dl_progress(1)) web_set_status(&web, "");
				}
				flags |= WEB_REDRAW;
			}
			if (now & WEB_COPY) {
				size_t n = 0;
				char *text = web_copy(&web, &n);
				if (text) desk_copy_mac(win, text, n);
				free(text);
			}
			if (now & WEB_PASTE) {
				paste();
				flags |= WEB_REDRAW;
			}
			if (now & WEB_IMAGES) want_images = 1;
			if (now & WEB_GO) flags |= start_page();
			damage = rect_make(0, 0, 0, 0);
		}
		flags |= start_image();
		if (flags & WEB_TITLE) {
			char t[DESK_TITLE_LEN];
			snprintf(t, sizeof t, "%s", web_title(&web));
			if (strcmp(t, title)) desk_set_title(win, t);
			memcpy(title, t, sizeof title);
		}
		if (flags & WEB_REDRAW) {
			if (rect_empty(damage)) {
				web_draw(&web, s);
				damage = rect_make(0, 0, web.w, web.h);
			}
			desk_damage(win, damage);
		}
		if (web_edit(&web) != edit) desk_edit(win, edit = web_edit(&web));
		flags = 0;
		damage = rect_make(0, 0, 0, 0);

		struct desk_event ev;
		int e = desk_next_event(&c, &ev, -1);
		if (e < 0 || (e == 1 && ev.kind == DESK_EV_CLOSE)) {
			stop_fetch();
			if (dl_fd >= 0) dl_end(1);	/* its part is removed */
			return 0;
		}
		if (e == 2) {
			int was_dl = dl_fd >= 0;
			dl_read();
			if (what != IDLE) {
				int r = web_fetch_read(&fetch);
				if (r == 2 && what == PAGE && dl_wanted(&fetch)) {
					dl_begin(&fetch);
					what = IDLE;
					desk_extra_fd[0] = -1;
					want_images = 1;	/* the page in view may still want its pictures */
					flags = WEB_REDRAW;
					continue;
				}
				if (r == 2) r = web_fetch_read(&fetch);
				if (r == 1) {
					flags = deliver();
					continue;
				}
			}
			if (progress() || dl_progress(0) || (was_dl && dl_fd < 0)) desk_damage(win, web_draw_status(&web, s));
			continue;
		}
		if (e != 1) continue;
		if (ev.kind == DESK_EV_RESIZE) {
			surface_init(s, s->pix, ev.x, ev.y, s->stride);
			flags = WEB_REDRAW | web_resize(&web, ev.x, ev.y);
		} else if (ev.kind == DESK_EV_APPEARANCE) {
			/* The font may have changed, and the lines with it. */
			flags = WEB_REDRAW | web_resize(&web, web.w, web.h);
		} else flags = web_event(&web, s, &ev, &damage);
	}
}
