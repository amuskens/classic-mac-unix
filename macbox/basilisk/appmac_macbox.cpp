/*
 *  appmac_macbox.cpp - app Macs: boot straight into one application and end
 *  the Mac when it quits (docs/app-macs.md)
 *
 *  Pref "startupapp NAME": the Mac's startup application ("shell") is NAME
 *  instead of the Finder. System 7 takes the shell's name from the boot
 *  blocks (bbShellName, offset 0x1A, a Str15), copies it to FinderName
 *  ($2E0) and the Process Manager launches the file of that name in the
 *  blessed System Folder. macbox changes the name in the boot blocks as the
 *  Mac reads them (DiskPrime), so the disk itself is never changed. The
 *  application must be in the System Folder of the startup disk (measured:
 *  a name that is not there stops the boot at an empty system alert).
 *
 *  When the shell quits, the Process Manager does not relaunch it: it shows
 *  "If you wish to continue using your Macintosh, press Restart. If not,
 *  press Shut Down." on an empty screen. CurApName ($910) still names the
 *  application then, but the application's menu bar (MenuList, $A1C) and
 *  window list (WindowList, $9D6) are gone (both NIL), which never happens
 *  while it runs. Once a second, from the 1 Hz interrupt, macbox looks at
 *  these: after the application has been seen running, two samples in a row
 *  with both NIL end the Mac like a Shut Down (MACBOX_EXIT_SHUTDOWN).
 *
 *  "Running" means an application with a menu bar has reached its event
 *  loop (an idle point, SynchIdleTime). Both lists are also NIL while the
 *  Process Manager starts the application, until it calls InitMenus and
 *  opens its first window; on a 16 MHz 68030 that takes seconds, and the
 *  low-memory globals can hold stale values before the System has set them
 *  (Snow, SE/30: "running" was logged before the boot blocks were read).
 *  Taking a menu bar alone as "running" ended a 2 MB SimpleText Mac as
 *  quit during its launch, every time. Until the first idle point, a quit
 *  needs LAUNCH_QUIT_SECS samples in a row, so an application that dies
 *  before its event loop still ends the Mac, only later. Without idlewait
 *  there are no idle points, and the menu bar alone counts, as before.
 *
 *  GPL v2, like the Basilisk II code it is linked with.
 */

#include "sysdeps.h"

#include <errno.h>
#include <string.h>
#include <stdio.h>
#include <time.h>

#include "cpu_emulation.h"
#include "main.h"
#include "prefs.h"
#include "macbox_exit.h"
#include "../../desktop/src/deskproto.h"	// (DESK_LS_*, DESK_BOOT_*)

extern void MacboxQuit(int status);
extern bool DeskLaunchProgress(int stage, uint32 done, uint32 total);	// video_desk.cpp
extern unsigned SysErrCount(void);		// syserr_macbox.cpp
extern int SysErrLast(void);
extern void SysErrLogLast(void);
const char *appmac_name(void);

// The Mac's seconds (appmac_second calls) since the last crash system
// error, or -1 if there has been none. Counted in calls, not wall time: a
// Mac suspended in the background (docs/app-macs.md) does not age it.
static int syserr_age = -1;
static unsigned syserr_seen;

// The startup application has gone: a quit (MACBOX_EXIT_SHUTDOWN), or,
// when Mac OS had a system error at most WITHIN of the Mac's seconds
// before, a crash that System 7 turned into ExitToShell
// (MACBOX_EXIT_SYSERR; docs/crash-handling.md). An error ends a running
// application within seconds, but a launch that dies before its event
// loop is seen as gone only LAUNCH_QUIT_SECS later. A short window keeps
// an error that the application survived (Resume, a desk accessory's)
// from turning a later, ordinary quit into a crash.
static void app_gone(const char *how, int within)
{
	if (syserr_age >= 0 && syserr_age <= within) {
		SysErrLogLast();
		printf("macbox: startup application %s unexpectedly quit after system error %d; "
		       "ending the Mac (exit %d)\n", appmac_name(), SysErrLast(), MACBOX_EXIT_SYSERR);
		fflush(stdout);
		MacboxQuit(MACBOX_EXIT_SYSERR);
	}
	printf("macbox: startup application %s %s; shutting the Mac down\n", appmac_name(), how);
	fflush(stdout);
	MacboxQuit(MACBOX_EXIT_SHUTDOWN);
}

static uint8 app_name[16];		// Pascal string, empty = no startup app
static bool checked;
static double t_start;

