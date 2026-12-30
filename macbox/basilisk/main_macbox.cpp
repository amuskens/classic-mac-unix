/*
 *  main_macbox.cpp - macbox: classic Mac OS running natively on the host
 *  68k CPU as a Linux user process.
 *
 *  Derived from Basilisk II's Unix/main_unix.cpp (C) 1997-2008 Christian
 *  Bauer and Marc Hellwig, GPL v2. The native-68k (EMULATED_68K=0) paths
 *  were written for NetBSD/m68k; this file reimplements them for Linux/m68k
 *  with SA_SIGINFO/ucontext, and drops X11/GTK/SDL/GUI/monitor support.
 *
 *  Address space (Linux/m68k loads ELF programs at 0x80000000):
 *    0x00000000            Mac RAM (low-memory globals at 0)
 *    RAMSize               Mac ROM (1 MB max), then scratch memory
 *    (kernel-chosen)       /dev/fb0, mapped directly as the Mac screen
 *
 *  Mac code runs in user mode. Privileged instructions, A-line traps and
 *  EMUL_OP opcodes (0x71xx) raise SIGILL and are handled below. The virtual
 *  supervisor/interrupt-mask bits of SR live in EmulatedSR.
 */

#include "sysdeps.h"

#include <signal.h>
#include <asm/cachectl.h>
#include <linux/futex.h>
#include <sys/file.h>
#include <sys/stat.h>
#include "background.h"
#include "irq_mutex.h"
#include "tick_clock.h"
#include "wait_pace.h"
#include "fpe_frame.h"
#include "buserr_frame.h"
#include "host_fpu.h"
#include "fast_tp.h"
#include "desk_busy.h"
#include <ucontext.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/prctl.h>
#include <stdarg.h>
#include <string>
using std::string;

#include "cpu_emulation.h"
#include "macos_util.h"
#include "main.h"
#include "prefs.h"
#include "prefs_editor.h"
#include "rom_patches.h"
#include "xpram.h"
#include "timer.h"
#include "video.h"
#include "emul_op.h"
#include "user_strings.h"
#include "version.h"
#include "sys.h"
#include "disk_unix.h"
#include "user_macbox.h"
#include "sandbox_macbox.h"
#include "macbox_exit.h"
#include "snapshot.h"		// macbox snapshot (docs/snapshots.md)

#define DEBUG 0
#include "debug.h"

// Constants
const int SIG_STACK_SIZE = 64 * 1024;
const int SCRATCH_MEM_SIZE = 0x10000;
const int ROM_MAX_SIZE = 0x100000;
#define SIG_IRQ SIGUSR1
#define SIG_TICK_KICK SIGURG		// unblocked in the tick thread, no-op handler

// RAM and ROM pointers
uint32 RAMBaseMac;
uint8 *RAMBaseHost;
uint32 RAMSize;
uint32 ROMBaseMac;
uint8 *ROMBaseHost;
uint32 ROMSize;
uint8 *ScratchMem;

// MacBox TT window (patches/kernel/0102, docs/quadra-mmu.md): on a 68040
// kernel booted with macbox_tt=16M@BASE, the top of Mac RAM, the ROM and
// the PVSR trampolines live in a 16 MB block that the CPU maps with a
// transparent translation register while this process runs: no ATC
// misses there. With macbox_tt=16M@0 (patches 0185/0186: the kernel moved
// to physical 16 MB) the block is at 0 and holds all of a Mac of up to
// 14 MB. macbox_tt_size is zero when not in use (base 0 is a real
// window: test the size). pvsr_macbox.cpp reads these.
uint32 macbox_tt_base, macbox_tt_size;
static int tt_fd = -1;
static uint32 tt_want_base = 0x1000000;

// CPU and FPU type, addressing mode
int CPUType;
bool CPUIs68060;
static bool line_flush_040; // detect_cpu defaults to type 4 even if /proc is unavailable
int FPUType;
bool TwentyFourBitAddressing;

/*
 *  Virtual CPU block shared with the kernel's Mac personality
 *  (patches/kernel/, docs/kernel-personality.md). Its first word is the
 *  virtual SR system byte, which is also EmulatedSR on the SIGILL path, so
 *  both paths see the same supervisor bit and interrupt mask. Layout as
 *  struct m68k_macos_vcpu in arch/m68k/include/uapi/asm/macos.h.
 */
struct macbox_vcpu_t {
	uint16 sr;			// virtual SR system byte (S, IPL)
	uint16 pending;		// bit 1: virtual level-1 IRQ asserted (InterruptFlags != 0)
	uint32 vbr;			// Mac VBR: 0
	uint32 alt_sp;		// inactive stack pointer (Mac OS stays in S=1)
	uint32 n_ipl0;		// kernel counters (M68K_MACOS_F_STATS): traps at IPL 0,
	uint32 n_aline, n_priv, n_irq, n_slow;	// A-line, SR, IRQs, declined,
	uint32 n_trap;		// TRAP #n
	uint32 n_emulop;	// EMUL_OPs sent to emulop_entry (F_EMULOP, patches/kernel/0071)
	uint32 emulop_entry;	// EmulOpEntry (asm_support.S)
};
// Accessed from asm_support.S (EmulatedSR = first word)
extern "C" {
volatile macbox_vcpu_t macbox_vcpu __attribute__((aligned(4))) = { 0x2700 };
}
#define EmulatedSR (macbox_vcpu.sr)
alignas(4) uint32 InterruptFlags = 0;	// 4-byte aligned: PR_M68K_MACOS_VIRQ

/*
 *  Virtual interrupts without a signal (patches/kernel/0150,
 *  docs/kernel-personality.md section 2.9). sigirq_handler stays the
 *  reference: where the kernel can do exactly what it does, the kernel
 *  does it while consuming SIG_IRQ, and keeps the same counts here;
 *  everything else still reaches the handler. Layout as struct
 *  m68k_macos_virq in arch/m68k/include/uapi/asm/macos.h.
 */
struct macbox_virq_t {
	uint32 intflags;		// &InterruptFlags
	uint32 timer_bits;		// INTFLAG_60HZ
	uint32 wake;			// &sound_waiting
	uint32 stack_limit;		// RAMSize: A7 on the Mac stack
	uint32 max_periods;		// TickSignalCount's cap
	uint32 inhibit;			// 0
	uint32 periods;			// signal_periods
	uint32 heartbeat;		// tick_heartbeat
	uint32 signals, overruns, dropped;	// tick_signals, ..._overruns, ..._dropped
	uint32 n_virq, n_fallback;	// kernel: taken without the handler, left to it
	uint32 pace_period, pace_interval;	// tick_interval's (60 Hz kernel)
	uint32 pace_rest;		// tick_interval.rest, kept here for both paths
};
alignas(4) static macbox_virq_t macbox_virq;
static bool virq_on;			// registered with the kernel

/*
 *  The tick-paced virq (patches/kernel/0151, docs/kernel-personality.md
 *  section 2.10): the kernel is the 60 Hz timer. Its own tick counts the
 *  timer's expiries and, where it finds the Mac thread running in user
 *  mode, does the timer signal's work with no signal at all; a Mac thread
 *  that sleeps, is in a system call or holds SIG_IRQ still gets SIG_IRQ
 *  as SI_TIMER with the expiries it stands for in si_overrun, so
 *  sigirq_handler, the pauses and the waits are unchanged. The POSIX
 *  timer is then disarmed; it stays the timer everywhere else. Layout as
 *  struct m68k_macos_tick.
 */
struct macbox_tick_t {
	uint32 n_frame;			// expiries taken with no signal: level-1 frame pushed
	uint32 n_counted;		// expiries counted only (IPL raised, A7 off the Mac stack)
	uint32 n_signal;		// expiries SIG_IRQ carried
};
alignas(4) static macbox_tick_t macbox_tick;
static bool tick_virq_on;		// the kernel's tick is the 60 Hz timer

#define PR_M68K_MACOS			0x4d61634f
#define PR_M68K_MACOS_ENABLE	1
#define PR_M68K_MACOS_DISABLE	2
#define PR_M68K_MACOS_TRAPS		4
#define PR_M68K_MACOS_VIRQ		6	// patches/kernel/0150
#define PR_M68K_MACOS_TICK		7	// patches/kernel/0151
#define M68K_MACOS_F_ALINE		0x1
#define M68K_MACOS_F_PRIV		0x2
#define M68K_MACOS_F_STATS		0x4
#define M68K_MACOS_F_CACHE		0x8
#define M68K_MACOS_F_FASTASM	0x10	// patches/kernel/0070
#define M68K_MACOS_F_EMULOP		0x20	// patches/kernel/0071
#define M68K_MACOS_F_KFLUSH		0x40	// patches/kernel/0100 (68040)
static int personality_flags;		// 0: SIGILL path for everything
static bool mac_traps_redirected = false;	// PR_M68K_MACOS_TRAPS is on (main thread)
static int personality_flags_for_counters(void) { return personality_flags & M68K_MACOS_F_STATS; }

char *vde_sock = NULL;

static pthread_t emul_thread;
static pid_t emul_pid;
static pthread_t tick_thread;
static volatile bool tick_thread_cancel = false;
static bool tick_thread_active = false;
static IrqMutex intflag_lock;
static PendingTicks pending_ticks;
// The tick signal (tick_signal_start): periods its handler counted, for
// MacboxTakeTicks to fold in. The handler runs on the Mac thread, which
// may hold intflag_lock when it is interrupted, so it never takes it.
static uint32 &signal_periods = macbox_virq.periods;	// also counted by the kernel
alignas(4) static uint32 signal_slept;
static bool tick_signal;				// the POSIX timer drives the 60 Hz tick
static volatile bool tick_signal_pause;	// Mac thread: SIG_IRQ held for a pause
static uint32 &tick_signals = macbox_virq.signals, &tick_signal_overruns = macbox_virq.overruns,
	&tick_signal_dropped = macbox_virq.dropped;
static uint32 vbl_services = 1; // Mac thread only
static volatile uint32 tick_catchup;
static uint8 last_xpram[XPRAM_SIZE];
bool tick_inhibit = false;			// set by emul_op.cpp while the Mac is resetting

// emul_op.cpp, on the Mac thread, around the Mac's reset. While it is set
// sigirq_handler counts the tick but raises no flag, which the kernel's
// virq does not know about: inhibit sends every SIG_IRQ to the handler.
void MacboxTickInhibit(bool on)
{
	tick_inhibit = on;
	__atomic_store_n(&macbox_virq.inhibit, on ? 1u : 0u, __ATOMIC_RELAXED);
}

static void sigill_handler(int sig, siginfo_t *si, void *uc);
static void sigirq_handler(int sig, siginfo_t *si, void *uc);
extern "C" void EmulOpTrampoline(void);
extern "C" void EmulOpEntry(void);
extern "C" void macbox_start_rom(uint32 stack, uint32 entry);

// Called from asm_support.S (C linkage, no C++ mangling in asm)
// .LinuxPTY driver (pty_macbox.cpp): its EMUL_OPs (0x71E0-0x71E4) are not
// Basilisk's; it is installed right after Basilisk's own drivers.
extern bool PtyEmulOp(uint16 opcode, M68kRegisters *r);
extern void PtyInstallDriver(void);
// Remote Toolbox (rtb_macbox.cpp): .LinuxToolbox driver, EMUL_OPs 0x71E8-0x71EC
extern bool RtbEmulOp(uint16 opcode, M68kRegisters *r);
extern void RtbInstallDriver(void);
// PDF Printer bridge (print_macbox.cpp): .LinuxPrint driver, EMUL_OPs 0x71ED-0x71EE
extern bool PrintEmulOp(uint16 opcode, M68kRegisters *r);
extern void PrintInstallDriver(void);
extern void PrintPrepare(void);
extern void SoundInstallDriver(void);
extern void SoundSignIn(M68kRegisters *);
extern void SoundDefault(uint32);
// desktop window (video_desk.cpp): the close box's Shut Down request
extern void DeskIdlePoint(M68kRegisters *r);
extern bool DeskStartColor(M68kRegisters *r);
extern bool desk_color_pending;
extern bool desk_window_mode;
extern bool DeskCanNap(void);
extern bool DeskQuietTarget(void);
extern bool DeskDocumentTargetFront(void);
extern bool DeskIdleContext(void);
extern void DeskBusy(void);
#include "../../desktop/src/deskproto.h"	// (DESK_LS_*, for DeskLaunchProgress)
extern void DeskLaunchProgress(int stage, uint32 done, uint32 total);
extern void DeskIdleAgain(void);
static void note_idle_point(void);
static inline void desk_busy_check(void);
extern unsigned MacboxIdlePeriods(unsigned maximum, int32 period);
void MacboxWakeOnInput(void);
extern bool SoundActive(void);
extern bool OpenDocPending(void);
extern bool RtbBusy(void);
extern bool NubusPassthroughActive(void);
static bool nap_enabled, input_wait_enabled, quiet_enabled;
// m68k normally aligns longs to two bytes. Linux futex words require four.
alignas(4) static uint32 nap_waiting, nap_generation;
// MacboxSoundWait: 1 while the Mac thread waits for the next tick with
// a sound playing. The counters are read by SoundReport (audio_macbox.cpp).
alignas(4) static uint32 sound_waiting;
bool sound_wait_enabled;
uint32 sound_wait_count, sound_wait_timeouts, sound_wait_ready;
static uint32 nap_count, foreground_waits, quiet_waits, idle_batches, idle_periods;
// The wait pace (wait_pace.h, MacboxForegroundWait). Off:
// MACBOX_WAIT_PACE=0 or /etc/macbox/no-wait-pace, read at start.
static bool wait_pace_enabled;
static TickPhase wait_phase;		// the Mac thread's copy of the tick schedule
static int64 tick_phase_origin;		// set before the Mac runs (tick_signal_start, main)
// The tick deadlines' spacing: the timer's interval with the tick signal
// (16.667 ms on a 60 Hz kernel, tick_signal_start), else 0 for
// TICK_PERIOD_NS. Stepping a 60 Hz timer's deadlines by the period would
// drift them 42 us a tick, a whole tick every 6.6 s.
static int64 wait_tick_ns;
static uint32 pace_skip_busy, pace_skip_timing, pace_clock_idle, waits_capped;
static uint32 fg_wait_max_us, fg_wait_max_since_us;	// longest foreground wait, ever / since the last sample
static uint64 fg_wait_total_ns;		// time slept in foreground waits
static void background_idle(M68kRegisters *r);
// opening documents across Macs (opendoc_macbox.cpp): the _Launch patch's
// EMUL_OP (0x71F0), and the idle point (install it; odoc in app Macs)
extern bool OpenDocEmulOp(uint16 opcode, M68kRegisters *r);
extern void OpenDocIdlePoint(M68kRegisters *r);
extern void QdProbeIdlePoint(M68kRegisters *r);
extern void QdProbeDump(void);
extern void OpenDocPrepare(void);
extern bool SfEmulOp(uint16 opcode, M68kRegisters *r);		// sf_macbox.cpp: native file dialogs
extern void SfIdlePoint(M68kRegisters *r);
extern bool SysErrEmulOp(uint16 opcode, M68kRegisters *r);	// syserr_macbox.cpp: the Mac's system errors
extern bool WmSyncEmulOp(uint16 opcode, M68kRegisters *r);	// wm_sync_macbox.cpp: window moves and closes
extern void WmSyncIdlePoint(M68kRegisters *r);
extern void SysErrIdlePoint(M68kRegisters *r);
extern void SfPrepare(void);
/*
 *  What the Mac's Gestalt says about the CPU and FPU, once, at the first
 *  top-level idle point with the Menu Manager up (as QdProbeIdlePoint).
 *  Logged when the Mac was told it has no FPU (host_fpu.h) or with
 *  MACBOX_GESTALT_LOG=1, so a test or a log from a Duo shows that Mac OS
 *  took the answer. Gestalt only reads; nothing else runs on other hosts.
 */
static void GestaltReportIdlePoint(M68kRegisters *r)
{
	static int state;	// 0 unchecked, 1 pending, 2 done
	if (state == 0) {
		const char *e = getenv("MACBOX_GESTALT_LOG");
		state = (FPUType == 0 || (e && !strcmp(e, "1"))) ? 1 : 2;
	}
	if (state != 1 || !HasMacStarted() || (uint32)r < 2 || (uint32)r >= RAMSize ||
	    (ReadMacInt16((uint32)r - 2) & 0x0700) || !ReadMacInt32(0xa1c))
		return;
	state = 2;	// Execute68kTrap may itself reenter the idle path
	static const uint32 sel[] = {0x70726f63, 0x66707520, 0x6d6d7520};	// 'proc' 'fpu ' 'mmu '
	int32 val[3];
	for (int i = 0; i < 3; i++) {
		M68kRegisters g = {};
		g.d[0] = sel[i];
		Execute68kTrap(0xa1ad, &g);	// _Gestalt: d0 selector -> a0 response, d0 OSErr
		val[i] = (int16)g.d[0] ? -1 : (int32)g.a[0];
	}
	printf("macbox: Mac Gestalt: proc %d, fpu %d, mmu %d (FPU %s to the Mac)\n",
	       (int)val[0], (int)val[1], (int)val[2], FPUType ? "given" : "not given");
}

static void diag_idle_inject(M68kRegisters *r);	// DIAGNOSTIC (diag/illegal-2f08)

extern "C" void macbox_emulop(uint32 opcode, M68kRegisters *r)
{
	snapshot_emulop_depth++;		// macbox snapshot: safe point only at depth 0
	// Quiet front Mac (desk_busy.h): with the tick signal or the kernel's
	// virtual interrupt the tick thread looks only once a second, so desk
	// heard of a busy Mac 0.5 to 1.5 s after its last idle point, and a
	// 5 s Speedometer CPU test on the Quadra 610 spent half its time under
	// interactive polls. A computing Mac still makes EmulOps (75 a second
	// there), so look here too: a few loads, and one message per busy
	// spell (DeskBusy sends nothing once desk was told). Not at the idle
	// point itself, which would send busy and idle again back to back.
	if ((uint16)opcode != M68K_EMUL_OP_IDLE_TIME)
		desk_busy_check();
	// BlockMove is common even for small QuickDraw transfers. Avoid
	// setting up the general EmulOp frame for this one leaf operation.
	if (opcode == M68K_EMUL_OP_BLOCK_MOVE) {
		FlushCodeCache(Mac2HostAddr(r->a[0]), r->a[1]);
		snapshot_emulop_depth--;
		return;
	}
	if (opcode == 0x71f1) {
		// 16 saved registers, SR, PC, then the SoundDispatch return PC.
		if (r->d[0] == 0x05180014) SoundDefault((uint32)r + 70);
		snapshot_emulop_depth--;
		return;
	}
	// All three MacBox extensions have opcodes above Basilisk's range.
	// Keep the common timer, disk and interrupt path to a single dispatch.
	if ((uint16)opcode >= M68K_EMUL_OP_MAX &&
	    (PtyEmulOp((uint16)opcode, r) || RtbEmulOp((uint16)opcode, r) ||
	     PrintEmulOp((uint16)opcode, r) || OpenDocEmulOp((uint16)opcode, r) ||
	     SfEmulOp((uint16)opcode, r) || SysErrEmulOp((uint16)opcode, r) ||
	     WmSyncEmulOp((uint16)opcode, r))) {
		snapshot_emulop_depth--;
		return;
	}
	EmulOp((uint16)opcode, r);
	if ((uint16)opcode == M68K_EMUL_OP_INSTALL_DRIVERS) {
		DeskLaunchProgress(DESK_LS_BOOT, DESK_BOOT_ROM, DESK_BOOT_STEPS);	// the ROM is done
		PtyInstallDriver();
		RtbInstallDriver();				// Remote Toolbox
		PrintInstallDriver();			// PDF Printer bridge
		SoundInstallDriver();
	}
	if ((uint16)opcode == M68K_EMUL_OP_IDLE_TIME && snapshot_emulop_depth == 1)
		SoundSignIn(r);
	snapshot_emulop_depth--;
	if ((uint16)opcode == M68K_EMUL_OP_IDLE_TIME && snapshot_emulop_depth == 0) {
		note_idle_point();
		diag_idle_inject(r);	// DIAGNOSTIC: ladder end, MACBOX_DIAG_TEST
		appmac_idle();		// app Macs: the startup application is running
		if (desk_color_pending && DeskStartColor(r)) return;
		snapshot_emulop_done((uint16)opcode, r);
		if (desk_window_mode) DeskIdlePoint(r);
		OpenDocIdlePoint(r);	// close requests have priority over documents
		SfIdlePoint(r);
		if (desk_window_mode) WmSyncIdlePoint(r);
		SysErrIdlePoint(r);
		QdProbeIdlePoint(r);
		GestaltReportIdlePoint(r);
		if (nap_enabled) background_idle(r);
	}
}

// Called only by the two Mac-stack epilogues with a pending interrupt
// and IPL restored to zero. A write of the unchanged SR lets the kernel
// deliver it directly, avoiding a signal to our own thread on every idle
// return. In virtual user mode that instruction would itself raise an
// exception. Keep the signal path there and on kernels without F_PRIV.
extern "C" void macbox_trigger_irq(void)
{
	if ((personality_flags & M68K_MACOS_F_PRIV) && EmulatedSR == 0x2000)
		asm volatile ("andiw #0xffff,%%sr" ::: "cc", "memory");
	else
		TriggerInterrupt();
}


/*
 *  Alerts and helpers
 */

void ErrorAlert(const char *text) { fprintf(stderr, "macbox: ERROR: %s\n", text); }
void WarningAlert(const char *text) { fprintf(stderr, "macbox: WARNING: %s\n", text); }
bool ChoiceAlert(const char *text, const char *pos, const char *neg)
{
	fprintf(stderr, "macbox: %s [%s]\n", text, pos);
	return true;
}

// ADB's mouse coordinate pair, shared with the desktop input thread.
struct B2_mutex { IrqMutex m; };
B2_mutex *B2_create_mutex(void) { return new B2_mutex; }
void B2_lock_mutex(B2_mutex *m) { m->m.lock(); }
void B2_unlock_mutex(B2_mutex *m) { m->m.unlock(); }
void B2_delete_mutex(B2_mutex *m) { delete m; }

