/*
 *  fw_sbp2_disk.cpp - a FireWire hard disk (SBP-2) backed by an image file or a
 *  disk of the host's
 *
 *  The target side of Serial Bus Protocol 2 (ANSI NCITS 325-1998): one
 *  logical unit, one login, command ORBs fetched from the Mac one at a
 *  time, and the SCSI commands a disk driver sends. An ORB may lie in the
 *  Mac's memory or at an address its software answers for (Mac OS 9 does
 *  both), so every fetch can take a while: see Step().
 *
 *  Part of Copland Classic (GPL v2 or later).
 */

#include "fw_sbp2_disk.h"
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <sys/disk.h>
#elif defined(__linux__)
#include <linux/fs.h>
#endif

#define BLOCK        512u
#define MGMT_AGENT   (FW_CSR_BASE + 0x10000u)
#define CMD_AGENT    (FW_CSR_BASE + 0x10100u)
#define ADDR48       0xffffffffffffull
#define NULL_ORB     (1ull << 63)

static uint64_t be64(const void *p) { return (uint64_t)fw_be32(p) << 32 | fw_be32((const uint8_t *)p + 4); }

FwSbp2Disk::FwSbp2Disk() : stats(), fd_(-1), writable_(false), blocks_(0), rom_quads_(0),
	phase_(IDLE), answer_(NONE), answer_rc_(0),
	split_hi_(0), split_lo_(800u << 19), busy_timeout_(0),
	mgmt_pending_(false), mgmt_orb_(0), response_(0), reply_fifo_(0), function_(0), response_len_(0),
	logged_in_(false), reconnect_(false), login_id_(0), status_fifo_(0),
	state_(ST_RESET), orb_(NULL_ORB), doorbell_(false),
	flags_(0), desc_(0), scsi_(0), disk_data_(false), to_mac_(false), lba_(0), pos_(0), total_(0),
	seg_start_(0), seg_len_(0), entry_(0), seg_base_(0), next_(NULL_ORB), buf_start_(0), buf_len_(0), status_len_(0)
{
	memset(sense_, 0, sizeof sense_);
	BuildRom();
}

FwSbp2Disk::~FwSbp2Disk() { Close(); }

// The size of a disk of the host's, in bytes. False with errno set if it is
// none, or if its blocks are not the 512 bytes this disk tells the Mac.
static bool device_size(int fd, uint64_t *bytes)
{
#if defined(__APPLE__)
	uint32_t size = 0;
	uint64_t count = 0;
	if (ioctl(fd, DKIOCGETBLOCKSIZE, &size) != 0 || ioctl(fd, DKIOCGETBLOCKCOUNT, &count) != 0)
		return false;
	*bytes = count * size;
#elif defined(__linux__)
	int size = 0;
	if (ioctl(fd, BLKSSZGET, &size) != 0 || ioctl(fd, BLKGETSIZE64, bytes) != 0)
		return false;
#else
	const unsigned size = 0;
	(void)fd; (void)bytes;
#endif
	if (size != BLOCK) {
		errno = ENOTSUP;
		return false;
	}
	return true;
}

bool FwSbp2Disk::Open(const char *path, bool writable)
{
	struct stat st;
	if (stat(path, &st) != 0)
		return false;
	const bool device = S_ISBLK(st.st_mode) || S_ISCHR(st.st_mode);
	if (!device && !S_ISREG(st.st_mode)) {
		errno = EINVAL;
		return false;
	}
	int flags = (writable ? O_RDWR : O_RDONLY) | O_CLOEXEC;
#ifdef __linux__
	// Refused while the host has the disk mounted
	if (S_ISBLK(st.st_mode))
		flags |= O_EXCL;
#endif
	const int fd = open(path, flags);
	if (fd < 0)
		return false;
	uint64_t bytes = 0;
	int error = 0;
	if (device)
		error = device_size(fd, &bytes) ? 0 : errno;
	else if (fstat(fd, &st) != 0)
		error = errno;
	else
		bytes = (uint64_t)st.st_size;
	if (!error && (bytes < BLOCK || bytes % BLOCK))
		error = EINVAL;
	if (!error && bytes / BLOCK > 0xffffffffull)
		error = EFBIG;                              // READ CAPACITY(10) and the CDBs have 32 bits
	if (error) {
		close(fd);
		errno = error;
		return false;
	}
	Close();
	fd_ = fd;
	writable_ = writable;
	blocks_ = (uint32_t)(bytes / BLOCK);
	return true;
}

