// SPDX-License-Identifier: GPL-2.0-or-later
/* macrom-import: install the user's own Mac ROM as /etc/macbox/ROM.
 *
 * Images built with NO_ROM=1 carry no Mac ROM (docs/universal-image.md,
 * "Beta images without a ROM"). At boot, /etc/init.d/S04macrom runs this
 * program to take a "Mac ROM" file the user saved on their own Mac:
 *
 *   macrom-import [--dest FILE] [--status FILE] hfs DEVICE
 *       look for "Mac ROM" at the top of the HFS volume DEVICE (the real
 *       Mac's startup volume), in its folder "Copland" or on its desktop
 *   macrom-import [--dest FILE] [--status FILE] home UID GID DIR
 *       look for DIR/Mac/Mac ROM (the user's ~/Mac), read as UID:GID
 *   macrom-import check FILE
 *       classify FILE and say what Copland would do with it
 *
 * The file is read by a child process that has dropped to an unprivileged
 * user (nobody for the volume, the owner for ~/Mac), with no new
 * privileges, a CPU and memory limit and an alarm. For the volume it uses
 * libhfs on a read-only descriptor that root opened, never a kernel
 * mount, so a malformed volume written by Mac OS can at worst make that
 * child fail. Root only reads at most 1 MB + 1 byte from a pipe and checks
 * them: the ROM checksum (the first long is the sum of the 16-bit words
 * after it) and the class rules of the installer (tools/installer/core.c,
 * ci_rom_class: 512 KB or 1 MB, version 0x067C, the same rule as MacBox's
 * CheckROM). Classes A, B and C are installed root-owned, mode 0444, with
 * one link, as MacBox needs to share the pages (main_macbox.cpp). A class D
 * ROM (SE/30, II, IIx, IIcx) cannot run MacBox and is not installed.
 *
 * An existing destination is never replaced. Exit status: 0 installed,
 * 1 no file found, 2 found but not installed, 3 error, 4 a ROM is already
 * installed ("check": 0 usable, 2 not usable).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#include "../../tools/installer/core.h"

#ifndef NO_LIBHFS
#include <hfs.h>
#include "os.h"
#endif

/* openat2(2), as <linux/openat2.h> has it; spelt out because the static
 * musl build has no kernel headers */
struct open_how {
	uint64_t flags, mode, resolve;
};
#define RESOLVE_NO_XDEV 0x01
#define RESOLVE_NO_MAGICLINKS 0x02
#define RESOLVE_NO_SYMLINKS 0x04
#define RESOLVE_BENEATH 0x08

#define ROM_MAX (1024u * 1024u)
#define NOBODY 65534

static unsigned char rom[ROM_MAX + 2];
static const char *dest = "/etc/macbox/ROM";
static const char *status_path;

/* What the volume child looks for, in this order. Copland Installer's
 * Save ROM proposes "Mac ROM" in the folder the user picks. */
static const char *const hfs_names[] = {
	":Mac ROM", ":Copland:Mac ROM", ":Desktop Folder:Mac ROM",
};
#define NHFS (sizeof hfs_names / sizeof hfs_names[0])

