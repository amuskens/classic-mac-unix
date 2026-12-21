/*
 * pdfprinter.r - the PDF Printer driver file (type PRER, creator CPDF):
 * resources for the Printing Manager, the Chooser and the Finder.
 * build.sh compiles the code resources into out/pdfprinter/ and runs Rez
 * there (the $$read paths are relative to it). docs/pdf-printer.md.
 */
#include "Multiverse.r"

/* ---- code ---- */
/* Printing Manager: PDEF 0 draft loop (what our records ask for), 1 spool
   loop (the same code, for records that still say spool), 2 and 3 the
   same again (the glue takes bJDocLoop & 3), 4 dialogs, 5 PrPicFile,
   7 PrGeneral */
data 'PDEF' (0, purgeable) { $$read("pdef_doc.bin") };
data 'PDEF' (1, purgeable) { $$read("pdef_doc.bin") };
data 'PDEF' (2, purgeable) { $$read("pdef_doc.bin") };
data 'PDEF' (3, purgeable) { $$read("pdef_doc.bin") };
data 'PDEF' (4, purgeable) { $$read("pdef_dlg.bin") };
data 'PDEF' (5, purgeable) { $$read("pdef_pic.bin") };
data 'PDEF' (7, purgeable) { $$read("pdef_gen.bin") };
/* the device driver PrOpen opens (PrDrvrOpen) */
data 'DRVR' (-8192, ".Print", purgeable) { $$read("drvr.bin") };
/* the Chooser's device package */
data 'PACK' (-4096, purgeable) { $$read("pack.bin") };

/* ---- names ---- */
resource 'STR ' (-8191, purgeable) { "PDF Printer" };
resource 'STR ' (-4096, purgeable) { "PDF Printer: pages become PDF files on Linux." };
data 'CPDF' (0, "Owner resource") { $"1A" "PDF Printer for Copland OS" };
resource 'vers' (1, purgeable) {
    0x01, 0x00, release, 0x00, verUS, "1.0",
    "1.0, PDF Printer for Copland OS (apple-linux)"
};

/* ---- Finder ---- */
resource 'FREF' (128, purgeable) { 'PRER', 0, "" };
resource 'BNDL' (128, purgeable) {
    'CPDF', 0,
    {
        'ICN#', { 0, 128 },
        'FREF', { 0, 128 }
    }
};
#include "pdfprinter-icons.r"	/* (not "icons.r": Icons.r on a case-blind disk) */

/* ---- dialogs ---- */
/* Page Setup (PrStlInit). Invisible: PrDlgMain shows it after the
   application has added its items. */
resource 'DLOG' (-8192, purgeable) {
    { 0, 0, 168, 340 }, dBoxProc, invisible, noGoAway, 0x0, -8192, "",
    alertPositionMainScreen
};
resource 'DITL' (-8192, purgeable) {
    {
        { 136, 258, 156, 328 }, Button { enabled, "OK" },
        { 136, 174, 156, 244 }, Button { enabled, "Cancel" },
        { 10, 12, 28, 328 }, StaticText { disabled, "PDF Printer Page Setup" },
        { 40, 12, 56, 96 }, StaticText { disabled, "Paper:" },
        { 38, 100, 56, 328 }, RadioButton { enabled, "US Letter (8.5 x 11 in)" },
        { 58, 100, 76, 328 }, RadioButton { enabled, "A4 (210 x 297 mm)" },
        { 90, 12, 106, 96 }, StaticText { disabled, "Orientation:" },
        { 88, 100, 106, 328 }, RadioButton { enabled, "Portrait" },
        { 108, 100, 126, 328 }, RadioButton { enabled, "Landscape" }
    }
};

/* Print (PrJobInit) */
resource 'DLOG' (-8191, purgeable) {
    { 0, 0, 160, 360 }, dBoxProc, invisible, noGoAway, 0x0, -8191, "",
    alertPositionMainScreen
};
resource 'DITL' (-8191, purgeable) {
    {
        { 128, 278, 148, 348 }, Button { enabled, "Print" },
        { 128, 194, 148, 264 }, Button { enabled, "Cancel" },
        { 10, 12, 28, 348 }, StaticText { disabled, "PDF Printer" },
        { 40, 12, 56, 64 }, StaticText { disabled, "Pages:" },
        { 38, 66, 56, 116 }, RadioButton { enabled, "All" },
        { 38, 122, 56, 186 }, RadioButton { enabled, "From:" },
        { 40, 190, 56, 230 }, EditText { enabled, "" },
        { 40, 242, 56, 268 }, StaticText { disabled, "To:" },
        { 40, 272, 56, 312 }, EditText { enabled, "" },
        { 70, 12, 120, 348 }, StaticText { disabled,
          "Linux saves the document as a PDF in your Printed folder "
          "(Documents/Printed; the Printers control panel can change it)." }
    }
};

/* Errors: ^0 is macbox's text, ^1 the error number */
resource 'ALRT' (-8190, purgeable) {
    { 0, 0, 124, 380 }, -8190,
    { OK, visible, sound1, OK, visible, sound1, OK, visible, sound1, OK, visible, sound1 },
    alertPositionMainScreen
};
resource 'DITL' (-8190, purgeable) {
    {
        { 92, 298, 112, 366 }, Button { enabled, "OK" },
        { 10, 72, 84, 366 }, StaticText { disabled, "PDF Printer could not print. ^0 (^1)" }
    }
};
