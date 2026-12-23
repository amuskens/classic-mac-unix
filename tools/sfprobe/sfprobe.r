/* sfprobe.r - resources for SF Probe (Rez, Retro68) */
#include "Processes.r"
#include "Dialogs.r"

resource 'SIZE' (-1) {
    reserved, acceptSuspendResumeEvents, reserved, canBackground,
    doesActivateOnFGSwitch, backgroundAndForeground, dontGetFrontClicks,
    ignoreChildDiedEvents, is32BitCompatible, notHighLevelEventAware,
    onlyLocalHLEvents, notStationeryAware, dontUseTextEditServices,
    reserved, reserved, reserved,
    256 * 1024, 256 * 1024
};

/* A customised Save dialog (step c): Standard File's twelve items where
 * this application wants them, in a wider box, and four of its own: a
 * pop-up menu whose last item the dialog hook adds, a checkbox the hook
 * toggles, a label and a button that must not be shown. */
resource 'DLOG' (300) {
    { 0, 0, 236, 384 }, dBoxProc, invisible, noGoAway, 0, 300, "", noAutoCenter
};

resource 'DITL' (300) {
    {
        { 161, 292, 181, 372 }, Button { enabled, "Save" };
        { 130, 292, 150, 372 }, Button { enabled, "Cancel" };
        { 0, 0, 0, 0 }, UserItem { disabled };
        { 8, 275, 24, 377 }, UserItem { enabled };
        { 32, 292, 52, 372 }, Button { enabled, "Eject" };
        { 60, 292, 80, 372 }, Button { enabled, "Desktop" };
        { 29, 12, 127, 270 }, UserItem { enabled };
        { 6, 12, 25, 270 }, UserItem { enabled };
        { 119, 290, 120, 374 }, UserItem { disabled };
        { 157, 15, 173, 267 }, EditText { enabled, "" };
        { 136, 15, 152, 227 }, StaticText { disabled, "Save as:" };
        { 88, 292, 108, 372 }, UserItem { disabled };
        { 182, 14, 204, 275 }, Control { enabled, 300 };
        { 212, 142, 228, 260 }, CheckBox { enabled, "Thumbnail" };
        { 212, 15, 228, 130 }, StaticText { disabled, "Previews:" };
        { 100, 292, 118, 372 }, Button { enabled, "Find" };
    }
};

/* The System 7 pop-up menu control (procID 1008) for MENU 300, its title 60 wide */
data 'CNTL' (300) {
    $"0000 0000 0013 0105 0000 0100 003C 012C 03F0 0000 0000"
    $"07" "Format:"
};

data 'MENU' (300) {
    $"012C 0000 0000 0000 0000 FFFF FFFF"
    $"06" "Format"
    $"05" "Plain" $"0000 0000"
    $"05" "Fancy" $"0000 0000"
    $"03" "Raw" $"0000 0000"
    $"00"
};

/* A customised Open dialog (step d): nine items of Standard File's, a
 * checkbox and a format menu that the hook shows only after the checkbox
 * and sets by the file selected, as Photoshop's does. */
resource 'DLOG' (301) {
    { 0, 0, 236, 384 }, dBoxProc, invisible, noGoAway, 0, 301, "", noAutoCenter
};

resource 'DITL' (301) {
    {
        { 205, 292, 225, 372 }, Button { enabled, "Open" };
        { 175, 292, 195, 372 }, Button { enabled, "Cancel" };
        { 0, 0, 0, 0 }, UserItem { disabled };
        { 8, 275, 24, 377 }, UserItem { enabled };
        { 32, 292, 52, 372 }, Button { enabled, "Eject" };
        { 60, 292, 80, 372 }, Button { enabled, "Desktop" };
        { 29, 12, 175, 270 }, UserItem { enabled };
        { 6, 12, 25, 270 }, UserItem { enabled };
        { 90, 290, 91, 374 }, UserItem { disabled };
        { 212, 15, 228, 200 }, CheckBox { enabled, "Show All Files" };
        { 182, 14, 204, 275 }, Control { enabled, 300 };
    }
};
