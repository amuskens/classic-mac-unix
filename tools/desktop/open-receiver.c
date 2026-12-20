/* System 7 document receiver used only by finder-associations-test.py.
 * Report what the guest actually received and opened, including its type. */
#include <Quickdraw.h>
#include <Windows.h>
#include <Fonts.h>
#include <Menus.h>
#include <Events.h>
#include <AppleEvents.h>
#include <Files.h>
#include <Memory.h>
#include <LowMem.h>
#include <stdio.h>
#include <string.h>

static int received;
static pascal OSErr open_docs(const AppleEvent *event, AppleEvent *reply, long ref)
{
    AEDescList list = {typeNull, NULL};
    AEKeyword key;
    DescType type;
    FSSpec file;
    FInfo info;
    Size size;
    short fd;
    char data[5] = {0}, line[160];
    long n = 4;
    int err = AEGetParamDesc((AppleEvent *)event, keyDirectObject, typeAEList, &list);
    if (!err) err = AEGetNthPtr(&list, 1, typeFSS, &key, &type, &file, sizeof file, &size);
    AEDisposeDesc(&list);
    if (!err) err = FSpGetFInfo(&file, &info);
    if (!err) err = FSpOpenDF(&file, fsRdPerm, &fd);
    if (!err) {
        err = FSRead(fd, &n, data);
        FSClose(fd);
    }
    if (err) n = sprintf(line, "Error %d\n", err);
    else n = sprintf(line, "%d %.*s %.4s %s\n", ++received, (int)file.name[0], file.name+1,
                     (char *)&info.fdType, data);
    if (!HOpen(0, 0, (ConstStringPtr)"\pUnix:OpenReport", fsRdWrPerm, &fd)) {
        SetFPos(fd, fsFromLEOF, 0);
        FSWrite(fd, &n, line);
        FSClose(fd);
    }
    return noErr;
}

int main(void)
{
    SetApplLimit(LMGetCurStackBase() - 48 * 1024L);
    MaxApplZone();
    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    AEInstallEventHandler('aevt', 'odoc', NewAEEventHandlerUPP((AEEventHandlerProcPtr)open_docs), 0, false);
    EventRecord ev;
    while (received < 5)
        if (WaitNextEvent(everyEvent, &ev, 8, NULL) && ev.what == kHighLevelEvent)
            AEProcessAppleEvent(&ev);
    return 0;
}
