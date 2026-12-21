/*
 *  disk_overlay.cpp - copy-on-write disk overlay for macbox
 *  (docs/snapshots.md, section 5)
 *
 *  A read-only base disk (image file or block device) plus a per-instance
 *  sparse delta file. Plugged into Basilisk's disk layer as a disk_generic
 *  factory (sys_unix.cpp). It only claims paths registered with
 *  overlay_register(); all other opens take Basilisk's normal path.
 *
 *  Locks (flock): a delta is held LOCK_EX by the one instance that writes
 *  it; a base is held LOCK_SH by clones (read-only) and LOCK_EX by an origin
 *  that still writes it (passthrough). A second writer fails to start.
 *  Files are created 0600 (they hold the Mac's disk writes), never through
 *  a symlink, and an existing delta must be a regular file owned by the
 *  user macbox runs as (snapshot_open_private).
 *
 *  Layer (app Macs, docs/app-macs.md): an origin that cold-boots on a delta
 *  (--snapshot-save with --overlay: the base is a shared disk it must not
 *  write) freezes its delta into a read-only layer file next to the
 *  snapshot (SNAPSHOT.layer, .layer.N for disk N). Its clones read a block
 *  from their own delta, else from the layer, else from the base.
 *
 *  In place (private Macs, docs/app-macs.md): an origin that cold-boots on
 *  a delta and exits at its snapshot (--snapshot-in-place) writes no
 *  layer. It stamps the snapshot's id into the delta's header instead, and
 *  --restore-in-place resumes on that same delta, which must still carry
 *  the stamp. The first write after either clears the stamp, as does any
 *  other open of the delta, so a snapshot never resumes on a changed disk.
 *
 *  Delta file layout (a layer has the same layout):
 *    0       header (512 bytes, CRC32-protected)
 *    4096    bitmap: 1 bit per 512-byte block, 1 = block lives in the delta
 *    data    disk byte N at data + N (sparse: only written blocks use space)
 *
 *  GPL v2, like the Basilisk II code it is linked with.
 */

#include "sysdeps.h"

#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <linux/fs.h>
#include <string>
#include <vector>

#include "disk_unix.h"
#include "macos_util.h"
#include "snapshot.h"

static const int BS = 512;
static const char DELTA_MAGIC[8] = {'M','B','X','D','E','L','T','1'};
static const uint32 DELTA_VERSION = 2;		// 2: base_ident with crc_sample

struct delta_header {
	char magic[8];
	uint32 version;
	uint32 block_size;
	uint32 nblocks;
	uint32 bitmap_off;
	uint64 data_off;
	uint64 snap_id;		// snapshot the delta belongs to (0 = none)
	base_ident base;
	uint32 crc;			// CRC32 of the header with crc = 0
};

struct ov_reg {
	std::string path, delta;
	bool passthrough;
	struct disk_overlay *opened;
	int pre_fd;			// the delta, opened before the sandbox (overlay_preopen_deltas)
	int layer_fd;			// the snapshot's layer for this disk, or -1 (overlay_set_layer)
};
static std::vector<ov_reg> regs;		// index = disk number in prefs order
static uint64 cur_snap_id;
static bool restoring_fresh;			// deltas must be empty (restore)
static bool restoring_in_place;			// deltas must carry the snapshot's stamp

void overlay_set_snapshot_id(uint64 id, bool in_place)
{
	cur_snap_id = id;
	restoring_fresh = !in_place;
	restoring_in_place = in_place;
}

static bool pread_full(int fd, void *buf, size_t len, loff_t off)
{
	uint8 *p = (uint8 *)buf;
	while (len) {
		ssize_t n = pread64(fd, p, len, off);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) return false;
		p += n; len -= n; off += n;
	}
	return true;
}

static bool pwrite_full(int fd, const void *buf, size_t len, loff_t off)
{
	const uint8 *p = (const uint8 *)buf;
	while (len) {
		ssize_t n = pwrite64(fd, p, len, off);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) return false;
		p += n; len -= n; off += n;
	}
	return true;
}

struct disk_overlay : public disk_generic {
	int index;
	std::string path, delta_path;
	int base_fd, delta_fd;
	bool base_rw;			// base opened read-write (passthrough)
	bool ro;
	loff_t base_start, sz;
	struct stat base_st;
	uint8 *bitmap;
	uint32 nblocks, bitmap_len;
	loff_t data_off;
	uint32 delta_blocks;	// blocks present in the delta
	bool bitmap_failed = false;	// after a short write, republish before reporting success
	base_ident frozen_id;	// identity of the base once it is frozen (a delta is active)
	bool frozen_id_valid;
	int layer_fd;			// read-only layer between the delta and the base, or -1
	uint8 *layer_bitmap;
	uint32 layer_blocks;
	bool stamped = false;	// the header carries an in-place snapshot's id: clear it before a write

