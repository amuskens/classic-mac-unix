/*
 * UnixTest: checks the Mac's "Unix" volume (the user's Linux home folder,
 * shared by macbox's extfs) from the Mac side. Retro68, 68k; put it in
 * "System Folder:Startup Items" on a COPY of the Mac disk (run-test.sh does).
 *   1. reads  Unix:from-linux.txt   (made on Linux by the test)
 *   2. writes Unix:from-mac.txt     (Linux checks its owner: the user macbox
 *                                    runs as, docs/accounts.md)
 * Files are named by the volume's vRefNum and the root dirID, as Standard
 * File gives them to applications. The result codes are in the file, in
 * the name of an empty file "uv..r..c..o..w..n..p.." next to it, and in a
 * window at the bottom of the screen, which closes after 2 minutes.
 * PBHOpen, not PBHOpenDF: Basilisk's extfs has no OpenDF (paramErr).
 */
#include <Quickdraw.h>
#include <Windows.h>
#include <Fonts.h>
#include <Events.h>
#include <Files.h>
#include <Memory.h>
#include <string.h>
#include <stdio.h>

#define fsRtDirID 2L	/* the root directory of a volume */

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

/* HGetFInfo and HSetFInfo take an HFileParam. Only the catalog calls
   may use the additional fields in HFileInfo. Keep the extra space
   allocated so a regression reports failure without damaging the stack. */
