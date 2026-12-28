/*
 * Boot Linux - the Startup Items launcher of the disks made by
 * scripts/make-hda.sh.
 *
 * On a real Mac the startup volume ("MacOS") and the "Linux Boot" partition
 * (Penguin, kernel, initramfs) are both mounted. Launch Penguin on the
 * same SCSI target as this System Folder, even with other HDAs attached.
 * The volume's per-image suffix disambiguates the kernel and initrd aliases.
 * Penguin reads its prefs from the System Folder and auto-boots Linux.
 * Inside macbox the same System Folder starts up, but macbox only has the
 * MacOS partition: "Linux Boot" is not mounted, so do nothing and quit
 * quietly (a Finder alias in Startup Items would stop the desktop with
 * "the disk 'Linux Boot' could not be found").
 * Hold Shift while the Finder starts to skip all Startup Items (Mac OS
 * behaviour), or click Penguin's Cancel during its boot delay.
 */
#include <Files.h>
#include <Processes.h>
#include <TextUtils.h>
#include <Memory.h>
#include <OSUtils.h>   /* NMInstall (Multiverse.h) */
#ifdef REQUIRE_32BIT
#include <Gestalt.h>
#endif
#include <string.h>

static const unsigned char kVolume[] = "\012Linux Boot";
static const unsigned char kPenguin[] = "\007Penguin";

static int bootVolume(const unsigned char *name)
{
    if (EqualString(name, kVolume, false, true))
        return 1;   /* legacy and custom builds */
    if (name[0] != 27 || memcmp(name+1, "Linux Boot ", 11))
        return 0;
    for (short i = 12; i <= 27; i++)
        if (!strchr("0123456789abcdef", name[i]) || !name[i])
            return 0;
    return 1;
}

/* Tell the user through the Notification Manager (no UI of our own); the
 * record and text live in the system heap because this app quits at once. */
static void complain(const char *what, short err)
{
    static const char hex[] = "0123456789";
    NMRec *nm = (NMRec *)NewPtrSysClear(sizeof(NMRec) + 256);
    unsigned char *msg;
    char num[8];
    int n = 0, len, i;
    unsigned short v = err < 0 ? -err : err;
    if (!nm)
        return;
    msg = (unsigned char *)(nm + 1);
    do { num[n++] = hex[v % 10]; v /= 10; } while (v);
    len = strlen(what);
    memcpy(msg + 1, what, len);
    if (err) {
        msg[++len] = ' ';
        if (err < 0) msg[++len] = '-';
        for (i = n - 1; i >= 0; i--) msg[++len] = num[i];
    }
    msg[0] = len;
    nm->qType = 8;                  /* nmType */
    nm->nmSound = (Handle)-1;      /* system beep */
    nm->nmStr = msg;
    nm->nmResp = (ProcPtr)-1;       /* remove after the alert is dismissed */
    NMInstall(nm);
}

int main(void)
{
    HParamBlockRec pb;
    Str255 name;
    short i, driver;
    int16_t volume;
    int32_t folder;

    if (FindFolder(-32768 /* kOnSystemDisk */, kSystemFolderType, false, &volume, &folder))
        return 0;
    memset(&pb, 0, sizeof pb);
    pb.volumeParam.ioVRefNum = volume;
    pb.volumeParam.ioNamePtr = name;
    if (PBHGetVInfoSync(&pb) != noErr)
        return 0;
    driver = pb.volumeParam.ioVDRefNum;

    for (i = 1; ; i++) {
        memset(&pb, 0, sizeof pb);
        pb.volumeParam.ioNamePtr = name;
        pb.volumeParam.ioVolIndex = i;
        if (PBHGetVInfoSync(&pb) != noErr)
            break;                              /* no more volumes */
        if (pb.volumeParam.ioVDRefNum == driver && bootVolume(name)) {
            FSSpec spec;
            LaunchParamBlockRec lp;
#ifdef REQUIRE_32BIT
            /* In 24-bit mode Penguin may mistake NuBus mappings for
             * memory on Macs with more than 8 MB installed, and the extra
             * memory chunks then overwrite the kernel command line in its
             * bootinfo: Linux gets an empty line with no root= and stops
             * before /init or rcS could explain (the disk boots without a
             * ramdisk; docs/se30-boot.md, "16 MB with mac_ram="). Stay in
             * Finder so this very startup disk can be configured. Like the
             * installer's check (tools/installer/core.c), tell a Mac that
             * only has 32-bit addressing switched off from one whose ROM
             * needs MODE32. */
            long addressing = 0;
            if (Gestalt(gestaltAddressingModeAttr, &addressing) != noErr)
                addressing = 0;
            if (!(addressing & (1L << gestalt32BitAddressing))) {
                if (addressing & (1L << gestalt32BitCapable))
                    complain("Copland needs 32-bit addressing. Turn it on in "
                             "the Memory control panel and restart.", 0);
                else
                    complain("Copland needs 32-bit addressing. On an SE/30, "
                             "II, IIx or IIcx, install MODE32 7.5 on this "
                             "startup disk, turn on 32-bit addressing in the "
                             "Memory control panel and restart. Do not start "
                             "Penguin by hand in 24-bit mode.", 0);
                break;
            }
#endif
            OSErr err = FSMakeFSSpec(pb.volumeParam.ioVRefNum, 2 /* root folder */, kPenguin, &spec);
            if (err != noErr) {
                complain("Boot Linux: no Penguin on the Linux Boot disk, error", err);
                break;
            }
            memset(&lp, 0, sizeof lp);
            lp.launchBlockID = extendedBlock;
            lp.launchEPBLength = extendedBlockLen;
            lp.launchControlFlags = launchContinue | 0x0800; /* launchNoFileFlags */
            lp.launchAppSpec = &spec;
            err = LaunchApplication(&lp);
            if (err != noErr)
                complain("Boot Linux: could not start Penguin, error", err);
            break;
        }
    }
    return 0;
}
