// SPDX-License-Identifier: GPL-2.0-or-later
/* copland-slot: the disk side of copland-update (docs/wifi-update.md,
 * "Recommended design"). Root only.
 *
 *   copland-slot list             one line per disk on the built-in bus:
 *                                 ID DEV DRIVERS ROOTPART LABEL BOOTPART MACOSPART THIS
 *   copland-slot hide DEV         driver count in block 0 to zero (the slot mark)
 *   copland-slot show DEV COUNT   driver count back to COUNT
 *   copland-slot startup          the SCSI ID PRAM names, or "none"
 *   copland-slot startup ID       write PRAM to boot ID next
 *
 * A slot is a disk with an Apple partition map and an Apple_UNIX_SVR2
 * partition named "Copland-...". A hidden slot (driver count zero) is left
 * alone by the ROM and Mac OS, and Linux still sees its partitions. The
 * PRAM write is the Startup Disk panel's (desktop/src/startup_media.c):
 * the "NuMc" signature, a full read-back and a rollback. The disk it names
 * must be a shown slot or another disk with a driver and a Mac OS volume
 * whose MDB names a blessed folder. */
/* _GNU_SOURCE comes from tools/update/build.sh */
#include "startup_media.h"
#include "finder_mac.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

/* <linux/fs.h>, which the static musl build has no copy of */
#ifndef BLKFLSBUF
#define BLKFLSBUF _IO(0x12, 97)
#endif
#ifndef BLKGETSIZE64
#define BLKGETSIZE64 _IOR(0x12, 114, size_t)
#endif

static const char *sysfs = "/sys";

static void die(const char *msg, const char *arg)
{
	fprintf(stderr, "copland-slot: %s%s%s\n", msg, arg ? " " : "", arg ? arg : "");
	exit(1);
}

typedef struct {
	int root, boot, macos;            /* partition numbers, 0 if none */
	char label[33];
	unsigned drivers;
	uint32_t macos_start, macos_blocks;
} Slot;

/* Reads block 0 and the map. Returns 1 for an Apple partition map. */
static int read_slot(int fd, Slot *s)
{
	Byte b[512];
	memset(s, 0, sizeof *s);
	if (pread(fd, b, 512, 0) != 512 || be16(b) != 0x4552) return 0;
	s->drivers = be16(b + 16);
	unsigned count = 1;
	for (unsigned i = 1; i <= count && i < 256; i++) {
		if (pread(fd, b, 512, (off_t)i * 512) != 512 || be16(b) != 0x504d) return 0;
		if (i == 1) count = be32(b + 4);
		char name[33], type[33];
		memcpy(name, b + 16, 32); name[32] = 0;
		memcpy(type, b + 48, 32); type[32] = 0;
		if (!strcmp(type, "Apple_UNIX_SVR2") && !strncmp(name, "Copland-", 8) && !s->root) {
			s->root = (int)i;
			strcpy(s->label, name);
		} else if (!strcmp(type, "Apple_HFS") && !strncmp(name, "Linux Boot", 10) && !s->boot)
			s->boot = (int)i;
		else if (!strcmp(type, "Apple_HFS") && !strcmp(name, "MacOS") && !s->macos) {
			s->macos = (int)i;
			s->macos_start = be32(b + 8);
			s->macos_blocks = be32(b + 12);
		}
	}
	return 1;
}

/* The disk ("sda") that holds the mounted root, or "". */
static void root_disk(char out[16])
{
	struct stat st;
	char path[64], link[PATH_MAX];
	out[0] = 0;
	if (stat("/", &st)) return;
	snprintf(path, sizeof path, "%s/dev/block/%u:%u", sysfs, major(st.st_dev), minor(st.st_dev));
	ssize_t n = readlink(path, link, sizeof link - 1);
	if (n <= 0) return;
	link[n] = 0;
	char *last = strrchr(link, '/');
	if (!last) return;
	*last = 0;
	char *disk = strrchr(link, '/');
	if (disk && strlen(disk + 1) < 16 && !strncmp(disk + 1, "sd", 2)) strcpy(out, disk + 1);
}

