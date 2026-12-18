/* The Linux hfs mount supplies paths, data forks and inode numbers (CNIDs).
 * Modern VFS rejects file/rsrc with ENOTDIR. Index the same immutable
 * medium's catalog by CNID for Finder info and resource extents instead.
 * Never open the live console disk. All disk structures are big endian. */
#define _GNU_SOURCE
#include "finder_mac.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/fs.h>
#include <sys/ioctl.h>
#endif

static int disk = -1;
static dev_t device;
static uint32_t block, first, blocks;
static MacFork *files;
static unsigned count, cap;
typedef struct {
	uint32_t id;
	unsigned start;
	Byte ext[12];
} Extra;
static Extra *extra;
static unsigned extras;
static int bad(void)
{
	errno = EIO;
	return -1;
}
static int read_at(uint64_t at, void *buf, size_t len)
{
	if (at + len > INT32_MAX)
		return bad();
	return pread(disk, buf, len, (off_t)at) == (ssize_t)len ? 0 : bad();
}
int mac_read(const MacFork *f, uint32_t pos, void *data, size_t len)
{
	if (pos > f->size || len > f->size - pos)
		return bad();
	const Byte *ext = f->ext;
	unsigned base = 0;
	Byte *dst = data;
	while (len) {
		unsigned before = base;
		for (int k = 0; k < 3 && len; k++) {
			unsigned start = be16(ext + 4 * k), num = be16(ext + 4 * k + 2);
			if (!num)
				break;
			if (start + num > blocks || base + num > blocks)
				return bad();
			uint32_t extent = num * block;
			base += num;
			if (pos >= extent) {
				pos -= extent;
				continue;
			}
			size_t n = extent - pos;
			if (n > len)
				n = len;
			if (read_at(first + (uint64_t)start * block + pos, dst, n))
				return -1;
			dst += n;
			len -= n;
			pos = 0;
		}
		if (!len)
			return 0;
		if (base == before)
			return bad();
		ext = NULL;
		for (unsigned j = 0; j < extras; j++)
			if (extra[j].id == f->id && extra[j].start == base) {
				ext = extra[j].ext;
				break;
			}
		if (!ext)
			return bad();
	}
	return 0;
}
static int record(const Byte *p, unsigned n, int overflow)
{
	unsigned key = (p[0] + 2) & ~1;
	if (key >= n)
		return bad();
	const Byte *r = p + key;
	if (overflow) {
		if (key != 8 || n - key < 12)
			return bad();
		uint32_t id = be32(p + 2);
		if (!(p[1] == 0xff || (!p[1] && id == 4)))
			return 0;
		if (extras >= 8192)
			return bad();
		Extra *tmp = realloc(extra, (extras + 1) * sizeof *tmp);
		if (!tmp)
			return -1;
		extra = tmp;
		extra[extras] = (Extra){.id = id, .start = be16(p + 6)};
		memcpy(extra[extras++].ext, r, 12);
		return 0;
	}
	if (r[0] != 2)
		return 0;
	if (n - key < 102 || count >= 32768)
		return bad();
	if (cap == count) {
		unsigned c = cap ? cap * 2 : 128;
		MacFork *tmp = realloc(files, c * sizeof *tmp);
		if (!tmp)
			return -1;
		files = tmp;
		cap = c;
	}
	MacFork *f = files + count++;
	f->id = be32(r + 20);
	f->size = be32(r + 36);
	memcpy(f->info, r + 4, 16);
	memcpy(f->info + 16, r + 56, 16);
	memcpy(f->ext, r + 86, 12);
	return 0;
}
static int tree(const Byte *mdb, unsigned id)
{
	MacFork f = {.id = id, .size = be32(mdb)};
	memcpy(f.ext, mdb + 4, 12);
	Byte b[512];
	if (mac_read(&f, 0, b, sizeof b) || b[8] != 1 || be16(b + 32) != 512)
		return bad();
	uint32_t node = be32(b + 24);
	unsigned limit = f.size / 512;
	if (limit > 65536)
		limit = 65536;
	while (node) {
		if (!limit-- || node >= f.size / 512 || mac_read(&f, node * 512, b, 512) || b[8] != 255)
			return bad();
		unsigned records = be16(b + 10);
		if (records > 120)
			return bad();
		for (unsigned k = 0; k < records; k++) {
			unsigned a = be16(b + 510 - 2 * k), end = be16(b + 508 - 2 * k);
			if (a < 14 || end <= a || end > 510 - 2 * records || record(b + a, end - a, id == 3))
				return bad();
		}
		node = be32(b);
	}
	return 0;
}
int mac_index(const char *dev, dev_t mounted)
{
	if (disk != -1)
		return bad();
	disk = open(dev, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (disk < 0)
		return -1;
#ifdef __linux__
	struct stat st;
	int ro = 0;
	if (fstat(disk, &st) || !S_ISBLK(st.st_mode) || st.st_rdev != mounted || ioctl(disk, BLKROGET, &ro) ||
	    !ro)
		goto fail;
#endif
	Byte b[512];
	if (read_at(1024, b, 512) || be16(b) != 0x4244)
		goto fail;
	block = be32(b + 20);
	first = 512 * be16(b + 28);
	blocks = be16(b + 18);
	if (!blocks || !block || block % 512 || block > (INT32_MAX - first) / blocks || tree(b + 130, 3) ||
	    tree(b + 146, 4))
		goto fail;
	device = mounted;
	return 0;
fail:
	close(disk);
	disk = -1;
	free(files);
	files = NULL;
	free(extra);
	extra = NULL;
	extras = count = cap = 0;
	return bad();
}
int mac_volume(dev_t dev) { return disk >= 0 && device == dev; }
const MacFork *mac_fork(ino_t ino)
{
	for (unsigned k = 0; k < count; k++)
		if (files[k].id == ino)
			return files + k;
	return NULL;
}
const MacFork *mac_application(const char *creator)
{
	for (unsigned k = 0; k < count; k++)
		if (!memcmp(files[k].info, "APPL", 4) && !memcmp(files[k].info + 4, creator, 4))
			return files + k;
	return NULL;
}
static int make_side(int dir, const char *folder, const char *name)
{
	if (mkdirat(dir, folder, 0700) && errno != EEXIST)
		return -1;
	int d = openat(dir, folder, O_DIRECTORY | O_RDONLY | O_NOFOLLOW);
	if (d < 0)
		return -1;
	int fd = openat(d, name, O_CREAT | O_WRONLY | O_EXCL | O_NOFOLLOW, 0600);
	close(d);
	return fd;
}
/* Export the complete forks, even resources Finder doesn't decode. */
int mac_export(const struct stat *st, int dir, const char *name)
{
	if (!mac_volume(st->st_dev))
		return 0;
	const MacFork *f = mac_fork(st->st_ino);
	if (!f)
		return bad();
	int fd = make_side(dir, ".finf", name);
	if (fd < 0)
		return -1;
	int rc = write(fd, f->info, 32) != 32;
	if (close(fd))
		rc = 1;
	if (!rc && !f->size)
		return 0;
	if (!rc) {
		fd = make_side(dir, ".rsrc", name);
		if (fd >= 0) {
			static Byte buf[16384];
			for (unsigned off = 0; off < f->size;) {
				unsigned n = f->size - off;
				if (n > sizeof buf)
					n = sizeof buf;
				if (mac_read(f, off, buf, n) || write(fd, buf, n) != (ssize_t)n) {
					rc = 1;
					break;
				}
				off += n;
			}
			if (close(fd))
				rc = 1;
			if (!rc)
				return 0;
			int d = openat(dir, ".rsrc", O_DIRECTORY | O_NOFOLLOW | O_RDONLY);
			if (d >= 0) {
				unlinkat(d, name, 0);
				close(d);
			}
		}
	}
	int d = openat(dir, ".finf", O_DIRECTORY | O_NOFOLLOW | O_RDONLY);
	if (d >= 0) {
		unlinkat(d, name, 0);
		close(d);
	}
	return bad();
}
