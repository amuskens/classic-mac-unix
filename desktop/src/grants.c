/*
 * grants.c - places a Mac may use beyond its shared folder
 * (docs/volume-grants.md).
 *
 * A Mac's sandbox is fixed when it starts: it reaches its shared folder
 * and nothing else of the user's. macbox puts a folder "Volumes" in the
 * shared folder and, in the Mac's own mount namespace, mounts an empty
 * tmpfs of root's on it. To give a running Mac a place (the user's home
 * folders, a CD, another disk), the desktop mounts that place under
 * Volumes from outside. The Mac's Landlock rule for its shared folder
 * covers whatever is mounted below it, so the Mac reaches the place at
 * once and at full speed, and loses it when the desktop unmounts it. The
 * Mac cannot mount or unmount anything itself.
 *
 * Which Mac has which place is root's record in the settings folder,
 * UID-grants: a line "KEY <tab> PLACE" per grant. KEY is the Mac ("main",
 * "p-PROFILE" for an application's own Mac, "i-ID" for a private MacBox,
 * or a macbox-run instance name).
 *
 * The home folder is never mounted whole. Each of its visible folders is
 * mounted under Volumes/Home, so the dot files (~/.ssh, ~/.profile) stay
 * out of the Mac's reach, and the Mac cannot make new names at the top of
 * the home.
 */
#define _GNU_SOURCE
#include "grants.h"
#include "settings.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __linux__
#include <mntent.h>
#include <sched.h>
#include <sys/mount.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#endif

#define GRANTS_TEXT 4096

/* ---------------------------------------------------------------- names */

/* A name the Mac can show: 1..31 bytes, no ':' or '/', no control
 * characters, not starting with '.' (as fdlg_mac_name_ok) */
static __attribute__((unused)) int name_ok(const char *s)
{
	size_t n = strlen(s);
	if (n == 0 || n > 31 || s[0] == '.')
		return 0;
	for (size_t i = 0; i < n; i++) {
		unsigned char c = s[i];
		if (c < 0x20 || c == 0x7f || c == ':' || c == '/')
			return 0;
	}
	return 1;
}

