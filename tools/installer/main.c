/*
 * Copland Installer, stage 1 (docs/installer.md): check this Macintosh,
 * save its ROM where MacBox can use it, and list the SCSI disks Copland
 * could be installed on, with the reason for each verdict.
 *
 * This stage installs nothing. It sends only INQUIRY, READ CAPACITY, MODE
 * SENSE, REQUEST SENSE and READ(10) to SCSI devices; no write command is
 * declared anywhere in the program (scsi.h). It does write files, through
 * the File Manager, to volumes Mac OS has mounted: the ones the user names
 * in a Standard File dialog (the report, the ROM copy), each by way of a
 * temporary file "Copland Installer Temp" in the same folder; and in
 * unattended mode "Copland Report" and "Mac ROM", which it replaces without
 * asking.
 *
 * The SCSI bus is not touched while Virtual Memory is on (ci_scan_allowed).
 *
 * Unattended mode, for emulator tests: if a file "Copland Installer Auto"
 * lies next to the application or at the top level of the application's
 * volume, it runs every check and the disk scan at launch, writes the two
 * files into the folder that holds that file, sends the report to the
 * modem port and then stays open on the Disks screen.
 *
 * The rules (what is a Stop, which ROM is usable, which disk is eligible)
 * are in core.c, which is tested on the host.
 */
#include <Quickdraw.h>
#include <Fonts.h>
#include <Windows.h>
#include <Menus.h>
#include <TextEdit.h>
#include <Dialogs.h>
#include <Events.h>
#include <Files.h>
#include <StandardFile.h>
#include <Processes.h>
#include <Gestalt.h>
#include <OSUtils.h>
#include <Memory.h>
#include <ToolUtils.h>
#include <Devices.h>
#include <SegLoad.h>
#include <LowMem.h>
#include <Traps.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>

#include "core.h"
#include "scsi.h"

#define kCreator 'CpIn'

/* missing from, or named differently in, the Multiversal interfaces */
#define kBootDisk (-32768)          /* kOnSystemDisk */
typedef DrvQEl *DrvQPtr;
enum { ciUpButton = 20, ciDownButton = 21, ciPageUp = 22, ciPageDown = 23, ciThumb = 129 };
#define kVersion "0.1d1 (stage 1)"

enum { mApple = 128, mFile = 129 };
enum { kMsgAlert = 128 };
enum { sWelcome, sCheck, sROM, sDisks, kScreens };
enum { kButtons = 4, kWinW = 492, kWinH = 300, kBarH = 36, kBufBlocks = 128 };

/* What one SCSI ID answered. Only kAbsent (the selection timed out) is
 * reported as an ID with no device. */
enum { kAbsent = 0, kPresent, kUnclear, kSkipped };

typedef struct {
    short state;
    ci_disk_in in;
    ci_disk_out out;
    short drive, refnum;        /* drive queue entry, if in use */
} Disk;

static WindowPtr gWin;
static TEHandle gTE;
static ControlHandle gScroll, gButton[kButtons];
static short gScreen, gScrollPos, gVisible;
static Boolean gDone, gAuto, gScanned, gStopped;
static unsigned long gScanTicks; /* how long the last scan took */
static short gReadingID;        /* the ID named in the window title, or -1 */
static short gLooseDrives, gLooseDrive, gLooseDriver;  /* drive queue entries tied to no SCSI ID */
static ci_facts gFacts;
static ci_check gChecks[CI_MAX_CHECKS];
static int gNChecks;
static char gRomClass;
static Disk gDisks[7];
static Ptr gBuf;                /* kBufBlocks * 512 */
static short gAppVRef, gBootVRef, gBootDriver;
static long gAppDir, gAutoDir;         /* gAutoDir: where unattended mode writes */
static char gRomNote[200];      /* result of the last Save ROM */
static short gSerial;

static char gText[14000];
static long gLen;

/* ------------------------------------------------------------ text */

static void tclear(void) { gLen = 0; gText[0] = 0; }

static void tprintf(const char *fmt, ...)
{
    va_list ap;
    int n;
    if (gLen >= (long)sizeof gText - 1) return;
    va_start(ap, fmt);
    n = vsnprintf(gText + gLen, sizeof gText - gLen, fmt, ap);
    va_end(ap);
    if (n > 0) {
        gLen += n;
        if (gLen > (long)sizeof gText - 1) gLen = sizeof gText - 1;
    }
}

static void PStr(Str255 out, const char *s)
{
    size_t n = strlen(s);
    if (n > 255) n = 255;
    out[0] = (unsigned char)n;
    memcpy(out + 1, s, n);
}

static void CStr(char *out, ConstStringPtr p, size_t size)
{
    size_t n = p[0];
    if (n > size - 1) n = size - 1;
    memcpy(out, p + 1, n);
    out[n] = 0;
}

static void Message(const char *s)
{
    Str255 p;
    PStr(p, s);
    ParamText(p, (ConstStringPtr)"\p", (ConstStringPtr)"\p", (ConstStringPtr)"\p");
    InitCursor();
    Alert(kMsgAlert, NULL);
}

static void Watch(void)
{
    CursHandle c = GetCursor(watchCursor);
    if (c) SetCursor(*c);
}

/* ------------------------------------------------------------ facts */