// Everything written so far reaches the disk
static bool flush(int fd)
{
#ifdef __APPLE__
	struct stat st;
	if (fstat(fd, &st) == 0 && !S_ISREG(st.st_mode))
		return ioctl(fd, DKIOCSYNCHRONIZECACHE) == 0 || errno == ENOTSUP || errno == ENOTTY;
#endif
	return fsync(fd) == 0;
}

void FwSbp2Disk::Close()
{
	if (fd_ >= 0)
		close(fd_);
	fd_ = -1;
	blocks_ = 0;
}

/* --- configuration ROM (IEEE 1212; SBP-2 7) -------------------------------- */

static uint16_t crc16(const uint32_t *q, unsigned n)
{
	uint32_t crc = 0;
	for (unsigned i = 0; i < n; i++)
		for (int s = 28; s >= 0; s -= 4) {
			const uint32_t sum = (crc >> 12 ^ q[i] >> s) & 15;
			crc = (crc << 4 ^ sum << 12 ^ sum << 5 ^ sum) & 0xffff;
		}
	return (uint16_t)crc;
}

static unsigned text_leaf(uint32_t *q, const char *s)
{
	const unsigned chars = (unsigned)strlen(s), n = 2 + (chars + 3) / 4;
	uint8_t b[64] = { 0 };
	memcpy(b, s, chars);
	q[1] = q[2] = 0;                                // minimal ASCII
	for (unsigned i = 0; i < n - 2; i++)
		q[3 + i] = fw_be32(b + i * 4);
	q[0] = n << 16 | crc16(q + 1, n);
	return n + 1;
}

void FwSbp2Disk::BuildRom()
{
	uint32_t *q = rom_;
	memset(rom_, 0, sizeof rom_);
	q[1] = 0x31333934;                              // "1394"
	q[2] = 0x0000a002;                              // max_rec 2048, S400; no isochronous, no bus manager
	q[3] = 0x02434332;                              // a locally administered identifier
	q[4] = 0x00000001;
	q[0] = 4u << 24 | 4u << 16 | crc16(q + 1, 4);
	// Root directory at 5
	q[6] = 0x03000000 | 0x024343;                   // module vendor
	q[7] = 0x81000000 | (18 - 7);                   //   its name
	q[8] = 0x0c0083c0;                              // node capabilities
	q[9] = 0xd1000000 | (10 - 9);                   // unit directory
	q[5] = 4u << 16 | crc16(q + 6, 4);
	// Unit directory at 10
	q[11] = 0x1200609e;                             // specifier: NCITS T10
	q[12] = 0x13010483;                             // SBP-2
	q[13] = 0x3800609e;                             // command set specifier
	q[14] = 0x390104d8;                             // SCSI
	q[15] = 0x54000000 | (uint32_t)((MGMT_AGENT - FW_CSR_BASE) / 4);
	q[16] = 0x3a000a08;                             // management timeout 5 s, ORBs of 8 quadlets
	q[17] = 0x14000000;                             // logical unit 0, a disk
	q[10] = 7u << 16 | crc16(q + 11, 7);
	rom_quads_ = 18 + text_leaf(q + 18, "Copland");
}

// SPLIT_TIMEOUT and BUSY_TIMEOUT (IEEE 1394 8.3.2.2.6, 8.3.2.3.5): kept and
// read back. The disk never answers late and never says busy.
static uint32_t *core_register(uint64_t offset, uint32_t *split_hi, uint32_t *split_lo, uint32_t *busy)
{
	switch (offset - FW_CSR_BASE) {
	case 0x018: return split_hi;
	case 0x01c: return split_lo;
	case 0x210: return busy;
	}
	return 0;
}

