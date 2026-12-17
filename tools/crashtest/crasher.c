/*
 * Crasher: a Mac application that misbehaves on request, for testing how
 * macbox and Mac OS deal with a crashing or hanging application
 * (docs/crash-handling.md). Built with Retro68 (tools/crashtest/build.sh),
 * installed in "System Folder:Startup Items" on a COPY of the Mac disk
 * (tools/crashtest/make-disk.sh).
 *
 * It opens a small window and waits in a WaitNextEvent loop (so the Finder
 * and everything else keep running) for an order in ApplScratch, written
 * from Linux through /proc/PID/mem (macbox maps Mac RAM at 0; mbpoke):
 *   $A78 'CRS1' (Crasher writes it: ready)   $A7C order (Linux writes it)
 *   order 1  illegal instruction (ILLEGAL, $4AFC) in Crasher's own code
 *         2  bus error: read from $D0000000 (NuBus super slot $D: a bus error
 *            on a real Mac without a card there; unmapped in a macbox)
 *         3  hang with interrupts off: move #$2700,sr then loop forever
 *         4  hang with interrupts on: loop forever (Ticks keep running)
 *         5  quit normally
 */
#include <Quickdraw.h>
#include <Windows.h>
#include <Fonts.h>
#include <Events.h>
#include <Memory.h>
#include <OSUtils.h>
#include <string.h>

#define MAILBOX ((volatile unsigned long *)0xA78)
#define ORDER   ((volatile unsigned short *)0xA7C)

static WindowPtr win;

static void say(const char *s)
{
	Str255 p;
	int n = strlen(s);
	p[0] = n;
	memcpy(p + 1, s, n);
	SetPort(win);
	Rect r;
	SetRect(&r, 0, 0, 300, 60);
	EraseRect(&r);
	MoveTo(10, 30);
	DrawString(p);
}

int main(void)
{
	InitGraf(&qd.thePort);
	InitFonts();
	InitWindows();
	InitCursor();
	Rect r;
	SetRect(&r, 60, 300, 360, 360);
	win = NewWindow(NULL, &r, (ConstStringPtr)"\pCrasher", true, documentProc, (WindowPtr)-1, false, 0);
	say("Crasher: waiting for an order from Linux");
	*ORDER = 0;
	*MAILBOX = 0x43525331;	/* 'CRS1' */
	for (;;) {
		EventRecord ev;
		WaitNextEvent(everyEvent, &ev, 10, NULL);
		switch (*ORDER) {
		case 1:
			say("Crasher: illegal instruction");
			__asm__ volatile (".short 0x4afc");
			break;
		case 2:
			say("Crasher: bus error");
			(void)*(volatile long *)0xD0000000;
			break;
		case 3:
			say("Crasher: hanging, interrupts off");
			__asm__ volatile ("move.w #0x2700,%%sr\n1: bra.s 1b" ::: "memory");
			break;
		case 4:
			say("Crasher: hanging, interrupts on");
			for (;;)
				*ORDER = 4;
			break;
		case 5:
			*MAILBOX = 0;
			return 0;
		}
	}
}
