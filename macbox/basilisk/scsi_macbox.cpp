/*
 *  scsi_macbox.cpp - SCSI Manager passthrough to real devices (SG_IO)
 *
 *  Basilisk's scsi.cpp runs the Mac's old SCSI Manager calls (SCSIGet,
 *  SCSISelect, SCSICmd, SCSIRead/Write and SCSIComplete); this back end
 *  sends each finished command to a Linux SCSI generic device. The prefs
 *  item "scsiN /dev/sgM" gives Mac SCSI ID N the device sgM. Only scanners,
 *  printers, processors and communications devices are given
 *  (scsi_pass.h); everything else is refused and the ID stays empty.
 *  Design and limits: docs/scsi-passthrough.md.
 *
 *  SCSIInit runs inside InitAll, as root and before the seccomp filter: it
 *  opens and checks the devices there. The descriptors stay open after the
 *  drop to the user, and the filter allows SG_IO on them only
 *  (MacboxScsiFds, sandbox_macbox.cpp). Landlock lets macbox open the
 *  devices the prefs name.
 *
 *  (C) 2026 apple-linux project, GPL v2 or later (same as Basilisk II).
 */

#include "sysdeps.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <scsi/sg.h>

#include "main.h"
#include "prefs.h"
#include "scsi.h"
#include "scsi_pass.h"
#include "sandbox_macbox.h"

#ifndef SCSI_GENERIC_MAJOR
#define SCSI_GENERIC_MAJOR 21
#endif

struct scsi_target {
	int fd;			// -1: no device at this Mac ID
	int lun;		// the LUN the sg node is
	uint8 sense[32];	// sense data of the last CHECK CONDITION
	int sense_len;		// 0: none kept
};
static scsi_target targets[8];
static int cur = -1;		// target of the command being built
static uint8 cdb[16];
static int cdb_len;

// One command; true if it completed (any status), false if it never got there
static bool sg_command(int fd, const uint8 *c, int clen, int dir, void *data, uint32 len, int iovs,
                       uint32 timeout_ms, uint8 *status, uint8 *sense, int *sense_len)
{
	sg_io_hdr_t io;
	uint8 sb[32];
	memset(&io, 0, sizeof io);
	io.interface_id = 'S';
	io.cmd_len = clen;
	io.cmdp = (unsigned char *)c;
	io.dxfer_direction = len ? dir : SG_DXFER_NONE;
	io.dxfer_len = len;
	io.dxferp = len ? data : NULL;
	io.iovec_count = len ? iovs : 0;
	io.mx_sb_len = sizeof sb;
	io.sbp = sb;
	io.timeout = timeout_ms;
	if (ioctl(fd, SG_IO, &io) < 0)
		return false;
	if (io.host_status)		// no connection, bus reset, time limit, ...
		return false;
	*status = io.status;
	if (sense_len) {
		*sense_len = 0;
		if ((io.status & 0x3e) == 0x02 && io.sb_len_wr > 0) {	// CHECK CONDITION
			*sense_len = io.sb_len_wr < (int)sizeof sb ? io.sb_len_wr : (int)sizeof sb;
			memcpy(sense, sb, *sense_len);
		}
	}
	return true;
}

// Open and check the device of "scsiN"; -1 if there is none or it is refused
static int open_target(int id, const char *path, int *lun)
{
	char pref[8];
	snprintf(pref, sizeof pref, "scsi%d", id);
	if (!scsi_pass_path_ok(path)) {
		printf("macbox: scsi: REFUSING %s %s: name a SCSI generic device, /dev/sgN "
		       "(docs/scsi-passthrough.md)\n", pref, path);
		fflush(stdout);
		return -1;
	}
	// O_EXCL with O_NONBLOCK: EBUSY if anything else has it open (another
	// Mac given the same device). SG_IO itself always waits.
	int fd = open(path, O_RDWR | O_NONBLOCK | O_EXCL | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0) {
		char why[96];
		snprintf(why, sizeof why, "%s%s", strerror(errno),
		         errno == EBUSY ? " (another program or Mac has it open)" : "");
		printf("macbox: scsi: %s %s: %s; Mac SCSI ID %d stays empty\n", pref, path, why, id);
		fflush(stdout);
		return -1;
	}
	struct stat st;
	struct sg_scsi_id sid;
	memset(&sid, 0, sizeof sid);
	uint8 inq[36], inq_cdb[6] = { 0x12, 0, 0, 0, sizeof inq, 0 }, status = 0xff;
	memset(inq, 0, sizeof inq);
	const char *why = NULL;
	if (fstat(fd, &st) < 0 || !S_ISCHR(st.st_mode) || major(st.st_rdev) != SCSI_GENERIC_MAJOR)
		why = "it is not a SCSI generic device";
	else if (ioctl(fd, SG_GET_SCSI_ID, &sid) < 0)
		why = "SG_GET_SCSI_ID failed";
	else if (!sg_command(fd, inq_cdb, 6, SG_DXFER_FROM_DEV, inq, sizeof inq, 0, 5000, &status, NULL, NULL) ||
	         (status & 0x3e) != 0)
		why = "it does not answer INQUIRY";
	else
		why = scsi_pass_problem(inq, sizeof inq);
	if (why) {
		printf("macbox: scsi: REFUSING %s %s: %s; Mac SCSI ID %d stays empty "
		       "(docs/scsi-passthrough.md)\n", pref, path, why, id);
		fflush(stdout);
		close(fd);
		return -1;
	}
	*lun = sid.lun;
	printf("macbox: scsi: Mac SCSI ID %d = %s, host %d target %d LUN %d, type %d, \"%.8s %.16s\"\n",
	       id, path, sid.host_no, sid.scsi_id, sid.lun, inq[0] & 0x1f, inq + 8, inq + 16);
	fflush(stdout);
	return fd;
}