	disk_overlay() : base_fd(-1), delta_fd(-1), base_rw(false), ro(false), base_start(0), sz(0),
		bitmap(NULL), nblocks(0), bitmap_len(0), data_off(0), delta_blocks(0), frozen_id_valid(false),
		layer_fd(-1), layer_bitmap(NULL), layer_blocks(0) {}
	virtual ~disk_overlay() {
		if (delta_fd >= 0) { fdatasync(delta_fd); close(delta_fd); }
		if (base_fd >= 0) close(base_fd);
		if (layer_fd >= 0) close(layer_fd);
		free(bitmap);
		free(layer_bitmap);
		if (index >= 0 && index < (int)regs.size() && regs[index].opened == this)
			regs[index].opened = NULL;
	}

	bool bit(uint32 b) const { return bitmap[b >> 3] & (0x80 >> (b & 7)); }
	bool lbit(uint32 b) const { return layer_bitmap && (layer_bitmap[b >> 3] & (0x80 >> (b & 7))); }
	// where block b is: 0 base, 1 layer, 2 delta
	int src(uint32 b) const { return bit(b) ? 2 : lbit(b) ? 1 : 0; }

	virtual bool is_read_only() { return ro; }
	virtual loff_t size() { return sz; }

	virtual size_t read(void *buf, loff_t off, size_t len) {
		if (off < 0 || off >= sz) return 0;
		if ((loff_t)len > sz - off) len = sz - off;
		if (delta_fd < 0)
			return pread_full(base_fd, buf, len, base_start + off) ? len : 0;
		uint8 *p = (uint8 *)buf;
		loff_t pos = off, end = off + len;
		while (pos < end) {
			uint32 b = pos / BS;
			int from = src(b);
			loff_t run_end = (loff_t)(b + 1) * BS;
			while (run_end < end && src(run_end / BS) == from)
				run_end += BS;
			if (run_end > end) run_end = end;
			bool ok = from == 2 ? pread_full(delta_fd, p, run_end - pos, data_off + pos)
			        : from == 1 ? pread_full(layer_fd, p, run_end - pos, data_off + pos)
			                    : pread_full(base_fd, p, run_end - pos, base_start + pos);
			if (!ok) return 0;
			p += run_end - pos;
			pos = run_end;
		}
		return len;
	}

	// Copy block b from the layer or the base into the delta (before a partial write)
	bool copy_up(uint32 b) {
		if (bit(b)) return true;
		uint8 tmp[BS];
		if (lbit(b) ? !pread_full(layer_fd, tmp, BS, data_off + (loff_t)b * BS)
		            : !pread_full(base_fd, tmp, BS, base_start + (loff_t)b * BS)) return false;
		return pwrite_full(delta_fd, tmp, BS, data_off + (loff_t)b * BS);
	}

	virtual size_t write(void *buf, loff_t off, size_t len) {
		if (ro || off < 0 || off >= sz) return 0;
		if ((loff_t)len > sz - off) len = sz - off;
		if (len == 0) return 0;
		if (delta_fd < 0)
			return pwrite_full(base_fd, buf, len, base_start + off) ? len : 0;
		if (stamped && !unstamp()) return 0;
		uint32 first = off / BS, last = (off + len - 1) / BS;
		if ((off % BS) && !copy_up(first)) return 0;
		// An unaligned write wholly inside one sector only needs one copy.
		if (((off + len) % BS) && (first != last || !(off % BS)) && !copy_up(last)) return 0;
		if (!pwrite_full(delta_fd, buf, len, data_off + off)) return 0;
		const uint32 before = delta_blocks;
		for (uint32 b = first; b <= last; b++)
			if (!bit(b)) { bitmap[b >> 3] |= 0x80 >> (b & 7); delta_blocks++; }
		// Metadata sectors are rewritten frequently. Only the first write
		// changes their bits. A failed bitmap write may have published a
		// prefix, so retry the entire bitmap on the next successful write.
		if (before == delta_blocks && !bitmap_failed) return len;
		uint32 by0 = bitmap_failed ? 0 : first >> 3;
		uint32 by1 = bitmap_failed ? bitmap_len - 1 : last >> 3;
		bitmap_failed = !pwrite_full(delta_fd, bitmap + by0, by1 - by0 + 1, 4096 + by0);
		if (bitmap_failed) return 0;
		return len;
	}

	bool ident(base_ident &id) { return overlay_ident_fd(base_fd, base_start, sz, id); }