static int check_file_info(short vref)
{
	union {
		HParamBlockRec pb;
		unsigned char bytes[sizeof(HFileInfo)];
	} buf;
	Str255 name = "\pfrom-mac.txt";
	unsigned char guard[sizeof(HFileInfo) - sizeof(HFileParam)];
	memset(guard, 0xa5, sizeof guard);
	memset(&buf, 0, sizeof buf);
	memcpy(buf.bytes + sizeof(HFileParam), guard, sizeof guard);
	HFileParam *f = &buf.pb.fileParam;
	f->ioVRefNum = vref;
	f->ioDirID = fsRtDirID;
	f->ioNamePtr = name;
	if (PBHGetFInfoSync(&buf.pb) != noErr) return 0;
	int intact = !memcmp(buf.bytes + sizeof(HFileParam), guard, sizeof guard);

	/* A set must not copy the guard into the new file's extended info. */
	memcpy(buf.bytes + sizeof(HFileParam), guard, sizeof guard);
	f->ioFlFndrInfo.fdType = 'TEXT';
	f->ioFlFndrInfo.fdCreator = 'ttxt';
	f->ioDirID = fsRtDirID;
	if (PBHSetFInfoSync(&buf.pb) != noErr) return 0;

	CInfoPBRec cat = {0};
	FXInfo empty = {0};
	cat.hFileInfo.ioVRefNum = vref;
	cat.hFileInfo.ioDirID = fsRtDirID;
	cat.hFileInfo.ioNamePtr = name;
	return PBGetCatInfoSync(&cat) == noErr && intact &&
	       cat.hFileInfo.ioFlFndrInfo.fdType == 'TEXT' &&
	       cat.hFileInfo.ioFlFndrInfo.fdCreator == 'ttxt' &&
	       !memcmp(&cat.hFileInfo.ioFlXFndrInfo, &empty, sizeof empty);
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
	Str255 vname;

	/* Find the "Unix" volume, then name files by vRefNum + root dirID, the
	   way Standard File hands them to applications. Zeroed parameter blocks
	   (the Retro68 glue for HOpen/FSWrite leaves unused fields as garbage). */
	HParamBlockRec hpb;
	memset(&hpb, 0, sizeof hpb);
	memcpy(vname, "\pUnix:", 6);
	hpb.volumeParam.ioNamePtr = vname;
	hpb.volumeParam.ioVolIndex = -1;
	OSErr verr = PBHGetVInfoSync(&hpb);
	short vref = hpb.volumeParam.ioVRefNum;
	sprintf(msg, "volume Unix: %d (vRefNum %d)", verr, vref);
	show(msg);

	long n = 0;
	short ref = 0;
	memset(&hpb, 0, sizeof hpb);
	hpb.ioParam.ioVRefNum = vref;
	hpb.fileParam.ioDirID = fsRtDirID;
	hpb.ioParam.ioNamePtr = (StringPtr)"\pfrom-linux.txt";
	hpb.ioParam.ioPermssn = fsRdPerm;
	OSErr rerr = PBHOpenSync(&hpb);
	if (rerr == noErr) {
		ParamBlockRec pb;
		ref = hpb.ioParam.ioRefNum;
		memset(&pb, 0, sizeof pb);
		pb.ioParam.ioRefNum = ref;
		pb.ioParam.ioBuffer = in;
		pb.ioParam.ioReqCount = sizeof in - 1;
		pb.ioParam.ioPosMode = fsFromStart;
		OSErr e = PBReadSync(&pb);
		n = pb.ioParam.ioActCount;
		if (e != noErr && e != eofErr) rerr = e;
		FSClose(ref);
	}
	if (n < 0 || n >= (long)sizeof in) n = 0;
	in[n] = 0;
	char *nl = strpbrk(in, "\r\n");
	if (nl) *nl = 0;
	sprintf(msg, "read from-linux.txt: %d \"%.60s\"", rerr, in);
	show(msg);

	/* The same file by full pathname, for comparison */
	memset(&hpb, 0, sizeof hpb);
	hpb.ioParam.ioNamePtr = (StringPtr)"\pUnix:from-linux.txt";
	hpb.ioParam.ioPermssn = fsRdPerm;
	OSErr perr = PBHOpenSync(&hpb);
	if (perr == noErr) FSClose(hpb.ioParam.ioRefNum);

	memset(&hpb, 0, sizeof hpb);
	hpb.fileParam.ioVRefNum = vref;
	hpb.fileParam.ioDirID = fsRtDirID;
	hpb.fileParam.ioNamePtr = (StringPtr)"\pfrom-mac.txt";
	OSErr cerr = PBHCreateSync(&hpb);
	int info_ok = cerr == noErr && check_file_info(vref);
	memset(&hpb, 0, sizeof hpb);
	hpb.ioParam.ioVRefNum = vref;
	hpb.fileParam.ioDirID = fsRtDirID;
	hpb.ioParam.ioNamePtr = (StringPtr)"\pfrom-mac.txt";
	hpb.ioParam.ioPermssn = fsRdWrPerm;
	OSErr oerr = PBHOpenSync(&hpb);
	ref = hpb.ioParam.ioRefNum;
	OSErr eerr = oerr, werr = oerr;
	long len = 0;
	if (oerr == noErr) {
		sprintf(out, "hello from Mac OS; from-linux.txt said: \"%s\" (read %d, create %d)\nfile info %s\n",
		        in, rerr, cerr, info_ok ? "PASS" : "FAIL");
		ParamBlockRec pb;
		memset(&pb, 0, sizeof pb);
		pb.ioParam.ioRefNum = ref;
		eerr = PBSetEOFSync(&pb);
		memset(&pb, 0, sizeof pb);
		pb.ioParam.ioRefNum = ref;
		pb.ioParam.ioBuffer = out;
		pb.ioParam.ioReqCount = strlen(out);
		pb.ioParam.ioPosMode = fsFromStart;
		werr = PBWriteSync(&pb);
		len = pb.ioParam.ioActCount;
		FSClose(ref);
		FlushVol(NULL, vref);
	}
	sprintf(msg, "write from-mac.txt: create %d open %d seteof %d write %d (%ld bytes)",
	        cerr, oerr, eerr, werr, len);
	show(msg);
	sprintf(msg, "full pathname Unix:from-linux.txt: open %d", perr);
	show(msg);
	/* The codes again as the name of an empty file, which Linux sees even
	   if the write failed: u v<vol> r<read> c<create> o<open> w<write>
	   n<bytes> p<open by full pathname> */
	Str255 diag;
	sprintf((char *)diag + 1, "uv%dr%dc%do%dw%dn%ldp%d", verr, rerr, cerr, oerr, werr, len, perr);
	diag[0] = strlen((char *)diag + 1);
	if (diag[0] > 31) diag[0] = 31;
	memset(&hpb, 0, sizeof hpb);
	hpb.fileParam.ioVRefNum = vref;
	hpb.fileParam.ioDirID = fsRtDirID;
	hpb.fileParam.ioNamePtr = diag;
	PBHCreateSync(&hpb);
	FlushVol(NULL, vref);

	unsigned long end = TickCount() + 120 * 60;
	while (TickCount() < end) {
		EventRecord ev;
		if (WaitNextEvent(mDownMask | keyDownMask, &ev, 60, NULL))
			break;
	}
	return 0;
}
