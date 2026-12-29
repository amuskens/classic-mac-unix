/*
 *  wm_sync_macbox.cpp - an app Mac's window moves and closes in step with
 *  the desktop (docs/desktop.md, "Window moves and closes").
 *
 *  The Mac moves, closes, shows, hides and reorders its windows itself,
 *  and its screen shows the result (a window's old place painted with the
 *  Mac's desktop) before the desktop has the new shape. The desktop copied
 *  those pixels inside the old shape, so a strip of the System 7 desktop
 *  showed in a window for a moment before it moved or went away.
 *
 *  So macbox runs the Window Manager calls that do this between two
 *  EMUL_OPs. Once the Finder has been in front, it writes a stub for each
 *  into the Toolbox trap table itself (as sf_macbox.cpp does for _Pack3: a
 *  SetToolTrapAddress made at an idle point would be the current
 *  application's own patch, which the Process Manager swaps out):
 *    MoveWindow, SizeWindow, ZoomWindow, ShowWindow, HideWindow, ShowHide,
 *    SelectWindow, BringToFront, SendBehind, CloseWindow, DisposeWindow.
 *  The ROM's DragWindow calls MoveWindow through the trap table, and the
 *  Finder's close box HideWindow and DisposeWindow (which calls
 *  CloseWindow): Copland Classic's engine, which has the same stubs, logs
 *  them with the ROM and System 7.5.3 (apple/README.md there).
 *
 *  WM_BEGIN sets the sync page's busy word (video_desk.cpp, DeskWmBusy):
 *  the desktop does not poll the window meanwhile. WM_END, as the call
 *  returns, sends the shape at once from the Mac's thread, then clears
 *  busy; the desktop waits for that shape before it polls again
 *  (desktop/src/wm.c, wm_app_hold). Calls inside calls (DisposeWindow ->
 *  CloseWindow) count: only the outermost ends it. A call that empties
 *  the window list leaves busy at DESK_WM_GAP until the next window's
 *  shape or the usual empty-list wait (video_desk.cpp, empty_gap).
 *
 *  The stub (system heap, so a snapshot keeps it with the trap table; d0
 *  and a0 are free on entry and exit of these Pascal procedures, and d1,
 *  the trap word a ROM routine may look at, reaches the original):
 *    +0  moveq #which,d0 / EMUL_OP_WM_BEGIN
 *    +4  lea N+4(sp),a0 / moveq #N/2-1,d0
 *    +10 move.w -(a0),-(sp) / dbra d0,+10      a copy of the N bytes of arguments
 *    +16 movea.l orig(pc),a0 / jsr (a0)
 *    +22 moveq #which,d0 / EMUL_OP_WM_END
 *    +26 movea.l (sp)+,a0 / lea N(sp),sp / jmp (a0)
 *    +34 nop, +36 the original address
 *
 *  Quitting: ExitToShell (patched too) takes the application's windows
 *  down inside the Process Manager, and the Mac paints its desktop where
 *  they were while the window list empties; the shape that has no windows
 *  came only after the usual empty-list wait, and the desktop copied the
 *  Mac's desktop into the old shape meanwhile. So ExitToShell's stub tells
 *  the desktop first (video_desk.cpp, DeskWmQuit): the empty shape goes
 *  out before the original runs, while the windows are still on the
 *  screen, and the quitting application's windows are not sent again.
 *  ExitToShell does not return, so its stub has no second EMUL_OP:
 *    +0  moveq #which,d0 / EMUL_OP_WM_BEGIN
 *    +4  movea.l orig(pc),a0 / jmp (a0)
 *    +10 nop, +12 the original address
 *
 *  MACBOX_WM_SYNC=off leaves the traps alone.
 *
 *  (C) 2026 apple-linux project, GPL v2 (same as Basilisk II).
 */

#include "sysdeps.h"

#include <stdlib.h>
#include <string.h>

#include "cpu_emulation.h"
#include "main.h"
#include "macos_util.h"
#include "emul_op.h"

