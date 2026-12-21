/* The Linux hfs mount supplies paths, data forks and inode numbers (CNIDs).
 * Modern VFS rejects file/rsrc with ENOTDIR. Index the same immutable
 * medium's catalog by CNID for Finder info and resource extents instead.
 * Never open the live console disk. All disk structures are big endian. */
#define _GNU_SOURCE
#include "finder_mac.h"
#include "finder.h"
#include "../../macbox/rtb_charset.h"
#include <dirent.h>
#include <sys/file.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#ifdef __linux__
#include <linux/fs.h>
#include <linux/openat2.h>
#include <mntent.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#endif

static _Thread_local int disk = -1;
static _Thread_local uint64_t volume_offset;
/* Only the short-lived install-icons process uses a private overlay.
 * Its base disk is supplied read-only on stdin after dropping privileges. */
static int delta = -1;
static Byte *bitmap;
static unsigned sectors, data_offset;
/* Only used during an exact HFS path lookup. */
static const Byte *component;
static unsigned component_len, parent, folder_id;

static _Thread_local dev_t device;
static _Thread_local uint32_t block, first, blocks;
static _Thread_local MacFork *files;
static _Thread_local unsigned count, cap;
typedef struct {
	uint32_t id;
	unsigned start;
	Byte ext[12];
} Extra;
static _Thread_local Extra *extra;
static _Thread_local unsigned extras;
/* Where the Finder last placed each folder's icon. Files keep theirs in
 * the Finder information of their own record. */