void SCSIInit(void)
{
	for (int id = 0; id < 8; id++) {
		targets[id].fd = -1;
		targets[id].sense_len = 0;
		char pref[8];
		snprintf(pref, sizeof pref, "scsi%d", id);
		const char *path = id < 7 ? PrefsFindString(pref) : NULL;	// 7 is the Mac itself
		if (path && *path)
			targets[id].fd = open_target(id, path, &targets[id].lun);
	}
	SCSIReset();
}

void SCSIExit(void)
{
	for (int id = 0; id < 8; id++)
		if (targets[id].fd >= 0) { close(targets[id].fd); targets[id].fd = -1; }
}

// The open descriptors, for the seccomp filter (sandbox_macbox.cpp)
int MacboxScsiFds(int *fds, int max)
{
	int n = 0;
	for (int id = 0; id < 8 && n < max; id++)
		if (targets[id].fd >= 0) fds[n++] = targets[id].fd;
	return n;
}

void scsi_set_cmd(int cmd_length, uint8 *cmd)
{
	cdb_len = cmd_length <= (int)sizeof cdb ? cmd_length : (int)sizeof cdb;
	memcpy(cdb, cmd, cdb_len);
}

bool scsi_is_target_present(int id)
{
	return id >= 0 && id < 8 && targets[id].fd >= 0;
}

// A node is one LUN. LUN 0 in the command (SCSI-2 drivers leave the CDB's
// LUN bits clear) means the node's own.
bool scsi_set_target(int id, int lun)
{
	if (!scsi_is_target_present(id) || (lun != 0 && lun != targets[id].lun)) {
		cur = -1;
		return false;
	}
	cur = id;
	return true;
}

bool scsi_send_cmd(size_t data_length, bool reading, int sg_size, uint8 **sg_ptr, uint32 *sg_len, uint16 *stat, uint32 timeout)
{
	if (cur < 0) return false;
	scsi_target &t = targets[cur];
	*stat = 0;

	// REQUEST SENSE after a CHECK CONDITION: Linux has the sense data already
	int n = scsi_pass_sense_reply(cdb, cdb_len, t.sense_len, reading ? data_length : 0);
	if (n >= 0) {
		for (int i = 0, at = 0; i < sg_size && at < n; i++) {
			int k = (int)sg_len[i] < n - at ? (int)sg_len[i] : n - at;
			memcpy(sg_ptr[i], t.sense + at, k);
			at += k;
		}
		t.sense_len = 0;
		return true;
	}
	t.sense_len = 0;		// sense data is good for the next command only

	// The S/G table goes to the kernel as it is: Mac addresses are this
	// process's addresses (macbox runs Mac code natively)
	static sg_iovec_t iov[1024];
	if (sg_size > (int)(sizeof iov / sizeof iov[0])) return false;
	for (int i = 0; i < sg_size; i++) {
		iov[i].iov_base = sg_ptr[i];
		iov[i].iov_len = sg_len[i];
	}
	void *data = sg_size == 1 ? (void *)sg_ptr[0] : (void *)iov;
	uint8 status = 0;
	bool ok = sg_command(t.fd, cdb, cdb_len, reading ? SG_DXFER_FROM_DEV : SG_DXFER_TO_DEV,
	                     data, data_length, sg_size == 1 ? 0 : sg_size,
	                     scsi_pass_timeout_ms(timeout), &status, t.sense, &t.sense_len);
	*stat = status;
	return ok;
}
