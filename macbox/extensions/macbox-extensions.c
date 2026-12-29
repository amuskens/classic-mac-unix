// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * macbox-extensions - the startup extensions of a private MacBox
 * (docs/control-panels.md, "Startup extensions").
 *
 *   macbox-extensions list KEY
 *   macbox-extensions apply KEY OP...
 *
 * Runs as the desktop user, never as root: the desktop server opens the
 * fixed System 7 base read-only, drops to the session's user and runs
 * this with the base on standard input. KEY (16 hex digits) names the
 * installation, whose disk is that base plus the user's copy-on-write
 * delta /var/lib/macbox/boxUID-KEY/disk/system.delta (MBXDELT1 version
 * 2, docs/snapshots.md section 5).
 *
 * list prints one line per item, names and codes in hex (MacRoman names
 * of the guest, UTF-8 names of Linux files; type and creator as 8 hex
 * digits), and nothing else:
 *   on HEXNAME TYPE CREATOR     in :System Folder:Extensions (loads at startup)
 *   off HEXNAME TYPE CREATOR    in :System Folder:Extensions (Disabled)
 *   new HEXNAME TYPE CREATOR MACNAME   a file in ~/Mac/Extensions that can
 *                               be added, and the MacRoman name it gets
 * OP is +HEXNAME (enable: move from the disabled folder), -HEXNAME
 * (disable: move into the disabled folder, made if missing) or
 * =HEXNAME (add a copy of ~/Mac/Extensions/NAME, both forks).
 *
 * Nothing is deleted. Every write libhfs makes stays in memory until it
 * has unmounted cleanly and the result, mounted again from memory, shows
 * each change; only then are the blocks written to the delta, data before
 * the bitmap bits that publish new ones. A running Mac holds its delta
 * locked (flock), and so does this, so neither sees the other's writes.
 *
 * Exit: 0 done, 2 the Mac is running, 3 no usable installation disk,
 * 4 the volume or a change was refused (a message on stderr), 64 usage.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <hfs.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>
/* Kernel ABI, spelled out: the static musl build has no kernel headers */
#ifndef BLKGETSIZE64
#define BLKGETSIZE64 _IOR(0x12, 114, size_t)
#endif
#ifndef SYS_openat2
#define SYS_openat2 437
#endif
struct open_how {
	uint64_t flags, mode, resolve;
};
#define RESOLVE_NO_XDEV 0x01
#define RESOLVE_NO_SYMLINKS 0x04
#define RESOLVE_BENEATH 0x08
#include "os.h"
#include "../rtb_charset.h"

#define BS 512
#define MAX_OPS 32
#define MAX_PENDING 24576	/* 12 MB of changed blocks */
#define MAX_IMPORT (8u << 20)	/* both forks of one added extension */
#define ON "Extensions"
#define OFF "Extensions (Disabled)"

static int base_fd = 0, delta_fd = -1;
static uint32_t nblocks, data_off;
static uint8_t *bitmap;
static uint32_t bitmap_len;
static int writable;

/* Changed blocks, by block number (open addressing, never removed) */
typedef struct {
	uint32_t block;
	uint8_t data[BS];
} Pending;
static Pending *pending;
static uint32_t npending;
static int32_t *slot;		/* index into pending, or -1 */
#define SLOTS 65536

static void die(int code, const char *what)
{
	fprintf(stderr, "macbox-extensions: %s\n", what);
	exit(code);
}

static uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }

static int full_pread(int fd, void *buf, size_t len, off_t at)
{
	uint8_t *p = buf;
	while (len) {
		ssize_t n = pread(fd, p, len, at);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) return -1;
		p += n; len -= n; at += n;
	}
	return 0;
}

static int full_pwrite(int fd, const void *buf, size_t len, off_t at)
{
	const uint8_t *p = buf;
	while (len) {
		ssize_t n = pwrite(fd, p, len, at);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) return -1;
		p += n; len -= n; at += n;
	}
	return 0;
}

static int32_t *find_slot(uint32_t b)
{
	uint32_t h = (b * 2654435761u) & (SLOTS - 1);
	while (slot[h] >= 0 && pending[slot[h]].block != b)
		h = (h + 1) & (SLOTS - 1);
	return &slot[h];
}

