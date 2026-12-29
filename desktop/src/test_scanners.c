// SPDX-License-Identifier: GPL-2.0-or-later
/* Host test of scanners.h on a made-up /sys. make -C desktop test */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "scanners.h"

static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static char root[64];

/* sgN -> a SCSI device at ADDR with this type, vendor and model */
static void device(int sg, const char *addr, int type, const char *vendor, const char *model)
{
	char cmd[1024];
	snprintf(cmd, sizeof cmd,
	         "set -e; d='%s/sys/class/scsi_generic/sg%d'; t='%s/sys/devices/host0/%s'; mkdir -p \"$d\" \"$t\"; "
	         "ln -s ../../../devices/host0/%s \"$d/device\"; echo %d > \"$t/type\"; "
	         "printf '%%-8s\\n' '%s' > \"$t/vendor\"; printf '%%-16s\\n' '%s' > \"$t/model\"",
	         root, sg, root, addr, addr, type, vendor, model);
	if (system(cmd)) { printf("FAIL: cannot make sg%d\n", sg); exit(1); }
}

int main(void)
{
	snprintf(root, sizeof root, "/tmp/test_scanners.XXXXXX");
	if (!mkdtemp(root)) { perror("mkdtemp"); return 1; }

	Scanner s[SCANNERS_MAX];
	CHECK(scanner_list(root, s, SCANNERS_MAX) == 0, "no /sys: no scanners");

	device(0, "0:0:0:0", 0, "BlueSCSI", "HD00");		/* the boot disk */
	device(1, "0:0:3:0", 5, "BlueSCSI", "CDROM");
	device(2, "0:0:4:0", 3, "Dayna", "SCSI/Link");		/* bluescsi-wifi's */
	device(3, "0:0:5:0", 3, "HP", "C1790A");		/* a ScanJet answers as a processor */
	device(10, "0:0:2:0", 6, "EPSON", "Perfection636");
	device(4, "0:0:6:0", 1, "BlueSCSI", "TAPE");

	int n = scanner_list(root, s, SCANNERS_MAX);
	CHECK(n == 2, "two may be given: %d", n);
	CHECK(n > 0 && s[0].sg == 3 && !strcmp(s[0].addr, "0:0:5:0") && s[0].target == 5 &&
	      !strcmp(s[0].name, "HP C1790A"), "the ScanJet first (sg order): sg%d %s %s", s[0].sg, s[0].addr, s[0].name);
	CHECK(n > 1 && s[1].sg == 10 && s[1].target == 2 && !strcmp(s[1].name, "EPSON Perfection636"),
	      "then the scanner at sg10: %s", n > 1 ? s[1].name : "");
	CHECK(scanner_list(root, s, 1) == 1, "the list stops at its size");

	CHECK(scanner_addr_ok("0:0:4:0") && scanner_addr_ok("12:0:15:255"), "addresses");
	CHECK(!scanner_addr_ok("0:0:4") && !scanner_addr_ok("0:0:4:0:1") && !scanner_addr_ok("0:0:x:0") &&
	      !scanner_addr_ok("") && !scanner_addr_ok("0:0:4:0\n") && !scanner_addr_ok("1234:0:0:0") &&
	      !scanner_addr_ok("../sg1"), "not addresses");
	CHECK(scanner_mac_id(4) == 4 && scanner_mac_id(0) == 0 && scanner_mac_id(7) == 6 &&
	      scanner_mac_id(12) == 6, "Mac IDs");

	char cmd[128];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", root);
	if (system(cmd)) printf("could not remove %s\n", root);
	printf("%s: %d failures\n", __FILE__, fails);
	return fails != 0;
}
