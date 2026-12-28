/*
 *  test_fw_linux.cpp - the way from the Mac's emulated FireWire port through
 *  Linux to a device: a Mac driver's part is played here, the device must be
 *  the stand-in of fw_test_audio.h on a FireWire bus of Linux's.
 *
 *  test-firewire-bus.py runs it inside QEMU, as the first process.
 *
 *  Part of Copland OS (GPL v2 or later).
 */

#include "fw_linux.h"
#include "fw_ohci.h"
#include "fw_test_audio.h"
#include <fcntl.h>
#include <linux/firewire-cdev.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int failures, checks;
#define CHECK(c) do { checks++; if (!(c)) { failures++; printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)

static uint8_t ram[4 << 20];
static FwLinuxNode bus;
static FwOhci mac;

static int memory(void *, uint32_t a, void *b, size_t n, int w)
{
	if (a > sizeof ram || n > sizeof ram - a) return -1;
	if (w) memcpy(ram + a, b, n); else memcpy(b, ram + a, n);
	return 0;
}
static void irq(void *, bool) {}
static uint64_t clock_ns(void *) { return bus.Clock(); }
static uint64_t now()
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000000u + (uint64_t)t.tv_nsec;
}

static void put(uint32_t a, uint32_t v) { ram[a] = v; ram[a + 1] = v >> 8; ram[a + 2] = v >> 16; ram[a + 3] = v >> 24; }
static uint32_t get(uint32_t a) { return ram[a] | ram[a + 1] << 8 | ram[a + 2] << 16 | (uint32_t)ram[a + 3] << 24; }

enum { SELFID = 0x800, AT = 0x1000, ARQ = 0x2000, ARS = 0x2100, DATA = 0x3000, ARQ_BUF = 0x4000, ARS_BUF = 0x6000,
       ARSZ = 0x1000, IT = 0x10000, IR = 0x20000, OUT = 0x100000, IN = 0x200000, N = 512, ROOM = 1024, RUN = 1 << 15 };
static uint32_t arq_pos, ars_pos;
static unsigned plugged, unplugged, resets;

static void tick()
{
	switch (bus.Service()) {
	case FwLinuxNode::NONE: break;
	case FwLinuxNode::UNPLUGGED: unplugged++; mac.Attach(0); break;
	case FwLinuxNode::PLUGGED: plugged++; mac.Attach(&bus); break;
	case FwLinuxNode::RESET: resets++; mac.Attach(&bus); break;
	}
	mac.Tick();
	bus.Flush();
	if (mac.ReadReg(0x80) & 1u << 17)
		mac.WriteReg(0x84, 1u << 17);           // the bus reset is seen to
}

static void ms(unsigned n)
{
	const uint64_t end = now() + n * 1000000ull;
	do {
		tick();
		const struct timespec t = { 0, 1000000 };
		nanosleep(&t, 0);
	} while (now() < end);
}

static void start()
{
	mac.WriteReg(0x50, 1u << 16);
	mac.WriteReg(0x50, 1u << 19);
	mac.WriteReg(0x64, SELFID);
	mac.WriteReg(0xe0, 1u << 9 | 1u << 10 | 1u << 20 | 1u << 21);
	for (unsigned i = 0; i < 2; i++) {
		const uint32_t at = i ? ARS : ARQ, buf = i ? ARS_BUF : ARQ_BUF;
		put(at, 2u << 28 | 3u << 20 | 3u << 18 | ARSZ); put(at + 4, buf); put(at + 8, 0); put(at + 12, ARSZ);
	}
	mac.WriteReg(0x1cc, ARQ | 1); mac.WriteReg(0x1c0, RUN);
	mac.WriteReg(0x1ec, ARS | 1); mac.WriteReg(0x1e0, RUN);
	mac.WriteReg(0x100, 1u << 31);                  // requests from every node
	mac.WriteReg(0x50, 1u << 17);
}

