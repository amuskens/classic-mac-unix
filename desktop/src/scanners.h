// SPDX-License-Identifier: GPL-2.0-or-later
/* The SCSI devices Linux sees that MacBox would give a Mac (scanners and
 * the like, docs/scsi-passthrough.md), for MacBox Settings' Scanner row
 * and for "desk box-scanner". A choice is kept by SCSI address
 * (host:channel:target:lun), which stays the same from boot to boot;
 * /dev/sgN numbers do not. ROOT is "" on the Mac, a test folder in
 * test_scanners.c. */
#ifndef DESK_SCANNERS_H
#define DESK_SCANNERS_H
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../../macbox/basilisk/scsi_pass.h"

enum { SCANNERS_MAX = 8 };
typedef struct {
	char addr[24];		/* "0:0:4:0" */
	int sg;			/* N of /dev/sgN */
	int target;		/* the device's SCSI ID: the Mac sees it there too */
	char name[48];		/* "EPSON Perfection636" */
} Scanner;

/* "H:C:T:L", each a number of at most three digits */
static inline int scanner_addr_ok(const char *s)
{
	for (int part = 0; part < 4; part++) {
		size_t n = strspn(s, "0123456789");
		if (!n || n > 3) return 0;
		s += n;
		if (part < 3 && *s++ != ':') return 0;
	}
	return !*s;
}

/* A sysfs attribute's first line, without trailing blanks */
static inline int scanner_read(const char *path, char *out, size_t max)
{
	FILE *f = fopen(path, "re");
	if (!f) return -1;
	int ok = fgets(out, max, f) != NULL;
	fclose(f);
	if (!ok) return -1;
	size_t n = strlen(out);
	while (n && (out[n-1] == '\n' || out[n-1] == ' ')) out[--n] = 0;
	return 0;
}

/* Fill OUT with the devices that may be given, in sg order; their count */
static inline int scanner_list(const char *root, Scanner *out, int max)
{
	char dir[256], path[PATH_MAX], link[PATH_MAX];
	snprintf(dir, sizeof dir, "%s/sys/class/scsi_generic", root);
	DIR *d = opendir(dir);
	if (!d) return 0;
	int n = 0;
	struct dirent *e;
	while ((e = readdir(d)) && n < max) {
		char *end;
		if (strncmp(e->d_name, "sg", 2) || !e->d_name[2]) continue;
		long sg = strtol(e->d_name + 2, &end, 10);
		if (*end || sg < 0 || sg > 999) continue;
		char type[8], vendor[16], model[24];
		uint8_t inq[36];
		snprintf(path, sizeof path, "%s/%s/device/type", dir, e->d_name);
		if (scanner_read(path, type, sizeof type)) continue;
		snprintf(path, sizeof path, "%s/%s/device/vendor", dir, e->d_name);
		if (scanner_read(path, vendor, sizeof vendor)) vendor[0] = 0;
		snprintf(path, sizeof path, "%s/%s/device/model", dir, e->d_name);
		if (scanner_read(path, model, sizeof model)) model[0] = 0;
		/* The same rule macbox applies to the device's own INQUIRY data */
		memset(inq, ' ', sizeof inq);
		inq[0] = (uint8_t)(atoi(type) & 0x1f);
		memcpy(inq + 8, vendor, strnlen(vendor, 8));
		if (scsi_pass_problem(inq, sizeof inq)) continue;
		snprintf(path, sizeof path, "%s/%s/device", dir, e->d_name);
		ssize_t k = readlink(path, link, sizeof link - 1);
		if (k <= 0) continue;
		link[k] = 0;
		const char *base = strrchr(link, '/') ? strrchr(link, '/') + 1 : link;
		if (!scanner_addr_ok(base)) continue;
		Scanner *s = &out[n];
		snprintf(s->addr, sizeof s->addr, "%.23s", base);
		s->sg = (int)sg;
		unsigned h, c, t, l;
		sscanf(base, "%u:%u:%u:%u", &h, &c, &t, &l);
		s->target = (int)t;
		snprintf(s->name, sizeof s->name, "%s%s%s", vendor, vendor[0] && model[0] ? " " : "", model);
		if (!s->name[0]) snprintf(s->name, sizeof s->name, "SCSI device");
		n++;
	}
	closedir(d);
	/* readdir's order is the directory's: sort by sg number */
	for (int i = 1; i < n; i++)
		for (int j = i; j > 0 && out[j].sg < out[j-1].sg; j--) {
			Scanner t = out[j]; out[j] = out[j-1]; out[j-1] = t;
		}
	return n;
}

/* The Mac SCSI ID for a device at real ID TARGET: the same, except 7
 * (the Mac itself) and anything above, which go to 6 */
static inline int scanner_mac_id(int target)
{
	return target >= 0 && target < 7 ? target : 6;
}
#endif
