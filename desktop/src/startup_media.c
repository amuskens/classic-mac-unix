/* Macintosh ROM startup. Device numbers are SCSI targets, never sdX order
 * or partition numbers. No writes to the partition map or System Folder. */
#include "startup_media.h"
#include "finder_mac.h"
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* A bare HFS MacBox image lacks the SCSI driver needed by the physical
 * ROM. Require a 512-byte driver descriptor and matching map entry. */
int startup_map(int fd, uint64_t bytes, StartupSlice parts[STARTUP_PARTS])
{
	Byte dd[512], p[512];
	if (pread(fd, dd, 512, 0) != 512 || be16(dd) != 0x4552 || be16(dd+2) != 512)
		return 0;
	unsigned drivers = be16(dd+16), blocks = be32(dd+4);
	if (!drivers || drivers > (512-18)/8 || !blocks || blocks > bytes/512) return 0;
	unsigned count = 1, driver = 0;
	StartupSlice used[STARTUP_PARTS];
	memset(parts, 0, STARTUP_PARTS * sizeof *parts);
	for (unsigned i = 1; i <= count; i++) {
		if (pread(fd, p, 512, i*512) != 512 || be16(p) != 0x504d) return 0;
		if (i == 1) count = be32(p+4);
		if (!count || count > STARTUP_PARTS || count >= blocks || count != be32(p+4))
			return 0;
		unsigned start = be32(p+8), n = be32(p+12);
		if (!start || start >= blocks || !n || n > blocks - start) return 0;
		if (i == 1 && (memcmp(p+48, "Apple_partition_map", 20) ||
		               start != 1 || n < count)) return 0;
		for (unsigned j = 0; j < i-1; j++)
			if (start < used[j].start + used[j].sectors && used[j].start < start + n)
				return 0;
		used[i-1] = (StartupSlice){start, n};
		int hfs = !memcmp(p+48, "Apple_HFS", 10);
		if (!hfs && memcmp(p+48, "Apple_Driver43", 15) && memcmp(p+48, "Apple_Driver", 13))
			continue;
		if (hfs) {
			parts[i-1] = (StartupSlice){start, n};
			continue;
		}
		for (unsigned j = 0; j < drivers; j++) {
			const Byte *d = dd+18+j*8;
			if (be32(d) == start && be16(d+4) && be16(d+4) <= n && be16(d+6) == 1)
				driver = 1;
		}
	}
	return driver ? count : 0;
}

enum { PRAM_SIZE = 256, STARTUP = 0x78 };
static int read_pram(int fd, Byte *p)
{
	return lseek(fd, 0, SEEK_SET) == 0 && read(fd, p, PRAM_SIZE) == PRAM_SIZE;
}

static int set_record(int fd, const Byte *desired)
{
	Byte check[PRAM_SIZE];
	return lseek(fd, STARTUP, SEEK_SET) == STARTUP &&
	       write(fd, desired + STARTUP, 4) == 4 &&
	       read_pram(fd, check) && !memcmp(check, desired, PRAM_SIZE);
}

int startup_pram(int fd, StartupList *list, const StartupTarget *target, const Byte expected[4])
{
	Byte old[PRAM_SIZE], next[PRAM_SIZE];
	if (fd < 0 || lseek(fd, 0, SEEK_END) != PRAM_SIZE || !read_pram(fd, old)) return NO_PRAM;
	if (memcmp(old+12, "NuMc", 4)) return BAD_PRAM;
	const Byte *record = old + STARTUP;
	if (target) {
		/* The caller already re-scanned the bus. Bind the confirmation
		 * to both the disk shown and the previously read startup record. */
		if (list->count < 1 || list->count > 7) return CHANGED_DISK;
		int i = 0;
		while (i < list->count && memcmp(target, &list->targets[i], sizeof *target)) i++;
		if (i == list->count || target->id < 0 || target->id > 6 ||
		    !expected || memcmp(record, expected, 4)) return CHANGED_DISK;
		memcpy(next, old, sizeof next);
		/* Classic SCSI driver refNum = -(33 + target), big-endian.
		 * Use the Quadra ROM's default partition marker (0xffff). */
		memset(next+STARTUP, 0xff, 3);
		next[STARTUP+3] = 0xdf - target->id;
		if (memcmp(record, next+STARTUP, 4) && !set_record(fd, next))
			return set_record(fd, old) ? SAVE_FAILED : VERIFY_FAILED;
		record = next + STARTUP;
	}
	memcpy(list->record, record, 4);
	int id = 0xffdf - (int)be16(record+2);
	list->current = (be16(record) == 0xffff || !be16(record)) && id >= 0 && id <= 6 ? id : -1;
	return OK_DISK;
}

