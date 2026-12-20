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
#include <sys/vfs.h>
#endif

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
/* O_EXCL at every leaf. Copy links as links and reject devices and pipes. */
static int copy_item(int src, const char *from, int dst, const char *to, int depth)
{
	struct stat st;
	if (depth > 48)
		return error(ELOOP);
	if (fstatat(src, from, &st, AT_SYMLINK_NOFOLLOW))
		return -1;
	if (mac_pending(st.st_dev)) return error(EAGAIN);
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
		int fd = openat(src, from, O_DIRECTORY | O_NOFOLLOW | O_RDONLY | O_CLOEXEC);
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
				rc = copy_item(fd, e->d_name, out, e->d_name, depth + 1);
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
	int in = openat(src, from, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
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
	int out = openat(dst, to, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600 | (st.st_mode & 0100));
	if (out < 0) {
		close(in);
		return -1;
	}
	static char buf[16384];
	int rc = 0;
	for (;;) {
		ssize_t n = read(in, buf, sizeof buf);
		if (!n)
			break;
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0 || write_all(out, buf, n)) {
			rc = -1;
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
	return copy ? copy_item(AT_FDCWD, a, AT_FDCWD, b, 0) : exclusive(a, b);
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
		return copy_item(AT_FDCWD, src, AT_FDCWD, dst, 0);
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
		if (!bad && !find_transfer(src, dst, 0))
			return 0;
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
