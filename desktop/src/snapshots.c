/* Native snapshot manager. The server schedules --auto as the logged-in
 * user. Only macbox-app resolves the privileged launch and cache paths. */
#define _GNU_SOURCE
#include "controls.h"
#include "deskc.h"
#include "route.h"
#include "wm.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PROFILES "/etc/macbox/apps"
enum { W = 416, H = 238, ROWS = 4, MAX_APPS = 32 };
enum { LIST = 1, IDLE, PREPARE, REMOVE, ERASE, CANCEL };
typedef struct {
	int idle, variants;
	long long bytes;
	time_t newest;
} Summary;
typedef struct {
	char app[DESK_APP_LEN], variant[96], state[96];
} Report;

static char prefs[512], cache[256], status_file[80];
static char apps[MAX_APPS][DESK_APP_LEN];
static const char *names[MAX_APPS];
static Summary stats[MAX_APPS];
static Report report;
static UiState ui = {.focus = LIST};
static int count, index_now, first, confirm, job, removing;
static pid_t child;
static const char *notice;

static int automatic(const char *app)
{
	char path[640];
	snprintf(path, sizeof path, "%s/%s", prefs, app);
	int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW);
	if (fd >= 0) {
		char c = 0;
		int on = read(fd, &c, 1) == 1 && c == '1';
		close(fd);
		return on;
	}
	/* Only the bundled, non-interactive profile is enabled by default. */
	return !strcmp(app, "SimpleText");
}

static void set_idle(const char *app, int on)
{
	char path[640], tmp[640];
	snprintf(path, sizeof path, "%s/%s", prefs, app);
	snprintf(tmp, sizeof tmp, "%s/.new-XXXXXX", prefs);
	mkdir(prefs, 0700);
	int fd = mkstemp(tmp);
	if (fd < 0) { notice = "Cannot save preference."; return; }
	int ok = write(fd, on ? "1\n" : "0\n", 2) == 2;
	if (close(fd) || !ok || rename(tmp, path)) {
		unlink(tmp);
		notice = "Cannot save preference.";
	} else {
		stats[index_now].idle = on;
		notice = "Applies at your next login.";
	}
}

static void prepare(const char *app)
{
	execl("/usr/bin/doas", "doas", "-n", "/usr/sbin/macbox-app", app, "--prepare", (char *)NULL);
	_exit(1);
}

static void run(int forget)
{
	job = index_now;
	const char *app = apps[job];
	removing = forget;
	child = fork();
	if (!child) {
		if (forget) {
			execl("/usr/bin/doas", "doas", "-n", "/usr/sbin/macbox-app", "--forget", app, (char *)NULL);
			_exit(1);
		}
		prepare(app);
	}
	notice = child < 0 ? "Could not start." : NULL;
	confirm = 0;
	ui = (UiState){.focus = LIST};
}

static int finished(void)
{
	if (child <= 0) return 0;
	int status;
	pid_t result = waitpid(child, &status, WNOHANG);
	if (!result || (result < 0 && errno == EINTR)) return 0;
	child = 0;
	if (job == index_now) {
		if (result < 0) notice = "Could not check the result.";
		else if (!status || (WIFEXITED(status) && WEXITSTATUS(status) == 75)) notice = NULL;
		else notice = removing ? "Quit the app and wait for preparation to finish." :
		                        "Check the profile, app disk and available space.";
	}
	return 1;
}

