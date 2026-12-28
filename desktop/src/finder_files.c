/* File operations for Finder. Names never pass through a command shell. */
#define _GNU_SOURCE
#include "finder.h"
#include "finder_mac.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/major.h>
#include <sys/sysmacros.h>
#include <linux/openat2.h>
#include <sys/syscall.h>
#include <sys/vfs.h>
#endif

char find_trashed[FIND_PATH];
int (*find_progress)(long long bytes);
static int error(int e)
{
	errno = e;
	return -1;
}
static int dots(const char *s) { return !strcmp(s, ".") || !strcmp(s, ".."); }
int find_name_ok(const char *name)
{
	return *name && strlen(name) <= 255 && !dots(name) && !strchr(name, '/') && !strpbrk(name, "\r\n") &&
	       strcmp(name, ".finf") && strcmp(name, ".rsrc") && strcmp(name, ".origins");
}
int find_join(char *out, const char *dir, const char *leaf)
{
	int n = snprintf(out, FIND_PATH, "%s%s%s", dir, !strcmp(dir, "/") ? "" : "/", leaf);
	return n < 0 || n >= FIND_PATH ? error(ENAMETOOLONG) : 0;
}
static int folder(const char *p)
{
	struct stat st;
	if (mkdir(p, 0700) == 0)
		return 0;
	if (errno != EEXIST || lstat(p, &st) < 0)
		return -1;
	return S_ISDIR(st.st_mode) ? 0 : error(ENOTDIR);
}
static int exclusive(const char *a, const char *b)
{
#ifdef __APPLE__
	return renamex_np(a, b, RENAME_EXCL);
#else
	return renameat2(AT_FDCWD, a, AT_FDCWD, b, RENAME_NOREPLACE);
#endif
}
/* Directory descriptors prevent a link in the Trash from redirecting
 * recursion. Never descend onto another filesystem. */