static int mounted(const char *disk)
{
	FILE *f = fopen("/proc/mounts", "r");
	char dev[256];
	size_t n = strlen(disk);
	int hit = 0;
	if (!f) return 1;
	while (fscanf(f, "%255s %*[^\n]", dev) == 1)
		if (!strncmp(dev, "/dev/", 5) && !strncmp(dev + 5, disk, n)) hit = 1;
	fclose(f);
	/* a loop device over one of its partitions counts too */
	for (int i = 0; i < 16 && !hit; i++) {
		char path[96], back[128];
		snprintf(path, sizeof path, "%s/block/loop%d/loop/backing_file", sysfs, i);
		FILE *b = fopen(path, "r");
		if (!b) continue;
		if (fgets(back, sizeof back, b) && !strncmp(back, "/dev/", 5) && !strncmp(back + 5, disk, n))
			hit = 1;
		fclose(b);
	}
	return hit;
}

static int open_disk(const char *dev, int flags, char name[16])
{
	if (strncmp(dev, "/dev/sd", 7) || strlen(dev) != 8 || dev[7] < 'a' || dev[7] > 'z')
		die("not a whole SCSI disk:", dev);
	strcpy(name, dev + 5);
	int fd = open(dev, flags | O_CLOEXEC);
	if (fd < 0) die("cannot open", dev);
	return fd;
}

