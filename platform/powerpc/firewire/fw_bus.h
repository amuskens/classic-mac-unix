/*
 *  fw_bus.h - what a device on the PowerPC Mac's FireWire bus looks like to
 *  the emulated controller (fw_ohci.cpp)
 *
 *  The controller owns the bus: it numbers the nodes, resets the bus and
 *  carries packets. A device implements FwNode. Everything runs under the
 *  controller's lock; a device must not block for long.
 *
 *  Part of Copland Classic (GPL v2 or later).
 */

#ifndef FW_BUS_H
#define FW_BUS_H

#include <stddef.h>
#include <stdint.h>

// IEEE 1394 response codes
enum {
	FW_RCODE_COMPLETE = 0, FW_RCODE_CONFLICT = 4, FW_RCODE_DATA_ERROR = 5,
	FW_RCODE_TYPE_ERROR = 6, FW_RCODE_ADDRESS_ERROR = 7
};

// Extended transaction codes of a lock request
enum { FW_LOCK_MASK_SWAP = 1, FW_LOCK_COMPARE_SWAP = 2, FW_LOCK_FETCH_ADD = 3 };

#define FW_MAX_PAYLOAD  2048u               // S400
#define FW_MAX_ISO      4096u               // isochronous, S400
#define FW_CSR_BASE     0xfffff0000000ull   // initial register space
#define FW_CONFIG_ROM   0xfffff0000400ull

// What FwHost can answer besides an rcode
enum {
	FW_FAILED = -1,         // the Mac did not take the packet, or never answered it
	FW_PENDING = -2,        // software in the Mac must answer: FwNode::HostReadDone() follows
	FW_BUSY = -3            // no room just now: try again at the next Poll()
};

// The way back from a device to the Mac. Data is in bus order (the first
// byte on the wire first). A device has at most one read pending.
class FwHost {
public:
	virtual ~FwHost() {}
	virtual int HostRead(uint64_t offset, void *buf, size_t len) = 0;
	virtual int HostWrite(uint64_t offset, const void *buf, size_t len) = 0;
};

// One isochronous packet. Data is in bus order; len does not count padding.
struct FwIsoPacket {
	uint8_t channel, tag, sy;
	uint8_t speed;          // 0: S100, 1: S200, 2: S400
	uint16_t len;           // at most FW_MAX_ISO
	const void *data;
};

class FwNode {
public:
	virtual ~FwNode() {}
	virtual int Read(uint64_t offset, void *buf, size_t len) = 0;
	virtual int Write(uint64_t offset, const void *buf, size_t len) = 0;
	// arg and data as in the packet; the old value goes to `old`, its size to *old_len
	virtual int Lock(uint64_t offset, unsigned ext, const void *arg, size_t len, void *old, size_t *old_len)
	{ (void)offset; (void)ext; (void)arg; (void)len; (void)old; *old_len = 0; return FW_RCODE_ADDRESS_ERROR; }
	virtual void BusReset() {}              // a pending read is forgotten
	// The answer to a HostRead that was pending; rc is an rcode or FW_FAILED
	virtual void HostReadDone(int rc, const void *data, size_t len) { (void)rc; (void)data; (void)len; }
	// Work that a write started. Called after the write has been acknowledged.
	// Returns true if it did something.
	virtual bool Poll(FwHost &host) { (void)host; return false; }

	// Isochronous traffic. `cycle` is what the cycle timer reads at the
	// start of the bus cycle (seconds, 8 kHz cycles, no ticks). Cycles come
	// in order, a few at a time, somewhat later than they are due.
	// IsoActive: the device sends, whether or not a context of the Mac runs.
	virtual bool IsoActive() const { return false; }
	virtual void IsoReceive(uint32_t cycle, const FwIsoPacket &p) { (void)cycle; (void)p; }
	// The device's n-th packet of this cycle, its data put into buf
	// (FW_MAX_ISO bytes) or left where p->data points; false: no more.
	virtual bool IsoSend(uint32_t cycle, unsigned n, FwIsoPacket *p, void *buf)
	{ (void)cycle; (void)n; (void)p; (void)buf; return false; }
	// The channels the Mac's receive contexts are running for (bit n: channel
	// n). Called at a tick when the set has changed, and after an Attach().
	virtual void IsoListen(uint64_t channels) { (void)channels; }
};

static inline uint32_t fw_be32(const void *p)
{
	const uint8_t *b = (const uint8_t *)p;
	return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}
static inline void fw_put_be32(void *p, uint32_t v)
{
	uint8_t *b = (uint8_t *)p;
	b[0] = v >> 24; b[1] = v >> 16; b[2] = v >> 8; b[3] = v;
}

#endif
