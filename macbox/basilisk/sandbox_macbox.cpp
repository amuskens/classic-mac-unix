/*
 *  sandbox_macbox.cpp - confine a macbox (docs/sandbox.md)
 *
 *  Mac code runs natively in macbox's address space: whatever macbox can do,
 *  a Mac program can do (it can call into macbox's or libc's code). So the
 *  confinement is of the whole process, in layers, each switchable with the
 *  "sandbox" pref (or MACBOX_SANDBOX in the environment) for A/B tests:
 *
 *    rlimits   core 0, open files, address space (Mac RAM + a margin),
 *              threads; the shells get their own smaller address space
 *    pids      cgroup v2 /sys/fs/cgroup/macbox-NAME with pids.max: every
 *              process and thread of this Mac, shells included
 *    ns        new mount, PID, IPC and UTS namespaces. macbox runs as PID 2
 *              under "macbox-init" (PID 1, reaps orphans; when macbox exits
 *              everything in the namespace is killed). Own /proc, /tmp
 *              (size-limited tmpfs) and /dev/pts (devpts instance), hostname
 *              = the instance name. Other Macs' processes are invisible.
 *    landlock  macbox may open only its ROM, disks, share, state folder and
 *              the devices it needs; no TCP bind; no signals or abstract
 *              Unix sockets outside its domain. Applied while still root and
 *              before any thread exists, so every thread has it.
 *    seccomp   after the drop to the user: a system-call allowlist with
 *              argument checks (socket family, clone flags, prctl and ioctl
 *              numbers); no exec, fork, ptrace, mount, chmod/chown/link,
 *              listen/accept, ... A system call made from Mac RAM/ROM (only
 *              possible on the SIGILL path) is refused too. Refused calls
 *              raise SIGSYS: logged, and the call returns ENOSYS ("seccomp")
 *              or the process is killed ("seccomp=kill").
 *
 *  The Linux Terminal's shells cannot be children of a process that may not
 *  exec, so a helper process ("macbox-pty") is forked before macbox locks
 *  itself down. It drops to the user, gets its own Landlock domain (read and
 *  run system files, write only the share and its private /tmp) and a small
 *  seccomp denylist, and spawns shells on request (pty master passed back
 *  over a Unix socket). "nolinuxterminal true" leaves it out.
 *
 *  (C) 2026 apple-linux project, GPL v2 (same as Basilisk II).
 */

#include "sysdeps.h"

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <stdarg.h>
#include <algorithm>
#include <poll.h>
#include <signal.h>
#include <sched.h>
#include <dirent.h>
#include <ucontext.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <linux/audit.h>
#include <linux/landlock.h>
#include <linux/fb.h>
#include <linux/kd.h>
#include <linux/input.h>
#include <linux/fs.h>
#include <linux/fd.h>
#include <linux/cdrom.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include <string>
#include <vector>
using std::string;
using std::vector;

#include "prefs.h"
#include "user_macbox.h"
#include "sandbox_macbox.h"
#include "macbox_exit.h"
#include "fb_map.h"
#include "scsi_pass.h"
#include <scsi/sg.h>

extern int PtySpawnShell(int rows, int cols, pid_t *pid, char *slave, size_t slave_len);	// pty_macbox.cpp
extern void RtbPrepare(void);		// rtb_macbox.cpp: the Remote Toolbox socket, made while root
extern void NetMacboxPrepare(void);	// net_macbox.cpp: the AppleTalk tap, made while root
extern int RtbListenFd(void);
extern const char *RtbSocketPath(void);	// its path ("" if none)
extern void VideoInputGrab(bool on);	// video_fbdev.cpp: macbox's exclusive hold on the keyboard and mouse
extern void ShadowHold(bool on);	// video_shadow.cpp: no copying from a lower depth's shadow screen
extern int snapshot_dir_fd(void);		// snapshot_macbox.cpp: -1 without snapshots
extern int snapshot_stage_fd(void);		// this Mac's staging folder in it (-1: none)
extern vector<int> &snapshot_used_dirs(void);	// folders of the snapshot files it uses

// true if folder DIR is folder TOP or inside it (walked up with "..")
static bool dir_beneath(int dir, int top)
{
	struct stat t, s, u;
	if (dir < 0 || top < 0 || fstat(top, &t) < 0) return false;
	int cur = fcntl(dir, F_DUPFD_CLOEXEC, 0);
	for (int depth = 0; cur >= 0 && depth < 512; depth++) {
		if (fstat(cur, &s) < 0) break;
		if (s.st_dev == t.st_dev && s.st_ino == t.st_ino) { close(cur); return true; }
		int up = openat(cur, "..", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		if (up < 0 || fstat(up, &u) < 0 || (u.st_dev == s.st_dev && u.st_ino == s.st_ino)) {	// "/"
			if (up >= 0) close(up);
			break;
		}
		close(cur);
		cur = up;
	}
	if (cur >= 0) close(cur);
	return false;
}
extern bool snapshot_restoring(void);
extern std::string xpram_name;		// xpram_unix.cpp: where XPRAM is saved

// clone() flags that make namespaces
#define CLONE_NS_BITS (0x00020000 /*NEWNS*/ | 0x02000000 /*NEWCGROUP*/ | 0x04000000 /*NEWUTS*/ | \
                       0x08000000 /*NEWIPC*/ | 0x10000000 /*NEWUSER*/ | 0x20000000 /*NEWPID*/ | 0x40000000 /*NEWNET*/)

#define PR_M68K_MACOS		0x4d61634f
#define PR_M68K_MACOS_GET	3

/*
 *  Configuration
 */

static bool want_ns, want_pids, want_landlock, want_seccomp, want_rlimits;
static bool seccomp_kill;
static bool best_effort;		// "besteffort": run without a layer that cannot be applied
static bool want_procfilter = true;	// small filters for macbox-ns and macbox-init
static bool debug;

static void dbg(const char *what)
{
	if (!debug) return;
	char buf[128];
	int n = snprintf(buf, sizeof buf, "macbox: sandbox: [pid %d] %s\n", (int)getpid(), what);
	write(2, buf, n);
}
static bool terminal_on = true;
static unsigned lim_as = 24, lim_shellas = 64, lim_pids = 128, lim_nofile = 256,
                lim_nproc = 0, lim_tmp = 16, lim_fsize = 0;	// MB or counts; 0 = no limit
static string instance = "main";

// The Linux Terminal confirmation (docs/sandbox.md): before the first shell
// of a session the helper process (not macbox, whose memory Mac code can
// change) asks on the screen, and only a key typed on the keyboard answers.
static bool confirm_wanted = true;	// "linuxterminalconfirm" (default true)
static bool pty_confirmed;		// macbox: the helper has said yes
static string shell_toolbox;		// the Remote Toolbox socket the shells may use ("" = none)

static int pty_req = -1;		// macbox end of the request socket
static int pty_evt = -1;		// macbox end of the exit-event socket
static pthread_mutex_t pty_lock = PTHREAD_MUTEX_INITIALIZER;
static void (*pty_exit_fn)(pid_t, int);
static bool helper_ok;

static void log_msg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void log_msg(const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	printf("macbox: sandbox: %s\n", buf);
}

// A layer that was asked for ("sandbox all" or by name) and cannot be
// applied: the Mac does not start, unless "besteffort" is in the sandbox
// pref (or MACBOX_SANDBOX). Fail closed: a kernel without Landlock or
// seccomp must not silently give an unconfined Mac (docs/sandbox.md).
static void layer_failed(bool *want, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void layer_failed(bool *want, const char *fmt, ...)
{
	char buf[400];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	if (best_effort) {
		log_msg("%s; layer OFF (besteffort)", buf);
		if (want) *want = false;
		return;
	}
	char msg[600];
	snprintf(msg, sizeof msg, "macbox: sandbox: %s. REFUSING to start the Mac without it "
	         "(\"sandbox ... besteffort\" in the prefs runs it anyway; docs/sandbox.md)\n", buf);
	fputs(msg, stdout);		// (stdout and stderr both go to the log)
	fflush(stdout);
	int k = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);	// the console and dmesg
	if (k >= 0) {
		char km[620];
		int n = snprintf(km, sizeof km, "<3>%s", msg);
		if (write(k, km, n) < 0) {}
		close(k);
	}
	_exit(MACBOX_EXIT_REFUSED);
}

static void parse_layers(const char *s)
{
	if (!s) return;
	string w;
	for (const char *p = s;; p++) {
		if (*p && *p != ' ' && *p != ',' && *p != '\t') { w += *p; continue; }
		if (!w.empty()) {
			bool on = true;
			string k = w;
			if (k[0] == '-' || k[0] == '!') { on = false; k = k.substr(1); }
			size_t eq = k.find('=');
			string v = eq == string::npos ? "" : k.substr(eq + 1);
			if (eq != string::npos) { k = k.substr(0, eq); if (v == "0" || v == "off") on = false; }
			if (k == "all" || k == "on") want_ns = want_pids = want_landlock = want_seccomp = want_rlimits = on;
			else if (k == "off" || k == "none") want_ns = want_pids = want_landlock = want_seccomp = want_rlimits = false;
			else if (k == "ns") want_ns = on;
			else if (k == "pids") want_pids = on;
			else if (k == "landlock") want_landlock = on;
			else if (k == "seccomp") { want_seccomp = on; if (v == "kill") seccomp_kill = true; }
			else if (k == "rlimits") want_rlimits = on;
			else if (k == "terminal") terminal_on = on;
			else if (k == "procfilter") want_procfilter = on;
			else if (k == "besteffort") best_effort = on;
			else log_msg("unknown layer '%s' ignored", w.c_str());
			w.clear();
		}
		if (!*p) break;
	}
}

static void parse_limits(const char *s)
{
	if (!s) return;
	struct { const char *k; unsigned *v; } t[] = {
		{"as", &lim_as}, {"shellas", &lim_shellas}, {"pids", &lim_pids}, {"nofile", &lim_nofile},
		{"nproc", &lim_nproc}, {"tmp", &lim_tmp}, {"fsize", &lim_fsize},
	};
	for (const char *p = s; *p; ) {
		while (*p == ' ' || *p == ',') p++;
		for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) {
			size_t n = strlen(t[i].k);
			if (strncmp(p, t[i].k, n) == 0 && p[n] == '=') { *t[i].v = strtoul(p + n + 1, NULL, 10); break; }
		}
		while (*p && *p != ' ' && *p != ',') p++;
	}
}

bool SandboxTerminalAllowed(void) { return terminal_on; }
bool SandboxPtyHelper(void) { return helper_ok; }

void SandboxShellEnv(const char **home, const char **user)
{
	const char *share = PrefsFindString("extfs");
	struct stat st;
	if (share && *share && stat(share, &st) == 0 && S_ISDIR(st.st_mode))
		*home = share;
	else if (MacboxUserHome())
		*home = MacboxUserHome();
	else
		*home = getenv("HOME") ? getenv("HOME") : "/";
	*user = MacboxUserName() ? MacboxUserName() : (getuid() == 0 ? "root" : "user");
}

// For the shells' environment: MACBOX_TOOLBOX (this Mac's own Remote
// Toolbox socket, the only one the shells can reach) and MACBOX_INSTANCE
static bool in_helper;
const char *SandboxShellToolbox(void) { return in_helper ? shell_toolbox.c_str() : RtbSocketPath(); }
const char *SandboxInstance(void) { return instance.c_str(); }

// Overwrite argv[0..] in place so ps/pidof show what an extra process is
static void set_proc_name(int argc, char **argv, const char *name)
{
	prctl(PR_SET_NAME, name, 0, 0, 0);
	if (argc < 1 || !argv[0]) return;
	char *start = argv[0], *end = argv[0] + strlen(argv[0]);
	for (int i = 1; i < argc && argv[i]; i++)
		if (argv[i] == end + 1) end = argv[i] + strlen(argv[i]);
	size_t room = end - start;
	memset(start, 0, room);
	strncpy(start, name, room);
}

static bool become_user(void)
{
	uid_t uid; gid_t gid;
	if (!MacboxUserIds(&uid, &gid))
		return getuid() != 0;		// no --user: fine only if not root
	return setgroups(1, &gid) == 0 && setresgid(gid, gid, gid) == 0 && setresuid(uid, uid, uid) == 0;
}

static bool write_file(const char *path, const char *text)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0) return false;
	bool ok = write(fd, text, strlen(text)) == (ssize_t)strlen(text);
	close(fd);
	return ok;
}


/*
 *  Paths that root uses before the Mac is confined
 *
 *  Folders the user can write (the share in their home, their state folder)
 *  are never resolved through symbolic links: a user, or Mac code in an
 *  earlier session, could have swapped one for a link to somewhere else, and
 *  root would then make, chown or grant Landlock rights on the link's target
 *  (red-team review B1). Every component is opened with O_NOFOLLOW (openat2
 *  RESOLVE_NO_SYMLINKS where the kernel has it), and the descriptor itself,
 *  not the path, is what gets the Landlock rule.
 */

#ifndef __NR_openat2
#define __NR_openat2 437
#endif
#ifndef RESOLVE_NO_SYMLINKS
#define RESOLVE_NO_SYMLINKS 0x04
#endif
struct sb_open_how { uint64_t flags, mode, resolve; };

