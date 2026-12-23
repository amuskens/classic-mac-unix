/*
 * SF Probe - a test application for native Standard File
 * (docs/native-file-dialogs.md, tools/desktop/file-dialog-test.py).
 * Retro68, 68k, System 7.
 *
 * When "sfprobe.go" appears at the top of the shared folder, it makes six
 * Standard File calls in a row and writes what each
 * returned to "sfprobe.log" at the top of the shared folder (the ExtFS
 * volume), one line per call, so the test can read them from Linux:
 *   1 StandardGetFile, every file          (native)
 *   2 StandardPutFile "Probe Out"          (native; writes the file)
 *   3 SFGetFile, every file                (native)
 *   4 SFPutFile "Old Style"                (native; writes through the WD)
 *   5 StandardGetFile, 'TEXT' only         (native)
 *   6 CustomGetFile                        (the Mac's own dialog)
 * and, if "sfprobe.places" is at the top of the shared folder too:
 *   7 StandardGetFile, every file          (native; reads the file's start)
 *   8 StandardPutFile "Home Out"           (native; writes the file)
 * then quits. If "sfprobe.custom" is there, it makes two calls instead:
 *   c CustomPutFile with DLOG 300 and a dialog hook   (native, by proxy:
 *     the hook adds a menu item, toggles a checkbox, and reports what it
 *     was called with)
 *   d CustomGetFile with DLOG 301 and a hook that shows a menu late and
 *     sets it by the selected file
 * macbox does that only for applications in its list; the test puts this
 * one ('SFPR') into /etc/macbox/native-custom-dialogs.
 */
#include <Quickdraw.h>
#include <Windows.h>
#include <Menus.h>
#include <Fonts.h>
#include <Dialogs.h>
#include <Events.h>
#include <Files.h>
#include <StandardFile.h>
#include <TextEdit.h>
#include <string.h>
#include <stdio.h>

enum { kExtFSID = 0x6261 };	/* Basilisk's ExtFS, the "Unix" volume */
static short gVol;

static short ExtFSVolume(void)
{
	HParamBlockRec pb;
	short i;
	for (i = 1; i < 64; i++) {
		memset(&pb, 0, sizeof pb);
		pb.volumeParam.ioVolIndex = i;
		if (PBHGetVInfoSync(&pb) != noErr) break;
		if (pb.volumeParam.ioVFSID == kExtFSID) return pb.volumeParam.ioVRefNum;
	}
	return 0;
}

static void Log(const char *line)
{
	FSSpec fs;
	short ref;
	long n = strlen(line);
	if (!gVol) return;
	FSMakeFSSpec(gVol, 2, "\psfprobe.log", &fs);
	FSpCreate(&fs, 'ttxt', 'TEXT', 0);
	if (FSpOpenDF(&fs, fsRdWrPerm, &ref) != noErr) return;
	SetFPos(ref, fsFromLEOF, 0);
	FSWrite(ref, &n, line);
	n = 1;
	FSWrite(ref, &n, "\n");
	FSClose(ref);
}

static void Name(char *out, const unsigned char *p)
{
	memcpy(out, p + 1, p[0]);
	out[p[0]] = 0;
}

static void Type(char *out, OSType t)
{
	out[0] = t >> 24; out[1] = t >> 16; out[2] = t >> 8; out[3] = t; out[4] = 0;
	if (!t) strcpy(out, "0000");
}

static void LogStd(const char *what, const StandardFileReply *r)
{
	char line[200], name[64], type[5];
	Name(name, r->sfFile.name);
	Type(type, r->sfType);
	sprintf(line, "%s good=%d replacing=%d unix=%d dir=%ld name=%s type=%s",
	        what, r->sfGood ? 1 : 0, r->sfReplacing ? 1 : 0, r->sfFile.vRefNum == gVol,
	        (long)r->sfFile.parID, r->sfGood ? name : "-", r->sfGood ? type : "-");
	Log(line);
}

static void Write(short ref, const char *text)
{
	long n = strlen(text);
	FSWrite(ref, &n, text);
	FSClose(ref);
}

/* Step c: what the dialog hook saw */
static short gFirst, gLast, gNull, gHits, gFormat, gCheck, gRefCon, gMenu;
static char gName[64];