// Mac BlockMove invokes this even for tiny moves. On 040 Linux the line
// operation rounds both ends to the 16-byte hardware lines. Avoid evicting
// a whole page of hot code and data for those moves. Other CPUs have
// different cache operations. Keep page scope there and at boundaries.
static bool flush_range(unsigned long addr, unsigned long size)
{
	// cacheflush() wants each range inside one mapping: Mac RAM below the
	// TT window and the window itself are two.
	if (macbox_tt_size && addr < macbox_tt_base && size > macbox_tt_base - addr)
		return flush_range(addr, macbox_tt_base - addr) &&
		       flush_range(macbox_tt_base, size - (macbox_tt_base - addr));
	int scope = line_flush_040 && size && size <= 128 &&
	            (addr & 4095) + size <= 4096 ? FLUSH_SCOPE_LINE : FLUSH_SCOPE_PAGE;
	// Use a raw syscall so the success path (and failures from signal
	// context) need no thread-local errno access. On m68k even looking up
	// errno can require another trip into the kernel.
	register long d0 asm("d0") = __NR_cacheflush;
	register unsigned long d1 asm("d1") = addr;
	register long d2 asm("d2") = scope;
	register long d3 asm("d3") = FLUSH_CACHE_BOTH;
	register unsigned long d4 asm("d4") = size;
	asm volatile("trap #0" : "+d"(d0) : "d"(d1), "d"(d2), "d"(d3), "d"(d4) : "cc", "memory");
	return d0 == 0;
}

// FLUSH_SCOPE_ALL requires CAP_SYS_ADMIN, which we drop before entering
// the ROM. Use FLUSH_SCOPE_PAGE on the actual mapping instead. Linux
// validates that each requested range is within a single VMA.
void FlushCodeCache(void *start, uint32 size)
{
	unsigned long addr = (unsigned long)start;
	bool ok;
	if (!start && !size) {
		ok = flush_range(0, RAMSize) && flush_range((unsigned long)ROMBaseHost, ROMSize);
	} else if (addr < RAMSize && size > RAMSize - addr && size <= RAMSize - addr + ROMSize) {
		ok = flush_range(addr, RAMSize - addr) &&
		     flush_range((unsigned long)ROMBaseHost, size - (RAMSize - addr));
	} else {
		ok = flush_range(addr, size);
	}
	static bool warned;
	if (!ok && !warned) {
		warned = true;
		static const char msg[] = "macbox: executable cache range flush failed\n";
		int saved = errno;
		(void)write(2, msg, sizeof msg - 1);
		errno = saved;
	}
}

// Sparsebundle disk images are not supported (would need tinyxml2)
disk_generic::status disk_sparsebundle_factory(const char *path, bool read_only, disk_generic **disk)
{
	return disk_generic::DISK_UNKNOWN;
}

// No GUI prefs editor
bool PrefsEditor(void) { return true; }


/*
 *  Interrupt flags
 */

// macbox_vcpu.pending mirrors InterruptFlags != 0 (a level-triggered
// level-1 line): with the kernel personality, the kernel delivers the
// interrupt itself as soon as an emulated SR change or RTE lowers the IPL.
// The tick signal's handler sets INTFLAG_60HZ without the lock, so every
// change of InterruptFlags is one atomic operation: a read-modify-write
// interrupted by the handler would otherwise drop its bit.
static inline void post_interrupt(uint32 flag, unsigned count)
{
	intflag_lock.lock();
	// A restored IRQF contributes one saved VBL, never the time the
	// snapshot spent on disk. Live posts during startup count separately.
	if (flag & INTFLAG_60HZ) pending_ticks.post(count);
	__atomic_or_fetch(&InterruptFlags, flag, __ATOMIC_RELAXED);
	macbox_vcpu.pending = 1 << 1;
	intflag_lock.unlock();
}

void SetInterruptFlag(uint32 flag)
{
	post_interrupt(flag, 1);
	if (flag & ~(INTFLAG_60HZ | INTFLAG_1HZ))
		MacboxWakeOnInput();
}

static inline void clear_interrupt_locked(uint32 flag)
{
	if (!__atomic_and_fetch(&InterruptFlags, ~flag, __ATOMIC_RELAXED)) {
		macbox_vcpu.pending = 0;
		// The tick signal may have posted between the two stores
		if (__atomic_load_n(&InterruptFlags, __ATOMIC_RELAXED))
			macbox_vcpu.pending = 1 << 1;
	}
}

void ClearInterruptFlag(uint32 flag)
{
	intflag_lock.lock();
	clear_interrupt_locked(flag);
	intflag_lock.unlock();
}

uint32 MacboxTakeTicks(void)
{
	intflag_lock.lock();
	if (tick_signal)
		pending_ticks.fold(__atomic_exchange_n(&signal_periods, 0, __ATOMIC_RELAXED),
		                   __atomic_exchange_n(&signal_slept, 0, __ATOMIC_RELAXED));
	vbl_services = pending_ticks.vbl_services();
	uint32 n = pending_ticks.take();
	clear_interrupt_locked(INTFLAG_60HZ);
	// A period the handler counted after the fold above: keep the
	// line up for it (the handler and this run on the same thread)
	if (tick_signal && __atomic_load_n(&signal_periods, __ATOMIC_RELAXED)) {
		__atomic_or_fetch(&InterruptFlags, INTFLAG_60HZ, __ATOMIC_RELAXED);
		macbox_vcpu.pending = 1 << 1;
	}
	intflag_lock.unlock();
	if (n > 1) tick_catchup += n - 1;
	return n;
}

// For the level-1 handler, after MacboxTakeTicks(): how many times to
// run the VBL queue. More than once only after an idle pause.
uint32 MacboxVBLServices(void)
{
	return vbl_services;
}

void TriggerInterrupt(void)
{
	// The Mac runs on the process leader for its entire lifetime. Target
	// that thread directly instead of making pthread_kill block/restore
	// the helper's signal mask and look up its PID on every input and VBL.
	// Keep the pthread path for early startup and other configurations.
	pid_t pid = __atomic_load_n(&emul_pid, __ATOMIC_RELAXED);
	if (pid) {
		// Post first. As in the timer path, a masked IRQ is already
		// pending for the trampoline or the next virtual IPL drop.
		if (EmulatedSR & 0x0700) return;
		register long d0 asm("d0") = __NR_tgkill;
		register long d1 asm("d1") = pid;
		register long d2 asm("d2") = pid;
		register long d3 asm("d3") = SIG_IRQ;
		asm volatile("trap #0" : "+d"(d0) : "d"(d1), "d"(d2), "d"(d3) : "cc", "memory");
		if (!d0) return;
	}
	pthread_kill(emul_thread, SIG_IRQ);
}

void TriggerNMI(void) {}

// SIG_IRQ on the Mac thread only (raw call: no errno on success). Linux
// keeps one pending timer signal and counts the expirations it stands for.
static inline void mac_irq_signal(bool hold)
{
	uint32 set[2] = { 1u << (SIG_IRQ - 1), 0 };
	register long d0 asm("d0") = __NR_rt_sigprocmask;
	register long d1 asm("d1") = hold ? SIG_BLOCK : SIG_UNBLOCK;
	register long d2 asm("d2") = (long)set;
	register long d3 asm("d3") = 0;
	register long d4 asm("d4") = sizeof set;
	asm volatile("trap #0" : "+d"(d0) : "d"(d1), "d"(d2), "d"(d3), "d"(d4) : "cc", "memory");
}


/*
 *  Quit
 */

// tick_kick() (input thread, watchdog) must not signal the tick thread
// after MacboxQuit joined it: both hold this lock
static pthread_mutex_t tick_thread_lock = PTHREAD_MUTEX_INITIALIZER;
static int quit_status;
static void quit_alarm(int sig) { _exit(quit_status); }

// Exit statuses: macbox_exit.h, docs/crash-handling.md
void MacboxQuit(int status)
{
	quit_status = status;
	if (status == MACBOX_EXIT_SHUTDOWN || status == MACBOX_EXIT_RESTART) {
		printf("macbox: the Mac %s; exit %d\n", status ? "was shut down" : "restarted", status);
		fflush(stdout);
	}
	// A Mac restart or shutdown must end the process even if a helper
	// thread does not stop (ExitAll joins them)
	signal(SIGALRM, quit_alarm);
	alarm(10);
	// No more ticks while the devices close (the Mac thread quits)
	if (tick_signal) mac_irq_signal(true);
	pthread_mutex_lock(&tick_thread_lock);
	if (tick_thread_active) {
		tick_thread_cancel = true;
		pthread_kill(tick_thread, SIG_TICK_KICK);	// it may be in a long sleep
		pthread_join(tick_thread, NULL);
		tick_thread_active = false;
	}
	pthread_mutex_unlock(&tick_thread_lock);
	ExitAll();
	PrefsExit();
	exit(status);
}

// Basilisk calls this on its fatal errors ("FATAL: ..." in the log): a
// crash for the supervisor, not a restart (macbox_exit.h)
void QuitEmulator(void)
{
	fprintf(stderr, "macbox: fatal emulator error; exiting (exit %d)\n", MACBOX_EXIT_FATAL);
	fprintf(stderr, "macbox: crash: kind=fatal\n");
	MacboxQuit(MACBOX_EXIT_FATAL);
}


/*
 *  60Hz tick thread: drives VBL, ADB polling, the 1Hz clock and XPRAM saves
 */

// Tick thread heartbeat and current step, for the SIGUSR2 sampler
static volatile uint32 &tick_heartbeat = macbox_virq.heartbeat;	// kernel counts too (virq)
static volatile int tick_step;
// Clock reads that jumped implausibly. The kernel's VIA clocksource used to
// step back now and then, which the timekeeping core turns into a read
// 2^32 VIA cycles = 5482.7 s ahead (patches/kernel/0002); a sleep armed
// from such a read parked this thread for 91 minutes and the Mac's Ticks
// stopped. The kernel is fixed; this thread still never trusts one read:
// ordinary sleeps are capped at TICK_MAX_SLEEP_NS. A deadline more than
// two periods away is dropped, and the watchdog below interrupts a sleep
// that overstays anyway. The cooperative futex also has an independent
// timeout on the Mac thread that releases both waiters.
static volatile uint32 tick_glitches;
static volatile int32 tick_glitch_sec;	// size of the last implausible step
static volatile uint32 tick_kicks;	// watchdog interruptions
#define TICK_PERIOD_NS 16625000LL	// 60.15 Hz
#define TICK_MAX_SLEEP_NS 20000000LL
#define TICK_WATCHDOG_NS 500000000LL

static inline int64 ts_ns(const struct timespec &t) { return (int64)t.tv_sec * 1000000000LL + t.tv_nsec; }
static inline int64 mono_ns(void)
{
	// Normal monotonic uptime fits in one unsigned word. This gives
	// the 040 one 32x32 -> 64 multiply and avoids a libc call.
	int64 t64[2];
	register long d0 asm("d0") = __NR_clock_gettime64;
	register long d1 asm("d1") = CLOCK_MONOTONIC;
	register long d2 asm("d2") = (long)t64;
	asm volatile("trap #0" : "+d"(d0) : "d"(d1), "d"(d2) : "cc", "memory");
	if (!d0 && (uint64)t64[0] <= UINT32_MAX)
		return (uint64)(uint32)t64[0] * 1000000000U + (uint32)t64[1];
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return ts_ns(t);
}

// This thread shuts down via tick_thread_cancel and a watchdog signal,
// never pthread_cancel. Avoid glibc's cancellation machinery and TLS
// lookups for the 60 Hz sleep. An EINTR always rechecks the deadline.
static inline void tick_sleep(TickDeadline &deadline, int64 until)
{
	deadline.set(until);
	register long d0 asm("d0") = __NR_clock_nanosleep_time64;
	register long d1 asm("d1") = CLOCK_MONOTONIC;
	register long d2 asm("d2") = TIMER_ABSTIME;
	register long d3 asm("d3") = (long)deadline.time64;
	register long d4 asm("d4") = 0;
	asm volatile("trap #0" : "+d"(d0) : "d"(d1), "d"(d2), "d"(d3), "d"(d4) : "cc", "memory");
	if (d0 && d0 != -EINTR) {
		struct timespec abs_ts = { (time_t)deadline.time64[0], (long)deadline.time64[1] };
		clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &abs_ts, NULL);
	}
}

static void tick_kick_handler(int sig) {}	// only there to interrupt the sleep

static void tick_kick(void)
{
	pthread_mutex_lock(&tick_thread_lock);
	if (tick_thread_active && !tick_thread_cancel)
		pthread_kill(tick_thread, SIG_TICK_KICK);
	pthread_mutex_unlock(&tick_thread_lock);
}

// Called from the input thread every 100 ms (video_fbdev.cpp, video_desk.cpp;
// 500 ms for a whole Mac under desk that has had no input for 1 s while
// its ticks run): if the tick thread's heartbeat has not moved for
// TICK_WATCHDOG_NS, interrupt its sleep. Its loop then recomputes the deadline from a fresh read.
void macbox_tick_watchdog(void)
{
	static uint32 last_hb;
	static int64 last_change;
	int64 now = mono_ns();
	uint32 hb = tick_heartbeat;
	if (hb != last_hb || last_change == 0 || now < last_change) {
		last_hb = hb;
		last_change = now;
		return;
	}
	if (now - last_change > TICK_WATCHDOG_NS && tick_thread_active && !tick_thread_cancel) {
		tick_kicks++;
		tick_kick();
		last_change = now;	// at most one kick per period
	}
}

uint32 macbox_tick_count(void) { return tick_heartbeat; }

// Quiet front Mac (DESK_BUSY): the tick count at the last task-level idle
// point. The tick thread tells desk the Mac is busy after DESK_BUSY_TICKS
// ticks without one, unless the Mac thread is in an idle wait (desk_busy.h).
static uint32 idle_heartbeat;
static void note_idle_point(void)
{
	__atomic_store_n(&idle_heartbeat, desk_idle_stamp(tick_heartbeat), __ATOMIC_RELAXED);
	DeskIdleAgain();
}
static inline void desk_busy_check(void)
{
	if (desk_busy_due(tick_heartbeat, __atomic_load_n(&idle_heartbeat, __ATOMIC_RELAXED),
	                  __atomic_load_n(&nap_waiting, __ATOMIC_RELAXED) != 0))
		DeskBusy();
}

// Linux/m68k syscall ABI. On this path the expected result is a timeout.
// Return negative errno directly, avoiding a TLS lookup on every timeout.
static inline long futex_on(uint32 *word, long op, uint32 value, const int64 *until = NULL)
{
	register long d0 asm("d0") = __NR_futex_time64;
	register long d1 asm("d1") = (long)word;
	register long d2 asm("d2") = op;
	register long d3 asm("d3") = value;
	register long d4 asm("d4") = (long)until;
	register long d5 asm("d5") = 0;
	register long a0 asm("a0") = FUTEX_BITSET_MATCH_ANY;
	asm volatile("trap #0" : "+d"(d0) : "d"(d1), "d"(d2), "d"(d3),
	             "d"(d4), "d"(d5), "a"(a0) : "cc", "memory");
	return d0;
}
static inline long idle_futex(long op, uint32 value, const int64 *until = NULL)
{
	return futex_on(&nap_waiting, op, value, until);
}

bool MacboxLongWait(void)
{
	return __atomic_load_n(&nap_waiting, __ATOMIC_ACQUIRE) > 1;
}

// Wake a suspended Mac on input, activation or close. Changing the word
// before FUTEX_WAKE covers input arriving just before FUTEX_WAIT.
void MacboxWakeOnInput(void)
{
	__atomic_add_fetch(&nap_generation, 1, __ATOMIC_RELAXED);
	if (__atomic_load_n(&sound_waiting, __ATOMIC_ACQUIRE) &&
	    __atomic_exchange_n(&sound_waiting, 0, __ATOMIC_ACQ_REL))
		futex_on(&sound_waiting, FUTEX_WAKE_PRIVATE, 1);
	if (!__atomic_load_n(&nap_waiting, __ATOMIC_ACQUIRE)) return;
	__atomic_store_n(&nap_waiting, 0, __ATOMIC_RELEASE);
	idle_futex(FUTEX_WAKE_PRIVATE, 2);
}

// While a sound plays, SynchIdleTime with no event pending used to take
// Basilisk's fixed 10 ms sleep (about 20 ms with the 100 Hz kernel's
// rounding), with the Mac's interrupts masked throughout: ticks merged
// and the Sound Manager lost about ten blocks a second. Instead sleep
// until the tick thread posts the next 60 Hz interrupt; the EmulOp's
// return then delivers it. The deadline is absolute (no jiffy rounding)
// and only a failsafe: two periods. Input wakes the wait as well.
// Only at task level with the caller's interrupts enabled, where the
// return can take the interrupt; elsewhere a pending tick would end every
// wait at once. Returns false when not eligible or when the off switch is
// set (MACBOX_SOUND_WAIT=0 or /etc/macbox/no-sound-wait): Basilisk then
// sleeps as before. With the tick signal the tick ends the wait itself:
// its handler clears sound_waiting (so a futex call not yet made returns
// at once) and the signal interrupts one in progress with EINTR.
bool MacboxSoundWait(M68kRegisters *r)
{
	if (!sound_wait_enabled || snapshot_emulop_depth != 1 || (uint32)r < 2 ||
	    (uint32)r >= RAMSize || (ReadMacInt16((uint32)r - 2) & 0x0700)) return false;
	__atomic_store_n(&sound_waiting, 1, __ATOMIC_SEQ_CST);
	// Paired with the tick thread's post-then-test: one of the two
	// always sees the other's write.
	if (__atomic_load_n(&InterruptFlags, __ATOMIC_SEQ_CST)) {
		__atomic_store_n(&sound_waiting, 0, __ATOMIC_RELAXED);
		sound_wait_ready++;
		return true;
	}
	static TickDeadline deadline;	// the Mac thread's own
	deadline.set(mono_ns() + 2 * TICK_PERIOD_NS);
	long n = futex_on(&sound_waiting, FUTEX_WAIT_BITSET_PRIVATE, 1, deadline.time64);
	__atomic_store_n(&sound_waiting, 0, __ATOMIC_RELEASE);
	sound_wait_count++;
	if (n == -ETIMEDOUT) sound_wait_timeouts++;
	else if (n && n != -EAGAIN && n != -EINTR) {
		sound_wait_enabled = false;
		errno = -n;
		perror("macbox: disabling the sound wait");
	}
	return true;
}

// IdleTime runs with virtual interrupts masked. Leave VBL pending for
// the trampoline instead of entering Linux's signal path just to return.
// Check the generation again after publishing the wait to cover input
// arriving between the idle test and the futex call.
// With the tick signal a pause holds SIG_IRQ back, or every tick would
// end it: a pause of several periods sleeps to its own absolute deadline,
// and the one pending timer signal then pays every period that passed
// (si_overrun), as slept periods. Input still ends the pause through the
// futex. A one-period foreground wait leaves the signal on: the next tick
// ends it, where the tick thread left it to its 10 ms timeout.
// With the wait pace (`now` given, the caller's clock reading) every wait
// also ends at its own tick deadline on CLOCK_MONOTONIC (wait_pace.h,
// wait_until), never later than the limit it had before: a late tick
// thread or timer signal no longer stretches it. Returns the clock
// reading on waking with the pace on, else 0.
static int64 wait_for_input(uint32 gen, bool background, unsigned periods = 1, int64 now = 0)
{
	const bool hold = tick_signal && (background || periods > 1);
	int64 woke = 0;
	if (hold) mac_irq_signal(true);
	__atomic_store_n(&nap_waiting, periods, __ATOMIC_RELEASE);
	if (gen == __atomic_load_n(&nap_generation, __ATOMIC_ACQUIRE) &&
	    (!background || DeskCanNap()) &&
	    !(__atomic_load_n(&InterruptFlags, __ATOMIC_RELAXED) & ~(INTFLAG_60HZ | INTFLAG_1HZ))) {
		long n;
		static TickDeadline deadline;	// the Mac thread's own
		bool by_tick = false;
		if (now) {
			const int64 tick_ns = wait_tick_ns ? wait_tick_ns : TICK_PERIOD_NS;
			const int64 failsafe = hold && periods > 1 ? (int64)periods * tick_ns :
				background ? 120000000 : periods > 1 ? 175000000 : 10000000;
			deadline.set(wait_until(wait_phase, now, periods, tick_ns, failsafe, &by_tick));
			n = idle_futex(FUTEX_WAIT_BITSET_PRIVATE, periods, deadline.time64);
			woke = mono_ns();
			if (n == -ETIMEDOUT && by_tick) waits_capped++;
			if (!background) {
				int64 slept = woke - now;
				// slept < 4.3 s: a 32-bit divide, no libgcc helper
				uint32 us = slept <= 0 ? 0 : slept < 4000000000LL ? (uint32)slept / 1000 : 4000000;
				fg_wait_total_ns += slept > 0 ? slept : 0;
				if (us > fg_wait_max_us) fg_wait_max_us = us;
				if (us > fg_wait_max_since_us) fg_wait_max_since_us = us;
			}
		} else if (hold && periods > 1) {
			deadline.set(mono_ns() + (int64)periods * TICK_PERIOD_NS);
			n = idle_futex(FUTEX_WAIT_BITSET_PRIVATE, periods, deadline.time64);
		} else {
			// For longer waits the tick thread normally wakes us after
			// publishing the pending VBL. Keep an independent failsafe.
			const int64 timeout[2] = {0, background ? 120000000 : periods > 1 ? 175000000 : 10000000};
			n = idle_futex(FUTEX_WAIT_PRIVATE, periods, timeout);
		}
		if (!n || n == -ETIMEDOUT) {
			if (background) nap_count++;
			else foreground_waits++;
			if (periods > 1) quiet_waits++;
		} else if (n != -EAGAIN && n != -EINTR) {
			quiet_enabled = nap_enabled = input_wait_enabled = false;
			errno = -n;
			perror("macbox: disabling idle pauses");
		}
	}
	if (periods == 1 || tick_signal)
		__atomic_store_n(&nap_waiting, 0, __ATOMIC_RELEASE);
	else if (__atomic_exchange_n(&nap_waiting, 0, __ATOMIC_ACQ_REL) > 1)
		idle_futex(FUTEX_WAKE_PRIVATE, 1);
	if (hold) {
		// The pending timer signal is taken inside this call
		tick_signal_pause = periods > 1;
		mac_irq_signal(false);
		tick_signal_pause = false;
	}
	return woke;
}

