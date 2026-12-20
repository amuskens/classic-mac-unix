/* Host tests of the Startup Disk media checks. Only anonymous files are used. */
#include "startup_media.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { \
	fprintf(stderr, "test_startup.c:%d: %s\n", __LINE__, #expr); exit(1); \
} } while (0)

typedef unsigned char Byte;
enum { SECTOR = 512, BLOCKS = 256, MAP = 5, BYTES = BLOCKS * SECTOR, RECORD = 0x78 };

static void put16(Byte *p, unsigned n)
{
	p[0] = n >> 8;
	p[1] = n;
}

static void put32(Byte *p, unsigned n)
{
	put16(p, n >> 16);
	put16(p + 2, n);
}

static void partition(Byte *p, const char *type, unsigned start, unsigned length)
{
	memset(p, 0, SECTOR);
	memcpy(p, "PM", 2);
	put32(p + 4, MAP);
	put32(p + 8, start);
	put32(p + 12, length);
	strcpy((char *)p + 48, type);
}

static void test_map(int fd)
{
	Byte header[MAP+1][SECTOR] = {{0}};
	Byte *dd = header[0];
	memcpy(dd, "ER", 2);
	put16(dd + 2, SECTOR);
	put32(dd + 4, BLOCKS);
	put16(dd + 16, 1);
	put32(dd + 18, 64);
	put16(dd + 22, 8);
	put16(dd + 24, 1);
	partition(header[1], "Apple_partition_map", 1, 63);
	partition(header[2], "Apple_Driver43", 64, 16);
	partition(header[3], "Apple_HFS", 80, 32);
	partition(header[4], "Linux_macbox", 112, 16);
	partition(header[5], "Apple_HFS", 128, 128);

	StartupSlice parts[STARTUP_PARTS];
	CHECK(ftruncate(fd, BYTES) == 0);
	CHECK(pwrite(fd, header, sizeof header, 0) == sizeof header);
	CHECK(startup_map(fd, BYTES, parts) == MAP);
	CHECK(!parts[0].sectors && !parts[1].sectors && !parts[3].sectors);
	CHECK(parts[2].start == 80 && parts[2].sectors == 32);
	CHECK(parts[4].start == 128 && parts[4].sectors == 128);
	CHECK(!startup_map(fd, BYTES - 1, parts));

	/* Replace one field of a known-good header per rejected case. */
	static const struct { unsigned sector, offset, width, value; } bad[] = {
		{0, 0, 2, 0x4244}, {0, 2, 2, 2048}, {0, 4, 4, 0}, {0, 4, 4, BLOCKS+1},
		{0, 16, 2, 0}, {0, 16, 2, 62},                 /* descriptor count */
		{0, 18, 4, 65}, {0, 22, 2, 0}, {0, 22, 2, 17}, {0, 24, 2, 2},
		{1, 0, 2, 0}, {1, 4, 4, 0}, {1, 4, 4, STARTUP_PARTS+1},
		{1, 8, 4, 0}, {1, 12, 4, MAP-1}, {1, 48, 2, 0},
		{5, 0, 2, 0}, {5, 4, 4, MAP-1},              /* torn map */
		{2, 48, 2, 0}, {2, 8, 4, 65}, {2, 12, 4, 7}, /* driver missing or mismatched */
		{2, 12, 4, BLOCKS}, {3, 8, 4, MAP}, {3, 8, 4, BLOCKS},
		{3, 12, 4, 0}, {3, 12, 4, UINT32_MAX}, {5, 12, 4, 129},
		{3, 8, 4, 10}, {1, 12, 4, 64},             /* reserved map blocks */
		{3, 8, 4, 79}, {2, 12, 4, 17},             /* driver and HFS overlap */
		{5, 8, 4, 111}, {4, 8, 4, 127},            /* HFS and other slice overlaps */
	};
	for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
		unsigned off = bad[i].offset, row = bad[i].sector;
		Byte copy[SECTOR];
		memcpy(copy, header[row], SECTOR);
		if (bad[i].width == 2) put16(copy + off, bad[i].value);
		else put32(copy + off, bad[i].value);
		CHECK(pwrite(fd, copy, SECTOR, row*SECTOR) == SECTOR);
		if (startup_map(fd, BYTES, parts)) {
			fprintf(stderr, "accepted invalid sector %u offset %u value %u\n", row, off, bad[i].value);
			exit(1);
		}
		CHECK(pwrite(fd, header[row], SECTOR, row*SECTOR) == SECTOR);
	}

	/* An older driver after the HFS entry, with a matching second descriptor. */
	partition(header[2], "Apple_HFS", 80, 32);
	partition(header[3], "Apple_Driver", 64, 16);
	put16(dd + 16, 2);
	memcpy(dd + 26, dd + 18, 8);
	put16(dd + 24, 2);
	CHECK(pwrite(fd, header, sizeof header, 0) == sizeof header);
	CHECK(startup_map(fd, BYTES, parts) == MAP);
	CHECK(parts[1].start == 80 && parts[1].sectors == 32 && !parts[2].sectors);
	CHECK(ftruncate(fd, sizeof header - 1) == 0);
	CHECK(!startup_map(fd, BYTES, parts));
	CHECK(ftruncate(fd, SECTOR - 1) == 0);
	CHECK(!startup_map(fd, BYTES, parts));
}

