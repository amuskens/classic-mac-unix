/* Macintosh ROM startup. Device numbers are SCSI targets, never sdX order
 * or partition numbers. No writes to the partition map or System Folder. */
#include "startup_media.h"
#include "finder_mac.h"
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
