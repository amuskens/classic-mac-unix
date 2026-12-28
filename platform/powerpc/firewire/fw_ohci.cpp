/*
 *  fw_ohci.cpp - an OHCI 1394 (FireWire) controller for the PowerPC Mac
 *  (see fw_ohci.h). Section numbers are those of the OHCI 1.1 specification.
 *
 *  Part of Copland Classic (GPL v2 or later).
 */

#include "fw_ohci.h"
#include <string.h>

// IntEvent (6.1)
enum {
	INT_REQ_TX = 1u << 0, INT_RSP_TX = 1u << 1, INT_ARRQ = 1u << 2, INT_ARRS = 1u << 3,
	INT_RQPKT = 1u << 4, INT_RSPKT = 1u << 5, INT_ISO_TX = 1u << 6, INT_ISO_RX = 1u << 7,
	INT_SELFID2 = 1u << 15, INT_SELFID = 1u << 16, INT_BUS_RESET = 1u << 17, INT_PHY = 1u << 19,
	INT_CYCLE_SYNCH = 1u << 20, INT_CYCLE_64 = 1u << 21, INT_CYCLE_LOST = 1u << 22, INT_UNRECOVERABLE = 1u << 24,
	INT_PHY_REG = 1u << 26, INT_MASTER = 1u << 31
};
// HCControl (5.7)
enum { HC_SOFT_RESET = 1u << 16, HC_LINK_ENABLE = 1u << 17, HC_LPS = 1u << 19, HC_NO_SWAP = 1u << 30 };
// LinkControl (5.10)
enum { LC_RCV_SELFID = 1u << 9, LC_CYCLE_TIMER = 1u << 20, LC_CYCLE_MASTER = 1u << 21 };
// ContextControl (3.1)
enum { CC_RUN = 1u << 15, CC_WAKE = 1u << 12, CC_DEAD = 1u << 11, CC_ACTIVE = 1u << 10 };
enum { IT_MATCH = 1u << 31 };                                   // 9.2.2
enum { IR_FILL = 1u << 31, IR_HEADER = 1u << 30, IR_MATCH = 1u << 29, IR_MULTI = 1u << 28, IR_DUAL = 1u << 27 };   // 10.3.2
// Events (3.1.1); 0x10 + n is the ack code n
enum { EVT_LONG_PACKET = 2, EVT_MISSING_ACK = 3, EVT_DESC_READ = 6, EVT_DATA_READ = 7, EVT_DATA_WRITE = 8,
       EVT_BUS_RESET = 9, EVT_TCODE = 0x0b, EVT_UNKNOWN = 0x0e,
       EVT_ACK_COMPLETE = 0x11, EVT_ACK_PENDING = 0x12, EVT_ACK_TYPE = 0x1e };
// Transaction codes
enum { TC_WRITE_QUAD = 0, TC_WRITE_BLOCK = 1, TC_WRITE_RSP = 2, TC_READ_QUAD = 4, TC_READ_BLOCK = 5,
       TC_READ_QUAD_RSP = 6, TC_READ_BLOCK_RSP = 7, TC_LOCK = 9, TC_ISO = 10, TC_LOCK_RSP = 11, TC_PHY = 14 };

static inline uint32_t le32(uint32_t v)
{
	const uint8_t *b = (const uint8_t *)&v;
	return b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}

/* --- memory and interrupts ------------------------------------------------ */

bool FwOhci::Mem(uint32_t addr, void *buf, size_t len, int write)
{
	if (len == 0)
		return true;
	if (memory_ && memory_(memory_opaque_, addr, buf, len, write) == 0)
		return true;
	stats.dma_errors++;
	return false;
}

bool FwOhci::Quads(uint32_t addr, uint32_t *q, unsigned n)
{
	if (!Mem(addr, q, n * 4, 0))
		return false;
	for (unsigned i = 0; i < n; i++)
		q[i] = le32(q[i]);
	return true;
}

bool FwOhci::PutQuad(uint32_t addr, uint32_t v)
{
	v = le32(v);
	return Mem(addr, &v, 4, 1);
}

void FwOhci::UpdateIrq()
{
	// isochTx and isochRx follow their own registers (6.3, 6.4)
	int_event_ = (int_event_ & ~(INT_ISO_TX | INT_ISO_RX)) |
	             ((it_event_ & it_mask_) ? (uint32_t)INT_ISO_TX : 0u) | ((ir_event_ & ir_mask_) ? (uint32_t)INT_ISO_RX : 0u);
	const bool level = (int_mask_ & INT_MASTER) && (int_event_ & int_mask_ & ~INT_MASTER);
	if (level != irq_level_) {
		irq_level_ = level;
		if (irq_)
			irq_(irq_opaque_, level);
	}
}

void FwOhci::Unrecoverable(FwContext &c, unsigned event)
{
	c.control = (c.control & ~(CC_ACTIVE | 0x1fu)) | CC_DEAD | event;
	Raise(INT_UNRECOVERABLE);
}

/* --- resets --------------------------------------------------------------- */

void FwOhci::PowerOn()
{
	generation_ = 0;
	reset_pending_ = false;
	busy_ = false;
	irq_level_ = false;
	label_ = 0;
	read_pending_ = false;
	read_since_ns_ = 0;
	memset(phy_, 0, sizeof phy_);
	phy_[1] = 0x3f;                         // gap count
	phy_[4] = 0xc0;                         // link active, contender
	phy_control_ = 0;
	node_id_ = 0;
	cycle_base_ns_ = 0;
	last_seconds_ = 0;
	iso_cycle_ = 0;
	listening_ = 0;
	guid_hi_ = 0x02434331u;                 // a locally administered identifier: no vendor's number
	guid_lo_ = 0x00000001u;
	int_event_ = int_mask_ = it_event_ = it_mask_ = ir_event_ = ir_mask_ = 0;
	SoftReset();
}

void FwOhci::SoftReset()
{
	hc_control_ = 0;
	link_control_ = 0;
	int_event_ = int_mask_ = it_event_ = it_mask_ = ir_event_ = ir_mask_ = 0;
	self_id_buf_ = self_id_count_ = 0;
	bus_options_ = 0x0000a002u;             // max_rec 2048 bytes, S400
	rom_hdr_ = rom_map_ = at_retries_ = fairness_ = 0;
	csr_data_ = csr_compare_ = 0;
	csr_control_ = 1u << 31;
	init_bw_ = 0x1333;
	init_ch_hi_ = init_ch_lo_ = 0xffffffffu;
	csr_[0] = 0x3f;
	csr_[1] = init_bw_;
	csr_[2] = csr_[3] = 0xffffffffu;
	areq_hi_ = areq_lo_ = preq_hi_ = preq_lo_ = multi_hi_ = multi_lo_ = phys_upper_ = 0;
	memset(as_, 0, sizeof as_);
	memset(it_, 0, sizeof it_);
	memset(ir_, 0, sizeof ir_);
	UpdateIrq();
}

void FwOhci::Attach(FwNode *node)
{
	node_ = node;
	listening_ = 0;
	reset_pending_ = true;
}

bool FwOhci::LinkUp() const
{
	return (hc_control_ & (HC_LPS | HC_LINK_ENABLE)) == (HC_LPS | HC_LINK_ENABLE);
}

/* The bus is this controller, always the root, and at most one device below
 * it, which then has the lower number (IEEE 1394 4.3.4.1 for the packets). */
