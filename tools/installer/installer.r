/*
 * installer.r - resources of Copland Installer (Rez, Retro68).
 */
#include "Processes.r"
#include "Menus.r"
#include "Dialogs.r"
#include "MacTypes.r"

resource 'SIZE' (-1) {
    reserved,
    ignoreSuspendResumeEvents,
    reserved,
    cannotBackground,
    needsActivateOnFGSwitch,
    backgroundAndForeground,
    dontGetFrontClicks,
    ignoreChildDiedEvents,
    is32BitCompatible,
    notHighLevelEventAware,
    onlyLocalHLEvents,
    notStationeryAware,
    dontUseTextEditServices,
    reserved,
    reserved,
    reserved,
    640 * 1024,
    448 * 1024
};

resource 'MENU' (128, preload) {
    128, textMenuProc, 0x7FFFFFFD, enabled, apple,
    {
        "About Copland Installer\0xC9", noIcon, noKey, noMark, plain;
        "-", noIcon, noKey, noMark, plain;
    }
};

resource 'MENU' (129, preload) {
    129, textMenuProc, allEnabled, enabled, "File",
    {
        "Quit", noIcon, "Q", noMark, plain;
    }
};

/* message alert: ^0 */
resource 'ALRT' (128, purgeable) {
    { 80, 60, 250, 440 }, 128,
    { OK, visible, silent, OK, visible, silent, OK, visible, silent, OK, visible, silent },
    alertPositionMainScreen
};

resource 'DITL' (128, purgeable) {
    {
        { 138, 300, 158, 368 }, Button { enabled, "OK" };
        { 10, 20, 130, 368 }, StaticText { disabled, "^0" };
    }
};

resource 'vers' (1) {
    0x00, 0x10, development, 0x01, verUS,
    "0.1d1",
    "0.1d1, Copland Installer stage 1"
};

type 'CpIn' as 'STR ';
resource 'CpIn' (0, purgeable) {
    "Copland Installer 0.1d1"
};
