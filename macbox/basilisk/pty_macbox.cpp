/*
 *  pty_macbox.cpp - ".LinuxPTY": a Mac device driver that gives Mac
 *  applications Linux shells on pseudo-terminals.
 *
 *  The driver is a small 68k stub (Basilisk II's .Sony/.Disk pattern,
 *  rom_patches.cpp) whose Open/Prime/Control/Status/Close entries are
 *  EMUL_OPs 0x71E0-0x71E4. They are not in Basilisk's emul_op.h enum, so
 *  main_macbox.cpp's macbox_emulop() hands them to PtyEmulOp() here. The
 *  stub is copied into the system heap and installed in a free unit-table
 *  entry right after Basilisk's own InstallDrivers() (PtyInstallDriver()).
 *
 *  Everything is synchronous and never blocks: the pty master is
 *  non-blocking, the Mac application polls with Status. A child shell is
 *  started with posix_spawn (vfork-style: no copy of the Mac address
 *  space) in a new session with the pty slave as its controlling terminal.
 *  A helper thread per child (all signals blocked, like macbox's other
 *  helper threads) sits in waitpid() for that pid only, so no SIGCHLD
 *  handler is needed and no other child of macbox is touched.
 *
 *  Interface (csParam = pb+28; all offsets below are from csParam):
 *    Control 200 OpenSession   in: +2 rows.w +4 cols.w +6 owner.l
 *                              out: +0 session.w, +18 pid.l
 *    Control 201 Write         in: +0 session.w +2 buf.l +6 len.l   out: +10 written.l
 *    Control 202 SetSize       in: +0 session.w +2 rows.w +4 cols.w
 *    Control 203 Signal        in: +0 session.w +2 signal.w (to the foreground job)
 *    Control 204 CloseSession  in: +0 session.w
 *    Control 205 CloseOwner    in: +6 owner.l (closes every session of that owner)
 *    Status  210 Read          in: +0 session.w +2 buf.l +6 len.l
 *                              out: +10 count.l +14 flags.w +16 exitstatus.w
 *    Status  211 Info          in: +0 session.w
 *                              out: +10 bytes available.l +14 flags.w +16 exitstatus.w +18 pid.l
 *    Status  212 Version       out: +10 'LPT1'
 *  flags: bit 0 = child has exited, bit 1 = end of output (exited and
 *  everything read). Errors: paramErr (-50) bad session/argument,
 *  openErr (-23) cannot start a shell, notOpenErr (-28) session closed.
 *
 *  The shell runs as the user macbox runs as (never root with --user), with
 *  HOME = the Mac's share. In a sandboxed macbox (docs/sandbox.md) shells
 *  are not children of macbox: a helper process forked before macbox
 *  confined itself spawns them (PtySpawnShell below, called there) and
 *  passes the pty master back; signals go through the helper, which also
 *  reports exits. See docs/linux-terminal.md.
 *
 *  (C) 2026 apple-linux project, GPL v2 (same as Basilisk II).
 */

#include "sysdeps.h"

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <termios.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <pthread.h>
#include <dirent.h>

#include "cpu_emulation.h"
#include "main.h"
#include "macos_util.h"
#include "sandbox_macbox.h"
#include "user_macbox.h"
#include "snapshot.h"

#define DEBUG 0
#include "debug.h"

extern char **environ;

enum {
	EMUL_OP_PTY_OPEN = 0x71e0,
	EMUL_OP_PTY_PRIME,
	EMUL_OP_PTY_CONTROL,
	EMUL_OP_PTY_STATUS,
	EMUL_OP_PTY_CLOSE,
	EMUL_OP_PTY_LAST = EMUL_OP_PTY_CLOSE
};

enum {
	kOpenSession = 200, kWrite, kSetSize, kSignal, kCloseSession, kCloseOwner,
	kRead = 210, kInfo, kVersion
};

enum { kExited = 1, kEOF = 2 };

const uint16 PtyDriverFlags = 0x4f00;	// dNeedLock, read/write/control/status enabled