// A quiet foreground Mac still owns its event loop. Never delay a busy
// task, an active audio stream, a drag, or a call at interrupt priority.
// With the wait pace a Mac that is computing or timing (wait_pace.h)
// returns at once: true, so that Basilisk does not take its own 10 ms
// sleep either.
bool MacboxForegroundWait(M68kRegisters *r)
{
	static ForegroundIdle idle;
	static ForegroundPace pace;
	if (!input_wait_enabled || snapshot_emulop_depth != 1) return false;
	if (SoundActive()) {
		idle.visits = 0;
		return false;
	}
	int64 now = 0;
	if (wait_pace_enabled) {
		extern uint32 microseconds_calls;	// emul_op.cpp
		now = mono_ns();
		ForegroundPace::Verdict v = pace.visit(now, microseconds_calls, TICK_PERIOD_NS);
		if (v != ForegroundPace::SLEEP) {
			if (v == ForegroundPace::SKIP_BUSY) pace_skip_busy++;
			else pace_skip_timing++;
			idle.visits = 0;	// no quiet wait right after work
			idle.resumed = tick_heartbeat;
			pace.left(now);
			return true;
		}
		if (pace.clock_idle) pace_clock_idle++;
	}
	uint32 gen = __atomic_load_n(&nap_generation, __ATOMIC_ACQUIRE);
	unsigned periods = 1;
	if (quiet_enabled) {
		bool eligible = (uint32)r >= 2 && (uint32)r < RAMSize &&
			!(ReadMacInt16((uint32)r - 2) & 0x0700) && DeskQuietTarget() &&
			!OpenDocPending() && !(ReadMacInt8(0xbff) & 0x80);
		// Brief Process Manager switches preserve the grace period.
		// Only the target app can enter the extended foreground wait.
		if (idle.ready(eligible, gen, tick_heartbeat) &&
		    DeskDocumentTargetFront() && !RtbBusy()) {
			// Reserve a period for an ordinary tick sleep that may
			// have begun before we announced our wait.
			unsigned budget = MacboxIdlePeriods(9, TICK_PERIOD_NS);
			if (budget > 2) periods = budget - 1;
		}
	}
	int64 woke = wait_for_input(gen, false, periods, now);
	if (wait_pace_enabled) pace.left(woke ? woke : now);
	idle.resumed = tick_heartbeat;
	return true;
}

// A bounded pause, only at task-level SynchIdleTime of the application
// this Mac was started for or, in a Mac started from the Finder, of the
// Finder and the Linux Toolbox agent beside it. From the code, an idle
// background Mac otherwise returns from Basilisk's fixed 10 ms sleep
// about 50 times a second, and Linux cannot hold a task that sleeps
// between timer ticks to its nice value. Neither has been measured
// (docs/quadra-speed.md).
// The trampoline has already masked virtual interrupts until we return.
// Its epilogue delivers any pending VBL. Do not stop input, the watchdog,
// the host clock or the control FIFO, and never park a busy Mac mid-task.
static void background_idle(M68kRegisters *r)
{
	static BackgroundIdle idle = {};
	uint32 gen = __atomic_load_n(&nap_generation, __ATOMIC_ACQUIRE);
	bool eligible = DeskCanNap() && (uint32)r >= 2 && (uint32)r < RAMSize &&
		!(ReadMacInt16((uint32)r - 2) & 0x0700) &&
		!SoundActive() && !OpenDocPending() && !(ReadMacInt8(0xbff) & 0x80);
	// As in the foreground wait, a visit by another process must not
	// restart the grace period: the Finder and the agent take a turn
	// several times a second.
	if (!idle.ready(eligible, ReadMacInt32(0x14c), gen, tick_heartbeat) ||
	    !DeskIdleContext() || RtbBusy()) return;
	// End before the next Time Manager deadline, as the foreground wait does.
	unsigned periods = background_nap_periods(quiet_enabled, MacboxIdlePeriods(7, TICK_PERIOD_NS));
	if (periods) wait_for_input(gen, true, periods, wait_pace_enabled ? mono_ns() : 0);
}

/*
 *  The tick signal: a POSIX timer sends SIG_IRQ to the Mac thread every
 *  period, and its handler (tick_signal_post) posts the 60 Hz interrupt.
 *  The tick thread woke 60 times a second to do that, and each wake cost
 *  two context switches, a slab allocation for its tgkill's signal and
 *  three system calls: about 67,000 clocks, 23.8% of a 68030 in Snow's
 *  SE/30 model during Speedometer (docs/quadra-speed.md, "The tick
 *  signal"). A timer's signal is allocated once, and the thread it
 *  interrupts is usually the one running. The tick thread then wakes once
 *  a second, for the Mac's Time, the 1 Hz interrupt and XPRAM.
 *  Off: MACBOX_TICK_SIGNAL=0 or /etc/macbox/no-tick-signal, read at start.
 */
static timer_t tick_timer;
static TickInterval tick_interval;	// the timer's interval, as the kernel runs it

static bool tick_signal_start(void)
{
	pid_t tid = __atomic_load_n(&emul_pid, __ATOMIC_RELAXED);
	if (!tid) return false;		// the Mac is not on the process leader
	// A 60 Hz kernel's jiffy (16.667 ms) is longer than the period: the
	// kernel would run the timer at the jiffy, so arm it at that and pay
	// the periods each expiry covers (tick_clock.h, TickInterval).
	struct timespec res;
	if (clock_getres(CLOCK_MONOTONIC, &res) < 0 || res.tv_sec)
		res.tv_nsec = 0;
	tick_interval.init(TICK_PERIOD_NS, (uint32)res.tv_nsec);
	if (tick_interval.rounded())
		fprintf(stderr, "macbox: tick signal every %u ns (the kernel's resolution); "
			"Ticks paced at %lld ns\n", tick_interval.interval, TICK_PERIOD_NS);
	struct sigevent sev;
	memset(&sev, 0, sizeof sev);
	sev.sigev_notify = SIGEV_THREAD_ID;
	sev.sigev_signo = SIG_IRQ;
	sev._sigev_un._tid = tid;
	struct itimerspec its;
	its.it_interval.tv_sec = 0;
	its.it_interval.tv_nsec = tick_interval.interval;
	its.it_value.tv_sec = 0;
	its.it_value.tv_nsec = tick_interval.interval;	// expiries at origin + k * interval
	if (timer_create(CLOCK_MONOTONIC, &sev, &tick_timer) < 0) {
		perror("macbox: tick signal: timer_create");
		return false;
	}
	tick_phase_origin = mono_ns();
	if (timer_settime(tick_timer, 0, &its, NULL) < 0) {
		perror("macbox: tick signal: timer_settime");
		timer_delete(tick_timer);
		return false;
	}
	wait_tick_ns = tick_interval.interval;	// the wait deadlines follow the timer
	return true;
}

// From sigirq_handler, on the Mac thread. Never blocks: the Mac thread
// may hold intflag_lock where the signal interrupted it.
static inline void tick_signal_post(int overrun)
{
	TickSignalCount c(overrun, tick_signal_pause);
	// the kernel's virq paces with the same remainder (macbox_virq)
	tick_interval.rest = macbox_virq.pace_rest;
	c.pace(tick_interval);
	macbox_virq.pace_rest = tick_interval.rest;
	tick_signals++;
	tick_signal_overruns += c.periods - 1;
	tick_signal_dropped += c.dropped;
	tick_heartbeat += c.periods;
	if (tick_inhibit) return;
	__atomic_add_fetch(&signal_periods, c.periods, __ATOMIC_RELAXED);
	if (c.slept) {
		__atomic_add_fetch(&signal_slept, c.slept, __ATOMIC_RELAXED);
		idle_batches++;			// as the tick thread counted a shared pause
		idle_periods += c.periods;
	}
	__atomic_or_fetch(&InterruptFlags, INTFLAG_60HZ, __ATOMIC_RELAXED);
	macbox_vcpu.pending = 1 << 1;
	// MacboxSoundWait: a futex call not yet made then returns at once
	if (__atomic_load_n(&sound_waiting, __ATOMIC_RELAXED))
		__atomic_store_n(&sound_waiting, 0, __ATOMIC_RELEASE);
}

// The tick thread with the tick signal: the once-a-second work. The clock
// checks are the 60 Hz loop's, at one second: a sleep never ends more than
// two seconds after the last read, and a large jump is read twice.
static void tick_seconds(TickDeadline &deadline, uint32 mac_time_base, int64 base)
{
	const int64 second = 1000000000LL;
	int64 next = base, good = base;
	int second_counter = 0;
	while (!tick_thread_cancel) {
		next += second;
		tick_step = 1;
		int64 now = mono_ns();
		for (;;) {
			int64 rem = next - now;
			if (rem <= 0)
				break;
			if (rem > 2 * second) {
				tick_glitches++;
				tick_glitch_sec = (int32)(rem / second);
				next = now + second;
			}
			tick_sleep(deadline, next);
			if (tick_thread_cancel)
				return;
			now = mono_ns();
		}
		if (now - next > second) {
			// as in tick_func: only a confirmed stall moves the schedule
			int64 chk = mono_ns();
			if (chk - next > second && chk - now <= second && chk >= now)
				next = now = chk;
			else {
				tick_glitches++;
				tick_glitch_sec = (int32)((now - chk) / second);
				now = chk;
				if (now < next || now - next > second)
					next = now;
			}
		}
		if (now > good)
			good = now;
		if (tick_inhibit)
			continue;
		tick_step = 2;
		WriteMacInt32(0x20c, mac_time_base + (uint32)((good - base) / second));	// Time
		// Quiet front Mac (desk_busy.h): with the tick signal this is the
		// tick thread's only wake, so desk hears of a busy Mac 0.5 to 1.5 s
		// after its last idle point instead of 0.5 s
		if (desk_busy_due(tick_heartbeat, __atomic_load_n(&idle_heartbeat, __ATOMIC_RELAXED),
		                  __atomic_load_n(&nap_waiting, __ATOMIC_RELAXED) != 0))
			DeskBusy();
		post_interrupt(INTFLAG_1HZ, 0);		// taken with the next tick
		if (++second_counter >= 60) {
			second_counter = 0;
			tick_step = 3;
			if (memcmp(last_xpram, XPRAM, XPRAM_SIZE)) {
				memcpy(last_xpram, XPRAM, XPRAM_SIZE);
				SaveXPRAM();
			}
		}
		tick_step = 5;
	}
}

static void *tick_func(void *arg)
{
	// Never take the virtual-interrupt or sampler signals on this thread;
	// the watchdog's kick signal must get through.
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIG_IRQ);
	sigaddset(&set, SIGUSR2);
	pthread_sigmask(SIG_BLOCK, &set, NULL);
	sigemptyset(&set);
	sigaddset(&set, SIG_TICK_KICK);
	pthread_sigmask(SIG_UNBLOCK, &set, NULL);
	// desk finds this thread by name to raise it with the Mac's sound
	// (desktop/src/mac_priority.h). PR_SET_NAME passes the sandbox.
	prctl(PR_SET_NAME, "macbox-tick", 0, 0, 0);

	// Mac clock: read the local time once here, then advance it with the
	// monotonic clock, so this thread never calls localtime() (which would
	// contend with the Mac thread for glibc's timezone lock). Only reads
	// that passed the far-behind check below advance it.
	uint32 mac_time_base = TimerDateTime();
	int64 base = mono_ns(), next = base, good = base;
	TickDeadline deadline;
	int64 now = mono_ns();
	int tick_counter = 0, second_counter = 0;
	if (tick_signal) {
		tick_seconds(deadline, mac_time_base, base);
		return NULL;
	}
	while (!tick_thread_cancel) {
		tick_heartbeat++;
		next += TICK_PERIOD_NS;
		tick_step = 1;
		// An idle waiter can share its sleep with this
		// thread. The compare-and-sleep on the same futex as input
		// closes the race between noticing idle and going to sleep.
		uint32 batch = __atomic_load_n(&nap_waiting, __ATOMIC_ACQUIRE);
		unsigned limit = 1;
		if (batch > 1 && next > now && next - now <= 2 * TICK_PERIOD_NS) {
			limit = batch < 61u - tick_counter ? batch : 61u - tick_counter;
			deadline.set(next + (limit - 1) * TICK_PERIOD_NS);
			idle_futex(FUTEX_WAIT_BITSET_PRIVATE, batch, deadline.time64);
			if (tick_thread_cancel) return NULL;
			now = mono_ns();
		}
		// Sleep until next, in steps of at most TICK_MAX_SLEEP_NS, re-reading
		// the clock after every step (and after EINTR, e.g. a watchdog kick).
		// A deadline more than two periods ahead cannot be right (the last
		// read or this one is bogus): restart the schedule. The sleeps are
		// absolute: m68k is CONFIG_TIME_LOW_RES, where the kernel adds a
		// whole jiffy (10 ms) to every relative sleep, which made the ticks
		// late and bunched and cost the Mac a fifth of its Ticks.
		// The last wake already supplied a checked sample. Absolute sleeps
		// remain correct if the work since then ran past the deadline.
		// Refresh on backlog to avoid replaying a single late clock read.
		if (now >= next && batch <= 1) now = mono_ns();
		for (;;) {
			int64 rem = next - now;
			if (rem <= 0)
				break;
			if (rem > 2 * TICK_PERIOD_NS) {
				tick_glitches++;
				tick_glitch_sec = (int32)(rem / 1000000000LL);
				next = now + TICK_PERIOD_NS;
				rem = TICK_PERIOD_NS;
			}
			int64 until = rem > TICK_MAX_SLEEP_NS ? now + TICK_MAX_SLEEP_NS : next;
			tick_sleep(deadline, until);
			if (tick_thread_cancel)
				return NULL;
			now = mono_ns();
		}
		// The final clock read above reached the deadline. Confirm large
		// jumps with a second sample only on the exceptional path.
		if (now - next > 1000000000LL) {
			// Far behind: either the host really stalled (resync) or this read
			// is bogus. Read again; only a confirmed stall moves the schedule.
			int64 chk = mono_ns();
			if (chk - next > 1000000000LL && chk - now <= 1000000000LL && chk >= now)
				next = now = chk;
			else {
				tick_glitches++;
				tick_glitch_sec = (int32)((now - chk) / 1000000000LL);
				now = chk;
				if (now < next || now - next > 1000000000LL)
					next = now;
			}
		}
		if (now > good)
			good = now;		// checked above: advances the Mac clock
		if (tick_inhibit)
			continue;

		tick_step = 2;
		unsigned periods = tick_periods_due(now, next, TICK_PERIOD_NS, limit);
		if (periods > 1) {
			tick_heartbeat += periods - 1;
			idle_batches++;
			idle_periods += periods;
		}
		uint32 flags = INTFLAG_60HZ;
		tick_counter += periods;
		if (tick_counter > 60) {
			tick_counter = 0;
			WriteMacInt32(0x20c, mac_time_base + (uint32)((good - base) / 1000000000LL));	// Time
			flags |= INTFLAG_1HZ;
			if (++second_counter >= 60) {
				second_counter = 0;
				tick_step = 3;
				if (memcmp(last_xpram, XPRAM, XPRAM_SIZE)) {
					memcpy(last_xpram, XPRAM, XPRAM_SIZE);
					SaveXPRAM();
				}
			}
		}
		if (desk_busy_due(tick_heartbeat, __atomic_load_n(&idle_heartbeat, __ATOMIC_RELAXED),
		                  __atomic_load_n(&nap_waiting, __ATOMIC_RELAXED) != 0))
			DeskBusy();
		tick_step = 4;
		post_interrupt(flags, periods);
		if (flags & INTFLAG_1HZ)
			batch = __atomic_load_n(&nap_waiting, __ATOMIC_ACQUIRE);
		if (batch > 1 && __atomic_compare_exchange_n(&nap_waiting, &batch, 0, false,
		                                            __ATOMIC_RELEASE, __ATOMIC_RELAXED)) {
			idle_futex(FUTEX_WAKE_PRIVATE, 1);
			continue; // EmulOp's return delivers the pending interrupt
		}
		// A Mac playing sound waits in MacboxSoundWait for this post.
		__atomic_thread_fence(__ATOMIC_SEQ_CST);
		uint32 one = 1;
		if (__atomic_load_n(&sound_waiting, __ATOMIC_RELAXED) &&
		    __atomic_compare_exchange_n(&sound_waiting, &one, 0, false,
		                                __ATOMIC_SEQ_CST, __ATOMIC_RELAXED)) {
			futex_on(&sound_waiting, FUTEX_WAKE_PRIVATE, 1);
			continue; // as above
		}
		// Publish before testing IPL. The kernel, paravirtual SR patches
		// and EmulOp trampoline all test pending after lowering the mask.
		// A signal delivered while masked would immediately return.
		if (!(EmulatedSR & 0x0700) && !__atomic_load_n(&nap_waiting, __ATOMIC_RELAXED))
			TriggerInterrupt();
		tick_step = 5;
	}
	return NULL;
}


/*
 *  Virtual 68k interrupt: build a level-1 autovector frame on the Mac stack
 *  and continue at the Mac's interrupt handler (vector 0x64).
 */

// Trap statistics (reported on SIGUSR2)
static volatile uint32 stat_atrap, stat_emulop, stat_priv, stat_irq;
// SIG_IRQs that came back from a 68030 page fault or 68882 mid-instruction
// frame and left the IRQ pending (sigirq_handler, buserr_frame.h)
static volatile uint32 stat_irq_deferred;
// SIGILLs (traps, EMUL_OPs, privileged instructions) taken with the virtual
// interrupt mask at 0, i.e. by code that a virtual interrupt can interrupt,
// and interrupts taken. ether_unix.cpp's receive gate uses them to see that
// the Mac has run since its last transmit. With the kernel personality most
// traps and many interrupts never reach macbox's handlers, so the kernel's
// counters (kept with M68K_MACOS_F_STATS) are added: n_ipl0 = fast-path traps
// at IPL 0, n_irq = interrupts the kernel delivered.
static volatile uint32 stat_ipl0;
uint32 macbox_mac_progress(void)
{
	return stat_ipl0 + (personality_flags_for_counters() ? macbox_vcpu.n_ipl0 : 0);
}
// A-line traps taken (both paths), for the hang watchdog (crash_macbox.cpp):
// they are the Mac calling its own OS and Toolbox, which an idle Finder does
// all the time; interrupt handlers rarely do. (macbox_mac_progress also
// counts the interrupt exit code, which runs at IPL 0 once per tick.)
uint32 macbox_mac_atraps(void)
{
	return stat_atrap + (personality_flags_for_counters() ? macbox_vcpu.n_aline : 0);
}
// With virq (patches/kernel/0150) the kernel takes most timer interrupts
// without sigirq_handler, so stat_irq misses them: add the kernel's count,
// which it keeps with or without M68K_MACOS_F_STATS.
uint32 macbox_mac_irqs(void)
{
	return stat_irq + (personality_flags_for_counters() ? macbox_vcpu.n_irq : 0) +
	       (virq_on ? __atomic_load_n(&macbox_virq.n_virq, __ATOMIC_RELAXED) : 0);
}
// false if Mac progress cannot be measured (personality on without the
// kernel's counters, MACBOX_PERSONALITY=nostats): the receive gate then
// falls back to wall-time ticks.
bool macbox_mac_counters_ok(void)
{
	return !personality_flags || personality_flags_for_counters();
}
// Ring buffer of recent SIGILLs (Mac pc, opcode) for the SIGUSR2 sampler
#define TRAP_RING 64
static uint32 ring_pc[TRAP_RING];
static uint16 ring_op[TRAP_RING];
static volatile uint32 ring_pos;

#define GREGS(uc) (((ucontext_t *)(uc))->uc_mcontext.gregs)

// Debug aids (docs/known-issues.md, "Debugging Mac code"):
// MACBOX_TRACE=1 records the first TRACE_MAX SIGILLs other than cache flushes
// (pc, opcode, SR, d0/d1/a0/a1/a7 and the top 8 stack longs) and writes them
// to /var/log/macbox.trace when macbox crashes or gets SIGUSR2.
// MACBOX_BREAK=off[,off...] puts ILLEGAL at those ROM offsets; reaching one
// prints the registers and stack, writes the trace and exits. off:opcode
// writes that opcode instead (to test exception delivery to Mac OS).
// MACBOX_USR2_OPCODE=op: after a SIGUSR2, the next A-line trap is taken as
// that opcode instead (same purpose, with Mac OS fully up).
struct trace_ent { uint32 pc, d0, d1, a0, a1, a7, st[8]; uint16 op, sr; };
#define TRACE_MAX 65536
static trace_ent *trace_buf;
static volatile uint32 trace_n;
static bool break_enabled;
static bool segv_stop;			// MACBOX_SEGV_STOP: spin instead of exiting after a SIGSEGV
static bool bus_errors_to_mac = true;	// MACBOX_BUSERR=0: a SIGSEGV in Mac code ends macbox (old behaviour)
static bool experimental_fp_vectors;	// MACBOX_FP_VECTORS=1: diagnostic only, see docs/quadra-speed.md
static uint16 usr2_opcode;
static volatile bool usr2_armed;
static volatile bool sample_requested;	// SIGUSR2 from macbox_request_sample()
// MACBOX_USR2_OPCODE=hang7 / hang0: the trap goes to an endless loop
// (bra.s *) at interrupt level 7 (Ticks stop) or 0 (interrupts still run):
// a hung Mac, to test the restart keys and the hang watchdog
#define USR2_HANG7 0xfff7
#define USR2_HANG0 0xfff0
// MACBOX_USR2_OPCODE=fatal: the trap runs a bogus EMUL_OP instead, which
// takes Basilisk's own fatal error path (QuitEmulator, exit 8)
#define USR2_FATAL 0xfffe
static uint16 hang_loop[2] = { 0x60fe, 0x60fe };

// MACBOX_PROFILE=1 (speed stream, docs/performance-030.md): count every
// SIGILL by (pc, opcode) on the SIGILL path (it forces the personality off,
// like MACBOX_TRACE: the kernel fast path would hide the traps). Each SIGUSR2
// writes the cumulative table to /var/log/macbox.prof.N (N = 1, 2, ...), so
// the difference of two dumps is the profile of what ran in between.
#define PROF_SIZE 16384			// power of two
struct prof_ent { uint32 pc, count; uint16 op; };
static prof_ent *prof_tab;
static uint32 prof_lost, prof_dumps;

static inline void prof_hit(uint32 pc, uint16 op)
{
	uint32 h = (pc * 2654435761u) >> 18;	// 14 bits
	for (int i = 0; i < 32; i++, h = (h + 1) & (PROF_SIZE - 1)) {
		prof_ent *e = &prof_tab[h];
		if (e->count && e->pc == pc && e->op == op) { e->count++; return; }
		if (!e->count) { e->pc = pc; e->op = op; e->count = 1; return; }
	}
	prof_lost++;
}

