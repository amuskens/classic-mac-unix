/* Classic Resource Manager files. Decode only metadata and display data. Never load
 * 68k code, including custom resource decompressors, into Finder. */
#define _GNU_SOURCE
#include "finder.h"
#include "finder_mac.h"
#include "gfx.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
	const MacFork *fork;
	int fd;
	uint32_t size, data, bytes;
	Byte *map;
	unsigned len, types;
} Resources;

static int read_bytes(Resources *r, unsigned off, void *buf, unsigned n)
{
	if (off > r->size || n > r->size - off)
		return -1;
	if (r->fork)
		return mac_read(r->fork, off, buf, n);
	return pread(r->fd, buf, n, off) == n ? 0 : -1;
}

/* Return the number of resources, or zero for a missing/malformed map. */
static int load_map(Resources *r)
{
	Byte b[16];
	if (read_bytes(r, 0, b, 16))
		return 0;
	r->data = be32(b);
	r->bytes = be32(b + 8);
	unsigned pos = be32(b + 4), size = be32(b + 12);
	if (r->data > r->size || r->bytes > r->size - r->data || size < 30 || size > 65536)
		return 0;
	r->map = malloc(size);
	if (!r->map || read_bytes(r, pos, r->map, size))
		return 0;
	unsigned t = be16(r->map + 24);
	if (t < 28 || t > size - 2)
		return 0;
	unsigned types = be16(r->map + t) + 1;
	if (types > (size - t - 2) / 8)
		return 0;
	unsigned count = 0;
	for (unsigned i = 0; i < types; i++) {
		Byte *p = r->map + t + 2 + 8 * i;
		unsigned n = be16(p + 4) + 1, ref = be16(p + 6);
		if (ref > size - t || n > (size - t - ref) / 12 || count + n > 8192)
			return 0;
		count += n;
	}
	r->len = t;
	r->types = types;
	return count;
}

/* Boot checks need both forks to contain readable, populated maps.
 * The Mac itself checks version and hardware compatibility. */
int mac_boot_resources(const MacFork *fork)
{
	Resources r = {.fork = fork, .size = fork->size, .fd = -1};
	Byte end;
	int ok = load_map(&r) && r.bytes >= 4 && !mac_read(fork, fork->size - 1, &end, 1);
	free(r.map);
	return ok;
}

static int fetch(Resources *r, const char *type, int id, Byte *out, unsigned cap)
{
	Byte *base = r->map + r->len;
	for (unsigned i = 0; i < r->types; i++) {
		Byte *p = base + 2 + i * 8;
		if (memcmp(type, p, 4))
			continue;
		for (unsigned j = 0; j <= be16(p + 4); j++) {
			Byte *ref = base + be16(p + 6) + 12 * j;
			if (id != 65536 && (int16_t)be16(ref) != id)
				continue;
			unsigned pos = be32(ref + 4) & 0xffffff;
			Byte len[4];
			if (pos > r->bytes || r->bytes - pos < 4 || read_bytes(r, r->data + pos, len, 4))
				return 0;
			unsigned n = be32(len);
			if (n > cap || n > r->bytes - pos - 4 || read_bytes(r, r->data + pos + 4, out, n))
				return 0;
			if ((ref[4] & 1) && n >= 4 && be32(out) == 0xa89f6572)
				return 0;
			return n;
		}
	}
	return 0;
}
/* BNDL maps local IDs to actual resource IDs. FREF supplies a document
 * type and its local icon number, which need not equal the FREF ID. */
