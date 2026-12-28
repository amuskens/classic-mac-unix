/*
 *  test_fw.cpp - drives the FireWire controller and disk as a Mac driver
 *  would, with no Mac: `make -C apple/core-ppc test-fw`
 *
 *  Part of Copland Classic (GPL v2 or later).
 */

#include "fw_ohci.h"
#include "fw_sbp2_disk.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)

static uint8_t ram[1 << 20];
static int irq_edges;
static bool irq_level;
static uint64_t now;

static int memory(void *, uint32_t a, void *b, size_t n, int w)
{
	if (a > sizeof ram || n > sizeof ram - a) return -1;
	if (w) memcpy(ram + a, b, n); else memcpy(b, ram + a, n);
	return 0;
}
static void irq(void *, bool on) { irq_level = on; irq_edges++; }
static uint64_t clock_ns(void *) { return now; }

static void put(uint32_t a, uint32_t v) { ram[a] = v; ram[a + 1] = v >> 8; ram[a + 2] = v >> 16; ram[a + 3] = v >> 24; }
static uint32_t get(uint32_t a) { return ram[a] | ram[a + 1] << 8 | ram[a + 2] << 16 | (uint32_t)ram[a + 3] << 24; }

enum { SELFID = 0x800, AT = 0x1000, ARQ = 0x2000, ARS = 0x2100, ARQ_BUF = 0x4000, ARS_BUF = 0x6000, ARSZ = 0x1000,
       ORB = 0x10000, RESP = 0x10100, TABLE = 0x10200, DATA = 0x20000 };
static const uint64_t FIFO = 0xffff00001000ull;     // answered by the Mac's software, not by address

static uint32_t arq_pos, ars_pos;

static void ar_list(uint32_t at, uint32_t buf)      // two buffers, the second unlinked
{
	put(at, 2u << 28 | 3u << 20 | 3u << 18 | ARSZ); put(at + 4, buf); put(at + 8, (at + 16) | 1); put(at + 12, ARSZ);
	put(at + 16, 2u << 28 | 3u << 20 | 3u << 18 | ARSZ); put(at + 20, buf + ARSZ); put(at + 24, 0); put(at + 28, ARSZ);
}

static void start(FwOhci &c)
{
	memset(ram, 0, sizeof ram);
	c.WriteReg(0x50, 1u << 16);
	c.WriteReg(0x50, 1u << 19);
	c.WriteReg(0x64, SELFID);
	c.WriteReg(0xe0, 1u << 9 | 1u << 10 | 1u << 20);
	ar_list(ARQ, ARQ_BUF); ar_list(ARS, ARS_BUF);
	c.WriteReg(0x1cc, ARQ | 1); c.WriteReg(0x1c0, 1u << 15);
	c.WriteReg(0x1ec, ARS | 1); c.WriteReg(0x1e0, 1u << 15);
	c.WriteReg(0x88, 0x80030033u);
	c.WriteReg(0x50, 1u << 17);
	c.Tick();
	arq_pos = ars_pos = 0;
}

// Sends one packet; returns the event of its descriptor
static unsigned send(FwOhci &c, unsigned tcode, uint64_t off, uint32_t q3, unsigned nh, uint32_t data = 0, unsigned len = 0, unsigned node = 0)
{
	c.WriteReg(0x184, 1u << 15);
	put(AT, (len ? 0u : 1u) << 28 | 2u << 24 | (len ? 0u : 3u << 20 | 3u << 18) | nh * 4);
	put(AT + 4, 0); put(AT + 8, 0); put(AT + 12, 0);
	put(AT + 16, 2u << 16 | 5u << 10 | 1u << 8 | tcode << 4);
	put(AT + 20, (0xffc0u | node) << 16 | (uint32_t)(off >> 32)); put(AT + 24, (uint32_t)off); put(AT + 28, q3);
	if (len) {
		put(AT + 32, 1u << 28 | 3u << 20 | 3u << 18 | len); put(AT + 36, data); put(AT + 40, 0); put(AT + 44, 0);
	}
	c.WriteReg(0x18c, AT | (len ? 3 : 2));
	c.WriteReg(0x180, 1u << 15);
	return get(AT + (len ? 44 : 12)) >> 16 & 0x1f;
}

static uint32_t rom(FwOhci &c, unsigned i)
{
	CHECK(send(c, 4, FW_CONFIG_ROM + i * 4, 0, 3) == 0x12);
	const uint32_t p = ARS_BUF + ars_pos;
	CHECK((get(p) >> 4 & 15) == 6 && (get(p) >> 10 & 63) == 5);
	CHECK(get(p + 4) == 0xffc00000u);
	CHECK((get(p + 16) >> 16 & 0x1f) == 0x11);
	ars_pos += 20;
	return fw_be32(ram + p + 12);
}

// The status block the disk wrote to the FIFO address: its first quadlet
static uint32_t status(uint32_t orb)
{
	const uint32_t p = ARQ_BUF + arq_pos;
	CHECK((get(p) >> 4 & 15) == 1);
	CHECK((get(p + 4) & 0xffff) == (uint32_t)(FIFO >> 32) && get(p + 8) == (uint32_t)FIFO);
	const unsigned n = get(p + 12) >> 16;
	CHECK(fw_be32(ram + p + 20) == orb);
	arq_pos += 16 + n + 4;
	return fw_be32(ram + p + 16);
}

static void orb_ptr(FwOhci &c, uint64_t reg, uint32_t orb)
{
	fw_put_be32(ram + DATA - 16, 0xffc10000u); fw_put_be32(ram + DATA - 12, orb);
	CHECK(send(c, 1, reg, 8u << 16, 4, DATA - 16, 8) == 0x11);
}

static void login_orb(unsigned function, unsigned id)
{
	memset(ram + ORB, 0, 32);
	fw_put_be32(ram + ORB + 8, 0xffc10000u); fw_put_be32(ram + ORB + 12, RESP);
	fw_put_be32(ram + ORB + 16, 1u << 31 | function << 16 | id); fw_put_be32(ram + ORB + 20, 16);
	fw_put_be32(ram + ORB + 24, (uint32_t)(FIFO >> 32)); fw_put_be32(ram + ORB + 28, (uint32_t)FIFO);
}