int FwSbp2Disk::Read(uint64_t offset, void *buf, size_t len)
{
	uint8_t *out = (uint8_t *)buf;
	memset(out, 0, len);
	if ((offset & 3) || (len & 3))
		return FW_RCODE_ADDRESS_ERROR;
	if (offset >= FW_CONFIG_ROM && offset + len <= FW_CONFIG_ROM + 0x400) {
		for (size_t i = 0; i < len; i += 4) {
			const size_t n = (size_t)(offset - FW_CONFIG_ROM + i) / 4;
			fw_put_be32(out + i, n < rom_quads_ ? rom_[n] : 0);
		}
		return FW_RCODE_COMPLETE;
	}
	if (offset >= MGMT_AGENT && offset + len <= MGMT_AGENT + 8)
		return FW_RCODE_COMPLETE;
	if (offset >= CMD_AGENT && offset + len <= CMD_AGENT + 0x20) {
		if (offset == CMD_AGENT)
			fw_put_be32(out, state_);
		return FW_RCODE_COMPLETE;
	}
	if (const uint32_t *r = core_register(offset, &split_hi_, &split_lo_, &busy_timeout_)) {
		if (len != 4)
			return FW_RCODE_TYPE_ERROR;
		fw_put_be32(out, *r);
		return FW_RCODE_COMPLETE;
	}
	if (offset == FW_CSR_BASE || offset == FW_CSR_BASE + 4)     // STATE_CLEAR, STATE_SET
		return len == 4 ? FW_RCODE_COMPLETE : FW_RCODE_TYPE_ERROR;
	return FW_RCODE_ADDRESS_ERROR;
}

int FwSbp2Disk::Write(uint64_t offset, const void *buf, size_t len)
{
	if (offset == MGMT_AGENT) {
		if (len != 8)
			return FW_RCODE_TYPE_ERROR;
		if (mgmt_pending_)
			return FW_RCODE_CONFLICT;
		mgmt_orb_ = be64(buf) & ADDR48;
		mgmt_pending_ = true;
		return FW_RCODE_COMPLETE;
	}
	if (offset >= CMD_AGENT && offset < CMD_AGENT + 0x20) {
		if (!logged_in_)
			return FW_RCODE_ADDRESS_ERROR;
		switch ((unsigned)(offset - CMD_AGENT)) {
		case 0x04:                                  // AGENT_RESET
			state_ = ST_RESET;
			orb_ = NULL_ORB;
			doorbell_ = false;
			if (phase_ >= ORB_FETCH)                // drops the command, not a pending answer
				phase_ = IDLE;
			return FW_RCODE_COMPLETE;
		case 0x08:                                  // ORB_POINTER
			if (len != 8)
				return FW_RCODE_TYPE_ERROR;
			if (state_ == ST_ACTIVE || state_ == ST_DEAD)
				return FW_RCODE_CONFLICT;
			orb_ = be64(buf) & ADDR48;              // the top 16 bits may hold a node number; only next_ORB has a null bit
			state_ = ST_ACTIVE;
			return FW_RCODE_COMPLETE;
		case 0x10:                                  // DOORBELL
			if (state_ != ST_DEAD)
				doorbell_ = true;
			return FW_RCODE_COMPLETE;
		case 0x14:                                  // UNSOLICITED_STATUS_ENABLE
			return FW_RCODE_COMPLETE;
		}
		return FW_RCODE_ADDRESS_ERROR;
	}
	if (uint32_t *r = core_register(offset, &split_hi_, &split_lo_, &busy_timeout_)) {
		if (len != 4)
			return FW_RCODE_TYPE_ERROR;
		*r = fw_be32(buf);
		return FW_RCODE_COMPLETE;
	}
	if (offset == FW_CSR_BASE || offset == FW_CSR_BASE + 4 || offset == FW_CSR_BASE + 0xc)
		return FW_RCODE_COMPLETE;                   // STATE_CLEAR, STATE_SET, RESET_START
	return FW_RCODE_ADDRESS_ERROR;
}

