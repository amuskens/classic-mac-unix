/*
 *  nubus_pt.cpp - NuBus card passthrough for macbox (prototype)
 *
 *  Gives one real NuBus card to this macbox, so that Mac OS finds it with
 *  its Slot Manager and drives it with the card's own declaration-ROM
 *  driver, as on a real Mac. Design and status: docs/nubus-passthrough.md.
 *
 *  Needs the kernel side (patches/kernel/0050-0052): nubus_pt=<slot> on the
 *  kernel command line and /dev/nubus-pt-<slot>. Enabled by the prefs item
 *  "nubus <slot>" (hex, 9-e) or MACBOX_NUBUS=<slot>.
 *
 *  What it does:
 *   - maps the slot's 16 MB standard space at its real address 0xFs000000
 *     (MAP_FIXED; the kernel raises TASK_SIZE for that), so card accesses
 *     from Mac code go straight to the hardware, with no trap;
 *   - re-enables that slot in the ROM's NuBus info table (Basilisk disables
 *     every slot but its own virtual slot 0), so the Slot Manager reads the
 *     card's declaration ROM and runs it like any card;
 *   - makes the GetDevBase patch slot-aware: Basilisk's version returns
 *     minorBase unchanged for every slot, which is right only for its own
 *     slot-0 frame buffer;
 *   - forwards the card's slot interrupt: a helper thread waits on the
 *     device, raises a macbox interrupt, and the level-1 interrupt routine
 *     (EMUL_OP_IRQ) runs the Mac's slot interrupt queue for the slot (the
 *     handlers the card's driver installed with SIntInstall). After a
 *     handler has serviced it, the slot is unmasked in the kernel again.
 *
 *  Only the F1ACAD13 (Quadra) ROM is supported: with any other ROM, or if
 *  its GetDevBase code is not the expected one, passthrough is refused.
 *  MACBOX_NUBUS_DEBUG=1 logs the Mac's GDevice list when it changes.
 *
 *  Not done (docs/nubus-passthrough.md): bus errors from the card are not
 *  forwarded to Mac OS (macbox reports and exits), super slot space, DMA.
 */

#include "sysdeps.h"

#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <sys/mman.h>
#include <signal.h>
#include <arpa/inet.h>

#include "cpu_emulation.h"
#include "main.h"
#include "prefs.h"

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

extern uint32 UniversalInfo;		// rom_patches.cpp

static const uint32 SLOT_SIZE = 0x01000000;
static int pt_fd = -1;
static int pt_slot = -1;
static uint32 pt_base;
static pthread_t pt_thread;
volatile bool nubus_pt_pending;	// slot interrupt waiting for the Mac (emul_op.cpp reads it)
static volatile uint32 pt_kernel_irqs;	// as counted by the kernel
static volatile uint32 pt_serviced, pt_unserviced_tries, pt_no_queue, pt_unmask_failures;
static volatile uint32 pt_unclaimed_ms;	// when an interrupt first went unclaimed (0: none)
static volatile uint32 pt_last_retry_ms;
static const uint32 PT_RETRY_MS = 100;		// unmask an unclaimed slot at most this often

static uint32 now_ms(void) { return (uint32)(GetTicks_usec() / 1000) | 1; }

bool NubusPassthroughActive(void) { return pt_fd >= 0; }

// Async-signal-safe (it runs from the interrupt path too): no stdio
static void pt_unmask(void)
{
	uint32 one = 1;
	if (write(pt_fd, &one, sizeof one) != sizeof one)
		pt_unmask_failures++;
}

/*
 *  Debug only (MACBOX_NUBUS_DEBUG=1): print the Mac's GDevice list
 *  (DeviceList, $8A8) when it changes, to see whether Mac OS opened the
 *  card's video driver and where it draws. It runs in the helper thread
 *  while the Mac changes these structures, so every pointer is checked to
 *  lie inside Mac RAM (mapped at host address 0..RAMSize) before it is
 *  read: a stale or wild pointer gives a wrong line, never a fault.
 */
static bool pt_debug;

static bool mac_rd32(uint32 a, uint32 &v)
{
	if (a >= RAMSize || RAMSize - a < 4) return false;
	v = ReadMacInt32(a);
	return true;
}