int grants_key(unsigned uid, const char *instance, char key[GRANT_KEY])
{
	static const char ok[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-";
	char prefix[24];
	size_t len = strlen(instance);
	key[0] = 0;
	if (!len || len > 32 || strspn(instance, ok) != len)
		return 0;
	int n = snprintf(prefix, sizeof prefix, "app%u-", uid);
	if (!strncmp(instance, prefix, n)) {
		/* appUID-PROFILE-N: every launch of a profile shares its grants */
		const char *app = instance + n, *end = strrchr(app, '-');
		if (!end || end == app || end - app > 15)
			return 0;
		snprintf(key, GRANT_KEY, "p-%.*s", (int)(end - app), app);
		return 1;
	}
	n = snprintf(prefix, sizeof prefix, "box%u-", uid);
	if (!strncmp(instance, prefix, n)) {
		if (strlen(instance + n) != 16)
			return 0;
		snprintf(key, GRANT_KEY, "i-%s", instance + n);
		return 1;
	}
	/* the console Mac ("main") and macbox-run instances, by name; never
	 * one that could be taken for a profile or a private MacBox */
	if (!strncmp(instance, "p-", 2) || !strncmp(instance, "i-", 2) || !strncmp(instance, "app", 3) ||
	    !strncmp(instance, "box", 3))
		return 0;
	snprintf(key, GRANT_KEY, "%s", instance);
	return 1;
}

void grants_who(const char *key, const char *title, char who[PLACE_WHO])
{
	if (!strncmp(key, "p-", 2) && key[2])
		snprintf(who, PLACE_WHO, "%s", key + 2);
	else if (!strcmp(key, "main"))
		snprintf(who, PLACE_WHO, "Mac OS");
	else if (!strncmp(key, "i-", 2)) {
		char t[PLACE_WHO_TITLE + 1];
		int n = 0;
		for (; title && *title && n < PLACE_WHO_TITLE; title++)
			if (*title >= 0x20 && *title < 0x7f && *title != '"')
				t[n++] = *title;
		while (n && t[n - 1] == ' ')
			n--;
		t[n] = 0;
		if (n)
			snprintf(who, PLACE_WHO, "the Mac \"%s\"", t);
		else
			snprintf(who, PLACE_WHO, "this Mac");
	} else
		snprintf(who, PLACE_WHO, "the Mac \"%s\"", key);
}

/* ------------------------------------------------- a Mac's requests */

int place_ask_check(PlaceAsks *a, const char *name, uint32_t now_ms)
{
	if (a->nrefused > PLACE_MAX)
		return EPERM;
	for (int i = 0; i < a->nrefused; i++)
		if (!strcmp(a->refused[i], name))
			return EPERM;
	if (a->rate_n == 0 || now_ms - a->rate_ms >= PLACE_ASK_MS) {
		a->rate_ms = now_ms;
		a->rate_n = 0;
	}
	if (a->rate_n >= PLACE_ASK_N) {
		a->limited++;
		return EBUSY;
	}
	a->rate_n++;
	return 0;
}

void place_ask_refused(PlaceAsks *a, const char *name)
{
	for (int i = 0; i < a->nrefused && i < PLACE_MAX; i++)
		if (!strcmp(a->refused[i], name))
			return;
	if (a->nrefused >= PLACE_MAX || strlen(name) >= sizeof a->refused[0]) {
		a->nrefused = PLACE_MAX + 1;	/* no room to tell them apart: none is asked about */
		return;
	}
	snprintf(a->refused[a->nrefused++], sizeof a->refused[0], "%s", name);
}

int place_offer_due(PlaceAsks *a, uint32_t now_ms)
{
	if (a->offered && now_ms - a->offer_ms < PLACE_OFFER_MS)
		return 0;
	a->offered = 1;
	a->offer_ms = now_ms;
	return 1;
}

int place_log_due(uint32_t *n)
{
	if (*n != UINT32_MAX)
		++*n;
	return !(*n & (*n - 1));
}

/* ---------------------------------------------------------------- places */

int places_list(const char *home, Place *out, int max)
{
	int n = 0;
	if (max < 1)
		return 0;
	if (home && home[0] == '/' && strlen(home) < sizeof out[0].path) {
		memset(&out[n], 0, sizeof out[n]);
		snprintf(out[n].id, sizeof out[n].id, "home");
		snprintf(out[n].name, sizeof out[n].name, "Home");
		snprintf(out[n].path, sizeof out[n].path, "%s", home);
		out[n].home = 1;
		n++;
	}
#ifdef __linux__
	FILE *f = setmntent("/proc/self/mounts", "r");
	if (!f)
		return n;
	struct mntent m;
	char buf[2048];
	size_t hl = home ? strlen(home) : 0;
	while (n < max && getmntent_r(f, &m, buf, sizeof buf)) {
		const char *p = m.mnt_dir;
		if (strncmp(p, "/Volumes/", 9) && strncmp(p, "/media/", 7) && strncmp(p, "/mnt/", 5))
			continue;
		/* not the folder the disks are mounted in, not the classic
		 * Mac's own disk (it is that Mac's to change), nothing in the
		 * home (that comes with Home) and no automounter stubs */
		if (!strcmp(p, "/Volumes/SCSI") || !strcmp(p, "/Volumes/Macintosh HD") || !strcmp(m.mnt_type, "autofs"))
			continue;
		if (hl && !strncmp(p, home, hl) && (p[hl] == '/' || !p[hl]))
			continue;
		const char *base = strrchr(p, '/') + 1;
		if (strlen(p) >= sizeof out[0].path || strlen(p) >= sizeof out[0].id || !name_ok(base) ||
		    !strcmp(base, "Home"))
			continue;
		int dup = 0;
		for (int k = 0; k < n; k++)
			dup |= !strcmp(out[k].name, base) || !strcmp(out[k].path, p);
		if (dup)
			continue;	/* two disks of one name: the first */
		memset(&out[n], 0, sizeof out[n]);
		snprintf(out[n].id, sizeof out[n].id, "%s", p);
		snprintf(out[n].name, sizeof out[n].name, "%s", base);
		snprintf(out[n].path, sizeof out[n].path, "%s", p);
		out[n].readonly = hasmntopt(&m, "ro") != NULL;
		n++;
	}
	endmntent(f);
#endif
	return n;
}

/* ----------------------------------------------------------- the record */

static int plain(const char *s)
{
	if (!*s)
		return 0;
	for (; *s; s++)
		if ((unsigned char)*s < 0x20 || *s == 0x7f)
			return 0;
	return 1;
}

/* The record of UID into TEXT (GRANTS_TEXT + 1 bytes). Whole lines only. */
static void read_record(unsigned uid, char *text)
{
	char name[32];
	text[0] = 0;
	snprintf(name, sizeof name, "%u-grants", uid);
	int dir = settings_directory();
	if (dir < 0)
		return;
	int fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	close(dir);
	if (fd < 0)
		return;
	struct stat st;
	ssize_t n = 0;
	if (!fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == geteuid() && !(st.st_mode & 022))
		n = read(fd, text, GRANTS_TEXT);	/* (the desktop's own file: root's) */
	close(fd);
	if (n < 0)
		n = 0;
	text[n] = 0;
	n = strlen(text);
	while (n > 0 && text[n - 1] != '\n')
		n--;
	text[n] = 0;
}

static int line_is(const char *line, size_t len, const char *key, const char *place)
{
	size_t k = strlen(key), p = strlen(place);
	return len == k + 1 + p && !memcmp(line, key, k) && line[k] == '\t' && !memcmp(line + k + 1, place, p);
}

int grants_has(unsigned uid, const char *key, const char *place)
{
	char text[GRANTS_TEXT + 1];
	if (!plain(key) || !plain(place))
		return 0;
	read_record(uid, text);
	for (const char *p = text, *end; (end = strchr(p, '\n')) != NULL; p = end + 1)
		if (line_is(p, end - p, key, place))
			return 1;
	return 0;
}

int grants_set(unsigned uid, const char *key, const char *place, int on)
{
	char text[GRANTS_TEXT + 1], next[GRANTS_TEXT + 1], name[32], tmp[40];
	if (!plain(key) || !plain(place) || strchr(key, '\t') || strchr(place, '\t'))
		return -1;
	read_record(uid, text);
	size_t n = 0;
	int had = 0;
	for (const char *p = text, *end; (end = strchr(p, '\n')) != NULL; p = end + 1) {
		if (line_is(p, end - p, key, place)) {
			had = 1;
			if (!on)
				continue;
		}
		memcpy(next + n, p, end + 1 - p);
		n += end + 1 - p;
	}
	if (on && !had) {
		int k = snprintf(next + n, sizeof next - n, "%s\t%s\n", key, place);
		if (k <= 0 || (size_t)k >= sizeof next - n)
			return -1;	/* the record is full */
		n += k;
	}
	if (!!on == had)
		return 0;
	snprintf(name, sizeof name, "%u-grants", uid);
	snprintf(tmp, sizeof tmp, ".%s.new", name);
	int dir = settings_directory();
	if (dir < 0)
		return -1;
	int fd = openat(dir, tmp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
	int ok = fd >= 0 && write(fd, next, n) == (ssize_t)n && !fsync(fd);
	if (fd >= 0 && close(fd))
		ok = 0;
	if (ok)
		ok = !renameat(dir, tmp, dir, name);
	if (!ok)
		unlinkat(dir, tmp, 0);
	close(dir);
	return ok ? 0 : -1;
}

/* ------------------------------------------------------------- mounting */

#ifdef __linux__

#ifndef __NR_open_tree
#define __NR_open_tree 428
#endif
#ifndef __NR_move_mount
#define __NR_move_mount 429
#endif
#ifndef __NR_mount_setattr
#define __NR_mount_setattr 442
#endif
#ifndef OPEN_TREE_CLONE
#define OPEN_TREE_CLONE 1
#endif
#ifndef MOVE_MOUNT_F_EMPTY_PATH
#define MOVE_MOUNT_F_EMPTY_PATH 4
#endif
#ifndef AT_EMPTY_PATH
#define AT_EMPTY_PATH 0x1000
#endif
#ifndef TMPFS_MAGIC
#define TMPFS_MAGIC 0x01021994
#endif
struct grant_mount_attr { unsigned long long attr_set, attr_clr, propagation, userns_fd; };
enum { ATTR_RDONLY = 1, ATTR_NOSUID = 2, ATTR_NODEV = 4, ATTR_NOEXEC = 8 };

#define HOME_DIRS 48

/* A detached copy of the mount of the folder FD (not of what is mounted
 * below it), without set-user-ID programs, devices or programs to run */
static int clone_tree(int fd, int readonly)
{
	int tree = syscall(__NR_open_tree, fd, "", AT_EMPTY_PATH | OPEN_TREE_CLONE | O_CLOEXEC);
	if (tree < 0)
		return -1;
	struct grant_mount_attr a;
	memset(&a, 0, sizeof a);
	a.attr_set = ATTR_NOSUID | ATTR_NODEV | ATTR_NOEXEC | (readonly ? ATTR_RDONLY : 0);
	if (syscall(__NR_mount_setattr, tree, "", AT_EMPTY_PATH, &a, sizeof a) < 0) {
		close(tree);
		return -1;
	}
	return tree;
}

/* PATH (absolute), one name at a time without following a link */
static int open_nolinks(const char *path)
{
	int fd = open("/", O_PATH | O_DIRECTORY | O_CLOEXEC);
	char comp[256];
	for (const char *p = path; fd >= 0 && *p; ) {
		while (*p == '/') p++;
		size_t n = strcspn(p, "/");
		if (!n)
			break;
		if (n > 255 || (n == 1 && p[0] == '.') || (n == 2 && p[0] == '.' && p[1] == '.')) {
			close(fd);
			return -1;
		}
		memcpy(comp, p, n);
		comp[n] = 0;
		int next = openat(fd, comp, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		close(fd);
		fd = next;
		p += n;
	}
	return fd;
}

/* The Mac's Volumes folder, in its mount namespace: the tmpfs of root's
 * that macbox mounted on SHARE/Volumes. -1 if this is anything else (a Mac
 * without its own namespace has the user's plain folder there). */
static int volumes_folder(const char *share)
{
	int s = open_nolinks(share);
	if (s < 0)
		return -1;
	int v = openat(s, "Volumes", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	struct stat ss, vs;
	struct statfs fs;
	int ok = v >= 0 && !fstat(s, &ss) && !fstat(v, &vs) && !fstatfs(v, &fs) && fs.f_type == TMPFS_MAGIC &&
		 vs.st_uid == 0 && !(vs.st_mode & 022) && vs.st_dev != ss.st_dev;
	close(s);
	if (!ok && v >= 0) {
		close(v);
		v = -1;
	}
	return v;
}

static int is_mount_point(int dir, const char *name, dev_t parent)
{
	struct stat st;
	return !fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW) && st.st_dev != parent;
}

/* The child: the trees are cloned here, in the desktop's namespace (which
 * sees disks mounted after the Mac started); then it joins the Mac's and
 * moves them in. Exit status 0, or what failed. */
static void mount_child(pid_t pid, const char *share, const Place *p, const char *skip)
{
	char names[HOME_DIRS][32];
	int trees[HOME_DIRS], n = 0;
	int src = open_nolinks(p->path);
	if (src < 0)
		_exit(10);
	if (p->home) {
		/* each visible folder of the home, never the home itself */
		int d = openat(src, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		DIR *dir = d >= 0 ? fdopendir(d) : NULL;
		struct dirent *e;
		if (!dir)
			_exit(11);
		while (n < HOME_DIRS && (e = readdir(dir)) != NULL) {
			if (!name_ok(e->d_name) || (skip && !strcmp(e->d_name, skip)))
				continue;
			int f = openat(src, e->d_name, O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
			if (f < 0)
				continue;	/* a file, a link */
			trees[n] = clone_tree(f, 0);
			close(f);
			if (trees[n] < 0)
				continue;
			snprintf(names[n++], 32, "%s", e->d_name);
		}
		closedir(dir);
	} else {
		trees[0] = clone_tree(src, p->readonly);
		if (trees[0] < 0)
			_exit(12);
		n = 1;
	}
	close(src);

	char ns[48];
	snprintf(ns, sizeof ns, "/proc/%d/ns/mnt", (int)pid);
	int nsfd = open(ns, O_RDONLY | O_CLOEXEC);
	if (nsfd < 0 || setns(nsfd, CLONE_NEWNS) < 0)
		_exit(13);
	int vol = volumes_folder(share);
	if (vol < 0)
		_exit(14);
	struct stat vs;
	fstat(vol, &vs);
	if (mkdirat(vol, p->name, 0755) < 0 && errno != EEXIST)
		_exit(15);
	/* (it may be the closed folder of grants_offer) */
	if (p->home && fchmodat(vol, p->name, 0755, 0) < 0)
		_exit(15);
	if (!p->home) {
		if (is_mount_point(vol, p->name, vs.st_dev))
			_exit(0);	/* there already */
		_exit(syscall(__NR_move_mount, trees[0], "", vol, p->name, MOVE_MOUNT_F_EMPTY_PATH) < 0 ? 16 : 0);
	}
	int home = openat(vol, p->name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (home < 0)
		_exit(17);
	int failed = 0;
	for (int i = 0; i < n; i++) {
		if (mkdirat(home, names[i], 0755) < 0 && errno != EEXIST) {
			failed = 18;
			continue;
		}
		if (is_mount_point(home, names[i], vs.st_dev))
			continue;	/* from an earlier grant: only new folders are added */
		if (syscall(__NR_move_mount, trees[i], "", home, names[i], MOVE_MOUNT_F_EMPTY_PATH) < 0)
			failed = 19;
	}
	_exit(failed);
}

static void unmount_child(pid_t pid, const char *share, const Place *p)
{
	char ns[48];
	snprintf(ns, sizeof ns, "/proc/%d/ns/mnt", (int)pid);
	int nsfd = open(ns, O_RDONLY | O_CLOEXEC);
	if (nsfd < 0 || setns(nsfd, CLONE_NEWNS) < 0)
		_exit(13);
	int vol = volumes_folder(share);
	if (vol < 0 || fchdir(vol) < 0)
		_exit(14);
	if (p->home) {
		int home = openat(vol, p->name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		DIR *dir = home >= 0 ? fdopendir(home) : NULL;
		struct dirent *e;
		char path[80];
		if (!dir)
			_exit(0);	/* never mounted */
		while ((e = readdir(dir)) != NULL) {
			if (!name_ok(e->d_name))
				continue;
			snprintf(path, sizeof path, "%s/%s", p->name, e->d_name);
			umount2(path, MNT_DETACH | UMOUNT_NOFOLLOW);
			unlinkat(vol, path, AT_REMOVEDIR);
		}
		closedir(dir);
	} else
		umount2(p->name, MNT_DETACH | UMOUNT_NOFOLLOW);
	_exit(unlinkat(vol, p->name, AT_REMOVEDIR) < 0 && errno != ENOENT ? 20 : 0);
}

static int run_child(pid_t pid, const char *share, const Place *p, const char *skip, int unmount)
{
	if (pid <= 1 || !share || share[0] != '/' || !name_ok(p->name) || p->path[0] != '/')
		return -1;
	pid_t c = fork();
	if (c < 0)
		return -1;
	if (c == 0) {
		if (unmount)
			unmount_child(pid, share, p);
		mount_child(pid, share, p, skip);
	}
	int st = 0;
	pid_t r;
	do r = waitpid(c, &st, 0); while (r < 0 && errno == EINTR);
	return r == c && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

int grants_mount(pid_t pid, const char *share, const Place *p)
{
	/* the shared folder is on the Mac's volume already: not again in Home */
	const char *skip = NULL;
	size_t hl = strlen(p->path);
	if (p->home && !strncmp(share, p->path, hl) && share[hl] == '/' && !strchr(share + hl + 1, '/'))
		skip = share + hl + 1;
	return run_child(pid, share, p, skip, 0);
}

int grants_unmount(pid_t pid, const char *share, const Place *p)
{
	return run_child(pid, share, p, NULL, 1);
}

int grants_offer(pid_t pid, const char *share, const Place *p)
{
	if (pid <= 1 || !share || share[0] != '/' || !name_ok(p->name))
		return -1;
	pid_t c = fork();
	if (c < 0)
		return -1;
	if (c == 0) {
		char ns[48];
		snprintf(ns, sizeof ns, "/proc/%d/ns/mnt", (int)pid);
		int nsfd = open(ns, O_RDONLY | O_CLOEXEC);
		if (nsfd < 0 || setns(nsfd, CLONE_NEWNS) < 0)
			_exit(13);
		int vol = volumes_folder(share);
		if (vol < 0)
			_exit(14);
		/* root's and closed: the Mac sees a folder it cannot list */
		_exit(mkdirat(vol, p->name, 0700) < 0 && errno != EEXIST ? 15 : 0);
	}
	int st = 0;
	pid_t r;
	do r = waitpid(c, &st, 0); while (r < 0 && errno == EINTR);
	return r == c && WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

#else	/* a host test build: nothing to mount */

int grants_mount(pid_t pid, const char *share, const Place *p)
{
	(void)pid; (void)share; (void)p;
	return -1;
}

int grants_unmount(pid_t pid, const char *share, const Place *p)
{
	(void)pid; (void)share; (void)p;
	return -1;
}

int grants_offer(pid_t pid, const char *share, const Place *p)
{
	(void)pid; (void)share; (void)p;
	return -1;
}

#endif