static void Gather(void)
{
    long v;
    HParamBlockRec pb;
    Str255 name;
    long dir;

    memset(&gFacts, 0, sizeof gFacts);
#define G(sel, bit, field) if (Gestalt(sel, &v) == noErr) { gFacts.have |= (bit); gFacts.field = v; }
    G('proc', CI_HAVE_PROC, proc)
    G('mmu ', CI_HAVE_MMU, mmu)
    G('fpu ', CI_HAVE_FPU, fpu)
    G('vm  ', CI_HAVE_VM, vm)
    G('addr', CI_HAVE_ADDR, addr)
    G('sysv', CI_HAVE_SYSV, sysv)
    G('fs  ', CI_HAVE_FS, fs)
    G('alis', CI_HAVE_ALIS, alis)
    G('mach', CI_HAVE_MACH, mach)
    G('romv', CI_HAVE_ROMV, romv)
#undef G
    if (Gestalt('ram ', &v) == noErr) {
        gFacts.have |= CI_HAVE_RAM;
        gFacts.ram_kb = (unsigned long)v / 1024;
    }
    if (Gestalt('rom ', &v) == noErr) {
        gFacts.have |= CI_HAVE_ROMSIZE;
        gFacts.rom_size = (unsigned long)v;
    }
    gFacts.rom_first = *(unsigned long *)LMGetROMBase();
    gFacts.have |= CI_HAVE_TEMPFREE;
    gFacts.tempfree_kb = (unsigned long)TempFreeMem() / 1024;

    /* free space on the startup volume, where the Copland folder would go */
    gBootVRef = 0;
    gBootDriver = 0;
    if (FindFolder(kBootDisk, kSystemFolderType, false, &gBootVRef, &dir) == noErr) {
        memset(&pb, 0, sizeof pb);
        pb.volumeParam.ioVRefNum = gBootVRef;
        pb.volumeParam.ioNamePtr = name;
        if (PBHGetVInfoSync(&pb) == noErr) {
            unsigned long per = (unsigned long)pb.volumeParam.ioVAlBlkSiz / 512;
            gFacts.have |= CI_HAVE_FREE;
            gFacts.free_kb = (unsigned long)(unsigned short)pb.volumeParam.ioVFrBlk * per / 2;
            CStr(gFacts.volume, name, sizeof gFacts.volume);
            gBootDriver = pb.volumeParam.ioVDRefNum;
        }
    }
    gNChecks = ci_preflight(&gFacts, gChecks);
    gRomClass = (gFacts.have & CI_HAVE_ROMSIZE)
        ? ci_rom_class(gFacts.rom_size, (gFacts.have & CI_HAVE_ROMV) ? gFacts.romv : 0, gFacts.rom_first)
        : 'D';
}

static Boolean In32Bit(void)
{
    return (gFacts.have & CI_HAVE_ADDR) && (gFacts.addr & 1);
}

/* ------------------------------------------------------------ SCSI, read only */

/* kNoDevice: nothing answered the selection. kFailed: anything else that
 * went wrong, including a busy bus; a device may well be there. */
enum { kNoDevice = 1, kFailed = 2 };

/* One transaction with a data-in phase of exactly len bytes (or none). */
static int ScsiOnce(short id, const unsigned char *cdb, short cdblen, void *buf, long len, short *stat)
{
    CISCSIInstr tib[2];
    short msg = 0;
    OSErr err, cerr;
    int tries;

    *stat = -1;
    for (tries = 0; (err = CISCSIGet()) != noErr && tries < 3; tries++)
        ;
    if (err != noErr) return kFailed;
    if (CISCSISelect(id) != noErr) return kNoDevice;    /* the bus is free again */
    err = CISCSICmd((Ptr)cdb, cdblen);
    if (err == noErr && len > 0) {
        tib[0].scOpcode = ciScInc;
        tib[0].scParam1 = (long)buf;
        tib[0].scParam2 = len;
        tib[1].scOpcode = ciScStop;
        tib[1].scParam1 = tib[1].scParam2 = 0;
        err = CISCSIRead((Ptr)tib);
    }
    cerr = CISCSIComplete(stat, &msg, 600);             /* always, to free the bus */
    if (cerr != noErr) return kFailed;
    if (err != noErr) return kFailed;
    return 0;
}

/* The same, answering CHECK CONDITION with REQUEST SENSE and trying again
 * (a disk nobody has talked to reports its reset once). */
static int Scsi(short id, const unsigned char *cdb, short cdblen, void *buf, long len)
{
    static const unsigned char sense[6] = { 0x03, 0, 0, 0, 18, 0 };
    unsigned char sbuf[18];
    short stat, sstat;
    int tries, r = kFailed;

    for (tries = 0; tries < 3; tries++) {
        r = ScsiOnce(id, cdb, cdblen, buf, len, &stat);
        if (r == kNoDevice) return r;
        if (r == 0 && (stat & 0x3E) == 0) return 0;     /* GOOD */
        /* the device answered the first selection, so whatever happens
         * to this one, it is not "no device" */
        ScsiOnce(id, sense, 6, sbuf, 18, &sstat);
        r = kFailed;
    }
    return r;
}

/* INQUIRY in two steps, because a device may send fewer than 36 bytes and a
 * short data phase is an error to SCSIRead: first the 5-byte header, then
 * as much as the header says there is, 36 at most. b gets 36 bytes, zero
 * where the device sent nothing. */
static int Inquiry(short id, unsigned char *b)
{
    unsigned char cdb[6] = { 0x12, 0, 0, 0, 5, 0 };
    unsigned char more[36];
    long n;
    int r;

    memset(b, 0, 36);
    r = Scsi(id, cdb, 6, b, 5);
    if (r != 0) return r;
    n = 5 + (long)b[4];
    if (n > 36) n = 36;
    if (n > 5) {
        cdb[4] = (unsigned char)n;
        memset(more, 0, sizeof more);
        /* if this fails the header still stands: a device of a known type
         * with no name */
        if (Scsi(id, cdb, 6, more, n) == 0) memcpy(b, more, n);
    }
    return 0;
}

