/*
 *  macbox_exit.h - macbox's exit statuses. rootfs/usr/sbin/macbox-supervise
 *  acts on them (docs/crash-handling.md); keep the two in step.
 */
#ifndef MACBOX_EXIT_H
#define MACBOX_EXIT_H

enum {
	MACBOX_EXIT_RESTART = 0,	// the Mac restarted (Special > Restart, a system error's Restart)
	MACBOX_EXIT_STARTUP = 1,	// could not start (prefs, ROM, memory, devices)
	MACBOX_EXIT_SEGV = 3,		// SIGSEGV/SIGBUS (report in the log)
	MACBOX_EXIT_ABORT = 4,		// SIGABRT
	MACBOX_EXIT_BREAK = 5,		// MACBOX_BREAK breakpoint reached (debugging)
	MACBOX_EXIT_TRAP = 6,		// SIGTRAP that is not the Mac's
	MACBOX_EXIT_EXCEPTION = 7,	// Mac exception macbox could not hand to Mac OS
	MACBOX_EXIT_FATAL = 8,		// Basilisk's own fatal errors (QuitEmulator(): bogus
					// EMUL_OP, illegal SCSIDispatch selector, ExtFS or
					// audio init failure)
	MACBOX_EXIT_REFUSED = 9,	// the sandbox refused to start the Mac (a layer this
					// kernel cannot apply, an unsafe disk or folder, the
					// instance already running; docs/sandbox.md): starting
					// again would only be refused again
	MACBOX_EXIT_SHUTDOWN = 80,	// the Mac was shut down (Special > Shut Down)
	MACBOX_EXIT_FORCED = 81,	// restart forced by the user (restart keys, "not responding" box)
	MACBOX_EXIT_SYSERR = 82,	// app Mac: the startup application ended after a Mac
					// system error (syserr_macbox.cpp; "unexpectedly quit")
};

// Leave with this status. QuitEmulator() means MACBOX_EXIT_FATAL: in
// Basilisk it is the way out of fatal errors; the Mac's restart (EMUL_OP
// RESET) calls MacboxQuit(MACBOX_EXIT_RESTART) itself.
void MacboxQuit(int status);

#endif
