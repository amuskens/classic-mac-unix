/*
 *  fw_sbp2_disk.h - a FireWire hard disk (SBP-2) backed by an image file
 *
 *  Part of Copland Classic (GPL v2 or later).
 */

#ifndef FW_SBP2_DISK_H
#define FW_SBP2_DISK_H

#include "fw_bus.h"

class FwSbp2Disk : public FwNode {
public:
	FwSbp2Disk();
	~FwSbp2Disk();
	// A raw image, or a whole disk of the host's (/dev/rdiskN on macOS,
	// /dev/sdX on Linux) that the host has not mounted. Whole 512-byte
	// blocks. Returns false with errno set.
	bool Open(const char *path, bool writable);
	void Close();

	int Read(uint64_t offset, void *buf, size_t len);
	int Write(uint64_t offset, const void *buf, size_t len);
	void BusReset();
	void HostReadDone(int rc, const void *data, size_t len);
	bool Poll(FwHost &host);

	uint32_t blocks() const { return blocks_; }
	struct Stats { uint32_t logins, orbs, reads, writes, errors; } stats;

private:
	int fd_;
	bool writable_;
	uint32_t blocks_;
	uint32_t rom_[64];
	unsigned rom_quads_;

	// What the disk is doing. Each phase makes at most one transaction with
	// the Mac at a time and is entered again when its answer is there.
	enum Phase {
		IDLE,
		MGMT_FETCH, MGMT_RESPONSE, MGMT_STATUS,
		ORB_FETCH, ORB_LINK, MOVE, NEXT, STATUS
	} phase_;
	enum { NONE, WAITING, ARRIVED } answer_;
	int answer_rc_;
	uint8_t in_[FW_MAX_PAYLOAD];    // the answer

	uint32_t split_hi_, split_lo_, busy_timeout_;      // core registers the Mac sets

	bool mgmt_pending_;
	uint64_t mgmt_orb_, response_, reply_fifo_;
	unsigned function_, response_len_;
	bool logged_in_, reconnect_;
	uint16_t login_id_;
	uint64_t status_fifo_;

	enum { ST_RESET, ST_ACTIVE, ST_SUSPENDED, ST_DEAD } state_;
	uint64_t orb_;              // the ORB to fetch, or (suspended) the last one done
	bool doorbell_;
	uint8_t sense_[3];          // key, ASC, ASCQ kept for REQUEST SENSE

	// The command being done
	uint32_t flags_;
	uint64_t desc_;
	int scsi_;                  // SCSI status; -1: its data could not be moved
	bool disk_data_, to_mac_;
	uint32_t lba_, pos_, total_;        // bytes moved, bytes to move
	uint32_t seg_start_, seg_len_, entry_;
	uint64_t seg_base_;
	uint64_t next_;
	uint32_t buf_start_, buf_len_;      // what buf_ holds of the data
	uint8_t buf_[32 * 512];

	uint8_t status_[32];
	unsigned status_len_;

	void BuildRom();
	int Get(FwHost &host, uint64_t offset, unsigned len);
	bool Fetched(FwHost &host, uint64_t offset, unsigned len, bool *ok);
	void SetStatus(uint64_t orb, uint8_t first, uint8_t sbp, const uint8_t *cdep, unsigned cdep_len);
	bool Step(FwHost &host);
	void Management();
	void Command();
	bool Move(FwHost &host);
	void Finish();
	int Scsi(const uint8_t *cdb);
	int Sense(uint8_t key, uint8_t asc, uint8_t ascq);
};

#endif
