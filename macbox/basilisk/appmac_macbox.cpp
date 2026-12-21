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
 *  GPL v2, like the Basilisk II code it is linked with.
 */

#include "sysdeps.h"

#include <string.h>
#include <stdio.h>
#include <time.h>

#include "cpu_emulation.h"
#include "main.h"
#include "prefs.h"
#include "macbox_exit.h"

extern void MacboxQuit(int status);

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

// Once a second, from the 1 Hz interrupt (Mac thread, inside an EMUL_OP)
void appmac_second(void)
{
	static bool seen;
	static int gone;
	app_init();
	if (!app_name[0]) return;
	bool front = appmac_in_front();
	uint32 menus = ReadMacInt32(0xa1c), windows = ReadMacInt32(0x9d6);
	if (!seen) {
		// Running: the startup application has a menu bar, or something
		// has one (only the startup application, or what it launched, can
		// have one: it is the first process). A shell that launches its
		// application at once, such as the Linux Toolbox agent of a private
		// Mac, may be in front for less than one of these samples.
		if (menus && (front || ReadMacInt8(0x910))) {
			seen = true;
			struct timespec t;
			clock_gettime(CLOCK_MONOTONIC, &t);
			printf("macbox: startup application %s running (%.1f s after start)\n",
			       appmac_name(), t.tv_sec + t.tv_nsec / 1e9 - t_start);
		}
		return;
	}
	if (front && !menus && !windows) {
		if (++gone >= 2) {
			printf("macbox: startup application %s quit; shutting the Mac down\n", appmac_name());
			fflush(stdout);
			MacboxQuit(MACBOX_EXIT_SHUTDOWN);
		}
	} else
		gone = 0;
}
