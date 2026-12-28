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
	printf("%d checks, %d failed\n", checks, failures);
	return failures != 0;
}