static int bit(uint32_t b) { return bitmap[b >> 3] & (0x80 >> (b & 7)); }

static int read_block(uint32_t b, uint8_t *out)
{
	if (b >= nblocks) return -1;
	int32_t *s = find_slot(b);
	if (*s >= 0) {
		memcpy(out, pending[*s].data, BS);
		return 0;
	}
	return bit(b) ? full_pread(delta_fd, out, BS, (off_t)data_off + (off_t)b * BS)
	              : full_pread(base_fd, out, BS, (off_t)b * BS);
}

static int write_block(uint32_t b, const uint8_t *in)
{
	if (!writable || b >= nblocks) return -1;
	int32_t *s = find_slot(b);
	if (*s < 0) {
		if (npending == MAX_PENDING) return -1;
		*s = npending++;
		pending[*s].block = b;
	}
	memcpy(pending[*s].data, in, BS);
	return 0;
}

/* The CRC32 macbox keeps over its delta header (snapshot_format.cpp):
 * the m68k layout of delta_header, 76 bytes, its crc field (at 72) zero */
static uint32_t crc32(const uint8_t *p, size_t n)
{
	uint32_t c = ~0u;
	while (n--) {
		c ^= *p++;
		for (int k = 0; k < 8; k++) c = c & 1 ? 0xedb88320 ^ (c >> 1) : c >> 1;
	}
	return ~c;
}
#define HEADER 76
static uint8_t unstamped[HEADER];	/* the header without an in-place snapshot's mark */
static int stamped;

static uint64_t medium_blocks(int fd)
{
	struct stat st;
	if (fstat(fd, &st)) return 0;
	if (S_ISREG(st.st_mode)) return ((uint64_t)st.st_size + BS - 1) / BS;
	uint64_t bytes = 0;
	if (S_ISBLK(st.st_mode) && !ioctl(fd, BLKGETSIZE64, &bytes)) return (bytes + BS - 1) / BS;
	return 0;
}

/* The installation's delta: the user's own regular file, one link, in a
 * folder macbox-local made. A running Mac holds it LOCK_EX. */