// Same layout as Basilisk's .Sony stub, with an 8-character name
static const uint8 pty_driver[] = {
	PtyDriverFlags >> 8, PtyDriverFlags & 0xff, 0, 0, 0, 0, 0, 0,
	0x00, 0x1c,							// Open() offset
	0x00, 0x20,							// Prime() offset
	0x00, 0x24,							// Control() offset
	0x00, 0x30,							// Status() offset
	0x00, 0x56,							// Close() offset
	0x09, '.', 'L', 'i', 'n', 'u', 'x', 'P', 'T', 'Y',	// ".LinuxPTY"

	// Open() (0x1c)
	EMUL_OP_PTY_OPEN >> 8, EMUL_OP_PTY_OPEN & 0xff,
	0x4e, 0x75,							//  rts

	// Prime() (0x20)
	EMUL_OP_PTY_PRIME >> 8, EMUL_OP_PTY_PRIME & 0xff,
	0x60, 0x0e,							//  bra		IOReturn

	// Control() (0x24)
	EMUL_OP_PTY_CONTROL >> 8, EMUL_OP_PTY_CONTROL & 0xff,
	0x0c, 0x68, 0x00, 0x01, 0x00, 0x1a,	//  cmp.w	#1,$1a(a0)
	0x66, 0x04,							//  bne		IOReturn
	0x4e, 0x75,							//  rts

	// Status() (0x30)
	EMUL_OP_PTY_STATUS >> 8, EMUL_OP_PTY_STATUS & 0xff,

	// IOReturn (0x32)
	0x32, 0x28, 0x00, 0x06,				//  move.w	6(a0),d1
	0x08, 0x01, 0x00, 0x09,				//  btst		#9,d1
	0x67, 0x0c,							//  beq		1
	0x4a, 0x40,							//  tst.w	d0
	0x6f, 0x02,							//  ble		2
	0x42, 0x40,							//  clr.w	d0
	0x31, 0x40, 0x00, 0x10,				//2 move.w	d0,$10(a0)
	0x4e, 0x75,							//  rts
	0x4a, 0x40,							//1 tst.w	d0
	0x6f, 0x04,							//  ble		3
	0x42, 0x40,							//  clr.w	d0
	0x4e, 0x75,							//  rts
	0x2f, 0x38, 0x08, 0xfc,				//3 move.l	$8fc,-(sp)	(jIODone)
	0x4e, 0x75,							//  rts

	// Close() (0x56)
	EMUL_OP_PTY_CLOSE >> 8, EMUL_OP_PTY_CLOSE & 0xff,
	0x4e, 0x75							//  rts
};

static int pty_unit = -1;


/*
 *  Sessions
 */

const int MAX_SESSIONS = 8;

struct pty_session {
	bool used;			// slot taken (Mac side open, or child not yet reaped)
	bool mac_open;		// the Mac side has not closed it
	int fd;				// pty master, -1 once closed
	pid_t pid;			// child (session leader), 0 if none
	uint32 owner;
	uint32 gen;			// bumped on every reuse (for the delayed SIGKILL)
	volatile bool exited;
	volatile int status;	// wait status
	int empty_polls;		// reads that found nothing after the shell exited
};

static pty_session sessions[MAX_SESSIONS];
static pthread_mutex_t sess_lock = PTHREAD_MUTEX_INITIALIZER;

// Start a helper thread with every signal blocked (SIGUSR1 is the Mac's
// virtual interrupt and must only ever hit the Mac thread)
static bool start_helper(void *(*fn)(void *), void *arg)
{
	sigset_t all, old;
	sigfillset(&all);
	pthread_sigmask(SIG_BLOCK, &all, &old);
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	pthread_attr_setstacksize(&attr, 64 * 1024);
	pthread_t t;
	bool ok = pthread_create(&t, &attr, fn, arg) == 0;
	pthread_attr_destroy(&attr);
	pthread_sigmask(SIG_SETMASK, &old, NULL);
	return ok;
}

static void free_slot_locked(pty_session *s)
{
	if (!s->mac_open && (s->pid == 0 || s->exited)) {
		s->used = false;
		s->pid = 0;
	}
}