typedef struct {
	uint32_t id;
	int16_t v, h;
} Spot;
static _Thread_local Spot *spots;
static _Thread_local unsigned nspots, spotcap;
static int bad(void)
{
	errno = EIO;
	return -1;
}
static int read_at(uint64_t at, void *buf, size_t len)
{
	at += volume_offset;
	if (at + len > INT32_MAX)
		return bad();
	if (delta < 0)
		return pread(disk, buf, len, (off_t)at) == (ssize_t)len ? 0 : bad();
	while (len) {
		unsigned b = at / 512;
		if (b >= sectors) return bad();
		int dirty = bitmap[b >> 3] & (128 >> (b & 7));
		size_t n = 512 - at % 512;
		if (n > len) n = len;
		if (pread(dirty ? delta : disk, buf, n, at + (dirty ? data_offset : 0)) != (ssize_t)n)
			return bad();
		buf = (Byte *)buf + n;
		at += n;
		len -= n;
	}
	return 0;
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
/* One bounded pass over the closed disk. Resolve parents after the walk:
 * catalog keys are ordered by parent, not by the full application path. */
typedef struct {
	uint32_t id, parent;
	Byte name[32];
} CatalogItem;
static CatalogItem *folders, *apps;
static unsigned nfolders, napps;

static int inventory(const Byte *p, unsigned key, const Byte *r, unsigned n)
{
	if (r[0] != 1 && r[0] != 2) return 0;
	if (key < 8 || !p[6] || p[6] > 31 || 7u + p[6] > key || n < (r[0] == 1 ? 32u : 14u)) return bad();
	if (r[0] == 2 && memcmp(r + 4, "APPL", 4)) return 0;
	if (be16(r + (r[0] == 1 ? 30 : 12)) & 0x4000) return 0;
	if (memchr(p+7, 0, p[6]) || memchr(p+7, ':', p[6]) ||
	    memchr(p+7, '\r', p[6]) || memchr(p+7, '\n', p[6])) return 0;
	if (nfolders + napps >= 4096) return bad();
	CatalogItem *a = r[0] == 1 ? folders + nfolders++ : apps + napps++;
	a->id = r[0] == 1 ? be32(r + 6) : 0;
	a->parent = be32(p+2);
	memcpy(a->name, p+6, 1+p[6]);
	return 0;
}

/* The boot block supplies two Str15 names, including on localized Macs.
 * Match catalog children of the blessed folder, including hidden files. */
typedef struct {
	const Byte *names;
	uint32_t blessed;
	int folder;
	MacFork fork[2];
} Boot;

static void file_fork(MacFork *f, const Byte *r)
{
	f->id = be32(r + 20);
	f->size = be32(r + 36);
	memcpy(f->info, r + 4, 16);
	memcpy(f->info + 16, r + 56, 16);
	memcpy(f->ext, r + 86, 12);
}

static int boot_record(Boot *boot, const Byte *p, unsigned key, const Byte *r, unsigned n)
{
	if (r[0] != 1 && r[0] != 2) return 0;
	if (key < 8 || !p[6] || p[6] > 31 || 7u + p[6] > key) return bad();
	if (r[0] == 1) {
		if (n < 10) return bad();
		if (be32(r + 6) == boot->blessed) boot->folder++;
	} else if (be32(p + 2) == boot->blessed) {
		for (unsigned i = 0; i < 2; i++) {
			const Byte *name = boot->names + i * 16;
			if (p[6] != *name || memcmp(p + 7, name + 1, *name)) continue;
			MacFork *f = &boot->fork[i];
			if (n < 102 || f->id || !be32(r + 20)) return bad();
			file_fork(f, r);
		}
	}
	return 0;
}

static int record(const Byte *p, unsigned n, int overflow, Boot *boot)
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
	if (boot) return boot_record(boot, p, key, r, n-key);
	if (folders) return inventory(p, key, r, n-key);
	if (component) {
		if (key < 7 + component_len || be32(p+2) != parent || p[6] != component_len ||
		    memcmp(p+7, component, component_len)) return 0;
		if (r[0] == 1 && n - key >= 10) folder_id = be32(r + 6);
	}
	/* The Trash and Desktop Folder (name-locked, at the root) and
	 * invisible folders hold positions on the Mac's desktop instead. */
	if (r[0] == 1 && !component && n - key >= 70 && !(be16(r + 30) & 0x4000) &&
	    !(be32(p + 2) == 2 && (be16(r + 30) & 0x1000)) && (be16(r + 32) || be16(r + 34))) {
		if (nspots == spotcap) {
			if (nspots >= 32768) return 0;
			unsigned c = spotcap ? spotcap * 2 : 64;
			Spot *tmp = realloc(spots, c * sizeof *tmp);
			if (!tmp) return -1;
			spots = tmp;
			spotcap = c;
		}
		spots[nspots++] = (Spot){be32(r + 6), (int16_t)be16(r + 32), (int16_t)be16(r + 34)};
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
	file_fork(files + count++, r);
	return 0;
}
static int tree(const Byte *mdb, unsigned id, Boot *boot)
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
			if (a < 14 || end <= a || end > 510 - 2 * records || record(b + a, end - a, id == 3, boot))
				return bad();
		}
		if (component && (folder_id || count)) break;
		node = be32(b);
	}
	return 0;
}
static int volume_header(Byte *mdb, unsigned length)
{
	if (read_at(1024, mdb, 512) || be16(mdb) != 0x4244) return bad();
	block = be32(mdb + 20);
	first = 512 * be16(mdb + 28);
	blocks = be16(mdb + 18);
	if (!blocks || !block || block % 512 || first > length || block > (length - first) / blocks)
		return bad();
	return tree(mdb + 130, 3, NULL);
}

/* CNIDs are local to a volume. Each reader has its own cursor and cache.
 * Installation-only globals stay unused in the Finder process. */
typedef struct {
	dev_t dev;
	int fd;
	uint64_t offset;
	unsigned block_size, start, length, nfiles, nextra, nspots;
	MacFork *catalog;
	Extra *overflow;
	Spot *spots;
} Volume;
static _Thread_local Volume volumes[8];
static _Thread_local unsigned nvolumes;

int mac_volume(dev_t dev)
{
	if (disk >= 0 && dev == device) return 1;
	for (unsigned i = 0; i < nvolumes; i++) {
		Volume *v = volumes + i;
		if (v->dev != dev) continue;
		device = dev;
		disk = v->fd;
		volume_offset = v->offset;
		block = v->block_size;
		first = v->start;
		blocks = v->length;
		count = cap = v->nfiles;
		extras = v->nextra;
		files = v->catalog;
		extra = v->overflow;
		spots = v->spots;
		nspots = spotcap = v->nspots;
		return 1;
	}
	return 0;
}