static pascal short Hook(short item, DialogPtr dlg, void *data)
{
	short type;
	Handle h;
	Rect box;
	Str255 text;
	(void)data;
	if (GetWRefCon((WindowPtr)dlg) != sfMainDialogRefCon)
		return item;
	gRefCon = 1;
	switch (item) {
	case sfHookFirstCall: {
		/* the menu is finished here, as applications do it */
		MenuHandle mh;
		gFirst++;
		GetDialogItem(dlg, 13, &type, &h, &box);
		/* the pop-up control's private data starts with its menu */
		mh = *(MenuHandle *)*(**(ControlHandle)h).contrlData;
		gMenu = mh != NULL;
		if (mh) {
			AppendMenu(mh, "\pMade by the hook");
			DisableItem(mh, 2);
			SetControlMaximum((ControlHandle)h, 4);
		}
		break;
	}
	case sfHookNullEvent:
		gNull++;
		break;
	case sfHookLastCall:
		gLast++;
		break;
	case 13:
		gHits++;
		break;
	case 14:
		gHits++;
		GetDialogItem(dlg, 14, &type, &h, &box);
		SetControlValue((ControlHandle)h, !GetControlValue((ControlHandle)h));
		break;
	case sfItemOpenButton:
		GetDialogItem(dlg, 13, &type, &h, &box);
		gFormat = GetControlValue((ControlHandle)h);
		GetDialogItem(dlg, 14, &type, &h, &box);
		gCheck = GetControlValue((ControlHandle)h);
		GetDialogItem(dlg, sfItemFileNameTextEdit, &type, &h, &box);
		GetDialogItemText(h, text);
		memcpy(gName, text + 1, text[0] > 63 ? 63 : text[0]);
		gName[text[0] > 63 ? 63 : text[0]] = 0;
		break;
	}
	return item;
}

/* Step d: an Open dialog whose format menu appears only at the second
 * null event after the checkbox, and follows the file selected (which
 * Standard File keeps in the reply record) */
static short gShow, gSeen, gOpenFormat, gGoodEarly;
static char gSel[64];

static pascal short OpenHook(short item, DialogPtr dlg, void *data)
{
	StandardFileReply *rp = data;
	short type;
	Handle h;
	Rect box;
	if (GetWRefCon((WindowPtr)dlg) != sfMainDialogRefCon)
		return item;
	switch (item) {
	case sfHookFirstCall:
		HideDialogItem(dlg, 11);
		break;
	case 10:
		GetDialogItem(dlg, 10, &type, &h, &box);
		SetControlValue((ControlHandle)h, !GetControlValue((ControlHandle)h));
		gShow = 3;
		return sfHookRebuildList;
	case sfHookNullEvent:
		if (gShow > 1 && --gShow == 1)
			ShowDialogItem(dlg, 11);
		if (rp->sfFile.name[0] && !EqualString(rp->sfFile.name, (StringPtr)gSel, true, true)) {
			BlockMove(rp->sfFile.name, gSel, rp->sfFile.name[0] + 1);
			gSeen++;
			if (rp->sfGood) gGoodEarly = 1;
			GetDialogItem(dlg, 11, &type, &h, &box);
			SetControlValue((ControlHandle)h, rp->sfType == 'TEXT' ? 3 : 1);
		}
		break;
	case sfItemOpenButton:
		GetDialogItem(dlg, 11, &type, &h, &box);
		gOpenFormat = GetControlValue((ControlHandle)h);
		break;
	}
	return item;
}