enum { EMUL_OP_WM_BEGIN = 0x71f8, EMUL_OP_WM_END = 0x71f9 };	// (Copland Classic's are the same)

static const uint8 wm_code[] = {
	0x70, 0x00,				// +0  moveq #which,d0
	EMUL_OP_WM_BEGIN >> 8, EMUL_OP_WM_BEGIN & 0xff,	// +2
	0x41, 0xef, 0x00, 0x00,			// +4  lea N+4(sp),a0
	0x70, 0x00,				// +8  moveq #N/2-1,d0
	0x3f, 0x20,				// +10 move.w -(a0),-(sp)
	0x51, 0xc8, 0xff, 0xfc,			// +12 dbra d0,+10
	0x20, 0x7a, 0x00, 0x12,			// +16 movea.l orig(pc),a0
	0x4e, 0x90,				// +20 jsr (a0)
	0x70, 0x00,				// +22 moveq #which,d0
	EMUL_OP_WM_END >> 8, EMUL_OP_WM_END & 0xff,	// +24
	0x20, 0x5f,				// +26 movea.l (sp)+,a0
	0x4f, 0xef, 0x00, 0x00,			// +28 lea N(sp),sp
	0x4e, 0xd0,				// +32 jmp (a0)
	0x4e, 0x71,				// +34 nop
	0, 0, 0, 0				// +36 orig
};
static const uint32 WM_ORIG = 36;

// ExitToShell's stub: tell the desktop, then the original (no return)
static const uint8 quit_code[] = {
	0x70, 0x00,				// +0  moveq #which,d0
	EMUL_OP_WM_BEGIN >> 8, EMUL_OP_WM_BEGIN & 0xff,	// +2
	0x20, 0x7a, 0x00, 0x06,			// +4  movea.l orig(pc),a0
	0x4e, 0xd0,				// +8  jmp (a0)
	0x4e, 0x71,				// +10 nop
	0, 0, 0, 0				// +12 orig
};
static const uint32 QUIT_ORIG = 12;
static const uint16 TRAP_EXIT_TO_SHELL = 0xa9f4;

static const struct { uint16 trap; uint8 args; const char *name; } wm_traps[] = {
	{ 0xa91b, 10, "MoveWindow" },		// (w, h, v, front)
	{ 0xa91d, 10, "SizeWindow" },		// (w, width, height, update)
	{ 0xa83a, 8, "ZoomWindow" },		// (w, part, front)
	{ 0xa915, 4, "ShowWindow" },
	{ 0xa916, 4, "HideWindow" },
	{ 0xa908, 6, "ShowHide" },		// (w, show)
	{ 0xa91f, 4, "SelectWindow" },
	{ 0xa920, 4, "BringToFront" },
	{ 0xa921, 8, "SendBehind" },		// (w, behind)
	{ 0xa92d, 4, "CloseWindow" },
	{ 0xa914, 4, "DisposeWindow" },
	{ TRAP_EXIT_TO_SHELL, 0, "ExitToShell" },	// (last: a snapshot's stubs keep their numbers)
};
static const unsigned WM_TRAPS = sizeof wm_traps / sizeof wm_traps[0];

static inline uint32 tool_entry(uint16 trap) { return 0x0e00 + 4 * (trap & 0x3ff); }

static bool wm_on = true, patched;
static int depth;			// Mac thread: calls inside calls
static unsigned logged[WM_TRAPS];

extern bool MacboxFinderSeen(void);	// snapshot_macbox.cpp
// video_desk.cpp
extern bool DeskWmSyncWanted(void);	// an app Mac whose shapes go to the desktop
extern void DeskWmBusy(bool busy);	// the sync page's busy word
extern void DeskWmEnd(void);		// the shape, now, from the Mac's thread
extern void DeskWmQuit(void);		// the application is quitting: no windows, now