/* Linux can mount the first Apple_HFS partition of a mapped CD directly. */
static int locate_volume(Byte *b)
{
	if (!read_at(1024, b, 512) && be16(b) == 0x4244) return 0;
	if (read_at(0, b, 512) || be16(b) != 0x4552) return bad();
	unsigned stride = be16(b+2);
	if (stride != 512 && stride != 2048) return bad();
	for (unsigned i = 1; i <= 256; i++) {
		if (read_at(i*stride, b, 512) || be16(b) != 0x504d || i > be32(b+4)) break;
		if (!memcmp(b+48, "Apple_HFS", 10)) {
			volume_offset = (uint64_t)be32(b+8) * stride;
			return 0;
		}
	}
	return bad();
}
static int by_cnid(const void *a, const void *b)
{
	uint32_t x = ((const MacFork *)a)->id, y = ((const MacFork *)b)->id;
	return (x > y) - (x < y);
}
static int by_spot(const void *a, const void *b)
{
	uint32_t x = ((const Spot *)a)->id, y = ((const Spot *)b)->id;
	return (x > y) - (x < y);
}
static int readonly_device(const char *dev, dev_t mounted)
{
	int fd = open(dev, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0) return -1;
#ifdef __linux__
	struct stat st;
	int ro = 0;
	if (fstat(fd, &st) || !S_ISBLK(st.st_mode) || st.st_rdev != mounted || ioctl(fd, BLKROGET, &ro) ||
	    !ro) {
		close(fd);
		return bad();
	}
#endif
	return fd;
}

/* desk boot-* runs in its own unprivileged process. A directory can only
 * select a volume exposed by S48volumes. The mount and the opened loop
 * must both be read-only and refer to the selected directory's device. */
#ifdef __linux__
static int boot_loop(const char *path, dev_t mounted, char number[11])
{
	FILE *f = setmntent("/proc/self/mounts", "r");
	if (!f) return -1;
	int fd = -1;
	struct mntent m;
	char buf[4096];
	while (getmntent_r(f, &m, buf, sizeof buf)) {
		if (strncmp(m.mnt_dir, "/Volumes/SCSI/", 14) || strcmp(m.mnt_type, "hfs") ||
		    !hasmntopt(&m, "ro") || strncmp(m.mnt_fsname, "/dev/loop", 9)) continue;
		size_t len = strlen(m.mnt_dir);
		if (strncmp(path, m.mnt_dir, len) || (path[len] && path[len] != '/')) continue;
		const char *digits = m.mnt_fsname + 9;
		size_t n = strspn(digits, "0123456789");
		if (!n || n > 10 || digits[n]) continue;
		fd = readonly_device(m.mnt_fsname, mounted);
		if (fd < 0) continue;
		strcpy(number, digits);
		break;
	}
	endmntent(f);
	return fd;
}
#endif

static int bootable(unsigned size, ino_t selected)
{
	Byte b[512], mdb[512];
	if (size < 5 * 512 || read_at(0, b, sizeof b) || be16(b) != 0x4c4b ||
	    !b[10] || b[10] > 15 || !b[26] || b[26] > 15 ||
	    volume_header(mdb, size - 1024) || first < 3 * 512 ||
	    be16(mdb + 124) == 0x482b || be16(mdb + 124) == 0x4858) return 0;
	Boot boot = {.names = b + 10, .blessed = be32(mdb + 92)};
	/* In Linux HFS the mount root has CNID 2. Accept no other folder
	 * except the one blessed on this particular volume. */
	if (boot.blessed < 16 || (selected && selected != 2 && selected != boot.blessed) ||
	    tree(mdb + 146, 4, &boot) || boot.folder != 1) return 0;
	const MacFork *system = boot.fork, *finder = boot.fork + 1;
	return system->id != finder->id && !memcmp(system->info, "zsys", 4) &&
	       !memcmp(finder->info, "FNDR", 4) && mac_boot_resources(system) && mac_boot_resources(finder);
}

/* Startup Disk runs this check after dropping privileges in a separate
 * child. Only the read-only HFS partition descriptor is passed in. */
int mac_boot_partition(int fd, unsigned length)
{
	if (disk >= 0 || fd < 0 || length > INT32_MAX) return 0;
	disk = fd;
	int valid = bootable(length, 0);
	disk = -1;
	free(extra);
	extra = NULL;
	extras = 0;
	return valid;
}