void FwOhci::BusResetNow()
{
	reset_pending_ = false;
	if (!LinkUp()) {
		// The PHY resets the bus all the same; the link learns of it when it is on
		return;
	}
	stats.bus_resets++;
	generation_++;
	const unsigned me = HostPhyId();
	node_id_ = 1u << 31 | 1u << 30 | 1u << 27 | 0xffc0u | me;
	preq_hi_ = preq_lo_ = 0;                // 5.14.2
	csr_[0] = 0x3f;
	csr_[1] = init_bw_;
	csr_[2] = init_ch_hi_;
	csr_[3] = init_ch_lo_;
	phy_[1] &= ~0x40;
	phy_[5] &= ~0x40;

	uint32_t q[5];
	unsigned n = 1;
	q[0] = (uint32_t)generation_ << 16 | (CycleTimer() >> 12 & 0xffff);
	const uint32_t gap = (uint32_t)(phy_[1] & 0x3f) << 16;
	if (node_) {
		q[n] = 0x80000000u | 0u << 24 | 1u << 22 | gap | 2u << 14 | 2u << 6;    // port 0: parent
		q[n + 1] = ~q[n];
		n += 2;
	}
	q[n] = 0x80000000u | me << 24 | (phy_[4] & 0x80 ? 1u << 22 : 0) | gap | 2u << 14 |
	       (phy_[4] & 0x40 ? 1u << 11 : 0) | (uint32_t)(phy_[4] & 7) << 8 |
	       (node_ ? 3u : 1u) << 6 | 1u << 4 | 1u << 2 | 1u << 1;
	q[n + 1] = ~q[n];
	n += 2;

	uint32_t error = 0;
	if (link_control_ & LC_RCV_SELFID)
		for (unsigned i = 0; i < n; i++)
			if (!PutQuad((self_id_buf_ & ~0x7ffu) + i * 4, q[i]))
				error = 1u << 31;
	self_id_count_ = error | (uint32_t)generation_ << 16 | n << 2;

	read_pending_ = false;
	if (node_)
		node_->BusReset();
	// The marker in the request stream (8.4.2.3)
	if (as_[AR_REQ].control & CC_RUN) {
		const uint32_t h[3] = { (uint32_t)TC_PHY << 4, 0, (uint32_t)generation_ << 16 };
		Receive(AR_REQ, h, 3, 0, 0, EVT_BUS_RESET);
	}
	Raise(INT_BUS_RESET | (link_control_ & LC_RCV_SELFID ? INT_SELFID | INT_SELFID2 : 0));
}

/* --- time ----------------------------------------------------------------- */

// 7 bits of seconds, 13 of 8 kHz cycles, 12 of 24.576 MHz ticks
uint32_t FwOhci::CycleTimer()
{
	const uint64_t now = clock_ ? clock_(clock_opaque_) - cycle_base_ns_ : 0;
	const uint64_t sec = now / 1000000000u, ns = now % 1000000000u;
	const uint64_t cyc = ns / 125000u, off = (ns % 125000u) * 3072u / 125000u;
	return (uint32_t)((sec & 0x7f) << 25 | cyc << 12 | off);
}

void FwOhci::ReadAnswered(int rc, const void *data, unsigned len)
{
	read_pending_ = false;
	if (trace_)
		trace_("the Mac answers", 0, len, rc, data);
	node_->HostReadDone(rc, data, len);
}

void FwOhci::Tick()
{
	if (read_pending_ && clock_ && clock_(clock_opaque_) - read_since_ns_ > 2000000000ull)
		ReadAnswered(FW_FAILED, 0, 0);
	if (reset_pending_)
		BusResetNow();
	if (LinkUp() && (link_control_ & LC_CYCLE_TIMER)) {
		const uint64_t sec = CycleTimer() >> 25;
		// "cycle64Seconds": bit 7 of the seconds changed
		if ((sec ^ last_seconds_) & 0x40)
			int_event_ |= INT_CYCLE_64;
		last_seconds_ = sec;
		int_event_ |= INT_CYCLE_SYNCH;
	}
	RunCycles();
	Run();
	UpdateIrq();
}

/* --- the PHY (IEEE 1394a 5B.1) -------------------------------------------- */

uint8_t FwOhci::PhyRead(unsigned reg)
{
	switch (reg) {
	case 0: return HostPhyId() << 2 | 2 | 1;        // root, cable power
	case 2: return 0xe0 | 3;                        // extended registers, 3 ports
	case 3: return 2u << 5;                         // S400
	case 8: case 9: case 10: case 11: case 12: case 13: case 14: case 15: {
		const unsigned page = phy_[7] >> 5, port = phy_[7] & 15;
		if (page == 0 && port < 3) {
			const bool there = port == 0 && node_;
			if (reg == 8)
				return there ? 0x0e : 0;                // child, connected, bias
			if (reg == 9)
				return there ? 2u << 5 : 0;
		}
		if (page == 1) {
			static const uint8_t id[8] = { 1, 0, 0x08, 0x00, 0x28, 0x43, 0x43, 0x01 };
			return id[reg - 8];
		}
		return 0;
	}
	default: return phy_[reg & 7];
	}
}

void FwOhci::PhyWrite(unsigned reg, uint8_t v)
{
	switch (reg) {
	case 1:
		phy_[1] = v;
		if (v & 0x40)
			reset_pending_ = true;
		break;
	case 4: phy_[4] = v; break;
	case 5:
		phy_[5] = (v & 0xc3) | (phy_[5] & ~v & 0x3c);   // the event bits clear when written 1
		if (v & 0x40)
			reset_pending_ = true;
		break;
	case 7: phy_[7] = v; break;
	default: break;
	}
}

/* --- registers ------------------------------------------------------------ */

static uint32_t *bank(uint32_t off, uint32_t base, uint32_t *a, uint32_t *b, uint32_t *c, uint32_t *d, bool *clear)
{
	uint32_t *p[4] = { a, b, c, d };
	const uint32_t i = (off - base) >> 2;
	*clear = i & 1;
	return p[i >> 1];
}