static void *reaper_func(void *arg)
{
	pty_session *s = (pty_session *)arg;
	pid_t pid = s->pid;
	int st = 0;
	pid_t r;
	while ((r = waitpid(pid, &st, 0)) < 0 && errno == EINTR) ;
	pthread_mutex_lock(&sess_lock);
	s->status = r == pid ? st : 0;
	s->exited = true;
	free_slot_locked(s);
	pthread_mutex_unlock(&sess_lock);
	return NULL;
}

struct kill_req { pty_session *s; uint32 gen; pid_t pid; };

static void *killer_func(void *arg)
{
	kill_req *k = (kill_req *)arg;
	sleep(3);
	pthread_mutex_lock(&sess_lock);
	if (k->s->gen == k->gen && k->s->pid == k->pid && !k->s->exited) {
		if (SandboxPtyHelper()) {
			SandboxPtySignal(k->pid, SIGKILL, 1);
			SandboxPtySignal(k->pid, SIGKILL, 0);
		} else {
			kill(-k->pid, SIGKILL);
			kill(k->pid, SIGKILL);
		}
	}
	pthread_mutex_unlock(&sess_lock);
	delete k;
	return NULL;
}

// Signal every process in the terminal's session (the shell is the session
// leader, so the session id is its pid). Closing the master only hangs up
// the shell and the foreground job, and BusyBox ash does not pass SIGHUP on
// to background jobs; a closed terminal window should end them too
// (nohup still protects a job, as on any terminal).
static void signal_session(pid_t sid, int sig)
{
	if (SandboxPtyHelper()) {
		SandboxPtySignal(sid, sig, 2);
		return;
	}
	DIR *d = opendir("/proc");
	if (!d) {
		kill(-sid, sig);
		return;
	}
	struct dirent *de;
	while ((de = readdir(d)) != NULL) {
		pid_t p = atoi(de->d_name);
		if (p > 1 && getsid(p) == sid)
			kill(p, sig);
	}
	closedir(d);
}

static void close_session_locked(pty_session *s)
{
	if (!s->mac_open)
		return;
	s->mac_open = false;
	if (s->fd >= 0) {
		close(s->fd);		// hangs up the terminal: SIGHUP to the shell and the foreground job
		s->fd = -1;
	}
	if (s->pid > 0) {
		signal_session(s->pid, SIGHUP);
		signal_session(s->pid, SIGCONT);
	}
	if (s->pid > 0 && !s->exited) {
		kill_req *k = new kill_req;
		k->s = s; k->gen = s->gen; k->pid = s->pid;
		if (!start_helper(killer_func, k))
			delete k;
	}
	free_slot_locked(s);
}