void FwSbp2Disk::BusReset()
{
	mgmt_pending_ = false;
	phase_ = IDLE;
	answer_ = NONE;
	reconnect_ = logged_in_;                        // the login waits for a reconnect
	state_ = ST_RESET;
	orb_ = NULL_ORB;
	doorbell_ = false;
}

/* --- transactions with the Mac --------------------------------------------- */

void FwSbp2Disk::HostReadDone(int rc, const void *data, size_t len)
{
	if (answer_ != WAITING)
		return;
	answer_ = ARRIVED;
	answer_rc_ = rc;
	if (len > sizeof in_)
		len = sizeof in_;
	if (len)
		memcpy(in_, data, len);
}

// Reads into in_. FW_PENDING or FW_BUSY: come again with the same arguments
int FwSbp2Disk::Get(FwHost &host, uint64_t offset, unsigned len)
{
	if (answer_ == WAITING)
		return FW_PENDING;
	if (answer_ == ARRIVED) {
		answer_ = NONE;
		return answer_rc_;
	}
	const int rc = host.HostRead(offset & ADDR48, in_, len);
	if (rc == FW_PENDING)
		answer_ = WAITING;
	return rc;
}

// True when the read is over; *ok says how
bool FwSbp2Disk::Fetched(FwHost &host, uint64_t offset, unsigned len, bool *ok)
{
	const int rc = Get(host, offset, len);
	*ok = rc == FW_RCODE_COMPLETE;
	return rc != FW_PENDING && rc != FW_BUSY;
}

void FwSbp2Disk::SetStatus(uint64_t orb, uint8_t first, uint8_t sbp, const uint8_t *cdep, unsigned cdep_len)
{
	memset(status_, 0, sizeof status_);
	status_len_ = 8 + cdep_len;
	status_[0] = first | (uint8_t)(status_len_ / 4 - 1);
	status_[1] = sbp;
	status_[2] = (uint8_t)(orb >> 40);
	status_[3] = (uint8_t)(orb >> 32);
	fw_put_be32(status_ + 4, (uint32_t)orb);
	if (cdep_len)
		memcpy(status_ + 8, cdep, cdep_len);
}

/* --- management ORBs (SBP-2 5.1.3) ----------------------------------------- */

// The ORB is in in_
void FwSbp2Disk::Management()
{
	const uint32_t w = fw_be32(in_ + 16);
	const unsigned id = w & 0xffff;
	uint8_t sbp = 0;                                // no additional information
	function_ = w >> 16 & 15;
	reply_fifo_ = be64(in_ + 24) & ADDR48;
	response_ = be64(in_ + 8) & ADDR48;
	response_len_ = 0;
	unsigned room = fw_be32(in_ + 20) & 0xffff;
	switch (function_) {
	case 0:                                         // login
		if (id != 0) {
			sbp = 5;                                // logical unit not supported
			break;
		}
		if (logged_in_ && !reconnect_) {
			sbp = 4;                                // access denied
			break;
		}
		login_id_++;
		logged_in_ = true;
		reconnect_ = false;
		status_fifo_ = reply_fifo_;
		state_ = ST_RESET;
		orb_ = NULL_ORB;
		stats.logins++;
		memset(buf_, 0, 16);
		fw_put_be32(buf_, 16u << 16 | login_id_);
		fw_put_be32(buf_ + 4, 0xffc0u << 16 | (uint32_t)(CMD_AGENT >> 32));
		fw_put_be32(buf_ + 8, (uint32_t)CMD_AGENT);
		response_len_ = room >= 16 ? 16 : room & ~3u;
		break;
	case 1:                                         // query logins: nobody, as far as is told
		fw_put_be32(buf_, 4u << 16 | 1);
		response_len_ = 4;
		break;
	case 3:                                         // reconnect
		if (logged_in_ && id == login_id_) {
			reconnect_ = false;
			status_fifo_ = reply_fifo_;
		} else
			sbp = 4;
		break;
	case 7:                                         // logout
		if (logged_in_ && id == login_id_)
			logged_in_ = reconnect_ = false;
		else
			sbp = 9;                                // login ID not recognised
		state_ = ST_RESET;
		break;
	case 0xb: break;                                // abort task: the one in hand is done by now
	case 0xc: case 0xe: case 0xf:                   // abort task set, unit and target reset
		state_ = ST_RESET;
		orb_ = NULL_ORB;
		break;
	default:
		sbp = 2;                                    // request type not supported
	}
	SetStatus(mgmt_orb_, 1u << 6, sbp, 0, 0);
	phase_ = response_len_ ? MGMT_RESPONSE : MGMT_STATUS;
}