	bool write_header(uint64 snap_id, const base_ident &id) {
		delta_header h;
		memset(&h, 0, sizeof h);
		memcpy(h.magic, DELTA_MAGIC, 8);
		h.version = DELTA_VERSION;
		h.block_size = BS;
		h.nblocks = nblocks;
		h.bitmap_off = 4096;
		h.data_off = data_off;
		h.snap_id = snap_id;
		h.base = id;
		h.crc = snapshot_crc32(0, &h, sizeof h);
		return pwrite_full(delta_fd, &h, sizeof h, 0);
	}

	// The delta no longer holds what its in-place snapshot saw: the stamp
	// goes, durably, before the change it guards against
	bool unstamp(void) {
		if (!write_header(0, frozen_id) || fdatasync(delta_fd) < 0) return false;
		stamped = false;
		printf("macbox: overlay: first write to %s since its in-place snapshot; mark cleared\n", delta_path.c_str());
		return true;
	}

	// Create or open the delta file; fresh = must not contain data yet
	bool open_delta(const std::string &dpath, uint64 snap_id, bool fresh, bool create_new, int pre_fd = -1) {
		nblocks = (sz + BS - 1) / BS;
		bitmap_len = (nblocks + 7) / 8;
		data_off = 4096 + (((loff_t)bitmap_len + 4095) & ~(loff_t)4095);
		bitmap = (uint8 *)calloc(1, bitmap_len + 1);
		if (!bitmap) return false;
		base_ident id;
		struct timespec t0, t1;
		clock_gettime(CLOCK_MONOTONIC, &t0);
		if (!ident(id)) {
			fprintf(stderr, "macbox: overlay: cannot read base %s\n", path.c_str());
			if (pre_fd >= 0) close(pre_fd);
			return false;
		}
		clock_gettime(CLOCK_MONOTONIC, &t1);
		printf("macbox: overlay: base identity of %s read in %.3f s\n", path.c_str(),
		       (t1.tv_sec - t0.tv_sec) + (t1.tv_nsec - t0.tv_nsec) / 1e9);
		frozen_id = id;			// the base does not change while a delta is active
		frozen_id_valid = true;
		std::string why;
		int fd = pre_fd >= 0 ? pre_fd : snapshot_open_private(dpath.c_str(), create_new, why);
		if (fd < 0) { fprintf(stderr, "macbox: overlay: delta %s: %s\n", dpath.c_str(), why.c_str()); return false; }
		delta_fd = fd;
		if (flock(fd, LOCK_EX | LOCK_NB) < 0) {
			fprintf(stderr, "macbox: overlay: delta %s is in use by another macbox (%s)\n", dpath.c_str(), strerror(errno));
			return false;
		}
		delta_path = dpath;
		struct stat st;
		fstat(fd, &st);
		if (st.st_size == 0) {
			if (!write_header(snap_id, id) || ftruncate64(fd, data_off + sz) < 0) {
				fprintf(stderr, "macbox: overlay: cannot create %s: %s\n", dpath.c_str(), strerror(errno));
				return false;
			}
			printf("macbox: overlay: disk %d %s -> new delta %s (%u blocks)\n", index, path.c_str(), dpath.c_str(), nblocks);
			return true;
		}
		delta_header h;
		if (!pread_full(fd, &h, sizeof h, 0)) { fprintf(stderr, "macbox: overlay: %s: short header\n", dpath.c_str()); return false; }
		uint32 crc = h.crc;
		h.crc = 0;
		if (memcmp(h.magic, DELTA_MAGIC, 8) || h.version != DELTA_VERSION || crc != snapshot_crc32(0, &h, sizeof h) ||
		    h.block_size != BS || h.nblocks != nblocks || h.data_off != (uint64)data_off) {
			fprintf(stderr, "macbox: overlay: %s is not a delta for a %u-block disk\n", dpath.c_str(), nblocks);
			return false;
		}
		if (h.base.size != id.size || h.base.crc_head != id.crc_head || h.base.crc_tail != id.crc_tail ||
		    h.base.crc_sample != id.crc_sample || (id.is_file && h.base.mtime_ns != id.mtime_ns)) {
			fprintf(stderr, "macbox: overlay: base %s changed since %s was made (size/mtime/CRC differ)\n",
			        path.c_str(), dpath.c_str());
			return false;
		}
		if (!pread_full(fd, bitmap, bitmap_len, 4096)) { fprintf(stderr, "macbox: overlay: %s: short bitmap\n", dpath.c_str()); return false; }
		for (uint32 i = 0; i < bitmap_len; i++)
			if (bitmap[i]) delta_blocks += __builtin_popcount(bitmap[i]);
		if (fresh && delta_blocks) {
			fprintf(stderr, "macbox: overlay: %s already holds %u blocks; a restore needs a new delta\n",
			        dpath.c_str(), delta_blocks);
			return false;
		}
		if (fresh && h.snap_id != snap_id)
			write_header(snap_id, id);
		if (restoring_in_place) {
			if (!snap_id || h.snap_id != snap_id) {
				fprintf(stderr, "macbox: overlay: %s does not hold the disk of snapshot %016llx (it carries %016llx)\n",
				        dpath.c_str(), (unsigned long long)snap_id, (unsigned long long)h.snap_id);
				return false;
			}
			stamped = true;
		} else if (!fresh && h.snap_id) {
			// A cold boot on the disk of an in-place snapshot (or on a
			// clone's delta): that snapshot can no longer resume on it
			if (!write_header(0, id) || fdatasync(fd) < 0) {
				fprintf(stderr, "macbox: overlay: cannot update %s: %s\n", dpath.c_str(), strerror(errno));
				return false;
			}
			printf("macbox: overlay: %s carried the mark of snapshot %016llx; cleared\n", dpath.c_str(),
			       (unsigned long long)h.snap_id);
		}
		printf("macbox: overlay: disk %d %s -> delta %s (%u of %u blocks in delta)\n",
		       index, path.c_str(), dpath.c_str(), delta_blocks, nblocks);
		return true;
	}