static void prof_dump(void)
{
	if (!prof_tab) return;
	char name[64], buf[96];
	snprintf(name, sizeof name, "/var/log/macbox.prof.%u", ++prof_dumps);
	int fd = open(name, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0644);
	if (fd < 0) {
		// running as the user (--user, docs/accounts.md): /var/log is
		// root's; write it into the current folder (the user's home)
		snprintf(name, sizeof name, "macbox.prof.%u", prof_dumps);
		fd = open(name, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
	}
	if (fd < 0) return;
	int k = snprintf(buf, sizeof buf, "# pc op count (cumulative; rom base %08x, lost %u)\n",
		(unsigned)ROMBaseMac, prof_lost);
	write(fd, buf, k);
	for (uint32 i = 0; i < PROF_SIZE; i++)
		if (prof_tab[i].count) {
			k = snprintf(buf, sizeof buf, "%08x %04x %u\n", prof_tab[i].pc, prof_tab[i].op, prof_tab[i].count);
			write(fd, buf, k);
		}
	close(fd);
}

static void trace_dump(void)
{
	if (!trace_buf) return;
	int fd = open("/var/log/macbox.trace", O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0) return;
	char buf[256];
	uint32 n = trace_n < TRACE_MAX ? trace_n : TRACE_MAX;
	for (uint32 i = 0; i < n; i++) {
		trace_ent *t = &trace_buf[i];
		int k = snprintf(buf, sizeof buf, "%u %08x %04x sr %04x d0 %08x d1 %08x a0 %08x a1 %08x a7 %08x | %08x %08x %08x %08x %08x %08x %08x %08x\n",
			i, t->pc, t->op, t->sr, t->d0, t->d1, t->a0, t->a1, t->a7,
			t->st[0], t->st[1], t->st[2], t->st[3], t->st[4], t->st[5], t->st[6], t->st[7]);
		write(fd, buf, k);
	}
	close(fd);
}

static inline void diag_irq_seen(const greg_t *g);	// DIAGNOSTIC (diag/illegal-2f08)
static void sigirq_handler(int sig, siginfo_t *si, void *uc)
{
	diag_irq_seen(GREGS(uc));	// DIAGNOSTIC (diag/illegal-2f08)
	if (si->si_code == SI_TIMER && tick_signal)
		tick_signal_post(si->si_overrun);
	// The kernel may already have delivered this IRQ on a trap or IPL
	// drop before the pending Linux signal reached the Mac thread.
	if ((EmulatedSR & 0x0700) || !__atomic_load_n(&InterruptFlags, __ATOMIC_RELAXED))
		return;
	greg_t *g = GREGS(uc);
	// Only when running on the Mac stack (Mac code, or macbox code called
	// from an EMUL_OP, which runs on the Mac stack and returns with RTE
	// semantics intact). Never on the signal stack (e.g. inside the SIGUSR2
	// sampler): the interrupt stays pending for the next tick or, with the
	// kernel personality, for the next IPL drop or A-line trap.
	if ((uint32)g[R_A7] >= RAMSize)
		return;
	// Nor on the way back from a 68030 page fault (format $A/$B) or a
	// 68882 mid-instruction frame ($9): RTE continues the interrupted
	// instruction there and ignores a new PC, which would leave the frame
	// below on the Mac stack (buserr_frame.h). The kernel's virq declines
	// those frames too; the next tick, trap or IPL drop takes the IRQ.
	uint32 fv = ((ucontext_t *)uc)->__glibc_reserved1[mac_format_slot];
	if (!macbox_frame_redirectable(fv)) {
		if (++stat_irq_deferred == 1) {	// once, as evidence in the log
			char msg[] = "macbox: interrupt on a format $? frame left pending (68030 page fault or 68882 busy)\n";
			msg[31] = "0123456789ABCDEF"[(fv >> 12) & 15];
			write(2, msg, sizeof msg - 1);
		}
		return;
	}
	uint32 a7 = g[R_A7];
	a7 -= 2; WriteMacInt16(a7, 0x64);			// format 0, vector offset 0x64
	a7 -= 4; WriteMacInt32(a7, g[R_PC]);
	a7 -= 2; WriteMacInt16(a7, (g[R_PS] & 0xff) | EmulatedSR);
	g[R_A7] = a7;
	EmulatedSR |= 0x2100;						// supervisor, IPL 1
	stat_irq++;
	g[R_PC] = ReadMacInt32(0x64);
}


/*
 *  SIGILL: privileged instructions, A-line traps, EMUL_OP opcodes
 *  (instruction set follows Basilisk II's NetBSD native handler)
 */

// VEC: the vector offset macbox could not deliver. The "crash:" line is
// for macbox-crash-cause (docs/crash-handling.md "Crash messages").
static void dump_and_quit(greg_t *g, uint16 opcode, uint16 vec)
{
	fprintf(stderr, "macbox: unhandled SIGILL opcode %04x at pc %08x sr %04x emulsr %04x\n",
	        opcode, (unsigned)g[R_PC], (unsigned)g[R_PS], EmulatedSR);
	fprintf(stderr, "macbox: crash: kind=exception vector=%d opcode=%04x pc=%08x\n",
	        vec / 4, opcode, (unsigned)g[R_PC]);
	for (int i = 0; i < 8; i++)
		fprintf(stderr, "  d%d %08x   a%d %08x\n", i, (unsigned)g[R_D0 + i], i, (unsigned)g[R_A0 + i]);
	VideoQuitFullScreen();
	MacboxQuit(MACBOX_EXIT_EXCEPTION);
}

// Deliver Mac exception vector offset vec with a format 0 frame whose PC is
// frame_pc (the faulting instruction, or for TRAP the next one), as a real
// 68040 does, so Mac OS handles it (usually a system error) instead of
// macbox exiting. Quits if the vector or the stack is unusable.
static void mac_deliver(greg_t *g, uint16 vec, uint32 frame_pc, uint16 opcode)
{
	uint32 pc = frame_pc;
	uint32 handler = ReadMacInt32(vec);
	uint32 a7 = g[R_A0 + 7];
	extern uint32 pvsr_area_mac, pvsr_area_size;	// trampolines (pvsr_macbox.cpp)
	bool pc_ok = pc < RAMSize + ROMSize || pc - pvsr_area_mac < pvsr_area_size;
	if (!pc_ok || (handler & 1) || handler < 0x100 ||
	    handler >= RAMSize + ROMSize || a7 >= RAMSize || a7 < 0x100) {
		fprintf(stderr, "macbox: cannot deliver Mac exception vector %02x for opcode %04x at %08x "
		        "(handler %08x, a7 %08x)\n", vec, opcode, (unsigned)pc, (unsigned)handler, (unsigned)a7);
		dump_and_quit(g, opcode, vec);
		return;
	}
	static unsigned count, repeats;
	static uint32 last_pc;
	repeats = pc == last_pc ? repeats + 1 : 0;
	last_pc = pc;
	if (repeats >= 1000) {		// the Mac handler keeps returning here
		fprintf(stderr, "macbox: Mac exception handler did not get past %08x\n", (unsigned)pc);
		dump_and_quit(g, opcode, vec);
		return;
	}
	if (++count <= 20)
		fprintf(stderr, "macbox: opcode %04x at pc %08x -> Mac exception vector %02x (%08x)\n",
		        opcode, (unsigned)pc, vec, (unsigned)handler);
	a7 -= 2; WriteMacInt16(a7, vec);
	a7 -= 4; WriteMacInt32(a7, pc);
	a7 -= 2; WriteMacInt16(a7, (g[R_PS] & 0xff) | EmulatedSR);
	g[R_A0 + 7] = a7;
	EmulatedSR |= 0x2000;		// supervisor
	g[R_PC] = handler;
}

// An illegal, F-line or unemulated privileged instruction in Mac code. The
// kernel's si_code comes first: a privileged F-line instruction (CINV,
// CPUSH, PFLUSH, MOVES, ...) is a privilege violation on a real CPU too.
static void mac_exception(greg_t *g, uint16 opcode, int si_code)
{
	uint16 vec = si_code == ILL_PRVOPC ? 0x20 :		// privilege violation
	             (opcode & 0xf000) == 0xf000 ? 0x2c :	// line 1111
	             0x10;					// illegal instruction
	mac_deliver(g, vec, g[R_PC], opcode);
}

// TRAP #n from Mac code that the kernel did not take as a Mac exception
// (SIGILL path, or the personality could not deliver it). The signal comes
// with the PC already past the TRAP: deliver vector 32 + n with that PC.
static bool guest_trap(greg_t *g, int si_code)
{
	uint32 pc = g[R_PC];
	if (si_code != ILL_ILLTRP || pc < 2 || pc - 2 >= RAMSize + ROMSize)
		return false;
	uint16 op = ReadMacInt16(pc - 2);
	if ((op & 0xfff0) != 0x4e40)
		return false;
	static unsigned count;
	if (++count <= 20)
		fprintf(stderr, "macbox: TRAP #%d at %08x -> Mac exception vector %02x\n",
		        op & 15, (unsigned)(pc - 2), 0x80 + 4 * (op & 15));
	mac_deliver(g, 0x80 + 4 * (op & 15), pc, op);
	return true;
}
/*
 *  DIAGNOSTIC ONLY (branch diag/illegal-2f08, never merged into main).
 *
 *  On the Quadra 610, Speedometer 4.02's third CPU test after a launch dies
 *  with "opcode 2f08 at pc 003e8144 -> Mac exception vector 10": the CPU
 *  raised an illegal-instruction exception at a word the data side reads as
 *  a legal MOVE.L A0,-(SP). This code classifies such a fault and tries to
 *  heal it one step at a time before giving up (out/stale-icache/diag):
 *
 *  (a) illegal_diag records si_code, si_addr, the kernel's format/vector
 *      word, the PC, SR, A0-A7/D0-D7, Ticks, the 32 data-side words around
 *      the PC, the 16 watched words and macbox's and the kernel's counters
 *      that live in memory (interrupts, virq, tick, heartbeat, A-traps).
 *  (b) For a format 0 frame, one step per fault at that PC, each followed
 *      by a plain return so the CPU runs the instruction again:
 *        0  nothing (control: the bare signal round trip)
 *        A  cacheflush LINE INSN on pc&~15, 16 bytes   (CPUSHL IC)
 *        B  cacheflush LINE DATA, then LINE INSN        (CPUSHL DC, CPUSHL IC)
 *        C  FlushCodeCache(NULL, 0)                     (CPUSHA BC)
 *        D  mprotect the page R+X and back to R+W+X     (PFLUSH, ATC)
 *        E  deliver Mac vector $10 as before
 *      Step B invalidates the I line after the push: A has already refilled
 *      the I line from memory, so a push alone would leave it stale and the
 *      fault would only heal at C.
 *
 *      Nothing runs between a fault and its retry but this bookkeeping in
 *      static memory and, last, the step's own cacheflush or mprotect: no
 *      write(), no /proc, no clock_gettime, no snprintf (any kernel or
 *      libc code there could evict the stale I line or push the dirty D
 *      line by itself and credit the wrong step). The records are written
 *      out only at a safe point, where no retry is pending: the Mac's idle
 *      EmulOp, a SIGUSR2 sample, step E, or a fault that is delivered at
 *      once. The /proc counters and step D's mapping check (a cacheflush
 *      over all Mac RAM, which the kernel promotes to CPUSHA BC) run there
 *      too.
 *
 *      A fault at the same PC with the same registers (D0-D7, A0-A7, CCR,
 *      EmulatedSR), no new A-trap and less than 2 kernel heartbeats
 *      (16.6 ms each) after the previous one is the retry failing: the
 *      next step. A fault at the same PC after the Mac made progress, a
 *      fault elsewhere, the idle EmulOp or a sample that did not interrupt
 *      the PC itself ends the ladder: the last step healed it, and the
 *      record says how the ladder ended and what moved since that step.
 *      Each step line carries the counter deltas since the previous fault,
 *      and how many SIG_IRQ and SIGUSR2 handlers ran at the PC before a
 *      retry. There is no microsecond clock without a system call, so time
 *      is in heartbeats and Ticks.
 *
 *      Ladders at PCs in the watched page have their own budget of 8;
 *      other pages share another 8, all in the page of the first of them.
 *  (c) The SIGUSR2 sampler prints the 16 words at 0x3e8130 and which changed.
 *  (d) DiskPrime logs every read whose buffer overlaps 0x3e8000-0x3e8fff.
 *
 *  MACBOX_DIAG_PAGE=hex moves the watched page (tests). MACBOX_DIAG_TEST=1
 *  checks the ladder: each SIGUSR2 arms a test, and the Mac's next idle
 *  EmulOp, or SIGILL from Mac code with a format 0 frame (FSAVE, FRESTORE),
 *  returns through a stub that holds ILLEGAL ($4AFC) and then jumps back.
 *  The k-th injection replaces the ILLEGAL by a NOP at step k-1 (0, A, B,
 *  C, D, then again from 0), as a healing flush would. It also logs the
 *  first 20 disk reads. MACBOX_DIAG_TEST=2 puts the stub at the watched
 *  page + 0x800 in Mac RAM and never heals it: the ladder ends at E and
 *  Mac OS gets vector 4. MACBOX_DIAG_TEST=3 puts two ILLEGALs in the stub,
 *  each healed at step 0: the second fault ends the first ladder.
 */
static uint32 diag_page = 0x3e8000;		// watched page (MACBOX_DIAG_PAGE)
static uint32 diag_other_page = ~0u;		// page of the first ladder elsewhere
static unsigned diag_ladders_watched, diag_ladders_other;
static unsigned diag_faults, diag_noladder;
static uint16 diag_snap[16];			// watched words at the last sample
static bool diag_snap_valid;
static unsigned diag_disk_reads, diag_disk_hits;
static int diag_test;				// MACBOX_DIAG_TEST
static unsigned diag_injections;
static volatile bool diag_test_armed;
static uint16 diag_stub[2048] __attribute__((aligned(4096)));	// own page (step D)
static const char diag_step_name[] = "0ABCDE";

// Counters that live in memory: read at each fault without a system call.
enum { DC_IRQ, DC_KIRQ, DC_VIRQ, DC_FALLBACK, DC_TFRAME, DC_TCOUNTED, DC_TSIGNAL,
       DC_HEARTBEAT, DC_TICKS, DC_ATRAPS, DC_N };
static const char *const diag_ctr_name[DC_N] = {
	"irq", "kirq", "virq", "fallback", "tframe", "tcounted", "tsignal", "heartbeat", "Ticks", "atraps" };

static void diag_ctrs(uint32 *c)
{
	c[DC_IRQ] = stat_irq;
	c[DC_KIRQ] = macbox_vcpu.n_irq;
	c[DC_VIRQ] = __atomic_load_n(&macbox_virq.n_virq, __ATOMIC_RELAXED);
	c[DC_FALLBACK] = __atomic_load_n(&macbox_virq.n_fallback, __ATOMIC_RELAXED);
	c[DC_TFRAME] = __atomic_load_n(&macbox_tick.n_frame, __ATOMIC_RELAXED);
	c[DC_TCOUNTED] = __atomic_load_n(&macbox_tick.n_counted, __ATOMIC_RELAXED);
	c[DC_TSIGNAL] = __atomic_load_n(&macbox_tick.n_signal, __ATOMIC_RELAXED);
	c[DC_HEARTBEAT] = tick_heartbeat;
	c[DC_TICKS] = ReadMacInt32(0x16a);
	c[DC_ATRAPS] = stat_atrap + macbox_vcpu.n_aline;
}

static uint32 diag_regsum(const greg_t *g)
{
	uint32 s = (g[R_PS] & 0xff) ^ ((uint32)EmulatedSR << 8);
	for (int i = R_D0; i <= R_A7; i++)
		s = ((s << 5) | (s >> 27)) ^ (uint32)g[i];
	return s;
}

struct diag_steprec {
	int step;			// 0 .. 5 (E)
	int si_code;
	uint16 fv, dataword;
	uint32 regsum;
	uint32 ctr[DC_N];		// at the fault that took this step
	unsigned irq_at_pc, samples_at_pc;	// handlers at the PC before this fault
	unsigned fault_no;
	long r[3];			// the step's system call results
};
struct diag_ladder_t {
	bool active, written, step_d;
	unsigned num, fault_no;
	uint32 pc, fault_addr, sr, emulsr, regs[16];
	int si_code;
	uint16 fv, opcode, changed;
	bool snap_valid;
	uint16 words[32], watched[16];
	int nsteps;
	diag_steprec steps[6];
	unsigned irq_at_pc, samples_at_pc;	// SIG_IRQ / SIGUSR2 at pc, running totals
	bool test_healed;
	// how it ended
	const char *end_reason;
	uint32 end_pc;
	uint32 end_ctr[DC_N];
	bool end_same_regs;
};
#define DIAG_LADDERS 16
static diag_ladder_t diag_lad[DIAG_LADDERS];
static unsigned diag_nlad;
static diag_ladder_t *diag_cur;			// the active ladder, or NULL

static void diag_init(void)
{
	if (const char *p = getenv("MACBOX_DIAG_PAGE"))
		diag_page = strtoul(p, NULL, 16) & ~4095u;
	if (const char *t = getenv("MACBOX_DIAG_TEST"))
		diag_test = atoi(t);
	char buf[160];
	int n = snprintf(buf, sizeof buf, "macbox: DIAGNOSTIC build (diag/illegal-2f08, syscall-free ladder): watch %08x, test %d\n",
	                 (unsigned)diag_page, diag_test);
	write(2, buf, n);
}

static uint16 diag_word(uint32 a)
{
	if (a - (uint32)(uintptr_t)diag_stub < sizeof diag_stub)	// MACBOX_DIAG_TEST
		return diag_stub[(a - (uint32)(uintptr_t)diag_stub) / 2];
	return a < RAMSize + ROMSize - 1 ? ReadMacInt16(a) : 0xdead;
}

// Lines that start with one of keys, from a /proc file, joined with " | ".
static int diag_proc(const char *path, const char *const *keys, char *out, int size)
{
	static char raw[4096];
	int n = 0;
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return snprintf(out, size, "%s: open failed", path);
	int len = read(fd, raw, sizeof raw - 1);
	close(fd);
	if (len < 0) len = 0;
	raw[len] = 0;
	for (char *l = raw; *l && n < size - 1; ) {
		char *e = strchr(l, '\n');
		if (e) *e = 0;
		for (int k = 0; keys[k]; k++)
			if (!strncmp(l, keys[k], strlen(keys[k]))) {
				n += snprintf(out + n, size - n, "%s%s", n ? " | " : "", l);
				break;
			}
		if (!e) break;
		l = e + 1;
	}
	if (n >= size) n = size - 1;
	return n;
}

static void diag_counters(const char *tag)
{
	static const char *const status_keys[] = { "MacBox", NULL };
	static const char *const atc_keys[] = { "kflush", NULL };
	char a[1024], b[512], buf[1800];
	diag_proc("/proc/thread-self/status", status_keys, a, sizeof a);
	diag_proc("/proc/m68k_atc", atc_keys, b, sizeof b);
	int n = snprintf(buf, sizeof buf, "  diag %s counters: %s | %s | vcpu aline %u emulop %u declined %u"
	                 " | atrap %u emulop %u priv %u irq %u\n", tag, a, b,
	                 (unsigned)macbox_vcpu.n_aline, (unsigned)macbox_vcpu.n_emulop, (unsigned)macbox_vcpu.n_slow,
	                 stat_atrap, stat_emulop, stat_priv, stat_irq);
	if (n >= (int)sizeof buf) n = sizeof buf - 1;
	write(2, buf, n);
}

static void diag_watched(uint16 *w)
{
	uint32 at = diag_page + 0x130;
	for (int i = 0; i < 16; i++)
		w[i] = at + 2 * i + 1 < RAMSize ? ReadMacInt16(at + 2 * i) : 0xdead;
}

static uint16 diag_changed(const uint16 *w)
{
	uint16 changed = 0;
	for (int i = 0; i < 16; i++)
		if (diag_snap_valid && w[i] != diag_snap[i]) changed |= 0x8000 >> i;
	return changed;
}

static int diag_fmt_bytes(char *buf, int size, const char *tag, const uint16 *w, uint16 changed, bool valid)
{
	int n = snprintf(buf, size, "  diag bytes %s %08x:", tag, (unsigned)(diag_page + 0x130));
	for (int i = 0; i < 16; i++)
		n += snprintf(buf + n, size - n, " %04x", w[i]);
	n += snprintf(buf + n, size - n, " changed %s%04x", valid ? "" : "(first) ", changed);
	return n;
}

// (c) The 16 words at diag_page + 0x130, and which changed since the last sample.
static void diag_bytes_sample(void)
{
	if (diag_page + 0x130 + 32 > RAMSize) return;
	char buf[256];
	uint16 w[16];
	diag_watched(w);
	int n = diag_fmt_bytes(buf, sizeof buf, "sample", w, diag_changed(w), diag_snap_valid);
	n += snprintf(buf + n, sizeof buf - n, " ticks %u t %llu ms\n", (unsigned)ReadMacInt32(0x16a),
	              (unsigned long long)(mono_ns() / 1000000));
	write(2, buf, n);
	memcpy(diag_snap, w, sizeof w);
	diag_snap_valid = true;
}

static int diag_fmt_deltas(char *buf, int size, const uint32 *now, const uint32 *then)
{
	int n = 0;
	for (int i = 0; i < DC_N; i++)
		n += snprintf(buf + n, size - n, "%s%s +%u", i ? " " : "", diag_ctr_name[i], (unsigned)(now[i] - then[i]));
	return n;
}

static long diag_cacheflush(uint32 addr, int scope, int cache, uint32 len)
{
	register long d0 asm("d0") = __NR_cacheflush;
	register unsigned long d1 asm("d1") = addr;
	register long d2 asm("d2") = scope;
	register long d3 asm("d3") = cache;
	register unsigned long d4 asm("d4") = len;
	asm volatile("trap #0" : "+d"(d0) : "d"(d1), "d"(d2), "d"(d3), "d"(d4) : "cc", "memory");
	return d0;
}

static long diag_mprotect(uint32 addr, uint32 len, int prot)
{
	register long d0 asm("d0") = __NR_mprotect;
	register unsigned long d1 asm("d1") = addr;
	register long d2 asm("d2") = len;
	register long d3 asm("d3") = prot;
	asm volatile("trap #0" : "+d"(d0) : "d"(d1), "d"(d2), "d"(d3) : "cc", "memory");
	return d0;
}

static const char *diag_step_text(int step)
{
	return step == 0 ? "retry without a flush" :
	       step == 1 ? "cacheflush line insn (CPUSHL IC)" :
	       step == 2 ? "cacheflush line data then insn (CPUSHL DC, IC)" :
	       step == 3 ? "FlushCodeCache(NULL, 0) (CPUSHA BC)" :
	       step == 4 ? "mprotect r-x then rwx (PFLUSH only; the mapping check runs when the ladder is written)" :
	                   "delivering Mac vector as before";
}

// End the active ladder (memory only: it is written at the next safe point).
static void diag_end(const char *reason, uint32 pc, const uint32 *c, bool same_regs)
{
	diag_ladder_t *L = diag_cur;
	if (!L) return;
	L->active = false;
	L->end_reason = reason;
	L->end_pc = pc;
	memcpy(L->end_ctr, c, sizeof L->end_ctr);
	L->end_same_regs = same_regs;
	diag_cur = NULL;
}

// Write a finished ladder. Only at a safe point: no retry is pending.
static void diag_write_ladder(diag_ladder_t *L)
{
	char buf[640];
	int n;
	L->written = true;
	n = snprintf(buf, sizeof buf,
	             "macbox: illegal_diag #%u (ladder %u): si_code %d si_addr %08x fv %04x (format %x vector offset %03x)"
	             " pc %08x sr %04x emulsr %04x a7 %08x ticks %u heartbeat %u opcode %04x cacr n/a (supervisor only)\n",
	             L->fault_no, L->num, L->si_code, (unsigned)L->fault_addr, L->fv, (unsigned)(L->fv >> 12) & 15,
	             (unsigned)L->fv & 0xfff, (unsigned)L->pc, (unsigned)L->sr, (unsigned)L->emulsr,
	             (unsigned)L->regs[R_A7], (unsigned)L->steps[0].ctr[DC_TICKS],
	             (unsigned)L->steps[0].ctr[DC_HEARTBEAT], L->opcode);
	write(2, buf, n);
	n = snprintf(buf, sizeof buf, "  diag regs:");
	for (int i = 0; i < 16; i++)
		n += snprintf(buf + n, sizeof buf - n, " %c%d %08x", i < 8 ? 'd' : 'a', i & 7, (unsigned)L->regs[i]);
	buf[n++] = '\n';
	write(2, buf, n);
	for (int row = 0; row < 2; row++) {
		uint32 at = L->pc - 32 + 32 * row;
		n = snprintf(buf, sizeof buf, "  diag words %08x:", (unsigned)at);
		for (int i = 0; i < 16; i++)
			n += snprintf(buf + n, sizeof buf - n, "%s%04x", at + 2 * i == L->pc ? " >" : " ", L->words[16 * row + i]);
		buf[n++] = '\n';
		write(2, buf, n);
	}
	n = diag_fmt_bytes(buf, sizeof buf, "at fault", L->watched, L->changed, L->snap_valid);
	buf[n++] = '\n';
	write(2, buf, n);
	n = snprintf(buf, sizeof buf, "  diag at fault memory counters:");
	for (int i = 0; i < DC_N; i++)
		n += snprintf(buf + n, sizeof buf - n, " %s %u", diag_ctr_name[i], (unsigned)L->steps[0].ctr[i]);
	buf[n++] = '\n';
	write(2, buf, n);
	for (int k = 0; k < L->nsteps; k++) {
		diag_steprec &s = L->steps[k];
		n = snprintf(buf, sizeof buf, "macbox: diag step %c at pc %08x (ladder %u, fault %u, si_code %d fv %04x,"
		             " data word %04x): %s, results %ld %ld %ld", diag_step_name[s.step], (unsigned)L->pc,
		             L->num, s.fault_no, s.si_code, s.fv, s.dataword, diag_step_text(s.step), s.r[0], s.r[1], s.r[2]);
		if (k) {
			n += snprintf(buf + n, sizeof buf - n, "; since step %c: ", diag_step_name[L->steps[k - 1].step]);
			n += diag_fmt_deltas(buf + n, sizeof buf - n, s.ctr, L->steps[k - 1].ctr);
			n += snprintf(buf + n, sizeof buf - n, " sigirq-at-pc +%u sample-at-pc +%u regs %s",
			              s.irq_at_pc - L->steps[k - 1].irq_at_pc, s.samples_at_pc - L->steps[k - 1].samples_at_pc,
			              s.regsum == L->steps[k - 1].regsum ? "same" : "CHANGED");
		}
		if (n > (int)sizeof buf - 2) n = sizeof buf - 2;
		buf[n++] = '\n';
		write(2, buf, n);
	}
	diag_steprec &last = L->steps[L->nsteps - 1];
	if (last.step >= 5)
		n = snprintf(buf, sizeof buf, "macbox: diag ladder %u at pc %08x: no step healed it; vector delivered",
		             L->num, (unsigned)L->pc);
	else {
		n = snprintf(buf, sizeof buf, "macbox: diag ladder %u at pc %08x: step %c healed it (ended by %s at %08x%s)"
		             "; since step %c: ", L->num, (unsigned)L->pc, diag_step_name[last.step], L->end_reason,
		             (unsigned)L->end_pc, L->end_same_regs ? ", same registers" : "", diag_step_name[last.step]);
		n += diag_fmt_deltas(buf + n, sizeof buf - n, L->end_ctr, last.ctr);
		n += snprintf(buf + n, sizeof buf - n, " sigirq-at-pc +%u sample-at-pc +%u%s",
		              L->irq_at_pc - last.irq_at_pc, L->samples_at_pc - last.samples_at_pc,
		              L->irq_at_pc != last.irq_at_pc || L->samples_at_pc != last.samples_at_pc ?
		              " (a handler ran at the pc before the retry: the heal is not clean)" : "");
		if (L->test_healed)
			n += snprintf(buf + n, sizeof buf - n, " [test: ILLEGAL was replaced by NOP at this step]");
	}
	n += snprintf(buf + n, sizeof buf - n, "; written t %llu ms\n", (unsigned long long)(mono_ns() / 1000000));
	if (n > (int)sizeof buf) n = sizeof buf;
	write(2, buf, n);
	if (L->step_d && !macbox_tt_size) {
		// Mac RAM must be one mapping again, or FlushCodeCache's ranged
		// cacheflush calls fail (EINVAL). The kernel promotes this to
		// CPUSHA BC (len >= 10 pages), so it runs here, after the retry.
		long r = diag_cacheflush(0, FLUSH_SCOPE_PAGE, FLUSH_CACHE_BOTH, RAMSize);
		n = snprintf(buf, sizeof buf, "  diag ladder %u step D mapping check: cacheflush over Mac RAM = %ld\n", L->num, r);
		write(2, buf, n);
	}
	diag_counters("ladder end");
}

// A safe point: write every ladder that has ended.
static void diag_flush_out(void)
{
	for (unsigned i = 0; i < diag_nlad; i++)
		if (!diag_lad[i].active && !diag_lad[i].written)
			diag_write_ladder(&diag_lad[i]);
}

// A fault delivered at once (no ladder): written now, there is no retry.
static void diag_write_noladder(greg_t *g, siginfo_t *si, uint32 fv, uint16 opcode, const char *why)
{
	diag_flush_out();
	if (++diag_noladder > 40) return;
	uint32 pc = g[R_PC];
	char buf[512];
	int n = snprintf(buf, sizeof buf,
	                 "macbox: illegal_diag #%u: no ladder (%s): si_code %d si_addr %08x fv %04x (format %x vector offset %03x)"
	                 " pc %08x sr %04x emulsr %04x a7 %08x ticks %u t %llu ms opcode %04x\n",
	                 diag_faults, why, si->si_code, (unsigned)(uintptr_t)si->si_addr, (unsigned)fv & 0xffff,
	                 (unsigned)(fv >> 12) & 15, (unsigned)fv & 0xfff, (unsigned)pc, (unsigned)g[R_PS],
	                 EmulatedSR, (unsigned)g[R_A7], (unsigned)ReadMacInt32(0x16a),
	                 (unsigned long long)(mono_ns() / 1000000), opcode);
	write(2, buf, n);
	for (int row = 0; row < 2; row++) {
		uint32 at = pc - 32 + 32 * row;
		n = snprintf(buf, sizeof buf, "  diag words %08x:", (unsigned)at);
		for (int i = 0; i < 16; i++)
			n += snprintf(buf + n, sizeof buf - n, "%s%04x", at + 2 * i == pc ? " >" : " ", diag_word(at + 2 * i));
		buf[n++] = '\n';
		write(2, buf, n);
	}
	diag_counters("no-ladder fault");
}

// (a) and (b). Returns true when the handler should return without
// delivering anything, so that the instruction runs again. Until the
// step's flush, which comes last, this touches only static memory.
static bool illegal_diag(greg_t *g, siginfo_t *si, ucontext_t *uc, uint16 opcode)
{
	uint32 pc = g[R_PC];
	uint32 fv = uc->__glibc_reserved1[mac_format_slot];
	uint32 c[DC_N];
	diag_ctrs(c);
	uint32 rs = diag_regsum(g);
	diag_faults++;
	diag_ladder_t *L = diag_cur;
	if (L) {
		diag_steprec &last = L->steps[L->nsteps - 1];
		bool same_regs = rs == last.regsum;
		if (pc == L->pc && same_regs && c[DC_ATRAPS] == last.ctr[DC_ATRAPS] &&
		    c[DC_HEARTBEAT] - last.ctr[DC_HEARTBEAT] < 2 && L->nsteps < 6)
			goto step;		// the retry failed: the next step
		diag_end(pc == L->pc ? "a fault at the same pc after progress" : "a fault at another pc", pc, c, same_regs);
	}
	{
		uint32 page = pc & ~4095u;
		bool watched = page == diag_page;
		const char *why = NULL;
		if (((fv >> 12) & 15) != 0)
			why = "not format 0";
		else if (diag_nlad >= DIAG_LADDERS)
			why = "no ladder records left";
		else if (watched ? diag_ladders_watched >= 8 : diag_ladders_other >= 8)
			why = "8 ladders used";
		else if (!watched && diag_other_page != ~0u && page != diag_other_page)
			why = "another page than the first ladder outside the watched page";
		if (why) {
			diag_write_noladder(g, si, fv, opcode, why);
			return false;
		}
		if (watched) diag_ladders_watched++;
		else { diag_ladders_other++; diag_other_page = page; }
		L = &diag_lad[diag_nlad++];
		memset(L, 0, sizeof *L);
		L->active = true;
		L->num = diag_nlad;
		L->fault_no = diag_faults;
		L->pc = pc;
		L->fault_addr = (uint32)(uintptr_t)si->si_addr;
		L->si_code = si->si_code;
		L->fv = fv;
		L->opcode = opcode;
		L->sr = g[R_PS];
		L->emulsr = EmulatedSR;
		for (int i = 0; i < 16; i++) L->regs[i] = g[i];
		for (int i = 0; i < 32; i++) L->words[i] = diag_word(pc - 32 + 2 * i);
		diag_watched(L->watched);
		L->changed = diag_changed(L->watched);
		L->snap_valid = diag_snap_valid;
		diag_cur = L;
	}
step:
	diag_steprec &s = L->steps[L->nsteps];
	s.step = L->nsteps++;
	s.si_code = si->si_code;
	s.fv = fv;
	s.dataword = diag_word(pc);
	s.regsum = rs;
	memcpy(s.ctr, c, sizeof s.ctr);
	s.irq_at_pc = L->irq_at_pc;
	s.samples_at_pc = L->samples_at_pc;
	s.fault_no = diag_faults;
	if (s.step >= 5) {		// E: deliver; a safe point (no retry follows)
		diag_end("step E", pc, c, true);
		diag_flush_out();
		return false;
	}
	// MACBOX_DIAG_TEST: the k-th injection heals at step (k-1) % 5.
	if (diag_test == 1 && pc == (uint32)(uintptr_t)diag_stub &&
	    s.step == (int)((diag_injections - 1) % 5)) {
		diag_stub[0] = 0x4e71;
		FlushCodeCache(diag_stub, 8);
		L->test_healed = true;
	}
	if (diag_test == 3 && pc - (uint32)(uintptr_t)diag_stub < 4 && s.step == 0) {
		diag_stub[(pc - (uint32)(uintptr_t)diag_stub) / 2] = 0x4e71;
		FlushCodeCache(diag_stub, 12);
		L->test_healed = true;
	}
	uint32 line = pc & ~15u, page = pc & ~4095u;
	// The step's flush comes last: nothing but its result store follows.
	switch (s.step) {
	case 1: s.r[0] = diag_cacheflush(line, FLUSH_SCOPE_LINE, FLUSH_CACHE_INSN, 16); break;
	case 2: s.r[0] = diag_cacheflush(line, FLUSH_SCOPE_LINE, FLUSH_CACHE_DATA, 16);
	        s.r[1] = diag_cacheflush(line, FLUSH_SCOPE_LINE, FLUSH_CACHE_INSN, 16); break;
	case 3: FlushCodeCache(NULL, 0); break;
	case 4: L->step_d = true;
	        // MACBOX_DIAG_TEST: the stub is not in Mac RAM; do the same to
	        // the watched Mac page first, so the test covers Mac RAM's mapping
	        if (diag_test && page == (uint32)(uintptr_t)diag_stub) {
	        	s.r[2] = diag_mprotect(diag_page, 4096, PROT_READ | PROT_EXEC);
	        	s.r[2] |= diag_mprotect(diag_page, 4096, PROT_READ | PROT_WRITE | PROT_EXEC);
	        }
	        s.r[0] = diag_mprotect(page, 4096, PROT_READ | PROT_EXEC);
	        s.r[1] = diag_mprotect(page, 4096, PROT_READ | PROT_WRITE | PROT_EXEC);
	        break;
	}
	return true;
}

// From sigirq_handler: a SIG_IRQ that arrived at the ladder's PC before
// its retry ran (pending while the SIGILL handler ran).
static inline void diag_irq_seen(const greg_t *g)
{
	if (diag_cur && (uint32)g[R_PC] == diag_cur->pc)
		diag_cur->irq_at_pc++;
}

// From the Mac's idle EmulOp at depth 0: the Mac has made progress.
static void diag_idle(void)
{
	if (diag_cur) {
		uint32 c[DC_N];
		diag_ctrs(c);
		diag_end("the idle EmulOp", 0, c, false);
	}
	diag_flush_out();
}

// (c), in the SIGUSR2 sampler, and the MACBOX_DIAG_TEST injection.
static void diag_sample(greg_t *g)
{
	if (diag_cur) {
		diag_steprec &last = diag_cur->steps[diag_cur->nsteps - 1];
		if ((uint32)g[R_PC] == diag_cur->pc && diag_regsum(g) == last.regsum) {
			// before the retry: write nothing, it would disturb the caches
			diag_cur->samples_at_pc++;
			return;
		}
		uint32 c[DC_N];
		diag_ctrs(c);
		diag_end("a SIGUSR2 sample elsewhere", g[R_PC], c, false);
	}
	diag_flush_out();
	diag_bytes_sample();
	char buf[256];
	int n = snprintf(buf, sizeof buf, "  diag state: faults %u ladders %u (watched %u, other %u in %08x) no-ladder %u,"
	                 " disk reads %u overlapping %08x %u, injections %u\n", diag_faults, diag_nlad,
	                 diag_ladders_watched, diag_ladders_other, (unsigned)diag_other_page, diag_noladder,
	                 diag_disk_reads, (unsigned)diag_page, diag_disk_hits, diag_injections);
	write(2, buf, n);
	diag_counters("sample");
	if (diag_test && !diag_test_armed) {
		diag_test_armed = true;
		write(2, "macbox: diag test: armed for the next SIGILL from Mac code\n", 59);
	}
}

// MACBOX_DIAG_TEST: the stub holds ILLEGAL, then JMP back to ret.
static uint32 diag_stub_setup(uint32 ret, const char *how)
{
	diag_test_armed = false;
	diag_injections++;
	// MACBOX_DIAG_TEST=2: a stub in Mac RAM (diag_page + 0x800) that never
	// heals, so the ladder reaches step E and Mac OS gets vector 4, as on
	// the Quadra (a system error: the last test of a QEMU run)
	uint16 *stub = diag_test == 2 ? (uint16 *)(uintptr_t)(diag_page + 0x800) : diag_stub;
	// MACBOX_DIAG_TEST=3: two ILLEGALs, each healed at step 0, so the
	// second ends the first ladder as "a fault at another pc" while its
	// record is still unwritten
	int k = 0;
	stub[k++] = 0x4afc;			// ILLEGAL
	if (diag_test == 3) stub[k++] = 0x4afc;
	stub[k++] = 0x4ef9;			// JMP (ret).L
	stub[k++] = ret >> 16;
	stub[k++] = ret;
	FlushCodeCache(stub, 2 * k);
	char buf[160];
	int n = snprintf(buf, sizeof buf, "macbox: diag test: injection %u (%s): return to %08x via stub %08x, heals at step %c\n",
	                 diag_injections, how, (unsigned)ret, (unsigned)(uintptr_t)stub,
	                 diag_test == 2 ? 'E' : diag_test == 3 ? '0' : diag_step_name[(diag_injections - 1) % 5]);
	write(2, buf, n);
	return (uint32)(uintptr_t)stub;
}

// From sigill_handler: Mac code that took a SIGILL (FSAVE, FRESTORE, ...)
// runs the stub first; the JMP returns it to the same instruction.
static bool diag_test_inject(greg_t *g, ucontext_t *uc)
{
	uint32 pc = g[R_PC];
	uint32 fv = uc->__glibc_reserved1[mac_format_slot];
	if (pc < 0x100 || pc >= RAMSize + ROMSize || ((fv >> 12) & 15) != 0)
		return false;
	g[R_PC] = diag_stub_setup(pc, "sigill");
	return true;
}

// From the Mac's idle EmulOp at depth 0: EmulOpTrampoline returns through
// the stub (the saved PC at r + 66, as in opendoc_macbox.cpp).
static void diag_idle_inject(M68kRegisters *r)
{
	diag_idle();			// the Mac made progress: end a ladder, write it
	if (!diag_test_armed || diag_cur) return;
	uint32 pc_addr = (uint32)r + 66;
	WriteMacInt32(pc_addr, diag_stub_setup(ReadMacInt32(pc_addr), "idle"));
}

// (d), from DiskPrime after a successful read (disk.cpp).
void macbox_diag_disk_read(uint32 mac_buf, uint32 length, uint64 position)
{
	diag_disk_reads++;
	bool hit = mac_buf < diag_page + 4096 && mac_buf + length > diag_page;
	if (hit) diag_disk_hits++;
	// MACBOX_DIAG_TEST: also the first 20 reads anywhere, to pick a test page
	if (!(hit ? diag_disk_hits <= 400 : diag_test && diag_disk_reads <= 20))
		return;
	char buf[200];
	int n = snprintf(buf, sizeof buf, "macbox: diag disk read%s: buffer %08x length %x position %llx ticks %u t %llu ms"
	                 " (read %u)\n", hit ? "" : " (test, outside the page)", (unsigned)mac_buf, (unsigned)length, (unsigned long long)position,
	                 (unsigned)ReadMacInt32(0x16a), (unsigned long long)(mono_ns() / 1000000), diag_disk_reads);
	write(2, buf, n);
}

static void sigill_handler(int sig, siginfo_t *si, void *uc)
{
	greg_t *g = GREGS(uc);
	if (guest_trap(g, si->si_code))	// must not decode the next instruction
		return;
	if (diag_test_armed && diag_test_inject(g, (ucontext_t *)uc))	// DIAGNOSTIC
		return;
	uint16 *pc = (uint16 *)g[R_PC];
	uint16 opcode = *pc;
	{
		uint32 i = ring_pos++ % TRAP_RING;
		ring_pc[i] = (uint32)pc;
		ring_op[i] = opcode;
	}
	if (prof_tab)
		prof_hit((uint32)pc, opcode);
	if (!(EmulatedSR & 0x0700))
		stat_ipl0++;
	if (trace_buf && (opcode & 0xff00) != 0xf400 && trace_n < TRACE_MAX) {
		trace_ent *t = &trace_buf[trace_n++];
		t->pc = (uint32)pc; t->op = opcode; t->sr = (g[R_PS] & 0xff) | EmulatedSR;
		t->d0 = g[R_D0]; t->d1 = g[R_D0 + 1]; t->a0 = g[R_A0]; t->a1 = g[R_A0 + 1]; t->a7 = g[R_A7];
		if (t->a7 < RAMSize - 64)
			for (int k = 0; k < 8; k++) t->st[k] = ReadMacInt32(t->a7 + 4 * k);
	}

#define INC_PC(n) g[R_PC] += (n)
#define GET_SR ((g[R_PS] & 0xff) | EmulatedSR)
#define STORE_SR(v) do { \
		g[R_PS] = (g[R_PS] & ~0xff) | ((v) & 0xff); \
		EmulatedSR = (v) & 0xe700; \
		if (((v) & 0x0700) == 0 && InterruptFlags) \
			TriggerInterrupt(); \
	} while (0)
#define DREG(n) g[R_D0 + (n)]
#define AREG(n) g[R_A0 + (n)]

	if ((opcode & 0xf000) == 0xa000 && usr2_armed) {
		usr2_armed = false;
		if (usr2_opcode == USR2_HANG7 || usr2_opcode == USR2_HANG0) {
			fprintf(stderr, "macbox: trap %04x at %08x: Mac hangs (endless loop at IPL %d)\n",
			        opcode, (unsigned)pc, usr2_opcode == USR2_HANG7 ? 7 : 0);
			EmulatedSR = usr2_opcode == USR2_HANG7 ? 0x2700 : 0x2000;
			g[R_PC] = (uint32)hang_loop;
		} else if (usr2_opcode == USR2_FATAL) {
			fprintf(stderr, "macbox: trap %04x at %08x: bogus EMUL_OP (test)\n", opcode, (unsigned)pc);
			M68kRegisters r;
			memset(&r, 0, sizeof r);
			EmulOp(M68K_EMUL_OP_MAX, &r);
		} else {
			fprintf(stderr, "macbox: trap %04x at %08x taken as opcode %04x\n", opcode, (unsigned)pc, usr2_opcode);
			mac_exception(g, usr2_opcode, ILL_ILLOPC);
		}
		usr2_opcode = 0;
	} else if ((opcode & 0xf000) == 0xa000) {
		stat_atrap++;
		// A-line trap: build the exception frame the Mac dispatcher expects
		uint32 a7 = AREG(7);
		a7 -= 2; WriteMacInt16(a7, 0x28);
		a7 -= 4; WriteMacInt32(a7, (uint32)pc);
		a7 -= 2; WriteMacInt16(a7, GET_SR);
		AREG(7) = a7;
		g[R_PC] = ReadMacInt32(0x28);

	} else if ((opcode & 0xff00) == 0x7100) {
		stat_emulop++;
		// EMUL_OP: push PC, SR, a7..a0, d7..d0 and run EmulOpTrampoline
		uint32 a7 = AREG(7);
		a7 -= 4; WriteMacInt32(a7, (uint32)pc);
		a7 -= 2; WriteMacInt16(a7, g[R_PS] & 0xffff);
		for (int i = 7; i >= 0; i--) { a7 -= 4; WriteMacInt32(a7, AREG(i)); }
		for (int i = 7; i >= 0; i--) { a7 -= 4; WriteMacInt32(a7, DREG(i)); }
		AREG(7) = a7;
		g[R_PC] = (uint32)EmulOpTrampoline;

	} else if (opcode == 0x4afc && break_enabled) {
		fprintf(stderr, "macbox: BREAK at %08x\n", (unsigned)pc);
		for (int i = 0; i < 8; i++)
			fprintf(stderr, "  d%d %08x   a%d %08x\n", i, (unsigned)g[R_D0 + i], i, (unsigned)g[R_A0 + i]);
		for (int i = 0; i < 48; i++)
			fprintf(stderr, "%s%08x", i % 8 ? " " : "\n   ", (unsigned)ReadMacInt32(g[R_A7] + 4 * i));
		fprintf(stderr, "\n");
		trace_dump();
		_exit(MACBOX_EXIT_BREAK);
	} else switch (stat_priv++, opcode) {

		case 0x40e7:	// move sr,-(sp)
			AREG(7) -= 2;
			WriteMacInt16(AREG(7), GET_SR);
			INC_PC(2);
			break;

		case 0x46df: {	// move (sp)+,sr
			uint16 sr = ReadMacInt16(AREG(7));
			STORE_SR(sr);
			AREG(7) += 2;
			INC_PC(2);
			break;
		}

		case 0x007c: {	// ori #xxxx,sr (cannot lower the mask)
			uint16 sr = GET_SR | pc[1];
			g[R_PS] = (g[R_PS] & ~0xff) | (sr & 0xff);
			EmulatedSR = sr & 0xe700;
			INC_PC(4);
			break;
		}

		case 0x027c: {	// andi #xxxx,sr
			uint16 sr = GET_SR & pc[1];
			STORE_SR(sr);
			INC_PC(4);
			break;
		}

		case 0x0a7c: {	// eori #xxxx,sr
			uint16 sr = GET_SR ^ pc[1];
			STORE_SR(sr);
			INC_PC(4);
			break;
		}

		case 0x46fc:	// move #xxxx,sr
			STORE_SR(pc[1]);
			INC_PC(4);
			break;

		case 0x46ef: {	// move (d16,sp),sr
			uint16 sr = ReadMacInt16(AREG(7) + (int32)(int16)pc[1]);
			STORE_SR(sr);
			INC_PC(4);
			break;
		}

		case 0x46d8:	// move (a0)+,sr
		case 0x46d9: {	// move (a1)+,sr
			uint16 sr = ReadMacInt16(AREG(opcode & 7));
			STORE_SR(sr);
			AREG(opcode & 7) += 2;
			INC_PC(2);
			break;
		}

		case 0x46d0: case 0x46d1: case 0x46d2: case 0x46d3:
		case 0x46d4: case 0x46d5: case 0x46d6: {	// move (an),sr
			uint16 sr = ReadMacInt16(AREG(opcode & 7));
			STORE_SR(sr);
			INC_PC(2);
			break;
		}

		case 0x40f8:	// move sr,xxxx.w
			WriteMacInt16((int32)(int16)pc[1], GET_SR);
			INC_PC(4);
			break;

		case 0x40d0: case 0x40d1: case 0x40d2: case 0x40d3:
		case 0x40d4: case 0x40d5: case 0x40d6: case 0x40d7:	// move sr,(an)
			WriteMacInt16(AREG(opcode & 7), GET_SR);
			INC_PC(2);
			break;

		case 0x40c0: case 0x40c1: case 0x40c2: case 0x40c3:
		case 0x40c4: case 0x40c5: case 0x40c6: case 0x40c7:	// move sr,dn
			DREG(opcode & 7) = (DREG(opcode & 7) & 0xffff0000) | GET_SR;
			INC_PC(2);
			break;

		case 0x46c0: case 0x46c1: case 0x46c2: case 0x46c3:
		case 0x46c4: case 0x46c5: case 0x46c6: case 0x46c7: {	// move dn,sr
			uint16 sr = DREG(opcode & 7);
			STORE_SR(sr);
			INC_PC(2);
			break;
		}

		case 0xf327:	// fsave -(sp): pretend the FPU is idle (4-byte idle frame;
			AREG(7) -= 4;	// we also emulate the matching frestore, so the
			WriteMacInt32(AREG(7), 0x41000000);	// format only has to agree with itself)
			INC_PC(2);
			break;

		case 0xf35f:	// frestore (sp)+
			AREG(7) += 4;
			INC_PC(2);
			break;

		case 0x4e73: {	// rte
			uint32 a7 = AREG(7);
			uint16 sr = ReadMacInt16(a7); a7 += 2;
			g[R_PS] = (g[R_PS] & ~0xff) | (sr & 0xff);
			EmulatedSR = sr & 0xe700;
			g[R_PC] = ReadMacInt32(a7); a7 += 4;
			uint16 format = ReadMacInt16(a7) >> 12; a7 += 2;
			static const int frame_adj[16] = {
				0, 0, 4, 4, 8, 0, 0, 52, 50, 12, 24, 84, 16, 0, 0, 0
			};
			AREG(7) = a7 + frame_adj[format];
			if ((sr & 0x0700) == 0 && InterruptFlags)
				TriggerInterrupt();
			break;
		}

		case 0x4e7a:	// movec cr,rn
			switch (pc[1]) {
				case 0x0002: DREG(0) = 0x3111; break;	// cacr,d0
				case 0x1002: DREG(1) = 0x3111; break;	// cacr,d1
				case 0x0003: case 0x0004: case 0x0005: case 0x0006:
				case 0x0007: case 0x0806: case 0x0807:
					DREG(0) = 0; break;		// tc/itt/dtt/urp/srp,d0
				case 0x1000: case 0x1001: case 0x1003: case 0x1801:
					DREG(1) = 0; break;		// sfc/dfc/tc/vbr,d1
				case 0x0801: DREG(0) = 0; break;		// vbr,d0
				case 0x8801: AREG(0) = 0; break;		// vbr,a0
				default:
					if ((pc[1] & 0x0fff) == 0x0801) {	// vbr,rn: always 0
						g[R_D0 + (pc[1] >> 12)] = 0;
						break;
					}
					mac_exception(g, opcode, si->si_code);
					return;
			}
			INC_PC(4);
			break;

		case 0x4e7b:	// movec rn,cr
			switch (pc[1]) {
				case 0x1000: case 0x1001: case 0x0801: case 0x1801:
				case 0x0000: case 0x0001:
					break;			// sfc/dfc/vbr: ignore
				case 0x0002: case 0x1002:	// cacr
					FlushCodeCache(NULL, 0);
					break;
				default:
					if ((pc[1] & 0x0fff) == 0x0801)	// rn,vbr: ignore
						break;
					mac_exception(g, opcode, si->si_code);
					return;
			}
			INC_PC(4);
			break;

		case 0xf478:	// cpusha dc
		case 0xf4f8:	// cpusha dc/ic
		case 0xf4b8:	// cpusha ic
		case 0xf498:	// cinva ic
		case 0xf458:	// cinva dc
		case 0xf4d8:	// cinva bc
			FlushCodeCache(NULL, 0);
			INC_PC(2);
			break;

		case 0x4e72:	// stop #xxxx: wait for the next virtual interrupt
			STORE_SR(pc[1]);
			INC_PC(4);
			break;

		default:
			if ((opcode & 0xff00) == 0xf400 && (opcode & 0x0018)) {
				// any other 68040 CINV/CPUSH form (line, page, all)
				FlushCodeCache(NULL, 0);
				INC_PC(2);
			} else if ((opcode & 0xffe0) == 0xf500 || (opcode & 0xffd8) == 0xf548) {
				// 68040 PFLUSH / PTEST: there is no MMU to flush or probe
				INC_PC(2);
			} else {
				// DIAGNOSTIC (diag/illegal-2f08): classify, maybe retry
				if (si->si_code != ILL_PRVOPC && (opcode & 0xf000) != 0xa000 && (opcode & 0xf000) != 0xf000 &&
				    illegal_diag(g, si, (ucontext_t *)uc, opcode))
					return;
				mac_exception(g, opcode, si->si_code);
			}
	}
#undef DREG
#undef AREG
}