/* --- command ORBs (SBP-2 5.1.2) -------------------------------------------- */

int FwSbp2Disk::Sense(uint8_t key, uint8_t asc, uint8_t ascq)
{
	sense_[0] = key; sense_[1] = asc; sense_[2] = ascq;
	return 2;                                       // CHECK CONDITION
}

// Starts a SCSI command: sets what is to be moved and returns the status it
// has if that goes well
int FwSbp2Disk::Scsi(const uint8_t *cdb)
{
	uint8_t *r = buf_;
	unsigned n = 0, want = 0;
	uint32_t count = 0;
	bool write = false;
	memset(r, 0, 64);

	switch (cdb[0]) {
	case 0x00: case 0x1b: case 0x1e: case 0x2f: case 0x35:  // ready, start/stop, removal, verify, flush
		if (cdb[0] == 0x35 && writable_ && !flush(fd_))
			return Sense(3, 0x0c, 0);
		return 0;
	case 0x03:                                      // REQUEST SENSE
		r[0] = 0x70; r[2] = sense_[0]; r[7] = 10; r[12] = sense_[1]; r[13] = sense_[2];
		memset(sense_, 0, sizeof sense_);
		n = 18; want = cdb[4];
		break;
	case 0x12:                                      // INQUIRY
		if (cdb[1] & 1)
			return Sense(5, 0x24, 0);
		r[2] = 2; r[3] = 2; r[4] = 31;
		memcpy(r + 8, "COPLAND FireWire Disk   1.0 ", 28);
		n = 36; want = cdb[4];
		break;
	case 0x25:                                      // READ CAPACITY
		fw_put_be32(r, blocks_ - 1);
		fw_put_be32(r + 4, BLOCK);
		n = want = 8;
		break;
	case 0x1a: case 0x5a: {                         // MODE SENSE: the header and one block descriptor
		const bool ten = cdb[0] == 0x5a;
		const unsigned h = ten ? 8 : 4;
		n = h + 8;
		r[ten ? 1 : 0] = (uint8_t)(n - (ten ? 2 : 1));
		r[ten ? 3 : 2] = writable_ ? 0 : 0x80;
		r[h - 1] = 8;
		fw_put_be32(r + h, blocks_ > 0xffffff ? 0 : blocks_);
		fw_put_be32(r + h + 4, BLOCK);
		want = ten ? (unsigned)(cdb[7] << 8 | cdb[8]) : cdb[4];
		break;
	}
	case 0x0a: write = true; /* fall through */
	case 0x08:
		lba_ = (uint32_t)(cdb[1] & 0x1f) << 16 | cdb[2] << 8 | cdb[3];
		count = cdb[4] ? cdb[4] : 256;
		goto transfer;
	case 0x2a: case 0x2e: write = true; /* fall through */
	case 0x28:
		lba_ = fw_be32(cdb + 2);
		count = cdb[7] << 8 | cdb[8];
		goto transfer;
	default:
		return Sense(5, 0x20, 0);                   // no such command
	}
	total_ = n < want ? n : want;
	buf_len_ = total_;
	to_mac_ = true;
	return 0;

transfer:
	if (lba_ > blocks_ || count > blocks_ - lba_)
		return Sense(5, 0x21, 0);                   // beyond the end
	if (write && !writable_)
		return Sense(7, 0x27, 0);                   // write protected
	if (count && !(flags_ & 1u << 27) != write)
		return Sense(5, 0x24, 0);                   // the ORB's direction is the other way
	(write ? stats.writes : stats.reads)++;
	total_ = count * BLOCK;                         // at most 65535 blocks: 32 MB
	disk_data_ = true;
	to_mac_ = !write;
	return 0;
}