	// The snapshot's layer (after open_delta: same geometry, same base,
	// written for this snapshot)
	bool open_layer(int fd) {
		layer_fd = fd;
		delta_header h;
		if (!pread_full(fd, &h, sizeof h, 0)) { fprintf(stderr, "macbox: overlay: disk %d layer: short header\n", index); return false; }
		uint32 crc = h.crc;
		h.crc = 0;
		if (memcmp(h.magic, DELTA_MAGIC, 8) || h.version != DELTA_VERSION || crc != snapshot_crc32(0, &h, sizeof h) ||
		    h.block_size != BS || h.nblocks != nblocks || h.data_off != (uint64)data_off) {
			fprintf(stderr, "macbox: overlay: disk %d: the snapshot's layer is not one for a %u-block disk\n", index, nblocks);
			return false;
		}
		if (h.snap_id != cur_snap_id || !cur_snap_id) {
			fprintf(stderr, "macbox: overlay: disk %d: the layer belongs to another snapshot (%016llx, not %016llx)\n",
			        index, (unsigned long long)h.snap_id, (unsigned long long)cur_snap_id);
			return false;
		}
		if (h.base.size != frozen_id.size || h.base.crc_head != frozen_id.crc_head || h.base.crc_tail != frozen_id.crc_tail ||
		    h.base.crc_sample != frozen_id.crc_sample || (frozen_id.is_file && h.base.mtime_ns != frozen_id.mtime_ns)) {
			fprintf(stderr, "macbox: overlay: base %s changed since the snapshot's layer was made\n", path.c_str());
			return false;
		}
		layer_bitmap = (uint8 *)calloc(1, bitmap_len + 1);
		if (!layer_bitmap || !pread_full(fd, layer_bitmap, bitmap_len, 4096)) {
			fprintf(stderr, "macbox: overlay: disk %d: short layer bitmap\n", index);
			return false;
		}
		for (uint32 i = 0; i < bitmap_len; i++)
			if (layer_bitmap[i]) layer_blocks += __builtin_popcount(layer_bitmap[i]);
		printf("macbox: overlay: disk %d: snapshot layer with %u blocks\n", index, layer_blocks);
		return true;
	}

	// Layer creation and installer seeding copy the same sparse layout.
	// Batch adjacent sectors into 32 KiB transfers in both directions.
	bool copy_runs(int src_fd, int dst_fd, const uint8 *bits) const {
		auto present = [bits](uint32 b) { return bits[b >> 3] & (0x80 >> (b & 7)); };
		bool ok = true;
		uint8 *buf = (uint8 *)malloc(64 * BS);
		if (!buf) return false;
		for (uint32 b = 0; ok && b < nblocks; ) {
			// App snapshots typically touch a few dozen of 458752 sectors.
			// A clear bitmap byte skips the rest of its eight-sector group.
			if (!bits[b >> 3]) { b = (b | 7u) + 1; continue; }
			if (!present(b)) { b++; continue; }
			uint32 n = 1;
			while (n < 64 && b + n < nblocks && present(b + n)) n++;
			loff_t off = data_off + (loff_t)b * BS;
			ok = pread_full(src_fd, buf, n * BS, off) && pwrite_full(dst_fd, buf, n * BS, off);
			b += n;
		}
		free(buf);
		return ok;
	}