// One request; returns the event, and a read's data in *out
static unsigned send(unsigned tcode, uint64_t off, const void *data, unsigned len, uint32_t *out = 0)
{
	const bool block = tcode == 1 || tcode == 5, inline_data = tcode == 0, rd = tcode >= 4;
	uint32_t q = 0;
	if (inline_data) q = fw_be32(data);
	else if (!rd) memcpy(ram + DATA, data, len);
	mac.WriteReg(0x184, RUN);
	const bool payload = block && !rd;
	put(AT, (payload ? 0u : 1u) << 28 | 2u << 24 | (payload ? 0u : 3u << 20 | 3u << 18) | (tcode == 4 ? 12 : 16));
	put(AT + 4, 0); put(AT + 8, 0); put(AT + 12, 0);
	put(AT + 16, 2u << 16 | 5u << 10 | 1u << 8 | tcode << 4);
	put(AT + 20, 0xffc0u << 16 | (uint32_t)(off >> 32)); put(AT + 24, (uint32_t)off);
	fw_put_be32(&ram[AT + 28], q);
	if (block) put(AT + 28, len << 16);
	if (payload) {
		put(AT + 32, 1u << 28 | 3u << 20 | 3u << 18 | len); put(AT + 36, DATA); put(AT + 40, 0); put(AT + 44, 0);
	}
	const uint32_t p = ARS_BUF + ars_pos;
	mac.WriteReg(0x18c, AT | (payload ? 3 : 2));
	mac.WriteReg(0x180, RUN);
	const unsigned event = get(AT + (payload ? 44 : 12)) >> 16 & 0x1f;
	if (event == 0x12) {                            // an answer follows
		const unsigned rc = get(p + 4) >> 12 & 15, tc = get(p) >> 4 & 15;
		ars_pos += tc == 2 ? 16 : tc == 6 ? 20 : 20 + (((get(p + 12) >> 16) + 3) & ~3u);
		if (rc) return 0x100 | rc;
		if (out) *out = tc == 6 ? fw_be32(ram + p + 12) : fw_be32(ram + p + 16);
		if (rd && data) memcpy(const_cast<void *>(data), ram + p + (tc == 6 ? 12 : 16), len);
	}
	return event;
}

static uint32_t reg(unsigned at)
{
	uint32_t v = 0xdeadbeef;
	CHECK(send(4, FwTestAudio::Base() + at, 0, 4, &v) == 0x12);
	return v;
}
static void set(unsigned at, uint32_t v)
{
	uint8_t b[4];
	fw_put_be32(b, v);
	CHECK(send(0, FwTestAudio::Base() + at, b, 4) == 0x11);
}

static bool message(uint64_t to, uint32_t value)
{
	uint32_t p = ARQ_BUF + arq_pos;
	for (unsigned i = 0; i < 100 && get(p + 8) != (uint32_t)to; i++) {
		if ((get(p) >> 4 & 15) == 14) {             // the mark a bus reset leaves
			arq_pos += 16;
			p += 16;
		} else
			ms(5);
	}
	const bool ok = (get(p) >> 4 & 15) == 0 && get(p + 4) == (0xffc00000u | (uint32_t)(to >> 32)) &&
	                get(p + 8) == (uint32_t)to && fw_be32(ram + p + 12) == value;
	arq_pos += 20;
	return ok;
}

static void body(uint8_t *b, uint32_t seq, unsigned len)
{
	for (unsigned i = 0; i < len; i += 4)
		fw_put_be32(b + i, seq * 0x9e3779b1u + i);
	fw_put_be32(b, seq);
}
static unsigned length(uint32_t seq) { return seq % 8 < 6 ? 8 + 19 * 4 * 6 : 8 + 19 * 4 * 5; }     // about 48 kHz

static void reset_real_bus()
{
	const int fd = open("/dev/fw0", O_RDWR);
	struct fw_cdev_initiate_bus_reset r = { FW_CDEV_SHORT_RESET };
	CHECK(fd >= 0 && ioctl(fd, FW_CDEV_IOC_INITIATE_BUS_RESET, &r) == 0);
	close(fd);
}

// Takes Linux's driver off its card, or puts it back. Linux waits until all
// its users have let go, so it needs a process that has nothing open or mapped.
static void controller(const char *what)
{
	if (!fork()) {
		execl("/init", "init", what, (char *)0);
		_exit(127);
	}
}
static int controller_now(const char *what)
{
	char path[64];
	snprintf(path, sizeof path, "/sys/bus/pci/drivers/firewire_ohci/%s", what);
	const int fd = open(path, O_WRONLY);
	return fd < 0 || write(fd, "0000:00:0f.0", 12) != 12;
}

