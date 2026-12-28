/*
 *  crash_macbox.cpp - getting a fresh Mac back when this one is stuck
 *  (docs/crash-handling.md).
 *
 *  Both parts run on macbox's input thread (video_fbdev.cpp), which keeps
 *  running when the Mac (the main thread) is hung, and which is the only
 *  reader of the keyboard (it grabs the evdev devices, so nothing else in
 *  Linux sees the keys while a Mac runs):
 *
 *  - Restart key: holding Control-Option-Command-Escape (or Control-Command-
 *    Power, the Mac's own "restart now" combination) for RESTART_HOLD_MS
 *    ends macbox with MACBOX_EXIT_FORCED; macbox-supervise starts a fresh
 *    Mac. Works whatever the Mac is doing.
 *  - Hang watchdog: when the Mac has made no progress (no A-line trap: it
 *    has stopped calling its own OS and Toolbox, which even an idle Finder
 *    does all the time) for MACBOX_HANG_SECS seconds,
 *    a box drawn over the Mac's screen offers a restart (Return) or more
 *    waiting (Esc). It goes away by itself if the Mac starts moving again.
 *
 *  Part of macbox (GPL v2).
 */

#include "sysdeps.h"

#include <signal.h>
#include <linux/input.h>
#include <vector>
using std::vector;

#include "cpu_emulation.h"
#include "main.h"
#include "video.h"
#include "macbox_exit.h"
#include "font8x16.h"

// main_macbox.cpp
extern uint32 macbox_mac_atraps(void);
extern bool macbox_mac_counters_ok(void);
extern void macbox_request_sample(void);

#define RESTART_HOLD_MS 1500		// the restart keys must be held this long
#define HANG_SECS_DEFAULT 60

static volatile uint32 errbox_button_presses;	// presses on a system error box's buttons (input thread)
static bool errbox_press(void);
static bool key_ctrl[2], key_opt[2], key_cmd[2], key_esc, key_power;
static int64 restart_down_ms;		// when the combination became complete (0: not held)
static int hang_secs = HANG_SECS_DEFAULT;	// 0: watchdog off
static bool counters_ok;		// macbox_mac_atraps() counts

static int64 now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

void CrashInit(void)
{
	counters_ok = macbox_mac_counters_ok();
	if (const char *s = getenv("MACBOX_HANG_SECS"))
		hang_secs = atoi(s);
	if (hang_secs && !counters_ok) {
		printf("macbox: hang watchdog off (no Mac progress counters, MACBOX_PERSONALITY=nostats)\n");
		hang_secs = 0;
	} else if (hang_secs)
		printf("macbox: hang watchdog: %d s; restart key: Control-Option-Command-Escape\n", hang_secs);
}

// Leave now: the supervisor starts a fresh Mac. Called on the input
// thread; the Mac thread may be spinning or stuck. Ask it for a sample
// first (SIGUSR2: pc, trap counters, recent traps into the log) so the
// crash report shows where it was.
static void force_restart(const char *why)
{
	fprintf(stderr, "macbox: %s: restarting the Mac (exit %d)\n", why, MACBOX_EXIT_FORCED);
	macbox_request_sample();
	struct timespec ts = { 0, 300000000 };	// let the sampler write
	nanosleep(&ts, NULL);
	fflush(stderr);
	VideoQuitFullScreen();
	_exit(MACBOX_EXIT_FORCED);
}


/*
 *  The "not responding" box, drawn straight into the Mac's frame buffer
 *  (Mac address = host address), with the pixels underneath saved
 */

static const char *box_lines[] = {
	"The Mac is not responding.",
	"",
	"It has not called Mac OS for a while:",
	"it is probably stuck. You can restart it (what",
	"is not saved in its applications is lost) or",
	"wait a little longer.",
	"",
	"  Return  restart the Mac",
	"  Esc     keep waiting",
};
#define BOX_LINES (int)(sizeof box_lines / sizeof box_lines[0])
static bool box_up;
static uint32 box_x, box_y, box_w, box_h, box_bpr, box_base;
static int box_bpp;
static vector<uint8> box_saved;