static int cmd_list(void)
{
	char drives[7], here[16];
	if (startup_drives(sysfs, drives) < 0) die("no single built-in SCSI bus", NULL);
	root_disk(here);
	for (int id = 0; id < 7; id++) {
		if (!drives[id]) continue;
		char dev[] = "/dev/sda", name[4] = "sda";
		dev[7] = name[2] = drives[id];
		int fd = open(dev, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
		Slot s;
		if (fd < 0 || !read_slot(fd, &s)) {
			if (fd >= 0) close(fd);
			printf("%d %s - - - - - %s\n", id, name, strcmp(name, here) ? "other" : "this");
			continue;
		}
		close(fd);
		printf("%d %s %u %d %s %d %d %s\n", id, name, s.drivers, s.root,
		       s.root ? s.label : "-", s.boot, s.macos, strcmp(name, here) ? "other" : "this");
	}
	return 0;
}

/* Writes the driver count in block 0 and reads it back from the disk. */
static void set_drivers(const char *dev, unsigned count, int hiding)
{
	char name[16], here[16];
	int fd = open_disk(dev, O_RDWR | O_EXCL, name);
	root_disk(here);
	if (!strcmp(name, here)) die("refusing to change the disk this system runs from:", dev);
	if (mounted(name)) die("a partition of this disk is mounted:", dev);
	Slot s;
	Byte b[512];
	if (!read_slot(fd, &s) || !s.root) die("not a Copland slot:", dev);
	if (pread(fd, b, 512, 0) != 512) die("cannot read block 0 of", dev);
	if (!hiding) {
		if (!count || count > (512 - 18) / 8) die("bad driver count", NULL);
		for (unsigned i = 0; i < count; i++)
			if (!be32(b + 18 + i * 8) || !be16(b + 18 + i * 8 + 4))
				die("block 0 has no driver entry for that count on", dev);
	}
	unsigned old = be16(b + 16);
	b[16] = (Byte)(count >> 8);
	b[17] = (Byte)count;
	if (old != count) {
		if (pwrite(fd, b, 512, 0) != 512 || fsync(fd)) die("cannot write block 0 of", dev);
	}
	ioctl(fd, BLKFLSBUF, 0);   /* the read-back comes from the disk, not the cache */
	Byte check[512];
	if (pread(fd, check, 512, 0) != 512 || memcmp(check, b, 512)) die("block 0 read back differs on", dev);
	close(fd);
	printf("%s: driver count %u (was %u)\n", dev, count, old);
}

/* A disk that PRAM may name: driver present (shown), and a Mac OS volume
 * whose MDB has a blessed System Folder. */
static int bootable(char drive)
{
	char dev[] = "/dev/sda";
	dev[7] = drive;
	int fd = open(dev, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
	if (fd < 0) return 0;
	uint64_t bytes = 0;
	StartupSlice parts[STARTUP_PARTS];
	int ok = !ioctl(fd, BLKGETSIZE64, &bytes) && startup_map(fd, bytes, parts) > 0;
	Slot s;
	if (ok && read_slot(fd, &s) && s.macos) {
		Byte mdb[512];
		ok = pread(fd, mdb, 512, (off_t)s.macos_start * 512 + 1024) == 512 &&
		     be16(mdb) == 0x4244 && be32(mdb + 92) >= 16;
	} else if (ok) {
		/* another disk: any HFS volume with a blessed folder */
		ok = 0;
		for (int i = 0; i < STARTUP_PARTS && !ok; i++) {
			if (!parts[i].sectors) continue;
			Byte mdb[512];
			ok = pread(fd, mdb, 512, (off_t)parts[i].start * 512 + 1024) == 512 &&
			     be16(mdb) == 0x4244 && be32(mdb + 92) >= 16;
		}
	}
	close(fd);
	return ok;
}

static int cmd_startup(int argc, char **argv)
{
	StartupList list;
	memset(&list, 0, sizeof list);
	if (argc == 0) {
		int fd = open("/dev/nvram", O_RDONLY | O_CLOEXEC);
		int st = startup_pram(fd, &list, NULL, NULL);
		if (fd >= 0) close(fd);
		if (st != OK_DISK) die(st == BAD_PRAM ? "PRAM has no valid signature" : "cannot read PRAM (/dev/nvram)", NULL);
		if (list.current < 0) printf("none %02x%02x%02x%02x\n", list.record[0], list.record[1], list.record[2], list.record[3]);
		else printf("%d\n", list.current);
		return 0;
	}
	char *end;
	long id = strtol(argv[0], &end, 10);
	if (*end || id < 0 || id > 6) die("SCSI ID 0 to 6:", argv[0]);
	char drives[7];
	if (startup_drives(sysfs, drives) < 0) die("no single built-in SCSI bus", NULL);
	if (!drives[id]) die("no disk at that SCSI ID:", argv[0]);
	if (!bootable(drives[id])) die("that disk is hidden, has no driver or no blessed Mac OS volume:", argv[0]);
	int fd = open("/dev/nvram", O_RDWR | O_EXCL | O_CLOEXEC | O_NOFOLLOW);
	int st = startup_pram(fd, &list, NULL, NULL);
	if (st != OK_DISK) die(st == BAD_PRAM ? "PRAM has no valid signature; nothing changed" : "cannot read PRAM (/dev/nvram)", NULL);
	Byte expected[4];
	memcpy(expected, list.record, 4);
	StartupTarget t = {.id = (int)id};
	list.count = 1;
	list.targets[0] = t;
	st = startup_pram(fd, &list, &t, expected);
	close(fd);
	if (st == SAVE_FAILED) die("PRAM write failed; the old setting was put back", NULL);
	if (st == VERIFY_FAILED) die("PRAM write failed and the old setting could not be put back", NULL);
	if (st != OK_DISK) die("PRAM changed meanwhile; nothing written", NULL);
	printf("startup disk: SCSI ID %ld\n", id);
	return 0;
}

int main(int argc, char **argv)
{
	const char *env = getenv("COPLAND_SLOT_SYSFS");     /* host tests only */
	if (env && *env) sysfs = env;
	if (argc < 2) {
		fprintf(stderr, "usage: copland-slot list | hide DEV | show DEV COUNT | startup [ID]\n");
		return 2;
	}
	if (!strcmp(argv[1], "list") && argc == 2) return cmd_list();
	if (!strcmp(argv[1], "hide") && argc == 3) { set_drivers(argv[2], 0, 1); return 0; }
	if (!strcmp(argv[1], "show") && argc == 4) {
		char *end;
		unsigned long n = strtoul(argv[3], &end, 10);
		if (*end || n == 0 || n > 61) die("bad driver count", argv[3]);
		set_drivers(argv[2], (unsigned)n, 0);
		return 0;
	}
	if (!strcmp(argv[1], "startup") && argc <= 3) return cmd_startup(argc - 2, argv + 2);
	fprintf(stderr, "usage: copland-slot list | hide DEV | show DEV COUNT | startup [ID]\n");
	return 2;
}