static void command(uint32_t at, uint32_t data, uint32_t flags, const uint8_t *cdb, unsigned n)
{
	memset(ram + at, 0, 32);
	fw_put_be32(ram + at, 0x80000000u);
	fw_put_be32(ram + at + 8, 0xffc10000u); fw_put_be32(ram + at + 12, data);
	fw_put_be32(ram + at + 16, 1u << 31 | 2u << 24 | 9u << 20 | flags);
	memcpy(ram + at + 20, cdb, n);
}

/* --- isochronous transfer --------------------------------------------------- */

// A device that keeps what it hears and says what it is told to, or, as an
// echo, sends every packet back on another channel two cycles later
class IsoNode : public FwNode {
public:
	struct Heard { uint32_t cycle; FwIsoPacket p; uint8_t data[64]; };
	Heard heard[16];
	unsigned count, calls;
	bool active, echo;
	FwIsoPacket say[4];
	unsigned says;
	uint64_t bytes;
	uint32_t last_cycle, gaps;
	uint64_t channels; unsigned told;       // IsoListen
	uint8_t line[4][FW_MAX_ISO]; int line_len[4];
	IsoNode() { Clear(); }
	void Clear()
	{
		count = calls = says = 0; active = echo = false; bytes = 0; gaps = 0; last_cycle = 0;
		channels = 0; told = 0;
		memset(heard, 0, sizeof heard); memset(say, 0, sizeof say);
		for (unsigned i = 0; i < 4; i++) line_len[i] = -1;
	}
	static unsigned Number(uint32_t cycle) { return (cycle >> 25) * 8000 + (cycle >> 12 & 0x1fff); }
	int Read(uint64_t, void *b, size_t n) { memset(b, 0x31, n); return FW_RCODE_COMPLETE; }
	int Write(uint64_t, const void *, size_t) { return FW_RCODE_COMPLETE; }
	bool IsoActive() const { return active; }
	void IsoListen(uint64_t c) { channels = c; told++; }
	void IsoReceive(uint32_t cycle, const FwIsoPacket &p)
	{
		calls++;
		if (count && Number(cycle) != Number(last_cycle) + 1) gaps++;
		last_cycle = cycle;
		if (count < 16) {
			heard[count].cycle = cycle; heard[count].p = p;
			memcpy(heard[count].data, p.data, p.len < 64 ? p.len : 64);
		}
		count++;
		bytes += p.len;
		if (echo) {
			const unsigned slot = (Number(cycle) + 2) & 3;
			memcpy(line[slot], p.data, p.len); line_len[slot] = p.len;
		}
	}
	bool IsoSend(uint32_t cycle, unsigned n, FwIsoPacket *p, void *buf)
	{
		calls++;
		if (echo) {
			const unsigned slot = Number(cycle) & 3;
			if (n || line_len[slot] < 0) return false;
			memcpy(buf, line[slot], (size_t)line_len[slot]);
			p->channel = 1; p->tag = 1; p->len = (uint16_t)line_len[slot];
			line_len[slot] = -1;
			return true;
		}
		if (n >= says) return false;
		*p = say[n];
		return true;
	}
};

enum { IT0 = 0x200, IR0 = 0x400, PROG = 0x30000, BUF = 0x40000, RUN = 1 << 15, WAKE = 1 << 12, DEAD = 1 << 11, ACTIVE = 1 << 10,
       LAST_IRQ = 1 << 28 | 1 << 27 | 3 << 20 | 3 << 18 };

static void cycles(FwOhci &c, unsigned n) { now += n * 125000ull; c.Tick(); }
static uint32_t stamp_now() { return (uint32_t)(now / 125000 / 8000 & 7) << 13 | (uint32_t)(now / 125000 % 8000); }

static void iso_start(FwOhci &c, IsoNode &node)
{
	node.Clear();
	c.PowerOn();
	c.Attach(&node);
	now = 3 * 1000000000ull + 7990 * 125000ull;     // the second changes on the way
	start(c);
	c.WriteReg(0xe0, 1u << 21);
	c.WriteReg(0x84, 0xffffffffu);
	c.WriteReg(0x98, 0xffffffffu); c.WriteReg(0xa8, 0xffffffffu);
	c.WriteReg(0x88, 0xc0u);
}

// OUTPUT_MORE-Immediate with the header, then OUTPUT_LAST: three descriptors
static void it_block(uint32_t at, uint32_t data, unsigned len, uint32_t next, uint32_t skip, unsigned channel = 9)
{
	put(at, 2u << 24 | 8); put(at + 4, 0); put(at + 8, skip); put(at + 12, 0);
	put(at + 16, 2u << 16 | 1u << 14 | channel << 8 | 0xa0 | 5); put(at + 20, len << 16); put(at + 24, 0); put(at + 28, 0);
	put(at + 32, LAST_IRQ | len); put(at + 36, data); put(at + 40, next); put(at + 44, 0);
}
static void in_desc(uint32_t at, unsigned cmd, uint32_t flags, unsigned size, uint32_t to, uint32_t next)
{
	put(at, cmd << 28 | flags | size); put(at + 4, to); put(at + 8, next); put(at + 12, size);
}
static bool dead(FwOhci &c, uint32_t reg, unsigned event)
{
	const uint32_t v = c.ReadReg(reg);
	const bool is = (v & DEAD) && !(v & ACTIVE) && (v & 31) == event && (c.ReadReg(0x80) & 1u << 24);
	c.WriteReg(reg + 4, RUN);
	c.WriteReg(0x84, 1u << 24);
	return is && !(c.ReadReg(reg) & DEAD);
}

