// SPDX-License-Identifier: GPL-2.0-or-later
/* Construct a throwaway HFS volume from a Finder copy. Never use libhfs to
 * edit an input volume. Boot code comes from the user's System 7 app base. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <hfs.h>
#include <linux/openat2.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>

#define MIB (1024U * 1024U)
static unsigned char buffer[32768];
static hfsvol *volume;
static unsigned entries, used;

static void fail(const char *what)
{
	fprintf(stderr, "System Folder: %s\n", what);
	exit(1);
}

static void check(int result)
{
	if (result < 0) fail(hfs_error ? hfs_error : "Cannot create HFS disk.");
}

static int open_item(int parent, const char *path, int directory, int optional)
{
	struct open_how how = {
		.flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK | (directory ? O_DIRECTORY : 0),
		.resolve = RESOLVE_NO_SYMLINKS | (parent == AT_FDCWD ? 0 : RESOLVE_BENEATH | RESOLVE_NO_XDEV)
	};
	int fd = syscall(SYS_openat2, parent, path, &how, sizeof how);
	if (fd < 0 && !(optional && errno == ENOENT)) fail("Cannot open a file, link or nested volume.");
	return fd;
}

/* First pass measures both forks. The second uses the same limits, even
 * if something changed after the first pass. */
static void copy_fork(int fd, hfsfile *file, int resource)
{
	struct stat st;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < 0 || st.st_size > 128 * MIB - used)
		fail("Expected regular files totaling at most 128 MiB.");
	used += st.st_size;
	if (file) {
		check(hfs_setfork(file, resource));
		for (off_t left = st.st_size; left;) {
			ssize_t n = read(fd, buffer, left < (off_t)sizeof buffer ? (size_t)left : sizeof buffer);
			if (n <= 0 || hfs_write(file, buffer, n) != (unsigned long)n)
				fail("Cannot copy both forks. Check free space.");
			left -= n;
		}
	}
	close(fd);
}

static void add_file(int dir, int info, int rsrc, const char *name, int top)
{
	unsigned char finfo[33] = {0};
	int system = top && !strcmp(name, "System");
	int finder = top && !strcmp(name, "Finder");
	int fork = rsrc < 0 ? -1 : open_item(rsrc, name, 0, 1);
	if ((system || finder) && fork < 0) fail("Copy System and Finder with their .rsrc resource forks.");
	int fd = info < 0 ? -1 : open_item(info, name, 0, 1);
	if (fd >= 0) {
		struct stat st;
		if (fstat(fd, &st) || !S_ISREG(st.st_mode) || read(fd, finfo, 32) < 10)
			fail("Invalid .finf Finder information.");
		close(fd);
	} else if (system || finder) {
		memcpy(finfo, system ? "zsysMACS" : "FNDRMACS", 8);
	}
	hfsfile *file = NULL;
	if (volume) {
		char type[5] = {0}, creator[5] = {0};
		memcpy(type, finfo, 4);
		memcpy(creator, finfo + 4, 4);
		file = hfs_create(volume, name, type, creator);
		if (!file) fail(hfs_error);
	}
	copy_fork(open_item(dir, name, 0, 0), file, 0);
	if (fork >= 0) copy_fork(fork, file, 1);
	if (file) {
		hfsdirent entry;
		check(hfs_fstat(file, &entry));
		entry.fdflags = (finfo[8] << 8) | finfo[9];
		entry.fdlocation.v = (finfo[10] << 8) | finfo[11];
		entry.fdlocation.h = (finfo[12] << 8) | finfo[13];
		check(hfs_fsetattr(file, &entry));
		check(hfs_close(file));
	}
}

static void populate(int fd, unsigned depth)
{
	if (depth > 16) fail("Too many nested folders.");
	DIR *dir = fdopendir(fd);
	if (!dir) fail("Cannot read the folder.");
	int info = open_item(fd, ".finf", 1, 1), rsrc = open_item(fd, ".rsrc", 1, 1);
	for (;;) {
		errno = 0;
		struct dirent *item = readdir(dir);
		if (!item) {
			if (errno) fail("Cannot list the folder.");
			break;
		}
		const char *name = item->d_name;
		if (!strcmp(name, ".") || !strcmp(name, "..") || !strcmp(name, ".finf") ||
		    !strcmp(name, ".rsrc") || !strcmp(name, ".DS_Store")) continue;
		if (++entries > 4096) fail("The folder contains more than 4096 items.");
		if (strlen(name) > HFS_MAX_FLEN || strchr(name, ':'))
			fail("Use classic Mac names of at most 31 bytes without colons.");
		struct stat st;
		if (fstatat(fd, name, &st, AT_SYMLINK_NOFOLLOW)) fail("A file disappeared.");
		if (S_ISDIR(st.st_mode)) {
			unsigned long parent = 0;
			if (volume) {
				parent = hfs_getcwd(volume);
				check(hfs_mkdir(volume, name));
				check(hfs_chdir(volume, name));
			}
			populate(open_item(fd, name, 1, 0), depth + 1);
			if (volume) check(hfs_setcwd(volume, parent));
		} else if (S_ISREG(st.st_mode)) {
			add_file(fd, info, rsrc, name, !depth);
		} else fail("Links and special files cannot be booted.");
	}
	if (info >= 0) close(info);
	if (rsrc >= 0) close(rsrc);
	closedir(dir);
}

int main(int argc, char **argv)
{
	if (argc != 4 || !getuid() || getuid() != geteuid()) return 1;
	unsigned char boot[1024];
	int base = open_item(AT_FDCWD, argv[2], 0, 0);
	if (read(base, boot, sizeof boot) != sizeof boot || memcmp(boot, "LK", 2) ||
	    memcmp(boot + 10, "\006System", 7) || memcmp(boot + 26, "\006Finder", 7))
		fail("The System 7 app base has no compatible boot blocks.");
	close(base);
	int dir = open_item(AT_FDCWD, argv[1], 1, 0);
	populate(open_item(dir, ".", 1, 0), 0);
	/* Allow for catalog, extents, allocation rounding and guest scratch. */
	unsigned size = (used + used / 8 + entries * 8192 + 9 * MIB - 1) & ~(MIB - 1);
	int fd = open(argv[3], O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	struct statvfs space;
	if (fd < 0 || fstatvfs(fd, &space) ||
	    (uint64_t)space.f_bavail * space.f_frsize < 2 * size + 16 * MIB || ftruncate(fd, size))
		fail("Cannot allocate the private HFS image. Check disk space.");
	char path[48];
	snprintf(path, sizeof path, "/proc/self/fd/%d", fd);
	check(hfs_format(path, 0, 0, "Startup Disk", 0, NULL));
	volume = hfs_mount(path, 0, HFS_MODE_RDWR);
	if (!volume) fail(hfs_error);
	check(hfs_mkdir(volume, "System Folder"));
	check(hfs_chdir(volume, "System Folder"));
	entries = used = 0;
	populate(dir, 0);
	hfsvolent v;
	check(hfs_vstat(volume, &v));
	v.blessed = hfs_getcwd(volume);
	check(hfs_vsetattr(volume, &v));
	check(hfs_umount(volume));
	if (pwrite(fd, boot, sizeof boot, 0) != sizeof boot || fsync(fd) || close(fd))
		fail("Cannot finish startup disk.");
	return 0;
}