	// Write this disk's delta (all of it) as a layer for snapshot snap_id to fd
	bool write_layer(int fd, uint64 snap_id) {
		int keep = delta_fd;
		delta_fd = fd;
		bool ok = write_header(snap_id, frozen_id) && ftruncate64(fd, data_off + sz) == 0 &&
		          pwrite_full(fd, bitmap, bitmap_len, 4096);
		delta_fd = keep;
		return ok && copy_runs(delta_fd, fd, bitmap) && fdatasync(fd) == 0;
	}
};

void overlay_register(int index, const char *path, const char *delta, bool passthrough)
{
	if (index >= (int)regs.size())
		regs.resize(index + 1);
	regs[index].path = path;
	regs[index].delta = delta ? delta : "";
	regs[index].passthrough = passthrough;
	regs[index].opened = NULL;
	regs[index].pre_fd = -1;
	regs[index].layer_fd = -1;
}

// Disk index of a clone reads the snapshot's layer FD (opened before the
// sandbox by snapshot_early_init; checked when the disk opens)
void overlay_set_layer(int index, int fd)
{
	if (index < (int)regs.size())
		regs[index].layer_fd = fd;
	else if (fd >= 0)
		close(fd);
}

// Open every registered delta now, before the sandbox (snapshot_early_init).
// The disks themselves are opened later, in InitAll, inside macbox's
// Landlock domain, which has no rights in the deltas' folder: a delta is
// never in a folder a Mac can write (snapshot_open_private). The checks
// (regular file of the user's own, one link, no staging folder next to it)
// are those of snapshot_open_private.
bool overlay_preopen_deltas(void)
{
	for (size_t i = 0; i < regs.size(); i++) {
		ov_reg &rg = regs[i];
		if (rg.path.empty() || rg.passthrough || rg.delta.empty() || rg.pre_fd >= 0)
			continue;
		std::string why;
		rg.pre_fd = snapshot_open_private(rg.delta.c_str(), false, why);
		if (rg.pre_fd < 0) {
			fprintf(stderr, "macbox: overlay: delta %s: %s\n", rg.delta.c_str(), why.c_str());
			return false;
		}
	}
	return true;
}

bool overlay_any(void)
{
	for (size_t i = 0; i < regs.size(); i++)
		if (!regs[i].path.empty()) return true;
	return false;
}

static int pending_overlay(const char *path)
{
	for (size_t i = 0; i < regs.size(); i++)
		if (!regs[i].path.empty() && !regs[i].opened && regs[i].path == path) return i;
	return -1;
}

bool overlay_read_only_base(const char *path)
{
	int index = pending_overlay(path);
	return index >= 0 && !regs[index].passthrough;
}

disk_generic::status disk_overlay_factory(const char *path, bool read_only, disk_generic **disk)
{
	int index = pending_overlay(path);
	if (index < 0)
		return disk_generic::DISK_UNKNOWN;
	ov_reg &rg = regs[index];
	disk_overlay *d = new disk_overlay;
	d->index = index;
	d->path = path;
	d->ro = read_only;
	d->base_rw = rg.passthrough && !read_only;
	d->base_fd = open(path, d->base_rw ? O_RDWR : O_RDONLY);
	if (d->base_fd < 0) {
		fprintf(stderr, "macbox: overlay: cannot open base %s: %s\n", path, strerror(errno));
		delete d;
		return disk_generic::DISK_INVALID;
	}
	fstat(d->base_fd, &d->base_st);
	if (S_ISREG(d->base_st.st_mode)) {
		// same image layout detection as Basilisk's normal path
		loff_t size = d->base_st.st_size;
		uint8 data[256];
		memset(data, 0, sizeof data);
		pread_full(d->base_fd, data, size < 256 ? size : 256, 0);
		FileDiskLayout(size, data, d->base_start, d->sz);
	} else {
		uint64 bytes = 0;
		if (ioctl(d->base_fd, BLKGETSIZE64, &bytes) < 0) {
			fprintf(stderr, "macbox: overlay: %s: no size: %s\n", path, strerror(errno));
			delete d;
			return disk_generic::DISK_INVALID;
		}
		d->base_start = 0;
		d->sz = bytes;
	}
	// A clone only reads the base; the origin writes it until the snapshot
	if (flock(d->base_fd, (d->base_rw ? LOCK_EX : LOCK_SH) | LOCK_NB) < 0) {
		fprintf(stderr, "macbox: overlay: base %s is in use by another macbox that %s (%s)\n", path,
		        d->base_rw ? "reads or writes it" : "writes it", strerror(errno));
		delete d;
		return disk_generic::DISK_INVALID;
	}
	if (!rg.passthrough) {
		int pre = rg.pre_fd;
		rg.pre_fd = -1;			// (open_delta owns it now)
		if (!d->open_delta(rg.delta, cur_snap_id, restoring_fresh, false, pre)) {
			delete d;
			return disk_generic::DISK_INVALID;
		}
		if (rg.layer_fd >= 0) {
			int lfd = rg.layer_fd;
			rg.layer_fd = -1;
			if (!d->open_layer(lfd)) {
				delete d;
				return disk_generic::DISK_INVALID;
			}
		}
	} else
		printf("macbox: overlay: disk %d %s opened in passthrough mode (base written until the snapshot)\n", index, path);
	rg.opened = d;
	*disk = d;
	return disk_generic::DISK_VALID;
}