static void open_delta(const char *key, int write)
{
	char path[96];
	snprintf(path, sizeof path, "/var/lib/macbox/box%u-%s/disk/system.delta", (unsigned)getuid(), key);
	delta_fd = open(path, (write ? O_RDWR : O_RDONLY) | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	struct stat st;
	if (delta_fd < 0 || fstat(delta_fd, &st) || !S_ISREG(st.st_mode) || st.st_uid != getuid() ||
	    st.st_nlink != 1)
		die(3, "This installation has no private disk yet. Open it once first.");
	if (flock(delta_fd, (write ? LOCK_EX : LOCK_SH) | LOCK_NB))
		die(2, "The MacBox is running.");
	uint8_t h[HEADER];
	if (full_pread(delta_fd, h, sizeof h, 0) || memcmp(h, "MBXDELT1", 8) || be32(h + 8) != 2 ||
	    be32(h + 12) != BS || be32(h + 20) != 4096 || be32(h + 24))
		die(3, "The private disk is not a MacBox disk.");
	nblocks = be32(h + 16);
	data_off = be32(h + 28);
	bitmap_len = (nblocks + 7) / 8;
	if (!nblocks || nblocks > INT32_MAX / BS || data_off != 4096 + ((bitmap_len + 4095) & ~4095u) ||
	    (uint64_t)data_off + (uint64_t)nblocks * BS > (uint64_t)st.st_size ||
	    medium_blocks(base_fd) != nblocks)
		die(3, "The private disk does not belong to this System disk.");
	bitmap = malloc(bitmap_len);
	if (!bitmap || full_pread(delta_fd, bitmap, bitmap_len, 4096))
		die(3, "Cannot read the private disk.");
	/* A stamped header is cleared before the first write (commit) */
	if (write && (be32(h + 32) || be32(h + 36))) {
		uint32_t crc = be32(h + 72);
		memset(h + 72, 0, 4);
		if (crc32(h, sizeof h) != crc) die(3, "The private disk has an unknown header.");
		memset(h + 32, 0, 8);
		put32(h + 72, crc32(h, sizeof h));
		memcpy(unstamped, h, sizeof h);
		stamped = 1;
	}
	if (write) {
		pending = malloc((size_t)MAX_PENDING * sizeof *pending);
		slot = malloc(SLOTS * sizeof *slot);
		if (!pending || !slot) die(4, "Out of memory.");
	} else {
		slot = malloc(SLOTS * sizeof *slot);
		if (!slot) die(4, "Out of memory.");
	}
	memset(slot, 0xff, SLOTS * sizeof *slot);
}

/* libhfs's medium layer (os.h), replacing its os/unix.c (hfsutils,
 * Robert Leslie, GPL version 2 or later): blocks of the overlay. */
static unsigned long position;

int os_open(void **priv, const char *path, int mode)
{
	(void)path;
	if ((mode & HFS_MODE_MASK) != HFS_MODE_RDONLY && !writable) {
		hfs_error = "read-only medium";
		errno = EROFS;
		return -1;
	}
	*priv = NULL;
	position = 0;
	return 0;
}

int os_close(void **priv) { (void)priv; return 0; }
int os_same(void **priv, const char *path) { (void)priv; (void)path; return 0; }

unsigned long os_seek(void **priv, unsigned long offset)
{
	(void)priv;
	position = offset == (unsigned long)-1 ? nblocks : offset;
	if (position > nblocks) position = nblocks;
	return position;
}

unsigned long os_read(void **priv, void *buf, unsigned long len)
{
	(void)priv;
	unsigned long n = 0;
	for (; n < len && position < nblocks; n++, position++)
		if (read_block(position, (uint8_t *)buf + n * BS)) {
			hfs_error = "error reading from medium";
			return (unsigned long)-1;
		}
	return n;
}

unsigned long os_write(void **priv, const void *buf, unsigned long len)
{
	(void)priv;
	unsigned long n = 0;
	for (; n < len && position < nblocks; n++, position++)
		if (write_block(position, (const uint8_t *)buf + n * BS)) {
			hfs_error = writable ? "too many changes at once" : "read-only medium";
			errno = writable ? ENOSPC : EROFS;
			return (unsigned long)-1;
		}
	return n;
}

static hfsvol *mount(int mode)
{
	int parts = hfs_nparts("overlay");
	hfsvol *vol = hfs_mount("overlay", parts > 0 ? 1 : 0, mode);
	if (!vol) die(4, hfs_error ? hfs_error : "Not an HFS disk.");
	hfsvolent ve;
	if (hfs_vstat(vol, &ve) || !ve.blessed || hfs_setcwd(vol, ve.blessed))
		die(4, "The disk has no System Folder.");
	return vol;
}

static void hex(const void *p, size_t n)
{
	for (size_t i = 0; i < n; i++) printf("%02x", ((const uint8_t *)p)[i]);
}

static int unhex(const char *s, char *out, size_t max)
{
	size_t n = strlen(s);
	if (!n || n % 2 || n / 2 > max) return -1;
	for (size_t i = 0; i < n; i += 2) {
		unsigned v;
		if (sscanf(s + i, "%2x", &v) != 1 || !strchr("0123456789abcdef", s[i]) ||
		    !strchr("0123456789abcdef", s[i + 1])) return -1;
		out[i / 2] = (char)v;
	}
	out[n / 2] = 0;
	return strlen(out) == n / 2 ? 0 : -1;
}

/* A file name of the guest: 1 to 31 MacRoman bytes, no colon */
static int mac_name_ok(const char *n)
{
	size_t len = strlen(n);
	return len && len <= HFS_MAX_FLEN && !strchr(n, ':') && n[0] != '.';
}

static void list_folder(hfsvol *vol, const char *folder, const char *word)
{
	char path[64];
	snprintf(path, sizeof path, ":%s", folder);
	hfsdir *d = hfs_opendir(vol, path);
	if (!d) return;
	hfsdirent e;
	while (!hfs_readdir(d, &e)) {
		if (e.flags & HFS_ISDIR || e.fdflags & HFS_FNDR_ISINVISIBLE) continue;
		printf("%s ", word);
		hex(e.name, strlen(e.name));
		putchar(' ');
		hex(e.u.file.type, 4);
		putchar(' ');
		hex(e.u.file.creator, 4);
		putchar('\n');
	}
	hfs_closedir(d);
}

/* What may go into the Extensions folder from Linux: startup code and
 * what the Chooser and the Toolbox look for there, never an application
 * or a control panel */
static int extension_type(const uint8_t *t)
{
	static const char *const types[] = {"INIT", "appe", "thng", "shlb", "libr", "RDEV", "PRER",
	                                    "PRES", "adev", "ddev", "scri", "fext", "ostl", NULL};
	for (int i = 0; types[i]; i++)
		if (!memcmp(t, types[i], 4)) return 1;
	return 0;
}

/* The user's home from /etc/passwd (a static program has no NSS) */
static int home(char *out, size_t max)
{
	FILE *f = fopen("/etc/passwd", "re");
	char line[512];
	int found = -1;
	while (f && found && fgets(line, sizeof line, f)) {
		char *p = line, *field[7];
		int n = 0;
		while (n < 7 && (field[n] = strsep(&p, ":"))) n++;
		if (n == 7 && strtoul(field[2], NULL, 10) == getuid() && field[5][0] == '/' &&
		    strlen(field[5]) < max) {
			strcpy(out, field[5]);
			found = 0;
		}
	}
	if (f) fclose(f);
	return found;
}

static int user_folder(void)
{
	char dir[256], path[512];
	if (home(dir, sizeof dir)) return -1;
	snprintf(path, sizeof path, "%s/Mac/Extensions", dir);
	struct open_how how = {.flags = O_RDONLY | O_DIRECTORY | O_CLOEXEC, .resolve = RESOLVE_NO_SYMLINKS};
	return syscall(SYS_openat2, AT_FDCWD, path, &how, sizeof how);
}

static int open_beneath(int dir, const char *rel)
{
	struct open_how how = {.flags = O_RDONLY | O_NONBLOCK | O_CLOEXEC,
	                       .resolve = RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_XDEV};
	int fd = syscall(SYS_openat2, dir, rel, &how, sizeof how);
	struct stat st;
	if (fd >= 0 && (fstat(fd, &st) || !S_ISREG(st.st_mode))) {
		close(fd);
		return -1;
	}
	return fd;
}

/* ~/Mac/Extensions/NAME as the Mac's shared folder stores it (ExtFS):
 * the data fork, .rsrc/NAME and .finf/NAME (FInfo and FXInfo) */
static int linux_info(int dir, const char *name, uint8_t info[32])
{
	char rel[300];
	snprintf(rel, sizeof rel, ".finf/%s", name);
	int fd = open_beneath(dir, rel);
	if (fd < 0) return -1;
	int ok = read(fd, info, 32) == 32;
	close(fd);
	return ok && extension_type(info) ? 0 : -1;
}

/* NAME is in Extensions or Extensions (Disabled): apply refuses to add it */
static int on_disk(hfsvol *vol, const char *name)
{
	char path[300];
	hfsdirent e;
	snprintf(path, sizeof path, ":%s:%s", ON, name);
	if (!hfs_stat(vol, path, &e)) return 1;
	snprintf(path, sizeof path, ":%s:%s", OFF, name);
	return !hfs_stat(vol, path, &e);
}

static void list_linux(hfsvol *vol)
{
	int dir = user_folder();
	if (dir < 0) return;
	int scan = dup(dir);
	DIR *d = scan >= 0 ? fdopendir(scan) : NULL;
	if (!d) { close(dir); return; }
	struct dirent *e;
	while ((e = readdir(d))) {
		uint8_t info[32], mac[256];
		size_t len = strlen(e->d_name);
		if (e->d_name[0] == '.' || len > 255 || linux_info(dir, e->d_name, info)) continue;
		size_t n = rtb_utf8_to_mac((const uint8_t *)e->d_name, len, mac);
		mac[n] = 0;
		if (!mac_name_ok((char *)mac) || on_disk(vol, (char *)mac)) continue;
		printf("new ");
		hex(e->d_name, len);
		putchar(' ');
		hex(info, 4);
		putchar(' ');
		hex(info + 4, 4);
		putchar(' ');
		hex(mac, n);
		putchar('\n');
	}
	closedir(d);
	close(dir);
}

static void copy_fork(int fd, hfsfile *file, int resource, unsigned long *used)
{
	static uint8_t buf[32768];
	struct stat st;
	if (fstat(fd, &st) || st.st_size < 0 || (unsigned long)st.st_size > MAX_IMPORT - *used)
		die(4, "The extension is larger than 8 MB.");
	*used += st.st_size;
	if (hfs_setfork(file, resource) < 0) die(4, hfs_error ? hfs_error : "Cannot add the extension.");
	for (off_t left = st.st_size; left;) {
		ssize_t n = read(fd, buf, left < (off_t)sizeof buf ? (size_t)left : sizeof buf);
		if (n <= 0 || hfs_write(file, buf, n) != (unsigned long)n)
			die(4, "Not enough room on the MacBox disk for the extension.");
		left -= n;
	}
}

static void import(hfsvol *vol, const char *name, char *mac_out)
{
	int dir = user_folder();
	if (dir < 0) die(4, "There is no Extensions folder in your Mac folder.");
	uint8_t info[32], mac[256];
	size_t len = strlen(name);
	if (strchr(name, '/') || name[0] == '.' || len > 255 || linux_info(dir, name, info))
		die(4, "That file is not an extension.");
	size_t n = rtb_utf8_to_mac((const uint8_t *)name, len, mac);
	mac[n] = 0;
	if (!mac_name_ok((char *)mac)) die(4, "The extension's name is too long for the Mac.");
	char path[64], rel[300];
	snprintf(path, sizeof path, ":%s:%s", ON, (char *)mac);
	hfsdirent e;
	if (!hfs_stat(vol, path, &e)) die(4, "An extension of that name is already in the System Folder.");
	snprintf(path, sizeof path, ":%s:%s", OFF, (char *)mac);
	if (!hfs_stat(vol, path, &e)) die(4, "An extension of that name is already in the System Folder.");
	int data = open_beneath(dir, name);
	snprintf(rel, sizeof rel, ".rsrc/%s", name);
	int rsrc = open_beneath(dir, rel);
	if (data < 0 || rsrc < 0) die(4, "Cannot read the extension's file.");
	char type[5] = {0}, creator[5] = {0};
	memcpy(type, info, 4);
	memcpy(creator, info + 4, 4);
	snprintf(path, sizeof path, ":%s:%s", ON, (char *)mac);
	hfsfile *f = hfs_create(vol, path, type, creator);
	if (!f) die(4, hfs_error ? hfs_error : "Cannot add the extension.");
	unsigned long used = 0;
	copy_fork(data, f, 0, &used);
	copy_fork(rsrc, f, 1, &used);
	/* The Finder's flags, less those that place it or record its first run */
	if (hfs_fstat(f, &e)) die(4, "Cannot add the extension.");
	e.fdflags = (short)((info[8] << 8 | info[9]) &
	                    ~(HFS_FNDR_ISONDESK | HFS_FNDR_HASBEENINITED | HFS_FNDR_ISINVISIBLE |
	                      HFS_FNDR_ISALIAS | HFS_FNDR_COLOR));
	e.fdlocation.v = e.fdlocation.h = 0;
	if (hfs_fsetattr(f, &e) || hfs_close(f)) die(4, hfs_error ? hfs_error : "Cannot add the extension.");
	close(data);
	close(rsrc);
	close(dir);
	strcpy(mac_out, (char *)mac);
}

typedef struct {
	char kind;		/* '+', '-', '=' */
	char name[256];		/* the guest's MacRoman name once applied */
} Op;

static void move(hfsvol *vol, const char *name, int enable)
{
	char from[64], to[64];
	hfsdirent e;
	if (!enable && hfs_stat(vol, ":" OFF, &e)) {
		if (hfs_mkdir(vol, ":" OFF)) die(4, hfs_error ? hfs_error : "Cannot make the disabled folder.");
	}
	snprintf(from, sizeof from, ":%s:%s", enable ? OFF : ON, name);
	snprintf(to, sizeof to, ":%s:%s", enable ? ON : OFF, name);
	if (hfs_stat(vol, from, &e) || e.flags & HFS_ISDIR) die(4, "The extension is no longer there.");
	if (!hfs_stat(vol, to, &e)) die(4, "An extension of that name is already in the other folder.");
	if (hfs_rename(vol, from, to)) die(4, hfs_error ? hfs_error : "Cannot move the extension.");
}

/* Write what libhfs changed: the data first, then the bitmap bits of
 * blocks that were not yet in the delta, each step made durable */
static void commit(void)
{
	/* A disk changed after an in-place snapshot must never resume it:
	 * its mark goes first, durably, as macbox does (unstamp) */
	if (stamped && (full_pwrite(delta_fd, unstamped, HEADER, 0) || fdatasync(delta_fd)))
		die(4, "Cannot update the private disk.");
	for (uint32_t i = 0; i < npending; i++)
		if (full_pwrite(delta_fd, pending[i].data, BS, (off_t)data_off + (off_t)pending[i].block * BS))
			die(4, "Cannot write the private disk.");
	if (fdatasync(delta_fd)) die(4, "Cannot write the private disk.");
	uint32_t lo = bitmap_len, hi = 0;
	for (uint32_t i = 0; i < npending; i++) {
		uint32_t b = pending[i].block;
		if (bit(b)) continue;
		bitmap[b >> 3] |= 0x80 >> (b & 7);
		if (b >> 3 < lo) lo = b >> 3;
		if (b >> 3 > hi) hi = b >> 3;
	}
	if (lo <= hi && (full_pwrite(delta_fd, bitmap + lo, hi - lo + 1, 4096 + lo) || fdatasync(delta_fd)))
		die(4, "Cannot write the private disk.");
}

static int usage(void)
{
	fprintf(stderr, "usage: macbox-extensions list KEY | apply KEY {+HEX|-HEX|=HEX}...\n");
	return 64;
}

int main(int argc, char **argv)
{
	if (argc < 3 || !getuid() || strlen(argv[2]) != 16 || strspn(argv[2], "0123456789abcdef") != 16)
		return usage();
	int apply = !strcmp(argv[1], "apply");
	if (!apply && (strcmp(argv[1], "list") || argc != 3)) return usage();
	if (apply && (argc < 4 || argc - 3 > MAX_OPS)) return usage();
	Op ops[MAX_OPS];
	int nops = 0;
	for (int i = 3; i < argc; i++) {
		Op *o = &ops[nops++];
		o->kind = argv[i][0];
		if (!strchr("+-=", o->kind) || !o->kind || unhex(argv[i] + 1, o->name, 255)) return usage();
		if (o->kind != '=' && !mac_name_ok(o->name)) return usage();
	}
	writable = apply;
	open_delta(argv[2], apply);
	if (!apply) {
		hfsvol *vol = mount(HFS_MODE_RDONLY);
		list_folder(vol, ON, "on");
		list_folder(vol, OFF, "off");
		list_linux(vol);
		hfs_umount(vol);
		return fflush(stdout) ? 4 : 0;
	}
	hfsvol *vol = mount(HFS_MODE_RDWR);
	for (int i = 0; i < nops; i++) {
		if (ops[i].kind == '=') import(vol, ops[i].name, ops[i].name);
		else move(vol, ops[i].name, ops[i].kind == '+');
	}
	if (hfs_umount(vol)) die(4, hfs_error ? hfs_error : "Cannot finish the changes.");
	/* Check the result from memory before anything reaches the disk */
	writable = 0;
	vol = mount(HFS_MODE_RDONLY);
	for (int i = 0; i < nops; i++) {
		char path[64];
		hfsdirent e;
		snprintf(path, sizeof path, ":%s:%s", ops[i].kind == '-' ? OFF : ON, ops[i].name);
		if (hfs_stat(vol, path, &e) || e.flags & HFS_ISDIR) die(4, "The changes did not check out. Nothing was written.");
	}
	hfs_umount(vol);
	commit();
	return 0;
}