static int remove_item(int dir, const char *name, dev_t dev, int depth)
{
	struct stat st;
	if (depth > 64)
		return error(ELOOP);
	if (fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW))
		return -1;
	if (!S_ISDIR(st.st_mode))
		return unlinkat(dir, name, 0);
	if (st.st_dev != dev)
		return error(EXDEV);
	int fd = openat(dir, name, O_DIRECTORY | O_NOFOLLOW | O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	DIR *d = fdopendir(fd);
	if (!d) {
		close(fd);
		return -1;
	}
	struct dirent *e;
	int rc = 0;
	while ((e = readdir(d)))
		if (!dots(e->d_name) && remove_item(fd, e->d_name, dev, depth + 1)) {
			rc = -1;
			break;
		}
	closedir(d);
	return rc ? rc : unlinkat(dir, name, AT_REMOVEDIR);
}
int find_empty(const char *trash)
{
	int fd = open(trash, O_DIRECTORY | O_NOFOLLOW | O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	DIR *d = fdopendir(fd);
	if (!d) {
		close(fd);
		return -1;
	}
	struct stat st;
	int rc = fstat(fd, &st);
	struct dirent *e;
	while (!rc && (e = readdir(d)))
		if (!dots(e->d_name) && strcmp(e->d_name, ".origins"))
			rc = remove_item(fd, e->d_name, st.st_dev, 0);
	if (!rc && remove_item(fd, ".origins", st.st_dev, 0) && errno != ENOENT)
		rc = -1;
	closedir(d);
	return rc;
}
static int write_all(int fd, const char *p, size_t n)
{
	while (n) {
		ssize_t k = write(fd, p, n);
		if (k < 0 && errno == EINTR)
			continue;
		if (k <= 0)
			return -1;
		p += k;
		n -= k;
	}
	return 0;
}
/* Staging is automatic. Limit the entire tree, including resource forks.
 * The ordinary, user-requested Finder copy still copies links as links. */
typedef struct {
	dev_t dev;
	uint64_t bytes;
	unsigned entries;
	int single;
} Stage;

/* Allow reaching a mounted volume by its absolute path. From the selected
 * folder down, reject even bind mounts on the same filesystem on Linux. */
static int stage_open(int dir, const char *name, int flags)
{
#ifdef __linux__
	struct open_how how = {.flags = flags | O_CLOEXEC,
	                       .resolve = RESOLVE_NO_SYMLINKS | (dir == AT_FDCWD ? 0 : RESOLVE_NO_XDEV)};
	return syscall(SYS_openat2, dir, name, &how, sizeof how);
#else
	return openat(dir, name, flags | O_CLOEXEC | O_NOFOLLOW_ANY);
#endif
}

static int copy_item(int src, const char *from, int dst, const char *to, int depth, Stage *stage)
{
	struct stat st;
	if (depth > (stage ? FIND_STAGE_DEPTH : 48))
		return error(ELOOP);
	if (fstatat(src, from, &st, AT_SYMLINK_NOFOLLOW))
		return -1;
	if (mac_pending(st.st_dev)) return error(EAGAIN);
	if (stage) {
		if (st.st_dev != stage->dev) return error(EXDEV);
		if (depth && !stage->entries) return error(E2BIG);
		if (depth) stage->entries--;
		if (S_ISLNK(st.st_mode)) return error(ELOOP);
		if (stage->single && !S_ISREG(st.st_mode)) return error(EINVAL);
	}
	if (S_ISLNK(st.st_mode)) {
		char link[FIND_PATH];
		ssize_t n = readlinkat(src, from, link, sizeof link);
		if (n < 0)
			return -1;
		if (n == sizeof link)
			return error(ENAMETOOLONG);
		link[n] = 0;
		return symlinkat(link, dst, to);
	}
	if (S_ISDIR(st.st_mode)) {
		int fd = stage ? stage_open(src, from, O_DIRECTORY | O_RDONLY)
		               : openat(src, from, O_DIRECTORY | O_NOFOLLOW | O_RDONLY | O_CLOEXEC);
		if (fd < 0)
			return -1;
		DIR *d = fdopendir(fd);
		if (!d) {
			close(fd);
			return -1;
		}
		if (mkdirat(dst, to, 0700)) {
			closedir(d);
			return -1;
		}
		int out = openat(dst, to, O_DIRECTORY | O_NOFOLLOW | O_RDONLY | O_CLOEXEC);
		int rc = out < 0 ? -1 : 0;
		while (!rc) {
			errno = 0;
			struct dirent *e = readdir(d);
			if (!e) {
				if (errno)
					rc = -1;
				break;
			}
			if (mac_volume(st.st_dev) && !find_name_ok(e->d_name) &&
			    strcmp(e->d_name, "Icon\r") && !dots(e->d_name)) {
				rc = error(EINVAL);
				break;
			}
			if (!dots(e->d_name))
				rc = copy_item(fd, e->d_name, out, e->d_name, depth + 1, stage);
		}
		int saved = errno;
		closedir(d);
		if (out >= 0)
			close(out);
		if (rc) {
			struct stat ds;
			if (!fstatat(dst, to, &ds, AT_SYMLINK_NOFOLLOW))
				remove_item(dst, to, ds.st_dev, 0);
			errno = saved;
		}
		return rc;
	}
	if (!S_ISREG(st.st_mode))
		return error(EINVAL);
	int in = stage ? stage_open(src, from, O_RDONLY | O_NONBLOCK)
	               : openat(src, from, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	if (in < 0)
		return -1;
	if (fstat(in, &st) || !S_ISREG(st.st_mode)) {
		close(in);
		return error(EINVAL);
	}
#ifdef __linux__
	/* A failed, stale or over-capacity index must never downgrade a
	 * classic HFS loop mount to a successful data-fork-only copy. */
	if (major(st.st_dev) == LOOP_MAJOR && !mac_volume(st.st_dev)) {
		struct statfs fs;
		if (fstatfs(in, &fs) || fs.f_type == 0x4244 /* HFS_SUPER_MAGIC */) {
			close(in);
			return error(EIO);
		}
	}
#endif
	if (stage) {
		uint64_t bytes = st.st_size;
		if (mac_volume(st.st_dev)) {
			const MacFork *fork = mac_fork(st.st_ino);
			if (!fork) {
				close(in);
				return error(EIO);
			}
			bytes += (uint64_t)fork->size + sizeof fork->info;
		}
		if (bytes > stage->bytes) {
			close(in);
			return error(EFBIG);
		}
		stage->bytes -= bytes;
	}
	int out = openat(dst, to, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600 | (st.st_mode & 0100));
	if (out < 0) {
		close(in);
		return -1;
	}
	static char buf[16384];
	int rc = 0;
	off_t remaining = st.st_size;
	for (;;) {
		ssize_t n = read(in, buf, sizeof buf);
		if (!n) {
			if (stage && remaining) rc = error(EIO);
			break;
		}
		if (n < 0 && errno == EINTR)
			continue;
		if (stage && n > 0) {
			if (n > remaining) {
				rc = error(EFBIG);
				break;
			}
			remaining -= n;
		}
		if (n < 0 || write_all(out, buf, n)) {
			rc = -1;
			break;
		}
		if (find_progress && find_progress(n)) {
			rc = error(ECANCELED);
			break;
		}
	}
	if (close(out))
		rc = -1;
	if (!rc && mac_volume(st.st_dev)) {
		const char *leaf = strrchr(to, '/');
		if (!leaf)
			rc = mac_export(&st, dst, to);
		else {
			char parent[FIND_PATH];
			snprintf(parent, sizeof parent, "%.*s", (int)(leaf - to), to);
			int d = open(*parent ? parent : "/", O_DIRECTORY | O_RDONLY | O_NOFOLLOW);
			rc = d < 0 ? -1 : mac_export(&st, d, leaf + 1);
			if (d >= 0)
				close(d);
		}
	}
	int saved = errno;
	close(in);
	if (rc)
		unlinkat(dst, to, 0);
	errno = saved;
	return rc;
}

/* desk stage-app takes a file destination. stage-folder takes a new
 * directory destination and keeps the original leaf, even when only the
 * selected file and its own sidecars are safe to copy. */
static int stage_file(int src, const char *app, int dst, const char *name, Stage *stage)
{
	stage->single = 1;
	if (copy_item(src, app, dst, name, 0, stage)) return -1;
	if (mac_volume(stage->dev)) return 0; /* mac_export wrote both forks */
	const char *side[] = {".finf", ".rsrc"};
	int written[2] = {-1, -1}, rc = 0;
	for (int k = 0; k < 2; k++) {
		int in = stage_open(src, side[k], O_RDONLY | O_DIRECTORY);
		if (in < 0) {
			if (errno == ENOENT) continue;
			rc = -1;
			break;
		}
		struct stat st;
		rc = fstatat(in, app, &st, AT_SYMLINK_NOFOLLOW);
		if (rc && errno == ENOENT) {
			close(in);
			rc = 0;
			continue;
		}
		if (!rc && mkdirat(dst, side[k], 0700) && errno != EEXIST) rc = -1;
		if (!rc) {
			int out = stage_open(dst, side[k], O_RDONLY | O_DIRECTORY);
			rc = out < 0 ? -1 : copy_item(in, app, out, name, 0, stage);
			if (!rc) written[k] = out;
			else if (out >= 0) close(out);
		}
		close(in);
		if (rc) break;
	}
	int saved = errno;
	for (int k = 0; k < 2; k++)
		if (written[k] >= 0) {
			if (rc) unlinkat(written[k], name, 0);
			close(written[k]);
		}
	if (rc) unlinkat(dst, name, 0);
	errno = saved;
	return rc;
}

static int stage_parent(const char *path, char *parent, const char **leaf)
{
	const char *slash = strrchr(path, '/');
	if (path[0] != '/' || strlen(path) >= FIND_PATH || strstr(path, "//") ||
	    strstr(path, "/./") || strstr(path, "/../") || !find_name_ok(slash + 1))
		return error(EINVAL);
	*leaf = slash + 1;
	snprintf(parent, FIND_PATH, "%.*s", slash == path ? 1 : (int)(slash - path), path);
	return stage_open(AT_FDCWD, parent, O_RDONLY | O_DIRECTORY);
}

/* A loose application on the Desktop, at a disk root, etc. gives no
 * indication that the other contents belong to the application. */
static int loose_app(const char *parent, int dir, dev_t dev)
{
	const char *home = getenv("HOME"), *base = strrchr(parent, '/') + 1;
	if (!*base || (home && !strcmp(home, parent)) || strstr(parent, "/.") ||
	    (!strncmp(parent, "/home/", 6) && !strchr(parent + 6, '/'))) return 1;
	static const char *const roots[] = {"/etc", "/bin", "/sbin", "/lib", "/boot", "/dev",
	                                    "/sys", "/proc", "/usr", "/var", "/run", "/root"};
	for (unsigned i = 0; i < sizeof roots / sizeof *roots; i++) {
		size_t len = strlen(roots[i]);
		if (!strncmp(parent, roots[i], len) && (!parent[len] || parent[len] == '/')) return 1;
	}
	static const char *const broad[] = {"home", "tmp", "Volumes", "SCSI", "Desktop", "Desktop Folder",
	                                    "Downloads", "Documents", "Applications", "Applications (Mac OS 9)",
	                                    "System Folder", "Control Panels", "Extensions", "Library",
	                                    "Utilities", "Movies", "Music", "Pictures", "Public", "Shared"};
	for (unsigned i = 0; i < sizeof broad / sizeof *broad; i++)
		if (!strcasecmp(base, broad[i])) return 1;
	/* Crossing back to the parent of a mount is forbidden by NO_XDEV. */
	int up = stage_open(dir, "..", O_RDONLY | O_DIRECTORY);
	if (up < 0) return errno == EXDEV ? 1 : -1;
	struct stat st;
	int rc = fstat(up, &st);
	close(up);
	return rc ? -1 : st.st_dev != dev;
}

/* What a staging copy will read, for the Opening dialog's bar
 * (launch_send.c): regular files under dir, within the staging limits.
 * Only a guide: the copy keeps its own checks. */
unsigned long long find_stage_bytes;
static uint64_t stage_size(int dir, int depth, int *entries)
{
	uint64_t total = 0;
	int fd = dup(dir);
	DIR *d = fd < 0 ? NULL : fdopendir(fd);
	if (!d) {
		if (fd >= 0) close(fd);
		return 0;
	}
	struct dirent *e;
	while ((e = readdir(d)) && --*entries > 0) {
		if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
			continue;
		struct stat st;
		if (fstatat(dirfd(d), e->d_name, &st, AT_SYMLINK_NOFOLLOW))
			continue;
		if (S_ISREG(st.st_mode))
			total += st.st_size;
		else if (S_ISDIR(st.st_mode) && depth < FIND_STAGE_DEPTH) {
			int sub = openat(dirfd(d), e->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
			if (sub >= 0) {
				total += stage_size(sub, depth + 1, entries);
				close(sub);
			}
		}
	}
	closedir(d);
	return total;
}

int find_stage(const char *app, const char *dst, int with_folder)
{
	char parent[FIND_PATH], target[FIND_PATH];
	const char *leaf, *name;
	int src = stage_parent(app, parent, &leaf);
	if (src < 0) return -1;
	int out = stage_parent(dst, target, &name), rc = -1;
	struct stat s, d, file;
	if (out < 0 || fstat(out, &d) || fstat(src, &s) || fstatat(src, leaf, &file, AT_SYMLINK_NOFOLLOW))
		goto done;
	if (!S_ISREG(file.st_mode) || s.st_dev != file.st_dev) {
		errno = EINVAL;
		goto done;
	}
	/* This runs in a new process. Finder's catalog is not inherited. */
	if (!strncmp(app, MAC_VOLUME "/", sizeof MAC_VOLUME)) {
		if (mac_index("/dev/sdc", s.st_dev)) goto done;
	} else {
		mac_index_scsi(app, s.st_dev);
#ifdef __linux__
		struct statfs fs;
		if (fstatfs(src, &fs)) goto done;
		if (fs.f_type == 0x4244 && !mac_volume(s.st_dev)) { /* Linux HFS */
			errno = EIO;
			goto done;
		}
#endif
	}
	/* Only automatic folder imports need a size cap. Single-file staging
	 * also handles explicitly selected documents such as large movies. */
	Stage stage = {.dev = s.st_dev, .entries = FIND_STAGE_ENTRIES,
	               .bytes = with_folder ? FIND_STAGE_MIB * 1024 * 1024 : UINT64_MAX};
	if (!with_folder) {
		rc = stage_file(src, leaf, out, name, &stage);
		goto done;
	}
	if (d.st_uid != getuid() || (d.st_mode & 077)) {
		errno = EPERM;
		goto done;
	}
	int loose = loose_app(parent, src, s.st_dev);
	if (loose < 0) goto done;
	if (find_progress) {
		int entries = FIND_STAGE_ENTRIES;
		find_stage_bytes = loose ? (uint64_t)file.st_size : stage_size(src, 0, &entries);
	}
	if (loose) {
		if (mkdirat(out, name, 0700)) goto done;
	} else {
		size_t len = strlen(parent);
		if (!strncmp(parent, dst, len) && dst[len] == '/') {
			errno = EINVAL;
			goto done;
		}
		if (copy_item(src, ".", out, name, 0, &stage)) goto done;
	}
	int dir = stage_open(out, name, O_RDONLY | O_DIRECTORY);
	if (dir >= 0) {
		rc = loose ? stage_file(src, leaf, dir, leaf, &stage)
		           : fstatat(dir, leaf, &file, AT_SYMLINK_NOFOLLOW);
		if (!rc && !S_ISREG(file.st_mode)) rc = error(EINVAL);
		close(dir);
	}
	if (rc) {
		int saved = errno;
		remove_item(out, name, d.st_dev, 0);
		errno = saved;
	}
done:;
	int saved = errno;
	close(src);
	if (out >= 0) close(out);
	errno = saved;
	return rc;
}

/* ExtFS stores Finder information and resource forks beside each item.
 * Move those first, undoing completed steps if the main transfer fails. */
static int helper(char *out, const char *p, const char *kind, int create)
{
	const char *tail = strrchr(p, '/');
	char dir[FIND_PATH];
	if (!tail || snprintf(dir, sizeof dir, "%.*s/%s", (int)(tail - p), p, kind) >= FIND_PATH)
		return error(EINVAL);
	struct stat st;
	if (create && folder(dir))
		return -1;
	if (!lstat(dir, &st) && !S_ISDIR(st.st_mode))
		return error(ENOTDIR);
	return find_join(out, dir, tail + 1);
}
static int transfer_one(const char *a, const char *b, int copy)
{
	return copy ? copy_item(AT_FDCWD, a, AT_FDCWD, b, 0, NULL) : exclusive(a, b);
}
int find_transfer(const char *src, const char *dst, int copy)
{
	const char *side[] = {".finf", ".rsrc"};
	char from[2][FIND_PATH], to[2][FIND_PATH];
	struct stat st;
	if (!strcmp(src, dst) || !strcmp(src, "/") ||
	    (!strncmp(src, dst, strlen(src)) && dst[strlen(src)] == '/'))
		return error(EINVAL);
	if (lstat(src, &st))
		return -1;
	if (mac_pending(st.st_dev)) return error(EAGAIN);
	if (mac_volume(st.st_dev)) {
		if (!copy)
			return error(EROFS);
		return copy_item(AT_FDCWD, src, AT_FDCWD, dst, 0, NULL);
	}
	if (!lstat(dst, &st))
		return error(EEXIST);
	if (errno != ENOENT)
		return -1;
	int changed = 0;
	for (int k = 0; k < 2; k++) {
		if (helper(from[k], src, side[k], 0) || helper(to[k], dst, side[k], 0))
			goto fail;
		if (!lstat(to[k], &st)) {
			errno = EEXIST;
			goto fail;
		}
		if (errno != ENOENT)
			goto fail;
		if (lstat(from[k], &st)) {
			if (errno == ENOENT)
				continue;
			goto fail;
		}
		if (!S_ISREG(st.st_mode)) {
			errno = EINVAL;
			goto fail;
		}
		if (helper(to[k], dst, side[k], 1) || transfer_one(from[k], to[k], copy))
			goto fail;
		changed |= 1 << k;
	}
	if (!transfer_one(src, dst, copy))
		return 0;
fail:;
	int saved = errno;
	for (int k = 0; k < 2; k++)
		if (changed & (1 << k)) {
			if (copy)
				unlink(to[k]);
			else
				exclusive(to[k], from[k]);
		}
	return error(saved);
}
int find_trash(const char *src, const char *trash)
{
	char meta[FIND_PATH], dst[FIND_PATH], key[FIND_PATH], leaf[256];
	const char *name = strrchr(src, '/');
	if (!name || !find_name_ok(++name))
		return error(EINVAL);
	if (folder(trash) || find_join(meta, trash, ".origins") || folder(meta))
		return -1;
	for (int i = 0; i < 1000; i++) {
		if (!i)
			strcpy(leaf, name);
		else
			snprintf(leaf, sizeof leaf, "%.244s %d", name, i);
		if (find_join(dst, trash, leaf) || find_join(key, meta, leaf))
			return -1;
		int fd = open(key, O_CREAT | O_WRONLY | O_EXCL, 0600);
		if (fd < 0) {
			if (errno == EEXIST)
				continue;
			return -1;
		}
		int bad = write_all(fd, src, strlen(src));
		if (close(fd))
			bad = -1;
		if (!bad && !find_transfer(src, dst, 0)) {
			strcpy(find_trashed, dst);
			return 0;
		}
		int saved = errno;
		unlink(key);
		if (saved != EEXIST)
			return error(saved);
	}
	return error(EEXIST);
}
int find_recover(const char *src, const char *trash, const char *target)
{
	char key[FIND_PATH], meta[FIND_PATH], dst[FIND_PATH];
	const char *base = strrchr(src, '/');
	if (!base || base - src != (int)strlen(trash) || strncmp(src, trash, strlen(trash)))
		return error(EINVAL);
	if (find_join(meta, trash, ".origins") || folder(meta) || find_join(key, meta, base + 1))
		return -1;
	if (target) {
		if (find_transfer(src, target, 0))
			return -1;
		unlink(key);
		return 0;
	}
	int fd = open(key, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0)
		return -1;
	ssize_t n = read(fd, dst, sizeof dst);
	close(fd);
	if (n <= 0 || n == sizeof dst || dst[0] != '/')
		return error(EINVAL);
	dst[n] = 0;
	/* A shared volume can supply its own .origins files. Resolve the
	 * parent and confine Put Away to that mount, including symlinks. */
	const char *leaf = strrchr(trash, '/');
	if (leaf && !strncmp(leaf, "/.Trash-", 8)) {
		char *end = strrchr(dst, '/');
		if (end == dst || !find_name_ok(end + 1) || memchr(dst, 0, n)) return error(EINVAL);
		*end = 0;
		char *parent = realpath(dst, NULL);
		*end = '/';
		if (!parent) return -1;
		size_t len = leaf - trash;
		int safe = !strncmp(parent, trash, len) && (!parent[len] || parent[len] == '/');
		free(parent);
		if (!safe) return error(EPERM);
	}
	if (find_transfer(src, dst, 0))
		return -1;
	unlink(key);
	return 0;
}

int find_restore(const char *src, const char *trash) { return find_recover(src, trash, NULL); }