/* Command-period, read from the keyboard state: the event loop does not run
 * during a scan. */
static Boolean StopKey(void)
{
    unsigned char k[16];                /* a KeyMap */
    GetKeys(k);
    return (k[0x37 >> 3] & (1 << (0x37 & 7))) && (k[0x2F >> 3] & (1 << (0x2F & 7)));
}

static int ReadBlocks(void *ctx, uint32_t lba, uint32_t count, uint8_t *buf)
{
    unsigned char cdb[10];
    short id = *(short *)ctx;

    if (gStopped || StopKey()) { gStopped = true; return kFailed; }
    if (gReadingID != id) {             /* say which disk is taking the time */
        Str255 title;
        char t[80];
        gReadingID = id;
        snprintf(t, sizeof t, "Reading the disk at SCSI ID %d (Command-period stops)", id);
        PStr(title, t);
        SetWTitle(gWin, title);
    }
    memset(cdb, 0, sizeof cdb);
    cdb[0] = 0x28;                                      /* READ(10) */
    cdb[2] = lba >> 24; cdb[3] = lba >> 16; cdb[4] = lba >> 8; cdb[5] = lba;
    cdb[7] = count >> 8; cdb[8] = count;
    return Scsi(id, cdb, 10, buf, (long)count * 512);
}

static void Trim(char *out, const unsigned char *in, int n)
{
    int i;
    while (n > 0 && (in[0] <= 0x20 || in[0] >= 0x7F)) { in++; n--; }
    for (i = 0; i < n; i++)
        out[i] = (in[i] >= 0x20 && in[i] < 0x7F) ? in[i] : ' ';
    while (n > 0 && out[n - 1] == ' ') n--;
    out[n] = 0;
}

/* Which drive queue entry and volume, if any, belong to the driver of this
 * SCSI ID. Apple's convention: the driver of ID n has reference number
 * -(33 + n). LooseDrives() covers the drivers that do not follow it. */
static void FindUse(Disk *d)
{
    DrvQPtr q;
    HParamBlockRec pb;
    Str255 name;
    short want = -(33 + d->in.scsi_id), i;

    d->drive = d->refnum = 0;
    for (q = (DrvQPtr)LMGetDrvQHdr().qHead; q; q = (DrvQPtr)q->qLink) {
        if (q->dQRefNum != want) continue;
        d->in.in_use = 1;
        if (!d->drive) { d->drive = q->dQDrive; d->refnum = q->dQRefNum; }
    }
    for (i = 1; ; i++) {
        memset(&pb, 0, sizeof pb);
        pb.volumeParam.ioNamePtr = name;
        pb.volumeParam.ioVolIndex = i;
        if (PBHGetVInfoSync(&pb) != noErr) break;
        if (pb.volumeParam.ioVDRefNum != want) continue;
        d->in.in_use = 1;
        if (!d->in.volume[0] || pb.volumeParam.ioVRefNum == gBootVRef)
            CStr(d->in.volume, name, sizeof d->in.volume);
        if (pb.volumeParam.ioVRefNum == gBootVRef) d->in.startup = 1;
        else if (pb.volumeParam.ioVRefNum == gAppVRef) d->in.app_volume = 1;
    }
}

/* Drive queue entries that the -(33 + ID) rule ties to no SCSI ID, floppy
 * drives (the .Sony driver, -5) apart: a RAM disk, a CD-ROM, or a hard disk
 * whose driver numbers itself differently. While there is one, FindUse
 * cannot show that a SCSI disk is unused, so no disk is offered or read. */
static void LooseDrives(void)
{
    DrvQPtr q;
    gLooseDrives = gLooseDrive = gLooseDriver = 0;
    for (q = (DrvQPtr)LMGetDrvQHdr().qHead; q; q = (DrvQPtr)q->qLink) {
        if (q->dQRefNum == -5) continue;
        if (q->dQRefNum <= -33 && q->dQRefNum >= -39) continue;
        if (!gLooseDrives++) { gLooseDrive = q->dQDrive; gLooseDriver = q->dQRefNum; }
    }
}