// The ORB is in in_
void FwSbp2Disk::Command()
{
	stats.orbs++;
	doorbell_ = false;                              // the next pointer is read again after the work
	desc_ = be64(in_ + 8) & ADDR48;
	flags_ = fw_be32(in_ + 16);
	disk_data_ = false;
	pos_ = total_ = buf_start_ = buf_len_ = 0;
	seg_start_ = entry_ = 0;
	const bool table = flags_ & 1u << 19;
	seg_len_ = table ? 0 : flags_ & 0xffff;
	seg_base_ = desc_;
	uint8_t cdb[12];
	memcpy(cdb, in_ + 20, sizeof cdb);
	scsi_ = 0;
	if ((flags_ >> 29 & 3) == 0)                    // otherwise a dummy ORB
		scsi_ = fd_ < 0 ? Sense(2, 0x3a, 0) : Scsi(cdb);
	if (scsi_)
		total_ = 0;
	phase_ = MOVE;
}

// Moves the next piece of the command's data. Returns false to wait.
bool FwSbp2Disk::Move(FwHost &host)
{
	if (pos_ == total_) {
		phase_ = NEXT;
		return true;
	}
	bool ok;
	if (pos_ - seg_start_ >= seg_len_) {            // the next page table entry
		if (!(flags_ & 1u << 19) || entry_ >= (flags_ & 0xffff)) {
			scsi_ = -1;                             // less room than data
			phase_ = NEXT;
			return true;
		}
		if (!Fetched(host, desc_ + entry_ * 8, 8, &ok))
			return false;
		if (!ok) {
			scsi_ = -1;
			phase_ = NEXT;
			return true;
		}
		seg_start_ += seg_len_;
		seg_len_ = fw_be32(in_) >> 16;
		seg_base_ = be64(in_) & ADDR48;
		entry_++;
		return true;
	}
	if (disk_data_ && pos_ - buf_start_ >= buf_len_) {      // the next piece of the image
		buf_start_ = pos_;
		buf_len_ = total_ - pos_ < sizeof buf_ ? total_ - pos_ : (uint32_t)sizeof buf_;
		if (to_mac_ && pread(fd_, buf_, buf_len_, (off_t)lba_ * BLOCK + pos_) != (ssize_t)buf_len_) {
			scsi_ = Sense(3, 0x11, 0);
			phase_ = NEXT;
			return true;
		}
	}
	uint32_t n = 4u << (flags_ >> 20 & 15);         // max_payload
	if (n > FW_MAX_PAYLOAD) n = FW_MAX_PAYLOAD;
	if (n > seg_start_ + seg_len_ - pos_) n = seg_start_ + seg_len_ - pos_;
	if (n > buf_start_ + buf_len_ - pos_) n = buf_start_ + buf_len_ - pos_;
	const uint64_t at = seg_base_ + (pos_ - seg_start_);
	if (to_mac_) {
		const int rc = host.HostWrite(at, buf_ + (pos_ - buf_start_), n);
		if (rc == FW_BUSY)
			return false;
		ok = rc == FW_RCODE_COMPLETE;
	} else {
		if (!Fetched(host, at, n, &ok))
			return false;
		if (ok)
			memcpy(buf_ + (pos_ - buf_start_), in_, n);
	}
	if (!ok) {
		scsi_ = -1;
		phase_ = NEXT;
		return true;
	}
	pos_ += n;
	if (!to_mac_ && pos_ == buf_start_ + buf_len_ &&
	    pwrite(fd_, buf_, buf_len_, (off_t)lba_ * BLOCK + buf_start_) != (ssize_t)buf_len_) {
		scsi_ = Sense(3, 0x0c, 0);
		phase_ = NEXT;
	}
	return true;
}