static bool mac_rd16(uint32 a, uint16 &v)
{
	if (a >= RAMSize || RAMSize - a < 2) return false;
	v = ReadMacInt16(a);
	return true;
}

struct gdev_info {
	uint32 gd, base, depth;
	int16 ref, t, l, b, r;
	uint16 flags;
	int slot;
};

// Reads GDevice n of the list; false at the end or on a bad pointer
static bool gdev_read(uint32 &h, gdev_info &g)
{
	uint32 pm, p, utable, dceh, dce;
	uint16 v, nunits;
	memset(&g, 0, sizeof g);
	g.slot = -1;
	if (!h || !mac_rd32(h, g.gd) || !g.gd || g.gd >= RAMSize) return false;
	if (!mac_rd16(g.gd, v)) return false;
	g.ref = (int16)v;
	if (!mac_rd16(g.gd + 20, g.flags)) return false;
	if (mac_rd32(g.gd + 22, pm) && pm && mac_rd32(pm, p) && p && mac_rd32(p, g.base) && mac_rd16(p + 32, v))
		g.depth = v;	// pixelSize
	if (!mac_rd16(g.gd + 34, v)) return false; g.t = v;
	if (!mac_rd16(g.gd + 36, v)) return false; g.l = v;
	if (!mac_rd16(g.gd + 38, v)) return false; g.b = v;
	if (!mac_rd16(g.gd + 40, v)) return false; g.r = v;
	// The driver's DCE (unit table, $11C; UnitNtryCnt $1D2) tells the slot
	int unit = ~g.ref;
	if (g.ref < 0 && mac_rd32(0x11c, utable) && mac_rd16(0x1d2, nunits) && unit < (int)nunits &&
	    mac_rd32(utable + 4 * unit, dceh) && dceh && mac_rd32(dceh, dce) && dce && dce + 0x28 < RAMSize)
		g.slot = ReadMacInt8(dce + 0x28);
	if (!mac_rd32(g.gd + 30, h)) h = 0;	// gdNextGD
	return true;
}

static void gdev_debug(void)
{
	static uint32 last_sig;
	uint32 h, sig = 0, main_dev = 0;
	gdev_info g;
	if (!mac_rd32(0x8a8, h)) return;
	for (int n = 0; n < 8 && gdev_read(h, g); n++)
		sig = sig * 31 + (uint16)g.ref + g.base + (uint16)(g.l * 7 + g.t);	// not gdFlags: it toggles
	if (sig == last_sig) return;
	last_sig = sig;
	mac_rd32(0x8a4, main_dev);
	fprintf(stderr, "macbox: nubus: GDevice list (MainDevice %08x):\n", (unsigned)main_dev);
	if (!mac_rd32(0x8a8, h)) return;
	for (int n = 0; n < 8 && gdev_read(h, g); n++)
		fprintf(stderr, "  GDevice %08x: refNum %d slot %d flags %04x rect (%d,%d)-(%d,%d) base %08x depth %u%s%s\n",
		        (unsigned)g.gd, g.ref, g.slot, g.flags, g.l, g.t, g.r, g.b, (unsigned)g.base, (unsigned)g.depth,
		        (g.flags & 0x0800) ? " [main]" : "", (g.base >> 24) == (pt_base >> 24) ? " <- passed-through card" : "");
}

/*
 *  Helper thread: wait for the card's interrupt and raise a macbox interrupt.
 *  It also does the logging the interrupt path cannot do (that runs in a
 *  signal handler): an interrupt not serviced for 2 s (Mac OS has
 *  interrupts off, or the card's driver is not open yet) is reported once,
 *  and again when it is serviced. Meanwhile the slot is masked in the
 *  kernel at least between retries; other NuBus slots are not affected
 *  (patch 0051).
 */
static const uint32 PT_UNCLAIMED_MS = 2000;