uint32_t FwOhci::ReadReg(uint32_t off)
{
	off &= 0xffcu;
	if (off >= 0x400) {
		const unsigned n = (off - 0x400) >> 5;
		if (n >= N_IR)
			return 0;
		switch (off & 0x1c) {
		case 0x00: case 0x04: return ir_[n].control;
		case 0x0c: return ir_[n].command_ptr;
		case 0x10: return ir_[n].match;
		}
		return 0;
	}
	if (off >= 0x200) {
		const unsigned n = (off - 0x200) >> 4;
		if (n >= N_IT)
			return 0;
		return (off & 0xc) == 0xc ? it_[n].command_ptr : (off & 8) ? 0 : it_[n].control;
	}
	if (off >= 0x180) {
		const FwContext &c = as_[(off - 0x180) >> 5];
		return (off & 0x1c) == 0xc ? c.command_ptr : (off & 0x1c) < 8 ? c.control : 0;
	}
	switch (off) {
	case 0x000: return 0x01010010u;                 // GUID ROM, OHCI 1.1
	case 0x008: return at_retries_;
	case 0x00c: return csr_data_;
	case 0x010: return csr_compare_;
	case 0x014: return csr_control_;
	case 0x018: return rom_hdr_;
	case 0x01c: return 0x31333934u;                 // "1394"
	case 0x020: return bus_options_;
	case 0x024: return guid_hi_;
	case 0x028: return guid_lo_;
	case 0x034: return rom_map_;
	case 0x040: return 0x00080028u;                 // Texas Instruments
	case 0x050: case 0x054: return hc_control_;
	case 0x064: return self_id_buf_;
	case 0x068: return self_id_count_;
	case 0x070: case 0x074: return multi_hi_;
	case 0x078: case 0x07c: return multi_lo_;
	case 0x080: return int_event_;
	case 0x084: return int_event_ & int_mask_;
	case 0x088: case 0x08c: return int_mask_;
	case 0x090: return it_event_;
	case 0x094: return it_event_ & it_mask_;
	case 0x098: case 0x09c: return it_mask_;
	case 0x0a0: return ir_event_;
	case 0x0a4: return ir_event_ & ir_mask_;
	case 0x0a8: case 0x0ac: return ir_mask_;
	case 0x0b0: return init_bw_;
	case 0x0b4: return init_ch_hi_;
	case 0x0b8: return init_ch_lo_;
	case 0x0dc: return fairness_;
	case 0x0e0: case 0x0e4: return link_control_;
	case 0x0e8: return node_id_;
	case 0x0ec: return phy_control_;
	case 0x0f0: return CycleTimer();
	case 0x100: case 0x104: return areq_hi_;
	case 0x108: case 0x10c: return areq_lo_;
	case 0x110: case 0x114: return preq_hi_;
	case 0x118: case 0x11c: return preq_lo_;
	case 0x120: return phys_upper_;
	}
	return 0;
}

void FwOhci::ContextSet(FwContext &c, uint32_t v)
{
	if ((v & CC_RUN) && !(c.control & CC_RUN)) {
		c.last = 0;
		c.control &= ~0x1fu;
	}
	c.control |= v & (CC_RUN | CC_WAKE);
	if ((c.control & CC_RUN) && !(c.control & CC_DEAD))
		c.control |= CC_ACTIVE;
}

void FwOhci::ContextClear(FwContext &c, uint32_t v)
{
	if (v & CC_RUN)
		c.control &= ~(CC_RUN | CC_ACTIVE | CC_DEAD | CC_WAKE);
}

void FwOhci::WriteReg(uint32_t off, uint32_t v)
{
	off &= 0xffcu;
	if (off >= 0x400) {
		const unsigned n = (off - 0x400) >> 5;
		if (n >= N_IR)
			return;
		FwContext &c = ir_[n];
		switch (off & 0x1c) {
		case 0x00:
			c.control |= v & 0xf8000000u;
			IsoSet(c, v, IR_MATCH);
			break;
		case 0x04:
			c.control &= ~(v & 0xf8000000u);
			IsoClear(c, v, IR_MATCH, ir_event_, n);
			break;
		case 0x0c:
			if (!(c.control & (CC_RUN | CC_ACTIVE)))
				c.command_ptr = v;
			break;
		case 0x10: c.match = v; break;
		}
		return;
	}
	if (off >= 0x200) {
		const unsigned n = (off - 0x200) >> 4;
		if (n >= N_IT)
			return;
		FwContext &c = it_[n];
		switch (off & 0xc) {
		case 0x0:
			c.control |= v & 0xffff0000u;
			IsoSet(c, v, IT_MATCH);
			break;
		case 0x4:
			c.control &= ~(v & 0xffff0000u);
			IsoClear(c, v, IT_MATCH, it_event_, n);
			break;
		case 0xc:
			if (!(c.control & (CC_RUN | CC_ACTIVE)))
				c.command_ptr = v;
			break;
		}
		return;
	}
	if (off >= 0x180) {
		FwContext &c = as_[(off - 0x180) >> 5];
		switch (off & 0x1c) {
		case 0x00: ContextSet(c, v); Run(); break;
		case 0x04: ContextClear(c, v); break;
		case 0x0c:
			if (!(c.control & (CC_RUN | CC_ACTIVE)))
				c.command_ptr = v;
			break;
		}
		return;
	}
	bool clear;
	switch (off) {
	case 0x008: at_retries_ = v; break;
	case 0x00c: csr_data_ = v; break;
	case 0x010: csr_compare_ = v; break;
	case 0x014: {                                   // 5.5.1: the bus's four shared registers
		uint32_t &r = csr_[v & 3];
		const uint32_t old = r;
		if (old == csr_compare_)
			r = csr_data_;
		csr_data_ = old;
		csr_control_ = 1u << 31 | (v & 3);
		break;
	}
	case 0x018: rom_hdr_ = v; break;
	case 0x020: bus_options_ = v; break;
	case 0x024: if (!guid_hi_) guid_hi_ = v; break;
	case 0x028: if (!guid_lo_) guid_lo_ = v; break;
	case 0x034: rom_map_ = v & ~0x3ffu; break;
	case 0x050: {
		if (v & HC_SOFT_RESET) {
			SoftReset();                            // done at once: the bit reads 0
			break;
		}
		const bool was = LinkUp();
		hc_control_ |= v & 0xe0ce0000u;
		if (!was && LinkUp())
			reset_pending_ = true;                  // the link joins the bus
		break;
	}
	case 0x054: hc_control_ &= ~(v & 0xe0cc0000u); break;
	case 0x064: self_id_buf_ = v & ~0x7ffu; break;
	case 0x070: multi_hi_ |= v; break;
	case 0x074: multi_hi_ &= ~v; break;
	case 0x078: multi_lo_ |= v; break;
	case 0x07c: multi_lo_ &= ~v; break;
	case 0x080: int_event_ |= v & 0x7fffffffu; UpdateIrq(); break;
	case 0x084:
		int_event_ &= ~v;
		UpdateIrq();
		if (v & INT_BUS_RESET)
			Run();                                  // transmission waited for this (7.2.3.1)
		break;
	case 0x088: int_mask_ |= v; UpdateIrq(); break;
	case 0x08c: int_mask_ &= ~v; UpdateIrq(); break;
	case 0x090: it_event_ |= v & ((1u << N_IT) - 1); UpdateIrq(); break;
	case 0x094: it_event_ &= ~v; UpdateIrq(); break;
	case 0x098: it_mask_ |= v & ((1u << N_IT) - 1); UpdateIrq(); break;
	case 0x09c: it_mask_ &= ~v; UpdateIrq(); break;
	case 0x0a0: ir_event_ |= v & ((1u << N_IR) - 1); UpdateIrq(); break;
	case 0x0a4: ir_event_ &= ~v; UpdateIrq(); break;
	case 0x0a8: ir_mask_ |= v & ((1u << N_IR) - 1); UpdateIrq(); break;
	case 0x0ac: ir_mask_ &= ~v; UpdateIrq(); break;
	case 0x0b0: init_bw_ = v & 0x1fff; break;
	case 0x0b4: init_ch_hi_ = v; break;
	case 0x0b8: init_ch_lo_ = v; break;
	case 0x0dc: fairness_ = v & 0xff; break;
	case 0x0e0: link_control_ |= v & 0x00700640u; break;
	case 0x0e4: link_control_ &= ~(v & 0x00700640u); break;
	case 0x0e8: node_id_ = (node_id_ & ~0xffc0u) | (v & 0xffc0u); break;
	case 0x0ec: {
		const unsigned reg = v >> 8 & 15;
		if (v & 1u << 15) {
			phy_control_ = 1u << 31 | reg << 24 | (uint32_t)PhyRead(reg) << 16 | reg << 8;
			Raise(INT_PHY_REG);
		} else if (v & 1u << 14) {
			PhyWrite(reg, v & 0xff);
			phy_control_ = (phy_control_ & 0x8fff0000u) | reg << 8 | (v & 0xff);
		}
		break;
	}
	case 0x0f0: {
		if (clock_) {
			const uint64_t ns = (uint64_t)(v >> 25) * 1000000000u + (uint64_t)(v >> 12 & 0x1fff) * 125000u;
			cycle_base_ns_ = clock_(clock_opaque_) - ns;
			last_seconds_ = v >> 25;
			iso_cycle_ = CycleCount();
			for (unsigned i = 0; i < N_IT; i++) it_[i].start = 0;
			for (unsigned i = 0; i < N_IR; i++) ir_[i].start = 0;
		}
		break;
	}
	case 0x120: phys_upper_ = v; break;
	default:
		if (off >= 0x100 && off < 0x120) {
			uint32_t *r = bank(off, 0x100, &areq_hi_, &areq_lo_, &preq_hi_, &preq_lo_, &clear);
			*r = clear ? *r & ~v : *r | v;
		}
	}
}

