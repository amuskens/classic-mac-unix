/*
 * Boot Linux - the Startup Items launcher of the disks made by
 * scripts/make-hda.sh.
 *
 * On a real Mac the startup volume ("MacOS") and the "Linux Boot" partition
 * (Penguin, kernel, initramfs) are both mounted: launch "Linux Boot:Penguin",
 * which reads its prefs from the System Folder and auto-boots Linux.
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
#include <string.h>

static const unsigned char kVolume[] = "\012Linux Boot";
static const unsigned char kPenguin[] = "\007Penguin";

int main(void)
{
    HParamBlockRec pb;
    Str255 name;
    short i;

    for (i = 1; ; i++) {
        memset(&pb, 0, sizeof pb);
        pb.volumeParam.ioNamePtr = name;
        pb.volumeParam.ioVolIndex = i;
        if (PBHGetVInfoSync(&pb) != noErr)
            break;                              /* no more volumes */
        if (EqualString(name, kVolume, false, true)) {
            FSSpec spec;
            LaunchParamBlockRec lp;
            if (FSMakeFSSpec(pb.volumeParam.ioVRefNum, 2 /* root folder */, kPenguin, &spec) != noErr)
                break;
            memset(&lp, 0, sizeof lp);
            lp.launchBlockID = extendedBlock;
            lp.launchEPBLength = extendedBlockLen;
            lp.launchControlFlags = launchContinue | 0x0800; /* launchNoFileFlags */
            lp.launchAppSpec = &spec;
            LaunchApplication(&lp);
            break;
        }
    }
    return 0;
}