static void *pt_thread_func(void *arg)
{
	sigset_t set;
	sigfillset(&set);
	pthread_sigmask(SIG_BLOCK, &set, NULL);	// signals belong to the Mac thread
	uint32 pending_since = 0, warned_since = 0, last_serviced = 0;
	bool unmask_warned = false;
	for (;;) {
		struct pollfd p = { pt_fd, POLLIN, 0 };
		int n = poll(&p, 1, 1000);
		if (n > 0 && (p.revents & POLLIN)) {
			uint32 count;
			if (read(pt_fd, &count, sizeof count) == sizeof count) {
				pt_kernel_irqs = count;
				nubus_pt_pending = true;
				SetInterruptFlag(INTFLAG_NUBUS);
				TriggerInterrupt();
			}
		} else if (n < 0 && errno != EINTR) {
			fprintf(stderr, "macbox: nubus: poll: %s\n", strerror(errno));
			return NULL;
		}
		// Not serviced for PT_UNCLAIMED_MS: pending all along (Mac OS has
		// interrupts off), or retried without any handler claiming it
		uint32 now = now_ms(), unclaimed = pt_unclaimed_ms;
		// A retry unmasked the slot and the card stayed quiet: settled
		if (unclaimed && !nubus_pt_pending && now - pt_last_retry_ms > 1000) {
			pt_unclaimed_ms = 0;
			unclaimed = 0;
		}
		// pending and nothing serviced since: the Mac has not run the queue
		uint32 serv = pt_serviced;
		if (nubus_pt_pending && serv == last_serviced) {
			if (!pending_since)
				pending_since = now;
		} else {
			pending_since = 0;
			last_serviced = serv;
		}
		uint32 since = unclaimed ? unclaimed : pending_since;
		if (since && !warned_since && now - since > PT_UNCLAIMED_MS) {
			warned_since = since;
			fprintf(stderr, "macbox: nubus: slot %X interrupt not serviced for %u s (Mac OS interrupts off, or no "
			        "slot interrupt handler claims it: the card's driver is not open?); still trying\n",
			        pt_slot, (unsigned)(PT_UNCLAIMED_MS / 1000));
		} else if (!since && warned_since) {
			fprintf(stderr, "macbox: nubus: slot %X interrupt no longer pending after %.1f s\n",
			        pt_slot, (now - warned_since) / 1e3);
			warned_since = 0;
		}
		if (pt_unmask_failures && !unmask_warned) {
			unmask_warned = true;
			fprintf(stderr, "macbox: nubus: unmasking slot %X failed\n", pt_slot);
		}
		if (pt_debug)
			gdev_debug();
	}
	return NULL;
}

/*
 *  Called from EMUL_OP_IRQ (Mac level-1 interrupt, emul_op.cpp) at every
 *  macbox interrupt: run the slot's interrupt queue if the card interrupted.
 *  The queue table is the ROM's: SlotQDT ($D04) points to it, the queue
 *  head of slot s is at +$40 + 4*s, and each element is a SlotIntQElement
 *  (qLink, qType, sqPrio, sqAddr, sqParm). The ROM's own dispatcher
 *  (F1ACAD13 ROM+$6EEC) calls sqAddr with A1 = sqParm until one returns
 *  D0.W != 0 (serviced).
 */
void NubusPassthroughInterrupt(void)
{
	if (!nubus_pt_pending)
		return;
	uint32 qdt = ReadMacInt32(0xd04);
	bool serviced = false;
	if (qdt && qdt < RAMSize) {
		uint32 elem = ReadMacInt32(qdt + 0x40 + 4 * pt_slot);
		for (int n = 0; elem && elem < RAMSize && n < 16; n++) {
			M68kRegisters r;
			memset(&r, 0, sizeof r);
			r.a[1] = ReadMacInt32(elem + 12);	// sqParm
			Execute68k(ReadMacInt32(elem + 8), &r);	// sqAddr
			if (r.d[0] & 0xffff) {
				serviced = true;
				break;
			}
			elem = ReadMacInt32(elem);
		}
		if (!serviced)
			pt_unserviced_tries++;
	} else {
		pt_no_queue++;		// Slot Manager not up yet
	}
	if (serviced) {
		nubus_pt_pending = false;
		pt_serviced++;
		pt_unclaimed_ms = 0;
		pt_unmask();
		return;
	}
	// No handler yet (driver not open) or none claimed it. The card may
	// have stopped asserting meanwhile (a driver typically quiets the card
	// when it opens), and then no new interrupt would ever come: unmask,
	// at most every PT_RETRY_MS. If the card still asserts, the kernel
	// hands the interrupt straight back and this runs again.
	{
		uint32 now = now_ms();
		if (!pt_unclaimed_ms)
			pt_unclaimed_ms = now;
		if (now - pt_last_retry_ms >= PT_RETRY_MS) {
			pt_last_retry_ms = now;
			nubus_pt_pending = false;
			pt_unmask();
		}
	}
}