/* --- transmit (7) --------------------------------------------------------- */

void FwOhci::Run()
{
	if (busy_)
		return;
	busy_ = true;
	// A command queued by the Mac can make the device answer, and the
	// device's work can write to the Mac: go round until nothing moves.
	// The bound is only against a descriptor list that loops for ever.
	for (unsigned n = 0; n < 4096; n++) {
		bool moved = false;
		if (LinkUp() && !(int_event_ & INT_BUS_RESET) && !reset_pending_) {
			moved |= TransmitOne(AT_RSP);
			moved |= TransmitOne(AT_REQ);
			if (node_)
				moved |= node_->Poll(*this);
		}
		if (!moved)
			break;
	}
	busy_ = false;
}

bool FwOhci::TransmitOne(unsigned which)
{
	FwContext &c = as_[which];
	if ((c.control & (CC_RUN | CC_DEAD)) != CC_RUN)
		return false;
	if (c.last) {                                   // at the end of the list: was it extended?
		uint32_t b;
		if (!Quads(c.last + 8, &b, 1)) {
			Unrecoverable(c);
			return false;
		}
		c.control &= ~CC_WAKE;
		if (!(b & 15)) {
			c.control &= ~CC_ACTIVE;
			return false;
		}
		c.command_ptr = b;
		c.last = 0;
	}
	const uint32_t block = c.command_ptr & ~15u;
	const unsigned z = c.command_ptr & 15;
	if (z == 0) {
		c.control &= ~CC_ACTIVE;
		return false;
	}
	c.control |= CC_ACTIVE;

	uint32_t h[4] = { 0, 0, 0, 0 };
	uint8_t data[FW_MAX_PAYLOAD];
	unsigned nh = 0, len = 0, i = 0;
	uint32_t d[4], at = 0;
	bool done = false;
	while (i < z && !done) {
		at = block + i * 16;
		if (!Quads(at, d, 4)) {
			Unrecoverable(c);
			return false;
		}
		const unsigned cmd = d[0] >> 28, key = d[0] >> 24 & 7, count = d[0] & 0xffff;
		if (cmd > 1) {
			Unrecoverable(c);
			return false;
		}
		if (key == 2) {                             // immediate: the header is in the next 16 bytes
			nh = count / 4;
			if (nh < 2 || nh > 4 || !Quads(at + 16, h, nh)) {
				Unrecoverable(c);
				return false;
			}
			i += 2;
		} else {
			if (len + count > sizeof data || !Mem(d[1], data + len, count, 0)) {
				Unrecoverable(c);
				return false;
			}
			len += count;
			i++;
		}
		done = cmd == 1;
	}
	if (!done || nh == 0) {
		Unrecoverable(c);
		return false;
	}

	const unsigned speed = h[0] >> 16 & 7;
	const uint32_t stamp = CycleTimer() >> 12 & 0xffff;
	const unsigned event = Send(which, h, nh, data, len);
	c.control = (c.control & ~0xffu) | speed << 5 | event;
	PutQuad(at + 12, (c.control & 0xffff) << 16 | stamp);
	c.last = at;
	const unsigned irq = d[0] >> 20 & 3;
	if (irq == 3 || (irq == 1 && event != EVT_ACK_COMPLETE && event != EVT_ACK_PENDING))
		Raise(which == AT_REQ ? INT_REQ_TX : INT_RSP_TX);
	return true;
}

static void swap_quads(void *p, unsigned len)
{
	uint8_t *b = (uint8_t *)p;
	for (unsigned i = 0; i + 4 <= len; i += 4) {
		uint8_t t = b[i]; b[i] = b[i + 3]; b[i + 3] = t;
		t = b[i + 1]; b[i + 1] = b[i + 2]; b[i + 2] = t;
	}
}