/* The disk driver expects a bare volume or the first 512-byte APM HFS
 * entry. Export one bare slice, including boot blocks and both forks.
 * Files can have several partitions, but only one may be bootable.
 * A mounted optical disc identifies its first HFS partition explicitly. */
static unsigned boot_slice(unsigned size, ino_t selected)
{
	Byte b[512];
	volume_offset = 0;
	if (read_at(0, b, sizeof b)) return 0;
	if (be16(b) == 0x4c4b) return bootable(size, selected) ? size : 0;
	unsigned stride = be16(b + 2);
	if (be16(b) != 0x4552 || (stride != 512 && stride != 2048)) return 0;
	unsigned entries = 1, start = 0, length = 0;
	for (unsigned i = 1; i <= entries; i++) {
		if (read_at(i * stride, b, sizeof b) || be16(b) != 0x504d) return 0;
		if (i == 1) entries = be32(b + 4);
		if (!entries || entries > 256 || be32(b + 4) != entries) return 0;
		if (memcmp(b + 48, "Apple_HFS", 10)) continue;
		unsigned at = be32(b + 8), n = be32(b + 12);
		if (at <= entries || at >= size / stride || !n || n > size / stride - at) return 0;
		volume_offset = at * stride;
		int valid = bootable(n * stride, selected);
		free(extra);
		extra = NULL;
		extras = 0;
		volume_offset = 0;
		if (valid) {
			if (length) return 0;
			start = at * stride;
			length = n * stride;
		}
		if (selected) break;
	}
	volume_offset = start;
	return length;
}

int mac_boot_source(const char *path, enum MacBoot mode, FILE *out)
{
	struct stat st;
	if (disk >= 0 || lstat(path, &st) || (!S_ISREG(st.st_mode) && !S_ISDIR(st.st_mode)))
		return -1;
	int flags = O_RDONLY | O_CLOEXEC | O_NONBLOCK;
#ifdef __linux__
	struct open_how how = {.flags = flags, .resolve = RESOLVE_NO_SYMLINKS};
	disk = syscall(SYS_openat2, AT_FDCWD, path, &how, sizeof how);
#else
	disk = open(path, flags | O_NOFOLLOW_ANY);
#endif
	if (disk < 0) return -1;
	int rc = -1;
	ino_t selected = 0;
	uint64_t bytes;
	char number[11] = "";
	if (fstat(disk, &st)) goto done;
	if (S_ISREG(st.st_mode)) {
		if (mode == MAC_BOOT_DEVICE || flock(disk, LOCK_SH | LOCK_NB)) goto done;
		bytes = st.st_size;
	} else {
#ifdef __linux__
		if (!S_ISDIR(st.st_mode) || !st.st_ino) goto done;
		selected = st.st_ino;
		close(disk);
		disk = boot_loop(path, st.st_dev, number);
		if (disk < 0 || ioctl(disk, BLKGETSIZE64, &bytes)) goto done;
#else
		goto done;
#endif
	}
	if (!bytes || bytes > INT32_MAX || bytes % 512) goto done;
	unsigned length = boot_slice(bytes, selected);
	if (!length) goto done;
	if (mode == MAC_BOOT_DEVICE) {
		if (!*number || volume_offset || fprintf(out, "%s\n", number) < 0) goto done;
	} else if (mode == MAC_BOOT_SIZE) {
		if (fprintf(out, "%u\n", length) < 0) goto done;
	} else {
		Byte buf[32768];
		for (unsigned pos = 0; pos < length;) {
			size_t n = length - pos;
			if (n > sizeof buf) n = sizeof buf;
			if (read_at(pos, buf, n) || fwrite(buf, 1, n, out) != n) goto done;
			pos += n;
		}
	}
	rc = fflush(out);
done:
	if (disk >= 0) close(disk);
	disk = -1;
	volume_offset = 0;
	free(extra);
	extra = NULL;
	extras = 0;
	return rc;
}

