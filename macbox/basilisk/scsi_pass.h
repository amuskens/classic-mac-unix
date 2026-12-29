// SPDX-License-Identifier: GPL-2.0-or-later
/*
 *  scsi_pass.h - decisions of the SCSI Manager passthrough (scsi_macbox.cpp)
 *
 *  Plain C with no Linux headers, so the host test (test_scsi_pass.c) can
 *  check it: which targets a Mac may be given, the command time limit, and
 *  the REQUEST SENSE reply made from the sense data Linux already fetched.
 *  Design and limits: docs/scsi-passthrough.md.
 */
#ifndef SCSI_PASS_H
#define SCSI_PASS_H

#include <stdint.h>
#include <string.h>

/* SCSI peripheral device types (SPC, INQUIRY byte 0 bits 0-4) */
enum {
	SCSI_PASS_TYPE_DISK = 0x00, SCSI_PASS_TYPE_TAPE = 0x01, SCSI_PASS_TYPE_PRINTER = 0x02,
	SCSI_PASS_TYPE_PROCESSOR = 0x03, SCSI_PASS_TYPE_WORM = 0x04, SCSI_PASS_TYPE_CDROM = 0x05,
	SCSI_PASS_TYPE_SCANNER = 0x06, SCSI_PASS_TYPE_OPTICAL = 0x07, SCSI_PASS_TYPE_CHANGER = 0x08,
	SCSI_PASS_TYPE_COMM = 0x09,
};

/*
 *  NULL if a target with this INQUIRY data may be given to a Mac, else why
 *  not. Only devices that hold no one's files: printers, processors (HP
 *  ScanJets and other scanners answer as processors), scanners and
 *  communications devices. Never a disk, tape, CD or optical drive or
 *  changer: raw commands to one bypass the checks macbox makes on disks
 *  (docs/sandbox.md, "Disks"), and a BlueSCSI emulates exactly those
 *  types, whose vendor commands reach files on its SD card. Never the
 *  DaynaPort (bluescsi-wifi.c drives it; it answers as a processor).
 */
static inline const char *scsi_pass_problem(const uint8_t *inq, int len)
{
	if (len < 32) return "its INQUIRY data is too short";
	if (inq[0] >> 5) return "no device is connected at that address (peripheral qualifier set)";
	switch (inq[0] & 0x1f) {
	case SCSI_PASS_TYPE_PRINTER: case SCSI_PASS_TYPE_PROCESSOR:
	case SCSI_PASS_TYPE_SCANNER: case SCSI_PASS_TYPE_COMM:
		break;
	case SCSI_PASS_TYPE_DISK: case SCSI_PASS_TYPE_WORM: case SCSI_PASS_TYPE_CDROM:
	case SCSI_PASS_TYPE_OPTICAL:
		return "it is a disk or CD drive (give the Mac a disk with \"disk\" instead)";
	case SCSI_PASS_TYPE_TAPE: case SCSI_PASS_TYPE_CHANGER:
		return "it is a tape drive or changer";
	default:
		return "its device type is not a scanner, printer, processor or communications device";
	}
	if (memcmp(inq + 8, "Dayna   ", 8) == 0)
		return "it is a DaynaPort network device (bluescsi-wifi drives it)";
	return NULL;
}

/*
 *  The time limit for one command. SCSIComplete gives it in ticks; Mac
 *  drivers pass short ones that suit a disk, but a scanner's READ waits
 *  while the head moves, so the limit is at least 30 s. At most 10 min:
 *  the Mac is stopped while a command runs.
 */
static inline uint32_t scsi_pass_timeout_ms(uint32_t ticks)
{
	uint64_t ms = (uint64_t)ticks * 1000 / 60;
	if (ms < 30000) ms = 30000;
	if (ms > 600000) ms = 600000;
	return (uint32_t)ms;
}

/*
 *  Linux fetches the sense data itself after CHECK CONDITION, which clears
 *  it in the device, so a REQUEST SENSE from the Mac that follows would read
 *  "no sense". When the command is REQUEST SENSE (6 bytes, opcode 03) and
 *  sense data is kept, this returns how many of those bytes to give the Mac
 *  (the smaller of the allocation length, what is kept and the Mac's
 *  buffer), else -1: send the command to the device.
 */
static inline int scsi_pass_sense_reply(const uint8_t *cdb, int cdb_len, int kept, uint32_t buffer)
{
	if (cdb_len != 6 || cdb[0] != 0x03 || kept <= 0) return -1;
	uint32_t n = cdb[4];
	if (n > (uint32_t)kept) n = kept;
	if (n > buffer) n = buffer;
	return (int)n;
}

/* "/dev/sgN": the only form a "scsiX" pref may take (no links, no other files) */
static inline int scsi_pass_path_ok(const char *p)
{
	if (strncmp(p, "/dev/sg", 7) != 0 || !p[7] || strlen(p) > 10) return 0;
	for (p += 7; *p; p++) if (*p < '0' || *p > '9') return 0;
	return 1;
}

#endif