static int icon_id(Resources *r, const char *type)
{
	Byte b[4096], fr[264];
	int n = fetch(r, "BNDL", 65536, b, sizeof b);
	if (n < 8)
		return !memcmp(type, "APPL", 4) ? 128 : 65536;
	int local = 65536, icons = 0, num = 0, at = 8;
	for (unsigned k = 0; k <= be16(b + 6); k++) {
		if (n - at < 6)
			return 65536;
		int m = be16(b + at + 4) + 1;
		if (m > (n - at - 6) / 4)
			return 65536;
		if (!memcmp(b + at, "ICN#", 4)) {
			icons = at + 6;
			num = m;
		}
		if (!memcmp(b + at, "FREF", 4))
			for (int j = 0; j < m; j++) {
				int id = (int16_t)be16(b + at + 8 + 4 * j);
				if (fetch(r, "FREF", id, fr, sizeof fr) >= 6 && !memcmp(fr, type, 4)) {
					local = be16(fr + 4);
					break;
				}
			}
		at += 6 + 4 * m;
	}
	for (int j = 0; j < num; j++)
		if (be16(b + icons + j * 4) == local)
			return (int16_t)be16(b + icons + j * 4 + 2);
	return 65536;
}
static int bit(Byte *b, int k) { return !!(b[k / 8] & (128 >> (k % 8))); }
static int decode(Resources *r, int id, int small, Byte *pixels, Byte *mask)
{
	Byte b[256];
	int n = small ? 256 : 1024;
	if (fetch(r, small ? "ics#" : "ICN#", id, b, sizeof b) != n / 4)
		return 0;
	memcpy(mask, b + n / 8, n / 8);
	/* Use the artist's one-bit artwork and mask on compact Macs. */
	if (gfx_screen_bits > 1) {
		static const Byte clut[] = {0, 12, 30, 180, 182, 183, 185, 210,
					    198, 168, 96, 132, 242, 245, 249, 255};
		Byte four[512];
		if (gfx_screen_bits > 4 && fetch(r, small ? "ics8" : "icl8", id, pixels, n) == n)
			return 1;
		if (fetch(r, small ? "ics4" : "icl4", id, four, sizeof four) == n / 2) {
			for (int k = 0; k < n; k++)
				pixels[k] = clut[(four[k / 2] >> (k % 2 ? 0 : 4)) & 15];
			return 1;
		}
		if (gfx_screen_bits <= 4 && fetch(r, small ? "ics8" : "icl8", id, pixels, n) == n)
			return 1;
	}
	for (int k = 0; k < n; k++)
		pixels[k] = bit(b, k) ? 255 : 0;
	return 1;
}
static struct MacIcon *family(Resources *r, int id)
{
	if (id == 65536)
		return NULL;
	struct MacIcon *ic = calloc(1, sizeof *ic);
	if (!ic)
		return NULL;
	int large = decode(r, id, 0, ic->image, ic->mask), small = decode(r, id, 1, ic->small, ic->smask);
	if (!small && !large) {
		free(ic);
		return NULL;
	}
	if (!small || !large) {
		int w = small ? 32 : 16;
		for (int i = 0; i < w * w; i++) {
			int j = small ? (i / 64) * 16 + i % 32 / 2 : (i / 16) * 64 + i % 16 * 2;
			(small ? ic->image : ic->small)[i] = (small ? ic->small : ic->image)[j];
			if (bit(small ? ic->smask : ic->mask, j))
				(small ? ic->mask : ic->smask)[i / 8] |= 128 >> (i % 8);
		}
	}
	return ic;
}
/* Disk builds can supply a small resource fork even without a mounted
 * classic volume. Use the same masks and depth selection as the suitcase. */
struct MacIcon *mac_stock_icon(const char *path, int id)
{
	Resources r = {.fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK)};
	if (r.fd < 0) return NULL;
	struct MacIcon *ic = NULL;
	struct stat st;
	if (!fstat(r.fd, &st) && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= 8192) {
		r.size = st.st_size;
		if (load_map(&r)) ic = family(&r, id);
		free(r.map);
	}
	close(r.fd);
	return ic;
}

/* Read the supplied System suitcase once, sharing decoded families across
 * Finder windows. Missing resources leave the native drawing path intact. */
static dev_t profile_device;
static int have_profile_device;
void mac_system_icons(const int *ids, struct MacIcon **icons, size_t count)
{
	struct stat st;
	have_profile_device = 0;
	if (lstat(MAC_VOLUME "/System Folder/System", &st) || !S_ISREG(st.st_mode) ||
	    !mac_volume(st.st_dev)) return;
	profile_device = st.st_dev;
	have_profile_device = 1;
	const MacFork *fork = mac_fork(st.st_ino);
	if (!fork) return;
	Resources r = {.fork = fork, .size = fork->size, .fd = -1};
	if (load_map(&r))
		for (size_t j = 0; j < count; j++) icons[j] = family(&r, ids[j]);
	free(r.map);
}

/* System 7.1+: Finder writes separate overrides for the preferred (0)
 * and minimum (1) partition. The original pair lives in SIZE -1.
 * Each record starts with two flag bytes, followed by two byte counts. */
static void partition(Resources *r, MacInfo *m)
{
	Byte b[10];
	uint32_t preferred = 0, minimum = 0;
	if (fetch(r, "SIZE", -1, b, sizeof b) == sizeof b) {
		preferred = be32(b + 2);
		minimum = be32(b + 6);
	}
	if (fetch(r, "SIZE", 0, b, sizeof b) == sizeof b && be32(b + 2))
		preferred = be32(b + 2);
	if (fetch(r, "SIZE", 1, b, sizeof b) == sizeof b && be32(b + 6))
		minimum = be32(b + 6);
	if (!preferred || !minimum || preferred < minimum || preferred > INT32_MAX)
		return;
	m->preferred = preferred;
	m->minimum = minimum;
}