// open(2) that fails (ELOOP) if any component of PATH is a symbolic link
static int open_nolinks(const char *path, int flags)
{
	struct sb_open_how how;
	how.flags = (uint64_t)(flags | O_CLOEXEC | O_NOFOLLOW);
	how.mode = 0;
	how.resolve = RESOLVE_NO_SYMLINKS;
	int fd = syscall(__NR_openat2, AT_FDCWD, path, &how, sizeof how);
	if (fd >= 0 || errno != ENOSYS)
		return fd;
	// (no openat2: walk the path one component at a time)
	if (path[0] != '/') { errno = EINVAL; return -1; }
	int dir = open("/", O_PATH | O_DIRECTORY | O_CLOEXEC);
	string rest = path + 1;
	while (dir >= 0) {
		size_t sl = rest.find('/');
		string comp = rest.substr(0, sl);
		bool last = sl == string::npos || rest.find_first_not_of('/', sl) == string::npos;
		int nfd = comp.empty() ? dup(dir) :
		          openat(dir, comp.c_str(), (last ? flags : O_PATH | O_DIRECTORY) | O_NOFOLLOW | O_CLOEXEC);
		int e = errno;
		close(dir);
		if (nfd < 0) { errno = e; return -1; }
		if (last) {
			struct stat st;
			if (fstat(nfd, &st) == 0 && S_ISLNK(st.st_mode)) { close(nfd); errno = ELOOP; return -1; }
			return nfd;
		}
		dir = nfd;
		rest = rest.substr(sl + 1);
	}
	return -1;
}