static int build_catalog(const char *dev, dev_t mounted)
{
	if (mac_volume(mounted)) return 0;
	if (nvolumes >= sizeof volumes / sizeof volumes[0]) return bad();
	int fd = readonly_device(dev, mounted);
	if (fd < 0) return -1;
	dev_t previous = device;
	disk = fd;
	volume_offset = 0;
	files = NULL;
	extra = NULL;
	spots = NULL;
	extras = count = cap = nspots = spotcap = 0;
	Byte b[512];
	if (locate_volume(b) || volume_header(b, INT32_MAX) || tree(b + 146, 4, NULL)) {
		close(fd);
		disk = -1;
		free(files);
		free(extra);
		free(spots);
		files = NULL;
		extra = NULL;
		spots = NULL;
		extras = count = cap = nspots = spotcap = 0;
		mac_volume(previous);
		return bad();
	}
	if (count > 1) qsort(files, count, sizeof *files, by_cnid);
	if (nspots > 1) qsort(spots, nspots, sizeof *spots, by_spot);
	device = mounted;
	volumes[nvolumes++] = (Volume){device, disk, volume_offset, block, first, blocks,
	                              count, extras, nspots, files, extra, spots};
	return 0;
}
/* Queue on the Finder thread. Only one reader runs at once to avoid
 * interleaving seeks across targets on the same SCSI bus. The reader
 * owns the descriptor and allocations until the main thread joins it. */
typedef struct {
	char path[64];
	dev_t dev;
} Request;
static Request queue[8];
static unsigned queued;
static pthread_t reader;
static int running;
static atomic_int finished;
static Volume result;

int mac_pending(dev_t dev)
{
	for (unsigned i = 0; i < queued; i++)
		if (queue[i].dev == dev) return 1;
	return 0;
}

int mac_index(const char *dev, dev_t mounted)
{
	/* A synchronous caller cannot consume a slot promised to a worker. */
	if (mac_volume(mounted)) return 0;
	if (mac_pending(mounted) || nvolumes + queued >= sizeof volumes / sizeof volumes[0])
		return bad();
	return build_catalog(dev, mounted);
}

void mac_queue(const char *dev, dev_t mounted)
{
	if (mac_pending(mounted) || nvolumes + queued >= sizeof volumes / sizeof volumes[0] ||
	    strlen(dev) >= sizeof queue[0].path) return;
	for (unsigned i = 0; i < nvolumes; i++)
		if (volumes[i].dev == mounted) return;
	Request *q = queue + queued++;
	strcpy(q->path, dev);
	q->dev = mounted;
}

static void *read_catalog(void *arg)
{
	const Request *q = arg;
	if (build_catalog(q->path, q->dev))
		result.fd = -1;
	else
		result = volumes[0];
	atomic_store_explicit(&finished, 1, memory_order_release);
	return NULL;
}

static int start_reader(void)
{
	pthread_attr_t attr;
	if (pthread_attr_init(&attr)) return -1;
	/* Avoid reserving the default multi-megabyte stack on small Macs. */
	int rc = pthread_attr_setstacksize(&attr, 64 * 1024);
	if (!rc) rc = pthread_create(&reader, &attr, read_catalog, queue);
	pthread_attr_destroy(&attr);
	return rc;
}

/* Return the number of outstanding requests without waiting on the worker. */
int mac_progress(void)
{
	if (!queued) return 0;
	if (!running) {
		atomic_store_explicit(&finished, 0, memory_order_relaxed);
		if (!start_reader()) {
			running = 1;
			return queued;
		}
		/* Keep the desktop responsive under memory pressure. The copy
		 * path refuses data-only exports from unindexed HFS loops. */
		fprintf(stderr, "Finder: cannot start HFS reader for %s\n", queue->path);
	} else {
		if (!atomic_load_explicit(&finished, memory_order_acquire)) return queued;
		pthread_join(reader, NULL);
		running = 0;
		if (result.fd >= 0)
			volumes[nvolumes++] = result;
		else
			fprintf(stderr, "Finder: cannot index HFS on %s\n", queue->path);
	}
	--queued;
	memmove(queue, queue + 1, queued * sizeof *queue);
	return queued;
}