static uint32_t be32(const unsigned char *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* ---------------------------------------------------------------- checks */

enum verdict { V_INSTALL, V_UNUSABLE, V_DAMAGED };

struct romcheck {
	enum verdict v;
	char cls;		/* ci_rom_class, or 0 when damaged */
	uint32_t first, sum;
	unsigned version;
	size_t size;
};

static struct romcheck check_rom(const unsigned char *b, size_t n)
{
	struct romcheck r = { V_DAMAGED, 0, 0, 0, 0, n };
	if (n < 16 || n > ROM_MAX || (n & 1))
		return r;
	r.first = be32(b);
	r.version = (unsigned)b[8] << 8 | b[9];
	for (size_t i = 4; i < n; i += 2)
		r.sum += (uint32_t)b[i] << 8 | b[i + 1];
	/* Every Mac ROM from the Plus on is a power of two of at least 128 KB */
	if (r.sum != r.first || (n != 131072 && n != 262144 && n != 524288 && n != 1048576))
		return r;
	r.cls = ci_rom_file_class(b, (uint32_t)n);
	r.v = ci_rom_saveable(r.cls) ? V_INSTALL : V_UNUSABLE;
	return r;
}

static const char *class_note(const struct romcheck *r)
{
	switch (r->cls) {
	case 'A': return "the tested Quadra/Centris 610, 650 and 800 ROM: Mac OS runs under Copland";
	case 'B': return "same family as the tested Quadra ROM, never run: Mac OS may not start";
	case 'C': return "32-bit clean, never run under Copland: Mac OS may not start";
	default: break;
	}
	if (r->version == 0x0178)
		return "the ROM of a Macintosh II, IIx, IIcx or SE/30, which is not 32-bit clean";
	return "not a 32-bit-clean ROM of 512 KB or 1 MB";
}

static void report(const struct romcheck *r, const char *source)
{
	switch (r->v) {
	case V_DAMAGED:
		printf("Mac ROM: %s: %zu bytes, not a complete copy of a Mac ROM "
		       "(checksum %08lX, file says %08lX). Save the ROM again on the Mac "
		       "with Copland Installer's Save ROM.\n", source, r->size,
		       (unsigned long)r->sum, (unsigned long)r->first);
		break;
	case V_UNUSABLE:
		printf("Mac ROM: %s: %zu KB ROM %08lX, version %04X: %s. Mac OS under Copland "
		       "needs a 32-bit-clean ROM (512 KB or 1 MB), for example one saved on a "
		       "Quadra, Centris, IIci, IIsi, IIvx or LC that you own. Linux and the "
		       "Copland desktop work without it.\n", source, r->size / 1024,
		       (unsigned long)r->first, r->version, class_note(r));
		break;
	case V_INSTALL:
		printf("Mac ROM: %s: %zu KB ROM %08lX, class %c: %s.\n", source, r->size / 1024,
		       (unsigned long)r->first, r->cls, class_note(r));
		break;
	}
}

static void write_status(const char *state, const struct romcheck *r, const char *source)
{
	if (!status_path)
		return;
	char tmp[PATH_MAX];
	if (snprintf(tmp, sizeof tmp, "%s.new", status_path) >= (int)sizeof tmp)
		return;
	FILE *f = fopen(tmp, "we");
	if (!f)
		return;
	fprintf(f, "state=%s\n", state);
	if (r) {
		fprintf(f, "class=%c\nfirst=%08lX\nversion=%04X\nsize=%zu\n", r->cls ? r->cls : '-',
		        (unsigned long)r->first, r->version, r->size);
	}
	if (source)
		fprintf(f, "source=%s\n", source);
	if (fclose(f) == 0)
		rename(tmp, status_path);
	else
		unlink(tmp);
}

/* ------------------------------------------------------------ installing */

static int install(const unsigned char *b, size_t n)
{
	char tmp[PATH_MAX];
	if (snprintf(tmp, sizeof tmp, "%s.new", dest) >= (int)sizeof tmp)
		return -1;
	unlink(tmp);
	int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0444);
	if (fd < 0)
		return -1;
	int ok = (geteuid() != 0 || fchown(fd, 0, 0) == 0) && fchmod(fd, 0444) == 0;
	for (size_t done = 0; ok && done < n;) {
		ssize_t w = write(fd, b + done, n - done);
		if (w <= 0)
			ok = 0;
		else
			done += (size_t)w;
	}
	ok = ok && fsync(fd) == 0;
	ok = close(fd) == 0 && ok;
	/* never replace a ROM that is already there */
	if (ok && syscall(SYS_renameat2, AT_FDCWD, tmp, AT_FDCWD, dest, 1 /* RENAME_NOREPLACE */) != 0) {
		ok = (errno == EINVAL || errno == ENOSYS) && link(tmp, dest) == 0;
		unlink(tmp);
	}
	if (!ok) {
		int e = errno;
		unlink(tmp);
		errno = e;
		return -1;
	}
	char dir[PATH_MAX];
	snprintf(dir, sizeof dir, "%s", dest);
	char *slash = strrchr(dir, '/');
	if (slash) {
		*slash = 0;
		int d = open(*dir ? dir : "/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		if (d >= 0) {
			fsync(d);
			close(d);
		}
	}
	return 0;
}

