/*
 *  syserr_macbox.cpp - see the Mac's system errors from Linux
 *  (docs/crash-handling.md "Crash messages").
 *
 *  Mac OS reports a crash with SysError ($A9C9, d0 = the ID). System 7's
 *  patch of it ends the application (ExitToShell, "unexpectedly quit")
 *  when it can, and draws the bomb box only when it cannot. Neither leaves
 *  a trace on the Linux side: in an app Mac the startup application is
 *  the shell, so the Mac then looks exactly as if it had quit (the
 *  Process Manager's "Restart or Shut Down" screen), and macbox ended
 *  with status 80. Speedometer's floating point error (system error 16)
 *  closed its window with no message at all.
 *
 *  macbox patches _SysError with a small trampoline in the system heap,
 *  as sf_macbox.cpp does for _Pack3, at the first idle point at task level
 *  (after the boot: the System's own patch is in by then). It writes the
 *  Toolbox trap table entry itself, so the patch is not one application's
 *  own. Its EMUL_OP only notes the call and returns to the original:
 *    +0  EMUL_OP_SYSERR
 *    +2  move.l orig(pc),-(sp) / rts
 *    +8  the original address
 *  The trampoline is in the system heap, so a snapshot keeps it; a clone
 *  finds it there and does not patch again.
 *
 *  For an ID that means a crash (not the shutdown and restart screens,
 *  disk-switch requests or boot messages) macbox prints
 *    macbox: system error 16 at 00826204 in Speedometer
 *    macbox: crash: kind=syserr id=16 pc=00826204 app=Speedometer
 *  The second line is for macbox-crash-cause (rootfs/usr/sbin), which
 *  turns it into words. An app Mac whose startup application ends soon
 *  after such an error (30 s of the Mac's running time; 150 s while it is
 *  still starting) exits MACBOX_EXIT_SYSERR (82) instead of 80
 *  (appmac_macbox.cpp), and prints the crash line of that error again
 *  first, so that the log's last one is the one that ended it.
 *
 *  Mac code can print anything through macbox and exit with any status
 *  (docs/sandbox.md): the line is a hint, not proof. macbox-crash-cause
 *  accepts only this exact form and builds its own words from the numbers.
 *
 *  (C) 2026 apple-linux project, GPL v2 or later.
 */

#include "sysdeps.h"

#include <stdio.h>
#include <string.h>

#include "cpu_emulation.h"
#include "main.h"
#include "macos_util.h"

enum { EMUL_OP_SYSERR = 0x71f6 };

static const uint8 tramp_code[] = {
	EMUL_OP_SYSERR >> 8, EMUL_OP_SYSERR & 0xff,	// +0
	0x2f, 0x3a, 0x00, 0x04,			// +2  move.l orig(pc),-(sp)
	0x4e, 0x75,				// +6  rts
	0, 0, 0, 0				// +8  orig
};
static const uint32 TRAMP_ORIG = 8;
static const uint32 SYSERR_ENTRY = 0x0e00 + 4 * 0x1c9;	// the Toolbox trap table's _SysError

static bool tried;
static int last_id;
static uint32 last_pc;
static char last_app[32];
static unsigned crashes;
// Separate limits: a storm of harmless IDs must not silence a real crash
static unsigned logged, logged_other;

// IDs that do not mean a crash: boot messages (negative: MacsBug,
// extensions off), the disk-switch requests (30, 31), the Welcome box
// (40), the shutdown alert (42), and the Process Manager's shutdown,
// restart and Force Quit screens (20000-29999)
bool SysErrIsCrash(int id)
{
	return id > 0 && id != 30 && id != 31 && id != 40 && id != 42 &&
	       !(id >= 20000 && id <= 29999);
}

// How many crash system errors there have been (appmac_macbox.cpp counts
// the Mac's seconds since the last one changed), and the last one's ID
unsigned SysErrCount(void) { return crashes; }
int SysErrLast(void) { return last_id; }