// Carries one packet from the Mac to the device and its answer back.
// Returns the event the descriptor reports.
unsigned FwOhci::Send(unsigned which, const uint32_t *h, unsigned nh, uint8_t *data, unsigned len)
{
	const unsigned tcode = h[0] >> 4 & 15;
	if (tcode == TC_PHY) {
		// A PHY configuration packet: the gap count; the root does not move here
		if ((h[1] >> 30) == 0 && (h[1] & 1u << 22))
			phy_[1] = (phy_[1] & 0xc0) | (h[1] >> 16 & 0x3f);
		return EVT_ACK_COMPLETE;
	}
	const unsigned dest = h[1] >> 16;
	const bool broadcast = (dest & 0x3f) == 0x3f;
	if (which == AT_RSP) {
		stats.responses++;
		if (!node_ || (dest & 0x3f) != 0)
			return EVT_MISSING_ACK;
		// A device takes delivery as the end of a write, so only reads wait
		if (read_pending_ && (h[0] >> 10 & 63) == label_ && (tcode == TC_READ_QUAD_RSP || tcode == TC_READ_BLOCK_RSP)) {
			const int rc = h[1] >> 12 & 15;
			uint32_t q = nh >= 4 ? le32(h[3]) : 0;
			const bool quad = tcode == TC_READ_QUAD_RSP;
			if (hc_control_ & HC_NO_SWAP)
				swap_quads(quad ? (void *)&q : data, quad ? 4 : (len + 3) & ~3u);
			ReadAnswered(rc, quad ? (void *)&q : data, quad ? 4 : len);
		}
		return EVT_ACK_COMPLETE;
	}
	stats.requests++;
	if (!node_ || (dest & 0x3f) != 0 || (dest >> 6) != 0x3ff) {
		if (broadcast)
			return EVT_ACK_COMPLETE;                // nobody acknowledges a broadcast
		stats.no_node++;
		return EVT_MISSING_ACK;
	}
	const uint64_t offset = (uint64_t)(h[1] & 0xffff) << 32 | h[2];
	const uint32_t from = dest << 16;               // the answer's source
	const uint32_t to = (uint32_t)(0xffc0u | HostPhyId()) << 16 | (h[0] & 0xfc00u);
	const bool swap = hc_control_ & HC_NO_SWAP;
	uint8_t out[FW_MAX_PAYLOAD];
	int rc;

	switch (tcode) {
	case TC_WRITE_QUAD: {
		if (nh < 4)
			return EVT_TCODE;
		uint32_t q = le32(h[3]);                    // as it lies in memory
		if (swap)
			swap_quads(&q, 4);
		rc = node_->Write(offset, &q, 4);
		if (trace_) trace_("write", offset, 4, rc, &q);
		break;
	}
	case TC_WRITE_BLOCK:
		if (nh < 4 || (h[3] >> 16) != len)
			return EVT_TCODE;
		if (swap)
			swap_quads(data, len);
		rc = node_->Write(offset, data, len);
		if (trace_) trace_("write", offset, len, rc, data);
		break;
	case TC_READ_QUAD: {
		uint32_t q = 0;
		rc = node_->Read(offset, &q, 4);
		if (trace_) trace_("read", offset, 4, rc, &q);
		if (rc != FW_RCODE_COMPLETE)
			q = 0;
		if (swap)
			swap_quads(&q, 4);
		const uint32_t r[4] = { to | TC_READ_QUAD_RSP << 4, from | (uint32_t)rc << 12, 0, le32(q) };
		Receive(AR_RSP, r, 4, 0, 0, EVT_ACK_COMPLETE);
		return EVT_ACK_PENDING;
	}
	case TC_READ_BLOCK: {
		unsigned n = nh >= 4 ? h[3] >> 16 : 0;
		if (n == 0 || n > sizeof out)
			return EVT_ACK_TYPE;
		memset(out, 0, sizeof out);
		rc = node_->Read(offset, out, n);
		if (trace_) trace_("read", offset, n, rc, out);
		if (rc != FW_RCODE_COMPLETE)
			n = 0;
		if (swap)
			swap_quads(out, (n + 3) & ~3u);
		const uint32_t r[4] = { to | TC_READ_BLOCK_RSP << 4, from | (uint32_t)rc << 12, 0, n << 16 };
		Receive(AR_RSP, r, 4, out, n, EVT_ACK_COMPLETE);
		return EVT_ACK_PENDING;
	}
	case TC_LOCK: {
		if (nh < 4 || (h[3] >> 16) != len || len > 16)
			return EVT_TCODE;
		if (swap)
			swap_quads(data, len);
		size_t n = 0;
		memset(out, 0, 16);
		rc = node_->Lock(offset, h[3] & 0xffff, data, len, out, &n);
		if (trace_) trace_("lock", offset, len, rc, data);
		if (rc != FW_RCODE_COMPLETE)
			n = 0;
		if (swap)
			swap_quads(out, (unsigned)n);
		const uint32_t r[4] = { to | TC_LOCK_RSP << 4, from | (uint32_t)rc << 12, 0,
		                        (uint32_t)n << 16 | (h[3] & 0xffff) };
		Receive(AR_RSP, r, 4, out, (unsigned)n, EVT_ACK_COMPLETE);
		return EVT_ACK_PENDING;
	}
	default:
		stats.unknown_tcode++;
		return EVT_TCODE;
	}
	// A write: refused ones need a response packet, the others end here
	if (rc == FW_RCODE_COMPLETE)
		return EVT_ACK_COMPLETE;
	const uint32_t r[3] = { to | TC_WRITE_RSP << 4, from | (uint32_t)rc << 12, 0 };
	Receive(AR_RSP, r, 3, 0, 0, EVT_ACK_COMPLETE);
	return EVT_ACK_PENDING;
}

/* --- receive (8): buffer-fill mode, packets may straddle buffers ----------- */

uint32_t FwOhci::Room(const FwContext &c)
{
	uint32_t room = 0, d[4], ptr = c.command_ptr;
	for (unsigned n = 0; n < 64 && (ptr & 15) && room < 2 * FW_MAX_PAYLOAD; n++) {
		if (!Quads(ptr & ~15u, d, 4))
			break;
		room += d[3] & 0xffff;
		ptr = d[2];
	}
	return room;
}

bool FwOhci::Receive(unsigned which, const uint32_t *h, unsigned nh, const void *data, unsigned len, unsigned event)
{
	FwContext &c = as_[which];
	uint8_t pkt[16 + FW_MAX_PAYLOAD + 4];
	unsigned n = 0;
	for (unsigned i = 0; i < nh; i++, n += 4) {
		const uint32_t q = le32(h[i]);
		memcpy(pkt + n, &q, 4);
	}
	if (len) {
		memcpy(pkt + n, data, len);
		n += len;
		while (n & 3)
			pkt[n++] = 0;
	}
	const uint32_t status = (CC_RUN | CC_ACTIVE | 2u << 5 | event) << 16 | (CycleTimer() >> 12 & 0xffff);
	const uint32_t t = le32(status);
	memcpy(pkt + n, &t, 4);
	n += 4;

	if ((c.control & (CC_RUN | CC_DEAD)) != CC_RUN || Room(c) < n) {
		stats.dropped++;
		return false;
	}
	c.control = (c.control & ~0xffu) | CC_ACTIVE | 2u << 5 | event;
	uint32_t events = which == AR_REQ ? INT_RQPKT : INT_RSPKT;
	for (unsigned done = 0; done < n; ) {
		uint32_t d[4];
		const uint32_t at = c.command_ptr & ~15u;
		if (!(c.command_ptr & 15) || !Quads(at, d, 4)) {
			Unrecoverable(c);
			return false;
		}
		const uint32_t size = d[0] & 0xffff;
		uint32_t left = d[3] & 0xffff;
		if (left > size)
			left = size;
		const uint32_t take = n - done < left ? n - done : left;
		if (!Mem(d[1] + size - left, pkt + done, take, 1)) {
			Unrecoverable(c);
			return false;
		}
		done += take;
		left -= take;
		PutQuad(at + 12, (c.control & 0xffff) << 16 | left);
		if (left == 0) {
			if ((d[0] >> 20 & 3) == 3)
				events |= which == AR_REQ ? INT_ARRQ : INT_ARRS;
			// An unlinked last buffer stays current: Room() sees it full until it is linked
			if (!(d[2] & 15)) {
				if (done < n) {
					Unrecoverable(c);
					return false;
				}
				break;
			}
			c.command_ptr = d[2];
		}
	}
	Raise(events);
	return true;
}

/* --- from the device to the Mac -------------------------------------------- */

static bool filter(uint32_t hi, uint32_t lo, unsigned node)
{
	return hi >> 31 || (node < 32 ? lo >> node & 1 : hi >> (node - 32) & 1);
}