/* --------------------------------------------------- the unprivileged reader */

static void drop_to(uid_t uid, gid_t gid)
{
	struct rlimit cpu = { 30, 30 }, mem = { 32u << 20, 32u << 20 }, none = { 0, 0 };
	if (geteuid() == 0 &&
	    (setgroups(0, NULL) || setresgid(gid, gid, gid) || setresuid(uid, uid, uid)))
		_exit(3);
	if (uid != 0 && (getuid() == 0 || geteuid() == 0))
		_exit(3);
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) ||
	    setrlimit(RLIMIT_CPU, &cpu) || setrlimit(RLIMIT_AS, &mem) ||
	    setrlimit(RLIMIT_FSIZE, &none) || setrlimit(RLIMIT_CORE, &none))
		_exit(3);
	alarm(60);
}

/* The child writes one byte (index of what it found, 0xff: nothing), then
 * the file's bytes. Stops after ROM_MAX + 1 bytes: root needs no more to
 * tell that a file is too large. */
static int send_all(int out, const unsigned char *b, size_t n)
{
	while (n) {
		ssize_t w = write(out, b, n);
		if (w <= 0)
			return -1;
		b += w;
		n -= (size_t)w;
	}
	return 0;
}

#ifndef NO_LIBHFS
/* libhfs's medium layer (os.h) on the descriptor root opened read-only.
 * It replaces libhfs's os/unix.c (hfsutils, Robert Leslie, GPL version 2
 * or later), which would open a path, and follows its block arithmetic. */
static int medium_fd = -1;

int os_open(void **priv, const char *path, int mode)
{
	(void)path;
	if ((mode & HFS_MODE_MASK) != HFS_MODE_RDONLY) {
		hfs_error = "read-only medium";
		errno = EROFS;
		return -1;
	}
	int fd = dup(medium_fd);
	if (fd < 0) {
		hfs_error = "error opening medium";
		return -1;
	}
	*priv = (void *)(intptr_t)fd;
	return 0;
}

int os_close(void **priv)
{
	int fd = (int)(intptr_t)*priv;
	*priv = (void *)(intptr_t)-1;
	return close(fd) ? -1 : 0;
}

int os_same(void **priv, const char *path)
{
	(void)priv;
	(void)path;
	return 0;
}

unsigned long os_seek(void **priv, unsigned long offset)
{
	int fd = (int)(intptr_t)*priv;
	off_t r = offset == (unsigned long)-1 ? lseek(fd, 0, SEEK_END)
	                                      : lseek(fd, (off_t)offset << HFS_BLOCKSZ_BITS, SEEK_SET);
	if (r == -1) {
		hfs_error = "error seeking medium";
		return (unsigned long)-1;
	}
	return (unsigned long)(r >> HFS_BLOCKSZ_BITS);
}

unsigned long os_read(void **priv, void *buf, unsigned long len)
{
	int fd = (int)(intptr_t)*priv;
	ssize_t r = read(fd, buf, (size_t)len << HFS_BLOCKSZ_BITS);
	if (r == -1) {
		hfs_error = "error reading from medium";
		return (unsigned long)-1;
	}
	return (unsigned long)r >> HFS_BLOCKSZ_BITS;
}

unsigned long os_write(void **priv, const void *buf, unsigned long len)
{
	(void)priv;
	(void)buf;
	(void)len;
	hfs_error = "read-only medium";
	errno = EROFS;
	return (unsigned long)-1;
}