static void test_streams(unsigned seconds, unsigned to_channel, unsigned from_channel, bool disturb = false)
{
	static uint8_t want[ROOM];
	uint32_t sent = 0, got = 0, next = 0, first = 0, lost = 0, bad = 0, uneven = 0, stamp = 0, heard = 0;
	bool begun = false;
	memset(ram + IT, 0, N * 48); memset(ram + IR, 0, N * 16);
	for (unsigned i = 0; i < N; i++) {              // each packet: an immediate header, then the data
		const uint32_t at = IT + i * 48, len = length(sent), nxt = IT + (i + 1) % N * 48;
		put(at, 2u << 24 | 8); put(at + 8, nxt | 3);
		put(at + 16, 2u << 16 | 1u << 14 | to_channel << 8 | 10u << 4); put(at + 20, len << 16);
		put(at + 32, 1u << 28 | 1u << 27 | 3u << 18 | len); put(at + 36, OUT + i * ROOM); put(at + 40, nxt | 3);
		body(ram + OUT + i * ROOM, sent++, len);
		const uint32_t in = IR + i * 16;
		put(in, 3u << 28 | 1u << 27 | 3u << 18 | ROOM); put(in + 4, IN + i * ROOM);
		put(in + 8, (IR + (i + 1) % N * 16) | 1); put(in + 12, ROOM);
	}
	mac.WriteReg(0x40c, IR | 1); mac.WriteReg(0x410, 0xf0000000u | from_channel); mac.WriteReg(0x404, 0xf8000000u);
	mac.WriteReg(0x400, 1u << 30 | RUN);            // with the header and time stamp
	mac.WriteReg(0x20c, IT | 3); mac.WriteReg(0x200, RUN);
	unsigned oi = 0, ii = 0;
	uint64_t worst = 0, last = now(), stall = 0;
	const bool disturbed = disturb;
	const FwLinuxNode::Stats old = bus.stats;
	const uint64_t end = last + seconds * 1000000000ull;
	const uint32_t begin_sent = mac.stats.iso_sent;
	while (now() < end) {
		const uint64_t t = now();
		if (t - last > worst) worst = t - last;
		last = t;
		tick();
		if (disturb && now() > end - seconds * 600000000ull) {
			disturb = false;                        // a bus reset, and later a tick 40 ms late
			reset_real_bus();
			stall = now() + 1000000000u;
		}
		if (stall && now() > stall) {
			stall = 0;
			const struct timespec z = { 0, 40000000 };
			nanosleep(&z, 0);
		}
		while (get(IT + oi * 48 + 44)) {            // it has gone: the next packet for this place
			const unsigned len = length(sent);
			put(IT + oi * 48 + 44, 0);
			put(IT + oi * 48 + 20, len << 16); put(IT + oi * 48 + 32, 1u << 28 | 1u << 27 | 3u << 18 | len);
			body(ram + OUT + oi * ROOM, sent++, len);
			oi = (oi + 1) % N;
		}
		while (get(IR + ii * 16 + 12) != ROOM) {
			const uint8_t *b = ram + IN + ii * ROOM;
			const uint32_t s = get(IN + ii * ROOM) & 0xffff, h = get(IN + ii * ROOM + 4), seq = fw_be32(b + 8);
			const unsigned len = length(seq);
			body(want, seq, len);
			if (h >> 16 != len || (h >> 8 & 63) != from_channel || memcmp(want, b + 8, len)) bad++;
			else {
				if (!begun) first = seq;
				else if (seq != next) lost += seq - next;
				const uint32_t c = (s >> 13) * 8000 + (s & 0x1fff);
				if (begun && (c + 64000 - stamp) % 64000 != 1) uneven++;
				stamp = c; next = seq + 1; begun = true;
				if (end - last < 1000000000u && sent - seq > heard) heard = sent - seq;
			}
			got++;
			put(IR + ii * 16 + 12, ROOM);
			ii = (ii + 1) % N;
		}
		const struct timespec z = { 0, 700000 };
		nanosleep(&z, 0);
	}
	mac.WriteReg(0x204, RUN); mac.WriteReg(0x404, RUN);
	const uint32_t cycles = mac.stats.iso_sent - begin_sent;
	printf("%u s: %u packets went, %u came back from number %u on, %u missing, %u wrong, %u unevenly spaced\n",
	       seconds, cycles, got, first, lost, bad, uneven);
	printf("  under way at most %u ms in the last second; the slowest step took %u us; run dry %u times, dropped %u out %u in; cycles lost %u\n",
	       (heard - N) / 8, (unsigned)(worst / 1000), bus.stats.underruns - old.underruns,
	       bus.stats.send_dropped - old.send_dropped, bus.stats.receive_dropped - old.receive_dropped, mac.stats.iso_lost_cycles);
	CHECK(bad == 0 && got > cycles * 9 / 10 && (heard - N) / 8 < 16);
	// The device answers only what it hears, so the count says what was lost
	// A tick 42 ms late is 338 cycles; what the Mac sends while it catches up
	// (about 50) is late as well, and 48 are empty to build up the reserve
	if (disturbed)
		CHECK(bus.stats.underruns - old.underruns == 1 && lost < 480 && uneven < 6);
	else
		CHECK(lost == 0 && uneven == 0 && bus.stats.underruns == old.underruns);
}