/*
 *  SIGSEGV/SIGBUS: report where it happened (host code or Mac code) and quit
 */

// SIGSEGV/SIGBUS in Mac code: on a real Mac a bus error (an access to an
// address with nothing behind it). Hand it to Mac OS through vector 8 with
// the CPU's own access-fault frame, so that Mac OS shows a system error or,
// in an application, quits only that application ("unexpectedly quit").
// Not when the fault is in the system error code itself (low memory $BFF
// bit 7), when the vector or stack is unusable, or when the same pc keeps
// faulting: then macbox ends with the report below, as before.
static bool mac_bus_error(ucontext_t *uc, uint32 addr)
{
	greg_t *g = uc->uc_mcontext.gregs;
	uint32 pc = g[R_PC];
	uint32 handler = ReadMacInt32(0x08);
	uint32 a7 = g[R_A7];
	if (pc >= RAMSize + ROMSize || pc < 0x100 || pc == handler || (handler & 1) || handler < 0x100 ||
	    handler >= RAMSize + ROMSize || a7 >= RAMSize || a7 < 0x1000 ||
	    (ReadMacInt8(0xbff) & 0x80) || segv_stop || !bus_errors_to_mac)
		return false;
	static uint32 last_pc;
	static unsigned repeats, count;
	repeats = pc == last_pc ? repeats + 1 : 0;
	last_pc = pc;
	if (repeats >= 100)
		return false;
	uint16 sr = (g[R_PS] & 0xff) | EmulatedSR;
	if (CPUType >= 4) {
		// 68040 format $7 access error frame, 30 words: EA, SSW (read,
		// long, supervisor data), fault address; write-backs empty
		a7 -= 60;
		memset((void *)(uintptr)a7, 0, 60);
		WriteMacInt16(a7 + 6, 0x7000 | 0x08);
		WriteMacInt32(a7 + 8, addr);
		WriteMacInt16(a7 + 12, 0x0105);
		WriteMacInt32(a7 + 20, addr);
	} else {
		// 68030 format $A short bus cycle fault frame, 16 words: SSW (data
		// fault, read, function code 5), data cycle fault address
		a7 -= 32;
		memset((void *)(uintptr)a7, 0, 32);
		WriteMacInt16(a7 + 6, 0xa000 | 0x08);
		WriteMacInt16(a7 + 10, 0x0145);
		WriteMacInt32(a7 + 16, addr);
	}
	WriteMacInt16(a7, sr);
	WriteMacInt32(a7 + 2, pc);
	g[R_A7] = a7;
	EmulatedSR |= 0x2000;		// supervisor
	g[R_PC] = handler;
	// 68020/030: Linux would return through the saved format $A/$B frame,
	// which reruns the faulting data cycle instead of starting at the
	// handler. Return with format 0, as Linux does to enter a signal
	// handler (buserr_frame.h).
	uc->__glibc_reserved1[mac_format_slot] =
		macbox_buserr_formatvec(uc->__glibc_reserved1[mac_format_slot], CPUType);
	if (++count <= 20) {
		char buf[160];
		int n = snprintf(buf, sizeof buf, "macbox: bus error at pc %08x, address %08x -> Mac exception vector 08 (%08x)\n",
		                 (unsigned)pc, (unsigned)addr, (unsigned)handler);
		write(2, buf, n);
	}
	return true;
}