static void child_hfs(int out)
{
	drop_to(NOBODY, NOBODY);
	hfsvol *vol = hfs_mount("medium", 0, HFS_MODE_RDONLY);
	if (!vol) {
		fprintf(stderr, "macrom-import: not a readable HFS volume (%s)\n",
		        hfs_error ? hfs_error : "unknown error");
		_exit(4);
	}
	for (unsigned i = 0; i < NHFS; i++) {
		hfsdirent ent;
		if (hfs_stat(vol, hfs_names[i], &ent) < 0 || (ent.flags & HFS_ISDIR))
			continue;
		hfsfile *f = hfs_open(vol, hfs_names[i]);
		if (!f || hfs_setfork(f, 0) < 0)
			_exit(4);
		unsigned char idx = (unsigned char)i;
		if (send_all(out, &idx, 1))
			_exit(3);
		size_t total = 0;
		while (total <= ROM_MAX) {
			size_t want = ROM_MAX + 1 - total;
			if (want > 32768)
				want = 32768;
			unsigned long got = hfs_read(f, rom, want);
			if (got == (unsigned long)-1)
				_exit(4);
			if (got == 0)
				break;
			if (send_all(out, rom, got))
				_exit(3);
			total += got;
		}
		_exit(0);
	}
	unsigned char none = 0xff;
	send_all(out, &none, 1);
	_exit(1);
}
#endif

static void child_home(int out, uid_t uid, gid_t gid, const char *home)
{
	drop_to(uid, gid);
	struct open_how dir_how = { .flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC,
	                            .resolve = RESOLVE_NO_SYMLINKS | RESOLVE_NO_MAGICLINKS };
	int dir = (int)syscall(SYS_openat2, AT_FDCWD, home, &dir_how, sizeof dir_how);
	unsigned char none = 0xff;
	if (dir < 0) {
		send_all(out, &none, 1);
		_exit(1);
	}
	struct open_how how = { .flags = O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC,
	                        .resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS |
	                                   RESOLVE_NO_MAGICLINKS | RESOLVE_NO_XDEV };
	int fd = (int)syscall(SYS_openat2, dir, "Mac/Mac ROM", &how, sizeof how);
	if (fd < 0) {
		if (errno != ENOENT) {
			fprintf(stderr, "macrom-import: %s/Mac/Mac ROM: %s\n", home, strerror(errno));
			_exit(4);
		}
		send_all(out, &none, 1);
		_exit(1);
	}
	struct stat st;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != uid) {
		fprintf(stderr, "macrom-import: %s/Mac/Mac ROM is not a plain file of its own\n", home);
		_exit(4);
	}
	unsigned char idx = 0;
	if (send_all(out, &idx, 1))
		_exit(3);
	size_t total = 0;
	while (total <= ROM_MAX) {
		ssize_t got = read(fd, rom, ROM_MAX + 1 - total < 32768 ? ROM_MAX + 1 - total : 32768);
		if (got < 0)
			_exit(4);
		if (got == 0)
			break;
		if (send_all(out, rom, (size_t)got))
			_exit(3);
		total += (size_t)got;
	}
	_exit(0);
}

/* Fork the reader and collect what it sends: the found index (or -1) and
 * up to ROM_MAX + 1 bytes in rom[]. Returns -2 when the reader failed. */
static int collect(int kind, uid_t uid, gid_t gid, const char *arg, size_t *len)
{
	int p[2];
	if (pipe2(p, O_CLOEXEC))
		return -2;
	fflush(stdout);
	pid_t pid = fork();
	if (pid < 0)
		return -2;
	if (pid == 0) {
		close(p[0]);
#ifndef NO_LIBHFS
		if (kind == 'h')
			child_hfs(p[1]);
#endif
		child_home(p[1], uid, gid, arg);
	}
	close(p[1]);
	unsigned char idx = 0xff;
	ssize_t got = read(p[0], &idx, 1);
	size_t total = 0;
	while (got == 1 && total < sizeof rom) {
		ssize_t r = read(p[0], rom + total, sizeof rom - total);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			break;
		total += (size_t)r;
	}
	close(p[0]);
	int st = 0;
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
		;
	*len = total;
	if (WIFEXITED(st) && WEXITSTATUS(st) == 1 && idx == 0xff)
		return -1;
	if (!WIFEXITED(st) || WEXITSTATUS(st) != 0 || got != 1 || idx == 0xff)
		return -2;
	return idx;
}