static void test_iso_transmit(FwOhci &c, IsoNode &node)
{
	iso_start(c, node);
	CHECK(c.ReadReg(0x98) == 15 && c.ReadReg(0xa8) == 15);
	for (unsigned i = 0; i < 64; i++) ram[BUF + i] = (uint8_t)(i + 1);

	// Nothing isochronous runs: the device is not asked
	cycles(c, 50);
	CHECK(node.calls == 0);

	// A packet of three fragments (13 bytes, padded), an empty packet, a cycle
	// with none, a plain one; the program then ends
	const uint32_t a = PROG, b = PROG + 0x100, n = PROG + 0x200, e = PROG + 0x300, f = PROG + 0x400;
	it_block(a, 0, 13, 0, 0);
	put(a + 32, 3); put(a + 36, BUF + 1); put(a + 40, 0);
	put(a + 48, 6); put(a + 52, BUF + 20);
	put(a + 64, 1u << 28 | 1u << 27 | 3u << 18 | 4); put(a + 68, BUF + 40); put(a + 72, b | 2); put(a + 76, 0);
	put(b, 1u << 28 | 1u << 27 | 2u << 24 | 3u << 18 | 8); put(b + 4, 0); put(b + 8, n | 1); put(b + 12, 0);
	put(b + 16, 1u << 16 | 3u << 8 | 0xa0); put(b + 20, 0);
	put(n, 1u << 28 | 1u << 27 | 3u << 18); put(n + 4, 0); put(n + 8, e | 3); put(n + 12, 0);
	it_block(e, BUF, 8, 0, 0);
	c.WriteReg(IT0 + 0xc, a | 5);
	now += 3 * 125000;                              // cycles from before the start are not made up for
	c.WriteReg(IT0, RUN);
	CHECK((c.ReadReg(IT0) & (RUN | ACTIVE)) == (RUN | ACTIVE));
	c.Tick();
	CHECK(node.count == 0);                         // not in a cycle that has begun
	const uint32_t first = stamp_now() + 1;
	cycles(c, 3);
	CHECK(node.count == 2 && !irq_level);
	cycles(c, 5);
	CHECK(node.count == 3 && irq_level && c.ReadReg(0x90) == 1 && (c.ReadReg(0x80) & 0x40));
	static const uint8_t want[16] = { 2, 3, 4, 21, 22, 23, 24, 25, 26, 41, 42, 43, 44, 0, 0, 0 };
	CHECK(node.heard[0].p.len == 13 && !memcmp(node.heard[0].data, want, 13));
	CHECK(node.heard[0].p.channel == 9 && node.heard[0].p.tag == 1 && node.heard[0].p.sy == 5 && node.heard[0].p.speed == 2);
	CHECK(node.heard[1].p.len == 0 && node.heard[1].p.channel == 3 && node.heard[1].p.speed == 1);
	CHECK((node.heard[0].cycle >> 12 & 0xffff) == first && (node.heard[2].cycle >> 12 & 0xffff) == first + 3);
	CHECK(get(a + 76) == ((RUN | ACTIVE | 2u << 5 | 0x11) << 16 | first));
	CHECK(get(b + 12) == ((RUN | ACTIVE | 1u << 5 | 0x11) << 16 | (first + 1)));
	CHECK((get(n + 12) & 0xffff) == first + 2 && (get(e + 44) & 0xffff) == first + 3);
	CHECK((c.ReadReg(IT0) & (RUN | ACTIVE)) == RUN);
	c.WriteReg(0x94, 1);
	CHECK(!irq_level && !(c.ReadReg(0x80) & 0x40));

	// Extended and woken; without the extension, waking does nothing
	c.WriteReg(IT0, WAKE);
	CHECK(!(c.ReadReg(IT0) & (WAKE | ACTIVE)));
	it_block(f, BUF + 4, 4, 0, 0);
	put(e + 40, f | 3);
	cycles(c, 2);
	CHECK(node.count == 3);
	c.WriteReg(IT0, WAKE);
	CHECK(c.ReadReg(IT0) & ACTIVE);
	cycles(c, 2);
	CHECK(node.count == 4 && node.heard[3].data[0] == 5 && (get(f + 44) & 0xffff) == stamp_now() - 1);
	c.WriteReg(0x94, 1);
	c.WriteReg(IT0 + 4, RUN);
	CHECK(!(c.ReadReg(IT0) & RUN) && c.ReadReg(0x90) == 0);

	// Started by the cycle timer, over the change of the second
	node.Clear();
	it_block(a, BUF, 8, a | 3, a | 3);
	const uint32_t match = (uint32_t)((now / 125000 + 20) / 8000 & 3) << 13 | (uint32_t)((now / 125000 + 20) % 8000);
	const uint32_t due = stamp_now() + 20 >= (4u << 13) ? stamp_now() + 20 : (4u << 13) + ((uint32_t)(now / 125000) + 20) % 8000;
	c.WriteReg(IT0 + 0xc, a | 3);
	c.WriteReg(IT0, 1u << 31 | match << 16 | RUN);
	CHECK((c.ReadReg(IT0) & (RUN | ACTIVE)) == RUN);
	cycles(c, 19);
	CHECK(node.count == 0 && !(c.ReadReg(IT0) & ACTIVE));
	cycles(c, 3);
	CHECK(node.count == 3 && (node.heard[0].cycle >> 12 & 0xffff) == due);
	CHECK((c.ReadReg(IT0) & (1u << 31 | ACTIVE)) == ACTIVE);

	// Uneven ticks: one packet for each cycle, none twice, none left out
	const uint64_t from = now / 125000;
	const unsigned had = node.count;
	for (unsigned i = 0; i < 3000; i++) {
		now += 1000000 + i % 7 * 333333;
		c.Tick();
	}
	for (unsigned i = 0; i < 20; i++) c.Tick();
	CHECK(node.count - had == now / 125000 - from && node.gaps == 0 && c.stats.iso_lost_cycles == 0);

	// Held up for a second: a list that skips to itself resumes, and the loss is reported
	c.WriteReg(0x84, 1u << 22);
	const unsigned before = node.count;
	cycles(c, 8000);
	CHECK(c.stats.iso_lost_cycles == 7200 && (c.ReadReg(0x80) & 1u << 22) && node.count == before + 64);
	for (unsigned i = 0; i < 20; i++) c.Tick();
	CHECK(node.count == before + 800 && node.gaps == 1);
	// ... and one with no skip address ends (9.1.3), telling the Mac
	put(a, 2u << 24 | 3u << 20 | 8); put(a + 8, 0); put(a + 32, 1u << 28 | 3u << 18 | 8);
	c.WriteReg(0x94, 1);
	cycles(c, 1000);
	CHECK(node.count == before + 800 && !(c.ReadReg(IT0) & ACTIVE) && c.ReadReg(0x90) == 1);
	c.WriteReg(IT0 + 4, RUN);
	c.WriteReg(0x94, 1);

	// Two contexts; STORE_VALUE; stopping one reports it
	node.Clear();
	put(a, 8u << 28 | 6u << 24 | 0x1234); put(a + 4, BUF + 0x100); put(a + 8, 0);
	put(BUF + 0x100, 0xffffffffu);
	it_block(a + 16, BUF, 8, a | 4, a | 4);
	it_block(b, BUF + 8, 4, b | 3, b | 3, 33);
	c.WriteReg(IT0 + 0xc, a | 4); c.WriteReg(IT0 + 0x1c, b | 3);
	c.WriteReg(IT0, RUN); c.WriteReg(IT0 + 0x10, RUN);
	cycles(c, 4);
	CHECK(node.count == 8 && node.heard[0].p.channel == 9 && node.heard[1].p.channel == 33 && node.heard[0].cycle == node.heard[1].cycle);
	CHECK(get(BUF + 0x100) == 0x1234 && c.ReadReg(0x90) == 3);
	c.WriteReg(0x94, 3);
	c.WriteReg(IT0 + 4, RUN);
	CHECK(c.ReadReg(0x90) == 1);

	// A bad context dies alone: no OUTPUT_LAST, a bad count, a list outside memory
	node.Clear();
	put(a, 2u << 24 | 8);
	c.WriteReg(IT0 + 0xc, a | 2); c.WriteReg(IT0, RUN);
	cycles(c, 4);
	CHECK(node.count == 4 && dead(c, IT0, 0x0e));
	c.WriteReg(IT0 + 0xc, a | 9); c.WriteReg(IT0, RUN);
	CHECK(dead(c, IT0, 0x0e));
	c.WriteReg(IT0 + 0xc, 0xfff00003u); c.WriteReg(IT0, RUN);
	cycles(c, 1);
	CHECK(dead(c, IT0, 6));
	// Data that cannot be read is reported, and the list goes on (13.2.3)
	it_block(a, 0xfff00000u, 8, e | 3, 0);
	it_block(e, BUF, 8, 0, 0);
	c.WriteReg(IT0 + 0xc, a | 3); c.WriteReg(IT0, RUN);
	node.Clear();
	cycles(c, 2);
	CHECK((get(a + 44) >> 16 & 31) == 7 && (get(e + 44) >> 16 & 31) == 0x11 && node.count == 3);
	// A header that promises more than there is, and a packet too large
	it_block(a, BUF, 8, b | 3, 0); put(a + 20, 12u << 16);
	it_block(b, BUF, 4097, 0, 0);
	c.WriteReg(IT0 + 0x14, RUN); c.WriteReg(IT0 + 4, RUN);
	c.WriteReg(IT0 + 0xc, a | 3); c.WriteReg(IT0, RUN);
	node.Clear();
	cycles(c, 3);
	CHECK(node.count == 0 && (get(a + 44) >> 16 & 31) == 0x0e && (get(b + 44) >> 16 & 31) == 0x0e);

	// Big-endian data (noByteSwapData); Mac OS 9.2.1 clears the bit
	it_block(a, BUF, 8, 0, 0);
	c.WriteReg(IT0 + 4, RUN); c.WriteReg(IT0 + 0xc, a | 3); c.WriteReg(IT0, RUN);
	c.WriteReg(0x50, 1u << 30);
	cycles(c, 1);
	CHECK(node.count == 1 && node.heard[0].data[0] == 4 && node.heard[0].data[3] == 1 && node.heard[0].data[4] == 8);
	c.WriteReg(0x54, 1u << 30);

	// No cycle master, no cycles
	it_block(a, BUF, 8, a | 3, a | 3);
	c.WriteReg(IT0 + 4, RUN); c.WriteReg(IT0 + 0xc, a | 3);
	c.WriteReg(0xe4, 1u << 21);
	c.WriteReg(IT0, RUN);
	cycles(c, 10);
	CHECK(node.count == 1);
	c.WriteReg(0xe0, 1u << 21);
	cycles(c, 10);
	CHECK(node.count == 11);
}