// A shell on a new pseudo-terminal: returns the master (non-blocking,
// close-on-exec) or -1. Runs in macbox, or in the sandbox's helper process.
int PtySpawnShell(int rows, int cols, pid_t *pid_out, char *slave, size_t slave_len)
{
	int fd = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "macbox: .LinuxPTY: no pseudo-terminal: %s (is devpts mounted on /dev/pts?)\n", strerror(errno));
		return -1;
	}
	if (grantpt(fd) < 0 || unlockpt(fd) < 0 || ptsname_r(fd, slave, slave_len) != 0) {
		fprintf(stderr, "macbox: .LinuxPTY: pseudo-terminal setup failed: %s\n", strerror(errno));
		close(fd);
		return -1;
	}
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);
	struct winsize ws;
	memset(&ws, 0, sizeof ws);
	ws.ws_row = rows > 0 && rows < 1000 ? rows : 24;
	ws.ws_col = cols > 0 && cols < 1000 ? cols : 80;
	ioctl(fd, TIOCSWINSZ, &ws);

	// The child: new session, the slave as stdin/out/err and controlling
	// terminal, default signal handling, nothing else inherited from macbox.
	// It runs as the Mac's user, in the Mac's share (never /root).
	const char *home, *user;
	SandboxShellEnv(&home, &user);
	posix_spawn_file_actions_t fa;
	posix_spawn_file_actions_init(&fa);
	posix_spawn_file_actions_addopen(&fa, 0, slave, O_RDWR, 0);
	posix_spawn_file_actions_adddup2(&fa, 0, 1);
	posix_spawn_file_actions_adddup2(&fa, 0, 2);
	posix_spawn_file_actions_addclosefrom_np(&fa, 3);
	posix_spawn_file_actions_addchdir_np(&fa, home);
	posix_spawnattr_t attr;
	posix_spawnattr_init(&attr);
	sigset_t none, all;
	sigemptyset(&none);
	sigfillset(&all);
	posix_spawnattr_setsigmask(&attr, &none);
	posix_spawnattr_setsigdefault(&attr, &all);
	posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSID | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);

	char e_home[300], e_user[64], e_logname[72], e_tb[160], e_inst[64];
	snprintf(e_home, sizeof e_home, "HOME=%s", home);
	// mac* tools (Remote Toolbox) in the shell talk to this Mac, the only
	// one whose socket the shells can reach (docs/remote-toolbox.md)
	snprintf(e_tb, sizeof e_tb, "MACBOX_TOOLBOX=%s", *SandboxShellToolbox() ? SandboxShellToolbox() : "off");
	snprintf(e_inst, sizeof e_inst, "MACBOX_INSTANCE=%s", SandboxInstance());
	snprintf(e_user, sizeof e_user, "USER=%s", user);
	snprintf(e_logname, sizeof e_logname, "LOGNAME=%s", user);
	char *argv[] = { (char *)"-sh", NULL };
	char *envp[] = {
		(char *)"TERM=vt100",
		e_home,
		(char *)"SHELL=/bin/sh",
		e_user,
		e_logname,
		(char *)(getuid() == 0 ? "PATH=/sbin:/usr/sbin:/bin:/usr/bin" : "PATH=/bin:/usr/bin:/sbin:/usr/sbin"),
		(char *)"PS1=\\u@\\h:\\w\\$ ",
		e_tb,
		e_inst,
		NULL
	};
	pid_t pid;
	int err = posix_spawn(&pid, "/bin/sh", &fa, &attr, argv, envp);
	posix_spawn_file_actions_destroy(&fa);
	posix_spawnattr_destroy(&attr);
	if (err != 0) {
		fprintf(stderr, "macbox: .LinuxPTY: cannot start /bin/sh: %s\n", strerror(err));
		close(fd);
		return -1;
	}
	*pid_out = pid;
	return fd;
}

// A shell of the sandbox helper exited (event thread)
static void helper_exit(pid_t pid, int status)
{
	pthread_mutex_lock(&sess_lock);
	for (int i = 0; i < MAX_SESSIONS; i++) {
		pty_session *s = &sessions[i];
		if (s->used && s->pid == pid && !s->exited) {
			s->status = status;
			s->exited = true;
			free_slot_locked(s);
			break;
		}
	}
	pthread_mutex_unlock(&sess_lock);
}

