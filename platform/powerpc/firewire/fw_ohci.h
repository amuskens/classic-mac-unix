/*
 *  fw_ohci.h - an OHCI 1394 (FireWire) controller for the PowerPC Mac
 *
 *  The registers, the PHY, bus resets with their self-ID packets, and the
 *  four asynchronous and eight isochronous DMA contexts, written from the
 *  1394 Open Host Controller Interface specification 1.1 and IEEE 1394a.
 *  Isochronous reception has no dual-buffer mode.
 *
 *  It shows itself as a plain PCI card (Texas Instruments TSB12LV26), so
 *  that Mac OS 9's driver, which matches any controller of PCI class
 *  0c0010, takes none of its paths for Apple's own chips.
 *
 *  No SheepStation header is used, so the tests build without it. Called
 *  under the caller's lock; no malloc on any path.
 *
 *  Part of Copland Classic (GPL v2 or later).
 */

#ifndef FW_OHCI_H
#define FW_OHCI_H

#include "fw_bus.h"

#define FW_PCI_VENDOR    0x104Cu
#define FW_PCI_DEVICE    0x8020u
#define FW_PCI_CLASS     0x0C0010u
#define FW_PCI_DEV       0x0Cu          // slot; INTA goes to OpenPIC source 0x1b
#define FW_BAR0_BASE     0x8B000000u
#define FW_BAR0_SIZE     0x00001000u

struct FwContext {
	uint32_t control;       // run, wake, dead, active, speed, event
	uint32_t command_ptr;
	uint32_t last;          // descriptor whose branch is read again on wake; 0: none
	uint32_t match;         // isochronous receive only
	// Isochronous only; `last` is then the address of the pointer itself
	uint32_t used;          // buffer fill: bytes in the current buffer
	uint64_t start;         // nothing happens up to and including this cycle
};

class FwOhci : public FwHost {
public:
	typedef int (*MemoryFn)(void *opaque, uint32_t addr, void *buf, size_t len, int write);
	typedef void (*IrqFn)(void *opaque, bool asserted);
	typedef uint64_t (*ClockFn)(void *opaque);
	// One finished request: NAME, the offset, the length, and the event or rcode
	typedef void (*TraceFn)(const char *name, uint64_t offset, unsigned len, int result, const void *data);

	FwOhci() : memory_(0), memory_opaque_(0), irq_(0), irq_opaque_(0), clock_(0), clock_opaque_(0), trace_(0), node_(0), stats() { PowerOn(); }

	void Bind(MemoryFn memory, void *mo, IrqFn irq, void *io, ClockFn clock, void *co)
	{ memory_ = memory; memory_opaque_ = mo; irq_ = irq; irq_opaque_ = io; clock_ = clock; clock_opaque_ = co; }
	void SetTrace(TraceFn f) { trace_ = f; }
	// The one device on the bus, or NULL. Plugging and unplugging resets the bus.
	void Attach(FwNode *node);
	void PowerOn();

	// Offsets from BAR0; values as the little-endian register holds them
	uint32_t ReadReg(uint32_t off);
	void WriteReg(uint32_t off, uint32_t v);

	void Tick();            // about once a millisecond: bus resets, the cycle timer's events

	int HostRead(uint64_t offset, void *buf, size_t len);
	int HostWrite(uint64_t offset, const void *buf, size_t len);

	struct Stats {
		uint32_t bus_resets, requests, responses, no_node, to_host, to_host_physical,
		         dropped, dma_errors, unknown_tcode, iso_starts,
		         iso_sent, iso_received, iso_dropped, iso_lost_cycles;
	};

private:
	enum { AT_REQ, AT_RSP, AR_REQ, AR_RSP };
	enum { N_IT = 4, N_IR = 4 };
	MemoryFn memory_; void *memory_opaque_;
	IrqFn irq_; void *irq_opaque_;
	ClockFn clock_; void *clock_opaque_;
	TraceFn trace_;
	FwNode *node_;

	uint32_t hc_control_, link_control_, int_event_, int_mask_;
	uint32_t it_event_, it_mask_, ir_event_, ir_mask_;
	uint32_t node_id_, phy_control_, self_id_buf_, self_id_count_;
	uint32_t bus_options_, guid_hi_, guid_lo_, rom_hdr_, rom_map_, at_retries_, fairness_;
	uint32_t csr_data_, csr_compare_, csr_control_, csr_[4];
	uint32_t areq_hi_, areq_lo_, preq_hi_, preq_lo_, multi_hi_, multi_lo_, phys_upper_;
	uint32_t init_bw_, init_ch_hi_, init_ch_lo_;
	uint8_t phy_[8];
	uint8_t generation_;
	bool reset_pending_, irq_level_, busy_;
	uint8_t label_;             // of the device's last request
	bool read_pending_;
	uint64_t read_since_ns_;
	uint64_t cycle_base_ns_, last_seconds_;
	uint64_t iso_cycle_;        // the last bus cycle that was carried out
	uint64_t listening_;        // what the device was last told of the Mac's channels
	FwContext as_[4], it_[N_IT], ir_[N_IR];

public:
	Stats stats;

private:

	bool Mem(uint32_t addr, void *buf, size_t len, int write);
	bool Quads(uint32_t addr, uint32_t *q, unsigned n);
	bool PutQuad(uint32_t addr, uint32_t v);
	void SoftReset();
	void UpdateIrq();
	void Raise(uint32_t bits) { int_event_ |= bits; UpdateIrq(); }
	void Unrecoverable(FwContext &c, unsigned event = 6 /* evt_descriptor_read */);
	uint32_t CycleTimer();
	uint8_t PhyRead(unsigned reg);
	void PhyWrite(unsigned reg, uint8_t v);
	void BusResetNow();
	bool LinkUp() const;
	unsigned HostPhyId() const { return node_ ? 1 : 0; }
	void ContextSet(FwContext &c, uint32_t v);
	void ContextClear(FwContext &c, uint32_t v);
	void Run();
	void ReadAnswered(int rc, const void *data, unsigned len);
	bool TransmitOne(unsigned which);
	unsigned Send(unsigned which, const uint32_t *h, unsigned nh, uint8_t *data, unsigned len);
	bool Receive(unsigned which, const uint32_t *h, unsigned nh, const void *data, unsigned len, unsigned event);
	uint32_t Room(const FwContext &c);

	uint64_t CycleCount();
	void IsoSet(FwContext &c, uint32_t v, uint32_t match_enable);
	void IsoClear(FwContext &c, uint32_t v, uint32_t match_enable, uint32_t &events, unsigned n);
	void Listen();
	void RunCycles();
	bool Cycle(uint64_t cycle, bool lost);
	bool Due(FwContext &c, uint32_t match_enable, uint32_t match, uint64_t cycle);
	bool Follow(FwContext &c, uint32_t pointer);
	void IsoSkip(unsigned n);
	void IsoTransmit(unsigned n, uint32_t timer);
	void IsoArrived(uint64_t cycle, uint32_t timer, const FwIsoPacket &p);
	void IsoPacketPerBuffer(unsigned n, uint32_t stamp, const FwIsoPacket &p);
	void IsoBufferFill(unsigned n, uint32_t stamp, const FwIsoPacket &p);
};

#endif