int FwOhci::HostRead(uint64_t offset, void *buf, size_t len)
{
	stats.to_host++;
	if (trace_) trace_("to the Mac: read", offset, (unsigned)len, 0, 0);
	if (!LinkUp() || (int_event_ & INT_BUS_RESET) || len > FW_MAX_PAYLOAD)
		return FW_FAILED;
	if (offset + len <= 1ull << 32 && filter(preq_hi_, preq_lo_, 0)) {      // the physical unit (12)
		stats.to_host_physical++;
		return Mem((uint32_t)offset, buf, len, 0) ? FW_RCODE_COMPLETE : FW_RCODE_ADDRESS_ERROR;
	}
	if (offset >= FW_CONFIG_ROM && offset + len <= FW_CONFIG_ROM + 0x400 && rom_map_)
		return Mem(rom_map_ + (uint32_t)(offset - FW_CONFIG_ROM), buf, len, 0) ? FW_RCODE_COMPLETE : FW_RCODE_ADDRESS_ERROR;
	// Anything else is an address the Mac's software answers for
	if (read_pending_ || !filter(areq_hi_, areq_lo_, 0)) {
		stats.dropped++;
		return FW_FAILED;
	}
	if (Room(as_[AR_REQ]) < 20)
		return FW_BUSY;
	label_ = (label_ + 1) & 63;
	const uint32_t h[4] = { (uint32_t)(0xffc0u | HostPhyId()) << 16 | (uint32_t)label_ << 10 |
	                            (uint32_t)(len == 4 ? TC_READ_QUAD : TC_READ_BLOCK) << 4,
	                        0xffc0u << 16 | (uint32_t)(offset >> 32 & 0xffff), (uint32_t)offset, (uint32_t)len << 16 };
	if (!Receive(AR_REQ, h, len == 4 ? 3 : 4, 0, 0, EVT_ACK_PENDING))
		return FW_FAILED;
	read_pending_ = true;
	read_since_ns_ = clock_ ? clock_(clock_opaque_) : 0;
	return FW_PENDING;
}

int FwOhci::HostWrite(uint64_t offset, const void *buf, size_t len)
{
	stats.to_host++;
	if (trace_) trace_("to the Mac: write", offset, (unsigned)len, 0, buf);
	if (!LinkUp() || (int_event_ & INT_BUS_RESET) || len == 0 || len > FW_MAX_PAYLOAD)
		return FW_FAILED;
	if (read_pending_)
		return FW_BUSY;                         // one transaction at a time
	if (offset + len <= 1ull << 32 && filter(preq_hi_, preq_lo_, 0)) {
		stats.to_host_physical++;
		return Mem((uint32_t)offset, const_cast<void *>(buf), len, 1) ? FW_RCODE_COMPLETE : FW_RCODE_ADDRESS_ERROR;
	}
	if (!filter(areq_hi_, areq_lo_, 0)) {
		stats.dropped++;
		return -1;
	}
	if (Room(as_[AR_REQ]) < len + 24)
		return FW_BUSY;
	uint8_t data[FW_MAX_PAYLOAD + 4];
	memset(data, 0, sizeof data);
	memcpy(data, buf, len);
	if (hc_control_ & HC_NO_SWAP)
		swap_quads(data, (unsigned)(len + 3) & ~3u);
	label_ = (label_ + 1) & 63;
	const uint32_t to = (uint32_t)(0xffc0u | HostPhyId()) << 16 | (uint32_t)label_ << 10;
	uint32_t h[4] = { to | (uint32_t)(len == 4 ? TC_WRITE_QUAD : TC_WRITE_BLOCK) << 4,
	                  0xffc0u << 16 | (uint32_t)(offset >> 32 & 0xffff), (uint32_t)offset, (uint32_t)len << 16 };
	if (len == 4) {
		uint32_t q;
		memcpy(&q, data, 4);
		h[3] = le32(q);
		return Receive(AR_REQ, h, 4, 0, 0, EVT_ACK_PENDING) ? (int)FW_RCODE_COMPLETE : (int)FW_FAILED;
	}
	return Receive(AR_REQ, h, 4, data, (unsigned)len, EVT_ACK_PENDING) ? (int)FW_RCODE_COMPLETE : (int)FW_FAILED;
}

/* --- isochronous transfer (9, 10) ------------------------------------------
 * Every 125 us each running transmit context gives the bus one packet, or
 * none, and the device may send its own. Tick() comes about once a
 * millisecond, so the cycles since the last one are carried out together,
 * each with the time it was due. The device never hears from here when
 * neither it nor a context of the Mac is active.
 *
 * Bus resets leave all this alone (9.5.2, 10.5.2). */

enum {
	ISO_BATCH = 64,         // most cycles in one Tick(): 8 ms, so that a late one does not
	                        // empty the Mac's lists before its interrupts have been served
	ISO_BACKLOG = 800,      // further behind than 100 ms, cycles are lost
	ISO_MATCH_PERIOD = 32768
};

uint64_t FwOhci::CycleCount()
{
	return clock_ ? (clock_(clock_opaque_) - cycle_base_ns_) / 125000u : 0;
}

// Takes the branch or skip address stored at `pointer`. False at the end of
// the list: the pointer is remembered and read again on wake (3.1.1.2).
bool FwOhci::Follow(FwContext &c, uint32_t pointer)
{
	uint32_t b;
	if (!Quads(pointer, &b, 1)) {
		Unrecoverable(c);
		return false;
	}
	if (!(b & 15)) {
		c.last = pointer;
		return false;
	}
	c.command_ptr = b;
	c.last = 0;
	c.used = 0;
	return true;
}

void FwOhci::IsoSet(FwContext &c, uint32_t v, uint32_t match_enable)
{
	if ((v & CC_RUN) && !(c.control & CC_RUN)) {
		stats.iso_starts++;
		c.last = c.used = 0;
		c.control = (c.control & ~0xffu) | CC_RUN;
		c.start = CycleCount();
		const unsigned z = c.command_ptr & 15;
		// 3.1.2.1; and the one mode that is not there must not look as if it were
		if (z == 0 || z > 8 || (match_enable == IR_MATCH && (c.control & IR_DUAL))) {
			Unrecoverable(c, EVT_UNKNOWN);
			return;
		}
		if (!(c.control & match_enable))
			c.control |= CC_ACTIVE;
		return;
	}
	if ((v & CC_WAKE) && (c.control & (CC_RUN | CC_DEAD)) == CC_RUN && c.last && Follow(c, c.last)) {
		if (!(c.control & CC_ACTIVE))
			c.start = CycleCount();
		c.control |= CC_ACTIVE;
	}
}

void FwOhci::IsoClear(FwContext &c, uint32_t v, uint32_t match_enable, uint32_t &events, unsigned n)
{
	const bool active = c.control & CC_ACTIVE;
	ContextClear(c, v);
	if ((v & CC_RUN) && active) {                   // 3.1.1.3: stopping is reported as a completion
		events |= 1u << n;
		UpdateIrq();
	}
	if ((v & match_enable) && (c.control & (CC_RUN | CC_DEAD)) == CC_RUN && !c.last)
		c.control |= CC_ACTIVE;                     // it need not wait any longer (9.2.2, 10.3.2)
}

// Whether the context takes part in this cycle; a cycle it waits for starts it
bool FwOhci::Due(FwContext &c, uint32_t match_enable, uint32_t match, uint64_t cycle)
{
	if ((c.control & (CC_RUN | CC_DEAD)) != CC_RUN || cycle <= c.start)
		return false;
	if (c.control & match_enable) {
		if (match != ((uint32_t)(cycle / 8000 & 3) << 13 | (uint32_t)(cycle % 8000)))
			return false;
		c.control = (c.control & ~match_enable) | CC_ACTIVE;
	}
	return c.control & CC_ACTIVE;
}

void FwOhci::Listen()
{
	uint64_t channels = 0;
	if (LinkUp())
		for (unsigned i = 0; i < N_IR; i++) {
			if ((ir_[i].control & (CC_RUN | CC_DEAD)) != CC_RUN)
				continue;
			channels |= ir_[i].control & IR_MULTI ? (uint64_t)multi_hi_ << 32 | multi_lo_ : 1ull << (ir_[i].match & 63);
		}
	if (node_ && channels != listening_) {
		listening_ = channels;
		node_->IsoListen(channels);
	}
}

