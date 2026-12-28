/*
 *  fw_linux.h - a device on a real FireWire bus, for the Mac's emulated one
 *
 *  Linux's firewire-core gives programs each device as /dev/fwN. This node
 *  passes on what the Mac asks of the device, what the device asks of the
 *  Mac, and the isochronous packets both ways. The two buses stay two: each
 *  has its own node numbers, resets and channel reservations.
 *
 *  Part of Copland OS (GPL v2 or later).
 */

#ifndef FW_LINUX_H
#define FW_LINUX_H

#include "fw_bus.h"

class FwLinuxNode : public FwNode {
public:
	FwLinuxNode();
	~FwLinuxNode() { Close(); }

	// PATH is /dev/fwN, or "auto" for the first device that is not this
	// computer itself. DELAY_MS is how much audio is kept in hand on the way
	// to the device. The device need not be there yet.
	void Configure(const char *path, unsigned delay_ms);

	// What has happened to the bus since the last call
	enum Change { NONE, PLUGGED, UNPLUGGED, RESET };
	Change Service();       // before the controller's Tick()
	void Flush();           // after it
	bool Present() const { return fd_ >= 0; }

	// Nanoseconds that run at the pace of the real bus's cycle timer
	uint64_t Clock();

	int Read(uint64_t offset, void *buf, size_t len);
	int Write(uint64_t offset, const void *buf, size_t len);
	int Lock(uint64_t offset, unsigned ext, const void *arg, size_t len, void *old, size_t *old_len);
	void HostReadDone(int rc, const void *data, size_t len);
	void BusReset();
	bool Poll(FwHost &host);
	void IsoReceive(uint32_t cycle, const FwIsoPacket &p);
	bool IsoSend(uint32_t cycle, unsigned n, FwIsoPacket *p, void *buf);
	void IsoListen(uint64_t channels);

	struct Stats {
		uint32_t requests, failed, from_device, refused, late_us;       // late_us: the slowest answer
		uint32_t sent, received;                // isochronous packets, handed over
		uint32_t underruns, send_dropped, receive_dropped;
	} stats;

private:
	enum { SLOTS = 512, SLOT = 4096, STREAMS = 4, INBOX = 32, RANGES = 24 };
	struct Stream {
		int fd, channel;
		uint8_t *map;
		uint32_t queued, completed, taken;      // packets since the start
		// to the device
		uint32_t pending, offset, last, idle, fresh, waited;
		uint32_t control[SLOTS];
		bool begun, holding;
		// from the device
		uint32_t header[SLOTS];
		uint16_t stamp[SLOTS];
		bool anchored;
		uint32_t mac0;
		uint16_t bus0, before;
	};
	struct Request {
		uint64_t offset;
		uint32_t handle, len;
		bool read;
		uint8_t data[FW_MAX_PAYLOAD];
	};

	char path_[64], name_[32];
	unsigned delay_;                        // cycles
	int fd_;
	uint32_t card_, generation_, local_id_, device_id_;
	uint64_t next_try_ns_;
	bool reset_, gone_;

	uint64_t closure_;                      // of the request under way
	bool answered_;
	uint32_t rcode_, answer_len_;
	uint8_t answer_[FW_MAX_PAYLOAD];

	Request inbox_[INBOX];
	unsigned in_head_, in_count_;
	bool reading_;                          // the Mac has yet to answer the first of them

	struct { uint64_t start, end; } range_[RANGES];
	unsigned ranges_;
	uint64_t half_offset_;                  // an address sent in two quadlets: where the second goes
	uint32_t half_;

	Stream tx_[STREAMS], rx_[STREAMS];
	unsigned scan_, step_, last_step_, unsettled_;     // cycles in this tick and the one before

	int64_t clock_local_, clock_bus_, clock_offset_, clock_freq_, clock_rate_;
	uint32_t clock_last_;
	uint64_t clock_real_, clock_next_;
	bool clock_set_;

	bool Open();
	bool Try(const char *path, bool any);
	void Close();
	void Events(int fd, Stream *s, bool to_device);
	int Transact(uint32_t tcode, uint64_t offset, const void *data, uint32_t len);
	void Respond(uint32_t handle, uint32_t rcode, const void *data, uint32_t len);
	void Expect(uint64_t offset);
	void Translate(uint64_t offset, uint8_t *data, size_t len);
	bool OpenStream(Stream &s, bool to_device, unsigned channel, unsigned speed);
	void CloseStream(Stream &s);
	void Skip(Stream &s, unsigned n);
	void Submit(Stream &s);
	void Refill(Stream &s);
	// The controller makes up at most 64 cycles a tick; fewer: it has caught up
	enum { BEHIND = 56 };
	bool Settled() const { return (step_ < BEHIND && last_step_ < BEHIND) || unsettled_ > 50; }
	void SampleClock();
};

#endif