static int finish(const char *source, size_t n)
{
	struct romcheck r = check_rom(rom, n);
	report(&r, source);
	if (r.v != V_INSTALL) {
		write_status(r.v == V_DAMAGED ? "damaged" : "unusable", &r, source);
		return 2;
	}
	if (install(rom, n)) {
		printf("Mac ROM: cannot install %s: %s\n", dest, strerror(errno));
		write_status("error", &r, source);
		return 3;
	}
	printf("Mac ROM: installed as %s (root, read-only). Mac OS can start from the desktop.\n", dest);
	write_status("installed", &r, source);
	return 0;
}

static int usage(void)
{
	fprintf(stderr, "usage: macrom-import [--dest FILE] [--status FILE] hfs DEVICE\n"
	                "       macrom-import [--dest FILE] [--status FILE] home UID GID DIR\n"
	                "       macrom-import check FILE\n");
	return 3;
}

static int number(const char *s, unsigned long *v)
{
	char *end;
	errno = 0;
	*v = strtoul(s, &end, 10);
	return !*s || *end || errno || *v >= NOBODY;
}

int main(int argc, char **argv)
{
	int i = 1;
	setvbuf(stdout, NULL, _IOLBF, 0);
	for (; i + 1 < argc && argv[i][0] == '-'; i += 2) {
		if (!strcmp(argv[i], "--dest"))
			dest = argv[i + 1];
		else if (!strcmp(argv[i], "--status"))
			status_path = argv[i + 1];
		else
			return usage();
	}
	if (i >= argc)
		return usage();
	const char *mode = argv[i++];
	if (!strcmp(mode, "check") && i + 1 == argc) {
		int fd = open(argv[i], O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
		struct stat st;
		if (fd < 0 || fstat(fd, &st) || !S_ISREG(st.st_mode)) {
			fprintf(stderr, "macrom-import: %s: not a plain file\n", argv[i]);
			return 3;
		}
		size_t n = 0;
		for (ssize_t r; n < sizeof rom && (r = read(fd, rom + n, sizeof rom - n)) > 0;)
			n += (size_t)r;
		close(fd);
		struct romcheck r = check_rom(rom, n);
		report(&r, argv[i]);
		return r.v == V_INSTALL ? 0 : 2;
	}
	struct stat st;
	if (lstat(dest, &st) == 0) {
		printf("Mac ROM: %s is already installed; nothing to do.\n", dest);
		return 4;
	}
	if (!strcmp(mode, "hfs") && i + 1 == argc) {
#ifdef NO_LIBHFS
		return usage();
#else
		medium_fd = open(argv[i], O_RDONLY | O_CLOEXEC | O_NONBLOCK);
		if (medium_fd < 0 || fstat(medium_fd, &st) || !(S_ISBLK(st.st_mode) || S_ISREG(st.st_mode))) {
			printf("Mac ROM: cannot read the Mac volume %s\n", argv[i]);
			write_status("error", NULL, argv[i]);
			return 3;
		}
		fcntl(medium_fd, F_SETFL, 0);
		size_t n;
		int idx = collect('h', 0, 0, NULL, &n);
		close(medium_fd);
		if (idx == -1)
			return 1;
		if (idx < 0 || idx >= (int)NHFS) {
			printf("Mac ROM: could not read the Mac volume %s; it may be damaged. "
			       "Nothing was installed.\n", argv[i]);
			write_status("error", NULL, argv[i]);
			return 3;
		}
		char source[96];
		snprintf(source, sizeof source, "\"%s\" on the Mac startup volume", hfs_names[idx] + 1);
		return finish(source, n);
#endif
	}
	unsigned long uid, gid;
	if (!strcmp(mode, "home") && i + 3 == argc && !number(argv[i], &uid) &&
	    !number(argv[i + 1], &gid) && uid != 0 && argv[i + 2][0] == '/') {
		size_t n;
		int idx = collect('u', (uid_t)uid, (gid_t)gid, argv[i + 2], &n);
		if (idx == -1)
			return 1;
		char source[PATH_MAX + 16];
		snprintf(source, sizeof source, "%s/Mac/Mac ROM", argv[i + 2]);
		if (idx != 0) {
			printf("Mac ROM: could not read %s. Nothing was installed.\n", source);
			write_status("error", NULL, source);
			return 3;
		}
		return finish(source, n);
	}
	return usage();
}
