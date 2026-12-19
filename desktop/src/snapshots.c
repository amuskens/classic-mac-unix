/* Native snapshot manager. The server schedules --auto as the logged-in
 * user. Only macbox-app resolves the privileged launch and cache paths. */
#define _GNU_SOURCE
#include "deskc.h"
#include "route.h"
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PROFILES "/etc/macbox/apps"
static char prefs[512], cache[256], status_file[80];
static char apps[32][DESK_APP_LEN];
static int count, index_now, confirm, removing;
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

static void toggle(const char *app)
{
	char path[640], tmp[640];
	snprintf(path, sizeof path, "%s/%s", prefs, app);
	snprintf(tmp, sizeof tmp, "%s/.new-XXXXXX", prefs);
	mkdir(prefs, 0700);
	int fd = mkstemp(tmp);
	if (fd < 0) { notice = "Cannot save preference."; return; }
	int ok = write(fd, automatic(app) ? "0\n" : "1\n", 2) == 2;
	if (close(fd) || !ok || rename(tmp, path)) {
		unlink(tmp);
		notice = "Cannot save preference.";
	} else notice = "Applies at your next login.";
}

static void prepare(const char *app)
{
	execl("/usr/bin/doas", "doas", "-n", "/usr/sbin/macbox-app", app, "--prepare", (char *)NULL);
	_exit(1);
}

static void run(const char *app, int forget)
{
	removing = forget;
	child = fork();
	if (!child) {
		if (forget) {
			execl("/usr/bin/doas", "doas", "-n", "/usr/sbin/macbox-app", "--forget", app, (char *)NULL);
			_exit(1);
		}
		prepare(app);
	}
	notice = child < 0 ? "Could not start." : forget ? "Removing cached variants..." : "Checking snapshot...";
	confirm = 0;
}

static void button(Surface *s, int x, int w, const char *text, int enabled)
{
	int ink = enabled ? C_BLACK : C_GRAY4;
	gfx_frame(s, rect_make(x, 164, w, 24), ink);
	gfx_text(s, x+(w-gfx_text_width(text, 0))/2, 180, text, ink, 0);
}