static void test()
{
	bus.Configure("auto", 6);
	mac.Bind(memory, 0, irq, 0, clock_ns, 0);
	start();
	for (unsigned i = 0; i < 100 && !plugged; i++) ms(50);
	CHECK(plugged == 1);
	if (!plugged) return;
	ms(50);
	uint32_t v = 0;
	CHECK(send(4, FW_CONFIG_ROM + 4, 0, 4, &v) == 0x12 && v == 0x31333934);
	CHECK(send(4, FW_CONFIG_ROM + 24, 0, 4, &v) == 0x12 && v == 0x0300a07e);
	CHECK(send(4, FwTestAudio::Base() + 0x1000, 0, 4, &v) == (0x100 | FW_RCODE_ADDRESS_ERROR));
	uint8_t b[16];
	CHECK(send(5, FW_CONFIG_ROM, b, 16) == 0x12 && fw_be32(b + 4) == 0x31333934);

	// The address for messages: both halves at once, then one by one
	for (unsigned way = 0; way < 2; way++) {
		const uint64_t to = way ? 0xffffe0002000ull : 0xffffe0001000ull;
		fw_put_be32(b, 0xffc10000u | (uint32_t)(to >> 32)); fw_put_be32(b + 4, (uint32_t)to);
		if (way) {
			CHECK(send(0, FwTestAudio::Base() + 0x14, b, 4) == 0x11);
			CHECK(send(0, FwTestAudio::Base() + 0x18, b + 4, 4) == 0x11);
		} else
			CHECK(send(1, FwTestAudio::Base() + 0x14, b, 8) == 0x11);
		v = reg(0x14);
		printf("the device was told %08x, the Mac had said ffc1ffff\n", v);
		CHECK((v & 0xffff) == 0xffff && v >> 22 == 0x3ff);
		set(FwTestAudio::SET, 2 - way);
		CHECK(message(to, 0x51000002u - way));
	}
	CHECK(reg(FwTestAudio::STATE) == 1);

	set(FwTestAudio::CHANNELS, 5u << 16 | 3);       // from the device, to the device
	test_streams(12, 3, 5);
	set(FwTestAudio::SET, 3);
	CHECK(message(0xffffe0002000ull, 0x51000000u));
	ms(500);
	set(FwTestAudio::SET, 1);
	CHECK(message(0xffffe0002000ull, 0x51000001u));
	set(FwTestAudio::CHANNELS, 7u << 16 | 6);
	const unsigned seen = resets;
	test_streams(5, 6, 7, true);                    // other channels, and a reset of the real bus
	CHECK(resets > seen);

	// The Mac resets its bus, then goes on
	const unsigned before = mac.stats.bus_resets;
	mac.WriteReg(0xec, 1u << 14 | 1u << 8 | 0x7f);
	ms(20);
	CHECK(mac.stats.bus_resets > before && send(4, FW_CONFIG_ROM + 4, 0, 4, &v) == 0x12);
	printf("requests %u, failed %u, from the device %u, refused %u, slowest answer %u us; bus resets seen %u\n",
	       bus.stats.requests, bus.stats.failed, bus.stats.from_device, bus.stats.refused, bus.stats.late_us, resets);
	CHECK(bus.stats.failed == 1 && bus.stats.from_device == 4 && bus.stats.refused == 0 && unplugged == 0);

	// The device goes away, and comes back
	controller("unbind");
	ms(1000);
	CHECK(unplugged == 1 && !bus.Present() && send(4, FW_CONFIG_ROM + 4, 0, 4, &v) == 3);
	controller("bind");
	for (unsigned i = 0; i < 100 && plugged < 2; i++) ms(50);
	ms(50);
	CHECK(plugged == 2 && send(4, FW_CONFIG_ROM + 4, 0, 4, &v) == 0x12 && v == 0x31333934);
}

int main(int argc, char **argv)
{
	if (argc == 2 && getpid() != 1)
		return controller_now(argv[1]);
	setvbuf(stdout, 0, _IOLBF, 0);
	const bool first = getpid() == 1;
	if (first) {
		mount("dev", "/dev", "devtmpfs", 0, 0);
		mkdir("/sys", 0755);
		mount("sys", "/sys", "sysfs", 0, 0);
		if (!freopen("/dev/console", "w", stdout)) return 1;
		if (!freopen("/dev/console", "w", stderr)) return 1;
		sleep(3);                                   // Linux reads the device's ROM first
		if (!fork()) {
			execl("/fw-probe", "fw-probe", (char *)0);
			_exit(127);
		}
		int status = 0;
		wait(&status);
		CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	}
	test();
	printf("%d checks, %d failed\n", checks, failures);
	if (first) {
		sync();
		reboot(RB_POWER_OFF);
	}
	return failures != 0;
}
