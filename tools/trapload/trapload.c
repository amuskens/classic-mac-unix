/*
 * TrapLoad: a Toolbox-trap-heavy workload for measuring the macbox trap
 * paths (kernel Mac personality vs SIGILL; docs/kernel-personality.md).
 * Built with Retro68 (tools/trapload/build.sh), installed in
 * "System Folder:Startup Items" on a COPY of the Mac disk
 * (tools/trapload/make-disk.sh), driven from Linux by tools/trapload/run.sh.
 *
 * Each iteration makes about 20 A-line calls: Memory Manager (NewHandle,
 * HLock, HUnlock, DisposeHandle, NewPtr, DisposePtr, BlockMove), QuickDraw
 * (SetPort, SetRect, EraseRect, FrameRect, InvertRect, MoveTo, LineTo,
 * DrawString, Random) and TickCount / OSEventAvail. No WaitNextEvent inside
 * a round, so no other process runs while it is measured.
 *
 * Progress goes to ApplScratch ($A78, 12 bytes), which Linux reads through
 * /proc/PID/mem (macbox maps Mac RAM at 0):
 *   $A78 'TLD1'   $A7C state (1 launched, 2 running, 3 done)
 *   $A7E round    $A80 total ticks of the finished rounds
 */
#include <Quickdraw.h>
#include <Windows.h>
#include <Fonts.h>
#include <Events.h>
#include <Memory.h>
#include <OSUtils.h>
#include <string.h>
#include <stdio.h>

#define ROUNDS	6
#define ITERS	4000

static WindowPtr win;
static int line_y = 16;

static void mailbox(int state, int round, unsigned long ticks)
{
	*(volatile unsigned long *)0xA78 = 0x544C4431;	/* 'TLD1' */
	*(volatile unsigned short *)0xA7C = state;
	*(volatile unsigned short *)0xA7E = round;
	*(volatile unsigned long *)0xA80 = ticks;
}

static void out(const char *s)
{
	Str255 ps;
	int n = strlen(s);
	ps[0] = n;
	memcpy(ps + 1, s, n);
	SetPort(win);
	MoveTo(8, line_y);
	DrawString(ps);
	line_y += 13;
}

static void round_work(void)
{
	static char buf[64];
	Rect r;
	EventRecord ev;
	int i;

	for (i = 0; i < ITERS; i++) {
		Handle h = NewHandle(256);
		HLock(h);
		HUnlock(h);
		DisposeHandle(h);
		Ptr p = NewPtr(64);
		BlockMove("TrapLoad", p, 8);
		DisposePtr(p);
		SetPort(win);
		SetRect(&r, 300, 200, 300 + (i & 63), 240);
		EraseRect(&r);
		FrameRect(&r);
		InvertRect(&r);
		MoveTo(300, 260);
		LineTo(360, 260 + (Random() & 15));
		MoveTo(300, 290);
		DrawString((ConstStringPtr)"\pTrapLoad");
		(void)TickCount();
		(void)OSEventAvail(0, &ev);
	}
	(void)buf;
}

int main(void)
{
	char line[80];
	unsigned long t0, t, total = 0;
	long final;
	int k;

	InitGraf(&qd.thePort);
	InitFonts();
	InitWindows();
	InitCursor();

	Rect r;
	SetRect(&r, 20, 60, 520, 400);
	win = NewWindow(NULL, &r, (ConstStringPtr)"\pmacbox TrapLoad", true, documentProc, (WindowPtr)-1, false, 0);
	SetPort(win);
	TextFont(4);	/* Monaco */
	TextSize(9);

	mailbox(1, 0, 0);
	out("TrapLoad: waiting 5 s");
	Delay(300, &final);

	for (k = 1; k <= ROUNDS; k++) {
		mailbox(2, k, total);
		t0 = TickCount();
		round_work();
		t = TickCount() - t0;
		total += t;
		sprintf(line, "round %d: %d iterations, %lu ticks", k, ITERS, t);
		out(line);
	}
	sprintf(line, "total: %d iterations, %lu ticks (%.2f ms/iteration)",
	        ROUNDS * ITERS, total, total * 1000.0 / 60.15 / (ROUNDS * ITERS));
	out(line);
	mailbox(3, ROUNDS, total);
	out("done. Click or press a key to quit.");

	for (;;) {
		EventRecord ev;
		mailbox(3, ROUNDS, total);
		if (WaitNextEvent(mDownMask | keyDownMask, &ev, 60, NULL))
			break;
	}
	return 0;
}