static int16 open_session(int rows, int cols, uint32 owner, int *sid_out, pid_t *pid_out)
{
	if (!SandboxTerminalAllowed()) {
		fprintf(stderr, "macbox: .LinuxPTY: the Linux Terminal is turned off for this Mac "
		        "(nolinuxterminal, no screen to ask on, or denied at the question)\n");
		return -23;	// openErr
	}
	pthread_mutex_lock(&sess_lock);
	int sid = -1;
	for (int i = 0; i < MAX_SESSIONS; i++)
		if (!sessions[i].used) { sid = i; break; }
	if (sid < 0) {
		pthread_mutex_unlock(&sess_lock);
		fprintf(stderr, "macbox: .LinuxPTY: all %d sessions in use\n", MAX_SESSIONS);
		return -23;
	}
	pty_session *s = &sessions[sid];
	s->used = true;
	s->mac_open = true;
	s->fd = -1;
	s->pid = 0;
	s->owner = owner;
	s->gen++;
	s->exited = false;
	s->status = 0;
	s->empty_polls = 0;
	// In the sandbox the lock stays held across the helper's round trip, so
	// an exit event for this pid cannot be handled before s->pid is set
	bool helper = SandboxPtyHelper();
	if (!helper)
		pthread_mutex_unlock(&sess_lock);

	char slave[64] = "";
	pid_t pid = 0;
	int fd = helper ? SandboxPtyOpen(rows, cols, &pid, slave, sizeof slave)
	                : PtySpawnShell(rows, cols, &pid, slave, sizeof slave);
	if (!helper)
		pthread_mutex_lock(&sess_lock);
	if (fd < 0) {
		s->mac_open = false;
		s->used = false;
		pthread_mutex_unlock(&sess_lock);
		return -23;
	}
	s->fd = fd;
	s->pid = pid;
	pthread_mutex_unlock(&sess_lock);
	if (helper) {
		static bool handler_set;
		if (!handler_set) { SandboxPtySetExitHandler(helper_exit); handler_set = true; }
	} else if (!start_helper(reaper_func, s))
		fprintf(stderr, "macbox: .LinuxPTY: no reaper thread for pid %d\n", pid);
	fprintf(stderr, "macbox: .LinuxPTY: session %d: shell pid %d on %s (%dx%d)%s\n",
	        sid, pid, slave, cols, rows, helper ? " (sandbox helper)" : "");
	*sid_out = sid;
	*pid_out = pid;
	return 0;
}

// Session from csParam+0, or NULL
static pty_session *get_session(uint32 pb)
{
	int sid = (int16)ReadMacInt16(pb + csParam);
	if (sid < 0 || sid >= MAX_SESSIONS || !sessions[sid].used || !sessions[sid].mac_open)
		return NULL;
	return &sessions[sid];
}

// A Mac buffer must lie inside Mac RAM (Mac address == host address)
static bool mac_buffer_ok(uint32 buf, uint32 len)
{
	return buf >= 0x100 && len <= RAMSize && buf + len <= RAMSize && buf + len >= buf;
}

static uint16 session_flags(pty_session *s, bool eof)
{
	uint16 f = 0;
	if (s->exited) f |= kExited;
	if (eof) f |= kEOF;
	return f;
}

static int16 pty_control(uint32 pb)
{
	uint16 code = ReadMacInt16(pb + csCode);
	uint32 p = pb + csParam;
	if (code == 1)		// killIO
		return 0;
	switch (code) {
		case kOpenSession: {
			int sid; pid_t pid;
			int16 err = open_session(ReadMacInt16(p + 2), ReadMacInt16(p + 4), ReadMacInt32(p + 6), &sid, &pid);
			if (err == 0) {
				WriteMacInt16(p + 0, sid);
				WriteMacInt32(p + 18, pid);
			}
			return err;
		}
		case kWrite: {
			pty_session *s = get_session(pb);
			if (!s) return -28;
			uint32 buf = ReadMacInt32(p + 2), len = ReadMacInt32(p + 6);
			WriteMacInt32(p + 10, 0);
			if (!mac_buffer_ok(buf, len)) return -50;
			if (len == 0 || s->fd < 0) return 0;
			ssize_t n = write(s->fd, Mac2HostAddr(buf), len);
			if (n < 0) {
				if (errno == EAGAIN || errno == EINTR) n = 0;
				else return 0;	// EIO: the shell is gone; Info/Read report it
			}
			WriteMacInt32(p + 10, n);
			return 0;
		}
		case kSetSize: {
			pty_session *s = get_session(pb);
			if (!s) return -28;
			struct winsize ws;
			memset(&ws, 0, sizeof ws);
			ws.ws_row = ReadMacInt16(p + 2);
			ws.ws_col = ReadMacInt16(p + 4);
			if (ws.ws_row < 1 || ws.ws_col < 1 || ws.ws_row > 999 || ws.ws_col > 999) return -50;
			if (s->fd >= 0) ioctl(s->fd, TIOCSWINSZ, &ws);	// the kernel sends SIGWINCH
			return 0;
		}
		case kSignal: {
			pty_session *s = get_session(pb);
			if (!s) return -28;
			int sig = ReadMacInt16(p + 2);
			if (sig < 1 || sig > 64) return -50;
			// TIOCSIG: to the terminal's foreground process group
			if (s->fd < 0 || ioctl(s->fd, TIOCSIG, sig) < 0)
				if (s->pid > 0 && !s->exited) {
					if (SandboxPtyHelper()) SandboxPtySignal(s->pid, sig, 1);
					else kill(-s->pid, sig);
				}
			return 0;
		}
		case kCloseSession: {
			pty_session *s = get_session(pb);
			if (!s) return -28;
			pthread_mutex_lock(&sess_lock);
			close_session_locked(s);
			pthread_mutex_unlock(&sess_lock);
			return 0;
		}
		case kCloseOwner: {
			uint32 owner = ReadMacInt32(p + 6);
			pthread_mutex_lock(&sess_lock);
			for (int i = 0; i < MAX_SESSIONS; i++)
				if (sessions[i].used && sessions[i].mac_open && sessions[i].owner == owner)
					close_session_locked(&sessions[i]);
			pthread_mutex_unlock(&sess_lock);
			return 0;
		}
	}
	return -18;	// controlErr
}