static void put_pixel(uint32 x, uint32 y, bool black)
{
	uint8 *row = (uint8 *)(uintptr)(box_base + y * box_bpr);
	switch (box_bpp) {
		case 1: case 2: case 4: case 8: {
			// indexed: the Mac's colour tables have white at 0 and black last
			uint32 bit = x * box_bpp;
			uint8 mask = ((1 << box_bpp) - 1) << (8 - box_bpp - bit % 8);
			row[bit / 8] = black ? (row[bit / 8] | mask) : (row[bit / 8] & ~mask);
			break;
		}
		case 16:
			((uint16 *)row)[x] = black ? 0 : 0x7fff;
			break;
		default:
			((uint32 *)row)[x] = black ? 0 : 0x00ffffff;
			break;
	}
}

static void show_box(void)
{
	if (box_up || VideoMonitors.empty())
		return;
	// desk-local launches once, without the console restart supervisor.
	if (getenv("MACBOX_DESKTOP_TARGET")) {
		box_lines[0] = "The application is not responding.";
		box_lines[2] = "You can wait or force this MacBox to quit.";
		box_lines[3] = "Quitting loses unsaved changes in this Mac.";
		box_lines[4] = "Open the application again from Finder";
		box_lines[5] = "to start a new session.";
		box_lines[7] = "  Return  force quit";
	}
	monitor_desc *m = VideoMonitors[0];
	const video_mode &mode = m->get_current_mode();
	static const int bpp_of[] = { 1, 2, 4, 8, 16, 32 };
	box_bpp = bpp_of[mode.depth];
	box_bpr = mode.bytes_per_row;
	box_base = m->get_mac_frame_base();
	int text_w = 0;
	for (int i = 0; i < BOX_LINES; i++)
		if ((int)strlen(box_lines[i]) > text_w) text_w = strlen(box_lines[i]);
	box_w = text_w * 8 + 32;
	box_h = BOX_LINES * 16 + 32;
	if (box_w > mode.x || box_h > mode.y || !box_base)
		return;
	box_x = (mode.x - box_w) / 2;
	box_y = (mode.y - box_h) / 3;
	// save the whole rows the box covers (simple, and any depth)
	box_saved.resize(box_h * box_bpr);
	memcpy(&box_saved[0], (void *)(uintptr)(box_base + box_y * box_bpr), box_h * box_bpr);
	for (uint32 y = 0; y < box_h; y++)
		for (uint32 x = 0; x < box_w; x++) {
			bool border = x < 3 || y < 3 || x >= box_w - 3 || y >= box_h - 3;
			bool inner = (x == 5 || y == 5 || x == box_w - 6 || y == box_h - 6) &&
			             x >= 5 && y >= 5 && x <= box_w - 6 && y <= box_h - 6;
			put_pixel(box_x + x, box_y + y, border || inner);
		}
	for (int i = 0; i < BOX_LINES; i++)
		for (int c = 0; box_lines[i][c]; c++) {
			unsigned char ch = box_lines[i][c];
			if (ch < 32 || ch > 126) ch = '?';
			const unsigned char *g = macbox_font8x16[ch - 32];
			for (int y = 0; y < 16; y++)
				for (int x = 0; x < 8; x++)
					if (g[y] & (0x80 >> x))
						put_pixel(box_x + 16 + c * 8 + x, box_y + 16 + i * 16 + y, true);
		}
	box_up = true;
}

// The desktop compositor cannot discover this overlay in WindowList.
// Called on the input thread, which also owns the watchdog dialog.
bool CrashBoxBounds(int &left, int &top, int &right, int &bottom)
{
	if (!box_up) return false;
	left = box_x;
	top = box_y;
	right = box_x + box_w;
	bottom = box_y + box_h;
	return true;
}

static void hide_box(void)
{
	if (!box_up)
		return;
	memcpy((void *)(uintptr)(box_base + box_y * box_bpr), &box_saved[0], box_h * box_bpr);
	box_up = false;
}


/*
 *  Called by the input thread for every key event. Returns true if the
 *  event is macbox's and must not reach the Mac.
 */