/* Never follow links when counting a user's cached variants. */
static void summary(const char *app, char *line)
{
	int variants = 0;
	long long bytes = 0;
	time_t newest = 0;
	DIR *dir = opendir(cache);
	struct dirent *e;
	while (dir && (e = readdir(dir))) {
		if (strncmp(e->d_name, app, strlen(app))) continue;
		int fd = openat(dirfd(dir), e->d_name, O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (fd < 0) continue;
		char name[64];
		struct stat st;
		snprintf(name, sizeof name, "%s.msnap", app);
		if (!fstatat(fd, name, &st, AT_SYMLINK_NOFOLLOW) && S_ISREG(st.st_mode)) {
			variants++;
			bytes += st.st_blocks * 512LL;
			if (st.st_mtime > newest) newest = st.st_mtime;
			for (int k = 0; k < 9; k++) {
				snprintf(name, sizeof name, k ? "%s.msnap.layer.%d" : "%s.msnap.layer", app, k);
				if (fstatat(fd, name, &st, AT_SYMLINK_NOFOLLOW) || !S_ISREG(st.st_mode)) break;
				bytes += st.st_blocks * 512LL;
			}
		}
		close(fd);
	}
	if (dir) closedir(dir);
	if (!variants) { strcpy(line, "No snapshots yet."); return; }
	char date[32] = "";
	strftime(date, sizeof date, "%d %b %Y %H:%M", localtime(&newest));
	snprintf(line, 128, "%d cached, %lld KiB   Latest %s", variants, bytes/1024, date);
}

static void draw(DeskWin *w)
{
	Surface *s = &w->s;
	char line[128], last[16], variant[96], state[96];
	const char *app = apps[index_now];
	gfx_fill(s, s->clip, C_WHITE);
	gfx_text(s, 16, 23, "Application snapshots", C_BLACK, 1);
	gfx_hline(s, 16, 380, 31, C_GRAY4);
	if (!count) {
		gfx_text(s, 16, 60, "No application profiles installed.", C_BLACK, 0);
		desk_damage(w, s->clip);
		return;
	}
	snprintf(line, sizeof line, "%s   (%d of %d)", app, index_now+1, count);
	gfx_text(s, 16, 52, line, C_BLACK, 1);
	gfx_frame(s, rect_make(16, 64, 12, 12), C_BLACK);
	if (automatic(app)) {
		gfx_line(s, 18, 66, 25, 73, C_BLACK);
		gfx_line(s, 18, 73, 25, 66, C_BLACK);
	}
	gfx_text(s, 36, 74, "Prepare when idle after login on disk installs", C_BLACK, 0);
	summary(app, line);
	gfx_text(s, 16, 99, line, C_BLACK, 0);
	FILE *f = fopen(status_file, "r");
	int match = f && fscanf(f, "%15s %95s %95[^\n]", last, variant, state) == 3 && !strcmp(last, app);
	if (f) fclose(f);
	if (match) gfx_text(s, 16, 119, variant, C_BLACK, 0);
	const char *msg = notice ? notice : match ? state : "Prepare saves a private MacBox without opening it.";
	if (match && !strcmp(state, "Preparing")) msg = "Preparing in the background...";
	if (confirm) msg = "Remove all cached variants for this app?";
	gfx_text(s, 16, 141, msg, C_BLACK, 0);
	button(s, 16, 40, "<", !confirm && index_now > 0);
	button(s, 60, 40, ">", !confirm && index_now+1 < count);
	button(s, 154, 104, confirm ? "Cancel" : "Prepare Now", child <= 0);
	button(s, 268, 112, confirm ? "Remove All" : "Remove...", child <= 0);
	desk_damage(w, s->clip);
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
	while (dir && count < 32 && (e = readdir(dir))) {
		struct stat st;
		if (route_app_ok(e->d_name) && !fstatat(dirfd(dir), e->d_name, &st, AT_SYMLINK_NOFOLLOW) &&
		    S_ISREG(st.st_mode) && !st.st_uid && !(st.st_mode & 022))
			strcpy(apps[count++], e->d_name);
	}
	if (dir) closedir(dir);
	DeskConn conn;
	palette_init();
	if (desk_connect(&conn, "Snapshots")) return 1;
	DeskWin *w = desk_window(&conn, 396, 204, -1, -1, "Snapshots", 0);
	if (!w) return 1;
	draw(w);
	for (;;) {
		struct desk_event e;
		int rc = desk_next_event(&conn, &e, 2000);
		if (rc < 0 || (rc && e.kind == DESK_EV_CLOSE)) break;
		if (child > 0) {
			int status;
			if (waitpid(child, &status, WNOHANG) == child) {
				child = 0;
				notice = status == 0 ? NULL : removing ? "Quit the app and wait for preparation to finish." :
				         WIFEXITED(status) && WEXITSTATUS(status) == 75 ? NULL :
				         "Check the profile, app disk and available space.";
			}
		}
		if (rc && count && e.kind == DESK_EV_MOUSE_DOWN && child <= 0) {
			notice = NULL;
			if (!confirm && e.y >= 60 && e.y < 80 && e.x >= 16 && e.x < 370) toggle(apps[index_now]);
			if (e.y >= 164 && e.y < 188) {
				if (!confirm && e.x >= 16 && e.x < 56 && index_now) index_now--;
				else if (!confirm && e.x >= 60 && e.x < 100 && index_now+1 < count) index_now++;
				else if (e.x >= 154 && e.x < 258) {
					if (confirm) confirm = 0;
					else run(apps[index_now], 0);
				} else if (e.x >= 268 && e.x < 380) {
					if (confirm) run(apps[index_now], 1);
					else confirm = 1;
				}
			}
		} else if (rc && e.kind == DESK_EV_KEY && e.value && e.code == KEY_ESC) {
			if (!confirm) break;
			confirm = 0;
		} else if (rc && e.kind != DESK_EV_ACTIVATE) continue;
		draw(w);
	}
	return 0;
}