// A folder for the user (state, share): made if missing, never through a
// link, and it must belong to the user. Parents that are missing are made
// as root's (mode 0755). Returns an O_RDONLY|O_DIRECTORY descriptor, or -1
// with *why set.
static int prepare_user_dir(const char *path, uid_t uid, gid_t gid, string *why)
{
	if (!path || path[0] != '/') { *why = "not an absolute path"; return -1; }
	string p = path;
	while (p.size() > 1 && p[p.size() - 1] == '/') p.erase(p.size() - 1);
	size_t sl = p.rfind('/');
	string parent = sl == 0 ? "/" : p.substr(0, sl), name = p.substr(sl + 1);
	if (name.empty() || name == "." || name == "..") { *why = "bad folder name"; return -1; }
	int pfd = open_nolinks(parent.c_str(), O_PATH | O_DIRECTORY);
	if (pfd < 0 && errno == ENOENT && geteuid() == 0) {
		// make the missing parents, root's, one component at a time
		string sofar;
		size_t at = 1;
		for (;;) {
			size_t e = parent.find('/', at);
			sofar = parent.substr(0, e);
			if (mkdir(sofar.c_str(), 0755) < 0 && errno != EEXIST) break;
			if (e == string::npos) break;
			at = e + 1;
		}
		pfd = open_nolinks(parent.c_str(), O_PATH | O_DIRECTORY);
	}
	if (pfd < 0) { *why = parent + ": " + strerror(errno) + (errno == ELOOP ? " (a symbolic link on the way)" : ""); return -1; }
	struct stat pst;
	if (fstat(pfd, &pst) < 0 || !S_ISDIR(pst.st_mode)) { close(pfd); *why = parent + ": not a folder"; return -1; }
	// The parent: root's and not writable by others (then nobody but root can
	// rename or replace the folder), or the user's own home
	if (!((pst.st_uid == 0 && !(pst.st_mode & 022)) || pst.st_uid == uid)) {
		close(pfd);
		*why = parent + ": must belong to root (not writable by others) or to the user";
		return -1;
	}
	bool made = mkdirat(pfd, name.c_str(), 0700) == 0;
	int fd = openat(pfd, name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	int e = errno;
	close(pfd);
	if (fd < 0) { *why = p + ": " + strerror(e) + (e == ELOOP || e == ENOTDIR ? " (a symbolic link or not a folder)" : ""); return -1; }
	struct stat st;
	if (fstat(fd, &st) < 0 || !S_ISDIR(st.st_mode)) { close(fd); *why = p + ": not a folder"; return -1; }
	if (st.st_uid != uid) {
		// only a folder root has just made is handed over
		if (!(made && st.st_uid == 0 && fchown(fd, uid, gid) == 0)) {
			close(fd);
			char b[64];
			snprintf(b, sizeof b, " belongs to uid %u, not %u", (unsigned)st.st_uid, (unsigned)uid);
			*why = p + b;
			return -1;
		}
	}
	return fd;
}

static int share_fd = -1, state_fd = -1;	// prepared by MacboxSandboxInit
static int shared_fd_for_rtb = -1;		// a copy of share_fd kept for the Remote Toolbox
static int mac_only_fd = -1;			// MacboxSandboxMacOnlyFd: closed in the other processes
void MacboxSandboxMacOnlyFd(int fd) { mac_only_fd = fd; }
static void close_mac_only_fd(void)
{
	if (mac_only_fd >= 0) { close(mac_only_fd); mac_only_fd = -1; }
}
int SandboxShareFd(void) { return shared_fd_for_rtb; }

// The pref paths of disks: none may go through a link, and a whole disk
// that also holds other systems' partitions is refused (red-team review
// B3: on the .hda boot /dev/sda holds the Linux root and the Mac boot
// volume; Mac code with write access to it would own the machine).
static uint32 be32(const uint8 *p) { return (uint32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

static bool apm_type_is_mac(const char *t)
{
	static const char *ok[] = { "Apple_partition_map", "Apple_HFS", "Apple_Free", "Apple_Void", "Apple_Extra",
	                            "Apple_Scratch", "Apple_Patches", "Apple_FWDriver", "Apple_Bootstrap", NULL };
	if (strncmp(t, "Apple_Driver", 12) == 0) return true;
	for (int i = 0; ok[i]; i++) if (strcmp(t, ok[i]) == 0) return true;
	return false;
}

static bool read_sys_ulong(const string &path, unsigned long long *v)
{
	FILE *f = fopen(path.c_str(), "r");
	if (!f) return false;
	bool ok = fscanf(f, "%llu", v) == 1;
	fclose(f);
	return ok;
}

// Every partition is checked, not the first N: a map with more entries
// than are checked, or a partition Linux sees that the check did not
// account for, is refused (red-team E3: a 66-entry map whose last entry is
// Apple_UNIX_SVR2 passed a check of the first 64)
#define APM_MAX_ENTRIES 255		// the kernel ignores maps with 256 or more (DISK_MAX_PARTS)

// "" = fine; otherwise why the device must not be given to a Mac
static string whole_disk_problem(int fd, const struct stat &st)
{
	if (!S_ISBLK(st.st_mode)) return "";
	char sys[96];
	snprintf(sys, sizeof sys, "/sys/dev/block/%u:%u/partition", major(st.st_rdev), minor(st.st_rdev));
	if (access(sys, F_OK) == 0) return "";		// a partition: only that slice
	// a whole disk: the partitions Linux sees on it (number, start sector)
	struct kpart { unsigned long long no, start; };
	vector<kpart> kparts;
	snprintf(sys, sizeof sys, "/sys/dev/block/%u:%u", major(st.st_rdev), minor(st.st_rdev));
	if (DIR *d = opendir(sys)) {
		while (struct dirent *de = readdir(d)) {
			if (de->d_name[0] == '.') continue;
			string dir = string(sys) + "/" + de->d_name;
			kpart k;
			if (!read_sys_ulong(dir + "/partition", &k.no)) continue;
			if (!read_sys_ulong(dir + "/start", &k.start)) k.start = ~0ULL;
			kparts.push_back(k);
		}
		closedir(d);
	} else
		return "cannot read its partitions in /sys";
	uint8 b[1024];
	if (pread(fd, b, sizeof b, 0) != (ssize_t)sizeof b) return "cannot read its first blocks";
	uint32 bs = (uint32)b[2] << 8 | b[3];
	if (b[0] == 'E' && b[1] == 'R' && bs >= 512) {
		// Apple partition map, read the way the kernel reads it (block/
		// partitions/mac.c: entry i at byte i * block size): every entry
		// must be a Mac one, and every partition Linux sees must be one of
		// them
		uint8 e[512];
		uint32 n = 1;
		struct apm { bool mac; unsigned long long start; };
		vector<apm> map(1);
		for (uint32 i = 1; i <= n; i++) {
			if (pread(fd, e, sizeof e, (off_t)i * bs) != (ssize_t)sizeof e || e[0] != 'P' || e[1] != 'M') {
				char r[96];
				snprintf(r, sizeof r, "its Apple partition map is unreadable at entry %u of %u", i, n);
				return r;
			}
			if (i == 1) {
				n = be32(e + 4);
				if (n < 1 || n > APM_MAX_ENTRIES) {
					char r[96];
					snprintf(r, sizeof r, "its Apple partition map claims %u entries (at most %u are checked)", n, APM_MAX_ENTRIES);
					return r;
				}
			}
			char type[33];
			memcpy(type, e + 48, 32); type[32] = 0;
			if (!apm_type_is_mac(type)) {
				char r[96];
				snprintf(r, sizeof r, "it is a whole disk whose partition %u is \"%s\"", i, type);
				return r;
			}
			apm a = { true, (unsigned long long)be32(e + 8) * (bs / 512) };
			map.push_back(a);
		}
		for (size_t k = 0; k < kparts.size(); k++) {
			unsigned long long p = kparts[k].no;
			if (p < 1 || p > n || !map[p].mac || map[p].start != kparts[k].start) {
				char r[128];
				snprintf(r, sizeof r, "Linux sees partition %llu (start sector %llu) that its Apple map (%u entries) "
				         "does not account for", p, kparts[k].start, n);
				return r;
			}
		}
		return "";
	}
	if (memcmp(b + 512, "EFI PART", 8) == 0) return "it is a whole disk with a GPT partition table";
	if (b[510] == 0x55 && b[511] == 0xaa && !(b[0] == 'L' && b[1] == 'K'))
		return "it is a whole disk with a PC (MBR) partition table";
	if (!kparts.empty()) return "it is a whole disk and Linux sees partitions on it";
	return "";		// a plain HFS volume on the whole device
}

static void check_disks(const char *pref)
{
	for (int i = 0; const char *p = PrefsFindString(pref, i); i++) {
		if (*p == '*') p++;
		int fd = open_nolinks(p, O_RDONLY | O_NONBLOCK);
		if (fd < 0 && errno == ELOOP) {
			printf("macbox: REFUSING %s %s: it goes through a symbolic link (docs/sandbox.md)\n", pref, p);
			fflush(stdout);
			exit(MACBOX_EXIT_REFUSED);
		}
		if (fd < 0) continue;		// Basilisk reports a missing disk itself
		struct stat st;
		string why = fstat(fd, &st) < 0 ? string(strerror(errno)) : whole_disk_problem(fd, st);
		close(fd);
		if (!why.empty()) {
			printf("macbox: REFUSING %s %s: %s. Give the Mac its own partition or disk "
			       "(docs/sandbox.md, \"Disks\").\n", pref, p, why.c_str());
			fflush(stdout);
			exit(MACBOX_EXIT_REFUSED);
		}
	}
}


/*
 *  Landlock
 */

#ifndef LANDLOCK_ACCESS_FS_IOCTL_DEV
#define LANDLOCK_ACCESS_FS_IOCTL_DEV (1ULL << 15)
#endif
#define LL_FS_ABI1 ((1ULL << 13) - 1)
#define LL_FILE_RIGHTS (LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_WRITE_FILE | \
                        LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_TRUNCATE | LANDLOCK_ACCESS_FS_IOCTL_DEV)
#define R_READ   (LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR)
#define R_RX     (R_READ | LANDLOCK_ACCESS_FS_EXECUTE)
#define R_DEV    (LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_IOCTL_DEV)
#define R_TREE   (R_READ | LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_REMOVE_DIR | \
                  LANDLOCK_ACCESS_FS_REMOVE_FILE | LANDLOCK_ACCESS_FS_MAKE_DIR | LANDLOCK_ACCESS_FS_MAKE_REG | \
                  LANDLOCK_ACCESS_FS_REFER | LANDLOCK_ACCESS_FS_TRUNCATE)

static int ll_abi = -1;

static int landlock_abi(void)
{
	if (ll_abi < 0) {
		ll_abi = syscall(__NR_landlock_create_ruleset, NULL, 0, LANDLOCK_CREATE_RULESET_VERSION);
		if (ll_abi < 0) ll_abi = 0;
	}
	return ll_abi;
}

static uint64_t ll_handled_fs(void)
{
	int abi = landlock_abi();
	uint64_t fs = LL_FS_ABI1;
	if (abi >= 2) fs |= LANDLOCK_ACCESS_FS_REFER;
	if (abi >= 3) fs |= LANDLOCK_ACCESS_FS_TRUNCATE;
	if (abi >= 5) fs |= LANDLOCK_ACCESS_FS_IOCTL_DEV;
	return fs;
}

struct ll_ruleset {
	int fd;
	uint64_t fs;
	int rules;
};

static bool ll_create(ll_ruleset &rs, bool fs_rules, bool no_tcp_bind)
{
	int abi = landlock_abi();
	rs.fd = -1; rs.rules = 0;
	if (abi < 1) return false;
	struct landlock_ruleset_attr attr;
	memset(&attr, 0, sizeof attr);
	rs.fs = fs_rules ? ll_handled_fs() : 0;
	attr.handled_access_fs = rs.fs;
	if (abi >= 4 && no_tcp_bind)
		attr.handled_access_net = LANDLOCK_ACCESS_NET_BIND_TCP;	// no rules: no TCP bind at all
	if (abi >= 6)
		attr.scoped = LANDLOCK_SCOPE_SIGNAL | LANDLOCK_SCOPE_ABSTRACT_UNIX_SOCKET;
	size_t size = abi >= 6 ? sizeof attr : abi >= 4 ? 16 : 8;
	if (!attr.handled_access_fs && !attr.handled_access_net && !attr.scoped)
		return false;
	rs.fd = syscall(__NR_landlock_create_ruleset, &attr, size, 0);
	return rs.fd >= 0;
}

static void ll_allow_fd(ll_ruleset &rs, int fd, const char *path, uint64_t access)
{
	if (fd < 0 || rs.fd < 0 || !rs.fs) return;
	struct stat st;
	if (fstat(fd, &st) == 0 && !S_ISDIR(st.st_mode))
		access &= LL_FILE_RIGHTS;
	struct landlock_path_beneath_attr pb;
	pb.allowed_access = access & rs.fs;
	pb.parent_fd = fd;
	if (pb.allowed_access && syscall(__NR_landlock_add_rule, rs.fd, LANDLOCK_RULE_PATH_BENEATH, &pb, 0) == 0)
		rs.rules++;
	else if (pb.allowed_access)
		log_msg("landlock: rule for %s: %s", path, strerror(errno));
}

// A rule for PATH. Never through a symbolic link (FOLLOW: only for a few
// system files in root's folders, such as /etc/localtime)
static void ll_allow(ll_ruleset &rs, const char *path, uint64_t access, bool quiet = false, bool follow = false)
{
	if (!path || !*path || rs.fd < 0 || !rs.fs) return;
	int fd = follow ? open(path, O_PATH | O_CLOEXEC) : open_nolinks(path, O_PATH);
	if (fd < 0) {
		if (!quiet || errno == ELOOP)
			log_msg("landlock: %s: %s (no rule)%s", path, strerror(errno),
			        errno == ELOOP ? ": a symbolic link on the way" : "");
		return;
	}
	struct stat st;
	if (fstat(fd, &st) == 0 && !S_ISDIR(st.st_mode))
		access &= LL_FILE_RIGHTS;
	struct landlock_path_beneath_attr pb;
	pb.allowed_access = access & rs.fs;
	pb.parent_fd = fd;
	if (pb.allowed_access && syscall(__NR_landlock_add_rule, rs.fd, LANDLOCK_RULE_PATH_BENEATH, &pb, 0) == 0)
		rs.rules++;
	else if (pb.allowed_access)
		log_msg("landlock: rule for %s: %s", path, strerror(errno));
	close(fd);
}

static bool ll_enforce(ll_ruleset &rs, const char *who)
{
	if (rs.fd < 0) return false;
	int r = syscall(__NR_landlock_restrict_self, rs.fd, 0);
	int e = errno;
	close(rs.fd);
	rs.fd = -1;
	if (r < 0) { log_msg("landlock: %s: restrict_self: %s", who, strerror(e)); return false; }
	return true;
}

// Paths from a disk-like pref ("*" prefix = read-only in Basilisk)
static void ll_allow_pref_files(ll_ruleset &rs, const char *pref)
{
	for (int i = 0; const char *p = PrefsFindString(pref, i); i++) {
		if (*p == '*') p++;
		ll_allow(rs, p, R_DEV | LANDLOCK_ACCESS_FS_TRUNCATE);
	}
}

// macbox's own domain: only what the Mac needs
static void landlock_macbox(void)
{
	ll_ruleset rs;
	if (landlock_abi() < 6)
		return layer_failed(&want_landlock, "landlock: %s (ABI %d; macbox needs 6 for signal and socket scoping)",
		                    landlock_abi() < 1 ? "not available in this kernel" : "too old", landlock_abi());
	if (!ll_create(rs, true, true))
		return layer_failed(&want_landlock, "landlock: cannot create a ruleset: %s", strerror(errno));
	ll_allow(rs, PrefsFindString("rom") ? PrefsFindString("rom") : "ROM", LANDLOCK_ACCESS_FS_READ_FILE);
	ll_allow_pref_files(rs, "disk");
	ll_allow_pref_files(rs, "floppy");
	ll_allow_pref_files(rs, "cdrom");
	// SCSI passthrough (docs/scsi-passthrough.md): the /dev/sgN the prefs
	// name; scsi_macbox.cpp opens and checks them in InitAll
	for (int id = 0; id < 7; id++) {
		char pref[8];
		snprintf(pref, sizeof pref, "scsi%d", id);
		const char *p = PrefsFindString(pref);
		if (p && scsi_pass_path_ok(p)) ll_allow(rs, p, R_DEV);
	}
	// the share and the state folder: the descriptors MacboxSandboxInit
	// checked (the user's folders, reached without links)
	ll_allow_fd(rs, share_fd, "the share", R_TREE);
	ll_allow_fd(rs, state_fd, "the state folder", R_TREE);
	const char *fb = PrefsFindString("fbdevicefile");
	if (!fb || !*fb) fb = "/dev/fb0";
	if (strcmp(fb, "none") != 0) {
		ll_allow(rs, fb, R_DEV);
		ll_allow(rs, "/dev/input", R_READ | LANDLOCK_ACCESS_FS_IOCTL_DEV);
		ll_allow(rs, "/dev/tty0", R_DEV, true);
		ll_allow(rs, "/dev/tty1", R_DEV, true);
	}
	ll_allow(rs, "/dev/null", LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_WRITE_FILE);
	ll_allow(rs, "/dev/urandom", LANDLOCK_ACCESS_FS_READ_FILE);
	ll_allow(rs, "/proc", R_READ);
	ll_allow(rs, "/etc/resolv.conf", LANDLOCK_ACCESS_FS_READ_FILE, true, true);
	ll_allow(rs, "/etc/hosts", LANDLOCK_ACCESS_FS_READ_FILE, true, true);
	ll_allow(rs, "/etc/localtime", LANDLOCK_ACCESS_FS_READ_FILE, true, true);
	if (getenv("MACBOX_TRACE"))
		ll_allow(rs, "/var/log", LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_MAKE_REG | LANDLOCK_ACCESS_FS_TRUNCATE);
	// Snapshots (docs/snapshots.md section 10): by the descriptors
	// snapshot_early_init opened and checked. In the snapshot directory
	// only "add a new file" (MAKE_REG, and REFER to move one in from the
	// staging folder): no reading, writing, truncating, replacing or
	// removing what is there, which may be another Mac's snapshot (mapped
	// by running clones) or delta (sandbox review 3). All plain-file
	// rights in this Mac's own staging folder, where snapshots, screenshots
	// and the origin's delta are written before they are moved in. A
	// clone's XPRAM file next to its delta; the deltas themselves were
	// opened before the sandbox.
	ll_allow_fd(rs, snapshot_dir_fd(), "the snapshot directory",
	            LANDLOCK_ACCESS_FS_MAKE_REG | LANDLOCK_ACCESS_FS_REFER);
	ll_allow_fd(rs, snapshot_stage_fd(), "the snapshot staging folder",
	            LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_MAKE_REG |
	            LANDLOCK_ACCESS_FS_REMOVE_FILE | LANDLOCK_ACCESS_FS_TRUNCATE | LANDLOCK_ACCESS_FS_REFER);
	if (snapshot_restoring())
		ll_allow(rs, xpram_name.c_str(), LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_TRUNCATE);
	// NuBus passthrough (docs/nubus-passthrough.md): the slot's device
	const char *nb = getenv("MACBOX_NUBUS");
	if (!nb || !*nb) nb = PrefsFindString("nubus");
	if (nb && *nb) {
		char dev[32];
		unsigned slot = strtoul(nb, NULL, 16);
		if (slot >= 9 && slot <= 0xe) {
			snprintf(dev, sizeof dev, "/dev/nubus-pt-%x", slot);
			ll_allow(rs, dev, R_DEV);
		}
	}
	int n = rs.rules;
	if (!ll_enforce(rs, "macbox"))
		return layer_failed(&want_landlock, "landlock: restrict_self failed");
	log_msg("landlock: macbox confined (ABI %d, %d rules; no TCP bind; signals and abstract sockets scoped)",
	        landlock_abi(), n);
}

// The shells' domain: run system programs, write only the share and /tmp
static void landlock_shells(void)
{
	ll_ruleset rs;
	if (landlock_abi() < 6 || !ll_create(rs, true, true)) {
		// (macbox itself refuses to start in that case, unless besteffort)
		log_msg("terminal helper: no Landlock; the Linux Terminal is off");
		_exit(1);
	}
	static const char *rx[] = { "/bin", "/sbin", "/usr", "/lib", "/lib64", NULL };
	for (int i = 0; rx[i]; i++) ll_allow(rs, rx[i], R_RX, true);
	ll_allow(rs, "/etc", R_READ);
	ll_allow(rs, "/proc", R_READ);
	ll_allow(rs, "/sys", R_READ, true);
	// (no rule for "/" or "/dev": a rule covers everything beneath it, so
	// even "list folders" on / would show every folder, other Macs' too)
	static const char *dev[] = { "/dev/null", "/dev/zero", "/dev/full", "/dev/random", "/dev/urandom",
	                             "/dev/tty", "/dev/ptmx", NULL };
	for (int i = 0; dev[i]; i++) ll_allow(rs, dev[i], R_DEV, true);
	ll_allow(rs, "/dev/pts", R_READ | R_DEV, true);
	ll_allow(rs, "/tmp", R_TREE | LANDLOCK_ACCESS_FS_MAKE_SYM | LANDLOCK_ACCESS_FS_MAKE_FIFO |
	         LANDLOCK_ACCESS_FS_MAKE_SOCK | LANDLOCK_ACCESS_FS_EXECUTE);
	// the share (the shells' HOME): the descriptor checked by
	// MacboxSandboxInit, so a link there cannot widen this rule. No
	// symbolic links, FIFOs or sockets in the share (red-team E1): Mac code
	// can drive a shell itself (.LinuxPTY), and a link it leaves in the
	// share, such as ~/Mac/notes.txt -> ../.profile, would redirect the
	// user's own later writes there (outside any box) to anywhere the user
	// can write. The shells keep those rights in their private /tmp.
	const char *home, *user;
	SandboxShellEnv(&home, &user);
	ll_allow_fd(rs, share_fd, home, R_TREE | LANDLOCK_ACCESS_FS_EXECUTE);
	int n = rs.rules;
	if (!ll_enforce(rs, "shells")) {
		log_msg("terminal helper: Landlock failed; the Linux Terminal is off");
		_exit(1);
	}
	log_msg("landlock: Linux Terminal shells confined (%d rules: system files read-only, writes only in %s and /tmp)",
	        n, home);
	if (share_fd >= 0) { close(share_fd); share_fd = -1; }
	if (state_fd >= 0) { close(state_fd); state_fd = -1; }
}

// Scope only (no file rules): the Mac's init, so that the processes of a box
// can signal each other only downwards and never anything outside the box
static void landlock_scope_only(void)
{
	ll_ruleset rs;
	if (ll_create(rs, false, false))
		ll_enforce(rs, "init");
}


/*
 *  seccomp-bpf
 */

struct sc_cond { int arg; uint32 mask, value; };
struct sc_rule {
	int nr;
	vector<vector<sc_cond> > alts;	// allowed if any alternative holds (all of its conditions); none = always
	uint32 action;			// 0 = allow (or the conditional checks)
};

// Big-endian: the low word of a 64-bit field is at +4. On m68k (6.18)
// syscall_get_arguments() stores the system call number in args[0] and the
// arguments d1-d5 in args[1..5]; arg_shift (detect_arg_shift) is 1 there and
// 0 on a kernel that fills args[] like every other architecture.
static int arg_shift = 1;
#define SC_ARG_LO(i) (offsetof(struct seccomp_data, args) + 8 * ((i) + arg_shift) + 4)
#define SC_IP_LO (offsetof(struct seccomp_data, instruction_pointer) + 4)

struct bpf_prog_builder {
	vector<sock_filter> f;
	size_t add(uint16 code, uint32 k, uint8 jt = 0, uint8 jf = 0) {
		sock_filter s; s.code = code; s.k = k; s.jt = jt; s.jf = jf;
		f.push_back(s);
		return f.size() - 1;
	}
	void patch_ja(size_t at, size_t target) { f[at].k = target - (at + 1); }
};

static uint32 deny_action, mac_deny_action;

// Binary search over the sorted rule numbers; leaves jump to per-rule blocks
static void gen_tree(bpf_prog_builder &b, const vector<sc_rule> &rules, size_t lo, size_t hi,
                     vector<std::pair<size_t, size_t> > &fix)
{
	if (hi - lo <= 4) {
		for (size_t i = lo; i < hi; i++) {
			b.add(BPF_JMP | BPF_JEQ | BPF_K, rules[i].nr, 0, 1);
			fix.push_back(std::make_pair(b.add(BPF_JMP | BPF_JA, 0), i));
		}
		b.add(BPF_RET | BPF_K, deny_action);
		return;
	}
	size_t mid = (lo + hi) / 2;
	b.add(BPF_JMP | BPF_JGE | BPF_K, rules[mid].nr, 0, 1);
	size_t ja = b.add(BPF_JMP | BPF_JA, 0);
	gen_tree(b, rules, lo, mid, fix);
	b.patch_ja(ja, b.f.size());
	gen_tree(b, rules, mid, hi, fix);
}

static vector<sock_filter> build_filter(vector<sc_rule> rules, uint32 mac_end)
{
	std::sort(rules.begin(), rules.end(), [](const sc_rule &a, const sc_rule &b) { return a.nr < b.nr; });
	bpf_prog_builder b;
	b.add(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch));
	b.add(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_M68K, 1, 0);
	b.add(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
	if (mac_end) {
		// A system call from Mac RAM/ROM: Mac code's own TRAP #0 (the kernel
		// personality turns those into Mac exceptions; this covers the
		// SIGILL path)
		b.add(BPF_LD | BPF_W | BPF_ABS, SC_IP_LO);
		b.add(BPF_JMP | BPF_JGE | BPF_K, mac_end, 1, 0);
		b.add(BPF_RET | BPF_K, mac_deny_action);
	}
	b.add(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
	vector<std::pair<size_t, size_t> > fix;
	gen_tree(b, rules, 0, rules.size(), fix);
	// per-rule blocks
	vector<size_t> block(rules.size());
	for (size_t i = 0; i < rules.size(); i++) {
		block[i] = b.f.size();
		const sc_rule &r = rules[i];
		if (r.action) { b.add(BPF_RET | BPF_K, r.action); continue; }
		if (r.alts.empty()) { b.add(BPF_RET | BPF_K, SECCOMP_RET_ALLOW); continue; }
		for (size_t a = 0; a < r.alts.size(); a++) {
			vector<size_t> fails;
			for (size_t c = 0; c < r.alts[a].size(); c++) {
				const sc_cond &cd = r.alts[a][c];
				b.add(BPF_LD | BPF_W | BPF_ABS, SC_ARG_LO(cd.arg));
				if (cd.mask != 0xffffffff) b.add(BPF_ALU | BPF_AND | BPF_K, cd.mask);
				fails.push_back(b.add(BPF_JMP | BPF_JEQ | BPF_K, cd.value, 0, 0));
			}
			b.add(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
			for (size_t k = 0; k < fails.size(); k++) b.f[fails[k]].jf = b.f.size() - (fails[k] + 1);
		}
		b.add(BPF_RET | BPF_K, deny_action);
	}
	for (size_t i = 0; i < fix.size(); i++) b.patch_ja(fix[i].first, block[fix[i].second]);
	return b.f;
}

static bool install_filter(const vector<sock_filter> &prog, unsigned flags)
{
	struct sock_fprog fp;
	fp.len = prog.size();
	fp.filter = const_cast<sock_filter *>(prog.data());
	return syscall(__NR_seccomp, SECCOMP_SET_MODE_FILTER, flags, &fp) == 0;
}

// Where does seccomp see the first system-call argument? A forked child
// installs a filter that fails getppid() with errno = low 12 bits of
// args[0] and calls it with d1 = 7: errno 7 means args[0] is the first
// argument, errno 64 (__NR_getppid) means args[0] is the number.
static int detect_arg_shift(void)
{
	fflush(stdout);
	pid_t p = fork();
	if (p == 0) {
		close_mac_only_fd();
		bpf_prog_builder b;
		b.add(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
		b.add(BPF_JMP | BPF_JEQ | BPF_K, __NR_getppid, 1, 0);
		b.add(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
		b.add(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, args) + 4);
		b.add(BPF_ALU | BPF_AND | BPF_K, 0xfff);
		b.add(BPF_ALU | BPF_OR | BPF_K, SECCOMP_RET_ERRNO);
		b.add(BPF_RET | BPF_A, 0);
		struct sock_fprog fp = { (unsigned short)b.f.size(), b.f.data() };
		if (syscall(__NR_seccomp, SECCOMP_SET_MODE_FILTER, 0, &fp) != 0) _exit(100);
		long r = syscall(__NR_getppid, 7, 7, 7);
		_exit(r < 0 ? (errno & 0x7f) : 101);
	}
	int st = 0;
	if (p < 0 || waitpid(p, &st, 0) != p || !WIFEXITED(st)) return -1;
	int code = WEXITSTATUS(st);
	return code == 7 ? 0 : code == __NR_getppid ? 1 : -1;
}

static vector<sc_cond> C(int arg, uint32 value, uint32 mask = 0xffffffff)
{
	vector<sc_cond> v;
	sc_cond c = { arg, mask, value };
	v.push_back(c);
	return v;
}
static vector<sc_cond> C2(int a1, uint32 v1, int a2, uint32 v2)
{
	vector<sc_cond> v = C(a1, v1);
	sc_cond c = { a2, 0xffffffff, v2 };
	v.push_back(c);
	return v;
}

static sc_rule R(int nr) { sc_rule r; r.nr = nr; r.action = 0; return r; }

// glibc 2.41 on m68k makes socket() a socketcall(SYS_SOCKET, args), with the
// family in memory where a filter cannot check it. macbox's own socket()
// (slirp) uses the direct system call instead (glibc's is a weak alias), so
// the filter can allow socket() for AF_INET only and refuse SYS_SOCKET.
extern "C" int socket(int domain, int type, int protocol) __THROW
{
	return syscall(__NR_socket, domain, type, protocol);
}

// What a running macbox needs (derived from runs with "seccomp" logging
// every refused call; docs/sandbox.md)
static vector<sc_rule> macbox_rules(void)
{
	static const int plain[] = {
		// (alarm: MacboxQuit's 10 s limit)
		__NR_restart_syscall, __NR_exit, __NR_exit_group, __NR_alarm, __NR_read, __NR_write, __NR_readv, __NR_writev,
		__NR_pread64, __NR_pwrite64, __NR_open, __NR_openat, __NR_close, __NR_lseek, __NR__llseek,
		__NR_dup, __NR_dup2, __NR_dup3, __NR_fcntl, __NR_fcntl64, __NR_pipe2,
		__NR_stat, __NR_lstat, __NR_fstat, __NR_stat64, __NR_lstat64, __NR_fstat64, __NR_fstatat64, __NR_statx,
		__NR_statfs, __NR_fstatfs, __NR_statfs64, __NR_fstatfs64, __NR_access, __NR_faccessat, __NR_faccessat2,
		__NR_getdents, __NR_getdents64, __NR_getcwd, __NR_chdir, __NR_fchdir, __NR_readlink, __NR_readlinkat,
		__NR_mkdir, __NR_mkdirat, __NR_rmdir, __NR_unlink, __NR_unlinkat, __NR_rename, __NR_renameat, __NR_renameat2,
		__NR_truncate, __NR_ftruncate, __NR_truncate64, __NR_ftruncate64, __NR_fsync, __NR_fdatasync,
		__NR_flock, __NR_fchmod,	// snapshots: the origin's delta after a snapshot
		__NR_utime, __NR_utimes, __NR_utimensat, __NR_utimensat_time64,
		__NR_brk, __NR_mmap, __NR_mmap2, __NR_munmap, __NR_mprotect, __NR_mremap, __NR_madvise,
		__NR_cacheflush, __NR_get_thread_area, __NR_set_thread_area, __NR_atomic_cmpxchg_32, __NR_atomic_barrier,
		__NR_sigreturn, __NR_rt_sigreturn, __NR_rt_sigaction, __NR_rt_sigprocmask, __NR_sigprocmask,
		__NR_rt_sigpending, __NR_rt_sigtimedwait, __NR_rt_sigtimedwait_time64, __NR_rt_sigsuspend, __NR_sigaltstack,
		__NR_getpid, __NR_getppid, __NR_gettid, __NR_getsid, __NR_kill, __NR_tkill, __NR_tgkill,
		__NR_getuid32, __NR_getgid32, __NR_geteuid32, __NR_getegid32, __NR_getgroups32,
		__NR_getresuid32, __NR_getresgid32, __NR_getuid, __NR_getgid, __NR_geteuid, __NR_getegid,
		__NR_getresuid, __NR_getresgid,
		__NR_futex, __NR_futex_time64, __NR_set_robust_list, __NR_set_tid_address, __NR_rseq,
		__NR_sched_yield, __NR_sched_getaffinity, __NR_nanosleep, __NR_clock_nanosleep, __NR_clock_nanosleep_time64,
		__NR_clock_gettime, __NR_clock_gettime64, __NR_clock_getres, __NR_clock_getres_time64,
		__NR_gettimeofday, __NR_time, __NR_times, __NR_getrusage, __NR_sysinfo, __NR_uname, __NR_getrandom,
		__NR_ugetrlimit, __NR_getpriority,
		__NR_select, __NR__newselect, __NR_pselect6, __NR_pselect6_time64, __NR_poll, __NR_ppoll, __NR_ppoll_time64,
		__NR_connect, __NR_bind, __NR_getsockopt, __NR_setsockopt, __NR_getsockname,
		__NR_getpeername, __NR_sendto, __NR_sendmsg, __NR_recvfrom, __NR_recvmsg, __NR_shutdown,
		__NR_close_range,
	};
	vector<sc_rule> r;
	for (size_t i = 0; i < sizeof plain / sizeof plain[0]; i++) r.push_back(R(plain[i]));
	sc_rule x;
	// Only Internet sockets (slirp); no raw/packet/netlink/Unix sockets
	x = R(__NR_socket);
	x.alts.push_back(C(0, AF_INET));
	r.push_back(x);
	// Socket pairs only connected ones (stream, seqpacket): a datagram
	// pair could sendto() any pathname datagram socket (/dev/log, ...)
	// without socket(AF_UNIX). macbox's own pairs (Ethernet, the Terminal
	// helper) are made before the lock-down and are seqpacket too.
	x = R(__NR_socketpair);
	{
		vector<sc_cond> c = C(0, AF_UNIX);
		sc_cond t = { 1, 0xf, SOCK_STREAM };
		c.push_back(t);
		x.alts.push_back(c);
		c[1].value = SOCK_SEQPACKET;
		x.alts.push_back(c);
	}
	r.push_back(x);
	// Threads only, no new processes and no namespace flags (those also
	// need capabilities macbox no longer has, and USER_NS is off)
	x = R(__NR_clone);
	x.alts.push_back(C(0, CLONE_THREAD | CLONE_VM | CLONE_SIGHAND,
	                   CLONE_THREAD | CLONE_VM | CLONE_SIGHAND | CLONE_NS_BITS));
	r.push_back(x);
	// The Remote Toolbox's listening socket (made before the lock-down;
	// listen() itself stays refused): accept on that descriptor only
	if (RtbListenFd() >= 0) {
		x = R(__NR_accept4);
		x.alts.push_back(C(0, (uint32)RtbListenFd()));
		r.push_back(x);
	}
	// clone3's flags are in memory: make glibc fall back to clone
	x = R(__NR_clone3);
	x.action = SECCOMP_RET_ERRNO | ENOSYS;
	r.push_back(x);
	// Read limits only
	x = R(__NR_prlimit64);
	x.alts.push_back(C(2, 0));
	r.push_back(x);
	// prctl: thread names; the personality only to read it
	x = R(__NR_prctl);
	x.alts.push_back(C(0, PR_SET_NAME));
	x.alts.push_back(C(0, PR_GET_NAME));
	x.alts.push_back(C(0, PR_GET_DUMPABLE));
	x.alts.push_back(C2(0, PR_M68K_MACOS, 1, PR_M68K_MACOS_GET));
	r.push_back(x);
	// ioctl: what the frame buffer, console, input, disks, sockets and the
	// Linux Terminal's pty masters use; nothing else (TIOCSTI, ...)
	static const uint32 ioctls[] = {
		FBIOPUTCMAP, FBIOGET_VSCREENINFO, FBIOGET_FSCREENINFO, KDSETMODE, EVIOCGRAB,
		TIOCSWINSZ, TIOCGWINSZ, TIOCSIG, FIONREAD, FIONBIO, TCGETS,
		BLKGETSIZE, BLKGETSIZE64, BLKSSZGET, FDFLUSH, FDEJECT, FDGETDRVSTAT, CDROMEJECT,
		CDROM_GET_CAPABILITY, CDROM_MEDIA_CHANGED, CDROM_DRIVE_STATUS, CDROM_LOCKDOOR,
	};
	x = R(__NR_ioctl);
	for (size_t i = 0; i < sizeof ioctls / sizeof ioctls[0]; i++) x.alts.push_back(C(1, ioctls[i]));
	// SG_IO on the SCSI devices given to the Mac, by descriptor
	// (scsi_macbox.cpp; docs/scsi-passthrough.md)
	int scsi_fds[8];
	for (int i = 0, n = MacboxScsiFds(scsi_fds, 8); i < n; i++) x.alts.push_back(C2(0, scsi_fds[i], 1, SG_IO));
	r.push_back(x);
	// socketcall multiplexer: glibc 2.41 on m68k still sends socket(),
	// send() and recv() through it (found by NetTest). Calls on existing
	// sockets only: never SYS_SOCKET (its family is in memory, where the
	// filter cannot check it; macbox's socket() above makes the direct,
	// checked call), socketpair (its type is in memory too), accept or listen
	x = R(__NR_socketcall);
	static const int calls[] = { 2 /*bind*/, 3 /*connect*/, 6 /*getsockname*/, 7 /*getpeername*/,
	                             9 /*send*/, 10 /*recv*/, 11 /*sendto*/, 12 /*recvfrom*/, 13 /*shutdown*/,
	                             14 /*setsockopt*/, 15 /*getsockopt*/, 16 /*sendmsg*/, 17 /*recvmsg*/ };
	for (size_t i = 0; i < sizeof calls / sizeof calls[0]; i++) x.alts.push_back(C(0, calls[i]));
	r.push_back(x);
	return r;
}

// Shells: a denylist of kernel attack surface nobody at a shell prompt needs
static vector<sock_filter> shell_filter(void)
{
	static const int deny[] = {
		__NR_ptrace, __NR_process_vm_readv, __NR_process_vm_writev, __NR_perf_event_open, __NR_bpf,
		__NR_userfaultfd, __NR_io_uring_setup, __NR_io_uring_enter, __NR_io_uring_register,
		__NR_keyctl, __NR_add_key, __NR_request_key, __NR_kexec_load, __NR_open_by_handle_at,
		__NR_name_to_handle_at, __NR_kcmp, __NR_pidfd_getfd, __NR_syslog, __NR_acct, __NR_mount,
		__NR_umount, __NR_umount2, __NR_pivot_root, __NR_chroot, __NR_swapon, __NR_swapoff, __NR_reboot,
		__NR_init_module, __NR_finit_module, __NR_delete_module, __NR_unshare, __NR_setns,
		__NR_fsopen, __NR_fsmount, __NR_fspick, __NR_open_tree, __NR_move_mount, __NR_mount_setattr,
		__NR_landlock_create_ruleset, __NR_personality,
		// (review: more kernel surface no shell needs)
		__NR_memfd_create, __NR_vmsplice, __NR_quotactl,
#ifdef __NR_pidfd_open
		__NR_pidfd_open, __NR_pidfd_send_signal,
#endif
#ifdef __NR_process_madvise
		__NR_process_madvise,
#endif
#ifdef __NR_process_mrelease
		__NR_process_mrelease,
#endif
#ifdef __NR_quotactl_fd
		__NR_quotactl_fd,
#endif
#ifdef __NR_fanotify_init
		__NR_fanotify_init,
#endif
#ifdef __NR_open_tree_attr
		__NR_open_tree_attr,
#endif
	};
	bpf_prog_builder b;
	b.add(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch));
	b.add(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_M68K, 1, 0);
	b.add(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
	b.add(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
	for (size_t i = 0; i < sizeof deny / sizeof deny[0]; i++) {
		b.add(BPF_JMP | BPF_JEQ | BPF_K, deny[i], 0, 1);
		b.add(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
	}
	// clone3: its flags are in memory; ENOSYS makes libc use clone
	b.add(BPF_JMP | BPF_JEQ | BPF_K, __NR_clone3, 0, 1);
	b.add(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS);
	// clone with namespace flags: no
	b.add(BPF_JMP | BPF_JEQ | BPF_K, __NR_clone, 0, 5);
	b.add(BPF_LD | BPF_W | BPF_ABS, SC_ARG_LO(0));
	b.add(BPF_ALU | BPF_AND | BPF_K, CLONE_NS_BITS);
	b.add(BPF_JMP | BPF_JEQ | BPF_K, 0, 0, 1);
	b.add(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
	b.add(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
	// prctl(PR_M68K_MACOS): the Mac personality is macbox's, not the shells'
	b.add(BPF_JMP | BPF_JEQ | BPF_K, __NR_prctl, 0, 3);
	b.add(BPF_LD | BPF_W | BPF_ABS, SC_ARG_LO(0));
	b.add(BPF_JMP | BPF_JEQ | BPF_K, PR_M68K_MACOS, 0, 5);	// other prctl: allow
	b.add(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
	// ioctl(TIOCSTI): no typing into other terminals
	b.add(BPF_JMP | BPF_JEQ | BPF_K, __NR_ioctl, 0, 3);
	b.add(BPF_LD | BPF_W | BPF_ABS, SC_ARG_LO(1));
	b.add(BPF_JMP | BPF_JEQ | BPF_K, TIOCSTI, 0, 1);
	b.add(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM);
	b.add(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
	return b.f;
}

// SIGSYS: a refused call. Log (async-signal-safe), return -ENOSYS.
static volatile int sigsys_count;
static void sigsys_handler(int sig, siginfo_t *si, void *ctx)
{
	ucontext_t *uc = (ucontext_t *)ctx;
	int n = __sync_add_and_fetch(&sigsys_count, 1);
	if (n <= 64 || (n & (n - 1)) == 0) {
		char buf[160];
		int len = snprintf(buf, sizeof buf, "macbox: sandbox: seccomp refused system call %d%s (pc %08lx, d1 %08lx d2 %08lx) [%d]\n",
		                   si->si_syscall, si->si_errno == 1 ? " FROM MAC CODE" : "",
		                   (unsigned long)si->si_call_addr, (unsigned long)uc->uc_mcontext.gregs[1],
		                   (unsigned long)uc->uc_mcontext.gregs[2], n);
		write(1, buf, len);
	}
	uc->uc_mcontext.gregs[0] = -ENOSYS;	// d0
}


/*
 *  Linux Terminal helper process
 */

enum { REQ_OPEN = 1, REQ_SIGNAL = 2 };
struct pty_msg {
	int32 type;
	int32 a, b, c;		// OPEN: rows, cols; SIGNAL: pid, sig, how
	int32 result;		// OPEN reply: pid or -errno
	char slave[32];
};

static bool send_with_fd(int sock, const pty_msg &m, int fd)
{
	struct iovec iov = { (void *)&m, sizeof m };
	struct msghdr mh;
	memset(&mh, 0, sizeof mh);
	mh.msg_iov = &iov;
	mh.msg_iovlen = 1;
	char cbuf[CMSG_SPACE(sizeof(int))];
	if (fd >= 0) {
		memset(cbuf, 0, sizeof cbuf);
		mh.msg_control = cbuf;
		mh.msg_controllen = sizeof cbuf;
		struct cmsghdr *c = CMSG_FIRSTHDR(&mh);
		c->cmsg_level = SOL_SOCKET;
		c->cmsg_type = SCM_RIGHTS;
		c->cmsg_len = CMSG_LEN(sizeof(int));
		memcpy(CMSG_DATA(c), &fd, sizeof(int));
	}
	ssize_t r;
	while ((r = sendmsg(sock, &mh, MSG_NOSIGNAL)) < 0 && errno == EINTR) ;
	return r == (ssize_t)sizeof m;
}

static ssize_t recv_with_fd(int sock, pty_msg &m, int *fd)
{
	struct iovec iov = { &m, sizeof m };
	struct msghdr mh;
	memset(&mh, 0, sizeof mh);
	mh.msg_iov = &iov;
	mh.msg_iovlen = 1;
	char cbuf[CMSG_SPACE(sizeof(int))];
	mh.msg_control = cbuf;
	mh.msg_controllen = sizeof cbuf;
	ssize_t r;
	while ((r = recvmsg(sock, &mh, MSG_CMSG_CLOEXEC)) < 0 && errno == EINTR) ;
	if (fd) {
		*fd = -1;
		for (struct cmsghdr *c = CMSG_FIRSTHDR(&mh); c; c = CMSG_NXTHDR(&mh, c))
			if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS)
				memcpy(fd, CMSG_DATA(c), sizeof(int));
	}
	return r;
}

// Signal every process in session sid; returns how many there were
static int helper_signal_session(pid_t sid, int sig)
{
	DIR *d = opendir("/proc");
	if (!d) { kill(-sid, sig); return 1; }
	struct dirent *de;
	int n = 0;
	while ((de = readdir(d)) != NULL) {
		pid_t p = atoi(de->d_name);
		if (p > 1 && getsid(p) == sid) { kill(p, sig); n++; }
	}
	closedir(d);
	return n;
}

static void sigchld_noop(int) {}

/*
 *  The confirmation before the first shell (helper process)
 *
 *  Mac code can open .LinuxPTY itself, without anybody choosing Linux
 *  Terminal, and then drive a shell: with the Terminal on, a Mac program
 *  has the shells' whole domain (docs/sandbox.md, "Threat model"). So the
 *  first shell of each session needs a yes from the person at the machine:
 *  the helper (a separate process Mac code cannot write into) draws a box
 *  straight into the frame buffer and reads the keyboard itself, through
 *  descriptors it opened while still root. macbox gives up its exclusive
 *  hold (EVIOCGRAB) on the input devices for the question; the helper then
 *  takes it, so neither the Mac nor the Linux console sees the answer. If
 *  macbox (Mac code) keeps its hold, the helper cannot read the keyboard
 *  and the answer is no. Mac code cannot type: it cannot write to an input
 *  device (Landlock gives macbox read only, no uinput) and TIOCSTI is
 *  refused.
 */

#include "../../desktop/src/font_data.h"	// "Desk Sans", the native desktop's bitmap font

static int ask_fb = -1;			// opened while root, close-on-exec
static vector<int> ask_in;		// keyboards
static int ask_state;			// 0 not asked yet, 1 allowed, -1 refused for this session
static bool ask_recoloured;		// the Mac changed the question's colours (ask_user)

static void ask_open_devices(void)
{
	const char *fb = PrefsFindString("fbdevicefile");
	if (!fb || !*fb) fb = "/dev/fb0";
	ask_fb = open(fb, O_RDWR | O_CLOEXEC);
	if (DIR *d = opendir("/dev/input")) {
		while (struct dirent *de = readdir(d)) {
			if (strncmp(de->d_name, "event", 5) != 0) continue;
			string path = string("/dev/input/") + de->d_name;
			int fd = open(path.c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC);
			if (fd < 0) continue;
			unsigned long keys[(KEY_MAX + 8 * sizeof(long)) / (8 * sizeof(long))];
			memset(keys, 0, sizeof keys);
			ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keys), keys);
			const int bits = 8 * sizeof(long);
			if ((keys[KEY_ENTER / bits] >> (KEY_ENTER % bits)) & 1) ask_in.push_back(fd);
			else close(fd);
		}
		closedir(d);
	}
}

static void ask_close_devices(void)
{
	if (ask_fb >= 0) close(ask_fb);
	ask_fb = -1;
	for (size_t i = 0; i < ask_in.size(); i++) close(ask_in[i]);
	ask_in.clear();
}

struct ask_screen {
	uint8 *base;			// first pixel
	uint8 *map;
	size_t maplen;
	int w, h, bpp, stride;
	uint32 white, black;
};

static void ask_pixel(ask_screen &s, int x, int y, bool black)
{
	if (x < 0 || y < 0 || x >= s.w || y >= s.h) return;
	uint8 *row = s.base + (size_t)y * s.stride;
	uint32 v = black ? s.black : s.white;
	switch (s.bpp) {
		case 1: case 2: case 4: {
			int ppb = 8 / s.bpp, sh = 8 - s.bpp * (x % ppb + 1);
			uint8 m = (uint8)(((1 << s.bpp) - 1) << sh);
			row[x / ppb] = (uint8)((row[x / ppb] & ~m) | ((v << sh) & m));
			break;
		}
		case 8: row[x] = (uint8)v; break;
		case 15: case 16: ((uint16 *)row)[x] = (uint16)v; break;
		case 24: row[x * 3] = v >> 16; row[x * 3 + 1] = v >> 8; row[x * 3 + 2] = v; break;
		default: ((uint32 *)row)[x] = v; break;
	}
}

static int ask_text_width(const char *t, int scale)
{
	int w = 0;
	for (; *t; t++) {
		int c = (unsigned char)*t;
		if (c < FONT_FIRST || c > FONT_LAST) c = '?';
		w += (font_glyphs[c - FONT_FIRST][0] + 1) * scale;
	}
	return w;
}

static void ask_text(ask_screen &s, int x, int y, const char *t, int scale)
{
	for (; *t; t++) {
		int c = (unsigned char)*t;
		if (c < FONT_FIRST || c > FONT_LAST) c = '?';
		const unsigned char *g = font_glyphs[c - FONT_FIRST];
		for (int r = 0; r < FONT_ROWS; r++)
			for (int col = 0; col < g[0]; col++)
				if (g[1 + r] & (0x80 >> col))
					for (int dy = 0; dy < scale; dy++)
						for (int dx = 0; dx < scale; dx++)
							ask_pixel(s, x + col * scale + dx, y + r * scale + dy, true);
		x += (g[0] + 1) * scale;
	}
}

static const char *ask_lines[] = {
	"Allow this Mac to open a Linux shell?",
	"",
	"A Mac program (Linux Terminal, or any other) asks for a",
	"Linux shell. The shell can run Linux programs and use the",
	"network as you, and write your ~/Mac folder.",
	"",
	"Return = allow (until the Mac quits)     Esc = deny",
	"(This question comes from Linux, not from the Mac.)",
};
#define ASK_LINES (int)(sizeof ask_lines / sizeof ask_lines[0])

struct ask_box { int x0, y0, x1, y1, scale; };

static void ask_draw(ask_screen &s, const ask_box &b)
{
	for (int y = b.y0; y < b.y1; y++)
		for (int x = b.x0; x < b.x1; x++) {
			// a Mac alert's frame: black edge, white gap, thick black line
			int e = std::min(std::min(x - b.x0, b.x1 - 1 - x), std::min(y - b.y0, b.y1 - 1 - y));
			bool black = e == 0 || (e >= 3 * b.scale && e < 6 * b.scale);
			ask_pixel(s, x, y, black);
		}
	int lh = (FONT_ROWS + 3) * b.scale, y = b.y0 + 14 * b.scale;
	for (int i = 0; i < ASK_LINES; i++, y += lh)
		ask_text(s, b.x0 + 16 * b.scale, y, ask_lines[i], b.scale);
}

/*
 *  The box's colours. With a palette (8 bits and fewer: PSEUDOCOLOR; or
 *  DIRECTCOLOR, whose colour map is a per-channel ramp) the box's "white"
 *  and "black" are only entries of a colour map that macbox loads with
 *  FBIOPUTCMAP, and Mac code can call that ioctl itself: it could make both
 *  entries the same colour (an empty box around its own fake text) or
 *  recolour the box while the person reads it (sandbox review 3). So the
 *  helper loads those entries itself for the question, checks every 50 ms
 *  that they are unchanged and puts the Mac's own values back afterwards.
 *  The Mac is stopped while Linux asks (its emulator thread waits in
 *  SandboxPtyOpen), so no change is the Mac's normal work: any change means
 *  the answer is no. A frame buffer without a palette driver (macfb's
 *  STATIC_PSEUDOCOLOR, docs/cards.md) cannot be changed by anybody.
 */
struct ask_pin { unsigned idx; int chan; uint16 val; uint16 saved; };	// chan 0 r, 1 g, 2 b

static bool ask_cmap_get(int fd, unsigned idx, uint16 rgb[3])
{
	struct fb_cmap c;
	memset(&c, 0, sizeof c);
	c.start = idx; c.len = 1;
	c.red = &rgb[0]; c.green = &rgb[1]; c.blue = &rgb[2];
	return ioctl(fd, FBIOGETCMAP, &c) == 0;
}

static bool ask_cmap_put(int fd, unsigned idx, uint16 rgb[3])
{
	struct fb_cmap c;
	memset(&c, 0, sizeof c);
	c.start = idx; c.len = 1;
	c.red = &rgb[0]; c.green = &rgb[1]; c.blue = &rgb[2];
	return ioctl(fd, FBIOPUTCMAP, &c) == 0;
}

// Load (want = true) or put back (want = false) the pinned entries
static bool ask_pins_load(int fd, vector<ask_pin> &pins, bool want)
{
	bool ok = true;
	for (size_t i = 0; i < pins.size(); i++) {
		uint16 rgb[3];
		if (!ask_cmap_get(fd, pins[i].idx, rgb)) { ok = false; continue; }
		// every pin on this entry at once
		for (size_t k = 0; k < pins.size(); k++)
			if (pins[k].idx == pins[i].idx)
				rgb[pins[k].chan] = want ? pins[k].val : pins[k].saved;
		if (!ask_cmap_put(fd, pins[i].idx, rgb)) ok = false;
	}
	return ok;
}

// true if every pinned entry still holds the helper's colour
static bool ask_pins_hold(int fd, const vector<ask_pin> &pins)
{
	for (size_t i = 0; i < pins.size(); i++) {
		uint16 rgb[3];
		if (!ask_cmap_get(fd, pins[i].idx, rgb) || rgb[pins[i].chan] != pins[i].val)
			return false;
	}
	return true;
}

// The entries to pin for this screen (none: no colour map anybody can change)
static vector<ask_pin> ask_pins_for(const struct fb_var_screeninfo &var, const struct fb_fix_screeninfo &fix,
                                     unsigned white, unsigned black)
{
	vector<ask_pin> pins;
	if (fix.visual == FB_VISUAL_PSEUDOCOLOR) {
		for (int ch = 0; ch < 3; ch++) {
			ask_pin w = { white, ch, 0xffff, 0 }, b = { black, ch, 0, 0 };
			pins.push_back(w);
			pins.push_back(b);
		}
	} else if (fix.visual == FB_VISUAL_DIRECTCOLOR) {
		// each channel's value indexes that channel's ramp: white is the
		// top entry of each, black entry 0
		const struct fb_bitfield *f[3] = { &var.red, &var.green, &var.blue };
		for (int ch = 0; ch < 3; ch++) {
			if (f[ch]->length == 0 || f[ch]->length > 8) continue;
			ask_pin w = { (1u << f[ch]->length) - 1, ch, 0xffff, 0 }, b = { 0, ch, 0, 0 };
			pins.push_back(w);
			pins.push_back(b);
		}
	}
	for (size_t i = 0; i < pins.size(); i++) {
		uint16 rgb[3] = { 0, 0, 0 };
		ask_cmap_get(ask_fb, pins[i].idx, rgb);
		pins[i].saved = rgb[pins[i].chan];
	}
	return pins;
}

#define ASK_ARM_MS 1000			// keys before this (ms after the box appears) are ignored

// 1 = allow, -1 = deny, 0 = no answer (no screen or keyboard, timeout)
static int ask_user(void)
{
	if (ask_fb < 0 || ask_in.empty()) { log_msg("Linux Terminal: no screen or keyboard to ask on"); return 0; }
	struct fb_var_screeninfo var;
	struct fb_fix_screeninfo fix;
	if (ioctl(ask_fb, FBIOGET_VSCREENINFO, &var) < 0 || ioctl(ask_fb, FBIOGET_FSCREENINFO, &fix) < 0) return 0;
	ask_screen s;
	s.maplen = ((fix.smem_start & 4095) + fix.smem_len + 4095) & ~4095UL;
	s.map = (uint8 *)mmap(NULL, s.maplen, PROT_READ | PROT_WRITE, MAP_SHARED, ask_fb, 0);
	if (s.map == MAP_FAILED) { log_msg("Linux Terminal: cannot map the screen: %s", strerror(errno)); return 0; }
	s.base = s.map + (fix.smem_start & 4095);
	s.w = var.xres; s.h = var.yres; s.stride = fix.line_length;
	// 15 for 5-5-5; 32 for a 24 bpp screen with 4-byte pixels (fb_map.h)
	s.bpp = fb_draw_bpp(var.bits_per_pixel, var.green.length, fix.line_length, var.xres);
	if (fix.visual == FB_VISUAL_PSEUDOCOLOR || fix.visual == FB_VISUAL_STATIC_PSEUDOCOLOR ||
	    s.bpp <= 8) {
		s.white = 0;					// Mac colour tables: 0 is white,
		s.black = s.bpp >= 32 ? 255 : (1u << s.bpp) - 1;	// the last entry black
	} else {
		s.black = 0;
		s.white = (((1u << var.red.length) - 1) << var.red.offset) | (((1u << var.green.length) - 1) << var.green.offset) |
		          (((1u << var.blue.length) - 1) << var.blue.offset);
	}
	ask_box b;
	b.scale = s.w >= 1024 ? 2 : 1;
	int tw = 0;
	for (int i = 0; i < ASK_LINES; i++) tw = std::max(tw, ask_text_width(ask_lines[i], b.scale));
	int bw = tw + 32 * b.scale, bh = ASK_LINES * (FONT_ROWS + 3) * b.scale + 26 * b.scale;
	if (bw > s.w) bw = s.w;
	if (bh > s.h) bh = s.h;
	b.x0 = (s.w - bw) / 2; b.y0 = (s.h - bh) / 3; b.x1 = b.x0 + bw; b.y1 = b.y0 + bh;

	// the keyboard: macbox has let go of it (SandboxPtyOpen); if it has
	// not, the grab fails and there is no answer
	vector<int> held;
	for (int t = 0; t < 20 && held.empty(); t++) {
		for (size_t i = 0; i < ask_in.size(); i++)
			if (ioctl(ask_in[i], EVIOCGRAB, 1) == 0) held.push_back(ask_in[i]);
		if (held.empty()) usleep(100000);
	}
	if (held.empty()) {
		log_msg("Linux Terminal: macbox did not let go of the keyboard; not asking (no shell)");
		munmap(s.map, s.maplen);
		return 0;
	}
	struct input_event ev[16];
	for (size_t i = 0; i < held.size(); i++)		// keys typed before the question do not count
		while (read(held[i], ev, sizeof ev) > 0) ;

	// what is under the box, put back afterwards
	int bx0 = (int)((long)b.x0 * (s.bpp == 15 ? 16 : s.bpp) / 8), bx1 = (int)(((long)b.x1 * (s.bpp == 15 ? 16 : s.bpp) + 7) / 8);
	vector<uint8> under((size_t)(bx1 - bx0) * (b.y1 - b.y0));
	for (int y = b.y0; y < b.y1; y++)
		memcpy(&under[(size_t)(y - b.y0) * (bx1 - bx0)], s.base + (size_t)y * s.stride + bx0, bx1 - bx0);

	// the box's two colours, loaded by the helper (see ask_pins_for)
	vector<ask_pin> pins = ask_pins_for(var, fix, s.white, s.black);
	if (!pins.empty() && !ask_pins_load(ask_fb, pins, true)) {
		int e = errno;
		if (e == EINVAL)
			pins.clear();		// no palette driver: nobody can change the colours
		else {
			log_msg("Linux Terminal: cannot set the screen colours for the question: %s; not asking (no shell)", strerror(e));
			ask_pins_load(ask_fb, pins, false);
			for (size_t i = 0; i < held.size(); i++) ioctl(held[i], EVIOCGRAB, 0);
			munmap(s.map, s.maplen);
			return 0;
		}
	}

	log_msg("Linux Terminal: asking on the screen before the first shell (Return = allow, Esc = deny)");
	int answer = 0, key = 0;
	bool recoloured = false;
	struct timespec t0, now, t_shown;
	clock_gettime(CLOCK_MONOTONIC, &t0);
	t_shown = t0;
	vector<struct pollfd> pf(held.size());
	for (size_t i = 0; i < held.size(); i++) { pf[i].fd = held[i]; pf[i].events = POLLIN; }
	for (int round = 0;; round++) {
		// The colours every 50 ms: the Mac must not touch them while Linux
		// asks. If it does, they are loaded again and the answer is no.
		if (!pins.empty() && !ask_pins_hold(ask_fb, pins)) {
			ask_pins_load(ask_fb, pins, true);
			if (!recoloured)
				log_msg("Linux Terminal: the Mac changed the screen colours while Linux was asking; the answer is no");
			recoloured = true;
		}
		if (round % 20 == 0)
			ask_draw(s, b);		// again every second: Mac code may draw over it
		clock_gettime(CLOCK_MONOTONIC, &now);
		long ms = (now.tv_sec - t0.tv_sec) * 1000 + (now.tv_nsec - t0.tv_nsec) / 1000000;
		long shown = (now.tv_sec - t_shown.tv_sec) * 1000 + (now.tv_nsec - t_shown.tv_nsec) / 1000000;
		// Esc ends the question at once. Return counts only once it is
		// let go again while the box is still up; held for more than 3 s,
		// it is no answer (sandbox review 3: a program that has the
		// person pressing Return over and over must not get a yes)
		if (answer < 0) break;
		if (answer > 0 && key == 0) break;
		if (answer > 0 && ms > 3000) { log_msg("Linux Terminal: Return held down; no answer, no shell"); answer = 0; break; }
		if (!answer && ms > 120000) { log_msg("Linux Terminal: no answer in 2 minutes; no shell"); break; }
		if (poll(pf.data(), pf.size(), 50) <= 0) continue;
		for (size_t i = 0; i < held.size(); i++) {
			ssize_t n;
			while ((n = read(held[i], ev, sizeof ev)) > 0)
				for (int j = 0; j < (int)(n / (ssize_t)sizeof ev[0]); j++) {
					if (ev[j].type != EV_KEY) continue;
					int c = ev[j].code;
					// keys in the box's first second do not count (armed after
					// ASK_ARM_MS), nor the release of a key pressed before
					if (shown < ASK_ARM_MS) continue;
					if (!answer && ev[j].value == 1) {
						if (c == KEY_ENTER || c == KEY_KPENTER) { answer = 1; key = c; t0 = now; }
						else if (c == KEY_ESC) { answer = -1; key = c; t0 = now; }
					} else if (answer && c == key && ev[j].value == 0)
						key = 0;
				}
		}
	}
	for (int y = b.y0; y < b.y1; y++)
		memcpy(s.base + (size_t)y * s.stride + bx0, &under[(size_t)(y - b.y0) * (bx1 - bx0)], bx1 - bx0);
	if (!pins.empty())
		ask_pins_load(ask_fb, pins, false);	// the Mac's own colours back
	for (size_t i = 0; i < held.size(); i++) ioctl(held[i], EVIOCGRAB, 0);
	munmap(s.map, s.maplen);
	// Mac code recoloured the question: whatever key was pressed, it was not
	// an answer to a question the person could read. No shells until the
	// Mac quits, as after Esc.
	ask_recoloured = recoloured;
	if (recoloured)
		return -1;
	return answer;
}

// The shells' own view of /run (a mount namespace of the helper, made
// while root): an empty read-only tmpfs with only this Mac's own Remote
// Toolbox folder bound in. Landlock (ABI 7) does not cover connect() to a
// pathname socket, so without this a shell (which Mac code can drive)
// could talk to another Mac's Remote Toolbox (its clipboard, dialogs:
// red-team E2) or to the desktop's socket (/run/desk).
static bool helper_private_run(void)
{
	string sock = RtbSocketPath();
	string own = sock.substr(0, sock.rfind('/') == string::npos ? 0 : sock.rfind('/'));
	if (own.compare(0, 5, "/run/") != 0) own = "";	// (MACBOX_TOOLBOX elsewhere: not reachable)
	if (unshare(CLONE_NEWNS) < 0) { log_msg("terminal helper: mount namespace: %s", strerror(errno)); return false; }
	// (opened in the new namespace: a bind mount's source must be in it)
	int ofd = own.empty() ? -1 : open_nolinks(own.c_str(), O_PATH | O_DIRECTORY);
	if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) < 0 ||
	    mount("run", "/run", "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, "size=16k,mode=755") < 0) {
		log_msg("terminal helper: a private /run: %s", strerror(errno));
		return false;
	}
	if (ofd >= 0) {
		for (size_t at = 5; at <= own.size(); at++)
			if (at == own.size() || own[at] == '/') mkdir(own.substr(0, at).c_str(), 0755);
		char src[48];
		snprintf(src, sizeof src, "/proc/self/fd/%d", ofd);
		if (mount(src, own.c_str(), NULL, MS_BIND, NULL) < 0)
			log_msg("terminal helper: binding %s: %s (no Remote Toolbox in the shells)", own.c_str(), strerror(errno));
		else
			shell_toolbox = sock;
		close(ofd);
	}
	if (mount("run", "/run", "tmpfs", MS_REMOUNT | MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC, "size=16k,mode=755") < 0) {
		log_msg("terminal helper: /run read-only: %s", strerror(errno));
		return false;
	}
	return true;
}

static void __attribute__((noreturn)) helper_main(int req, int evt)
{
	// The shells' world: the user, no way back, own Landlock domain,
	// smaller limits, a denylist filter. Inherited across exec. First,
	// while root: the screen and keyboards for the confirmation, and a
	// /run without other Macs' sockets.
	in_helper = true;
	if (shared_fd_for_rtb >= 0) { close(shared_fd_for_rtb); shared_fd_for_rtb = -1; }
	close_mac_only_fd();
	if (confirm_wanted) ask_open_devices();
	if (geteuid() == 0 && !helper_private_run()) {
		log_msg("terminal helper: the Linux Terminal is off");
		_exit(1);
	}
	if (!become_user()) { log_msg("terminal helper: cannot become the user: %s", strerror(errno)); _exit(1); }
	if (want_landlock) landlock_shells();
	if (want_rlimits) {
		struct rlimit rl;
		if (lim_shellas) { rl.rlim_cur = rl.rlim_max = (rlim_t)lim_shellas << 20; setrlimit(RLIMIT_AS, &rl); }
		if (lim_nofile) { rl.rlim_cur = rl.rlim_max = lim_nofile; setrlimit(RLIMIT_NOFILE, &rl); }
		if (lim_nproc) { rl.rlim_cur = rl.rlim_max = lim_nproc; setrlimit(RLIMIT_NPROC, &rl); }
		if (lim_fsize) { rl.rlim_cur = rl.rlim_max = (rlim_t)lim_fsize << 20; setrlimit(RLIMIT_FSIZE, &rl); }
	}
	if (want_seccomp) {
		vector<sock_filter> f = shell_filter();
		if (!install_filter(f, 0)) { log_msg("terminal helper: seccomp: %s; the Linux Terminal is off", strerror(errno)); _exit(1); }
	}
	sigset_t chld, none;
	sigemptyset(&chld);
	sigaddset(&chld, SIGCHLD);
	sigprocmask(SIG_BLOCK, &chld, NULL);
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = sigchld_noop;
	sigaction(SIGCHLD, &sa, NULL);
	signal(SIGPIPE, SIG_IGN);
	sigemptyset(&none);
	vector<pid_t> kids;	// running shells
	vector<pid_t> sids;	// their sessions, kept after the shell exits while
				// jobs remain (a hang-up must still reach them: the
				// shell usually exits before the request arrives)
	for (;;) {
		struct pollfd pfd = { req, POLLIN, 0 };
		int pr = ppoll(&pfd, 1, NULL, &none);
		pid_t p;
		int st;
		while ((p = waitpid(-1, &st, WNOHANG)) > 0) {
			pty_msg ev;
			memset(&ev, 0, sizeof ev);
			ev.type = 3; ev.a = p; ev.b = st;
			send_with_fd(evt, ev, -1);
			for (size_t i = 0; i < kids.size(); i++) if (kids[i] == p) { kids.erase(kids.begin() + i); break; }
		}
		if (pr <= 0 || !(pfd.revents & (POLLIN | POLLHUP | POLLERR))) continue;
		pty_msg m;
		ssize_t n = recv_with_fd(req, m, NULL);
		if (n <= 0) {		// macbox is gone: so are its shells
			for (size_t i = 0; i < sids.size(); i++) helper_signal_session(sids[i], SIGHUP);
			for (size_t i = 0; i < kids.size(); i++) { kill(-kids[i], SIGKILL); kill(kids[i], SIGKILL); }
			_exit(0);
		}
		if (n != sizeof m) continue;
		if (m.type == REQ_OPEN) {
			if (confirm_wanted && ask_state == 0) {
				int a = ask_user();
				if (a > 0) log_msg("Linux Terminal: allowed by the user (no more questions until the Mac quits)");
				else if (a < 0) log_msg("Linux Terminal: denied by the user%s; no shells until the Mac quits",
				                        ask_recoloured ? " (the Mac changed the question's colours)" : "");
				if (a != 0) { ask_state = a; ask_close_devices(); }
			}
			if (confirm_wanted && ask_state != 1) {
				pty_msg r;
				memset(&r, 0, sizeof r);
				r.type = REQ_OPEN;
				r.result = ask_state < 0 ? -EACCES : -ETIMEDOUT;
				send_with_fd(req, r, -1);
				continue;
			}
			pid_t pid = 0;
			char slave[32] = "";
			int fd = PtySpawnShell(m.a, m.b, &pid, slave, sizeof slave);
			pty_msg r;
			memset(&r, 0, sizeof r);
			r.type = REQ_OPEN;
			r.result = fd >= 0 ? pid : -EIO;
			strncpy(r.slave, slave, sizeof r.slave - 1);
			send_with_fd(req, r, fd);
			if (fd >= 0) { close(fd); kids.push_back(pid); sids.push_back(pid); }
		} else if (m.type == REQ_SIGNAL) {
			// only this helper's own shells and their sessions
			if (m.c == 2) {
				for (size_t i = 0; i < sids.size(); i++)
					if (sids[i] == m.a) {
						if (helper_signal_session(m.a, m.b) == 0) sids.erase(sids.begin() + i);
						break;
					}
				continue;
			}
			bool mine = false;
			for (size_t i = 0; i < kids.size(); i++) if (kids[i] == m.a) mine = true;
			if (mine) kill(m.c == 1 ? -m.a : m.a, m.b);
		}
	}
}

int SandboxPtyOpen(int rows, int cols, pid_t *pid, char *slave, size_t slave_len)
{
	pty_msg m, r;
	memset(&m, 0, sizeof m);
	m.type = REQ_OPEN; m.a = rows; m.b = cols;
	pthread_mutex_lock(&pty_lock);
	int fd = -1;
	// The first shell: the helper asks on the screen and needs the keyboard
	// that macbox holds exclusively (the Mac waits meanwhile). At a lower
	// screen depth macbox's own copying to the screen stops too: the helper
	// saves what is under its box and puts it back.
	bool ask = confirm_wanted && !pty_confirmed;
	if (ask) { ShadowHold(true); VideoInputGrab(false); }
	bool got = send_with_fd(pty_req, m, -1) && recv_with_fd(pty_req, r, &fd) == sizeof r;
	if (ask) { VideoInputGrab(true); ShadowHold(false); }
	if (got && r.result > 0 && fd >= 0) {
		*pid = r.result;
		strncpy(slave, r.slave, slave_len);
		slave[slave_len - 1] = 0;
		pty_confirmed = true;
	} else {
		if (fd >= 0) close(fd);
		fd = -1;
		if (got && r.result == -EACCES) {
			terminal_on = false;	// the user said no: .LinuxPTY stays closed until the Mac quits
			fprintf(stderr, "macbox: .LinuxPTY: the user denied Linux shells for this session\n");
		}
	}
	pthread_mutex_unlock(&pty_lock);
	return fd;
}

void SandboxPtySignal(pid_t pid, int sig, int how)
{
	pty_msg m;
	memset(&m, 0, sizeof m);
	m.type = REQ_SIGNAL; m.a = pid; m.b = sig; m.c = how;
	pthread_mutex_lock(&pty_lock);
	send_with_fd(pty_req, m, -1);
	pthread_mutex_unlock(&pty_lock);
}

static void *pty_event_func(void *)
{
	for (;;) {
		pty_msg ev;
		ssize_t n = recv_with_fd(pty_evt, ev, NULL);
		if (n <= 0) break;
		if (n == sizeof ev && ev.type == 3 && pty_exit_fn) pty_exit_fn(ev.a, ev.b);
	}
	return NULL;
}

void SandboxPtySetExitHandler(void (*fn)(pid_t, int))
{
	if (pty_exit_fn || !helper_ok) { pty_exit_fn = fn; return; }
	pty_exit_fn = fn;
	sigset_t all, old;
	sigfillset(&all);
	pthread_sigmask(SIG_BLOCK, &all, &old);
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	pthread_attr_setstacksize(&attr, 64 * 1024);
	pthread_t t;
	if (pthread_create(&t, &attr, pty_event_func, NULL) != 0)
		log_msg("terminal: no event thread");
	pthread_attr_destroy(&attr);
	pthread_sigmask(SIG_SETMASK, &old, NULL);
}


/*
 *  Namespaces: outer process -> macbox-init (PID 1) -> macbox (PID 2)
 */

static volatile pid_t fwd_pid;
static void forward_signal(int sig) { if (fwd_pid > 0) kill(fwd_pid, sig); }

static void forward_signals_to(pid_t pid)
{
	fwd_pid = pid;
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = forward_signal;
	sa.sa_flags = SA_RESTART;
	int sigs[] = { SIGTERM, SIGINT, SIGHUP, SIGQUIT, SIGUSR1, SIGUSR2 };
	for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++) sigaction(sigs[i], &sa, NULL);
}

static int exit_code(int st)
{
	return WIFEXITED(st) ? WEXITSTATUS(st) : WIFSIGNALED(st) ? 128 + WTERMSIG(st) : 1;
}

// A tiny filter for the outer process and init: wait, signal, exit
static void minimal_filter(void)
{
	if (!want_seccomp || !want_procfilter) return;
	// (glibc 2.41 on m68k implements wait4/waitpid with waitid: 32-bit time)
	static const int allow[] = { __NR_wait4, __NR_waitpid, __NR_waitid, __NR_kill, __NR_exit, __NR_exit_group,
	                             __NR_rt_sigreturn, __NR_sigreturn, __NR_rt_sigaction, __NR_rt_sigprocmask,
	                             __NR_restart_syscall, __NR_write, __NR_getpid, __NR_brk, __NR_munmap,
	                             __NR_close, __NR_set_robust_list, __NR_rt_sigprocmask, __NR_sigprocmask,
	                             __NR_tgkill, __NR_gettid, __NR_madvise, __NR_mmap2, __NR_getppid, __NR_prctl,
	                             // m68k: glibc reads the thread pointer (errno, TLS) with a system call
	                             __NR_get_thread_area, __NR_atomic_cmpxchg_32, __NR_atomic_barrier,
	                             __NR_cacheflush };
	bpf_prog_builder b;
	b.add(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, arch));
	b.add(BPF_JMP | BPF_JEQ | BPF_K, AUDIT_ARCH_M68K, 1, 0);
	b.add(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS);
	b.add(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr));
	for (size_t i = 0; i < sizeof allow / sizeof allow[0]; i++) {
		b.add(BPF_JMP | BPF_JEQ | BPF_K, allow[i], 0, 1);
		b.add(BPF_RET | BPF_K, SECCOMP_RET_ALLOW);
	}
	b.add(BPF_RET | BPF_K, SECCOMP_RET_TRAP);
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_sigaction = sigsys_handler;
	sa.sa_flags = SA_SIGINFO;
	sigaction(SIGSYS, &sa, NULL);
	install_filter(b.f, 0);
}

static void __attribute__((noreturn)) outer_main(int argc, char **argv, pid_t child)
{
	close_mac_only_fd();
	set_proc_name(argc, argv, "macbox-ns");
	forward_signals_to(child);
	become_user();
	dbg("outer: user");
	minimal_filter();
	dbg("outer: filter");
	int st = 0;
	while (waitpid(child, &st, 0) < 0 && errno == EINTR) ;
	if (debug) { char b[64]; snprintf(b, sizeof b, "outer: init ended, status %x", st); dbg(b); }
	_exit(exit_code(st));
}

static void __attribute__((noreturn)) init_main(int argc, char **argv, pid_t mac)
{
	close_mac_only_fd();
	set_proc_name(argc, argv, "macbox-init");
	forward_signals_to(mac);
	become_user();
	prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0);	// (a uid change cleared it)
	dbg("init: user");
	minimal_filter();
	dbg("init: filter");
	int code = 1;
	for (;;) {
		int st;
		pid_t p = wait(&st);
		if (debug) { char b[80]; snprintf(b, sizeof b, "init: wait %d status %x errno %d", (int)p, st, p < 0 ? errno : 0); dbg(b); }
		if (p == mac) { code = exit_code(st); break; }
		if (p < 0 && errno != EINTR) break;
	}
	// macbox is gone: end everything else in the box (shells, their jobs)
	kill(-1, SIGKILL);
	while (wait(NULL) > 0 || errno == EINTR) ;
	_exit(code);
}

static bool setup_namespaces(int argc, char **argv)
{
	if (unshare(CLONE_NEWNS | CLONE_NEWPID | CLONE_NEWIPC | CLONE_NEWUTS) < 0) {
		layer_failed(&want_ns, "namespaces: unshare: %s", strerror(errno));
		return false;
	}
	if (mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL) < 0)
		layer_failed(NULL, "namespaces: making / private: %s", strerror(errno));
	fflush(stdout);
	pid_t init = fork();
	if (init < 0) { log_msg("namespaces: fork: %s", strerror(errno)); exit(1); }
	if (init > 0) outer_main(argc, argv, init);

	// PID 1 of the new namespace
	prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0);
	if (mount("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, "hidepid=0") < 0)
		layer_failed(NULL, "namespaces: /proc: %s", strerror(errno));
	char opt[64];
	snprintf(opt, sizeof opt, "size=%um,mode=1777", lim_tmp ? lim_tmp : 16);
	if (mount("tmp", "/tmp", "tmpfs", MS_NOSUID | MS_NODEV, opt) < 0)
		layer_failed(NULL, "namespaces: /tmp: %s", strerror(errno));
	// own pseudo-terminals: another Mac (same user) cannot open ours
	if (mount("devpts", "/dev/pts", "devpts", MS_NOSUID | MS_NOEXEC, "newinstance,ptmxmode=0666,mode=0620") < 0)
		log_msg("namespaces: /dev/pts: %s", strerror(errno));
	else if (mount("/dev/pts/ptmx", "/dev/ptmx", NULL, MS_BIND, NULL) < 0)
		log_msg("namespaces: /dev/ptmx: %s", strerror(errno));
	sethostname(instance.c_str(), instance.size());
	if (want_landlock) landlock_scope_only();
	fflush(stdout);
	pid_t mac = fork();
	if (mac < 0) { log_msg("namespaces: fork: %s", strerror(errno)); _exit(1); }
	if (mac > 0) init_main(argc, argv, mac);
	prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0);
	dbg("macbox: forked");
	log_msg("namespaces: mount, PID, IPC, UTS; macbox is PID %d under macbox-init, hostname %s",
	        (int)getpid(), instance.c_str());
	return true;
}


/*
 *  The Volumes folder (docs/volume-grants.md): a folder in the share that,
 *  in this Mac's mount namespace, is an empty tmpfs of root's. The desktop
 *  mounts the places the user grants this Mac under it, from outside; the
 *  Landlock rule for the share covers them. The Mac cannot make names in
 *  it (root's, 0755) and cannot mount or unmount (no privileges, Landlock,
 *  seccomp). Only with a mount namespace of our own: outside one the
 *  folder stays the user's plain, empty folder and nothing is granted.
 */
static void setup_volumes(const char *share, uid_t uid, gid_t gid)
{
	if (share_fd < 0 || !share)
		return;
	// share_fd was opened before the namespace was ours: a mount needs
	// the folder as this namespace has it. The same folder, without links.
	int here = open_nolinks(share, O_PATH | O_DIRECTORY);
	struct stat a, b;
	if (here < 0 || fstat(here, &a) < 0 || fstat(share_fd, &b) < 0 || a.st_dev != b.st_dev || a.st_ino != b.st_ino) {
		log_msg("volumes: the share cannot be opened again in the box; no places can be granted to this Mac");
		if (here >= 0) close(here);
		return;
	}
	bool made = mkdirat(here, "Volumes", 0755) == 0;
	int fd = openat(here, "Volumes", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	close(here);
	struct stat st;
	if (fd < 0 || fstat(fd, &st) < 0) {
		log_msg("volumes: %s in the share: %s; no places can be granted to this Mac", "Volumes", strerror(errno));
		if (fd >= 0) close(fd);
		return;
	}
	if (made && st.st_uid != uid)
		fchown(fd, uid, gid);
	else if (st.st_uid != uid) {
		log_msg("volumes: Volumes in the share is not the user's; no places can be granted to this Mac");
		close(fd);
		return;
	}
	// what the user keeps there would be hidden under the mount
	int count = 0;
	int dfd = dup(fd);
	DIR *d = dfd >= 0 ? fdopendir(dfd) : NULL;
	if (d) {
		while (struct dirent *e = readdir(d))
			if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) count++;
		closedir(d);
	} else if (dfd >= 0)
		close(dfd);
	char at[40];
	snprintf(at, sizeof at, "/proc/self/fd/%d", fd);
	if (!d || count)
		log_msg("volumes: Volumes in the share is not empty; no places can be granted to this Mac");
	else if (mount("volumes", at, "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, "size=64k,nr_inodes=256,mode=0755,uid=0,gid=0") < 0)
		log_msg("volumes: mounting the Volumes folder: %s; no places can be granted to this Mac", strerror(errno));
	else
		log_msg("volumes: the desktop can mount granted places in the share's Volumes folder");
	close(fd);
}

/*
 *  pids cgroup
 */

static void setup_pids_cgroup(void)
{
	const char *root = "/sys/fs/cgroup";
	char path[128], buf[64];
	snprintf(path, sizeof path, "%s/cgroup.controllers", root);
	if (access(path, F_OK) < 0 && mount("cgroup2", root, "cgroup2", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL) < 0)
		return layer_failed(&want_pids, "pids: cannot mount cgroup2 on %s: %s", root, strerror(errno));
	snprintf(path, sizeof path, "%s/cgroup.subtree_control", root);
	write_file(path, "+pids");
	snprintf(path, sizeof path, "%s/macbox-%s", root, instance.c_str());
	if (mkdir(path, 0755) < 0 && errno != EEXIST)
		return layer_failed(&want_pids, "pids: %s: %s", path, strerror(errno));
	string p = path;
	snprintf(buf, sizeof buf, "%u", lim_pids);
	if (lim_pids && !write_file((p + "/pids.max").c_str(), buf))
		return layer_failed(&want_pids, "pids: %s/pids.max: %s", path, strerror(errno));
	if (!write_file((p + "/cgroup.procs").c_str(), "0"))
		return layer_failed(&want_pids, "pids: joining %s: %s", path, strerror(errno));
	log_msg("pids: cgroup %s, pids.max %u (processes and threads of this Mac)", path, lim_pids);
}


/*
 *  Entry points
 */

void MacboxSandboxInit(int argc, char **argv)
{
	want_ns = want_pids = want_landlock = want_seccomp = want_rlimits = true;
	parse_layers(PrefsFindString("sandbox"));
	parse_layers(getenv("MACBOX_SANDBOX"));		// kernel command line / tests: A/B
	parse_limits(PrefsFindString("sandboxlimits"));
	parse_limits(getenv("MACBOX_SANDBOX_LIMITS"));
	debug = getenv("MACBOX_SANDBOX_DEBUG") != NULL;
	if (PrefsFindBool("nolinuxterminal")) terminal_on = false;
	confirm_wanted = PrefsFindBool("linuxterminalconfirm");
	if (const char *n = PrefsFindString("instance")) {
		instance = "";
		for (const char *p = n; *p && instance.size() < 32; p++)
			if (isalnum((unsigned char)*p) || *p == '-' || *p == '_') instance += *p;
		if (instance.empty()) instance = "main";
	}
	bool root = geteuid() == 0;
	log_msg("instance %s: layers%s%s%s%s%s%s, Linux Terminal %s", instance.c_str(),
	        want_rlimits ? " rlimits" : "", want_pids ? " pids" : "", want_ns ? " ns" : "",
	        want_landlock ? " landlock" : "", want_seccomp ? (seccomp_kill ? " seccomp=kill" : " seccomp") : "",
	        (want_rlimits || want_pids || want_ns || want_landlock || want_seccomp) ? "" : " none (sandbox off)",
	        terminal_on ? "on" : "off");

	// Disks: never through a link, never a whole disk that holds other
	// systems' partitions (always, whatever the layers)
	check_disks("disk");
	check_disks("floppy");
	check_disks("cdrom");

	// One process per instance name (held by every process of the box). The
	// lock files are in a folder only root can open, made and opened by
	// root here, so no user can hold a Mac's lock and keep it from starting.
	int lfd = -1;
	if (root) {
		mkdir("/run/macbox", 0755);
		mkdir("/run/macbox/lock", 0700);
		// /run/macbox itself must be root's and writable by root only: its
		// owner could rename lock/ away and make another (sandbox review 3:
		// /run was world-writable, so a user could make /run/macbox first)
		struct stat st;
		int pfd = open_nolinks("/run/macbox", O_RDONLY | O_DIRECTORY);
		if (pfd < 0 || fstat(pfd, &st) < 0 || st.st_uid != 0 || (st.st_mode & 022)) {
			printf("macbox: REFUSING to start: /run/macbox is not root's own folder\n");
			exit(MACBOX_EXIT_REFUSED);
		}
		close(pfd);
		int dfd = open_nolinks("/run/macbox/lock", O_RDONLY | O_DIRECTORY);
		if (dfd < 0 || fstat(dfd, &st) < 0 || st.st_uid != 0 || !S_ISDIR(st.st_mode) ||
		    ((st.st_mode & 0777) != 0700 && fchmod(dfd, 0700) < 0)) {
			printf("macbox: REFUSING to start: /run/macbox/lock is not root's own folder\n");
			exit(MACBOX_EXIT_REFUSED);
		}
		string ln = instance + ".lock";
		lfd = openat(dfd, ln.c_str(), O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
		close(dfd);
		if (lfd < 0) {
			fprintf(stderr, "macbox: cannot open the lock /run/macbox/lock/%s: %s; not starting\n", ln.c_str(), strerror(errno));
			exit(MACBOX_EXIT_REFUSED);
		}
		if (flock(lfd, LOCK_EX | LOCK_NB) < 0) {
			if (errno == EWOULDBLOCK)
				printf("macbox: the Mac \"%s\" is already running\n", instance.c_str());
			else
				fprintf(stderr, "macbox: lock %s: %s; not starting\n", ln.c_str(), strerror(errno));
			exit(MACBOX_EXIT_REFUSED);
		}
	} else
		log_msg("not root: no instance lock");

	// The user's folders (state, share): made and checked now, while root,
	// without following links; Landlock gets these descriptors
	uid_t tu; gid_t tg;
	MacboxTargetIds(&tu, &tg);
	string why;
	if (const char *sd = MacboxStateDir()) {
		state_fd = prepare_user_dir(sd, tu, tg, &why);
		if (state_fd < 0) {
			printf("macbox: REFUSING the state folder %s: %s\n", sd, why.c_str());
			fflush(stdout);
			exit(MACBOX_EXIT_REFUSED);
		}
	}
	if (const char *share = PrefsFindString("extfs")) {
		if (*share) {
			share_fd = prepare_user_dir(share, tu, tg, &why);
			if (share_fd < 0) {
				printf("macbox: REFUSING the share (extfs) %s: %s\n", share, why.c_str());
				fflush(stdout);
				exit(MACBOX_EXIT_REFUSED);
			}
		}
	}

	// The share for the Remote Toolbox's checks of Standard File paths
	// (rtb_macbox.cpp: no symbolic links under the share)
	if (share_fd >= 0) shared_fd_for_rtb = fcntl(share_fd, F_DUPFD_CLOEXEC, 0);

	// The confirmation before the first shell needs the screen and keyboard
	// (not there: "fbdevicefile none", or a window of the native desktop)
	if (terminal_on && confirm_wanted) {
		const char *fb = PrefsFindString("fbdevicefile");
		const char *desk = getenv("MACBOX_DESKTOP");
		if ((fb && strcmp(fb, "none") == 0) || (desk && *desk)) {
			log_msg("Linux Terminal off: macbox cannot ask before the first shell without its own screen "
			        "(\"linuxterminalconfirm false\" in the prefs turns the question off; docs/sandbox.md)");
			terminal_on = false;
		}
	}

	if (!root && (want_ns || want_pids))
		layer_failed(NULL, "namespaces and the pids cgroup need macbox to be started as root (with --user)");

	if (want_seccomp) {
		int sh = detect_arg_shift();
		if (sh < 0) {
			layer_failed(&want_seccomp, "seccomp: not available, or cannot tell where the kernel puts system-call arguments");
		} else {
			arg_shift = sh;
			if (sh) log_msg("seccomp: this kernel puts the system-call number in args[0] (m68k syscall_get_arguments); arguments are args[1..5]");
		}
	}
	if (want_rlimits) {
		struct rlimit rl = { 0, 0 };
		setrlimit(RLIMIT_CORE, &rl);	// a core file would hold the Mac's RAM
		setrlimit(RLIMIT_MEMLOCK, &rl);
		setrlimit(RLIMIT_MSGQUEUE, &rl);
	}
	if (want_pids && root) setup_pids_cgroup();
	if (want_ns && root && !setup_namespaces(argc, argv)) want_ns = false;
	if (want_ns && root) setup_volumes(PrefsFindString("extfs"), tu, tg);

	// The Remote Toolbox socket (rtb_macbox.cpp), while still root and
	// before Landlock: macbox itself never gets rights in /run/macbox
	RtbPrepare();

	// The Linux Terminal's helper: before macbox confines itself
	if (terminal_on && (want_ns || want_landlock || want_seccomp)) {
		int rq[2], ev[2];
		if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, rq) == 0 &&
		    socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, ev) == 0) {
			fflush(stdout);
			pid_t h = fork();
			if (h == 0) {
				close(rq[0]); close(ev[0]);
				if (lfd >= 0) close(lfd);
				set_proc_name(argc, argv, "macbox-pty");
				prctl(PR_SET_PDEATHSIG, SIGKILL, 0, 0, 0);
				helper_main(rq[1], ev[1]);
			}
			close(rq[1]); close(ev[1]);
			if (h > 0) {
				pty_req = rq[0]; pty_evt = ev[0];
				helper_ok = true;
				log_msg("Linux Terminal shells run in helper pid %d (as the user, own Landlock domain)", (int)h);
			} else {
				close(rq[0]); close(ev[0]);
				log_msg("terminal helper: fork: %s; Linux Terminal off", strerror(errno));
				terminal_on = false;
			}
		}
	}
	// Snapshot files never inside the share or the state folder: the Mac
	// may write anything there, and every Mac with the same share (a
	// console Mac's clones all share ~/Mac) could change another Mac's
	// snapshot or delta (sandbox review 3; docs/snapshots.md section 10)
	vector<int> &sd = snapshot_used_dirs();
	for (size_t i = 0; i < sd.size(); i++) {
		const char *in = dir_beneath(sd[i], share_fd) ? "the share (extfs)" : dir_beneath(sd[i], state_fd) ? "the state folder" : NULL;
		if (in) {
			printf("macbox: REFUSING to start: a snapshot, delta or snapshot directory is inside %s, "
			       "where the Mac can write; keep them in a folder of their own\n", in);
			exit(MACBOX_EXIT_REFUSED);
		}
	}
	for (size_t i = 0; i < sd.size(); i++) close(sd[i]);
	sd.clear();

	// The AppleTalk tap (net_macbox.cpp): /dev/net/tun and the interface
	// set-up need root, so before Landlock, and after the Terminal helper
	// was forked, so the shells never hold it (docs/appletalk.md)
	NetMacboxPrepare();

	if (want_landlock) landlock_macbox();
	if (share_fd >= 0) { close(share_fd); share_fd = -1; }
	if (state_fd >= 0) { close(state_fd); state_fd = -1; }
}

void MacboxSandboxLock(uint32 mac_end)
{
	if (want_rlimits) {
		struct rlimit rl;
		if (lim_nofile) { rl.rlim_cur = rl.rlim_max = lim_nofile; setrlimit(RLIMIT_NOFILE, &rl); }
		if (lim_nproc) { rl.rlim_cur = rl.rlim_max = lim_nproc; setrlimit(RLIMIT_NPROC, &rl); }
		if (lim_fsize) { rl.rlim_cur = rl.rlim_max = (rlim_t)lim_fsize << 20; setrlimit(RLIMIT_FSIZE, &rl); }
		// Address space: what macbox has mapped now (Mac RAM, ROM, frame
		// buffer, thread stacks) plus a margin for slirp, extfs, threads
		unsigned long vm_kb = 0;
		if (FILE *f = fopen("/proc/self/status", "r")) {
			char line[128];
			while (fgets(line, sizeof line, f))
				if (sscanf(line, "VmSize: %lu kB", &vm_kb) == 1) break;
			fclose(f);
		}
		if (lim_as && vm_kb) {
			rl.rlim_cur = rl.rlim_max = ((rlim_t)vm_kb << 10) + ((rlim_t)lim_as << 20);
			if (setrlimit(RLIMIT_AS, &rl) == 0)
				log_msg("rlimits: address space %lu KB now, limit %lu KB; open files %u; core 0",
				        vm_kb, (unsigned long)(rl.rlim_cur >> 10), lim_nofile);
		}
	}
	if (want_seccomp) {
		deny_action = seccomp_kill ? SECCOMP_RET_KILL_PROCESS : SECCOMP_RET_TRAP;
		mac_deny_action = seccomp_kill ? SECCOMP_RET_KILL_PROCESS : (SECCOMP_RET_TRAP | 1);
		struct sigaction sa;
		memset(&sa, 0, sizeof sa);
		sa.sa_sigaction = sigsys_handler;
		sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
		sigaction(SIGSYS, &sa, NULL);
		vector<sock_filter> prog = build_filter(macbox_rules(), mac_end);
		if (install_filter(prog, SECCOMP_FILTER_FLAG_TSYNC))
			log_msg("seccomp: allowlist on all threads (%u BPF instructions, refused calls %s; %s)",
			        (unsigned)prog.size(), seccomp_kill ? "kill macbox" : "are logged and fail with ENOSYS",
			        mac_end ? "calls from Mac RAM/ROM refused by address"
			                : "Mac RAM/ROM TRAPs go to Mac vectors (kernel), plain calls cached");
		else
			layer_failed(&want_seccomp, "seccomp: cannot install the filter: %s", strerror(errno));
	}
}