static void app_init(void)
{
	if (checked) return;
	checked = true;
	const char *n = PrefsFindString("startupapp");
	if (!n || !*n) return;
	size_t len = strlen(n);
	if (len > 15 || strchr(n, ':')) {
		fprintf(stderr, "macbox: startupapp \"%s\": must be a file name in the System Folder, at most 15 characters; ignored\n", n);
		return;
	}
	app_name[0] = (uint8)len;
	memcpy(app_name + 1, n, len);
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	t_start = t.tv_sec + t.tv_nsec / 1e9;
	printf("macbox: startup application \"%s\" (instead of the Finder)\n", n);
}

// The startup application's name, or NULL
const char *appmac_name(void)
{
	static char s[16];
	app_init();
	if (!app_name[0]) return NULL;
	memcpy(s, app_name + 1, app_name[0]);
	s[app_name[0]] = 0;
	return s;
}

// The startup application is the front application (CurApName)
bool appmac_in_front(void)
{
	app_init();
	return app_name[0] && ReadMacInt8(0x910) == app_name[0] &&
	       !memcmp(Mac2HostAddr(0x911), app_name + 1, app_name[0]);
}

// DiskPrime read of LENGTH bytes at partition offset POS into BUF: put the
// startup application's name into the boot blocks' bbShellName
void appmac_disk_read(void *buf, loff_t pos, size_t length)
{
	app_init();
	if (!app_name[0] || pos != 0 || length < 0x2a) return;
	uint8 *b = (uint8 *)buf;
	if (b[0] != 'L' || b[1] != 'K') return;	// boot block signature
	static bool logged;
	if (!logged) {
		logged = true;
		printf("macbox: boot blocks: startup application %.*s instead of %.*s\n",
		       app_name[0], app_name + 1, b[0x1a] < 16 ? b[0x1a] : 15, b + 0x1b);
	}
	memset(b + 0x1a, 0, 16);
	memcpy(b + 0x1a, app_name, app_name[0] + 1);
}

// An application with a menu bar reached its event loop (main_macbox.cpp,
// after each top-level idle EMUL_OP)
static bool idle_seen;

// The Bluebox (no startupapp): its shell, the Finder, reached its event
// loop with its menu bar while in front (bluebox_second)
static bool shell_idle, bluebox_done;
static bool shell_in_front(void);

void appmac_idle(void)
{
	if (!idle_seen && app_name[0] && ReadMacInt32(0xa1c) && ReadMacInt8(0x910))
		idle_seen = true;
	else if (!shell_idle && !bluebox_done && checked && !app_name[0] && ReadMacInt32(0xa1c) && shell_in_front())
		shell_idle = true;
}

// A launch that has not reached its event loop yet: so many seconds of no
// menu bar and no window end the Mac (the Process Manager's "press Restart
// or Shut Down" screen after an application that died while starting)
#define LAUNCH_QUIT_SECS 120

// Desk's Opening dialog (video_desk.cpp DeskLaunchProgress): the boot
// milestones after the ROM's, until the application runs
static int milestone;
static void boot_milestone(int m)
{
	if (m <= milestone) return;
	milestone = m;
	DeskLaunchProgress(DESK_LS_BOOT, m, DESK_BOOT_STEPS);
}

// The shell the System launches (FinderName, $2E0, from the boot blocks'
// bbShellName; normally "Finder") is the front application (CurApName)
static bool shell_in_front(void)
{
	uint8 n = ReadMacInt8(0x2e0);
	if (!n || n > 15) return false;
	return ReadMacInt8(0x910) == n && !memcmp(Mac2HostAddr(0x911), Mac2HostAddr(0x2e1), n);
}

extern bool RtbAgentRegistered(void);	// rtb_macbox.cpp
extern int CPUType;			// main_macbox.cpp: 4 on a 68040

