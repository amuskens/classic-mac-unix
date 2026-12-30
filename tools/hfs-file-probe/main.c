/* SPDX-License-Identifier: GPL-2.0-or-later
 * Inspect Speedometer's temp file without changing it; allocate only a
 * newly created, uniquely named probe file. This is not a benchmark.
 * ApplScratch: 'HFP1', state u16, text length u16, text address u32.
 */
#include <Quickdraw.h>
#include <Windows.h>
#include <Fonts.h>
#include <Events.h>
#include <Files.h>
#include <OSUtils.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>

/* Multiversal declares the C convenience routines but does not provide
 * their implementations. Use the same parameter-block traps as Calib. */
#pragma parameter __D0 ProbePBAllocContig(__A0)
pascal OSErr ProbePBAllocContig(ParmBlkPtr pb) M68K_INLINE(0xA210);

static OSErr allocate_file(short ref, long *count, int contiguous)
{
    ParamBlockRec pb;
    OSErr err;
    memset(&pb, 0, sizeof pb);
    pb.ioParam.ioRefNum = ref;
    pb.ioParam.ioReqCount = *count;
    err = contiguous ? ProbePBAllocContig(&pb) : PBAllocateSync(&pb);
    *count = pb.ioParam.ioActCount;
    return err;
}

static WindowPtr win;
static char report[4096];
static unsigned short used;
static Str255 benchmark = "\p`!@#Test File";

static void publish(unsigned short state)
{
    *(volatile unsigned long *)0xa78 = 0x48465031;
    *(volatile unsigned short *)0xa7c = state;
    *(volatile unsigned short *)0xa7e = used;
    *(volatile unsigned long *)0xa80 = (unsigned long)report;
}

static void line(const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    unsigned n;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    n = strlen(buf);
    if (used + n + 2 < sizeof report) {
        memcpy(report + used, buf, n);
        used += n;
        report[used++] = '\n';
        report[used] = 0;
    }
    publish(1);
}

static void make_pstring(Str255 dst, const char *src)
{
    unsigned n = strlen(src);
    if (n > 255) n = 255;
    dst[0] = n;
    memcpy(dst + 1, src, n);
}

static void draw(void)
{
    const char *p = report;
    int y = 16;
    SetPort(win);
    EraseRect(&win->portRect);
    TextFont(4);
    TextSize(9);
    while (*p && y < 388) {
        const char *end = strchr(p, '\n');
        Str255 s;
        unsigned n = end ? (unsigned)(end - p) : strlen(p);
        if (n > 255) n = 255;
        s[0] = n;
        memcpy(s + 1, p, n);
        MoveTo(6, y);
        DrawString(s);
        y += 12;
        if (!end) break;
        p = end + 1;
    }
}

static short find_volume(void)
{
    short i, found = 0;
    HParamBlockRec pb;
    Str255 name;
    OSErr err;
    for (i = 1; i < 64; ++i) {
        memset(&pb, 0, sizeof pb);
        memset(name, 0, sizeof name);
        pb.volumeParam.ioNamePtr = name;
        pb.volumeParam.ioVolIndex = i;
        err = PBHGetVInfoSync(&pb);
        if (err != noErr) {
            if (i == 1) line("Enumerate volume OSErr=%d", err);
            break;
        }
        if (name[0] == 14 && !memcmp(name + 1, "Copland System", 14)) {
            if (found) {
                line("Ambiguous duplicate Copland System volumes; abort.");
                return 0;
            }
            found = pb.volumeParam.ioVRefNum;
            line("Volume Copland System: vRef=%d driverRef=%d FSID=%04x", found,
                 pb.volumeParam.ioVDRefNum, pb.volumeParam.ioVFSID);
            line("attributes=%04x freeBlocks=%u allocBlock=%lu",
                 (unsigned short)pb.volumeParam.ioVAtrb,
                 (unsigned short)pb.volumeParam.ioVFrBlk,
                 (unsigned long)pb.volumeParam.ioVAlBlkSiz);
        }
    }
    return found;
}