static int16 pty_status(uint32 pb)
{
	uint16 code = ReadMacInt16(pb + csCode);
	uint32 p = pb + csParam;
	switch (code) {
		case kVersion:
			WriteMacInt32(p + 10, FOURCC('L','P','T','1'));
			return 0;
		case kRead: {
			pty_session *s = get_session(pb);
			if (!s) return -28;
			uint32 buf = ReadMacInt32(p + 2), len = ReadMacInt32(p + 6);
			WriteMacInt32(p + 10, 0);
			if (!mac_buffer_ok(buf, len)) return -50;
			bool eof = false;
			ssize_t n = 0;
			if (s->fd >= 0 && len > 0) {
				n = read(s->fd, Mac2HostAddr(buf), len);
				if (n < 0) {
					// EIO: no process has the slave open any more
					eof = errno == EIO;
					n = 0;
				} else if (n == 0)
					eof = true;
			}
			// The session is over when the shell has exited and its output is
			// drained: EIO once nothing holds the slave open, or, if a
			// background job still does, after several empty reads
			if (s->exited && n == 0 && !eof && ++s->empty_polls >= 10)
				eof = true;
			WriteMacInt32(p + 10, n);
			WriteMacInt16(p + 14, session_flags(s, eof && s->exited));
			WriteMacInt16(p + 16, s->exited ? (uint16)s->status : 0);
			return 0;
		}
		case kInfo: {
			pty_session *s = get_session(pb);
			if (!s) return -28;
			int avail = 0;
			if (s->fd >= 0 && ioctl(s->fd, FIONREAD, &avail) < 0)
				avail = 0;
			WriteMacInt32(p + 10, avail);
			WriteMacInt16(p + 14, session_flags(s, s->exited && avail == 0));
			WriteMacInt16(p + 16, s->exited ? (uint16)s->status : 0);
			WriteMacInt32(p + 18, s->pid);
			return 0;
		}
	}
	return -18;	// statusErr
}


/*
 *  EMUL_OP entry (from main_macbox.cpp). a0 = parameter block, a1 = DCE.
 */

bool PtyEmulOp(uint16 opcode, M68kRegisters *r)
{
	if (opcode < EMUL_OP_PTY_OPEN || opcode > EMUL_OP_PTY_LAST)
		return false;
	uint32 pb = r->a[0];
	switch (opcode) {
		case EMUL_OP_PTY_OPEN:
			r->d[0] = 0;
			break;
		case EMUL_OP_PTY_PRIME:
			// Sessions are addressed through Control/Status; plain reads
			// and writes on the driver are not supported
			WriteMacInt32(pb + ioActCount, 0);
			r->d[0] = (uint32)(int32)-50;
			break;
		case EMUL_OP_PTY_CONTROL:
			r->d[0] = (uint32)(int32)pty_control(pb);
			break;
		case EMUL_OP_PTY_STATUS:
			r->d[0] = (uint32)(int32)pty_status(pb);
			break;
		case EMUL_OP_PTY_CLOSE:
			// The driver stays installed; sessions belong to their owners
			// (Control 204/205) and are not closed here
			r->d[0] = 0;
			break;
	}
	return true;
}