// Called from the SIGUSR2 handler: no stdio
void NubusPassthroughReport(void)
{
	if (pt_fd < 0)
		return;
	char buf[160];
	int n = snprintf(buf, sizeof buf, "macbox: nubus: slot %X: kernel IRQs %u, serviced %u, unserviced tries %u, no queue %u, pending %d\n",
	                 pt_slot, (unsigned)pt_kernel_irqs, (unsigned)pt_serviced, (unsigned)pt_unserviced_tries,
	                 (unsigned)pt_no_queue, (int)nubus_pt_pending);
	if (n > 0)
		write(2, buf, n < (int)sizeof buf ? n : (int)sizeof buf - 1);
}

/*
 *  Reads the ROM file's checksum (the ROM's first long) and the NuBus info
 *  table byte the ROM itself has for this slot (Basilisk's patch_rom_32
 *  overwrote it with $08 = disabled). False if the file cannot be read.
 */
static bool read_rom_facts(int slot, uint32 &checksum, uint8 &flags)
{
	const char *rom_path = PrefsFindString("rom");
	int fd = open(rom_path ? rom_path : "ROM", O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return false;
	uint8 b[4];
	bool ok = false;
	if (pread(fd, b, 4, 0) == 4) {
		checksum = (b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3];
		if (pread(fd, b, 4, UniversalInfo + 12) == 4) {
			uint32 off = UniversalInfo + (int32)((b[0] << 24) | (b[1] << 16) | (b[2] << 8) | b[3]);
			ok = pread(fd, &flags, 1, off + slot) == 1;
		}
	}
	close(fd);
	return ok;
}

// The only ROM whose GetDevBase and NuBus table this file knows
static const uint32 KNOWN_ROM = 0xf1acad13;	// Quadra 650/800 (and 610 family)
static const uint32 GETDEVBASE_PATCH = 0x5b78;

void NubusPassthroughInit(void)
{
	const char *s = getenv("MACBOX_NUBUS");
	if (!s || !*s)
		s = PrefsFindString("nubus");
	if (!s || !*s)
		return;
	int slot = (int)strtol(s, NULL, 16);
	if (slot < 9 || slot > 0xe) {
		fprintf(stderr, "macbox: nubus: slot '%s' is not 9-e; no passthrough\n", s);
		return;
	}

	// Only a ROM whose patch points are known: anything else would re-enable
	// the slot with a guessed flag byte and leave GetDevBase wrong.
	uint32 checksum = 0;
	uint8 orig = 0;
	uint16 *wp = (uint16 *)(ROMBaseHost + GETDEVBASE_PATCH);
	if (!read_rom_facts(slot, checksum, orig)) {
		fprintf(stderr, "macbox: nubus: cannot read the ROM file; no passthrough\n");
		return;
	}
	if (checksum != KNOWN_ROM) {
		fprintf(stderr, "macbox: nubus: ROM %08x: only the %08x (Quadra) ROM is supported; no passthrough\n",
		        (unsigned)checksum, (unsigned)KNOWN_ROM);
		return;
	}
	if (!(ntohs(wp[0]) == 0x4e71 && ntohs(wp[1]) == 0x4e71 && ntohs(wp[2]) == 0x2401 && ntohs(wp[3]) == 0x605e)) {
		fprintf(stderr, "macbox: nubus: unknown GetDevBase code at ROM+%x (%04x %04x); no passthrough\n",
		        (unsigned)GETDEVBASE_PATCH, ntohs(wp[0]), ntohs(wp[1]));
		return;
	}
	// $08 disables the slot. F1ACAD13 has $07 for slot C (the only one
	// seen); $00 would be a value nobody has seen work: refuse it too.
	if ((orig & 0x08) || orig == 0) {
		fprintf(stderr, "macbox: nubus: the ROM's NuBus table has %02x for slot %X (%s); no passthrough\n",
		        orig, slot, orig ? "slot disabled" : "unknown value");
		return;
	}

	char dev[32];
	snprintf(dev, sizeof dev, "/dev/nubus-pt-%x", slot);
	int fd = open(dev, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "macbox: nubus: cannot open %s: %s (kernel needs nubus_pt=%x and patches/kernel/0050-0051)\n",
		        dev, strerror(errno), slot);
		return;
	}
	uint32 base = 0xf0000000 | (slot << 24);
	void *m = mmap((void *)base, SLOT_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0);
	if (m == MAP_FAILED || (uint32)m != base) {
		fprintf(stderr, "macbox: nubus: cannot map slot %X at %08x: %s (needs CONFIG_M68K_USER_SLOT_SPACE)\n",
		        slot, (unsigned)base, m == MAP_FAILED ? strerror(errno) : "wrong address");
		if (m != MAP_FAILED)
			munmap(m, SLOT_SIZE);
		close(fd);
		return;
	}
	// The format block is at the top of the slot; with all four byte lanes
	// the test pattern is the long at -6 (Designing Cards and Drivers, ch. 8)
	uint8 lanes = *(volatile uint8 *)(base + SLOT_SIZE - 1);
	uint32 pattern = *(volatile uint32 *)(base + SLOT_SIZE - 6);
	fprintf(stderr, "macbox: nubus: slot %X mapped at %08x; byte lanes %02x, test pattern %08x%s\n",
	        slot, (unsigned)base, lanes, (unsigned)pattern,
	        lanes == 0x0f ? (pattern == 0x5a932bc7 ? " (ok)" : " (bad)") : " (not 4 lanes: not checked)");

	// Let the Slot Manager see the slot again
	uint8 *info = ROMBaseHost + UniversalInfo + ReadMacInt32(ROMBaseMac + UniversalInfo + 12);
	fprintf(stderr, "macbox: nubus: NuBus info for slot %X: %02x -> %02x\n", slot, info[slot], orig);
	info[slot] = orig;

	// GetDevBase (ROM+$5B3E in F1ACAD13): Basilisk replaced "andi.l
	// #$00FFFFFF,d1; tst.b spSlot(a0); beq; bra" at +$5B78 by "nop; nop;
	// move.l d1,d2; bra +$5BDE", i.e. devBase = minorBase for every slot.
	// Keep that for slot 0 only; real slots take the ROM's own path
	// (+$5BA6: 0xFs000000 | minorBase, or the 24-bit form).
	static const uint16 code[] = {
		0x4a28, 0x0031,		// tst.b spSlot(a0)
		0x6628,			// bne.s +$5BA6 (ROM: build 0xFs000000 | minorBase)
		0x2401,			// move.l d1,d2 (slot 0: Basilisk's frame buffer)
		0x604a,			// bra.s +$5BCC (store d2 in spResult)
		0x4e71, 0x4e71		// (+$5B82-$5B85 unused)
	};
	for (int i = 0; i < 7; i++)
		wp[i] = htons(code[i]);
	fprintf(stderr, "macbox: nubus: GetDevBase made slot-aware\n");
	FlushCodeCache(ROMBaseHost, ROMSize);

	const char *dbg = getenv("MACBOX_NUBUS_DEBUG");
	pt_debug = dbg && *dbg && *dbg != '0';
	pt_fd = fd;
	pt_slot = slot;
	pt_base = base;
	if (pthread_create(&pt_thread, NULL, pt_thread_func, NULL) != 0)
		fprintf(stderr, "macbox: nubus: no interrupt thread: %s\n", strerror(errno));
	// The kernel keeps the slot masked until its opener unmasks it. If the
	// card already asserts its interrupt (Mac OS left it on before Linux
	// booted), it comes straight back and waits for the Mac driver's handler.
	pt_unmask();
}