bool CrashKey(int code, int value)
{
	bool down = value != 0;		// 1 press, 2 autorepeat, 0 release
	switch (code) {
		case BTN_LEFT: case BTN_RIGHT: case BTN_MIDDLE:
			if (value == 1 && errbox_press())
				errbox_button_presses++;
			return false;
		case KEY_LEFTCTRL: key_ctrl[0] = down; break;
		case KEY_RIGHTCTRL: key_ctrl[1] = down; break;
		case KEY_LEFTALT: key_opt[0] = down; break;
		case KEY_RIGHTALT: key_opt[1] = down; break;
		case KEY_LEFTMETA: key_cmd[0] = down; break;
		case KEY_RIGHTMETA: key_cmd[1] = down; break;
		case KEY_ESC: key_esc = down; break;
		case KEY_POWER: key_power = down; break;
	}
	bool ctrl = key_ctrl[0] || key_ctrl[1], opt = key_opt[0] || key_opt[1], cmd = key_cmd[0] || key_cmd[1];
	bool combo = ctrl && cmd && ((opt && key_esc) || key_power);
	if (combo && !restart_down_ms) {
		restart_down_ms = now_ms();
		fprintf(stderr, "macbox: restart keys down (hold %d ms)\n", RESTART_HOLD_MS);
	} else if (!combo)
		restart_down_ms = 0;
	// Escape with Control-Option-Command, and Power with Control-Command,
	// stay macbox's (the Mac would open Force Quit, or restart itself
	// without saving, which is what the user is asking for anyway)
	if ((code == KEY_ESC && ctrl && opt && cmd) || (code == KEY_POWER && ctrl && cmd))
		return true;
	if (box_up && value == 1 && !ctrl && !opt && !cmd) {
		if (code == KEY_ENTER || code == KEY_KPENTER)
			force_restart("Return in the 'not responding' box");
		if (code == KEY_ESC) {
			hide_box();
			fprintf(stderr, "macbox: 'not responding' box: Esc, waiting another %d s\n", hang_secs);
			extern void CrashResetWatchdog(void);
			CrashResetWatchdog();
			return true;
		}
	}
	if (box_up && (code == KEY_ENTER || code == KEY_KPENTER || code == KEY_ESC))
		return true;
	return false;
}


/*
 *  Called by the input thread about every 100 ms
 */

static uint32 last_progress;
static int64 last_progress_ms;

void CrashResetWatchdog(void)
{
	last_progress = macbox_mac_atraps();
	last_progress_ms = now_ms();
}

/*
 *  The Mac's own system error box ("Sorry, a system error occurred"). The
 *  ROM's handler sets low-memory flag $BFF bit 7, draws the box, waits for
 *  a click on a button in a loop that calls nothing (no A-line traps),
 *  tracks the button (traps) and calls the button's procedure, then clears
 *  bit 7. The Restart procedure that Mac OS installs runs Mac OS code
 *  first, and when the error hit in the middle of a File Manager call, that
 *  code waits for ever for the File Manager (docs/crash-handling.md): the
 *  button stays highlighted and nothing else happens. So once the box has
 *  settled (no trap for ERRBOX_QUIET_MS), a mouse button press on its
 *  button row (errbox_press) means someone is using a button; if the box
 *  is still up ERRBOX_RESTART_MS after that, the Mac did not restart (or
 *  resume) itself, and macbox restarts it.
 *  (Traps are no sign of a click: moving the mouse over the box makes
 *  some.)
 */

#define ERRBOX_QUIET_MS 2000
#define ERRBOX_RESTART_MS 10000
// The box's buttons (Restart, and Resume when there is one) sit in a row
// along its bottom edge: presses inside the box rectangle (DSAlertRect,
// low memory $3F8) and no more than this far above its bottom count
#define ERRBOX_BUTTON_BAND 40

static volatile int errbox_state;	// 0 no box, 1 being drawn, 2 waiting for a click, 3 in use
static uint32 errbox_traps, errbox_presses;
static int64 errbox_ms;

// System error alerts are drawn outside WindowList. Only expose a settled
// alert, and only while the guest still reports an active error box.
bool MacErrorBounds(int &left, int &top, int &right, int &bottom)
{
	if (errbox_state < 2 || !(ReadMacInt8(0xbff) & 0x80)) return false;
	top = ReadMacInt16(0x3f8) & 0x7fff;
	left = ReadMacInt16(0x3fa);
	bottom = ReadMacInt16(0x3fc);
	right = ReadMacInt16(0x3fe);
	return bottom - top >= 2 * ERRBOX_BUTTON_BAND && right - left >= 100;
}