static void unpack(Resources *r, MacInfo *m, int custom, int owner)
{
	int count = load_map(r);
	if (count) {
		if (!owner) {
			m->resources = count;
			if (!memcmp(m->type, "APPL", 4))
				partition(r, m);
			Byte vers[512];
			int n = fetch(r, "vers", 1, vers, sizeof vers);
			if (n > 6 && vers[6] <= n - 7 && vers[6] < sizeof m->version)
				memcpy(m->version, vers + 7, vers[6]);
		}
		if (custom)
			m->icon = family(r, -16455);
		/* System 7 application aliases can carry their own icon or
		 * borrow the application icon from the target creator. */
		int accessory = !memcmp(m->type, "dfil", 4) || !memcmp(m->type, "cdev", 4);
		int alias = !memcmp(m->type, "adrp", 4);
		if (!m->icon && alias && !owner)
			m->icon = family(r, -16496);
		if (!m->icon && (owner || !memcmp(m->type, "APPL", 4) || accessory))
			m->icon = family(r, icon_id(r, owner && alias ? "APPL" : m->type));
		if (!m->icon && !owner)
			m->icon = family(r, 128);
		if (!m->icon && !owner && accessory) {
			/* Older desk accessories often use a negative driver ID. */
			Byte *base = r->map + r->len;
			for (unsigned i = 0; i < r->types && !m->icon; i++) {
				Byte *p = base + 2 + i * 8;
				if (!memcmp(p, "ics#", 4) || !memcmp(p, "ICN#", 4))
					m->icon = family(r, (int16_t)be16(base + be16(p + 6)));
			}
		}
	}
	free(r->map);
}
static int side(const char *path, const char *part)
{
	char file[FIND_PATH];
	const char *name = strrchr(path, '/');
	if (!name || snprintf(file, sizeof file, "%.*s/%s", (int)(name - path), path, part) >= sizeof file)
		return -1;
	int dir = open(file, O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (dir < 0)
		return -1;
	int fd = openat(dir, name + 1, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	close(dir);
	struct stat st;
	if (fd >= 0 && (fstat(fd, &st) || !S_ISREG(st.st_mode))) {
		close(fd);
		return -1;
	}
	return fd;
}
void mac_info(const char *path, const struct stat *st, MacInfo *m)
{
	Byte fi[32] = {0};
	Resources r = {.fd = -1};
	int folder = S_ISDIR(st->st_mode);
	char child[FIND_PATH];
	struct stat icon;
	if (folder) {
		if (find_join(child, path, "Icon\r") || lstat(child, &icon))
			return;
		path = child;
		st = &icon;
	}
	if (!S_ISREG(st->st_mode))
		return;
	if (mac_volume(st->st_dev))
		r.fork = mac_fork(st->st_ino);
	else if (have_profile_device && !strncmp(path, "/etc/macbox/apps/", 17) && mac_volume(profile_device)) {
		/* External HFS catalogs can contain unrelated versions of the
		 * same programs. Only borrow profile art from the demo disk. */
		if (!strcmp(path + 17, "Photoshop")) r.fork = mac_application("8BIM");
		else if (!strcmp(path + 17, "SimpleText")) r.fork = mac_application("ttxt");
	}
	if (r.fork) {
		memcpy(fi, r.fork->info, 32);
		r.size = r.fork->size;
	} else {
		int fd = side(path, ".finf");
		if (fd >= 0) {
			if (read(fd, fi, 32) < 16)
				memset(fi, 0, 32);
			close(fd);
		}
		r.fd = side(path, ".rsrc");
		if (r.fd >= 0) {
			struct stat rs;
			if (!fstat(r.fd, &rs) && rs.st_size <= INT32_MAX)
				r.size = rs.st_size;
		}
	}
	unsigned flags = be16(fi + 8);
	if (!folder) {
		memcpy(m->type, fi, 4);
		memcpy(m->creator, fi + 4, 4);
		m->invisible = !!(flags & 0x4000);
		m->size = r.size;
	}
	if (r.size)
		unpack(&r, m, folder || (flags & 0x400), 0);
	if (r.fd >= 0)
		close(r.fd);
	if (!folder && !m->icon && m->creator[0] && memcmp(m->type, "APPL", 4)) {
		const MacFork *app = mac_application(m->creator);
		if (app) {
			Resources other = {.fork = app, .size = app->size};
			unpack(&other, m, 0, 1);
		}
	}
}

/* Run as the session user. Only a pair of integer MiB counts crosses
 * into the privileged launchers. Never follow a user path as root. */
int mac_app_size(const char *path)
{
	if (!getuid())
		return 1;
	struct stat st;
	MacInfo m = {0};
	if (!strncmp(path, "/etc/macbox/apps/", 17)) {
		/* The Finder demo exposes an immutable copy of the source volume.
		 * Match by creator because startup applications may be renamed. */
		char line[128], creator[5] = {0};
		FILE *fp = fopen(path, "r");
		if (fp) {
			while (fgets(line, sizeof line, fp))
				if (sscanf(line, "#@creator %4s", creator) == 1) break;
			fclose(fp);
		}
		if (strlen(creator) == 4 && !stat(MAC_VOLUME, &st) && !mac_index("/dev/sdc", st.st_dev)) {
			const MacFork *app = mac_application(creator);
			if (app) {
				Resources r = {.fork = app, .size = app->size};
				if (load_map(&r)) partition(&r, &m);
				free(r.map);
			}
		}
	} else if (!lstat(path, &st) && S_ISREG(st.st_mode)) {
		mac_index_scsi(path, st.st_dev);
		mac_info(path, &st, &m);
		free(m.icon);
	}
	printf("%u:%u\n", (m.preferred + 1048575u) >> 20, (m.minimum + 1048575u) >> 20);
	return 0;
}

/* Build a small, ordinary resource fork for a launcher. Keep the original
 * monochrome masks and color variants, not a screen-depth-specific bitmap.
 * The application code and unrelated resources stay on the private disk. */
static void store16(Byte *p, unsigned n) { p[0] = n >> 8; p[1] = n; }
static void store32(Byte *p, unsigned n) { store16(p, n >> 16); store16(p+2, n); }

int mac_launcher_resources(const MacFork *f, int fd)
{
	Resources r = {.fork = f, .fd = -1, .size = f->size};
	static const char types[][5] = {"ICN#", "icl4", "icl8", "ics#", "ics4", "ics8", "vers", "SIZE"};
	Byte data[8192] = {0};
	unsigned offsets[8], indices[8], count = 0, pos = 256;
	int rc = -1;
	if (!load_map(&r)) goto done;
	int ids[] = {-16455, icon_id(&r, "APPL"), 128};
	int id = 65536;
	for (unsigned j = (be16(f->info + 8) & 0x400) ? 0 : 1; j < 3; j++) {
		Byte mask[256];
		if (ids[j] != 65536 &&
		    (fetch(&r, "ICN#", ids[j], mask, sizeof mask) == 256 ||
		     fetch(&r, "ics#", ids[j], mask, sizeof mask) == 64)) {
			id = ids[j];
			break;
		}
	}
	if (id == 65536) goto done;
	for (unsigned i = 0; i < 8; i++) {
		int source = i < 6 ? id : i == 6 ? 1 : -1;
		unsigned n = fetch(&r, types[i], source, data + pos + 4, i < 6 ? 1024 : 512);
		static const unsigned lengths[] = {256, 512, 1024, 64, 128, 256};
		if (!n || (i < 6 && n != lengths[i])) continue;
		indices[count] = i;
		offsets[count++] = pos - 256;
		store32(data + pos, n);
		pos += 4 + n;
	}
	Byte *map = data + pos, *list = map + 28;
	unsigned size = 30 + 20 * count;
	/* A skipped compressed resource can leave bytes in the scratch area. */
	memset(map, 0, size);
	store32(data, 256);
	store32(data+4, pos);
	store32(data+8, pos - 256);
	store32(data+12, size);
	memcpy(map, data, 16);
	store16(map + 24, 28);
	store16(map + 26, size);
	store16(list, count - 1);
	for (unsigned j = 0; j < count; j++) {
		unsigned i = indices[j], off = 2 + count * 8 + j * 12;
		Byte *type = list + 2 + j * 8;
		memcpy(type, types[i], 4);
		store16(type + 6, off);
		store16(list + off, i < 6 ? 128 : i == 6 ? 1 : 0xffff);
		store16(list + off + 2, 0xffff);
		store32(list + off + 4, offsets[j]);
	}
	rc = write(fd, data, pos + size) == pos + size ? 0 : -1;
done:
	free(r.map);
	return rc;
}