/*
 *  Install the driver (called right after Basilisk's InstallDrivers)
 */

void PtyInstallDriver(void)
{
	for (int i = 0; i < MAX_SESSIONS; i++)
		sessions[i].fd = -1;

	M68kRegisters r;
	r.d[0] = sizeof(pty_driver);
	Execute68kTrap(0xa71e, &r);		// NewPtrSysClear()
	uint32 drvr = r.a[0];
	if (drvr == 0) {
		fprintf(stderr, "macbox: .LinuxPTY: no system heap memory\n");
		return;
	}
	Host2Mac_memcpy(drvr, pty_driver, sizeof(pty_driver));
	FlushCodeCache(Mac2HostAddr(drvr), sizeof(pty_driver));

	// Highest free unit-table entry at or above 48 (the slot manager and
	// resource drivers fill the table from below)
	uint32 utable = ReadMacInt32(0x11c);	// UTableBase
	int count = ReadMacInt16(0x1d2);		// UnitNtryCnt
	int unit = -1;
	for (int u = count - 1; u >= 48; u--)
		if (ReadMacInt32(utable + u * 4) == 0) { unit = u; break; }
	if (unit < 0) {
		fprintf(stderr, "macbox: .LinuxPTY: no free unit-table entry (%d entries)\n", count);
		return;
	}
	r.a[0] = drvr;
	r.d[0] = (uint32)~unit;			// refNum = -(unit + 1)
	Execute68kTrap(0xa43d, &r);		// DrvrInstallRsrvMem()
	if ((int16)r.d[0] != 0) {
		fprintf(stderr, "macbox: .LinuxPTY: DrvrInstall error %d\n", (int16)r.d[0]);
		return;
	}
	r.a[0] = ReadMacInt32(ReadMacInt32(0x11c) + unit * 4);	// DCE handle
	Execute68kTrap(0xa029, &r);		// HLock()
	uint32 dce = ReadMacInt32(r.a[0]);
	WriteMacInt32(dce + dCtlDriver, drvr);
	WriteMacInt16(dce + dCtlFlags, PtyDriverFlags);
	pty_unit = unit;
	fprintf(stderr, "macbox: .LinuxPTY driver installed, unit %d (refNum %d)\n", unit, ~unit);
}


/*
 *  Snapshots (docs/snapshots.md): only with no terminal session open. A
 *  session is a Linux process and a pty that a clone cannot have, so the
 *  snapshot waits until every Linux Terminal window is closed. What is
 *  saved is the driver's unit number; a clone starts with no sessions.
 */

bool PtySnapshotSave(SnapBuf &b)
{
	pthread_mutex_lock(&sess_lock);
	bool open = false;
	for (int i = 0; i < MAX_SESSIONS; i++)
		if (sessions[i].used) open = true;
	pthread_mutex_unlock(&sess_lock);
	if (open) {
		snapshot_refusal = "a Linux Terminal (.LinuxPTY) session is open";
		return false;
	}
	b.u32((uint32)pty_unit);
	return true;
}

bool PtySnapshotRestore(SnapReader &r)
{
	int32 unit = (int32)r.u32();
	if (!r.done() || unit < -1 || unit >= 4096)	// validated: snapshot_format.cpp
		return false;
	// PtyInstallDriver (which sets these up) ran in the origin only
	pthread_mutex_lock(&sess_lock);
	for (int i = 0; i < MAX_SESSIONS; i++) {
		sessions[i].used = sessions[i].mac_open = false;
		sessions[i].fd = -1;
		sessions[i].pid = 0;
	}
	pthread_mutex_unlock(&sess_lock);
	pty_unit = unit;
	return true;
}