// The command is done and next_ is the ORB after it, if there is one
void FwSbp2Disk::Finish()
{
	const uint64_t orb = orb_;
	const bool more = !(next_ & NULL_ORB);
	const uint8_t src = more ? 0 : 1u << 6;
	phase_ = STATUS;
	if (scsi_ < 0) {
		stats.errors++;
		state_ = ST_DEAD;
		SetStatus(orb, src | 1u << 4 | 1u << 3, 0, 0, 0);   // transport failure, dead
		return;
	}
	if (scsi_ > 0) {
		// A failed command stops the agent: the Mac resets it (SBP-2 9.3)
		uint8_t s[24] = { (uint8_t)scsi_, sense_[0], sense_[1], sense_[2] };
		state_ = ST_DEAD;
		SetStatus(orb, src | 1u << 3, 0, s, sizeof s);
		return;
	}
	if (more)
		orb_ = next_ & ADDR48;
	else
		state_ = ST_SUSPENDED;
	if (flags_ >> 31)                               // notify
		SetStatus(orb, src, 0, 0, 0);
	else
		phase_ = IDLE;
}

/* --- the disk's program ---------------------------------------------------- */

bool FwSbp2Disk::Step(FwHost &host)
{
	bool ok;
	int rc;
	switch (phase_) {
	case IDLE:
		if (answer_ == WAITING)                     // to a command that was dropped
			return false;
		answer_ = NONE;
		if (mgmt_pending_)
			phase_ = MGMT_FETCH;
		else if (!logged_in_ || reconnect_)
			return false;
		else if (state_ == ST_ACTIVE)
			phase_ = ORB_FETCH;
		else if (state_ == ST_SUSPENDED && doorbell_) {
			doorbell_ = false;
			phase_ = ORB_LINK;
		} else
			return false;
		return true;
	case MGMT_FETCH:
		if (!Fetched(host, mgmt_orb_, 32, &ok))
			return false;
		mgmt_pending_ = false;
		if (ok)
			Management();
		else {
			stats.errors++;
			phase_ = IDLE;
		}
		return true;
	case MGMT_RESPONSE:
		rc = host.HostWrite(response_, buf_, response_len_);
		if (rc == FW_BUSY)
			return false;
		if (rc != FW_RCODE_COMPLETE) {
			stats.errors++;
			if (function_ == 0)
				logged_in_ = false;
			phase_ = IDLE;
		} else
			phase_ = MGMT_STATUS;
		return true;
	case MGMT_STATUS:
	case STATUS:
		rc = host.HostWrite(phase_ == STATUS ? status_fifo_ : reply_fifo_, status_, status_len_);
		if (rc == FW_BUSY)
			return false;
		if (rc != FW_RCODE_COMPLETE)
			stats.errors++;
		phase_ = IDLE;
		return true;
	case ORB_LINK:                                  // the doorbell: has the last ORB a next one now?
		if (!Fetched(host, orb_, 8, &ok))
			return false;
		phase_ = IDLE;
		if (ok && !(be64(in_) & NULL_ORB)) {
			orb_ = be64(in_) & ADDR48;
			state_ = ST_ACTIVE;
		}
		return true;
	case ORB_FETCH:
		if (!Fetched(host, orb_, 32, &ok))
			return false;
		if (ok)
			Command();
		else {
			stats.errors++;
			state_ = ST_DEAD;
			SetStatus(orb_, 1u << 6 | 1u << 4 | 1u << 3, 0, 0, 0);
			phase_ = STATUS;
		}
		return true;
	case MOVE:
		return Move(host);
	case NEXT:
		if (!Fetched(host, orb_, 8, &ok))
			return false;
		next_ = ok ? be64(in_) : NULL_ORB;
		Finish();
		return true;
	}
	return false;
}

bool FwSbp2Disk::Poll(FwHost &host)
{
	bool moved = false;
	// The bound is one command's worth: the Mac's own packets get their turn
	for (unsigned n = 0; n < 64 && Step(host); n++)
		moved = true;
	return moved;
}
