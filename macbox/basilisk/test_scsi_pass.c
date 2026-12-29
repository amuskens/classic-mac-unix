// SPDX-License-Identifier: GPL-2.0-or-later
/* Host test of scsi_pass.h. make -C macbox/basilisk host-test */
#include <stdio.h>
#include <string.h>
#include "scsi_pass.h"

static int failures;

static void expect(const char *what, long got, long want)
{
	printf("%-58s %ld %s\n", what, got, got == want ? "ok" : "FAIL");
	if (got != want) failures++;
}

/* standard INQUIRY data: byte 0, vendor (8 bytes) and product (16) */
static const uint8_t *inquiry(uint8_t b0, const char *vendor, const char *product)
{
	static uint8_t d[36];
	memset(d, ' ', sizeof d);
	d[0] = b0; d[1] = d[2] = d[3] = d[4] = d[5] = d[6] = d[7] = 0;
	memcpy(d + 8, vendor, strlen(vendor));
	memcpy(d + 16, product, strlen(product));
	return d;
}

static int allowed(uint8_t b0, const char *vendor, const char *product)
{
	return scsi_pass_problem(inquiry(b0, vendor, product), 36) == NULL;
}

int main(void)
{
	expect("scanner (type 6) is given", allowed(0x06, "EPSON", "Perfection636"), 1);
	expect("HP ScanJet (processor, type 3) is given", allowed(0x03, "HP", "C1790A"), 1);
	expect("printer (type 2) is given", allowed(0x02, "QMS", "PS-810"), 1);
	expect("communications device (type 9) is given", allowed(0x09, "ACME", "Modem"), 1);
	expect("disk (type 0) is refused", allowed(0x00, "BlueSCSI", "HD00"), 0);
	expect("removable disk (type 0, Zip) is refused", allowed(0x00, "IOMEGA", "ZIP 100"), 0);
	expect("CD-ROM (type 5) is refused", allowed(0x05, "SONY", "CD-ROM CDU-8003"), 0);
	expect("WORM (type 4) is refused", allowed(0x04, "X", "Y"), 0);
	expect("optical (type 7) is refused", allowed(0x07, "X", "Y"), 0);
	expect("tape (type 1) is refused", allowed(0x01, "BlueSCSI", "TAPE"), 0);
	expect("changer (type 8) is refused", allowed(0x08, "X", "Y"), 0);
	expect("enclosure (type 0x0d) is refused", allowed(0x0d, "X", "Y"), 0);
	expect("DaynaPort (processor, vendor Dayna) is refused", allowed(0x03, "Dayna", "SCSI/Link"), 0);
	expect("scanner with qualifier 3 (no device) is refused", allowed(0x66, "EPSON", "X"), 0);
	expect("scanner with qualifier 1 (not connected) is refused", allowed(0x26, "EPSON", "X"), 0);
	expect("short INQUIRY data is refused",
	       scsi_pass_problem(inquiry(0x06, "EPSON", "X"), 31) == NULL, 0);

	expect("timeout: 0 ticks -> 30 s floor", scsi_pass_timeout_ms(0), 30000);
	expect("timeout: 60 ticks -> 30 s floor", scsi_pass_timeout_ms(60), 30000);
	expect("timeout: 3600 ticks -> 60 s", scsi_pass_timeout_ms(3600), 60000);
	expect("timeout: 0xffffffff ticks -> 10 min cap", scsi_pass_timeout_ms(0xffffffffu), 600000);

	static const uint8_t rs[6] = { 0x03, 0, 0, 0, 18, 0 }, rs0[6] = { 0x03, 0, 0, 0, 0, 0 };
	static const uint8_t tur[6] = { 0x00, 0, 0, 0, 0, 0 }, rs10[10] = { 0x03 };
	expect("sense: REQUEST SENSE 18, 18 kept, buffer 18", scsi_pass_sense_reply(rs, 6, 18, 18), 18);
	expect("sense: REQUEST SENSE 18, 8 kept", scsi_pass_sense_reply(rs, 6, 8, 18), 8);
	expect("sense: REQUEST SENSE 18, buffer 4", scsi_pass_sense_reply(rs, 6, 18, 4), 4);
	expect("sense: allocation length 0 -> 0 bytes", scsi_pass_sense_reply(rs0, 6, 18, 18), 0);
	expect("sense: nothing kept -> to the device", scsi_pass_sense_reply(rs, 6, 0, 18), -1);
	expect("sense: TEST UNIT READY -> to the device", scsi_pass_sense_reply(tur, 6, 18, 18), -1);
	expect("sense: 10-byte CDB -> to the device", scsi_pass_sense_reply(rs10, 10, 18, 18), -1);

	expect("path /dev/sg0", scsi_pass_path_ok("/dev/sg0"), 1);
	expect("path /dev/sg12", scsi_pass_path_ok("/dev/sg12"), 1);
	expect("path /dev/sg", scsi_pass_path_ok("/dev/sg"), 0);
	expect("path /dev/sda", scsi_pass_path_ok("/dev/sda"), 0);
	expect("path /dev/sg1/../sda", scsi_pass_path_ok("/dev/sg1/../sda"), 0);
	expect("path /dev/sg1x", scsi_pass_path_ok("/dev/sg1x"), 0);
	expect("path /dev/bsg/0:0:4:0", scsi_pass_path_ok("/dev/bsg/0:0:4:0"), 0);
	expect("path /tmp/dev/sg1", scsi_pass_path_ok("/tmp/dev/sg1"), 0);
	expect("path /dev/sg1234 (too long)", scsi_pass_path_ok("/dev/sg1234"), 0);

	if (failures) printf("%d FAILED\n", failures);
	return failures != 0;
}