static void test_iso_receive(FwOhci &c, IsoNode &node)
{
	static uint8_t body[FW_MAX_ISO];
	for (unsigned i = 0; i < sizeof body; i++) body[i] = (uint8_t)(i * 3 + 1);
	const FwIsoPacket ten = { 9, 1, 7, 2, 10, body };
	const uint32_t a = PROG, b = PROG + 0x100, e = PROG + 0x200;

	// One packet to a buffer: header apart, as Linux does it; then all in one,
	// too small; then the end of the list
	iso_start(c, node);
	node.says = 1; node.say[0] = ten;
	in_desc(a, 2, 1u << 27, 8, BUF, 0); in_desc(a + 16, 2, 1u << 27, 4, BUF + 8, 0); in_desc(a + 32, 3, 1u << 27 | 3u << 20 | 3u << 18, 100, BUF + 16, b | 1);
	in_desc(b, 3, 1u << 27 | 3u << 18, 12, BUF + 0x100, e | 2);
	in_desc(e, 2, 1u << 27, 64, BUF + 0x200, 0); in_desc(e + 16, 3, 1u << 27 | 3u << 20 | 3u << 18, 64, BUF + 0x300, 0);
	c.WriteReg(IR0 + 0xc, a | 3); c.WriteReg(IR0 + 0x10, 1u << 29 | 9);
	c.WriteReg(IR0, 1u << 30 | RUN);
	cycles(c, 1);
	const uint32_t first = stamp_now();
	const uint32_t header = 10u << 16 | 1u << 14 | 9u << 8 | 0xa7;
	CHECK((get(BUF) & 0xffff) == first && get(BUF + 4) == header);
	CHECK(!memcmp(ram + BUF + 8, body, 4) && !memcmp(ram + BUF + 16, body + 4, 6) && ram[BUF + 22] == 0);
	CHECK(get(a + 12) == 8 && get(a + 28) == 4);     // only the last buffer is marked
	CHECK(get(a + 44) == ((RUN | ACTIVE | 2u << 5 | 0x11) << 16 | 94));
	CHECK(c.ReadReg(0xa0) == 1 && irq_level && (c.ReadReg(0x80) & 0x80));
	c.WriteReg(0xa4, 1);
	CHECK(!irq_level);
	cycles(c, 1);
	CHECK((get(b + 12) >> 16 & 31) == 2 && !(get(b + 12) & 0xffff) && !memcmp(ram + BUF + 0x108, body, 4) && ram[BUF + 0x10c] == 0);
	cycles(c, 3);
	CHECK((get(e + 12) & 0xffff) == 46 && get(e + 28) == 64);
	CHECK((c.ReadReg(IR0) & (RUN | ACTIVE)) == RUN && c.ReadReg(0xa0) == 1);
	CHECK(c.stats.iso_received == 2 && c.stats.iso_dropped >= 1);

	// More room, and awake
	in_desc(b, 3, 1u << 27 | 3u << 18, 64, BUF + 0x400, 0);
	put(e + 24, b | 1);
	c.WriteReg(IR0, WAKE);
	cycles(c, 2);
	CHECK((get(BUF + 0x400) & 0xffff) == stamp_now() - 1 && (get(b + 12) & 0xffff) == 46);
	c.WriteReg(IR0 + 4, RUN | 1u << 30);

	// The filters: channel, tag, tag1SyncFilter, and waiting for a sync value
	in_desc(b, 3, 1u << 27 | 3u << 18 | 3u << 16, 64, BUF, b | 1);
	struct { uint32_t match; bool takes; } const f[] = {
		{ 1u << 29 | 8, false }, { 1u << 28 | 9, false }, { 15u << 28 | 7u << 8 | 9, true }, { 1u << 29 | 7u << 8 | 0x40 | 9, false },
		{ 1u << 29 | 6u << 8 | 9, false }, { 1u << 29 | 7u << 8 | 9, true } };
	for (unsigned i = 0; i < sizeof f / sizeof f[0]; i++) {
		put(b + 12, 64);
		c.WriteReg(IR0 + 0xc, b | 1); c.WriteReg(IR0 + 0x10, f[i].match); c.WriteReg(IR0, RUN);
		cycles(c, 1);
		CHECK((get(b + 12) >> 16 != 0) == f[i].takes);
		CHECK(c.ReadReg(IR0) & ACTIVE);
		c.WriteReg(IR0 + 4, RUN);
	}
	CHECK(!memcmp(ram + BUF, body, 10) && (get(b + 12) & 0xffff) == 54);   // without the header

	// A buffer outside memory loses its packet only; dual-buffer mode is refused
	in_desc(b, 3, 1u << 27 | 3u << 18, 64, 0xfff00000u, a | 1);
	in_desc(a, 3, 1u << 27 | 3u << 18, 64, BUF, 0);
	c.WriteReg(IR0 + 0xc, b | 1); c.WriteReg(IR0, RUN);
	cycles(c, 2);
	CHECK((get(b + 12) >> 16 & 31) == 8 && (get(a + 12) >> 16 & 31) == 0x11);
	c.WriteReg(IR0 + 4, RUN);
	c.WriteReg(IR0 + 0xc, b | 2); c.WriteReg(IR0, 1u << 27 | RUN);
	CHECK(dead(c, IR0, 0x0e));
	c.WriteReg(IR0 + 4, 1u << 27);

	// Buffer fill with headers: 20 bytes a packet into buffers of 32, 4 and
	// 24; packet 2 lies in all three, so the middle one is never marked
	memset(ram + BUF, 0xee, 0x100);
	in_desc(a, 2, 1u << 27 | 3u << 20 | 3u << 18, 32, BUF, (a + 16) | 1);
	in_desc(a + 16, 2, 1u << 27 | 3u << 18, 4, BUF + 0x40, (a + 32) | 1);
	in_desc(a + 32, 2, 1u << 27 | 3u << 18, 24, BUF + 0x80, 0);
	c.WriteReg(0xa4, 15);
	c.WriteReg(IR0 + 0xc, a | 1); c.WriteReg(IR0, 1u << 31 | 1u << 30 | RUN);
	cycles(c, 1);
	CHECK(get(BUF) == header && !memcmp(ram + BUF + 4, body, 10) && ram[BUF + 14] == 0 && ram[BUF + 15] == 0);
	CHECK(get(BUF + 16) == ((RUN | ACTIVE | 2u << 5 | 0x11) << 16 | stamp_now()));
	CHECK((get(a + 12) & 0xffff) == 12 && (get(a + 12) >> 16 & ACTIVE) && c.ReadReg(0xa0) == 0);
	cycles(c, 1);
	CHECK((get(a + 12) & 0xffff) == 0 && get(a + 28) == 4 && (get(a + 44) & 0xffff) == 20 && c.ReadReg(0xa0) == 1);
	CHECK(get(BUF + 20) == header && !memcmp(ram + BUF + 24, body, 8) && !memcmp(ram + BUF + 0x40, body + 8, 2));
	cycles(c, 1);
	CHECK((get(a + 44) & 0xffff) == 0);
	// Full: nothing more is written, and it stays active for more buffers
	const uint32_t dropped = c.stats.iso_dropped;
	cycles(c, 3);
	CHECK(c.stats.iso_dropped == dropped + 3 && (c.ReadReg(IR0) & ACTIVE) && ram[BUF + 0x98] == 0xee);
	// Another, too short for a whole packet: it is backed out
	in_desc(a + 48, 2, 1u << 27 | 3u << 18, 16, BUF + 0xc0, 0);
	put(a + 40, (a + 48) | 1);
	c.WriteReg(IR0, WAKE);
	cycles(c, 1);
	CHECK(get(a + 60) == 16 && ram[BUF + 0xc0] == 0xee);
	in_desc(a + 64, 2, 1u << 27 | 3u << 18, 32, BUF + 0xe0, 0);
	put(a + 56, (a + 64) | 1);
	c.WriteReg(IR0, WAKE);
	cycles(c, 1);
	CHECK((get(a + 60) >> 16) && (get(a + 76) & 0xffff) == 28 && get(BUF + 0xc0) == header);
	c.WriteReg(IR0 + 4, RUN | 3u << 30);

	// Buffer fill without headers: only the data, at any alignment
	in_desc(a, 2, 1u << 27 | 3u << 18, 64, BUF + 1, 0);
	c.WriteReg(IR0 + 0xc, a | 1); c.WriteReg(IR0, 1u << 31 | RUN);
	cycles(c, 3);
	CHECK((get(a + 12) & 0xffff) == 34 && !memcmp(ram + BUF + 1, body, 10) && !memcmp(ram + BUF + 21, body, 10));
	c.WriteReg(IR0 + 4, RUN | 1u << 31);
	// A buffer that waits for a sync value refuses packets with another
	in_desc(a, 2, 1u << 27 | 3u << 18 | 3u << 16, 64, BUF, 0);
	c.WriteReg(IR0 + 0xc, a | 1); c.WriteReg(IR0 + 0x10, 1u << 29 | 6u << 8 | 9); c.WriteReg(IR0, 1u << 31 | RUN);
	cycles(c, 2);
	CHECK(get(a + 12) == 64);
	node.say[0].sy = 6;
	cycles(c, 1);
	CHECK((get(a + 12) & 0xffff) == 54);
	node.say[0].sy = 7;
	c.WriteReg(IR0 + 4, RUN | 1u << 31);

	// Several channels in one context, which goes before the one for channel 40
	node.says = 3; node.say[1] = ten; node.say[1].channel = 40; node.say[2] = ten; node.say[2].channel = 41;
	in_desc(a, 2, 1u << 27 | 3u << 18, 0x400, BUF, 0);
	in_desc(b, 3, 1u << 27 | 3u << 18, 64, BUF + 0x800, 0);
	c.WriteReg(0x70, 1u << 8); c.WriteReg(0x78, 1u << 9);
	c.WriteReg(IR0 + 0x2c, a | 1); c.WriteReg(IR0 + 0x30, 15u << 28); c.WriteReg(IR0 + 0x20, 1u << 31 | 1u << 30 | 1u << 28 | RUN);
	c.WriteReg(IR0 + 0xc, b | 1); c.WriteReg(IR0 + 0x10, 15u << 28 | 40); c.WriteReg(IR0, RUN);
	cycles(c, 2);
	CHECK(node.channels == (1ull << 40 | 1ull << 9));       // the device knows what the Mac hears
	CHECK((get(a + 12) & 0xffff) == 0x400 - 80 && (get(BUF) >> 8 & 63) == 9 && (get(BUF + 20) >> 8 & 63) == 40 && get(b + 12) == 64);
	c.WriteReg(IR0 + 0x24, RUN | 13u << 28);
	cycles(c, 1);
	CHECK((get(b + 12) >> 16 & 31) == 0x11 && node.channels == 1ull << 40);
	const unsigned told = node.told;
	cycles(c, 2);
	CHECK(node.told == told);
	c.Attach(&node);                                // plugged in again: it is told again
	cycles(c, 1);
	CHECK(node.told == told + 1 && node.channels == 1ull << 40);
	c.WriteReg(0x84, 1u << 17);
	c.WriteReg(IR0 + 4, RUN);
	cycles(c, 1);
	CHECK(node.channels == 0);

	// The largest packet; and starting at a cycle
	node.says = 1; node.say[0].len = FW_MAX_ISO;
	in_desc(a, 3, 1u << 27 | 3u << 18, FW_MAX_ISO, BUF, 0);
	const uint32_t at = (uint32_t)((now / 125000 + 5) / 8000 & 3) << 13 | (uint32_t)((now / 125000 + 5) % 8000);
	c.WriteReg(IR0 + 0xc, a | 1); c.WriteReg(IR0 + 0x10, 1u << 29 | at << 12 | 9); c.WriteReg(IR0, 1u << 29 | RUN);
	cycles(c, 4);
	CHECK(get(a + 12) == FW_MAX_ISO);
	cycles(c, 1);
	CHECK(get(a + 12) == (RUN | ACTIVE | 2u << 5 | 0x11) << 16 && !memcmp(ram + BUF, body, FW_MAX_ISO));
}

