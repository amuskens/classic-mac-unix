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
static volatile bool pt_pending;		// slot interrupt waiting for the Mac
static volatile uint32 pt_kernel_irqs;	// as counted by the kernel
static volatile uint32 pt_serviced, pt_unserviced_tries, pt_no_queue;

bool NubusPassthroughActive(void) { return pt_fd >= 0; }

static void pt_unmask(void)
{
	uint32 one = 1;
	if (write(pt_fd, &one, sizeof one) != sizeof one)
		fprintf(stderr, "macbox: nubus: unmask failed: %s\n", strerror(errno));
}

/*
 *  Print the Mac's GDevice list (DeviceList, $8A8) when it changes: shows
 *  whether Mac OS opened the card's video driver and where it draws.
 */
static uint32 gdev_signature(void)
{
	uint32 sig = 0, h = ReadMacInt32(0x8a8);
	for (int n = 0; h && n < 8; n++) {
		uint32 gd = ReadMacInt32(h);
		if (!gd || gd >= RAMSize) break;
		uint32 pm = ReadMacInt32(gd + 22);
		uint32 base = (pm && pm < RAMSize && ReadMacInt32(pm) < RAMSize) ? ReadMacInt32(ReadMacInt32(pm)) : 0;
		sig = sig * 31 + (uint16)ReadMacInt16(gd) + base + ReadMacInt16(gd + 20);
		h = ReadMacInt32(gd + 30);
	}
	return sig;
}

static void gdev_report(void)
{
	uint32 h = ReadMacInt32(0x8a8);
	fprintf(stderr, "macbox: nubus: GDevice list (MainDevice %08x):\n", (unsigned)ReadMacInt32(0x8a4));
	for (int n = 0; h && n < 8; n++) {
		uint32 gd = ReadMacInt32(h);
		if (!gd || gd >= RAMSize) break;
		int16 ref = ReadMacInt16(gd);
		uint16 flags = ReadMacInt16(gd + 20);
		uint32 pm = ReadMacInt32(gd + 22), base = 0, depth = 0;
		if (pm && pm < RAMSize && ReadMacInt32(pm) && ReadMacInt32(pm) < RAMSize) {
			uint32 p = ReadMacInt32(pm);
			base = ReadMacInt32(p);
			depth = ReadMacInt16(p + 32);	// pixelSize
		}
		int16 t = ReadMacInt16(gd + 34), l = ReadMacInt16(gd + 36), b = ReadMacInt16(gd + 38), r = ReadMacInt16(gd + 40);
		// The driver's DCE (unit table, $11C) tells which slot it serves
		int slot = -1;
		uint32 utable = ReadMacInt32(0x11c);
		int unit = ~ref;
		if (ref < 0 && utable && unit < (int)ReadMacInt16(0x1d2)) {
			uint32 dceh = ReadMacInt32(utable + 4 * unit);
			if (dceh && ReadMacInt32(dceh))
				slot = ReadMacInt8(ReadMacInt32(dceh) + 0x28);
		}
		fprintf(stderr, "  GDevice %08x: refNum %d slot %d flags %04x rect (%d,%d)-(%d,%d) base %08x depth %u%s%s\n",
		        (unsigned)gd, ref, slot, flags, l, t, r, b, (unsigned)base, (unsigned)depth,
		        (flags & 0x0800) ? " [main]" : "", (base >> 24) == (pt_base >> 24) ? " <- passed-through card" : "");
		h = ReadMacInt32(gd + 30);
	}
}

/*
 *  Helper thread: wait for the card's interrupt and raise a macbox interrupt.
 *  Also logs the GDevice list when it changes (every 2 s at most).
 */