static void sigsegv_handler(int sig, siginfo_t *si, void *uc)
{
	greg_t *g = GREGS(uc);
	uint32 pc = g[R_PC];
	// a fault (not kill -SEGV) in Mac code, or a bus error from a NuBus
	// passthrough card: Mac OS handles it as a bus error
	if (si->si_code > 0 && mac_bus_error((ucontext_t *)uc, (uint32)si->si_addr))
		return;
	char buf[512];
	int n = snprintf(buf, sizeof buf,
		"macbox: %s at pc %08x (%s code), fault address %p, sr %04x emulsr %04x\n",
		sig == SIGBUS ? "SIGBUS" : "SIGSEGV", (unsigned)pc,
		pc >= 0x80000000 ? "host" : "Mac", si->si_addr, (unsigned)g[R_PS], EmulatedSR);
	write(2, buf, n);
	// for macbox-crash-cause: si_code <= 0 is a kill() from another process
	n = snprintf(buf, sizeof buf, "macbox: crash: kind=signal sig=%s pc=%08x addr=%08x in=%s%s\n",
		sig == SIGBUS ? "BUS" : "SEGV", (unsigned)pc, (unsigned)(uintptr_t)si->si_addr,
		pc >= 0x80000000 ? "host" : "mac", si->si_code <= 0 ? " sent=1" : "");
	write(2, buf, n);
	for (int i = 0; i < 8; i++) {
		n = snprintf(buf, sizeof buf, "  d%d %08x   a%d %08x\n", i, (unsigned)g[R_D0 + i], i, (unsigned)g[R_A0 + i]);
		write(2, buf, n);
	}
	if (pc < 0x80000000 && pc >= 0x10) {
		n = snprintf(buf, sizeof buf, "  code at pc: %04x %04x %04x %04x\n",
			((uint16 *)pc)[0], ((uint16 *)pc)[1], ((uint16 *)pc)[2], ((uint16 *)pc)[3]);
		write(2, buf, n);
	}
	// Mac stack and recent traps, to see who got here
	uint32 sp = g[R_A7];
	if (sp < RAMSize - 128 && sp >= 0x10) {
		write(2, "  stack:", 8);
		for (int i = 0; i < 32; i++) {
			n = snprintf(buf, sizeof buf, "%s%08x", i % 8 ? " " : "\n   ", (unsigned)ReadMacInt32(sp + 4 * i));
			write(2, buf, n);
		}
		write(2, "\n", 1);
	}
	n = snprintf(buf, sizeof buf, "  traps total: atrap %u emulop %u priv %u irq %u ticks %u irq-deferred %u\n",
		stat_atrap, stat_emulop, stat_priv, stat_irq, (unsigned)ReadMacInt32(0x16a), stat_irq_deferred);
	write(2, buf, n);
	write(2, "  recent traps (oldest first):", 30);
	uint32 end = ring_pos;
	for (uint32 k = end - TRAP_RING; k != end; k++) {
		uint32 i = k % TRAP_RING;
		n = snprintf(buf, sizeof buf, "%s%08x:%04x", (k - end) % 6 ? " " : "\n   ", (unsigned)ring_pc[i], ring_op[i]);
		write(2, buf, n);
	}
	write(2, "\n", 1);
	trace_dump();
	if (segv_stop) {
		// debugging (docs/crash-handling.md): keep the process and its Mac
		// RAM for inspection, e.g. QEMU's "memsave 0 0x2000000 FILE" while
		// this loop runs in macbox's address space
		write(2, "macbox: MACBOX_SEGV_STOP: spinning for inspection\n", 51);
		for (;;)
			;
	}
	VideoQuitFullScreen();
	_exit(MACBOX_EXIT_SEGV);
}

// SIGFPE also covers integer division, CHK and TRAPV. Never ignore a
// fault or fake a result. Only the Mac's own handler can resume the app.
static void sigfpe_handler(int, siginfo_t *si, void *context)
{
	ucontext_t *uc = (ucontext_t *)context;
	uint32 pc = GREGS(uc)[R_PC], addr = (uint32)(uintptr_t)si->si_addr;
	uint32 fv = uc->__glibc_reserved1[mac_format_slot];
	uint16_t vector = 0;
	static unsigned reports;
	// Linux's 040 FPSP can consume FP exception state before SIGFPE.
	// A format-0 frame alone cannot guarantee native FP recovery.
	if (((fv >> 12) == 2 || experimental_fp_vectors) &&
	    macbox_arithmetic_vector(si->si_code, fv) &&
	    pc < RAMSize + ROMSize && !(ReadMacInt8(0xbff) & 0x80) &&
	    macbox_arithmetic_frame(si->si_code, addr, uc, RAMSize + ROMSize, RAMSize,
	                            EmulatedSR, ReadMacInt32(fv & 0xfff), vector)) {
		EmulatedSR &= 0x3fff;    // clear trace bits during Mac exception handling
		if (++reports > 4) return;
	}
	// No stdio or allocation from a signal handler.
	char msg[] = "macbox: SIGFPE code=00000000 frame=00000000 pc=00000000 addr=00000000 Mac-vector=00000000\n";
	char *p = msg;
	for (uint32 v : {(uint32)si->si_code, fv, pc, addr, (uint32)vector}) {
		while (*p++ != '=') {}
		for (int shift = 28; shift >= 0; shift -= 4)
			*p++ = "0123456789abcdef"[(v >> shift) & 15];
	}
	write(2, msg, sizeof msg - 1);
	if (!vector) {
		// for macbox-crash-cause (docs/crash-handling.md)
		char line[] = "macbox: crash: kind=signal sig=FPE pc=00000000 addr=00000000\n";
		char *at[2] = {strstr(line, "pc=") + 3, strstr(line, "addr=") + 5};
		uint32 val[2] = {pc, addr};
		for (int k = 0; k < 2; k++)
			for (int shift = 28, i = 0; shift >= 0; shift -= 4, i++)
				at[k][i] = "0123456789abcdef"[(val[k] >> shift) & 15];
		write(2, line, sizeof line - 1);
		_exit(MACBOX_EXIT_EXCEPTION);
	}
}

// SIGTRAP: TRAP #15 (the Linux/m68k breakpoint trap) executed by Mac code
// on the SIGILL path goes to Mac vector 47, as on a real Mac; anything else
// (e.g. a debugger's breakpoint in macbox itself) ends macbox with a report.
static void sigtrap_handler(int sig, siginfo_t *si, void *uc)
{
	greg_t *g = GREGS(uc);
	uint32 pc = g[R_PC];
	if (si->si_code == TRAP_BRKPT && pc >= 2 && pc - 2 < RAMSize + ROMSize &&
	    ReadMacInt16(pc - 2) == 0x4e4f) {
		static unsigned count;
		if (++count <= 20)
			fprintf(stderr, "macbox: TRAP #15 at %08x -> Mac exception vector bc\n", (unsigned)(pc - 2));
		mac_deliver(g, 0xbc, pc, 0x4e4f);
		return;
	}
	char buf[128];
	int n = snprintf(buf, sizeof buf, "macbox: SIGTRAP (code %d) at pc %08x\n"
		"macbox: crash: kind=signal sig=TRAP pc=%08x\n", si->si_code, (unsigned)pc, (unsigned)pc);
	write(2, buf, n);
	VideoQuitFullScreen();
	_exit(MACBOX_EXIT_TRAP);
}