static void ScanDisks(void)
{
    static const unsigned char capacity[10] = { 0x25, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
    static const unsigned char sense6[6] = { 0x1A, 0, 0x3F, 0, 4, 0 };   /* MODE SENSE, header only */
    unsigned char b[36];
    short id;
    int r;

    memset(gDisks, 0, sizeof gDisks);
    gScanned = true;
    gStopped = false;
    if (!ci_scan_allowed(&gFacts)) return;              /* Virtual Memory is on */
    Watch();
    gReadingID = -1;
    gScanTicks = TickCount();
    LooseDrives();
    for (id = 0; id < 7; id++) {
        Disk *d = &gDisks[id];
        d->in.scsi_id = id;
        if (gStopped || StopKey()) { gStopped = true; d->state = kSkipped; continue; }
        r = Inquiry(id, b);
        if (r == kNoDevice) continue;
        if (r != 0) { d->state = kUnclear; continue; }
        d->state = kPresent;
        /* A target that answers "no unit here" (qualifier 3, type 1F) still
         * occupies the ID: it is listed, as not a hard disk. */
        d->in.ptype = (b[0] & 0xE0) ? 0x1F : (b[0] & 0x1F);
        d->in.removable = (b[1] & 0x80) != 0;
        Trim(d->in.vendor, b + 8, 8);
        Trim(d->in.product, b + 16, 16);
        Trim(d->in.revision, b + 32, 4);
        FindUse(d);
        d->in.use_unknown = gLooseDrives != 0;
        if (d->in.ptype == 0) {
            if (Scsi(id, capacity, 10, b, 8) == 0) {
                d->in.cap_ok = 1;
                d->in.blocks = (((unsigned long)b[0] << 24) | ((unsigned long)b[1] << 16) |
                                ((unsigned long)b[2] << 8) | b[3]) + 1;
                d->in.block_size = ((unsigned long)b[4] << 24) | ((unsigned long)b[5] << 16) |
                                   ((unsigned long)b[6] << 8) | b[7];
            }
            if (Scsi(id, sense6, 6, b, 4) == 0) {
                d->in.wp_known = 1;
                d->in.write_protected = (b[2] & 0x80) != 0;
            }
        }
        /* core.c does not call ReadBlocks for a disk Mac OS is using */
        ci_classify_disk(&d->in, ReadBlocks, &id, (uint8_t *)gBuf, kBufBlocks, &d->out);
        if (gStopped) d->state = kSkipped;              /* its verdict is not to be trusted */
    }
    gScanTicks = TickCount() - gScanTicks;
    if (gReadingID >= 0) SetWTitle(gWin, (ConstStringPtr)"\pCopland Installer");
    InitCursor();
}

/* ------------------------------------------------------------ the texts */

static void TextWelcome(void)
{
    tprintf("Copland Installer " kVersion "\r\r"
            "Copland is Linux for 68030 and 68040 Macintosh computers, with Mac OS "
            "running inside it.\r\r"
            "This version of the installer only checks and reports. It tells you whether "
            "this Macintosh can run Copland, saves a copy of its ROM where Copland can use "
            "one, and lists the SCSI disks Copland could be installed on. It installs "
            "nothing. It writes only the files you ask it to save, and sends no write "
            "command to any SCSI disk.\r\r"
            "Nothing of Apple's comes with Copland: no ROM and no System software. Mac OS "
            "under Copland uses the ROM of your own Macintosh and your own System 7.5.3.\r\r"
            "Click Check to begin.\r");
}

static void TextCheck(void)
{
    int i, worst = ci_worst(gChecks, gNChecks);
    tprintf("%s\r\r", worst == CI_STOP ? "This Macintosh cannot run Copland until the Stop items below are dealt with."
                    : worst == CI_WARN ? "This Macintosh can run Copland, with the warnings below."
                    : "This Macintosh can run Copland.");
    for (i = 0; i < gNChecks; i++)
        tprintf("%s - %s: %s\r", ci_level_name(gChecks[i].level), gChecks[i].name, gChecks[i].text);
}

static void TextROM(void)
{
    if (!(gFacts.have & CI_HAVE_ROMSIZE)) {
        tprintf("This Macintosh did not report the size of its ROM.\r");
        return;
    }
    tprintf("Mac ROM of this Macintosh: %lu KB, version %04lX, checksum %08lX.\r\r",
            (unsigned long)(gFacts.rom_size / 1024),
            (unsigned long)((gFacts.have & CI_HAVE_ROMV) ? gFacts.romv : 0),
            (unsigned long)gFacts.rom_first);
    tprintf("Class %c: %s\r\r", gRomClass, ci_rom_class_text(gRomClass));
    if (!ci_rom_saveable(gRomClass))
        tprintf("No copy is offered, because Copland could not use it. Choose File checks a ROM "
                "file that you saved on another Macintosh you own.\r");
    else if (!In32Bit())
        tprintf("Turn on 32-Bit Addressing and restart before saving the ROM.\r");
    else
        tprintf("Save ROM writes a copy to a file you name and compares the file with the ROM. "
                "The copy is for your own use with Copland on this Macintosh.\r");
    if (gRomNote[0])
        tprintf("\r%s\r", gRomNote);
}

static void TextDisks(void)
{
    char title[100];
    DrvQPtr q;
    short id, none = 0;
    Boolean any = false;

    if (!ci_scan_allowed(&gFacts)) {
        tprintf("The SCSI disks were not examined, because Virtual Memory is on. Turn off Virtual "
                "Memory in the Memory control panel, restart, and run the installer again to list "
                "the disks.\r");
    } else {
        tprintf("SCSI disks. The installer sent no write command to any of them.\r\r");
        if (gStopped)
            tprintf("The scan was stopped with Command-period. Scan Again starts it afresh.\r\r");
        for (id = 0; id < 7; id++) {
            Disk *d = &gDisks[id];
            switch (d->state) {
            case kAbsent:
                none++;
                break;
            case kUnclear:
                tprintf("ID %d  no clear answer\r    Not eligible: a device may be at this ID, but it could "
                        "not be identified. Do not use this ID for a new disk.\r", id);
                break;
            case kSkipped:
                tprintf("ID %d  not examined, because the scan was stopped\r", id);
                break;
            default:
                ci_disk_title(&d->in, title, sizeof title);
                tprintf("%s\r    %s\r", title, d->out.text);
                if (d->out.verdict != CI_V_NO) any = true;
            }
        }
        if (none == 7)
            tprintf("No SCSI device answered.\r");
        tprintf("\rIDs where no device answered:");
        for (id = 0; id < 7; id++)
            if (gDisks[id].state == kAbsent) tprintf(" %d", id);
        tprintf("%s\r", none ? "" : " none");
        tprintf("The scan took %lu seconds.\r", (gScanTicks + 30) / 60);
        if (gLooseDrives)
            tprintf("\rMac OS has %d drive%s that the installer cannot match to a SCSI ID (drive %d, "
                    "driver %d). It might be a RAM disk, a CD-ROM, or a hard disk with a driver the "
                    "installer does not know. Until it is gone, the installer cannot tell which SCSI "
                    "disks are unused, so it offers none and reads none.\r",
                    gLooseDrives, gLooseDrives == 1 ? "" : "s", gLooseDrive, gLooseDriver);
        else if (!any && !gStopped)
            tprintf("\rNo disk is eligible. Copland needs a second SCSI disk of at least %lu MB that is "
                    "completely empty, for example a new blank image on a BlueSCSI.\r",
                    (unsigned long)(CI_NEED_BLOCKS / 2048));
    }

    /* evidence for the rule that ties Mac OS drives to SCSI IDs */
    tprintf("\rMac OS drives:\r");
    for (q = (DrvQPtr)LMGetDrvQHdr().qHead; q; q = (DrvQPtr)q->qLink) {
        HParamBlockRec pb;
        Str255 name;
        char vol[40];
        unsigned long size = q->dQDrvSz;
        short i;
        if (q->qType == 1) size |= (unsigned long)q->dQDrvSz2 << 16;
        vol[0] = 0;
        for (i = 1; ; i++) {
            memset(&pb, 0, sizeof pb);
            pb.volumeParam.ioNamePtr = name;
            pb.volumeParam.ioVolIndex = i;
            if (PBHGetVInfoSync(&pb) != noErr) break;
            if (pb.volumeParam.ioVDrvInfo == q->dQDrive) { CStr(vol, name, sizeof vol); break; }
        }
        tprintf("    drive %d, driver %d, %lu blocks, %s%s\r", q->dQDrive, q->dQRefNum, size,
                vol[0] ? "volume " : "no volume", vol);
    }
    tprintf("Startup volume \"%s\" uses driver %d", gFacts.volume, gBootDriver);
    if (gBootDriver <= -33 && gBootDriver >= -39)
        tprintf(" (SCSI ID %d).\r", -33 - gBootDriver);
    else
        tprintf(", which is not a SCSI disk driver number. Only empty disks are eligible in any case.\r");
}

static void TextReport(void)
{
    unsigned long secs;
    Str255 date, time;
    char d[64], t[64];

    GetDateTime(&secs);
    IUDateString(secs, shortDate, date);
    IUTimeString(secs, false, time);
    CStr(d, date, sizeof d);
    CStr(t, time, sizeof t);
    tprintf("Copland Installer " kVersion " report, %s %s%s\r\r", d, t, gAuto ? " (unattended)" : "");
    tprintf("Gestalt: proc %ld, mmu %ld, fpu %ld, ram %lu KB, vm %ld, addr %ld, sysv %04lX, fs %ld, "
            "alis %ld, mach %ld, rom %lu, romv %04lX, answered %04lX\r\r",
            (long)gFacts.proc, (long)gFacts.mmu, (long)gFacts.fpu, (unsigned long)gFacts.ram_kb,
            (long)gFacts.vm, (long)gFacts.addr, (unsigned long)gFacts.sysv, (long)gFacts.fs,
            (long)gFacts.alis, (long)gFacts.mach, (unsigned long)gFacts.rom_size,
            (unsigned long)gFacts.romv, (unsigned long)gFacts.have);
    TextCheck();
    tprintf("\r");
    TextROM();
    tprintf("\r");
    TextDisks();
}

/* ------------------------------------------------------------ files */

static OSErr WriteAll(short ref, const void *p, long n)
{
    long count = n;
    OSErr err = FSWrite(ref, &count, p);
    if (err == noErr && count != n) err = ioErr;
    return err;
}

/* Files are written under a temporary name in the same folder and put in
 * place only when they are complete, so a failure leaves neither a stray
 * file nor a damaged older one. */
static OSErr TempSpec(const FSSpec *spec, FSSpec *tmp)
{
    OSErr err = FSMakeFSSpec(spec->vRefNum, spec->parID, (ConstStringPtr)"\pCopland Installer Temp", tmp);
    if (err == noErr) err = FSpDelete(tmp);             /* left by a crash */
    else if (err == fnfErr) err = noErr;
    return err;
}

/* Close ref (0 = not open). On success tmp replaces spec; otherwise tmp is
 * deleted and whatever spec named before is untouched. */
static OSErr Finish(OSErr err, short ref, FSSpec *tmp, FSSpec *spec)
{
    OSErr e;
    if (ref) {
        e = FSClose(ref);
        if (err == noErr) err = e;
    }
    if (err == noErr) {
        err = FSpDelete(spec);
        if (err == fnfErr) err = noErr;
    }
    if (err == noErr) err = FSpRename(tmp, spec->name);
    if (err != noErr) FSpDelete(tmp);
    e = FlushVol(NULL, spec->vRefNum);
    if (err == noErr) err = e;
    return err;
}

static OSErr SaveText(FSSpec *spec)
{
    FSSpec tmp;
    short ref = 0;
    OSErr err;

    err = TempSpec(spec, &tmp);
    if (err != noErr) return err;
    err = FSpCreate(&tmp, 'ttxt', 'TEXT', 0);
    if (err != noErr) return err;
    err = FSpOpenDF(&tmp, fsRdWrPerm, &ref);
    if (err != noErr) ref = 0;
    else err = WriteAll(ref, gText, gLen);
    return Finish(err, ref, &tmp, spec);
}

/* Copy the ROM to a file, read the file back and compare it with the ROM. */
static OSErr SaveROM(FSSpec *spec)
{
    Ptr rom = LMGetROMBase();
    long size = gFacts.rom_size, done, n;
    FSSpec tmp;
    short ref = 0;
    OSErr err;

    err = TempSpec(spec, &tmp);
    if (err != noErr) return err;
    err = FSpCreate(&tmp, kCreator, 'ROM ', 0);
    if (err != noErr) return err;
    Watch();
    err = FSpOpenDF(&tmp, fsRdWrPerm, &ref);
    if (err != noErr) ref = 0;
    else err = WriteAll(ref, rom, size);
    if (err == noErr) err = SetFPos(ref, fsFromStart, 0);
    for (done = 0; err == noErr && done < size; done += n) {
        n = size - done;
        if (n > (long)kBufBlocks * 512) n = (long)kBufBlocks * 512;
        err = FSRead(ref, &n, gBuf);
        if (err == noErr && memcmp(gBuf, rom + done, n) != 0) err = dataVerErr;
    }
    err = Finish(err, ref, &tmp, spec);
    InitCursor();
    return err;
}

static void NoteROM(OSErr err, ConstStringPtr name)
{
    char n[64];
    CStr(n, name, sizeof n);
    if (err == noErr)
        snprintf(gRomNote, sizeof gRomNote, "Saved %lu bytes as \"%s\" and compared the file with the ROM: identical.",
                 (unsigned long)gFacts.rom_size, n);
    else
        snprintf(gRomNote, sizeof gRomNote, "The ROM could not be saved as \"%s\" (error %d).", n, err);
}

static void ChooseROMFile(void)
{
    StandardFileReply reply;
    unsigned char head[16];
    char msg[400], name[64];
    long size = 0, n = 16;
    short ref;
    OSErr err;
    char cls;

    StandardGetFile(NULL, -1, NULL, &reply);
    if (!reply.sfGood) return;
    CStr(name, reply.sfFile.name, sizeof name);
    if (FSpOpenDF(&reply.sfFile, fsRdPerm, &ref) != noErr) {
        Message("That file could not be opened.");
        return;
    }
    memset(head, 0, sizeof head);
    err = GetEOF(ref, &size);
    if (err == noErr && size >= 16) err = FSRead(ref, &n, head);
    FSClose(ref);
    if (err != noErr) {
        snprintf(msg, sizeof msg, "\"%s\" could not be read (error %d).", name, err);
        Message(msg);
        return;
    }
    if (size < 16) {
        snprintf(msg, sizeof msg, "\"%s\": %ld bytes. Too short to be a ROM.", name, size);
        Message(msg);
        return;
    }
    cls = ci_rom_file_class(head, size);
    snprintf(msg, sizeof msg, "\"%s\": %ld bytes, checksum %02X%02X%02X%02X. Class %c: %s",
             name, size, head[0], head[1], head[2], head[3], cls,
             (size != 524288L && size != 1048576L)
                 ? "not a ROM Copland can use (it must be 512 KB or 1 MB)." : ci_rom_class_text(cls));
    Message(msg);
}

/* ------------------------------------------------------------ serial (unattended mode) */

static void SerialOut(const char *p, long n)
{
    char out[256];
    long i, k = 0;
    if (!gSerial) return;
    for (i = 0; i < n; i++) {
        out[k++] = p[i];
        if (p[i] == '\r') out[k++] = '\n';
        if (k >= (long)sizeof out - 2 || i == n - 1) {
            long count = k;
            FSWrite(gSerial, &count, out);
            k = 0;
        }
    }
}

/* ------------------------------------------------------------ window */

static const char *const kTitles[kScreens][kButtons] = {
    { NULL, NULL, "Quit", "Check" },
    { "Back", NULL, "Save Report\xC9", "Mac ROM" },
    { "Back", "Choose File\xC9", "Save ROM\xC9", "Disks" },
    { "Back", "Scan Again", "Save Report\xC9", "Quit" }
};

static void ViewRect(Rect *r)
{
    SetRect(r, 8, 8, kWinW - 15 - 6, kWinH - kBarH - 4);
}

static void ScrollTo(short pos)
{
    short max = GetControlMaximum(gScroll);
    SetPort(gWin);
    if (pos > max) pos = max;
    if (pos < 0) pos = 0;
    if (pos != gScrollPos) {
        TEScroll(0, (gScrollPos - pos) * (*gTE)->lineHeight, gTE);
        gScrollPos = pos;
    }
    SetControlValue(gScroll, pos);
}

static pascal void ScrollAction(ControlHandle c, short part)
{
    short page = gVisible > 1 ? gVisible - 1 : 1;
    switch (part) {
    case ciUpButton:   ScrollTo(gScrollPos - 1); break;
    case ciDownButton: ScrollTo(gScrollPos + 1); break;
    case ciPageUp:     ScrollTo(gScrollPos - page); break;
    case ciPageDown:   ScrollTo(gScrollPos + page); break;
    }
}

static void ShowScreen(short screen)
{
    Rect view;
    Str255 title;
    short i, max;

    SetPort(gWin);
    gScreen = screen;
    tclear();
    switch (screen) {
    case sWelcome: TextWelcome(); break;
    case sCheck:   TextCheck(); break;
    case sROM:     TextROM(); break;
    case sDisks:
        if (!gScanned) ScanDisks();
        TextDisks();
        break;
    }
    ViewRect(&view);
    (*gTE)->destRect = view;
    gScrollPos = 0;
    TESetText(gText, gLen, gTE);
    TECalText(gTE);
    gVisible = (view.bottom - view.top) / (*gTE)->lineHeight;
    max = (*gTE)->nLines - gVisible;
    SetControlMaximum(gScroll, max > 0 ? max : 0);
    SetControlValue(gScroll, 0);
    HiliteControl(gScroll, max > 0 ? 0 : 255);
    for (i = 0; i < kButtons; i++) {
        if (!kTitles[screen][i]) { HideControl(gButton[i]); continue; }
        PStr(title, kTitles[screen][i]);
        SetControlTitle(gButton[i], title);
        HiliteControl(gButton[i], 0);
        ShowControl(gButton[i]);
    }
    if (screen == sROM && !(ci_rom_saveable(gRomClass) && In32Bit()))
        HiliteControl(gButton[2], 255);
    InvalRect(&gWin->portRect);
}

static void SaveReportAs(void)
{
    StandardFileReply reply;
    OSErr err;

    StandardPutFile((ConstStringPtr)"\pSave the report as:", (ConstStringPtr)"\pCopland Report", &reply);
    if (!reply.sfGood) return;
    if (!gScanned) ScanDisks();
    tclear();
    TextReport();
    err = SaveText(&reply.sfFile);
    if (err != noErr) {
        char msg[100];
        snprintf(msg, sizeof msg, "The report could not be saved (error %d).", err);
        Message(msg);
    }
    ShowScreen(gScreen);
}

static void SaveROMAs(void)
{
    StandardFileReply reply;

    StandardPutFile((ConstStringPtr)"\pSave a copy of the Mac ROM as:", (ConstStringPtr)"\pMac ROM", &reply);
    if (!reply.sfGood) return;
    NoteROM(SaveROM(&reply.sfFile), reply.sfFile.name);
    ShowScreen(sROM);
}

static void Press(short button)
{
    switch (gScreen * 10 + button) {
    case sWelcome * 10 + 2: gDone = true; break;
    case sWelcome * 10 + 3: ShowScreen(sCheck); break;
    case sCheck * 10 + 0:   ShowScreen(sWelcome); break;
    case sCheck * 10 + 2:   SaveReportAs(); break;
    case sCheck * 10 + 3:   ShowScreen(sROM); break;
    case sROM * 10 + 0:     ShowScreen(sCheck); break;
    case sROM * 10 + 1:     ChooseROMFile(); break;
    case sROM * 10 + 2:     SaveROMAs(); break;
    case sROM * 10 + 3:     ShowScreen(sDisks); break;
    case sDisks * 10 + 0:   ShowScreen(sROM); break;
    case sDisks * 10 + 1:   gScanned = false; ShowScreen(sDisks); break;
    case sDisks * 10 + 2:   SaveReportAs(); break;
    case sDisks * 10 + 3:   gDone = true; break;
    }
}

static void MakeWindow(void)
{
    Rect r, view, scr = qd.screenBits.bounds;
    short i, left, top;

    left = (scr.right - scr.left - kWinW) / 2;
    top = GetMBarHeight() + 20 + (scr.bottom - scr.top - GetMBarHeight() - 20 - kWinH) / 3;
    if (left < 2) left = 2;
    SetRect(&r, left, top, left + kWinW, top + kWinH);
    gWin = NewWindow(NULL, &r, (ConstStringPtr)"\pCopland Installer", false, noGrowDocProc, (WindowPtr)-1, true, 0);
    SetPort(gWin);
    TextFont(kFontIDGeneva);
    TextSize(9);
    ViewRect(&view);
    gTE = TENew(&view, &view);
    SetRect(&r, kWinW - 15, -1, kWinW + 1, kWinH - kBarH + 1);
    gScroll = NewControl(gWin, &r, (ConstStringPtr)"\p", true, 0, 0, 0, scrollBarProc, 0);
    for (i = 0; i < kButtons; i++) {
        short w = (kWinW - 5 * 8) / kButtons;
        SetRect(&r, 8 + i * (w + 8), kWinH - kBarH + 8, 8 + i * (w + 8) + w, kWinH - kBarH + 28);
        gButton[i] = NewControl(gWin, &r, (ConstStringPtr)"\p", false, 0, 0, 1, pushButProc, i);
    }
}

static void DoUpdate(void)
{
    Rect view, line;
    SetPort(gWin);
    BeginUpdate(gWin);
    EraseRect(&gWin->portRect);
    ViewRect(&view);
    TEUpdate(&view, gTE);
    SetRect(&line, 0, kWinH - kBarH, kWinW - 15, kWinH - kBarH + 1);
    PaintRect(&line);
    DrawControls(gWin);
    EndUpdate(gWin);
}

static void DoAbout(void)
{
    Message("Copland Installer " kVersion ". Checks this Macintosh for Copland, saves its ROM "
            "and lists the SCSI disks Copland could use. It installs nothing yet.");
}

static void DoMenu(long mr)
{
    short menu = HiWord(mr), item = LoWord(mr);
    if (menu == mApple) {
        if (item == 1) DoAbout();
        else {
            Str255 name;
            GetMenuItemText(GetMenuHandle(mApple), item, name);
            OpenDeskAcc(name);
        }
    } else if (menu == mFile && item == 1)
        gDone = true;
    HiliteMenu(0);
}

static void DoContent(EventRecord *ev)
{
    ControlHandle c;
    Point pt = ev->where;
    short part, i;

    SetPort(gWin);
    GlobalToLocal(&pt);
    part = FindControl(pt, gWin, &c);
    if (!part || !c) return;
    if (c == gScroll) {
        if (part == ciThumb) {
            if (TrackControl(c, pt, NULL)) ScrollTo(GetControlValue(c));
        } else
            TrackControl(c, pt, (ControlActionUPP)ScrollAction);
        return;
    }
    if (TrackControl(c, pt, NULL))
        for (i = 0; i < kButtons; i++)
            if (c == gButton[i]) { Press(i); break; }
}

static void DoEvent(EventRecord *ev)
{
    WindowPtr w;
    switch (ev->what) {
    case mouseDown:
        switch (FindWindow(ev->where, &w)) {
        case inMenuBar: DoMenu(MenuSelect(ev->where)); break;
        case inSysWindow: SystemClick(ev, w); break;
        case inDrag: DragWindow(w, ev->where, &qd.screenBits.bounds); break;
        case inGoAway: if (w == gWin && TrackGoAway(w, ev->where)) gDone = true; break;
        case inContent:
            if (w != FrontWindow()) SelectWindow(w);
            else if (w == gWin) DoContent(ev);
            break;
        }
        break;
    case keyDown:
    case autoKey: {
        char ch = ev->message & charCodeMask;
        if (ev->modifiers & cmdKey) DoMenu(MenuKey(ch));
        else if (ev->what == keyDown) {
            /* Return or Enter: the rightmost button. Escape: the leftmost
             * (Back). 1 to 4: that button. Arrows scroll. */
            short i = -1;
            if (ch == 0x0D || ch == 0x03) i = 3;
            else if (ch == 0x1B) i = kTitles[gScreen][0] ? 0 : 2;
            else if (ch >= '1' && ch <= '4') i = ch - '1';
            else if (ch == 0x1E) ScrollTo(gScrollPos - 1);
            else if (ch == 0x1F) ScrollTo(gScrollPos + 1);
            if (i >= 0 && kTitles[gScreen][i] && (*gButton[i])->contrlHilite != 255)
                Press(i);
        }
        break;
    }
    case updateEvt:
        if ((WindowPtr)ev->message == gWin) DoUpdate();
        break;
    case activateEvt:
        if ((WindowPtr)ev->message == gWin && GetControlMaximum(gScroll) > 0)
            HiliteControl(gScroll, (ev->modifiers & activeFlag) ? 0 : 255);
        break;
    /* diskEvt is ignored on purpose: this program never offers to
     * initialise a disk that Mac OS could not mount. */
    }
}

/* ------------------------------------------------------------ unattended mode */

static void RunAuto(void)
{
    FSSpec spec;
    OSErr err;

    if (OpenDriver((ConstStringPtr)"\p.AOut", &gSerial) != noErr)
        gSerial = 0;                                    /* no report on the modem port then */
    ScanDisks();
    if (ci_rom_saveable(gRomClass) && In32Bit()) {
        err = FSMakeFSSpec(gAppVRef, gAutoDir, (ConstStringPtr)"\pMac ROM", &spec);
        if (err == noErr || err == fnfErr)
            NoteROM(SaveROM(&spec), spec.name);
    }
    tclear();
    TextReport();
    err = FSMakeFSSpec(gAppVRef, gAutoDir, (ConstStringPtr)"\pCopland Report", &spec);
    if (err == noErr || err == fnfErr) err = SaveText(&spec);
    SerialOut(gText, gLen);
    {
        char end[80];
        snprintf(end, sizeof end, "\rCOPLAND-INSTALLER-AUTO-DONE report-file-error=%d\r", err);
        SerialOut(end, strlen(end));
    }
}

/* ------------------------------------------------------------ main */

int main(void)
{
    ProcessSerialNumber psn;
    ProcessInfoRec info;
    FSSpec app, spec;
    long v;

    MaxApplZone();
    MoreMasters();
    InitGraf(&qd.thePort);
    InitFonts();
    InitWindows();
    InitMenus();
    TEInit();
    InitDialogs(NULL);
    InitCursor();
    FlushEvents(everyEvent, 0);

    /* Before anything that System 6 lacks. */
    if (NGetTrapAddress(_Gestalt, kOSTrapType) == NGetTrapAddress(_Unimplemented, kToolboxTrapType) ||
        Gestalt('sysv', &v) != noErr || v < 0x0700) {
        Message("Copland Installer needs System 7 or later.");
        return 0;
    }

    {
        MenuHandle apple = GetMenu(mApple);
        AppendResMenu(apple, 'DRVR');
        InsertMenu(apple, 0);
        InsertMenu(GetMenu(mFile), 0);
        DrawMenuBar();
    }

    gBuf = NewPtr((long)kBufBlocks * 512);
    if (!gBuf) {
        Message("Copland Installer is out of memory.");
        return 0;
    }

    /* where the application is */
    memset(&info, 0, sizeof info);
    info.processInfoLength = sizeof info;
    info.processAppSpec = &app;
    if (GetCurrentProcess(&psn) == noErr && GetProcessInformation(&psn, &info) == noErr) {
        gAppVRef = app.vRefNum;
        gAppDir = app.parID;
        gAutoDir = gAppDir;
        gAuto = FSMakeFSSpec(gAppVRef, gAutoDir, (ConstStringPtr)"\pCopland Installer Auto", &spec) == noErr;
        if (!gAuto) {
            gAutoDir = 2;                   /* the root directory */
            gAuto = FSMakeFSSpec(gAppVRef, gAutoDir, (ConstStringPtr)"\pCopland Installer Auto", &spec) == noErr;
        }
    }

    Gather();
    MakeWindow();
    if (gAuto) {
        RunAuto();
        ShowScreen(sDisks);
    } else
        ShowScreen(sWelcome);
    ShowWindow(gWin);

    while (!gDone) {
        EventRecord ev;
        if (WaitNextEvent(everyEvent, &ev, 30, NULL))
            DoEvent(&ev);
    }
    return 0;
}