static void same_pram(int fd, const Byte *expected, size_t n)
{
	Byte got[257];
	CHECK(pread(fd, got, sizeof got, 0) == (ssize_t)n);
	CHECK(!memcmp(expected, got, n));
}

static void test_pram(int fd)
{
	Byte original[257], *record = original + RECORD;
	for (unsigned i = 0; i < sizeof original; i++) original[i] = 37*i + 5;
	memcpy(original + 12, "NuMc", 4);
	StartupList list = { .count = 1, .targets = {{3, "Copland", 80, 12345}} };
	StartupTarget *target = &list.targets[0];
	static const struct { uint32_t value; int id; } cases[] = {
		{0xffffffdf, 0}, {0xffffffdc, 3}, {0x0000ffdc, 3}, {0x0000ffd9, 6},
		{0, -1}, {0xffffffff, -1}, {0xffffffd8, -1}, {0xffffffe0, -1}, {0x0102ffdc, -1},
	};
	CHECK(startup_pram(-1, &list, NULL, NULL) == NO_PRAM);
	CHECK(ftruncate(fd, 256) == 0);
	for (unsigned i = 0; i < sizeof cases / sizeof *cases; i++) {
		put32(record, cases[i].value);
		CHECK(pwrite(fd, original, 256, 0) == 256);
		CHECK(startup_pram(fd, &list, NULL, NULL) == OK_DISK);
		CHECK(list.current == cases[i].id && !memcmp(list.record, record, 4));
		same_pram(fd, original, 256);
	}

	/* The confirmation binds both the selected volume and the old record. */
	StartupTarget changed = *target;
	changed.created++;
	CHECK(startup_pram(fd, &list, &changed, record) == CHANGED_DISK);
	changed = *target;
	changed.start++;
	CHECK(startup_pram(fd, &list, &changed, record) == CHANGED_DISK);
	changed = *target;
	strcpy(changed.name, "Other");
	CHECK(startup_pram(fd, &list, &changed, record) == CHANGED_DISK);
	CHECK(startup_pram(fd, &list, target, NULL) == CHANGED_DISK);
	CHECK(startup_pram(fd, &list, target, (Byte[]){0xff,0xff,0xff,0xdc}) == CHANGED_DISK);
	for (int id = -1; id <= 7; id += 8) {
		target->id = id;
		CHECK(startup_pram(fd, &list, target, record) == CHANGED_DISK);
	}
	target->id = 3;
	list.count = -1;
	CHECK(startup_pram(fd, &list, target, record) == CHANGED_DISK);
	list.count = 0;
	CHECK(startup_pram(fd, &list, target, record) == CHANGED_DISK);
	list.count = 8;
	CHECK(startup_pram(fd, &list, target, record) == CHANGED_DISK);
	same_pram(fd, original, 256);

	/* Check the entire image after each save, including the 32-bit flag. */
	static const Byte ref[] = {0xdf, 0xde, 0xdd, 0xdc, 0xdb, 0xda, 0xd9};
	list.count = 7;
	for (int id = 0; id < list.count; id++)
		list.targets[id] = (StartupTarget){id, "Copland", 80, 12345};
	for (int id = 0; id < list.count; id++) {
		target = &list.targets[id];
		CHECK(startup_pram(fd, &list, target, list.record) == OK_DISK);
		memcpy(record, "\xff\xff\xff", 3);
		record[3] = ref[id];
		CHECK(list.current == id && !memcmp(list.record, record, 4));
		same_pram(fd, original, 256);
	}
	CHECK(startup_pram(fd, &list, target, record) == OK_DISK);
	same_pram(fd, original, 256);
	target = &list.targets[0];
	CHECK(pwrite(fd, original, 257, 0) == 257);
	CHECK(startup_pram(fd, &list, target, record) == NO_PRAM);
	same_pram(fd, original, 257);
	CHECK(ftruncate(fd, 255) == 0);
	CHECK(startup_pram(fd, &list, target, record) == NO_PRAM);
	same_pram(fd, original, 255);
	original[12] = 0;
	CHECK(pwrite(fd, original, 256, 0) == 256);
	CHECK(startup_pram(fd, &list, target, record) == BAD_PRAM);
	same_pram(fd, original, 256);
}

int main(void)
{
	FILE *file = tmpfile();
	CHECK(file);
	test_map(fileno(file));
	test_pram(fileno(file));
	CHECK(!fclose(file));
	puts("Startup Disk map and PRAM tests passed");
	return 0;
}