// A mouse button press (input thread): true if it is on the system error
// box's button row while the box waits for a click. The pointer position
// is the Mac's own (low memory Mouse, $830), which the press does not move.
static bool errbox_press(void)
{
	if (errbox_state != 2)
		return false;
	// the ROM sets the top's high bit once the box is drawn
	int16 top = ReadMacInt16(0x3f8) & 0x7fff, left = ReadMacInt16(0x3fa);
	int16 bottom = ReadMacInt16(0x3fc), right = ReadMacInt16(0x3fe);
	int16 v = ReadMacInt16(0x830), h = ReadMacInt16(0x832);
	bool sane = bottom - top >= 2 * ERRBOX_BUTTON_BAND && right - left >= 100;
	bool on = !sane || (h >= left && h < right && v >= bottom - ERRBOX_BUTTON_BAND && v < bottom);
	fprintf(stderr, "macbox: system error box: mouse press at (%d,%d), box (%d,%d)-(%d,%d)%s: %s\n",
	        h, v, left, top, right, bottom, sane ? "" : " (box rectangle unknown)",
	        on ? "on its buttons" : "not on its buttons, ignored");
	return on;
}

static void errbox_poll(int64 now)
{
	if (!(ReadMacInt8(0xbff) & 0x80)) {
		if (errbox_state >= 2)
			fprintf(stderr, "macbox: system error box gone\n");
		errbox_state = 0;
		return;
	}
	uint32 p = macbox_mac_atraps();
	switch (errbox_state) {
		case 0:
			errbox_state = 1;
			errbox_traps = p;
			errbox_ms = now;
			break;
		case 1:
			if (p != errbox_traps) {
				errbox_traps = p;
				errbox_ms = now;
			} else if (now - errbox_ms >= ERRBOX_QUIET_MS) {
				errbox_state = 2;
				errbox_presses = errbox_button_presses;
				fprintf(stderr, "macbox: system error box up, waiting for a click\n");
			}
			break;
		case 2:
			if (errbox_button_presses != errbox_presses) {
				errbox_state = 3;
				errbox_ms = now;
				fprintf(stderr, "macbox: system error box: button pressed; restarting in %d s if it stays\n",
				        ERRBOX_RESTART_MS / 1000);
			}
			break;
		case 3:
			if (now - errbox_ms >= ERRBOX_RESTART_MS)
				force_restart("system error box: still up 10 s after a click");
			break;
	}
}

// The input thread's quiet scan (video_desk.cpp): how long it may sleep,
// at most max_ms, before CrashPoll() has something to decide. Short while
// the restart keys are held, a system error box or the 'not responding'
// box is up; otherwise until the hang watchdog's deadline, so that a long
// quiet interval delays neither a restart nor a hang box.
int CrashQuietMs(int max_ms)
{
	int64 now = now_ms(), until = now + max_ms;
	if (restart_down_ms)
		until = restart_down_ms + RESTART_HOLD_MS;
	if (box_up || errbox_state || (counters_ok && (ReadMacInt8(0xbff) & 0x80)))
		until = now + 100;
	if (hang_secs && last_progress_ms && macbox_mac_atraps() == last_progress) {
		int64 hang = last_progress_ms + (int64)hang_secs * 1000;
		if (hang < until)
			until = hang;
	}
	int64 ms = until - now;
	return ms < 100 ? 100 : ms > max_ms ? max_ms : (int)ms;
}

void CrashPoll(void)
{
	int64 now = now_ms();
	if (restart_down_ms && now - restart_down_ms >= RESTART_HOLD_MS)
		force_restart("restart keys held");
	if (counters_ok)
		errbox_poll(now);
	if (!hang_secs)
		return;
	uint32 p = macbox_mac_atraps();
	if (p != last_progress || !last_progress_ms) {
		if (box_up) {
			hide_box();
			fprintf(stderr, "macbox: the Mac is running again; 'not responding' box removed\n");
		}
		last_progress = p;
		last_progress_ms = now;
		return;
	}
	if (box_up || now - last_progress_ms < (int64)hang_secs * 1000)
		return;
	// No progress for hang_secs. A system error box ("Sorry, a system error
	// occurred") waits for a click without running anything we count, and
	// has its own Restart button: low-memory flag $BFF bit 7 is set while
	// the ROM's system error handler runs.
	if (ReadMacInt8(0xbff) & 0x80) {
		static bool said;
		if (!said)
			fprintf(stderr, "macbox: system error box up for %d s (no 'not responding' box)\n", hang_secs);
		said = true;
		return;
	}
	fprintf(stderr, "macbox: the Mac has made no progress for %d s; showing the 'not responding' box\n", hang_secs);
	macbox_request_sample();
	show_box();
}