// Audio both ways at once, in packets of the size a Digi 002 uses at 48 kHz
// (two CIP quadlets and 6 blocks of 19), with register reads and a bus reset
// between. This is about the transport: the device is only an echo.
static void test_iso_duplex(FwOhci &c, IsoNode &node)
{
	iso_start(c, node);
	node.echo = true;
	enum { LEN = 8 + 6 * 19 * 4, RING = 80, OUT = 0x50000, IN = 0x90000 };
	for (unsigned i = 0; i < RING; i++) {
		const uint32_t t = PROG + i * 48, r = PROG + 0x2000 + i * 16;
		it_block(t, OUT + i * 512, LEN, (PROG + (i + 1) % RING * 48) | 3, t | 3, 0);
		if (i % 8 != 7) put(t + 32, get(t + 32) & ~(3u << 20));
		in_desc(r, 3, 1u << 27 | (i % 8 == 7 ? 3u << 20 : 0) | 3u << 18, LEN + 8, IN + i * 512, (PROG + 0x2000 + (i + 1) % RING * 16) | 1);
	}
	c.WriteReg(IR0 + 0xc, (PROG + 0x2000) | 1); c.WriteReg(IR0 + 0x10, 1u << 29 | 1); c.WriteReg(IR0, 1u << 30 | RUN);
	c.WriteReg(IT0 + 0xc, PROG | 3); c.WriteReg(IT0, RUN);
	unsigned out = 0, in = 0, bad = 0, irqs = 0;
	uint32_t want = 0, stamp = 0;
	for (unsigned ms = 0; ms < 4000; ms++) {
		// The Mac keeps the next 40 cycles filled
		for (; out < ms * 8 + 40; out++)
			for (unsigned k = 0; k < LEN; k += 4) put(OUT + out % RING * 512 + k, out * 131 + k);
		if (ms == 2000) {
			c.WriteReg(0xec, 1u << 14 | 1u << 8 | 0x7f);
			c.Tick();
			c.WriteReg(0x84, 0x30000u);
		}
		if (ms % 100 == 50) CHECK(send(c, 0, 0xffffe0000004ull, 1, 4) == 0x11);
		cycles(c, 8);
		if (c.ReadReg(0xa0) & 1) { irqs++; c.WriteReg(0xa4, 1); }
		for (;; in++) {
			const uint32_t r = PROG + 0x2000 + in % RING * 16, p = IN + in % RING * 512;
			if (!(get(r + 12) >> 16)) break;
			const uint32_t s = get(p) & 0xffff;
			if (in && s != ((stamp & 0x1fff) == 7999 ? (((stamp >> 13) + 1) & 7) << 13 : stamp + 1)) bad++;
			stamp = s;
			for (unsigned k = 0; k < LEN; k += 4) if (get(p + 8 + k) != want * 131 + k) { bad++; break; }
			want++;
			put(r + 12, LEN + 8);
		}
	}
	CHECK(bad == 0 && node.count == 32000 && in == 32000 - 2 && irqs >= 3990);
	CHECK((node.bytes - node.count * 8ull) / 76 == 48000 * 4);
	CHECK(node.gaps == 0 && c.stats.iso_lost_cycles == 0);
	CHECK((c.ReadReg(IT0) & ACTIVE) && (c.ReadReg(IR0) & ACTIVE));
}