// SIGUSR2: sample the Mac CPU state and trap counters into the log
static void sigusr2_handler(int sig, siginfo_t *si, void *uc)
{
	greg_t *g = GREGS(uc);
	static uint64 last_t;
	static uint32 last_a, last_e, last_p, last_i;
	static uint32 last_ka, last_kp, last_ki, last_ks, last_kt, last_ke;
	uint64 now = GetTicks_usec();
	double dt = last_t ? (now - last_t) / 1e6 : 0;
	char buf[512];
	uint32 pc = g[R_PC];
	int n = snprintf(buf, sizeof buf,
		"macbox: sample pc %08x (%s) sr %04x emulsr %04x a7 %08x ticks %u\n"
		"  traps total: atrap %u emulop %u priv %u irq %u  tick thread: heartbeat %u step %d glitches %u (last %d s) kicks %u intflags %x",
		(unsigned)pc, pc >= 0x80000000 ? "host" : "Mac", (unsigned)g[R_PS], EmulatedSR,
		(unsigned)g[R_A7], (unsigned)ReadMacInt32(0x16a),
		stat_atrap, stat_emulop, stat_priv, stat_irq, tick_heartbeat, tick_step, tick_glitches, tick_glitch_sec, tick_kicks, InterruptFlags);
	write(2, buf, n);
	if (dt > 0) {
		n = snprintf(buf, sizeof buf, "   per second: atrap %.0f emulop %.0f priv %.0f irq %.0f",
			(stat_atrap - last_a) / dt, (stat_emulop - last_e) / dt, (stat_priv - last_p) / dt, (stat_irq - last_i) / dt);
		write(2, buf, n);
	}
	write(2, "\n", 1);
	n = snprintf(buf, sizeof buf, "  elapsed ticks %s, extra ticks delivered %u\n",
	             pending_ticks.elapsed ? "on" : "off", tick_catchup);
	write(2, buf, n);
	if (tick_signal) {
		n = snprintf(buf, sizeof buf, "  tick signal on: signals %u, periods in overruns %u, dropped %u\n",
		             tick_signals, tick_signal_overruns, tick_signal_dropped);
		write(2, buf, n);
	}
	if (virq_on) {
		n = snprintf(buf, sizeof buf, "  virq: SIG_IRQ taken by the kernel %u, left to the handler %u\n",
		             __atomic_load_n(&macbox_virq.n_virq, __ATOMIC_RELAXED),
		             __atomic_load_n(&macbox_virq.n_fallback, __ATOMIC_RELAXED));
		write(2, buf, n);
	}
	if (tick_virq_on) {
		n = snprintf(buf, sizeof buf, "  tick-paced virq: expiries taken without a signal %u, counted without a frame %u, carried by SIG_IRQ %u\n",
		             __atomic_load_n(&macbox_tick.n_frame, __ATOMIC_RELAXED),
		             __atomic_load_n(&macbox_tick.n_counted, __ATOMIC_RELAXED),
		             __atomic_load_n(&macbox_tick.n_signal, __ATOMIC_RELAXED));
		write(2, buf, n);
	}
	{
		// The three host readings behind the Mac's clocks, for
		// tools/appmacs/clock-probe.sh. Ticks follow the monotonic
		// clock. Time Manager deadlines use the realtime clock, and
		// the Microseconds trap counts from its first use.
		struct timespec rt;
		clock_gettime(CLOCK_REALTIME, &rt);
		uint32 hi, lo;
		Microseconds(hi, lo);
		n = snprintf(buf, sizeof buf, "  host clocks: monotonic %llu ms realtime %llu ms microseconds %llu\n",
		             (unsigned long long)(mono_ns() / 1000000),
		             (unsigned long long)rt.tv_sec * 1000 + rt.tv_nsec / 1000000,
		             (unsigned long long)hi << 32 | lo);
		write(2, buf, n);
		// The reading above is this handler's own call of the host
		// function. What the guest gets depends on its trap table
		// still holding MacBox's routine, so log the table entries
		// of _Microseconds ($A093) and the Time Manager ($A058-5A),
		// and how often the guest came through the EmulOp.
		extern uint32 microseconds_calls, microseconds_last_hi, microseconds_last_lo;	// emul_op.cpp
		n = snprintf(buf, sizeof buf, "  guest clock traps: microseconds %08x macbox %08x calls %u last %llu"
		             " instime %08x rmvtime %08x primetime %08x rom %08x size %x\n",
		             (unsigned)ReadMacInt32(0x400 + 4 * 0x93), (unsigned)MicrosecondsPatchAddr(), microseconds_calls,
		             (unsigned long long)microseconds_last_hi << 32 | microseconds_last_lo,
		             (unsigned)ReadMacInt32(0x400 + 4 * 0x58), (unsigned)ReadMacInt32(0x400 + 4 * 0x59),
		             (unsigned)ReadMacInt32(0x400 + 4 * 0x5a), (unsigned)ROMBaseMac, (unsigned)ROMSize);
		write(2, buf, n);
	}
	{
		// The 60 Hz handler's clock reads (timer_bound.h): interrupts
		// that found an active task, how many of them read the clock
		// or skipped the read, and tasks fired.
		extern bool timer_bound_enabled;
		extern uint32 timer_bound_calls, timer_bound_reads, timer_bound_skips, timer_bound_fired;
		n = snprintf(buf, sizeof buf, "  time manager: clock bound %s, interrupts with a task %u,"
		             " clock reads %u, skipped %u, tasks fired %u\n",
		             timer_bound_enabled ? "on" : "off", timer_bound_calls, timer_bound_reads,
		             timer_bound_skips, timer_bound_fired);
		write(2, buf, n);
	}
	if (input_wait_enabled) {
		n = snprintf(buf, sizeof buf, "  idle batches %u, periods %u, quiet waits %u\n",
		             idle_batches, idle_periods, quiet_waits);
		write(2, buf, n);
		n = snprintf(buf, sizeof buf, "  background idle pauses %u, foreground waits %u\n",
		             nap_count, foreground_waits);
		write(2, buf, n);
		// The wait pace: visits that did not sleep because the Mac had
		// computed or read _Microseconds, sleeps allowed to an idle loop
		// that reads the clock, waits that ended at their tick deadline
		// with no post, and the time slept in foreground waits.
		n = snprintf(buf, sizeof buf, "  wait pace %s: skipped busy %u timing %u, clock-idle sleeps %u,"
		             " waits capped %u, foreground slept %llu ms, longest %u us (%u us since last sample)\n",
		             wait_pace_enabled ? "on" : "off", pace_skip_busy, pace_skip_timing, pace_clock_idle,
		             waits_capped, (unsigned long long)(fg_wait_total_ns / 1000000),
		             fg_wait_max_us, fg_wait_max_since_us);
		write(2, buf, n);
		fg_wait_max_since_us = 0;
	}
	if (personality_flags) {
		// Kernel fast path counters (zero without M68K_MACOS_F_STATS).
		// The SIGILL counters above then only count what the kernel declined.
		uint32 ka = macbox_vcpu.n_aline, kp = macbox_vcpu.n_priv, ki = macbox_vcpu.n_irq, ks = macbox_vcpu.n_slow;
		uint32 kt = macbox_vcpu.n_trap, ke = macbox_vcpu.n_emulop;
		n = snprintf(buf, sizeof buf, "  kernel personality (flags %x): aline %u priv %u irq %u trap %u declined %u ipl0 %u emulop %u",
			personality_flags, ka, kp, ki, kt, ks, (unsigned)macbox_vcpu.n_ipl0, ke);
		write(2, buf, n);
		if (dt > 0) {
			n = snprintf(buf, sizeof buf, "   per second: aline %.0f priv %.0f irq %.0f trap %.0f declined %.0f emulop %.0f",
				(ka - last_ka) / dt, (kp - last_kp) / dt, (ki - last_ki) / dt, (kt - last_kt) / dt, (ks - last_ks) / dt,
				(ke - last_ke) / dt);
			write(2, buf, n);
		}
		write(2, "\n", 1);
		last_ka = ka; last_kp = kp; last_ki = ki; last_ks = ks; last_kt = kt; last_ke = ke;
	} else
		write(2, "  kernel personality: off (SIGILL path)\n", 40);
	write(2, "  recent traps (oldest first):", 30);
	uint32 end = ring_pos;
	for (uint32 k = end - TRAP_RING; k != end; k++) {
		uint32 i = k % TRAP_RING;
		n = snprintf(buf, sizeof buf, "%s%08x:%04x", (k - end) % 6 ? " " : "\n   ", (unsigned)ring_pc[i], ring_op[i]);
		write(2, buf, n);
	}
	write(2, "\n", 1);
	trace_dump();
	prof_dump();
	QdProbeDump();
	last_t = now; last_a = stat_atrap; last_e = stat_emulop; last_p = stat_priv; last_i = stat_irq;
	extern void NubusPassthroughReport(void);	// nubus_pt.cpp
	NubusPassthroughReport();
	extern int macbox_ether_stats(char *buf, int size);	// net_macbox.cpp
	n = macbox_ether_stats(buf, sizeof buf);
	write(2, buf, n);
	extern int SoundReport(char *buf, int size);	// audio_macbox.cpp
	n = SoundReport(buf, sizeof buf);
	if (n > 0) write(2, buf, n < (int)sizeof buf ? n : (int)sizeof buf - 1);
	for (int i = 0; i < 8; i++) {
		n = snprintf(buf, sizeof buf, "  d%d %08x   a%d %08x\n", i, (unsigned)g[R_D0 + i], i, (unsigned)g[R_A0 + i]);
		write(2, buf, n);
	}
	if (pc < RAMSize + ROMSize && pc >= 0x10) {
		uint16 *p = (uint16 *)((pc - 16) & ~1);
		n = snprintf(buf, sizeof buf, "  code %08x:", (unsigned)(uint32)p);
		write(2, buf, n);
		for (int i = 0; i < 24; i++) {
			n = snprintf(buf, sizeof buf, " %04x", p[i]);
			write(2, buf, n);
		}
		write(2, "\n", 1);
	}
	diag_sample(g);	// DIAGNOSTIC (diag/illegal-2f08)
	if (sample_requested)
		sample_requested = false;	// macbox's own request: no injection
	else
		usr2_armed = usr2_opcode != 0;
}

// Ask the Mac thread for a SIGUSR2 sample (crash_macbox.cpp, before a
// forced restart: shows in the log where the Mac was)
void macbox_request_sample(void)
{
	sample_requested = true;
	pthread_kill(emul_thread, SIGUSR2);
}

// SIGABRT (e.g. glibc fatal errors): print the thread and the A6 frame chain
static void sigabrt_handler(int sig, siginfo_t *si, void *uc)
{
	greg_t *g = GREGS(uc);
	char buf[256];
	int n = snprintf(buf, sizeof buf, "macbox: SIGABRT in %s thread, pc %08x sp %08x emulsr %04x\n",
		pthread_equal(pthread_self(), emul_thread) ? "main (Mac)" : "helper",
		(unsigned)g[R_PC], (unsigned)g[R_A7], EmulatedSR);
	write(2, buf, n);
	n = snprintf(buf, sizeof buf, "macbox: crash: kind=signal sig=ABRT pc=%08x\n", (unsigned)g[R_PC]);
	write(2, buf, n);
	uint32 *sp = (uint32 *)g[R_A7];
	write(2, "  stack:", 8);
	for (int i = 0; i < 256; i++) {
		n = snprintf(buf, sizeof buf, "%s%08x", i % 8 ? " " : "\n   ", (unsigned)((uint32)sp[i] - 0));
		write(2, buf, n);
	}
	write(2, "\n  host return addresses on stack:", 34);
	uint16 *sp16 = (uint16 *)g[R_A7];	// stack may be only 2-byte aligned
	for (int i = 0; i < 1024; i++) {
		uint32 v = ((uint32)sp16[i] << 16) | sp16[i + 1];
		if (v >= 0x80000000 && v < 0x80200000) {
			n = snprintf(buf, sizeof buf, " %08x@+%d", (unsigned)v, i * 2);
			write(2, buf, n);
		}
	}
	write(2, "\n", 1);
	VideoQuitFullScreen();
	_exit(MACBOX_EXIT_ABORT);
}

/*
 *  main
 */

static void usage(const char *prg)
{
	printf("Usage: %s [--config FILE] [snapshot options] [Basilisk II prefs options...]\n", prg);
	printf("Snapshot options (docs/snapshots.md):\n"
	       "  --snapshot-save FILE   take a snapshot (when: --snapshot-when finder:SECS|idle:SECS|ctl)\n"
	       "  --snapshot-exit        exit after it (default: continue on FILE.origin.delta)\n"
	       "  --snapshot-ctl FIFO    commands: snapshot FILE, snapshot-exit FILE, screenshot FILE, quit\n"
	       "  --restore-install FILE seed an independent single-disk installation from Finder\n"
	       "  --restore FILE         start from a snapshot (needs --overlay); --restore-verify\n"
	       "  --overlay DELTA        copy-on-write disk overlay (disk N > 0: DELTA.N)\n"
	       "  --overlay-info DELTA   print a delta file's header and exit\n"
	       "  --headless             no frame buffer or input devices\n");
	PrefsPrintUsage();
	exit(0);
}

static int detect_cpu(void)
{
	// /proc/cpuinfo on Linux/m68k: "CPU:\t\t68040"
	FILE *f = fopen("/proc/cpuinfo", "r");
	int type = 4;
	if (f) {
		char line[256];
		while (fgets(line, sizeof line, f)) {
			if (strncmp(line, "CPU:", 4) == 0) {
				if (strstr(line, "68020")) type = 2;
				else if (strstr(line, "68030")) type = 3;
				else if (strstr(line, "68040")) { type = 4; line_flush_040 = true; }
				else if (strstr(line, "68060")) { type = 4; CPUIs68060 = true; }
			}
		}
		fclose(f);
	}
	return type;
}

/*
 *  Does the Mac get an FPU (host_fpu.h, docs/duo-230.md "FPU")? As root and
 *  before the snapshot checks: the answer is part of a snapshot's bindings
 *  (snapshot_macbox.cpp, prefs_binding), and /etc/macbox and /proc are read
 *  before the sandbox closes them.
 */
