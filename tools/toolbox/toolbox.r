/*
 * toolbox.r - resources for Linux Toolbox (Rez, Retro68).
 * MENU key fields are real key fields (tools/terminal/terminal.r).
 */
#include "Processes.r"
#include "Menus.r"
#include "MacTypes.r"
#include "Finder.r"

resource 'SIZE' (-1) {
    reserved,
    acceptSuspendResumeEvents,
    reserved,
    canBackground,              /* lives in the background, polling macbox */
    doesActivateOnFGSwitch,
    backgroundAndForeground,    /* comes forward only to show a dialog */
    dontGetFrontClicks,
    ignoreChildDiedEvents,
    is32BitCompatible,
    isHighLevelEventAware,      /* answers Quit, so Shut Down does not stall */
    onlyLocalHLEvents,
    notStationeryAware,
    dontUseTextEditServices,
    reserved,
    reserved,
    reserved,
    160 * 1024,
    128 * 1024
};

resource 'MENU' (128, preload) {
    128, textMenuProc, 0x7FFFFFFD, enabled, apple,
    {
        "About Linux Toolbox\0xC9", noIcon, noKey, noMark, plain;
        "-", noIcon, noKey, noMark, plain;
    }
};

resource 'MENU' (129, preload) {
    129, textMenuProc, 0x7FFFFFFF, enabled, "File",
    {
        "Quit", noIcon, "Q", noMark, plain;
    }
};

resource 'vers' (1) {
    0x01, 0x00, release, 0x00, verUS,
    "1.0",
    "1.0, apple-linux"
};

resource 'BNDL' (128) {
    'LTBX', 0,
    {
        'FREF', { 0, 128 };
    }
};

type 'LTBX' as 'STR ';
resource 'LTBX' (0, purgeable) {
    "Linux Toolbox 1.0"
};

resource 'FREF' (128) {
    'APPL', 0, ""
};