void mac_index_scsi(const char *path, dev_t mounted)
{
	#ifdef __linux__
	if (strncmp(path, "/Volumes/SCSI/", 14) || mac_pending(mounted) || mac_volume(mounted)) return;
	FILE *f = setmntent("/proc/self/mounts", "r");
	if (!f) return;
	struct mntent m;
	char buf[4096];
	while (getmntent_r(f, &m, buf, sizeof buf)) {
		if (strcmp(m.mnt_type, "hfs") || !hasmntopt(&m, "ro") ||
		    strncmp(m.mnt_fsname, "/dev/loop", 9)) continue;
		size_t len = strlen(m.mnt_dir);
		if (strncmp(path, m.mnt_dir, len) || (path[len] && path[len] != '/')) continue;
		if (mac_index(m.mnt_fsname, mounted))
			fprintf(stderr, "Finder: cannot index HFS on %s\n", m.mnt_fsname);
		break;
	}
	endmntent(f);
#endif
}

const MacFork *mac_fork(ino_t ino)
{
	unsigned lo = 0, hi = count;
	while (lo < hi) {
		unsigned mid = lo + (hi - lo) / 2;
		if (files[mid].id == ino) return files + mid;
		if (files[mid].id < ino) lo = mid + 1;
		else hi = mid;
	}
	return NULL;
}
int mac_location(ino_t ino, int *h, int *v)
{
	const MacFork *f = mac_fork(ino);
	if (f) {
		*v = (int16_t)be16(f->info + 10);
		*h = (int16_t)be16(f->info + 12);
		return !(be16(f->info + 8) & 0x4000) && (*v || *h);
	}
	unsigned lo = 0, hi = nspots;
	while (lo < hi) {
		unsigned mid = lo + (hi - lo) / 2;
		if (spots[mid].id == ino) {
			*v = spots[mid].v;
			*h = spots[mid].h;
			return 1;
		}
		if (spots[mid].id < ino) lo = mid + 1;
		else hi = mid;
	}
	return 0;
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

/* Lock the completed installation. Never index a running Mac's writes.
 * MBXDELT1 v2 stores a big-endian header and one bit per sector. */
static int install_disk(const char *key, Byte *mdb)
{
	char path[128];
	snprintf(path, sizeof path, "/var/lib/macbox/box%u-%s/disk/system.delta", (unsigned)getuid(), key);
	delta = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
	struct stat st;
	Byte h[32];
	if (delta < 0 || fstat(delta, &st) || !S_ISREG(st.st_mode) || st.st_uid != getuid() ||
	    flock(delta, LOCK_SH | LOCK_NB) || read(delta, h, sizeof h) != sizeof h ||
	    memcmp(h, "MBXDELT1", 8) || be32(h+8) != 2 || be32(h+12) != 512 ||
	    be32(h+20) != 4096 || be32(h+24)) return bad();
	sectors = be32(h+16);
	data_offset = be32(h+28);
	unsigned len = (sectors + 7) / 8;
	if (!sectors || sectors > INT32_MAX / 512 || data_offset != 4096 + ((len + 4095) & ~4095u) ||
	    data_offset > INT32_MAX - sectors * 512) return bad();
	bitmap = malloc(len);
	if (!bitmap || pread(delta, bitmap, len, 4096) != len) return bad();
	disk = STDIN_FILENO;
	return volume_header(mdb, sectors * 512);
}

static int compare_id(const void *x, const void *y)
{
	uint32_t a = ((const CatalogItem *)x)->id, b = ((const CatalogItem *)y)->id;
	return (a > b) - (a < b);
}

int mac_install_catalog(const char *key)
{
	Byte mdb[512];
	if (!getuid() || strlen(key) != 16 || strspn(key, "0123456789abcdef") != 16 ||
	    install_disk(key, mdb) || !mdb[36] || mdb[36] > 27 ||
	    memchr(mdb+37, '\n', mdb[36]) || memchr(mdb+37, '\r', mdb[36])) return 1;
	folders = calloc(4096, sizeof *folders);
	apps = calloc(4096, sizeof *apps);
	if (!folders || !apps || tree(mdb + 146, 4, NULL)) return 1;
	qsort(folders, nfolders, sizeof *folders, compare_id);
	for (unsigned i = 0; i < napps; i++) {
		Byte path[256], utf8[768];
		unsigned start = sizeof path;
		const CatalogItem *a = apps+i;
		for (int depth = 0; depth <= 12 && a && start > a->name[0]; depth++) {
			start -= a->name[0];
			memcpy(path + start, a->name + 1, a->name[0]);
			path[--start] = ':';
			if (a->parent == 2) {
				if (start <= mdb[36]) break;
				start -= mdb[36];
				memcpy(path+start, mdb+37, mdb[36]);
				size_t n = rtb_mac_to_utf8(path+start, sizeof path-start, utf8);
				fwrite(utf8, 1, n, stdout);
				putchar('\n');
				break;
			}
			if (a->parent == be32(mdb+92)) break; /* blessed System Folder */
			CatalogItem find = {.id = a->parent};
			a = bsearch(&find, folders, nfolders, sizeof *folders, compare_id);
		}
	}
	return fflush(stdout) || ferror(stdout);
}

/* Resolve each catalog key by parent CNID, so two applications with the
 * same name in different folders never exchange their icons. */
static const MacFork *installed_app(Byte *mdb, const char *path)
{
	Byte name[1024], check[768];
	size_t n = rtb_utf8_to_mac((const Byte *)path, strlen(path), name);
	if (!n || n > 255 || rtb_mac_to_utf8(name, n, check) != strlen(path) ||
	    memcmp(path, check, strlen(path))) return NULL;
	name[n] = 0;
	char *rest = (char *)name, *vol = strsep(&rest, ":");
	if (!rest || strlen(vol) != mdb[36] || memcmp(vol, mdb+37, mdb[36])) return NULL;
	parent = 2;
	for (unsigned depth = 0; rest && depth < 13; depth++) {
		component = (Byte *)strsep(&rest, ":");
		component_len = strlen((const char *)component);
		count = folder_id = 0;
		if (!component_len || component_len > 31 || tree(mdb + 146, 4, NULL)) return NULL;
		if (!rest) return count == 1 && !memcmp(files->info, "APPL", 4) ? files : NULL;
		if (!folder_id) return NULL;
		parent = folder_id;
	}
	return NULL;
}

static int publish_side(const char *dir, const char *entry, const MacFork *f, int resource)
{
	if (mkdir(dir, 0700) && errno != EEXIST) return -1;
	int d = open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
	if (d < 0) return -1;
	char tmp[48];
	snprintf(tmp, sizeof tmp, ".icon-%ld", (long)getpid());
	int fd = openat(d, tmp, O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW, 0600);
	int rc = -1;
	if (fd >= 0) {
		rc = resource ? mac_launcher_resources(f, fd) : (write(fd, f->info, 32) == 32 ? 0 : -1);
		if (close(fd)) rc = -1;
		if (!rc) rc = renameat(d, tmp, d, entry);
		if (rc) unlinkat(d, tmp, 0);
	}
	close(d);
	return rc;
}

int mac_install_icons(const char *key)
{
	if (!getuid() || strlen(key) != 16 || strspn(key, "0123456789abcdef") != 16 ||
	    !getenv("HOME") || chdir(getenv("HOME")) || chdir("Mac/Applications")) return 1;
	DIR *dir = opendir(".");
	if (!dir) return 1;
	Byte mdb[512];
	int ready = 0;
	struct dirent *e;
	while ((e = readdir(dir))) {
		const char *leaf = e->d_name, *suffix = strrchr(leaf, '.');
		if (!suffix || strcmp(suffix, ".macapp") || !find_name_ok(leaf)) continue;
		int fd = open(leaf, O_RDONLY | O_NOFOLLOW | O_NONBLOCK);
		if (fd < 0) continue;
		char buf[1024];
		struct stat st;
		ssize_t n = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size < sizeof buf ?
		            read(fd, buf, sizeof buf) : -1;
		close(fd);
		if (n < 19 || n >= sizeof buf || n != st.st_size || memcmp(buf, key, 16) ||
		    buf[16] != '\n' || buf[n-1] != '\n' || memchr(buf, 0, n)) continue;
		buf[n-1] = 0;
		if (!ready && install_disk(key, mdb)) { perror("install disk"); break; }
		ready = 1;
		const MacFork *f = installed_app(mdb, buf+17);
		if (!f || publish_side(".rsrc", leaf, f, 1) || publish_side(".finf", leaf, f, 0))
			fprintf(stderr, "No launcher icon for %s\n", leaf);
	}
	closedir(dir);
	return 0;
}