static void *pt_thread_func(void *arg)
{
	sigset_t set;
	sigfillset(&set);
	pthread_sigmask(SIG_BLOCK, &set, NULL);	// signals belong to the Mac thread
	uint32 last_sig = 0;
	for (;;) {
		struct pollfd p = { pt_fd, POLLIN, 0 };
		int n = poll(&p, 1, 2000);
		if (n > 0 && (p.revents & POLLIN)) {
			uint32 count;
			if (read(pt_fd, &count, sizeof count) == sizeof count) {
				pt_kernel_irqs = count;
				pt_pending = true;
				SetInterruptFlag(INTFLAG_NUBUS);
				TriggerInterrupt();
			}
		} else if (n < 0 && errno != EINTR) {
			fprintf(stderr, "macbox: nubus: poll: %s\n", strerror(errno));
			return NULL;
		}
		uint32 sig = gdev_signature();
		if (sig != last_sig) {
			last_sig = sig;
			gdev_report();
		}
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
	if (!pt_pending)
		return;
	uint32 qdt = ReadMacInt32(0xd04);
	if (!qdt || qdt >= RAMSize) {
		pt_no_queue++;
		return;			// Slot Manager not up yet: retried next interrupt
	}
	bool serviced = false;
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
	if (serviced) {
		pt_pending = false;
		pt_serviced++;
		pt_unmask();
	} else {
		// No handler yet (driver not open) or none claimed it: the slot
		// stays masked in the kernel, and this is retried at the next
		// interrupt (at least 60 per second).
		pt_unserviced_tries++;
	}
}

void NubusPassthroughReport(void)
{
	if (pt_fd < 0)
		return;
	fprintf(stderr, "macbox: nubus: slot %X: kernel IRQs %u, serviced %u, unserviced tries %u, no queue %u, pending %d\n",
	        pt_slot, pt_kernel_irqs, pt_serviced, pt_unserviced_tries, pt_no_queue, (int)pt_pending);
}

/*
 *  The NuBus info table byte the ROM itself has for this slot (Basilisk's
 *  patch_rom_32 overwrote it with $08 = disabled).
 */
static int original_slot_flags(int slot)
{
	const char *rom_path = PrefsFindString("rom");
	int fd = open(rom_path ? rom_path : "ROM", O_RDONLY);
	if (fd < 0)
		return -1;
	uint8 ptr[4], flags = 0;
	int ret = -1;
	if (pread(fd, ptr, 4, UniversalInfo + 12) == 4) {
		uint32 off = UniversalInfo + (int32)((ptr[0] << 24) | (ptr[1] << 16) | (ptr[2] << 8) | ptr[3]);
		if (pread(fd, &flags, 1, off + slot) == 1)
			ret = flags;
	}
	close(fd);
	return ret;
}

/*
 *  Called once from main() after InitAll() (the ROM is patched) and
 *  before the ROM runs.
 */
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
	int orig = original_slot_flags(slot);
	if (orig <= 0 || (orig & 0x08))
		orig = 0x07;		// this ROM's value for a populated slot (UniversalInfo of F1ACAD13)
	fprintf(stderr, "macbox: nubus: NuBus info for slot %X: %02x -> %02x\n", slot, info[slot], orig);
	info[slot] = orig;

	// GetDevBase (ROM+$5B3E in F1ACAD13): Basilisk replaced "andi.l
	// #$00FFFFFF,d1; tst.b spSlot(a0); beq; bra" at +$5B78 by "nop; nop;
	// move.l d1,d2; bra +$5BDE", i.e. devBase = minorBase for every slot.
	// Keep that for slot 0 only; real slots take the ROM's own path
	// (+$5BA6: 0xFs000000 | minorBase, or the 24-bit form).
	uint16 *wp = (uint16 *)(ROMBaseHost + 0x5b78);
	if (ntohs(wp[0]) == 0x4e71 && ntohs(wp[1]) == 0x4e71 && ntohs(wp[2]) == 0x2401 && ntohs(wp[3]) == 0x605e) {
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
	} else {
		fprintf(stderr, "macbox: nubus: WARNING: unknown GetDevBase code at ROM+5b78 (%04x %04x); card frame buffers may get a wrong base\n",
		        ntohs(wp[0]), ntohs(wp[1]));
	}
	FlushCodeCache(ROMBaseHost, ROMSize);

	pt_fd = fd;
	pt_slot = slot;
	pt_base = base;
	if (pthread_create(&pt_thread, NULL, pt_thread_func, NULL) != 0)
		fprintf(stderr, "macbox: nubus: no interrupt thread: %s\n", strerror(errno));
	// The kernel may have masked the slot before we opened it (a card that
	// interrupted early); unmask: if the card still asserts, the interrupt
	// comes straight back and waits for the Mac driver's handler.
	pt_unmask();
}