static void test_iso()
{
	{ FwOhci c; IsoNode node; c.Bind(memory, 0, irq, 0, clock_ns, 0); test_iso_transmit(c, node); }
	{ FwOhci c; IsoNode node; c.Bind(memory, 0, irq, 0, clock_ns, 0); test_iso_receive(c, node); }
	{ FwOhci c; IsoNode node; c.Bind(memory, 0, irq, 0, clock_ns, 0); test_iso_duplex(c, node); }
}

// With an argument, a disk of the host's: its first blocks are overwritten,
// so it must be exactly the size of the one `make test-fw-device` creates.
int main(int argc, char **argv)
{
	char temp[] = "/tmp/fwdisk.XXXXXX";
	const char *path = argc > 1 ? argv[1] : temp;
	const unsigned blocks = argc > 1 ? 2048 : 1000;
	if (argc > 1) {
		FwSbp2Disk probe;
		if (!probe.Open(path, false) || probe.blocks() != blocks) {
			fprintf(stderr, "%s is not the test's disk\n", path);
			return 1;
		}
	}
	const int fd = argc > 1 ? open(path, O_RDWR) : mkstemp(temp);
	if (fd < 0) { perror(path); return 1; }
	for (unsigned i = 0; i < blocks; i++) {
		uint8_t b[512];
		for (unsigned k = 0; k < 512; k++) b[k] = (uint8_t)(i * 7 + k);
		if (write(fd, b, 512) != 512) return 1;
	}
	FwOhci c;
	c.Bind(memory, 0, irq, 0, clock_ns, 0);

	// Nothing attached: one self-ID, and a request finds nobody
	start(c);
	CHECK((c.ReadReg(0x68) & 0x7fc) == 3u << 2);
	CHECK((c.ReadReg(0xe8) & 0xc000003fu) == 0xc0000000u);
	CHECK(irq_level && (c.ReadReg(0x80) & 0x30000u) == 0x30000u);
	CHECK(get(SELFID + 4) == ~get(SELFID + 8));
	CHECK(c.ReadReg(0x80) & 0x10u);                  // the marker arrived as a request
	c.WriteReg(0x84, 0x30010u);
	CHECK(!irq_level);
	CHECK(send(c, 4, FW_CONFIG_ROM, 0, 3, 0, 0, 5) == 3);

	// The disk
	FwSbp2Disk disk;
	CHECK(!disk.Open("/nonexistent", false));
	CHECK(disk.Open(path, true) && disk.blocks() == blocks);
	c.Attach(&disk);
	start(c);
	CHECK((c.ReadReg(0x68) & 0x7fc) == 5u << 2);
	CHECK((c.ReadReg(0xe8) & 63) == 1);
	CHECK((get(SELFID) >> 16 & 0xff) == (c.ReadReg(0x68) >> 16 & 0xff));
	CHECK(get(SELFID + 4) >> 24 == 0x80 && get(SELFID + 12) >> 24 == 0x81);
	CHECK((get(ARQ_BUF) >> 4 & 15) == 14 && (get(ARQ_BUF + 12) >> 16 & 0x1f) == 9);     // the bus reset marker
	arq_pos = 16;

	// Nothing is sent until the Mac has cleared busReset
	send(c, 4, FW_CONFIG_ROM, 0, 3);
	CHECK(get(AT + 12) == 0);
	c.WriteReg(0x84, 0x30000u);
	CHECK((get(AT + 12) >> 16 & 0x1f) == 0x12);
	ars_pos = 20;

	c.WriteReg(0x100, 1u << 31); c.WriteReg(0x110, 1u << 31);
	CHECK(rom(c, 1) == 0x31333934u);
	CHECK(rom(c, 0) >> 24 == 4);
	uint32_t mgmt = 0;
	const unsigned root = 5, unit = root + 4 + (rom(c, root + 4) & 0xffffff);
	CHECK(rom(c, root + 4) >> 24 == 0xd1);
	for (unsigned i = 1; i <= rom(c, unit) >> 16; i++)
		if (rom(c, unit + i) >> 24 == 0x54) mgmt = rom(c, unit + i) & 0xffffff;
	CHECK(mgmt != 0);
	CHECK(send(c, 4, 0xfffff0500000ull, 0, 3) == 0x12);         // an address the disk does not have
	CHECK((get(ARS_BUF + ars_pos + 4) >> 12 & 15) == FW_RCODE_ADDRESS_ERROR);
	ars_pos += 20;

	// Login
	login_orb(0, 0);
	orb_ptr(c, FW_CSR_BASE + mgmt * 4, ORB);
	CHECK(status(ORB) >> 16 == 0x4100);
	const uint64_t agent = (uint64_t)(fw_be32(ram + RESP + 4) & 0xffff) << 32 | fw_be32(ram + RESP + 8);
	const unsigned id = fw_be32(ram + RESP) & 0xffff;
	CHECK(agent > FW_CSR_BASE);

	// READ CAPACITY
	const uint8_t cap[10] = { 0x25 };
	command(ORB, DATA, 1u << 27 | 8, cap, 10);
	orb_ptr(c, agent + 8, ORB);
	CHECK(status(ORB) >> 16 == 0x4100);
	CHECK(fw_be32(ram + DATA) == blocks - 1 && fw_be32(ram + DATA + 4) == 512);

	// READ(10) of 9 blocks through a page table with uneven segments
	const uint8_t rd[10] = { 0x28, 0, 0, 0, 0, 5, 0, 0, 9 };
	const unsigned seg[3] = { 100, 4000, 9 * 512 - 4100 };
	uint32_t at = DATA + 0x100;
	for (unsigned i = 0; i < 3; i++) {
		fw_put_be32(ram + TABLE + i * 8, seg[i] << 16); fw_put_be32(ram + TABLE + i * 8 + 4, at + i * 0x2000);
	}
	command(ORB, TABLE, 1u << 27 | 1u << 19 | 3, rd, 10);
	orb_ptr(c, agent + 8, ORB);
	CHECK(status(ORB) >> 16 == 0x4100);
	bool same = true;
	for (unsigned i = 0, pos = 0; i < 3; i++)
		for (unsigned k = 0; k < seg[i]; k++, pos++)
			same &= ram[at + i * 0x2000 + k] == (uint8_t)((5 + pos / 512) * 7 + pos % 512);
	CHECK(same);

	// Two commands chained, the second linked later and started by the doorbell
	const uint8_t wr[10] = { 0x2a, 0, 0, 0, 0, 20, 0, 0, 2 };
	memset(ram + DATA + 0x8000, 0xa5, 1024);
	command(ORB + 64, DATA + 0x8000, 1024, wr, 10);
	fw_put_be32(ram + ORB, 0); fw_put_be32(ram + ORB + 4, ORB + 64);
	CHECK(send(c, 0, agent + 0x10, 0, 4) == 0x11);
	CHECK(status(ORB + 64) >> 16 == 0x4100);
	uint8_t back[1024];
	CHECK(pread(fd, back, 1024, 20 * 512) == 1024 && !memcmp(back, ram + DATA + 0x8000, 1024));

	// Beyond the end: CHECK CONDITION with sense, the agent dead until reset
	const uint8_t far[10] = { 0x28, 0, 0, 0, (uint8_t)(blocks >> 8), (uint8_t)blocks, 0, 0, 1 };
	command(ORB, DATA, 1u << 27 | 512, far, 10);
	orb_ptr(c, agent + 8, ORB);
	const uint32_t s = ARQ_BUF + arq_pos + 24;
	CHECK((status(ORB) >> 24 & 0xf) == 0xf);
	CHECK(ram[s] == 2 && ram[s + 1] == 5 && ram[s + 2] == 0x21);
	CHECK(send(c, 0, agent + 4, 0, 4) == 0x11);
	command(ORB, DATA, 1u << 27 | 8, cap, 10);
	orb_ptr(c, agent + 8, ORB);
	CHECK(status(ORB) >> 16 == 0x4100);

	// A bus reset keeps the login for a reconnect
	c.WriteReg(0xec, 1u << 14 | 1u << 8 | 0x7f);
	c.Tick();
	CHECK((c.ReadReg(0x80) & 0x20000u) && c.stats.bus_resets >= 3);
	arq_pos += 16;
	c.WriteReg(0x84, 0x30000u);
	c.WriteReg(0x110, 1u << 31);
	login_orb(3, id);
	orb_ptr(c, FW_CSR_BASE + mgmt * 4, ORB);
	CHECK(status(ORB) >> 16 == 0x4100);

	// An ORB at an address the Mac's software answers for, as Mac OS 9 sends:
	// the disk's read arrives as a request, and the answer goes out by the
	// response context
	{
		const uint64_t soft = 0x000900000000ull;
		command(ORB, DATA, 1u << 27 | 8, cap, 10);
		memset(ram + DATA, 0, 8);
		fw_put_be32(ram + DATA - 16, (uint32_t)(soft >> 32)); fw_put_be32(ram + DATA - 12, (uint32_t)soft);
		CHECK(send(c, 1, agent + 8, 8u << 16, 4, DATA - 16, 8) == 0x11);
		for (unsigned turn = 0; turn < 2; turn++) {             // the ORB, then its next pointer
			const uint32_t p = ARQ_BUF + arq_pos;
			CHECK((get(p) >> 4 & 15) == 5 && get(p + 8) == (uint32_t)soft && (get(p + 4) & 0xffff) == 9);
			const uint32_t n = get(p + 12) >> 16, label = get(p) >> 10 & 63;
			CHECK(n == (turn ? 8u : 32u));
			arq_pos += 20;
			c.Tick();
			CHECK((get(ARQ_BUF + arq_pos) >> 4 & 15) == 0);     // nothing more until the answer
			const uint32_t rsp = 0x1100;
			c.WriteReg(0x1a4, 1u << 15);
			put(rsp, 2u << 24 | 16); put(rsp + 4, 0); put(rsp + 8, 0); put(rsp + 12, 0);
			put(rsp + 16, 2u << 16 | label << 10 | 1u << 8 | 7u << 4); put(rsp + 20, 0xffc0u << 16);
			put(rsp + 24, 0); put(rsp + 28, n << 16);
			put(rsp + 32, 1u << 28 | 3u << 20 | 3u << 18 | n); put(rsp + 36, ORB); put(rsp + 40, 0); put(rsp + 44, 0);
			c.WriteReg(0x1ac, rsp | 3);
			c.WriteReg(0x1a0, 1u << 15);
			CHECK((get(rsp + 44) >> 16 & 0x1f) == 0x11);
		}
		const uint32_t p = ARQ_BUF + arq_pos;
		CHECK(fw_be32(ram + p + 16) == 0x41000009u && fw_be32(ram + p + 20) == 0);
		arq_pos += 28;
		CHECK(fw_be32(ram + DATA) == blocks - 1);

		// One that is never answered: the disk gives up after two seconds
		CHECK(send(c, 1, agent + 8, 8u << 16, 4, DATA - 16, 8) == 0x11);
		arq_pos += 20;
		now += 2100000000ull;
		c.Tick();
		CHECK(fw_be32(ram + ARQ_BUF + arq_pos + 16) >> 24 == 0x59);    // transport failure, dead
		arq_pos += 28;
		CHECK(send(c, 0, agent + 4, 0, 4) == 0x11);
		CHECK(disk.stats.errors == 1);
		disk.stats.errors = 0;
	}

	// Read only
	disk.Close();                                    // Linux gives a disk to one opener at a time
	CHECK(disk.Open(path, false));
	command(ORB, DATA + 0x8000, 1024, wr, 10);
	orb_ptr(c, agent + 8, ORB);
	const uint32_t s2 = ARQ_BUF + arq_pos + 24;
	status(ORB);
	CHECK(ram[s2 + 1] == 7 && ram[s2 + 2] == 0x27);

	// The bus's shared registers, the PHY and the cycle timer
	c.WriteReg(0x0c, 3); c.WriteReg(0x10, 0x3f); c.WriteReg(0x14, 0);
	CHECK((c.ReadReg(0x14) >> 31) && c.ReadReg(0x0c) == 0x3f);
	c.WriteReg(0xec, 1u << 15 | 2u << 8);
	CHECK((c.ReadReg(0xec) >> 16) == 0x82e3);
	c.WriteReg(0xf0, 5u << 25);
	now += 1000125000ull;
	CHECK(c.ReadReg(0xf0) == (6u << 25 | 1u << 12));

	// A descriptor outside memory stops the context and nothing else
	c.WriteReg(0x184, 1u << 15);
	c.WriteReg(0x18c, 0xfff00002u);
	c.WriteReg(0x180, 1u << 15);
	CHECK((c.ReadReg(0x180) & 1u << 11) && (c.ReadReg(0x80) & 1u << 24));

	CHECK(disk.stats.errors == 0);
	close(fd);
	if (argc < 2) unlink(path);
	test_iso();
	printf("%d checks, %d failed\n", checks, failures);
	return failures != 0;
}