void FwOhci::RunCycles()
{
	Listen();
	const uint64_t now = CycleCount();
	bool wanted = false;
	if (LinkUp() && (link_control_ & LC_CYCLE_TIMER) && (link_control_ & LC_CYCLE_MASTER)) {
		wanted = node_ && node_->IsoActive();
		for (unsigned i = 0; i < N_IT; i++) wanted |= (it_[i].control & (CC_RUN | CC_DEAD)) == CC_RUN;
		for (unsigned i = 0; i < N_IR; i++) wanted |= (ir_[i].control & (CC_RUN | CC_DEAD)) == CC_RUN;
	}
	if (!wanted || now < iso_cycle_) {
		iso_cycle_ = now;
		return;
	}
	if (now - iso_cycle_ > ISO_BACKLOG) {
		// This program was held up: the bus stood still for the rest (9.3.3)
		const uint64_t end = now - ISO_BACKLOG;
		stats.iso_lost_cycles += (uint32_t)(end - iso_cycle_);
		int_event_ |= INT_CYCLE_LOST;
		if (end - iso_cycle_ > ISO_MATCH_PERIOD)
			iso_cycle_ = end - ISO_MATCH_PERIOD;
		while (iso_cycle_ < end)
			Cycle(++iso_cycle_, true);
	}
	// Cycles in which nothing took part cost the batch nothing
	for (unsigned n = 0; n < ISO_BATCH && iso_cycle_ < now; )
		n += Cycle(++iso_cycle_, false);
}

// Returns whether anything took part in it
bool FwOhci::Cycle(uint64_t cycle, bool lost)
{
	bool any = node_ && node_->IsoActive();
	const uint32_t timer = (uint32_t)(cycle / 8000 & 0x7f) << 25 | (uint32_t)(cycle % 8000) << 12;
	for (unsigned n = 0; n < N_IT; n++)
		if (Due(it_[n], IT_MATCH, it_[n].control >> 16 & 0x7fff, cycle)) {
			any = true;
			if (lost)
				IsoSkip(n);
			else
				IsoTransmit(n, timer);
		}
	for (unsigned n = 0; n < N_IR; n++)
		any |= Due(ir_[n], IR_MATCH, ir_[n].match >> 12 & 0x7fff, cycle);
	if (lost || !node_ || !any)
		return any;
	uint8_t buf[FW_MAX_ISO];
	for (unsigned n = 0; n < 64; n++) {             // a cycle has at most one packet per channel
		FwIsoPacket p = { 0, 0, 0, 2, 0, buf };
		if (!node_->IsoSend(timer, n, &p, buf))
			break;
		if (p.len <= FW_MAX_ISO)
			IsoArrived(cycle, timer, p);
	}
	return true;
}

// The cycle was lost: on to the skip address of the block's first descriptor
void FwOhci::IsoSkip(unsigned n)
{
	FwContext &c = it_[n];
	const uint32_t block = c.command_ptr & ~15u;
	uint32_t d;
	if (!Quads(block, &d, 1)) {
		Unrecoverable(c);
		return;
	}
	if ((d >> 20 & 3) == 3)
		it_event_ |= 1u << n;
	if (!Follow(c, block + 8))
		c.control &= ~CC_ACTIVE;
}

void FwOhci::IsoTransmit(unsigned n, uint32_t timer)
{
	FwContext &c = it_[n];
	const uint32_t block = c.command_ptr & ~15u;
	const unsigned z = c.command_ptr & 15;
	uint32_t d[8 * 4];
	if (z == 0 || z > 8) {
		Unrecoverable(c, EVT_UNKNOWN);
		return;
	}
	if (!Quads(block, d, z * 4)) {
		Unrecoverable(c);
		return;
	}
	uint8_t data[FW_MAX_ISO + 4];
	unsigned event = EVT_ACK_COMPLETE, len = 0, i = 0;
	const uint32_t *h = 0, *q = d;
	if (d[0] >> 28 == 8) {                          // STORE_VALUE (9.1.6)
		if (!PutQuad(d[1] & ~3u, d[0] & 0xffff))
			event = EVT_DATA_WRITE;
		i = 1;
	}
	for (;;) {
		q = d + i * 4;
		// The block must have its OUTPUT_LAST, and the header comes first;
		// a lone OUTPUT_LAST of no bytes means no packet in this cycle
		const bool immediate = i < z && (q[0] >> 24 & 7) == 2;
		if (i + (immediate ? 2 : 1) > z || q[0] >> 28 > 1 || (immediate ? h != 0 : !h && (q[0] >> 28 != 1 || (q[0] & 0xffff)))) {
			Unrecoverable(c, EVT_UNKNOWN);
			return;
		}
		if (immediate) {
			h = q + 4;
			i += 2;
		} else {
			const unsigned count = q[0] & 0xffff;
			if (len + count > FW_MAX_ISO)
				event = EVT_UNKNOWN;
			else if (!Mem(q[1], data + len, count, 0))
				event = EVT_DATA_READ;
			else
				len += count;
			i++;
		}
		if (q[0] >> 28 == 1)
			break;
	}
	unsigned speed = 0;
	if (h) {
		speed = h[0] >> 16 & 7;
		if (event == EVT_ACK_COMPLETE && (h[0] >> 4 & 15) != TC_ISO)
			event = EVT_TCODE;
		if (event == EVT_ACK_COMPLETE && h[1] >> 16 != len)
			event = EVT_UNKNOWN;                    // no device would accept it
		if (event == EVT_ACK_COMPLETE) {
			for (unsigned k = len; k & 3; k++)
				data[k] = 0;
			if (hc_control_ & HC_NO_SWAP)
				swap_quads(data, (len + 3) & ~3u);
			stats.iso_sent++;
			if (node_) {
				const FwIsoPacket p = { (uint8_t)(h[0] >> 8 & 63), (uint8_t)(h[0] >> 14 & 3), (uint8_t)(h[0] & 15),
				                        (uint8_t)speed, (uint16_t)len, data };
				node_->IsoReceive(timer, p);
			}
		} else
			stats.iso_dropped++;
	}
	c.control = (c.control & ~0xffu) | speed << 5 | event;
	const uint32_t at = block + (uint32_t)(q - d) * 4;
	if ((q[0] & 1u << 27) && !PutQuad(at + 12, (c.control & 0xffff) << 16 | (timer >> 12 & 0xffff))) {
		Unrecoverable(c, event);                    // 13.2.2
		return;
	}
	if ((q[0] >> 20 & 3) == 3)
		it_event_ |= 1u << n;
	if (!Follow(c, at + 8))
		c.control &= ~CC_ACTIVE;
}