// A snapshot freezes the base disks; that is only consistent while every
// disk still writes its base directly (passthrough). A disk already on a
// delta (a clone, or the origin after its snapshot) would need a chain of
// deltas, which is not implemented.
bool overlay_all_passthrough(void)
{
	for (size_t i = 0; i < regs.size(); i++) {
		if (regs[i].path.empty()) continue;
		if (!regs[i].opened || regs[i].opened->delta_fd >= 0) return false;
	}
	return true;
}

// The other case a snapshot can freeze: every disk on a delta of a cold
// boot (no snapshot, no layer below it). The deltas become the layers.
bool overlay_all_layerable(void)
{
	bool any = false;
	for (size_t i = 0; i < regs.size(); i++) {
		if (regs[i].path.empty()) continue;
		disk_overlay *d = regs[i].opened;
		if (!d || d->delta_fd < 0 || d->layer_fd >= 0 || cur_snap_id) return false;
		any = true;
	}
	return any;
}

// Write disk index's delta as the layer of snapshot snap_id to fd (a new
// file in the snapshot's staging folder)
bool overlay_write_layer(int index, int fd, uint64 snap_id, uint32 *blocks)
{
	disk_overlay *d = index < (int)regs.size() ? regs[index].opened : NULL;
	if (!d || d->delta_fd < 0) return false;
	if (blocks) *blocks = d->delta_blocks;
	return d->write_layer(fd, snap_id);
}

// --snapshot-in-place: stamp every delta with the snapshot's id, durably,
// before the snapshot file exists. The Mac exits right after; any later
// write or open clears the stamp again.
bool overlay_stamp_deltas(uint64 snap_id)
{
	for (size_t i = 0; i < regs.size(); i++) {
		disk_overlay *d = regs[i].opened;
		if (!d) continue;
		if (d->delta_fd < 0 || fdatasync(d->delta_fd) < 0 || !d->write_header(snap_id, d->frozen_id) ||
		    fdatasync(d->delta_fd) < 0)
			return false;
		d->stamped = true;
	}
	return true;
}

// Make the new installation delta independent of its temporary Finder
// layer. The base and layer have already been verified. Publish the bits
// only after copying all changed sectors, before the first guest instruction.
bool overlay_seed_install(void)
{
	if (regs.size() != 1) return false;
	disk_overlay *d = regs[0].opened;
	if (!d || d->layer_fd < 0 || d->delta_fd < 0 || d->delta_blocks || d->ro) return false;
	if (!d->copy_runs(d->layer_fd, d->delta_fd, d->layer_bitmap)) return false;
	if (fdatasync(d->delta_fd) < 0 ||
	    !pwrite_full(d->delta_fd, d->layer_bitmap, d->bitmap_len, 4096) ||
	    fdatasync(d->delta_fd) < 0) return false;
	memcpy(d->bitmap, d->layer_bitmap, d->bitmap_len);
	d->delta_blocks = d->layer_blocks;
	printf("macbox: seeded installer disk with %u snapshot blocks\n", d->delta_blocks);
	return true;
}

bool overlay_sync_bases(void)
{
	bool ok = true;
	for (size_t i = 0; i < regs.size(); i++) {
		disk_overlay *d = regs[i].opened;
		if (!d) continue;
		if (d->base_rw && fdatasync(d->base_fd) < 0 && errno != EINVAL) ok = false;
		if (d->delta_fd >= 0 && fdatasync(d->delta_fd) < 0) ok = false;
	}
	return ok;
}

bool overlay_switch_to_delta(const char *prefix, uint64 snap_id)
{
	for (size_t i = 0; i < regs.size(); i++) {
		disk_overlay *d = regs[i].opened;
		if (!d || d->delta_fd >= 0) continue;
		char p[1024];
		if (i == 0) snprintf(p, sizeof p, "%s", prefix);
		else snprintf(p, sizeof p, "%s.%d", prefix, (int)i);
		// a new file in the snapshot directory, never one that is there
		// already (snapshot_open_private; take_snapshot checked the names)
		if (!d->open_delta(p, snap_id, true, true))
			return false;
		// The base is frozen from now on: let clones read it
		flock(d->base_fd, LOCK_SH | LOCK_NB);
	}
	return true;
}