static void install(void)
{
	patched = true;			// once, whatever happens
	const char *e = getenv("MACBOX_WM_SYNC");
	if (e && !strcmp(e, "off")) {
		wm_on = false;
		printf("macbox: window sync: off (MACBOX_WM_SYNC=off)\n");
		return;
	}
	int n = 0, kept = 0;
	for (unsigned i = 0; i < WM_TRAPS; i++) {
		uint16 trap = wm_traps[i].trap;
		uint32 cur = ReadMacInt32(tool_entry(trap));
		if (cur && cur < RAMSize - WM_ORIG - 4 && ReadMacInt16(cur + 2) == EMUL_OP_WM_BEGIN) {
			kept++;			// a restored snapshot has it already
			continue;
		}
		const bool quit = trap == TRAP_EXIT_TO_SHELL;
		const uint32 size = quit ? sizeof quit_code : sizeof wm_code;
		M68kRegisters r;
		memset(&r, 0, sizeof r);
		r.d[0] = trap;
		Execute68kTrap(0xa746, &r);		// GetToolTrapAddress
		uint32 orig = r.a[0];
		if (!orig || cur != orig) {
			printf("macbox: window sync: %s is not in the trap table at 0x%x; left alone\n",
			       wm_traps[i].name, tool_entry(trap));
			continue;
		}
		memset(&r, 0, sizeof r);
		r.d[0] = size;
		Execute68kTrap(0xa71e, &r);		// NewPtrSysClear()
		uint32 t = r.a[0];
		if (!t) {
			fprintf(stderr, "macbox: window sync: no system heap memory\n");
			break;
		}
		uint8 code[sizeof wm_code];
		if (quit) {
			memcpy(code, quit_code, sizeof quit_code);
			code[1] = i;
		} else {
			memcpy(code, wm_code, sizeof wm_code);
			code[1] = code[23] = i;
			code[7] = wm_traps[i].args + 4;
			code[9] = wm_traps[i].args / 2 - 1;
			code[31] = wm_traps[i].args;
		}
		Host2Mac_memcpy(t, code, size);
		WriteMacInt32(t + (quit ? QUIT_ORIG : WM_ORIG), orig);
		FlushCodeCache(Mac2HostAddr(t), size);
		WriteMacInt32(tool_entry(trap), t);
		n++;
	}
	printf("macbox: window sync: %d of %u calls patched (Window Manager, ExitToShell)%s\n", n + kept,
	       WM_TRAPS, kept ? " (from the snapshot)" : "");
}

// Every SynchIdleTime at depth 0 (main_macbox.cpp)
void WmSyncIdlePoint(M68kRegisters *r)
{
	if (!wm_on || !HasMacStarted() || (uint32)r >= RAMSize)
		return;
	if (ReadMacInt16((uint32)r - 2) & 0x0700)
		return;			// not at task level (EmulOpTrampoline's saved SR)
	if (depth) {
		// A call never came back through its stub (an application's
		// own patch jumped elsewhere): it has ended
		printf("macbox: window sync: a Window Manager call did not return; ended at an idle point\n");
		depth = 0;
		DeskWmBusy(false);
	}
	if (!patched && DeskWmSyncWanted() && MacboxFinderSeen())
		install();
}

bool WmSyncEmulOp(uint16 opcode, M68kRegisters *r)
{
	if (opcode == EMUL_OP_WM_BEGIN) {
		unsigned which = r->d[0] & 0xff;
		if (which < WM_TRAPS && logged[which] < 2) {
			logged[which]++;
			uint32 sp = r->a[7];
			printf("macbox: window sync: %s from 0x%08x\n", wm_traps[which].name,
			       sp && sp < RAMSize - 4 ? ReadMacInt32(sp) : 0);
		}
		if (which < WM_TRAPS && wm_traps[which].trap == TRAP_EXIT_TO_SHELL) {
			DeskWmQuit();	// (no return: no WM_END, no depth)
			return true;
		}
		if (!depth++)
			DeskWmBusy(true);
		return true;
	}
	if (opcode == EMUL_OP_WM_END) {
		if (depth && !--depth) {
			DeskWmEnd();
			DeskWmBusy(false);
		}
		return true;
	}
	return false;
}
