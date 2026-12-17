/*
 * UnixTest: checks the Mac's "Unix" volume (the user's Linux home folder,
 * shared by macbox's extfs) from the Mac side. Retro68, 68k; put it in
 * "System Folder:Startup Items" on a COPY of the Mac disk (run-test.sh does).
 *   1. reads  Unix:from-linux.txt   (made on Linux by the test)
 *   2. writes Unix:from-mac.txt     (Linux checks its owner: the user macbox
 *                                    runs as, docs/accounts.md)
 * The result codes are in the file and in a window at the bottom of the
 * screen, which closes after 2 minutes. HOpen, not HOpenDF: Basilisk's
 * extfs has no OpenDF (it answers paramErr).
 */
#include <Quickdraw.h>
#include <Windows.h>
#include <Fonts.h>
#include <Events.h>
#include <Files.h>
#include <Memory.h>
#include <string.h>
#include <stdio.h>

static WindowPtr win;
static int line_y = 14;

static void show(const char *s)
{
	Str255 p;
	size_t n = strlen(s);
	if (n > 255) n = 255;
	p[0] = n;
	memcpy(p + 1, s, n);
	MoveTo(6, line_y);
	DrawString(p);
	line_y += 12;
}

int main(void)
{
	InitGraf(&qd.thePort);
	InitFonts();
	InitWindows();
	InitCursor();
	Rect r;
	SetRect(&r, 20, 480, 620, 580);
	win = NewWindow(NULL, &r, (ConstStringPtr)"\pmacbox UnixTest", true, documentProc, (WindowPtr)-1, false, 0);
	SetPort(win);
	TextFont(4);	/* Monaco */
	TextSize(9);

	char in[200], out[400], msg[300];
	long n = sizeof in - 1;
	short ref;
	OSErr rerr = HOpen(0, 0, (ConstStringPtr)"\pUnix:from-linux.txt", fsRdPerm, &ref);
	if (rerr == noErr) {
		OSErr e = FSRead(ref, &n, in);
		if (e != noErr && e != eofErr) rerr = e;
		FSClose(ref);
	}
	if (rerr != noErr) n = 0;
	in[n] = 0;
	char *nl = strpbrk(in, "\r\n");
	if (nl) *nl = 0;
	sprintf(msg, "read Unix:from-linux.txt: %d \"%.60s\"", rerr, in);
	show(msg);

	OSErr cerr = HCreate(0, 0, (ConstStringPtr)"\pUnix:from-mac.txt", 'ttxt', 'TEXT');
	OSErr oerr = HOpen(0, 0, (ConstStringPtr)"\pUnix:from-mac.txt", fsRdWrPerm, &ref);
	OSErr werr = oerr;
	long len = 0;
	if (oerr == noErr) {
		sprintf(out, "hello from Mac OS; from-linux.txt said: \"%s\" (read %d, create %d)\n",
		        in, rerr, cerr);
		len = strlen(out);
		SetEOF(ref, 0);
		werr = FSWrite(ref, &len, out);
		FSClose(ref);
		FlushVol(NULL, 0);
	}
	sprintf(msg, "write Unix:from-mac.txt: create %d open %d write %d (%ld bytes)", cerr, oerr, werr, len);
	show(msg);

	unsigned long end = TickCount() + 120 * 60;
	while (TickCount() < end) {
		EventRecord ev;
		if (WaitNextEvent(mDownMask | keyDownMask, &ev, 60, NULL))
			break;
	}
	return 0;
}