// Save: write the identity of disk index's base. Check: compare.
bool overlay_check_base(int index, const SnapBuf *save_c, SnapReader *check)
{
	SnapBuf *save = (SnapBuf *)save_c;
	disk_overlay *d = index < (int)regs.size() ? regs[index].opened : NULL;
	base_ident id;
	memset(&id, 0, sizeof id);
	if (d && d->frozen_id_valid)
		id = d->frozen_id;
	else if (d && !d->ident(id)) {
		snapshot_refusal = "cannot read a disk base";
		return false;
	}
	if (save) {
		// 1: an overlay disk; 2: one whose delta becomes the snapshot's
		// layer; 3: one whose delta stays the snapshot's disk (in place)
		save->u8(d == NULL ? 0 : d->delta_fd < 0 ? 1 : snapshot_in_place() ? 3 : 2);
		save->str(d ? d->path.c_str() : "");
		save->put(&id, sizeof id);
		return true;
	}
	uint8 had = check->u8();
	std::string path = check->str();
	base_ident want;
	check->get(&want, sizeof want);
	if (check->bad) return false;
	if (!had) return true;	// not an overlay disk at save time (cannot happen with --snapshot-save)
	if (!d) {
		fprintf(stderr, "macbox: restore: disk %d (%s) is not opened through an overlay\n", index, path.c_str());
		return false;
	}
	if ((had == 3) != restoring_in_place || (had == 3 && d->delta_fd < 0)) {
		fprintf(stderr, "macbox: restore: disk %d (%s): the snapshot %s in place, and this restore %s\n", index, path.c_str(),
		        had == 3 ? "was taken" : "was not taken", restoring_in_place ? "is" : "is not");
		return false;
	}
	if ((had == 2) != (d->layer_fd >= 0)) {
		fprintf(stderr, "macbox: restore: disk %d (%s): the snapshot %s a layer file, and there %s\n", index, path.c_str(),
		        had == 2 ? "needs" : "has no", d->layer_fd >= 0 ? "is one" : "is none");
		return false;
	}
	if (want.size != id.size || want.crc_head != id.crc_head || want.crc_tail != id.crc_tail ||
	    want.crc_sample != id.crc_sample || want.is_file != id.is_file || (want.is_file && want.mtime_ns != id.mtime_ns)) {
		fprintf(stderr, "macbox: restore: disk %d base %s differs from the snapshot's (%s): size %llu/%llu crc %08x/%08x %08x/%08x %08x/%08x mtime %llu/%llu\n",
		        index, d->path.c_str(), path.c_str(), (unsigned long long)id.size, (unsigned long long)want.size,
		        id.crc_head, want.crc_head, id.crc_tail, want.crc_tail, id.crc_sample, want.crc_sample,
		        (unsigned long long)id.mtime_ns, (unsigned long long)want.mtime_ns);
		return false;
	}
	return true;
}

// --overlay-info DELTA: print a delta's header and how many blocks it holds
void overlay_info(const char *dpath)
{
	int fd = open(dpath, O_RDONLY | O_NOFOLLOW);
	if (fd < 0) { printf("%s: %s\n", dpath, strerror(errno)); return; }
	delta_header h;
	if (!pread_full(fd, &h, sizeof h, 0) || memcmp(h.magic, DELTA_MAGIC, 8)) { printf("%s: not a delta\n", dpath); close(fd); return; }
	uint32 bl = (h.nblocks + 7) / 8, n = 0;
	uint8 *bm = (uint8 *)calloc(1, bl + 1);
	if (!bm) { close(fd); return; }
	pread_full(fd, bm, bl, h.bitmap_off);
	uint32 first = 0xffffffff, last = 0;
	for (uint32 b = 0; b < h.nblocks; b++)
		if (bm[b >> 3] & (0x80 >> (b & 7))) { n++; if (first == 0xffffffff) first = b; last = b; }
	struct stat st;
	fstat(fd, &st);
	printf("%s: delta v%u, %u blocks of %u bytes, %u in delta (%u KB; first %d last %d), snapshot %016llx, "
	       "base size %llu crc %08x/%08x, file %lld bytes, %lld KB allocated\n",
	       dpath, h.version, h.nblocks, h.block_size, n, n / 2, n ? (int)first : -1, n ? (int)last : -1,
	       (unsigned long long)h.snap_id, (unsigned long long)h.base.size, h.base.crc_head, h.base.crc_tail,
	       (long long)st.st_size, (long long)st.st_blocks / 2);
	free(bm);
	close(fd);
}


