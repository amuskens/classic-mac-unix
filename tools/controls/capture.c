/* Run as a Startup Item in a disposable System 7 Mac. The monochrome
 * QuickDraw port captures the Control Manager's actual definition.
 * CDE2 is eight top-to-bottom, MSB-first, 16x16 monochrome masks.
 * Index = (pressed << 2) | (radio << 1) | checked. */
#include <Quickdraw.h>
#include <Windows.h>
#include <Menus.h>
#include <Fonts.h>
#include <Dialogs.h>
#include <OSUtils.h>

int main(void)
{
	InitGraf(&qd.thePort);
	InitFonts();
	InitWindows();
	InitMenus();
	InitDialogs(NULL);
	Rect bounds;
	SetRect(&bounds, 40, 60, 200, 140);
	WindowPtr w = NewWindow(NULL, &bounds, (ConstStringPtr)"\pControls",
	                        true, documentProc, (WindowPtr)-1, false, 0);
	if (!w) return 1;
	SetPort(w);
	HideCursor();
	for (int i = 0; i < 8; i++) {
		short x = 10 + (i % 4) * 34, y = 10 + (i / 4) * 34;
		SetRect(&bounds, x + 1, y, x + 31, y + 16);
		ControlHandle c = NewControl(w, &bounds, (ConstStringPtr)"\p", true, i & 1, 0, 1,
		                             (i & 2) ? radioButProc : checkBoxProc, 0);
		if (!c) return 1;
		if (i & 4) HiliteControl(c, inCheckBox);
		Draw1Control(c);
	}
	/* The host waits for this 32-pixel completion marker ("CDE2").
	 * Keep the whole grid visible until it has read back the screen. */
	for (int i = 0; i < 32; i++) {
		SetRect(&bounds, 10 + i, 68, 11 + i, 70);
		if (0x43444532UL & (0x80000000UL >> i)) PaintRect(&bounds);
		else EraseRect(&bounds);
	}
	for (;;) {
		long final;
		Delay(60, &final);
	}
}