// The Bluebox, a Mac without a startup application: desk's login screen
// (desktop/src/bluebox_login.h) waits until it is ready for applications.
// DESK_BOOT_APP once the Finder is in front; DESK_BOOT_RUNNING once it
// has started: it reached its event loop in front with its menu bar
// (shell_idle), or, after it was in front, another application with a
// menu bar is (a Startup Item it opened that stays in front). Ready
// (DESK_LS_READY) is the Linux Toolbox agent in its Startup Items
// registering, which the Finder opens after it has started: what an
// application in the Bluebox needs (desk-main). It is ready at once when
// the agent registers, whatever is in front. macbox cannot tell from here
// whether the disk has the agent (scripts/install-mac-apps.sh puts it on
// make-hda's disks), so a disk without it is ready BLUEBOX_AGENT_WAIT
// seconds after "running": long enough for a slow Mac's Startup Items
// (a 68020 or 68030 gets three times as long). Sent to the window it has
// on the desktop until the send succeeds; a desk that does not wait for it
// ignores it (server.c, DESK_LAUNCH).
#define BLUEBOX_AGENT_WAIT 20
static void bluebox_second(void)
{
	static double t0;
	static int running = -1;	// seconds since "running"
	static bool seen_front, logged;
	if (bluebox_done) return;
	// Only the Bluebox (macbox-start: instance "main"), not a private
	// MacBox that starts with the Finder
	const char *inst = PrefsFindString("instance");
	if (inst && *inst && strcmp(inst, "main")) {
		bluebox_done = true;
		return;
	}
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	double now = t.tv_sec + t.tv_nsec / 1e9;
	if (!t0) t0 = now;
	bool agent = RtbAgentRegistered();
	bool front = shell_in_front(), menu_bar = ReadMacInt32(0xa1c) != 0;
	if (front) {
		seen_front = true;
		boot_milestone(DESK_BOOT_APP);
	}
	if (running < 0) {
		bool started = agent || shell_idle ||
		               (front && menu_bar && !PrefsFindBool("idlewait")) ||
		               (seen_front && !front && menu_bar && ReadMacInt8(0x910));
		if (!started) return;
		boot_milestone(DESK_BOOT_APP);
		boot_milestone(DESK_BOOT_RUNNING);
		running = 0;
		printf("macbox: Bluebox: the Finder is running (%.1f s after the first second%s)\n", now - t0,
		       front ? "" : agent ? ", the agent registered first" : ", another application in front");
	} else
		running++;
	int wait = CPUType >= 4 ? BLUEBOX_AGENT_WAIT : 3 * BLUEBOX_AGENT_WAIT;
	if (!agent && running < wait) return;
	if (!DeskLaunchProgress(DESK_LS_READY, 0, 0)) {
		// (desk busy: its socket is full; again next second)
		if (!logged) printf("macbox: Bluebox: \"ready\" not sent (%s); again each second\n", strerror(errno));
		logged = true;
		fflush(stdout);
		return;
	}
	bluebox_done = true;
	printf("macbox: Bluebox: ready for applications (%s, %.1f s after the first second)\n",
	       agent ? "the Linux Toolbox agent has registered" : "no Linux Toolbox agent in time", now - t0);
	fflush(stdout);
}

// Once a second, from the 1 Hz interrupt (Mac thread, inside an EMUL_OP)
void appmac_second(void)
{
	static bool seen, launched;
	static int gone;
	app_init();
	// The Process Manager has started its first process: the extensions
	// have loaded (CurApName is set). One byte a second until then.
	if (milestone < DESK_BOOT_SYSTEM && ReadMacInt8(0x910))
		boot_milestone(DESK_BOOT_SYSTEM);
	if (!app_name[0]) {
		if (milestone >= DESK_BOOT_SYSTEM) bluebox_second();
		return;
	}
	if (SysErrCount() != syserr_seen) {
		syserr_seen = SysErrCount();
		syserr_age = 0;
	} else if (syserr_age >= 0 && syserr_age < 100000)
		syserr_age++;
	bool front = appmac_in_front();
	uint32 menus = ReadMacInt32(0xa1c), windows = ReadMacInt32(0x9d6);
	if (!seen) {
		// Running: the startup application has a menu bar, or something
		// has one (only the startup application, or what it launched, can
		// have one: it is the first process). A shell that launches its
		// application at once, such as the Linux Toolbox agent of a private
		// Mac, may be in front for less than one of these samples.
		bool menu_bar = menus && (front || ReadMacInt8(0x910));
		if (front) boot_milestone(DESK_BOOT_APP);
		if (menu_bar && (idle_seen || !PrefsFindBool("idlewait"))) {
			seen = true;
			boot_milestone(DESK_BOOT_RUNNING);
			gone = 0;
			struct timespec t;
			clock_gettime(CLOCK_MONOTONIC, &t);
			printf("macbox: startup application %s running (%.1f s after start)\n",
			       appmac_name(), t.tv_sec + t.tv_nsec / 1e9 - t_start);
			return;
		}
		if (menu_bar)
			launched = true;
		// Still starting: only a long absence counts as a quit
		if (launched && front && !menus && !windows) {
			if (++gone >= LAUNCH_QUIT_SECS) {
				char how[96];
				snprintf(how, sizeof how, "quit before its event loop "
				         "(%d s without a menu bar or window)", gone);
				app_gone(how, LAUNCH_QUIT_SECS + 30);
			}
		} else
			gone = 0;
		return;
	}
	if (front && !menus && !windows) {
		if (++gone >= 2)
			app_gone("quit", 30);
	} else
		gone = 0;
}