static void probe(void)
{
    HParamBlockRec info;
    Str255 path;
    char text[100], leaf[32];
    short volume, ref = -1;
    OSErr err;
    FInfo existing;
    long amount;
    unsigned attempt;

    line("HFS File Manager probe v1 (not a benchmark)");
    line("Existing benchmark file is inspected READ ONLY.");
    volume = find_volume();
    if (!volume) {
        line("No unambiguous Copland System volume; abort.");
        return;
    }
    memset(&info, 0, sizeof info);
    info.fileParam.ioNamePtr = benchmark;
    info.fileParam.ioVRefNum = volume;
    info.fileParam.ioDirID = 2;
    info.fileParam.ioFDirIndex = 0;
    err = PBHGetFInfoSync(&info);
    line("GetFInfo root:`!@#Test File OSErr=%d", err);
    if (err == noErr) {
        line("fileAttrs=%02x locked=%d FinderFlags=%04x",
             (unsigned char)info.fileParam.ioFlAttrib,
             (info.fileParam.ioFlAttrib & 1) != 0,
             (unsigned short)info.fileParam.ioFlFndrInfo.fdFlags);
        line("creator=%08lx type=%08lx data=%ld resource=%ld",
             (unsigned long)info.fileParam.ioFlFndrInfo.fdCreator,
             (unsigned long)info.fileParam.ioFlFndrInfo.fdType,
             (long)info.fileParam.ioFlLgLen,
             (long)info.fileParam.ioFlRLgLen);
    }

    /* Full HFS path fixes the root even when launched on Unix. Never
     * delete a collision: only Create(noErr) grants cleanup ownership. */
    for (attempt = 0; attempt < 100; ++attempt) {
        sprintf(leaf, "HFP-%08lx-%02u", (unsigned long)TickCount(), attempt);
        sprintf(text, "Copland System:%s", leaf);
        make_pstring(path, text);
        err = GetFInfo(path, volume, &existing);
        if (err == fnfErr) break;
        if (err != noErr) {
            line("Probe-name preflight OSErr=%d; abort.", err);
            return;
        }
    }
    if (attempt == 100) {
        line("No unused probe name; abort.");
        return;
    }
    line("Owned test path %s", text);
    err = Create(path, volume, 'HFPr', 'zzzz');
    line("Create OSErr=%d", err);
    if (err != noErr) return;
    err = FSOpen(path, volume, &ref);
    line("FSOpen OSErr=%d refNum=%d", err, ref);
    if (err == noErr) {
        amount = 1048576L;
        err = allocate_file(ref, &amount, 1);
        line("AllocContig(1048576) OSErr=%d actual=%ld", err, amount);
        if (err != noErr) {
            amount = 1048576L;
            err = allocate_file(ref, &amount, 0);
            line("Fallback Allocate(1048576) err=%d actual=%ld", err, amount);
        } else {
            line("Allocate fallback skipped (contiguous succeeded).");
        }
        err = FSClose(ref);
        line("FSClose OSErr=%d", err);
        if (err != noErr) {
            line("Close failed; leave owned file for inspection.");
            return;
        }
    }
    err = FSDelete(path, volume);
    line("Delete owned probe file OSErr=%d", err);
    if (err != noErr) line("Cleanup failed; owned file remains at path above.");
}

int main(void)
{
    Rect r;
    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitCursor();
    SetRect(&r, 12, 42, 628, 442);
    win = NewWindow(NULL, &r, "\pHFS File Manager probe", true,
                    documentProc, (WindowPtr)-1, false, 0);
    if (!win) return 1;
    publish(1);
    probe();
    line("Done. Click or press a key to quit.");
    publish(2);
    draw();
    for (;;) {
        EventRecord ev;
        if (!WaitNextEvent(everyEvent, &ev, 60, NULL)) continue;
        if (ev.what == updateEvt) {
            BeginUpdate(win);
            draw();
            EndUpdate(win);
        } else if (ev.what == mouseDown || ev.what == keyDown) break;
    }
    return 0;
}