/* SCSI host numbers follow probe order. A Duo Dock or MiniDock registers
 * its bus, mac_scsi.1, before the built-in mac_scsi.0, so on a docked Duo
 * the built-in bus is host1. Find each bus by its platform device name. */
enum { BUS_OTHER, BUS_BUILTIN, BUS_DOCK };
static int bus_kind(const char *resolved, int host)
{
	static const char *const builtin[] = {"mac_esp.0", "mac_scsi.0"};
	char want[48];
	for (unsigned i = 0; i < 2; i++) {
		snprintf(want, sizeof want, "/platform/%s/host%d/", builtin[i], host);
		if (strstr(resolved, want)) return BUS_BUILTIN;
	}
	snprintf(want, sizeof want, "/platform/mac_scsi.1/host%d/", host);
	return strstr(resolved, want) ? BUS_DOCK : BUS_OTHER;
}

/* Returns the host number of the one built-in bus, or -1 when there is
 * none or any bus other than a Duo dock's is present. *dock gets the dock
 * bus's host number, or -1. */
int startup_bus(const char *sysfs, int *dock)
{
	char path[PATH_MAX];
	snprintf(path, sizeof path, "%s/class/scsi_host", sysfs);
	*dock = -1;
	DIR *dir = opendir(path);
	if (!dir) return -1;
	int host = -1, bad = 0;
	struct dirent *e;
	while ((e = readdir(dir))) {
		int n;
		char tail;
		if (sscanf(e->d_name, "host%d%c", &n, &tail) != 1 || n < 0) continue;
		snprintf(path, sizeof path, "%s/class/scsi_host/%s", sysfs, e->d_name);
		char *resolved = realpath(path, NULL);
		int kind = resolved ? bus_kind(resolved, n) : BUS_OTHER;
		free(resolved);
		if (kind == BUS_BUILTIN && host < 0) host = n;
		else if (kind == BUS_DOCK && *dock < 0) *dock = n;
		else bad = 1;
	}
	closedir(dir);
	return bad ? -1 : host;
}

/* The SCSI target of sdX if it is channel zero, LUN zero on the given
 * built-in or dock host, else -1. */
int startup_scsi_id(const char *sysfs, char drive, int host)
{
	char path[PATH_MAX];
	snprintf(path, sizeof path, "%s/block/sd%c/device", sysfs, drive);
	int h, id, lun;
	char tail;
	char *resolved = realpath(path, NULL);
	if (!resolved) return -1;
	const char *address = strrchr(resolved, '/');
	if (host < 0 || bus_kind(resolved, host) == BUS_OTHER || !address ||
	    sscanf(address, "/%d:0:%d:%d%c", &h, &id, &lun, &tail) != 3 || h != host || lun)
		id = -1;
	free(resolved);
	return id >= 0 && id <= 6 ? id : -1;
}

/* Fills drives[id] with the drive letter of each built-in target and
 * returns the built-in host number, or -1 for NO_BUS. PRAM names a target
 * by SCSI ID alone, so an ID that a disk on a Duo dock's bus also uses is
 * left out. Linux assigns drive letters in probe order. */
int startup_drives(const char *sysfs, char drives[7])
{
	int dock, host = startup_bus(sysfs, &dock);
	char docked[7] = {0};
	memset(drives, 0, 7);
	if (host < 0) return -1;
	for (char drive = 'a'; drive <= 'z'; drive++) {
		int id = startup_scsi_id(sysfs, drive, host);
		if (id >= 0) {
			if (drives[id]) return -1;
			drives[id] = drive;
		} else if ((id = startup_scsi_id(sysfs, drive, dock)) >= 0) docked[id] = 1;
	}
	for (int id = 0; id < 7; id++)
		if (docked[id]) drives[id] = 0;
	return host;
}