// The crash line of the last error again, for macbox-crash-cause: the
// error that ends the Mac, even past the limit of lines
void SysErrLogLast(void)
{
	if (!last_id)
		return;
	printf("macbox: crash: kind=syserr id=%d pc=%08x app=%s\n", last_id, (unsigned)last_pc, last_app);
	fflush(stdout);
}

// CurApName ($910), only the characters that cannot confuse a log reader
static void cur_app(char *out, size_t size)
{
	uint8 n = ReadMacInt8(0x910);
	size_t k = 0;
	for (uint8 i = 0; i < n && i < 31 && k + 1 < size; i++) {
		uint8 c = ReadMacInt8(0x911 + i);
		if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
		    c == ' ' || c == '.' || c == '-' || c == '_')
			out[k++] = c;
	}
	out[k] = 0;
}

bool SysErrEmulOp(uint16 opcode, M68kRegisters *r)
{
	if (opcode != EMUL_OP_SYSERR)
		return false;
	int id = (int16)r->d[0];
	// The caller: the return address the trap dispatcher left on the stack
	uint32 sp = r->a[7], pc = 0;
	if (sp >= 0x100 && sp < RAMSize - 4)
		pc = ReadMacInt32(sp) - 2;
	if (!SysErrIsCrash(id)) {
		if (logged_other < 40) {
			logged_other++;
			printf("macbox: system error %d (not a crash)\n", id);
		}
		return true;
	}
	char *app = last_app;
	cur_app(app, sizeof last_app);
	last_id = id;
	last_pc = pc;
	crashes++;
	if (logged < 40) {
		logged++;
		printf("macbox: system error %d at %08x in %s\n", id, (unsigned)pc, app[0] ? app : "?");
		printf("macbox: crash: kind=syserr id=%d pc=%08x app=%s\n", id, (unsigned)pc, app);
		fflush(stdout);
	}
	return true;
}

// Every SynchIdleTime at depth 0 (main_macbox.cpp): install once
void SysErrIdlePoint(M68kRegisters *r)
{
	if (tried || !HasMacStarted() || (uint32)r < 2 || (uint32)r >= RAMSize)
		return;
	if (ReadMacInt16((uint32)r - 2) & 0x0700)
		return;			// not at task level (EmulOpTrampoline's saved SR)
	tried = true;
	// The trap dispatcher jumps through the table entry itself; patch that.
	// In an app Mac on QEMU's Quadra 800 GetToolTrapAddress did not return
	// the entry (the reason is not known), so it is only logged.
	uint32 orig = ReadMacInt32(SYSERR_ENTRY);
	if ((orig & 1) || orig < 0x100 || orig >= RAMSize + ROMSize) {
		fprintf(stderr, "macbox: system errors: trap table entry 0x%x holds 0x%08x; not watched\n",
		        SYSERR_ENTRY, orig);
		return;
	}
	M68kRegisters q;
	memset(&q, 0, sizeof q);
	q.d[0] = 0xa9c9;
	Execute68kTrap(0xa746, &q);			// GetToolTrapAddress(_SysError)
	if (q.a[0] != orig)
		printf("macbox: system errors: GetToolTrapAddress says 0x%08x, the trap table 0x%08x\n",
		       q.a[0], orig);
	if (orig < RAMSize - 2 && ReadMacInt16(orig) == EMUL_OP_SYSERR) {
		printf("macbox: system errors: watched already (a restored snapshot)\n");
		return;
	}
	memset(&q, 0, sizeof q);
	q.d[0] = sizeof tramp_code;
	Execute68kTrap(0xa71e, &q);			// NewPtrSysClear()
	uint32 t = q.a[0];
	if (!t) {
		fprintf(stderr, "macbox: system errors: no system heap memory; not watched\n");
		return;
	}
	Host2Mac_memcpy(t, tramp_code, sizeof tramp_code);
	WriteMacInt32(t + TRAMP_ORIG, orig);
	FlushCodeCache(Mac2HostAddr(t), sizeof tramp_code);
	WriteMacInt32(SYSERR_ENTRY, t);
	printf("macbox: system errors: _SysError watched (trampoline at 0x%08x, original 0x%08x)\n", t, orig);
}