// --overlay-copy SRC DST: copy a delta to a new file, keeping it sparse
// (BusyBox cp writes every hole; a delta covers the whole disk). The copy
// carries no snapshot stamp. Run as the delta's owner: neither path is
// followed through a symbolic link and DST must not exist. Exit status.
int overlay_copy(const char *src, const char *dst)
{
	int in = open(src, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (in < 0) { fprintf(stderr, "macbox: overlay copy: %s: %s\n", src, strerror(errno)); return 1; }
	struct stat st;
	delta_header h;
	uint32 crc = 0;
	bool ok = fstat(in, &st) == 0 && S_ISREG(st.st_mode) && pread_full(in, &h, sizeof h, 0);
	if (ok) { crc = h.crc; h.crc = 0; }
	if (!ok || memcmp(h.magic, DELTA_MAGIC, 8) || h.version != DELTA_VERSION || crc != snapshot_crc32(0, &h, sizeof h) ||
	    h.block_size != BS || h.bitmap_off != 4096 || h.data_off < 4096 + ((uint64)h.nblocks + 7) / 8 ||
	    (loff_t)h.data_off + (loff_t)h.nblocks * BS > st.st_size) {
		fprintf(stderr, "macbox: overlay copy: %s is not a delta\n", src);
		close(in);
		return 1;
	}
	int out = open(dst, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (out < 0) { fprintf(stderr, "macbox: overlay copy: %s: %s\n", dst, strerror(errno)); close(in); return 1; }
	disk_overlay d;			// (only its geometry, for copy_runs)
	d.index = -1;
	d.nblocks = h.nblocks;
	d.bitmap_len = (h.nblocks + 7) / 8;
	d.data_off = h.data_off;
	uint8 *bm = (uint8 *)calloc(1, d.bitmap_len + 1);
	uint32 n = 0;
	h.snap_id = 0;
	h.crc = snapshot_crc32(0, &h, sizeof h);
	ok = bm && pread_full(in, bm, d.bitmap_len, 4096) && ftruncate64(out, st.st_size) == 0 &&
	     pwrite_full(out, &h, sizeof h, 0) && d.copy_runs(in, out, bm) &&
	     pwrite_full(out, bm, d.bitmap_len, 4096) && fdatasync(out) == 0;
	for (uint32 i = 0; ok && i < d.bitmap_len; i++) n += __builtin_popcount(bm[i]);
	free(bm);
	close(in);
	if (close(out) < 0) ok = false;
	if (!ok) {
		fprintf(stderr, "macbox: overlay copy to %s failed: %s\n", dst, strerror(errno));
		unlink(dst);
		return 1;
	}
	printf("macbox: overlay copy: %u blocks (%u KB) from %s to %s\n", n, n / 2, src, dst);
	return 0;
}

// Identity of a medium: size, mtime (files), CRC32 of the first and last
// 64 KB and of 32 blocks of 4 KB spread evenly over it (256 KB read in all).
// A full hash of the medium would catch every change but is too slow for
// every start (docs/snapshots.md section 5: measured).
bool overlay_ident_fd(int fd, loff_t start, loff_t size, base_ident &id)
{
	memset(&id, 0, sizeof id);
	id.size = size;
	struct stat st;
	if (fstat(fd, &st) < 0) return false;
	id.is_file = S_ISREG(st.st_mode);
	if (id.is_file)
		id.mtime_ns = (uint64)st.st_mtim.tv_sec * 1000000000ULL + st.st_mtim.tv_nsec;
	const size_t W = 65536;
	uint8 *buf = (uint8 *)malloc(W);
	if (!buf) return false;
	size_t n = size < (loff_t)W ? (size_t)size : W;
	bool ok = pread_full(fd, buf, n, start);
	if (ok) id.crc_head = snapshot_crc32(0, buf, n);
	// The first and last samples fall within the two 64 KiB reads.
	// Reuse those bytes while preserving every sample and its CRC order.
	uint32 crc = 0;
	if (ok && size >= 4096) {
		const loff_t step = (size - 4096) / 31;
		const loff_t tail = size - n;
		loff_t window = 0;
		size_t bytes = n;
		for (int i = 0; i < 32; i++) {
			loff_t off = step * i & ~(loff_t)511;
			if (off + 4096 > window + (loff_t)bytes) {
				window = off >= tail ? tail : off;
				bytes = window == tail ? n : 4096;
				ok = pread_full(fd, buf, bytes, start + window);
				if (!ok) break;
			}
			crc = snapshot_crc32(crc, buf + (off - window), 4096);
		}
		if (ok && window != tail)
			ok = pread_full(fd, buf, n, start + tail);
	}
	if (ok) id.crc_tail = snapshot_crc32(0, buf, n);
	id.crc_sample = crc;
	free(buf);
	return ok;
}
