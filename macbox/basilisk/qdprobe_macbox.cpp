/*
 *  Optional Toolbox entry counts, with normal kernel A-line dispatch.
 *  MACBOX_QD_PROBE=1 on an app clone, SIGUSR2 for cumulative counts.
 *  These are calls via the patched vectors, not time in QuickDraw.
 *  Cached addresses, custom GrafProcs and direct pixel access can bypass
 *  the vectors. A CopyBits can itself call StdBits, for example.
 *
 *  GPL v2, like the Basilisk II code it is linked with.
 */

#include "sysdeps.h"
#include "cpu_emulation.h"
#include "main.h"
#include "macos_util.h"
#include "snapshot.h"

extern bool DeskDocumentTargetFront(void);

namespace {
struct Trap {
	uint16 opcode;
	char name[16];
};
const Trap traps[] = {
	{0xa8ec, "CopyBits"},      {0xa8eb, "StdBits"},      {0xa8ef, "ScrollRect"},
	{0xa817, "CopyMask"},      {0xaa51, "CopyDeepMask"}, {0xa8a1, "FrameRect"},
	{0xa8a2, "PaintRect"},     {0xa8a3, "EraseRect"},    {0xa8a4, "InvertRect"},
	{0xa8a5, "FillRect"},      {0xa884, "DrawString"},   {0xa885, "DrawText"},
	{0xa891, "LineTo"},        {0xaa14, "RGBForeColor"}, {0xaa15, "RGBBackColor"},
	{0xaa3f, "SetEntries"},    {0xa851, "SetCursor"},    {0xa93d, "MenuSelect"},
	{0xa860, "WaitNextEvent"}, {0xa970, "GetNextEvent"}, {0xa971, "EventAvail"},
	{0xa972, "GetMouse"},      {0xa973, "StillDown"},    {0xa974, "Button"},
	{0xa975, "TickCount"},     {0xa976, "GetKeys"},      {0xa977, "WaitMouseUp"}
};
constexpr unsigned count = sizeof traps / sizeof traps[0];
constexpr unsigned stub_size = 16;
// In the system heap, separate from the instructions. Only the Mac
// thread writes these counters. Publish after all stubs are installed.
uint32 counters[count];
bool ready;

uint32 tool_address(uint16 opcode)
{
	M68kRegisters r = {};
	r.d[0] = opcode;
	Execute68kTrap(0xa746, &r);	// GetToolTrapAddress
	return r.a[0];
}

void install()
{
	// Nonrelocatable, lives as long as this instance. Never save a probe
	// in a template or replace a global System 7 trap table entry by hand.
	constexpr unsigned bytes = count * (stub_size + 4);
	M68kRegisters alloc = {};
	alloc.d[0] = bytes;
	Execute68kTrap(0xa71e, &alloc);	// NewPtrSysClear
	uint32 base = alloc.a[0];
	if (base < 0x2000 || base >= RAMSize || bytes > RAMSize - base || (base & 1)) {
		fprintf(stderr, "macbox: qdprobe: no system heap space\n");
		return;
	}
	uint32 unimplemented = tool_address(0xa89f);
	uint32 previous[count];
	for (unsigned i = 0; i < count; ++i) {
		const uint32 pc = base + i * stub_size;
		const uint32 counter = base + count * stub_size + i * 4;
		uint32 addr = tool_address(traps[i].opcode);
		previous[i] = 0;
		if (!addr || (addr & 1) || addr == unimplemented ||
		    (addr >= RAMSize && addr - ROMBaseMac >= ROMSize) ||
		    (addr >= base && addr - base < bytes))
			continue;
		previous[i] = addr;
		// No EMUL_OP, IPC, or Linux stack switch on a hit. Preserve all
		// registers and flags, including X, and the original return PC.
		WriteMacInt16(pc,      0x42e7);	// move.w ccr,-(sp)
		WriteMacInt16(pc + 2,  0x52b9);	// addq.l #1,counter
		WriteMacInt32(pc + 4,  counter);
		WriteMacInt16(pc + 8,  0x44df);	// move.w (sp)+,ccr
		WriteMacInt16(pc + 10, 0x4ef9);	// jmp previous
		WriteMacInt32(pc + 12, addr);
	}
	FlushCodeCache(Mac2HostAddr(base), count * stub_size);
	unsigned installed = 0;
	for (unsigned i = 0; i < count; ++i) {
		const uint16 opcode = traps[i].opcode;
		if (!previous[i] || tool_address(opcode) != previous[i])
			continue;
		const uint32 pc = base + i * stub_size;
		M68kRegisters r = {};
		r.d[0] = opcode;
		r.a[0] = pc;
		Execute68kTrap(0xa647, &r);	// SetToolTrapAddress for this process
		if (tool_address(opcode) == pc) {
			counters[i] = base + count * stub_size + i * 4;
			++installed;
		}
	}
	fprintf(stderr, "macbox: qdprobe: installed %u/%u Toolbox counters\n", installed, count);
	__atomic_store_n(&ready, installed != 0, __ATOMIC_RELEASE);
}
}

// Called only at a top-level idle point. A clone's RAM is private and
// a snapshot of a clone is already forbidden. Ordinary cold boots and
// the app that prepares the reusable snapshot stay completely unpatched.
void QdProbeIdlePoint(M68kRegisters *r)
{
	static bool checked, pending;
	if (!checked) {
		checked = true;
		const char *v = getenv("MACBOX_QD_PROBE");
		pending = v && !strcmp(v, "1") && snapshot_restoring() && !TwentyFourBitAddressing;
	}
	if (!pending || !HasMacStarted() || (uint32)r < 2 || (uint32)r >= RAMSize ||
	    (ReadMacInt16((uint32)r - 2) & 0x0700) || !DeskDocumentTargetFront() ||
	    !ReadMacInt32(0xa1c))
		return;
	pending = false;	// Execute68kTrap may itself reenter the idle path
	install();
}

// Main thread SIGUSR2. One bounded write, no formatting library calls.
// Omit uninstalled traps so an unavailable count cannot look like zero.
void QdProbeDump(void)
{
	if (!__atomic_load_n(&ready, __ATOMIC_ACQUIRE)) return;
	char line[16 + count * (sizeof traps[0].name + 12)] = "  qdprobe:";
	char *p = line + sizeof("  qdprobe:") - 1;
	for (unsigned i = 0; i < count; ++i) {
		if (!counters[i]) continue;
		*p++ = ' ';
		for (const char *s = traps[i].name; *s; ++s) *p++ = *s;
		*p++ = '=';
		uint32 n = ReadMacInt32(counters[i]);
		char digits[10];
		int k = 0;
		do {
			digits[k++] = '0' + n % 10;
			n /= 10;
		} while (n);
		while (k) *p++ = digits[--k];
	}
	*p++ = '\n';
	write(2, line, p - line);
}