static const char *fpu_reason = "";
static void host_fpu_prepare(void)
{
	int override = HOST_FPU_AUTO;
	const char *e = getenv("MACBOX_FPU");
	if (e) {
		override = host_fpu_override(e);
		if (override != HOST_FPU_AUTO) fpu_reason = " (MACBOX_FPU)";
	} else {
		int fd = open("/etc/macbox/fpu", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
		struct stat st;
		char word[64];
		if (fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_uid == 0 && !(st.st_mode & 022)) {
			ssize_t n = read(fd, word, sizeof word - 1);
			word[n > 0 ? n : 0] = 0;
			override = host_fpu_override(word);
			if (override != HOST_FPU_AUTO) fpu_reason = " (/etc/macbox/fpu)";
		}
		if (fd >= 0) close(fd);
	}
	int detected = HOST_FPU_UNKNOWN;
	if (override == HOST_FPU_AUTO) {
		FILE *f = fopen("/proc/cpuinfo", "r");
		detected = host_fpu_from_cpuinfo(f);
		if (f) fclose(f);
		fpu_reason = detected == HOST_FPU_NONE ? " (the host has none)" : "";
	}
	FPUType = host_fpu_choose(override, detected);
}

int main(int argc, char **argv)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	printf("macbox: classic Mac OS on native 68k, based on Basilisk II %d.%d\n",
	       VERSION_MAJOR, VERSION_MINOR);
	// TLS reads without get_thread_area, before any thread starts (fast_tp.h)
	macbox_fast_tp_init();

	extern string UserPrefsPath;	// prefs_unix.cpp
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--help") == 0) {
			usage(argv[0]);
		} else if (strcmp(argv[i], "--config") == 0 && i + 1 < argc) {
			UserPrefsPath = argv[i + 1];
			argv[i] = argv[i + 1] = NULL;
			i++;
		}
	}
	snapshot_parse_args(argc, argv);	// macbox snapshot options
	int n = 1;
	for (int i = 1; i < argc; i++)
		if (argv[i]) argv[n++] = argv[i];
	argc = n;

	struct sigaction segv_sa;
	memset(&segv_sa, 0, sizeof segv_sa);
	segv_sa.sa_sigaction = sigsegv_handler;
	segv_sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
	sigaction(SIGSEGV, &segv_sa, NULL);
	sigaction(SIGBUS, &segv_sa, NULL);
	segv_sa.sa_sigaction = sigabrt_handler;
	sigaction(SIGABRT, &segv_sa, NULL);
	segv_sa.sa_sigaction = sigusr2_handler;
	segv_sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
	sigaction(SIGUSR2, &segv_sa, NULL);

	diag_init();			// DIAGNOSTIC (diag/illegal-2f08)
	if (getenv("MACBOX_TRACE"))
		trace_buf = (trace_ent *)calloc(TRACE_MAX, sizeof(trace_ent));
	segv_stop = getenv("MACBOX_SEGV_STOP") != NULL;
	if (const char *b = getenv("MACBOX_FP_VECTORS"))
		experimental_fp_vectors = strcmp(b, "1") == 0;
	if (const char *b = getenv("MACBOX_BUSERR"))
		bus_errors_to_mac = strcmp(b, "0") != 0;
	if (getenv("MACBOX_PROFILE"))
		prof_tab = (prof_ent *)calloc(PROF_SIZE, sizeof(prof_ent));

	const int64 init_begin = mono_ns();
	PrefsInit(NULL, argc, argv);
	snapshot_clone_instance();	// a clone is its own Mac for the sandbox (docs/sandbox.md)
	SysInit();
	MacboxUserInit(argc, argv);	// --user NAME (docs/accounts.md)
	// macbox snapshot: restore checks, overlays. After MacboxUserInit: the
	// snapshot's files are judged against (and created for) the --user.
	// Before the sandbox: its directories are opened here, in Linux's own
	// /tmp, and Landlock then allows the snapshot directory by that
	// descriptor (docs/sandbox.md, "Snapshots")
	OpenDocPrepare();		// documents across Macs: the routes, read as root
	SfPrepare();			// native file dialogs: the switch and the exceptions
	host_fpu_prepare();		// FPUType: before the snapshot's bindings are checked
	if (!snapshot_early_init())
		return 1;
	// MacBox TT window: open the device before Landlock and the
	// namespaces. Not on a restore (the snapshot maps RAM itself), not
	// with MACBOX_TT=0. No device (kernel without macbox_tt=): silent.
	// The window at 0 (macbox_tt=16M@0) fits any Mac of up to 14 MB, so
	// the first Mac to start would take it: only a Mac that box-resolve
	// sized for it gets it (MACBOX_TT_LOW=1 from macbox-app and
	// macbox-local; never the Bluebox, the installer or a Mac sized
	// by hand).
	if (const char *tt = getenv("MACBOX_TT"); (!tt || strcmp(tt, "0")) && !snapshot_restoring()) {
		tt_fd = open("/dev/macbox-tt", O_RDWR | O_CLOEXEC);
		if (tt_fd < 0 && errno != ENOENT && errno != ENODEV && errno != ENXIO)
			printf("macbox: TT window not used: /dev/macbox-tt: %s\n", strerror(errno));
		if (FILE *f = tt_fd >= 0 ? fopen("/proc/m68k_atc", "r") : NULL) {
			char line[96];
			unsigned long v, base = 0, size = ~0ul;	// no size line: a kernel before 0186
			while (fgets(line, sizeof line, f)) {
				if (sscanf(line, "macbox_tt_base %lx", &v) == 1)
					base = v;
				if (sscanf(line, "macbox_tt_size %lu", &v) == 1)
					size = v;
			}
			fclose(f);
			if (size == ~0ul ? base : size)
				tt_want_base = base;
			const char *low = getenv("MACBOX_TT_LOW");
			if (size && size != ~0ul && !base && (!low || strcmp(low, "1"))) {
				printf("macbox: TT window not used: the window at 0 is only for the Mac box-resolve sized for it (MACBOX_TT_LOW=1)\n");
				close(tt_fd);
				tt_fd = -1;
			}
		}
	} else if (tt && !strcmp(tt, "0"))
		printf("macbox: TT window off (MACBOX_TT=0)\n");
	MacboxSandboxMacOnlyFd(tt_fd);	// macbox-ns, macbox-init and the pty helper close it
	MacboxSandboxInit(argc, argv);	// namespaces, shell helper, Landlock (docs/sandbox.md)

	// RAM size
	RAMSize = PrefsFindInt32("ramsize");
	if (RAMSize <= 1000) RAMSize *= 1024 * 1024;
	RAMSize &= 0xfff00000;
	if (RAMSize < 1024 * 1024) RAMSize = 1024 * 1024;

	const int64 init_config = mono_ns();
	// MacBox TT window: Mac RAM above the window's base, the ROM and the
	// PVSR area (64 KB after the 1 MB ROM area) must fit in its 16 MB:
	// 16 < RAMSize <= 30 MB for the window at 16 MB. Below the base,
	// ordinary pages.
	if (tt_fd >= 0) {
		const uint32 tt_size = 16 << 20, pv_area = 0x10000;
		if (tt_want_base >= RAMSize || RAMSize + ROM_MAX_SIZE + pv_area > tt_want_base + tt_size)
			printf("macbox: TT window not used: needs %u < RAM <= %u MB (RAM %u MB)\n",
			       tt_want_base >> 20, (tt_want_base + tt_size - ROM_MAX_SIZE - pv_area) >> 20,
			       RAMSize >> 20);
		else if (mmap((void *)tt_want_base, tt_size, PROT_READ | PROT_WRITE | PROT_EXEC,
		              MAP_SHARED | MAP_FIXED, tt_fd, 0) != (void *)tt_want_base)
			printf("macbox: TT window not used: %s\n", strerror(errno));
		else {
			macbox_tt_base = tt_want_base;
			macbox_tt_size = tt_size;
		}
		close(tt_fd);
		tt_fd = -1;
		MacboxSandboxMacOnlyFd(-1);
	}
	// Mac RAM + ROM at address 0, contiguous. With the window at 0 all of
	// it is in the window: no ordinary pages (a 0-length mmap would fail).
	void *mem = macbox_tt_size && !macbox_tt_base ? (void *)0 :
	            mmap((void *)0, macbox_tt_size ? macbox_tt_base : RAMSize + ROM_MAX_SIZE,
	                 PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
	if (mem == MAP_FAILED) {
		fprintf(stderr, "macbox: cannot map %u KB at address 0: %s\n"
		        "  (needs root: below vm.mmap_min_addr only CAP_SYS_RAWIO may map)\n", (unsigned)(RAMSize + ROM_MAX_SIZE) >> 10, strerror(errno));
		return 1;
	}
	RAMBaseHost = (uint8 *)0;
	ROMBaseHost = RAMBaseHost + RAMSize;
	macbox_fast_tp_add("Mac RAM", RAMBaseHost, RAMSize);	// the Mac's stacks
	RAMBaseMac = 0;
	ROMBaseMac = RAMSize;

	void *scratch_at = snapshot_scratch_addr();	// macbox snapshot: restore maps it where it was
	uint8 *scratch = (uint8 *)mmap(scratch_at, SCRATCH_MEM_SIZE, PROT_READ | PROT_WRITE,
	                               MAP_PRIVATE | MAP_ANONYMOUS | (scratch_at ? MAP_FIXED : 0), -1, 0);
	if (scratch == MAP_FAILED) { perror("macbox: scratch"); return 1; }
	ScratchMem = scratch + SCRATCH_MEM_SIZE / 2;

	// ROM
	const char *rom_path = PrefsFindString("rom");
	int rom_fd = open(rom_path ? rom_path : "ROM", O_RDONLY);
	if (rom_fd < 0) { fprintf(stderr, "macbox: cannot open ROM %s\n", rom_path ? rom_path : "ROM"); return 1; }
	ROMSize = lseek(rom_fd, 0, SEEK_END);
	if (ROMSize != 512 * 1024 && ROMSize != 1024 * 1024) {
		fprintf(stderr, "macbox: ROM must be a 512K or 1M 32-bit clean ROM\n");
		return 1;
	}
	// The installed ROM is a read-only root file. Share its untouched pages
	// with other Macs and the filesystem cache. PatchROM and PvsrInstall
	// still write private pages. A restore replaces this entire mapping
	// with the snapshot's patched ROM, exactly as with the private copy.
	// Keep writable, linked, nonstandard and unlocked ROMs on the old path.
	const char *share = getenv("MACBOX_SHARE_ROM");
	struct stat rom_stat;
	bool mapped = false;
	if (!macbox_tt_size && (!share || strcmp(share, "0")) && rom_path && !strcmp(rom_path, "/etc/macbox/ROM") &&
	    flock(rom_fd, LOCK_SH | LOCK_NB) == 0 && !fstat(rom_fd, &rom_stat) &&
	    S_ISREG(rom_stat.st_mode) && !rom_stat.st_uid && !(rom_stat.st_mode & 0222) &&
	    rom_stat.st_nlink == 1 && rom_stat.st_size == ROMSize) {
		const int prot = PROT_READ | PROT_WRITE | PROT_EXEC;
		mapped = mmap(ROMBaseHost, ROMSize, prot, MAP_PRIVATE | MAP_FIXED, rom_fd, 0) == ROMBaseHost;
		// MAP_FIXED may already have removed the underlying anonymous
		// range when a filesystem rejects an executable mapping.
		if (!mapped && mmap(ROMBaseHost, ROMSize, prot, MAP_PRIVATE | MAP_FIXED | MAP_ANONYMOUS,
		                    -1, 0) != ROMBaseHost) {
			perror("macbox: remap ROM");
			return 1;
		}
	}
	if (!mapped && pread(rom_fd, ROMBaseHost, ROMSize, 0) != (ssize_t)ROMSize) {
		perror("macbox: ROM read");
		return 1;
	}
	close(rom_fd);
	if (mapped) printf("macbox: private ROM patches over shared file pages\n");
	if (macbox_tt_size) {
		// The TT maps all 16 MB. Past the PVSR area an access reads
		// zeroes where it was a bus error without the window.
		const uint32 used = RAMSize + ROM_MAX_SIZE + 0x10000, end = macbox_tt_base + macbox_tt_size;
		printf("macbox: TT window %#x-%#x: Mac RAM %u-%u MB%s, ROM and PVSR without ATC misses;"
		       " %#x-%#x is zeroed memory, not a bus error\n",
		       macbox_tt_base, end - 1, macbox_tt_base >> 20, RAMSize >> 20,
		       macbox_tt_base ? "" : " (all of it: low memory and system heap too)", used, end - 1);
	}

	CPUIs68060 = false;
	CPUType = detect_cpu();
	// Test aid: MACBOX_MAC_CPU=3 tells the Mac it runs on a 68030 while
	// the host is a 68040 (QEMU q800), so the ROM's and System's 030 paths
	// can be run without a 68030. Host cache flushes stay the host's.
	if (const char *mc = getenv("MACBOX_MAC_CPU"); mc && mc[0] >= '2' && mc[0] <= '4' && !mc[1]) {
		CPUType = mc[0] - '0';
		printf("macbox: MACBOX_MAC_CPU: the Mac is told it has a 680%d0\n", CPUType);
	}
	// FPUType: host_fpu_prepare (an FPU unless the host has none)
	TwentyFourBitAddressing = false;
	printf("macbox: RAM %u MB at 0x%08x, ROM %u KB at 0x%08x, CPU 680%d0, FPU %s%s\n",
	       (unsigned)RAMSize >> 20, (unsigned)RAMBaseMac, (unsigned)ROMSize >> 10, (unsigned)ROMBaseMac, CPUType,
	       FPUType ? "yes" : "no", fpu_reason);

	const int64 init_rom = mono_ns();
	if (!InitAll(NULL))
		MacboxQuit(MACBOX_EXIT_STARTUP);
	const int64 init_devices = mono_ns();
	extern void PvsrInstall(void);	// pvsr_macbox.cpp (speed stream): ROM SR sites -> user-mode trampolines
	PvsrInstall();
	const int64 init_patches = mono_ns();
	printf("macbox: startup phases (ms): config and snapshot %u, memory and ROM %u, InitAll %u, SR patches %u\n",
	       (unsigned)((init_config-init_begin)/1000000), (unsigned)((init_rom-init_config)/1000000),
	       (unsigned)((init_devices-init_rom)/1000000), (unsigned)((init_patches-init_devices)/1000000));
	extern void NubusPassthroughInit(void);	// nubus_pt.cpp (docs/nubus-passthrough.md)
	NubusPassthroughInit();
	if (const char *b = getenv("MACBOX_BREAK")) {	// debug: ILLEGAL at ROM offsets
		for (char *e; *b; b = e + (*e == ',')) {
			uint32 off = strtoul(b, &e, 16);
			if (e == b) break;
			uint16 op = 0x4afc;
			if (*e == ':') op = strtoul(e + 1, &e, 16);	// off:opcode
			else break_enabled = true;
			WriteMacInt16(ROMBaseMac + off, op);
			fprintf(stderr, "macbox: opcode %04x at ROM+%x\n", op, off);
		}
	}
	if (const char *o = getenv("MACBOX_USR2_OPCODE"))
		usr2_opcode = !strcmp(o, "hang7") ? USR2_HANG7 : !strcmp(o, "hang0") ? USR2_HANG0 :
		              !strcmp(o, "fatal") ? USR2_FATAL : strtoul(o, NULL, 16);
	memcpy(last_xpram, XPRAM, XPRAM_SIZE);

	// Virtual supervisor mode, interrupts disabled
	EmulatedSR = 0x2700;
	emul_thread = pthread_self();
	pid_t leader = getpid();
	if (syscall(__NR_gettid) == leader)
		__atomic_store_n(&emul_pid, leader, __ATOMIC_RELAXED);

	// Signal stack (keeps handler frames off the Mac stack)
	stack_t ss;
	ss.ss_sp = malloc(SIG_STACK_SIZE);
	ss.ss_size = SIG_STACK_SIZE;
	ss.ss_flags = 0;
	if (!ss.ss_sp || sigaltstack(&ss, NULL) < 0) { perror("macbox: sigaltstack"); return 1; }
	macbox_fast_tp_add("signal stack", ss.ss_sp, ss.ss_size);

	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sigemptyset(&sa.sa_mask);
	sigaddset(&sa.sa_mask, SIG_IRQ);	// no virtual IRQs inside the SIGILL handler
	sigaddset(&sa.sa_mask, SIGUSR2);	// samples show the Mac's context, not this handler
	sa.sa_sigaction = sigill_handler;
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
	if (sigaction(SIGILL, &sa, NULL) < 0) { perror("macbox: sigaction SIGILL"); return 1; }
	sa.sa_sigaction = sigtrap_handler;
	if (sigaction(SIGTRAP, &sa, NULL) < 0) { perror("macbox: sigaction SIGTRAP"); return 1; }
	sa.sa_sigaction = sigfpe_handler;
	if (sigaction(SIGFPE, &sa, NULL) < 0) { perror("macbox: sigaction SIGFPE"); return 1; }

	memset(&sa, 0, sizeof sa);
	sigemptyset(&sa.sa_mask);
	sigaddset(&sa.sa_mask, SIGUSR2);	// (as above)
	sa.sa_sigaction = sigirq_handler;
	sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
	if (sigaction(SIG_IRQ, &sa, NULL) < 0) { perror("macbox: sigaction SIG_IRQ"); return 1; }

	// Kernel Mac personality: A-line traps and SR instructions on the
	// kernel fast path instead of SIGILL (docs/kernel-personality.md).
	// MACBOX_PERSONALITY=0 (environment, or on the kernel command line)
	// forces the SIGILL path; MACBOX_PERSONALITY=nostats skips the kernel's
	// trap counters. Without the kernel patch the prctl fails with EINVAL and
	// everything stays on the SIGILL path, which handles whatever the kernel
	// declines in any case.
	{
		const char *pe = getenv("MACBOX_PERSONALITY");
		if (pe && strcmp(pe, "0") == 0)
			printf("macbox: kernel personality disabled by MACBOX_PERSONALITY=0 (SIGILL path)\n");
		else if (trace_buf || usr2_opcode || prof_tab)
			// These debug aids hook the SIGILL path; on the fast path they
			// would only see what the kernel declines.
			printf("macbox: kernel personality off for MACBOX_TRACE/MACBOX_USR2_OPCODE/MACBOX_PROFILE (SIGILL path)\n");
		else {
			// F_CACHE: CPUSH/CINV/MOVEC to CACR in the kernel too (the
			// 68040 ROM flushes after every BlockMove); needs root.
			int fl = M68K_MACOS_F_ALINE | M68K_MACOS_F_PRIV | M68K_MACOS_F_CACHE;
			if (!pe || strcmp(pe, "nostats") != 0)
				fl |= M68K_MACOS_F_STATS;
			// F_FASTASM (patches/kernel/0070, docs/performance-030.md): the
			// kernel's assembly path for Line-A and the common SR
			// instructions. MACBOX_KASM=0 keeps the C path for A/B tests.
			// A kernel without 0070 rejects the flag: retry without it.
			// F_EMULOP (patches/kernel/0071, needs F_FASTASM): EMUL_OPs
			// ($71xx) go straight to EmulOpEntry instead of a SIGILL.
			// MACBOX_KEMULOP=0 keeps them on SIGILL.
			// F_KFLUSH (patches/kernel/0100, 68040, needs F_EMULOP and
			// F_CACHE): BlockMove's flush and line/page CINV/CPUSH pushed
			// in the trap, without a cacheflush() call. MACBOX_KFLUSH=0
			// keeps the EmulOp and the system call.
			const char *ka = getenv("MACBOX_KASM"), *ke = getenv("MACBOX_KEMULOP");
			const char *kf = getenv("MACBOX_KFLUSH");
			if (!ka || strcmp(ka, "0") != 0) {
				fl |= M68K_MACOS_F_FASTASM;
				if (!ke || strcmp(ke, "0") != 0) {
					fl |= M68K_MACOS_F_EMULOP;
					if (!kf || strcmp(kf, "0") != 0)
						fl |= M68K_MACOS_F_KFLUSH;
				}
			}
			macbox_vcpu.vbr = 0;		// Mac vectors at address 0
			macbox_vcpu.alt_sp = 0;
			macbox_vcpu.emulop_entry = (uint32)EmulOpEntry;
			int r = prctl(PR_M68K_MACOS, PR_M68K_MACOS_ENABLE, (unsigned long)&macbox_vcpu, fl, 0);
			if (r < 0 && errno == EINVAL && (fl & M68K_MACOS_F_KFLUSH)) {
				fl &= ~M68K_MACOS_F_KFLUSH;	// kernel without 0100, or not a 68040
				r = prctl(PR_M68K_MACOS, PR_M68K_MACOS_ENABLE, (unsigned long)&macbox_vcpu, fl, 0);
			}
			if (r < 0 && errno == EINVAL && (fl & M68K_MACOS_F_EMULOP)) {
				fl &= ~M68K_MACOS_F_EMULOP;	// kernel without 0071
				r = prctl(PR_M68K_MACOS, PR_M68K_MACOS_ENABLE, (unsigned long)&macbox_vcpu, fl, 0);
			}
			if (r < 0 && errno == EINVAL && (fl & M68K_MACOS_F_FASTASM)) {
				fl &= ~M68K_MACOS_F_FASTASM;	// kernel without 0070
				r = prctl(PR_M68K_MACOS, PR_M68K_MACOS_ENABLE, (unsigned long)&macbox_vcpu, fl, 0);
			}
			if (r < 0 && errno == EPERM) {
				fl &= ~(M68K_MACOS_F_CACHE | M68K_MACOS_F_KFLUSH);
				r = prctl(PR_M68K_MACOS, PR_M68K_MACOS_ENABLE, (unsigned long)&macbox_vcpu, fl, 0);
			}
			if (r == 0) {
				personality_flags = fl;
				// TRAP #n from Mac RAM/ROM goes to the Mac's own vectors
				// ($80 + 4n) instead of being a Linux system call (TRAP #0)
				// or a SIGILL. Not a sandbox: Mac code can still jump into
				// macbox's code, which shares the address space.
				bool traps = prctl(PR_M68K_MACOS, PR_M68K_MACOS_TRAPS,
				                   (unsigned long)RAMBaseMac, (unsigned long)(ROMBaseMac + ROMSize), 0) == 0;
				mac_traps_redirected = traps;
				printf("macbox: kernel personality on (A-line and SR fast path, flags %x%s)\n",
				       fl, traps ? ", Mac TRAPs to Mac vectors" : "");
			} else
				printf("macbox: kernel personality not available (%s), SIGILL path\n", strerror(errno));
		}
	}
	// (here, not in EtherInit: InitAll runs before the personality is set up)
	if (!macbox_mac_counters_ok() && PrefsFindString("ether"))
		printf("macbox: ether: no Mac progress counters (MACBOX_PERSONALITY=nostats); "
		       "the receive gate falls back to 60 Hz ticks\n");
	extern void CrashInit(void);	// crash_macbox.cpp: restart keys, hang watchdog
	CrashInit();

	// macbox snapshot: map the RAM image, restore devices (docs/snapshots.md)
	if (snapshot_restoring()) {
		if (!snapshot_restore_prepare(scratch, SCRATCH_MEM_SIZE)) {
			ExitAll();
			return 1;
		}
		memcpy(last_xpram, XPRAM, XPRAM_SIZE);
	}

	// A local Finder-launched app may use slirp. Its receive thread
	// wakes both sleepers before waiting for guest progress. Direct
	// devices, installers, booting a desktop and preload stay out.
	const char *nap = getenv("MACBOX_APP_NAP");
	if (const char *b = getenv("MACBOX_ELAPSED_TICKS"))
		pending_ticks.elapsed = strcmp(b, "0") != 0;
	const char *sa_name = PrefsFindString("seriala"), *sb_name = PrefsFindString("serialb");
	const char *ether = PrefsFindString("ether");
	bool restored = snapshot_restoring() && appmac_name() && !ether;
	bool local_app = getenv("MACBOX_DESKTOP_TARGET_PATH") && (!ether || !strcmp(ether, "slirp"));
	input_wait_enabled = desk_window_mode && (restored || local_app) &&
		!getenv("MACBOX_PRELOAD") && !getenv("MACBOX_INSTALLER") && !snapshot_preparing_app() &&
		PrefsFindBool("idlewait") && PrefsFindBool("nolinuxterminal") &&
		!PrefsFindBool("udptunnel") && !NubusPassthroughActive() &&
		(!sa_name || !strcmp(sa_name, "none")) && (!sb_name || !strcmp(sb_name, "none"));
	const char *quiet = getenv("MACBOX_QUIET_IDLE");
	quiet_enabled = input_wait_enabled && pending_ticks.elapsed && (!quiet || strcmp(quiet, "0"));
	nap_enabled = input_wait_enabled && background_nap_wanted(restored, local_app, nap);
	if (nap_enabled) printf("macbox: background idle suspension enabled (120 ms limit)\n");
	// While a sound plays, wait for the next tick rather than 10 ms
	// (MacboxSoundWait). Off: MACBOX_SOUND_WAIT=0 or /etc/macbox/no-sound-wait.
	const char *sound_wait = getenv("MACBOX_SOUND_WAIT");
	sound_wait_enabled = desk_window_mode && (!sound_wait || strcmp(sound_wait, "0")) &&
		access("/etc/macbox/no-sound-wait", F_OK) != 0;

	// The tick signal (tick_signal_start), before the tick thread reads
	// tick_signal. Off: MACBOX_TICK_SIGNAL=0 or /etc/macbox/no-tick-signal
	// (access() only: Landlock already hides the folder from open()).
	// Without a timer the tick thread keeps its 60 Hz loop.
	{
		const char *ts = getenv("MACBOX_TICK_SIGNAL");
		if ((ts && !strcmp(ts, "0")) || access("/etc/macbox/no-tick-signal", F_OK) == 0)
			printf("macbox: tick signal off; the tick thread times the 60 Hz interrupt\n");
		else
			tick_signal = tick_signal_start();
	}
	// The wait pace (wait_pace.h): no foreground sleep while the Mac
	// computes or times a loop, and every idle wait ends at its tick
	// deadline. Off: MACBOX_WAIT_PACE=0 or /etc/macbox/no-wait-pace.
	{
		const char *wp = getenv("MACBOX_WAIT_PACE");
		wait_pace_enabled = input_wait_enabled && (!wp || strcmp(wp, "0")) &&
			access("/etc/macbox/no-wait-pace", F_OK) != 0;
		if (input_wait_enabled && !wait_pace_enabled)
			printf("macbox: wait pace off; idle waits as before\n");
	}

	// The Time Manager's clock bound (timer_bound.h): the 60 Hz handler
	// reads the realtime clock only when a task may be due. It needs
	// the periods the interrupt claims, so not with elapsed ticks off.
	// Off: MACBOX_TIMER_BOUND=0 or /etc/macbox/no-timer-bound.
	{
		extern bool timer_bound_enabled;	// timer.cpp
		const char *tb = getenv("MACBOX_TIMER_BOUND");
		timer_bound_enabled = pending_ticks.elapsed && (!tb || strcmp(tb, "0")) &&
			access("/etc/macbox/no-timer-bound", F_OK) != 0;
		if (!timer_bound_enabled)
			printf("macbox: timer clock bound off; the Time Manager reads the clock on every tick\n");
	}

	// Virtual interrupts without a signal (patches/kernel/0150): the
	// kernel takes SIG_IRQ itself where sigirq_handler would only count
	// the tick and push the level-1 frame. Needs the personality on this
	// thread, the Mac's. Off: MACBOX_VIRQ=0, /etc/macbox/no-virq or the
	// boot word nomacvirq (macbox-start); a kernel without 0150 says
	// EINVAL and everything stays on the handler.
	if (personality_flags) {
		const char *vq = getenv("MACBOX_VIRQ");
		if ((vq && !strcmp(vq, "0")) || access("/etc/macbox/no-virq", F_OK) == 0)
			printf("macbox: virq off; SIG_IRQ always runs its handler\n");
		else {
			macbox_virq.intflags = (uint32)&InterruptFlags;
			macbox_virq.timer_bits = INTFLAG_60HZ;
			macbox_virq.wake = (uint32)&sound_waiting;
			macbox_virq.stack_limit = RAMBaseMac + RAMSize;
			macbox_virq.max_periods = TickSignalCount(0, false).cap;
			if (tick_signal) {	// a 60 Hz kernel's rounded interval
				macbox_virq.pace_period = tick_interval.period;
				macbox_virq.pace_interval = tick_interval.interval;
			}
			macbox_virq.inhibit = tick_inhibit;
			virq_on = prctl(PR_M68K_MACOS, PR_M68K_MACOS_VIRQ, (unsigned long)&macbox_virq,
			                SIG_IRQ, 0) == 0;
			if (virq_on)
				printf("macbox: virq on: the kernel delivers the Mac's interrupts without a signal frame\n");
			else
				printf("macbox: virq not available (%s); SIG_IRQ runs its handler\n", strerror(errno));
		}
	}
	// The tick-paced virq (patches/kernel/0151): the kernel's own tick
	// times the 60 Hz interrupt in place of the POSIX timer, with the
	// timer's interval, and takes it without a signal while the Mac runs.
	// Off: MACBOX_TICK_VIRQ=0, /etc/macbox/no-tick-virq or the boot word
	// nomactickvirq (macbox-start); a kernel without 0151 says EINVAL and
	// the POSIX timer stays.
	if (virq_on && tick_signal) {
		const char *tv = getenv("MACBOX_TICK_VIRQ");
		if ((tv && !strcmp(tv, "0")) || access("/etc/macbox/no-tick-virq", F_OK) == 0)
			printf("macbox: tick-paced virq off; a POSIX timer times the 60 Hz interrupt\n");
		else {
			// The kernel counts the expiries from the last jiffy before
			// the call: its first tick adds a whole jiffy, read from no
			// clock. Start the wait deadlines (wait_phase) a jiffy back
			// too, or on a 60 Hz kernel each falls a jiffy after the tick
			// it waits for; at 100 Hz they can now fall a jiffy early,
			// where a wait only ends sooner (wait_pace.h, TickPhase).
			struct timespec res;
			int64 jiffy = clock_getres(CLOCK_MONOTONIC, &res) == 0 && !res.tv_sec ? res.tv_nsec : 0;
			int64 origin = mono_ns() - jiffy;
			tick_virq_on = prctl(PR_M68K_MACOS, PR_M68K_MACOS_TICK, tick_interval.interval,
			                     (unsigned long)&macbox_tick, 0) == 0;
			if (tick_virq_on) {
				struct itimerspec off;
				memset(&off, 0, sizeof off);
				if (timer_settime(tick_timer, 0, &off, NULL) < 0) {
					// two timers would double the Ticks: keep the POSIX one
					perror("macbox: tick-paced virq: disarming the POSIX timer");
					prctl(PR_M68K_MACOS, PR_M68K_MACOS_TICK, 0, 0, 0);
					tick_virq_on = false;
				} else {
					tick_phase_origin = origin;
					printf("macbox: tick-paced virq on: the kernel's tick times the 60 Hz interrupt\n");
				}
			} else
				printf("macbox: tick-paced virq not available (%s); a POSIX timer times the 60 Hz interrupt\n",
				       strerror(errno));
		}
	}

	// 60Hz tick, with a small stack (the default reserves RLIMIT_STACK,
	// 8 MB of address space, too much on a 10 MB machine). Its sleep can be
	// interrupted by the watchdog (macbox_tick_watchdog) with SIG_TICK_KICK.
	// With the tick signal it wakes once a second (tick_seconds).
	{
		struct sigaction ka;
		memset(&ka, 0, sizeof ka);
		ka.sa_handler = tick_kick_handler;
		ka.sa_flags = SA_ONSTACK;		// no SA_RESTART: the sleep returns EINTR
		sigaction(SIG_TICK_KICK, &ka, NULL);
		pthread_attr_t attr;
		pthread_attr_init(&attr);
		pthread_attr_setstacksize(&attr, 128 * 1024);
		// The tick thread starts its schedule at its first clock read,
		// microseconds after this one (tick_func).
		if (!tick_signal) tick_phase_origin = mono_ns();
		wait_phase.start(tick_phase_origin);
		int err = pthread_create(&tick_thread, &attr, tick_func, NULL);
		pthread_attr_destroy(&attr);
		tick_thread_active = err == 0;
		if (!tick_thread_active) { fprintf(stderr, "macbox: tick thread: %s\n", strerror(err)); return 1; }
	}

	if (snapshot_restoring())
		printf("macbox: resuming from the snapshot\n");
	else
		printf("macbox: jumping into ROM at 0x%08x\n", (unsigned)(ROMBaseMac + 0x2a));
	// Everything that needs root is done: become the --user for good
	// (before snapshot_resume: a snapshot's open files are reopened as the user)
	MacboxDropPrivileges();
	// The print service's sockets: as the user (macprintd reads the uid
	// with SO_PEERCRED), before seccomp refuses socket(AF_UNIX)
	PrintPrepare();
	// rlimits, seccomp (docs/sandbox.md). With the kernel's TRAP redirection
	// a TRAP #0 in Mac RAM/ROM never reaches the system-call entry, so the
	// filter needs no instruction-pointer check (which would also turn off
	// the kernel's per-system-call allow cache for every call)
	MacboxSandboxLock(mac_traps_redirected ? 0 : ROMBaseMac + ROMSize);
	FlushCodeCache(NULL, 0);
	if (snapshot_restoring())
		snapshot_resume();		// macbox snapshot: never returns
	macbox_start_rom(RAMBaseMac + 0x8000, ROMBaseMac + 0x2a);
	return 0;
}