// Which context takes the device's packet (10.3.3, 10.4)
void FwOhci::IsoArrived(uint64_t cycle, uint32_t timer, const FwIsoPacket &p)
{
	const unsigned channel = p.channel & 63, tag = p.tag & 3;
	int to = -1;
	for (unsigned n = 0; n < N_IR; n++) {
		const FwContext &c = ir_[n];
		if ((c.control & (CC_RUN | CC_DEAD | CC_ACTIVE | IR_MATCH)) != (CC_RUN | CC_ACTIVE) || cycle <= c.start)
			continue;
		if (c.control & IR_MULTI) {
			if ((channel < 32 ? multi_lo_ >> channel : multi_hi_ >> (channel - 32)) & 1) {
				to = (int)n;                        // it has precedence (10.4.3)
				break;
			}
		} else if ((c.match & 63) == channel && to < 0)
			to = (int)n;
	}
	if (to < 0)
		return;
	const uint32_t match = ir_[to].match;
	if (!(match >> (28 + tag) & 1) || (tag == 1 && (match & 0x40) && (p.sy & 12)))
		return;
	const uint32_t stamp = timer >> 12 & 0xffff;
	if (ir_[to].control & IR_FILL)
		IsoBufferFill((unsigned)to, stamp, p);
	else
		IsoPacketPerBuffer((unsigned)to, stamp, p);
}

static uint32_t iso_header(const FwIsoPacket &p)
{
	return (uint32_t)p.len << 16 | (uint32_t)(p.tag & 3) << 14 | (uint32_t)(p.channel & 63) << 8 | TC_ISO << 4 | (p.sy & 15u);
}

static unsigned put_le32(uint8_t *to, uint32_t v)
{
	v = le32(v);
	memcpy(to, &v, 4);
	return 4;
}

// The payload in the order the Mac wants, padded; returns the padded length
static unsigned iso_payload(uint8_t *to, const FwIsoPacket &p, bool swap)
{
	unsigned n = p.len;
	if (n)
		memcpy(to, p.data, n);
	while (n & 3)
		to[n++] = 0;
	if (swap)
		swap_quads(to, n);
	return n;
}

void FwOhci::IsoPacketPerBuffer(unsigned n, uint32_t stamp, const FwIsoPacket &p)
{
	FwContext &c = ir_[n];
	const uint32_t block = c.command_ptr & ~15u;
	const unsigned z = c.command_ptr & 15;
	uint32_t d[8 * 4];
	if (z == 0 || z > 8) {
		Unrecoverable(c, EVT_UNKNOWN);
		return;
	}
	if (!Quads(block, d, z * 4)) {
		Unrecoverable(c);
		return;
	}
	unsigned last = 0;
	while (last < z && d[last * 4] >> 28 == 2)
		last++;
	if (last == z || d[last * 4] >> 28 != 3) {      // no INPUT_LAST
		Unrecoverable(c, EVT_UNKNOWN);
		return;
	}
	if ((d[0] >> 16 & 3) == 3 && (c.match >> 8 & 15) != (p.sy & 15u))
		return;                                     // it waits for another sync value

	uint8_t pkt[8 + FW_MAX_ISO + 4];
	unsigned len = 0;
	if (c.control & IR_HEADER) {                    // 10.6.2.1
		len += put_le32(pkt, stamp);
		len += put_le32(pkt + len, iso_header(p));
	}
	iso_payload(pkt + len, p, hc_control_ & HC_NO_SWAP);
	len += p.len;                                   // the padding is not stored

	unsigned event = EVT_ACK_COMPLETE, done = 0, i = 0, left = 0;
	for (;; i++) {
		const unsigned count = d[i * 4] & 0xffff, take = len - done < count ? len - done : count;
		if (!Mem(d[i * 4 + 1], pkt + done, take, 1)) {
			event = EVT_DATA_WRITE;                 // not fatal in this mode (13.2.6)
			break;
		}
		done += take;
		left = count - take;
		if (done == len)
			break;
		if (i == last) {
			event = EVT_LONG_PACKET;
			break;
		}
	}
	c.control = (c.control & ~0xffu) | (p.speed & 7u) << 5 | event;
	if (event == EVT_ACK_COMPLETE)
		stats.iso_received++;
	else
		stats.iso_dropped++;
	// Only the buffer with the packet's last byte is marked (10.2.2.1)
	if ((d[i * 4] & 1u << 27) && !PutQuad(block + i * 16 + 12, (c.control & 0xffff) << 16 | left)) {
		Unrecoverable(c, event);
		return;
	}
	if ((d[last * 4] >> 20 & 3) == 3)
		ir_event_ |= 1u << n;
	if (!Follow(c, block + last * 16 + 8))
		c.control &= ~CC_ACTIVE;
}

void FwOhci::IsoBufferFill(unsigned n, uint32_t stamp, const FwIsoPacket &p)
{
	FwContext &c = ir_[n];
	if (c.last && !Follow(c, c.last)) {             // still no buffer after the last one
		stats.iso_dropped++;
		return;
	}
	const uint32_t control = (c.control & ~0xffu) | (p.speed & 7u) << 5 | EVT_ACK_COMPLETE;
	uint8_t pkt[4 + FW_MAX_ISO + 4 + 4];
	unsigned len = 0;
	if (c.control & IR_HEADER)                      // 10.6.1.1
		len += put_le32(pkt, iso_header(p));
	const unsigned padded = iso_payload(pkt + len, p, hc_control_ & HC_NO_SWAP);
	if (c.control & IR_HEADER) {
		len += padded;
		len += put_le32(pkt + len, (control & 0xffff) << 16 | stamp);
	} else
		len += p.len;

	// Find room for all of it first: a packet is stored whole or not at all
	struct { uint32_t ptr, addr, left; bool irq; } b[32];
	unsigned count = 0, room = 0, used = c.used;
	uint32_t ptr = c.command_ptr;
	do {
		uint32_t d[4];
		if (!(ptr & 15) || count == sizeof b / sizeof b[0]) {
			stats.iso_dropped++;
			return;
		}
		if (!Quads(ptr & ~15u, d, 4)) {
			Unrecoverable(c);
			return;
		}
		if (count == 0 && (d[0] >> 16 & 3) == 3 && (c.match >> 8 & 15) != (p.sy & 15u))
			return;
		const uint32_t size = d[0] & 0xffff;
		b[count].ptr = ptr;
		b[count].addr = d[1] + used;
		b[count].left = size > used ? size - used : 0;
		b[count].irq = (d[0] >> 20 & 3) == 3;
		room += b[count++].left;
		used = 0;
		ptr = d[2];
	} while (room < len);

	c.control = control;
	bool irq = false;
	for (unsigned i = 0, done = 0; i < count; i++) {
		const unsigned take = len - done < b[i].left ? len - done : b[i].left;
		if (!Mem(b[i].addr, pkt + done, take, 1)) {
			c.command_ptr = b[i].ptr;
			Unrecoverable(c, EVT_DATA_WRITE);
			return;
		}
		done += take;
		b[i].left -= take;
		irq |= b[i].irq && b[i].left == 0;
		if (i == 0)
			used = c.used + take;
		else
			used = take;
	}
	stats.iso_received++;
	// First the buffer where it ends, then the one where it began; those
	// between are not marked (10.2.1)
	const uint32_t end = b[count - 1].ptr, left = b[count - 1].left;
	if (!PutQuad((end & ~15u) + 12, (control & 0xffff) << 16 | left) ||
	    (count > 1 && !PutQuad((b[0].ptr & ~15u) + 12, (control & 0xffff) << 16))) {
		Unrecoverable(c, EVT_ACK_COMPLETE);
		return;
	}
	if (irq)
		ir_event_ |= 1u << n;
	c.command_ptr = end;
	c.used = used;
	if (left == 0)
		Follow(c, (end & ~15u) + 8);                // at the end it stays active (3.1.1.2)
}