/* One cache pass for all rows, never following links into variant contents. */
static void scan(Summary *next)
{
	for (int i = 0; i < count; i++) next[i].idle = automatic(apps[i]);
	DIR *dir = opendir(cache);
	struct dirent *e;
	while (dir && (e = readdir(dir))) {
		for (int i = 0; i < count; i++) {
			const char *app = apps[i];
			size_t n = strlen(app);
			if (strncmp(e->d_name, app, n) || (e->d_name[n] && e->d_name[n] != '-')) continue;
			int fd = openat(dirfd(dir), e->d_name, O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
			if (fd < 0) continue;
			char name[64];
			struct stat st;
			snprintf(name, sizeof name, "%.15s.msnap", app);
			if (!fstatat(fd, name, &st, AT_SYMLINK_NOFOLLOW) && S_ISREG(st.st_mode)) {
				next[i].variants++;
				next[i].bytes += st.st_blocks * 512LL;
				if (st.st_mtime > next[i].newest) next[i].newest = st.st_mtime;
				for (int k = 0; k < 9; k++) {
					snprintf(name, sizeof name, k ? "%.15s.msnap.layer.%d" : "%.15s.msnap.layer", app, k);
					if (fstatat(fd, name, &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode)) break;
					next[i].bytes += st.st_blocks * 512LL;
				}
			}
			close(fd);
		}
	}
	if (dir) closedir(dir);
}

/* Poll the worker's small report. Recount only on changes, activation,
 * worker completion, or an occasional check for foreground saves. */
static int refresh(int force)
{
	Report r = {0};
	FILE *f = fopen(status_file, "r");
	if (f) {
		if (fscanf(f, "%15s %95s %95[^\n]", r.app, r.variant, r.state) != 3)
			r = (Report){0};
		fclose(f);
	}
	int changed = memcmp(&report, &r, sizeof r) != 0;
	if (!changed && !force) return 0;
	report = r;
	Summary next[MAX_APPS] = {0};
	scan(next);
	if (memcmp(stats, next, sizeof stats)) {
		memcpy(stats, next, sizeof stats);
		changed = 1;
	}
	if (!stats[index_now].variants && (confirm || ui.focus == REMOVE)) {
		confirm = 0;
		ui = (UiState){.focus = LIST};
	}
	return changed;
}

static void right(Surface *s, int x, int y, const char *text, int ink, int bold)
{
	gfx_text(s, x - gfx_text_width(text, bold), y, text, ink, bold);
}

static void row(Surface *s, Rect r, int i, int selected)
{
	int ink = selected ? C_WHITE : confirm ? C_GRAY4 : C_BLACK;
	int y = r.y0 + 14;
	char text[32];
	gfx_text(s, 22, y, apps[i], ink, 0);
	gfx_text(s, 190, y, stats[i].idle ? "Yes" : "No", ink, 0);
	snprintf(text, sizeof text, "%d", stats[i].variants);
	right(s, 282, y, text, ink, 0);
	snprintf(text, sizeof text, "%lld KiB", stats[i].bytes / 1024);
	right(s, 378, y, text, ink, 0);
}

static void controls(UiControl *c)
{
	int busy = child > 0;
	c[0] = (UiControl){LIST, UI_LIST, rect_make(14, 27, W-28, ROWS*20+2),
	                   .value = index_now, .flags = confirm ? UI_DISABLED : 0,
	                   .items = names, .count = count, .first = &first, .row = row};
	c[1] = (UiControl){IDLE, UI_CHECK, rect_make(14, 136, W-28, 20),
	                   "Prepare when idle after login (disk installs only)",
	                   stats[index_now].idle, (confirm || busy) ? UI_DISABLED : 0};
	/* Keep the destructive action away from the original click. */
	c[2] = (UiControl){confirm ? ERASE : REMOVE, UI_BUTTON, rect_make(confirm ? 174 : 14, 204, 100, 22),
	                   confirm ? "Remove All" : "Remove...",
	                   .flags = busy || !stats[index_now].variants ? UI_DISABLED : 0};
	c[3] = (UiControl){confirm ? CANCEL : PREPARE, UI_BUTTON, rect_make(290, 204, 112, 22),
	                   confirm ? "Cancel" : "Prepare Now", .flags = busy ? UI_DISABLED : UI_DEFAULT};
}

static void draw(DeskWin *w)
{
	Surface *s = &w->s;
	gfx_fill(s, s->clip, C_WHITE);
	if (!count) {
		gfx_text(s, 16, 60, "No application profiles installed.", C_BLACK, 0);
		desk_damage(w, s->clip);
		return;
	}
	gfx_text(s, 22, 19, "Application", C_BLACK, 1);
	gfx_text(s, 190, 19, "Idle", C_BLACK, 1);
	right(s, 282, 19, "Cached", C_BLACK, 1);
	right(s, 378, 19, "Disk use", C_BLACK, 1);

	const char *app = apps[index_now];
	Summary *info = &stats[index_now];
	char line[128], date[48] = "No snapshots yet";
	gfx_text(s, 14, 129, app, C_BLACK, 1);
	if (info->variants) {
		struct tm tm;
		if (localtime_r(&info->newest, &tm))
			strftime(date, sizeof date, "Latest %d %b %Y %H:%M", &tm);
	}
	right(s, W-14, 129, date, C_GRAY5, 0);
	gfx_hline(s, 14, W-14, 161, C_GRAY3);
	int match = !strcmp(report.app, app);
	const char *msg = notice ? notice : match ? report.state :
	                  "Prepare Now saves a private MacBox without opening it.";
	if (child > 0) {
		snprintf(line, sizeof line, removing ? "Removing snapshots for %s..." : "Preparing %s...", apps[job]);
		msg = line;
	} else if (confirm) {
		snprintf(line, sizeof line, "Remove all snapshots for %s?", app);
		msg = line;
		match = 0;
	}
	Rect clip = s->clip;
	gfx_set_clip(s, rect_make(14, 162, W-28, 38));
	if (match) gfx_text(s, 14, 177, report.variant, C_GRAY5, 0);
	gfx_text(s, 14, match ? 193 : 185, msg, C_BLACK, confirm);
	s->clip = clip;
	UiControl c[4];
	controls(c);
	ui_draw(s, &ui, c, 4);
	desk_damage(w, s->clip);
}

static int event(const struct desk_event *e)
{
	UiControl c[4];
	controls(c);
	int id = count ? ui_event(&ui, c, 4, rect_make(0, 0, W, H), e) : 0;
	if (e->kind == DESK_EV_DEACTIVATE) confirm = 0;
	if (!id && e->kind == DESK_EV_KEY && e->value == 1 && e->code == 1) { /* Escape */
		if (!confirm) return -1;
		id = CANCEL;
	}
	switch (id) {
	case LIST:
		index_now = ui.value;
		notice = NULL;
		break;
	case IDLE: set_idle(apps[index_now], ui.value); break;
	case PREPARE: run(0); break;
	case REMOVE:
		if (index_now < first) first = index_now;
		if (index_now >= first+ROWS) first = index_now-ROWS+1;
		confirm = 1;
		ui = (UiState){.focus = CANCEL};
		break;
	case CANCEL:
		confirm = 0;
		ui = (UiState){.focus = LIST};
		break;
	case ERASE: run(1); break;
	}
	return id != 0;
}

static int compare_apps(const void *a, const void *b)
{
	return strcmp(a, b);
}

int snapshots_main(int argc, char **argv)
{
	struct passwd *pw = getpwuid(getuid());
	if (!pw || !getuid()) return 1;
	if (snprintf(prefs, sizeof prefs, "%s/.snapshot-preferences", pw->pw_dir) >= sizeof prefs) return 1;
	snprintf(cache, sizeof cache, "/var/lib/macbox/apps/%s/snap", pw->pw_name);
	snprintf(status_file, sizeof status_file, "/run/macbox/prepare-%u", (unsigned)getuid());
	if (argc == 3 && !strcmp(argv[1], "--auto") && route_app_ok(argv[2])) {
		if (!automatic(argv[2])) return 0;
		prepare(argv[2]);
	}
	if (argc != 1) return 1;
	DIR *dir = opendir(PROFILES);
	struct dirent *e;
	while (dir && count < MAX_APPS && (e = readdir(dir))) {
		struct stat st;
		if (route_app_ok(e->d_name) && !fstatat(dirfd(dir), e->d_name, &st, AT_SYMLINK_NOFOLLOW) &&
		    S_ISREG(st.st_mode) && !st.st_uid && !(st.st_mode & 022))
			strcpy(apps[count++], e->d_name);
	}
	if (dir) closedir(dir);
	qsort(apps, count, sizeof apps[0], compare_apps);
	for (int i = 0; i < count; i++) names[i] = apps[i];
	DeskConn conn;
	palette_init();
	if (desk_connect(&conn, "Snapshots")) return 1;
	int top = conn.menubar_h + TITLE_H;
	int y = top + (conn.screen_h - top - H - 50) / 2;
	DeskWin *w = desk_window(&conn, W, H, (conn.screen_w-W)/2, y, "Snapshots", 0);
	if (!w) return 1;
	int active = 1, ticks = 0;
	if (count) refresh(1);
	draw(w);
	for (;;) {
		struct desk_event e;
		int rc = desk_next_event(&conn, &e, child > 0 ? 500 : active && count ? 2000 : -1);
		if (rc < 0 || (rc && e.kind == DESK_EV_CLOSE)) break;
		int redraw = finished();
		if (rc && e.kind == DESK_EV_ACTIVATE && !active) {
			active = 1;
			ui.focus = LIST;
			redraw = 1;
		}
		if (count && (redraw || !rc)) {
			int full = redraw || ++ticks >= 5;
			if (full) ticks = 0;
			if (refresh(full)) redraw = 1;
		}
		if (rc) {
			if (e.kind == DESK_EV_DEACTIVATE) active = 0;
			int result = event(&e);
			if (result < 0) break;
			if (result) redraw = 1;
		}
		if (redraw) draw(w);
	}
	return 0;
}