int main(void)
{
	StandardFileReply r;
	SFReply old;
	SFTypeList text = { 'TEXT' };
	Point where = { 80, 80 };
	char line[200], name[64], type[5];
	short ref;
	EventRecord ev;
	int i;

	InitGraf(&qd.thePort);
	InitFonts();
	InitWindows();
	InitMenus();
	TEInit();
	InitDialogs(NULL);
	InitCursor();
	/* Wait (up to 10 minutes) until the test has made its files and
	   says go: "sfprobe.go" at the top of the shared folder */
	for (i = 0; i < 1200; i++) {
		FSSpec go;
		gVol = ExtFSVolume();
		if (gVol && FSMakeFSSpec(gVol, 2, "\psfprobe.go", &go) == noErr) break;
		WaitNextEvent(everyEvent, &ev, 30, NULL);
	}
	Log("start");
	{
		FSSpec cu;
		if (FSMakeFSSpec(gVol, 2, "\psfprobe.custom", &cu) == noErr) {
			Point centre = { -1, -1 };
			CustomPutFile("\pSave custom as:", "\pCustom Out", &r, 300, centre, (DlgHookYDUPP)Hook,
				      NULL, NULL, NULL, NULL);
			LogStd("c CustomPutFile", &r);
			sprintf(line, "c hook first=%d last=%d null=%d refcon=%d menu=%d hits=%d format=%d check=%d name=%s",
				gFirst, gLast, gNull > 0, gRefCon, gMenu, gHits, gFormat, gCheck, gName);
			Log(line);
			memset(&r, 0, sizeof r);
			CustomGetFile(NULL, -1, NULL, &r, 301, centre, (DlgHookYDUPP)OpenHook, NULL, NULL, NULL, &r);
			LogStd("d CustomGetFile", &r);
			sprintf(line, "d hook shown=%d seen=%d early=%d format=%d", gShow, gSeen, gGoodEarly, gOpenFormat);
			Log(line);
			Log("done");
			return 0;
		}
	}

	StandardGetFile(NULL, -1, NULL, &r);
	LogStd("1 StandardGetFile", &r);

	StandardPutFile("\pSave as:", "\pProbe Out", &r);
	LogStd("2 StandardPutFile", &r);
	if (r.sfGood) {
		if (r.sfReplacing) FSpDelete(&r.sfFile);
		FSpCreate(&r.sfFile, 'ttxt', 'TEXT', 0);
		if (FSpOpenDF(&r.sfFile, fsRdWrPerm, &ref) == noErr) Write(ref, "written by StandardPutFile\n");
	}

	SFGetFile(where, NULL, NULL, -1, NULL, NULL, &old);
	Name(name, old.fName);
	Type(type, old.fType);
	sprintf(line, "3 SFGetFile good=%d name=%s type=%s", old.good ? 1 : 0, old.good ? name : "-", old.good ? type : "-");
	Log(line);

	SFPutFile(where, "\pSave as:", "\pOld Style", NULL, &old);
	Name(name, old.fName);
	sprintf(line, "4 SFPutFile good=%d name=%s", old.good ? 1 : 0, old.good ? name : "-");
	Log(line);
	if (old.good) {
		Create(old.fName, old.vRefNum, 'ttxt', 'TEXT');
		if (FSOpen(old.fName, old.vRefNum, &ref) == noErr) Write(ref, "written by SFPutFile\n");
	}

	StandardGetFile(NULL, 1, text, &r);
	LogStd("5 StandardGetFile TEXT", &r);

	CustomGetFile(NULL, -1, NULL, &r, sfGetDialogID, where, NULL, NULL, NULL, NULL, NULL);
	LogStd("6 CustomGetFile", &r);

	/* 7, 8: only when the test asks ("sfprobe.places"): a file in a place
	   the desktop grants (docs/volume-grants.md), read and written */
	{
		FSSpec more;
		if (FSMakeFSSpec(gVol, 2, "\psfprobe.places", &more) == noErr) {
			char data[16];
			long n = 5;
			OSErr e;
			StandardGetFile(NULL, -1, NULL, &r);
			LogStd("7 StandardGetFile", &r);
			memset(data, 0, sizeof data);
			e = r.sfGood ? FSpOpenDF(&r.sfFile, fsRdPerm, &ref) : -1;
			if (e == noErr) {
				e = FSRead(ref, &n, data);
				FSClose(ref);
			}
			sprintf(line, "7 read err=%d data=%s", e, data);
			Log(line);

			StandardPutFile("\pSave as:", "\pHome Out", &r);
			LogStd("8 StandardPutFile", &r);
			if (r.sfGood) {
				OSErr c = FSpCreate(&r.sfFile, 'ttxt', 'TEXT', 0);
				e = FSpOpenDF(&r.sfFile, fsRdWrPerm, &ref);
				if (e == noErr) Write(ref, "written into a granted place\n");
				sprintf(line, "8 write create=%d open=%d", c, e);
				Log(line);
			}

			/* 9: looking into a place the Mac does not have, as the
			   Mac's own dialogs and the Finder do: the desktop asks
			   the user inside this call */
			{
				CInfoPBRec cb;
				Str63 nm;
				char cname[64];
				memset(&cb, 0, sizeof cb);
				memcpy(nm, "\p:Volumes:Stick", 16);
				cb.dirInfo.ioNamePtr = nm;
				cb.dirInfo.ioVRefNum = gVol;
				cb.dirInfo.ioDrDirID = 2;
				e = PBGetCatInfoSync(&cb);
				if (e == noErr) {
					long dir = cb.dirInfo.ioDrDirID;
					memset(&cb, 0, sizeof cb);
					nm[0] = 0;
					cb.hFileInfo.ioNamePtr = nm;
					cb.hFileInfo.ioVRefNum = gVol;
					cb.hFileInfo.ioDirID = dir;
					cb.hFileInfo.ioFDirIndex = 1;
					e = PBGetCatInfoSync(&cb);
				}
				Name(cname, nm);
				sprintf(line, "9 list err=%d name=%s", e, e ? "-" : cname);
				Log(line);
			}
		}
	}

	Log("done");
	return 0;
}
