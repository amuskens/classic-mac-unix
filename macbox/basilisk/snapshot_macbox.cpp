/*
 *  snapshot_macbox.cpp - snapshot a booted Mac and start clones from it
 *  (docs/snapshots.md)
 *
 *  Save: at the idle safe point (after the SynchIdleTime EMUL_OP, task level,
 *  no host code active above it) write Mac RAM + ROM, the CPU registers the
 *  EMUL_OP trampoline saved on the Mac stack, and every device's run-time
 *  state to one file.
 *
 *  Restore: macbox initialises as for a cold boot (same prefs), maps the RAM
 *  image MAP_PRIVATE over address 0 (clones share unmodified pages), puts the
 *  devices' state back and returns into Mac code through the trampoline's
 *  own epilogue (snapshot_asm.S).
 *
 *  Trust (docs/snapshots.md section 10): a snapshot is executable code and
 *  its files hold all of the Mac's RAM and disk writes. Snapshots, deltas,
 *  clone PRAM and screenshots are created 0600 without following symlinks;
 *  a snapshot is only loaded from a file and directory that the user macbox
 *  runs as (or root) owns and nobody else can write, and it is validated
 *  completely (snapshot_format.cpp) before any of it is used. The control
 *  FIFO must be the user's own, mode 0600, and its commands can only write
 *  into the snapshot directory.
 *
 *  GPL v2, like the Basilisk II code it is linked with.
 */

#include "sysdeps.h"

#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <linux/fs.h>
#include <pwd.h>
#include <dirent.h>
#include <ctype.h>
#include <sys/auxv.h>
#include <elf.h>
#include <link.h>
#include <string>
#include <vector>
#include "snapshot_page.h"

#include "cpu_emulation.h"
#include "main.h"
#include "prefs.h"
#include "xpram.h"
#include "timer.h"
#include "emul_op.h"
#include "macos_util.h"
#include "serial.h"
#include "snapshot.h"
#include "macbox_exit.h"
#include "../../desktop/src/deskproto.h"	// (DESK_LS_SNAPSHOT)
extern void DeskLaunchProgress(int stage, uint32 done, uint32 total);	// video_desk.cpp

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

// main_macbox.cpp. The vCPU block's layout is the kernel ABI
// (struct m68k_macos_vcpu, arch/m68k/include/uapi/asm/macos.h); only the
// first four fields are used here.
struct vcpu_head { uint16 sr, pending; uint32 vbr, alt_sp; };
extern "C" volatile vcpu_head macbox_vcpu;
extern uint32 InterruptFlags;
extern uint8 *ScratchMem;
extern int CPUType;
extern int FPUType;		// host_fpu.h, main_macbox.cpp
extern std::string xpram_name;		// xpram_unix.cpp
extern tm_time_t host_clock;		// timer_unix.cpp: Microseconds() base
extern SERDPort *the_serd_port[2];	// serial.cpp
extern int macbox_mac_resets;		// emul_op.cpp
extern "C" void macbox_resume(M68kRegisters *r, const uint8 *fpu) __attribute__((noreturn));	// snapshot_asm.S
extern "C" void macbox_fpu_save(uint8 *fpu);
// Accounts branch (user_macbox.cpp): the user macbox runs as after it drops
// root, if linked in and --user was given
const char *MacboxUserName(void) __attribute__((weak));
// .LinuxPTY driver (pty_macbox.cpp) and Remote Toolbox (rtb_macbox.cpp):
// strong symbols, so neither can be dropped from a snapshot silently
bool PtySnapshotSave(SnapBuf &b);
bool PtySnapshotRestore(SnapReader &r);
bool RtbSnapshotSave(SnapBuf &b);
bool RtbSnapshotRestore(SnapReader &r);
// Paravirtual SR trampolines (pvsr_macbox.cpp): area and contents
void PvsrSnapshotIdent(uint32 &active, uint32 &base, uint32 &used, uint32 &crc);

const char *snapshot_refusal;
bool snapshot_refusal_final;
volatile int snapshot_emulop_depth;		// EMUL_OPs active (main_macbox.cpp)

static const uint32 SCRATCH_SIZE = SNAP_SCRATCH_SIZE;
static const uint32 ROM_AREA = SNAP_ROM_AREA;
static const uint32 FPU_STATE = SNAP_FPU_STATE;
static_assert(XPRAM_SIZE == SNAP_XPRAM_SIZE, "snapshot_format.cpp XPRM size");
// SNAP_REGS_SIZE: M68kRegisters (66 bytes) plus the PC the trap pushed after it
static_assert(sizeof(snap_header) == 160 && sizeof(base_ident) == 32, "snapshot layouts");

/*
 *  Small helpers
 */

static double mono_now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

// Process start (static constructor runs before main)
static double t_start = mono_now();

static bool write_full(int fd, const void *buf, size_t len, loff_t off)
{
	const uint8 *p = (const uint8 *)buf;
	while (len) {
		ssize_t n = pwrite64(fd, p, len, off);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) {
			fprintf(stderr, "macbox: snapshot: write of %u bytes from %p at file offset %llu: %s\n",
			        (unsigned)len, p, (unsigned long long)off, n < 0 ? strerror(errno) : "short write");
			return false;
		}
		p += n; len -= n; off += n;
	}
	return true;
}

// Mac memory to the file. The kernel refuses (EFAULT) a write whose user
// buffer starts at address 0, although it is mapped (docs/known-issues.md):
// the first page goes through a host buffer, everything else is written
// directly (and falls back to the buffer on EFAULT).
static bool write_mac(int fd, uint32 addr, size_t len, loff_t off)
{
	static uint8 buf[4096];
	while (len) {
		size_t c = len;
		if (addr >= 4096) {
			ssize_t n;
			do n = pwrite64(fd, (const void *)addr, c, off); while (n < 0 && errno == EINTR);
			if (n > 0) { addr += n; len -= n; off += n; continue; }
			if (n == 0 || errno != EFAULT)
				return write_full(fd, (const uint8 *)addr, len, off);	// reports the error
		}
		// Only the first page normally needs a bounce buffer. Keep the
		// direct writes batched, but bound fallback copies to one page.
		if (c > sizeof buf) c = sizeof buf;
		if (addr < 4096 && c > 4096 - addr) c = 4096 - addr;
		memcpy(buf, (const void *)addr, c);
		if (!write_full(fd, buf, c, off)) return false;
		addr += c; len -= c; off += c;
	}
	return true;
}

static bool read_full(int fd, void *buf, size_t len, loff_t off)
{
	uint8 *p = (uint8 *)buf;
	while (len) {
		ssize_t n = pread64(fd, p, len, off);
		if (n < 0 && errno == EINTR) continue;
		if (n <= 0) return false;
		p += n; len -= n; off += n;
	}
	return true;
}

// GNU build ID of this executable (the snapshot is bound to one build)
static void get_build_id(uint8 id[20])
{
	memset(id, 0, 20);
	const ElfW(Phdr) *ph = (const ElfW(Phdr) *)getauxval(AT_PHDR);
	unsigned long n = getauxval(AT_PHNUM);
	for (unsigned long i = 0; ph && i < n; i++) {
		if (ph[i].p_type != PT_NOTE) continue;
		const uint8 *p = (const uint8 *)ph[i].p_vaddr, *e = p + ph[i].p_memsz;
		while (p + 12 <= e) {
			const ElfW(Nhdr) *nh = (const ElfW(Nhdr) *)p;
			const uint8 *name = p + 12, *desc = name + ((nh->n_namesz + 3) & ~3);
			if (nh->n_type == NT_GNU_BUILD_ID && nh->n_namesz == 4 && !memcmp(name, "GNU", 4)) {
				memcpy(id, desc, nh->n_descsz < 20 ? nh->n_descsz : 20);
				return;
			}
			p = desc + ((nh->n_descsz + 3) & ~3);
		}
	}
}

// ROM identity: size, Apple's checksum (first long) and CRC32 of the first 64 KB.
// Read once, while macbox is still root (the ROM file may be root's only):
// a snapshot is taken after the drop to --user.
static bool rom_ident_read(uint32 &size, uint32 &cks, uint32 &crc);
static bool rom_ident(uint32 &size, uint32 &cks, uint32 &crc)
{
	static bool have, ok;
	static uint32 c_size, c_cks, c_crc;
	if (!have) {
		have = true;
		ok = rom_ident_read(c_size, c_cks, c_crc);
	}
	size = c_size; cks = c_cks; crc = c_crc;
	return ok;
}
static bool rom_ident_read(uint32 &size, uint32 &cks, uint32 &crc)
{
	const char *path = PrefsFindString("rom");
	int fd = open(path ? path : "ROM", O_RDONLY);
	if (fd < 0) return false;
	struct stat st;
	fstat(fd, &st);
	size = st.st_size;
	uint8 *buf = (uint8 *)malloc(65536);
	bool ok = buf && read_full(fd, buf, 65536, 0);
	close(fd);
	if (ok) {
		cks = (buf[0] << 24) | (buf[1] << 16) | (buf[2] << 8) | buf[3];
		crc = snapshot_crc32(0, buf, 65536);
	}
	free(buf);
	return ok;
}

// Prefs that shape the emulated machine: must be the same at restore
static std::string prefs_binding(void)
{
	std::string s;
	char line[600];
	static const char *strs[] = {"rom", "extfs", "ether", "seriala", "serialb", "startupapp", NULL};
	// (floppy and cdrom are not here: SonyInit/CDROMInit add default
	// entries after this is checked; the floppies are compared by FLPB
	// after InitAll, and a CD-ROM medium is refused at the snapshot)
	static const char *lists[] = {"disk", NULL};
	static const char *ints[] = {"modelid", "cpu", "bootdrive", "bootdriver", NULL};
	static const char *bools[] = {"fpu", "nocdrom", "nosound", "udptunnel", "idlewait", NULL};
	for (int i = 0; strs[i]; i++) {
		const char *v = PrefsFindString(strs[i]);
		snprintf(line, sizeof line, "%s=%s\n", strs[i], v ? v : "(none)");
		s += line;
	}
	for (int i = 0; ints[i]; i++) {
		snprintf(line, sizeof line, "%s=%d\n", ints[i], (int)PrefsFindInt32(ints[i]));
		s += line;
	}
	for (int i = 0; bools[i]; i++) {
		snprintf(line, sizeof line, "%s=%d\n", bools[i], PrefsFindBool(bools[i]));
		s += line;
	}
	for (int k = 0; lists[k]; k++) {
		const char *d;
		for (int i = 0; (d = PrefsFindString(lists[k], i)) != NULL; i++) {
			snprintf(line, sizeof line, "%s%d=%s\n", lists[k], i, d);
			s += line;
		}
	}
	// What the Mac was told about the FPU (host_fpu.h): a Mac that booted
	// with one saves and uses FPU state, one without takes SANE's software
	// paths, so neither restores into the other kind of host
	snprintf(line, sizeof line, "fpu_type=%d\n", FPUType);
	s += line;
	// Where the screen is (VideoInit's order): it decides the mouse mode
	// (absolute in a desktop window, relative elsewhere) and where the
	// frame buffer comes from, so a snapshot only restores into the same
	// kind of screen. The size and address are checked by SCRN.
	const char *desk = getenv("MACBOX_DESKTOP"), *fb = PrefsFindString("fbdevicefile");
	snprintf(line, sizeof line, "display=%s\n", desk && *desk ? "desktop window" : snapshot_headless() ? "headless" :
	         fb && !strcmp(fb, "none") ? "none" : "frame buffer");
	s += line;
	return s;
}

// Front application is the Finder (cheap: no allocation)
static bool finder_in_front(void)
{
	return ReadMacInt8(0x910) == 6 && !memcmp(Mac2HostAddr(0x911), "Finder", 6);
}

static std::string cur_app_name(void)
{
	uint8 len = ReadMacInt8(0x910);	// CurApName (Pascal string)
	if (len > 31) len = 31;
	return std::string((const char *)Mac2HostAddr(0x911), len);
}


/*
 *  Options
 */

static const char *opt_save, *opt_ctl, *opt_restore, *opt_overlay, *opt_dir;
static bool opt_exit, opt_headless, opt_verify;
static enum { WHEN_FINDER, WHEN_APP, WHEN_IDLE, WHEN_CTL } opt_when = WHEN_FINDER;
static double opt_when_secs = 5;
static bool install_restore;
static bool opt_in_place;		// --snapshot-in-place or --restore-in-place (private Macs)
static bool active;			// any snapshot option given

void snapshot_parse_args(int argc, char **argv)
{
	for (int i = 1; i < argc; i++) {
		if (!argv[i]) continue;
		const char *a = argv[i];
		bool has = i + 1 < argc && argv[i + 1];
		const char **val = NULL;
		if (!strcmp(a, "--snapshot-save")) val = &opt_save;
		else if (!strcmp(a, "--snapshot-ctl")) val = &opt_ctl;
		else if (!strcmp(a, "--snapshot-dir")) val = &opt_dir;
		else if (!strcmp(a, "--restore")) val = &opt_restore;
		else if (!strcmp(a, "--restore-install")) { install_restore = true; val = &opt_restore; }
		else if (!strcmp(a, "--restore-in-place")) { opt_in_place = true; val = &opt_restore; }
		else if (!strcmp(a, "--snapshot-in-place")) { opt_in_place = true; argv[i] = NULL; continue; }
		else if (!strcmp(a, "--overlay")) val = &opt_overlay;
		else if (!strcmp(a, "--snapshot-when") && has) {
			const char *w = argv[i + 1];
			if (!strncmp(w, "finder", 6)) opt_when = WHEN_FINDER;
			else if (!strncmp(w, "app", 3)) opt_when = WHEN_APP;	// the startupapp (docs/app-macs.md)
			else if (!strncmp(w, "idle", 4)) opt_when = WHEN_IDLE;
			else if (!strcmp(w, "ctl")) opt_when = WHEN_CTL;
			else { fprintf(stderr, "macbox: --snapshot-when finder:SECS|app:SECS|idle:SECS|ctl\n"); exit(2); }
			const char *c = strchr(w, ':');
			if (c) opt_when_secs = atof(c + 1);
			argv[i] = argv[i + 1] = NULL;
			i++;
			continue;
		} else if (!strcmp(a, "--snapshot-exit")) { opt_exit = true; argv[i] = NULL; continue; }
		else if (!strcmp(a, "--headless")) { opt_headless = true; argv[i] = NULL; continue; }
		else if (!strcmp(a, "--restore-verify")) { opt_verify = true; argv[i] = NULL; continue; }
		else if (!strcmp(a, "--overlay-info") && has) { overlay_info(argv[i + 1]); exit(0); }
		else if (!strcmp(a, "--overlay-copy") && i + 2 < argc && argv[i + 1] && argv[i + 2])
			exit(overlay_copy(argv[i + 1], argv[i + 2]));
		if (val) {
			if (!has) { fprintf(stderr, "macbox: %s needs an argument\n", a); exit(2); }
			*val = argv[i + 1];
			argv[i] = argv[i + 1] = NULL;
			i++;
		}
	}
	active = opt_save || opt_ctl || opt_restore || opt_overlay;
}

bool snapshot_headless(void) { return opt_headless; }
bool snapshot_restoring(void) { return opt_restore != NULL; }
bool snapshot_restoring_in_place(void) { return opt_restore && opt_in_place; }
bool snapshot_in_place(void) { return opt_in_place; }


/*
 *  Trust: whose files, which directories (docs/snapshots.md section 10)
 *
 *  macbox may run as root (the default prefs) or, with the accounts work,
 *  start as root and become an ordinary user just before the Mac starts.
 *  Files are judged against that user ("the owner"): what macbox creates
 *  belongs to the owner, mode 0600; what it loads must belong to the owner
 *  or root and be writable by nobody else, in a directory with the same
 *  property whose ancestors other users cannot change either (sticky
 *  directories such as /tmp are fine as ancestors, not as the directory).
 */

// (looked up once, at the first call in snapshot_early_init: later, under
// the sandbox, /etc/passwd is out of macbox's reach and getpwnam fails;
// a delta made after a snapshot was then left root's)
static void owner_ids(uid_t &uid, gid_t &gid)
{
	static bool known;
	static uid_t ouid;
	static gid_t ogid;
	if (!known) {
		ouid = geteuid();
		ogid = getegid();
		const char *name = MacboxUserName ? MacboxUserName() : NULL;
		if (name) {
			struct passwd *pw = getpwnam(name);
			if (pw) { ouid = pw->pw_uid; ogid = pw->pw_gid; known = true; }
		} else
			known = true;
	}
	uid = ouid;
	gid = ogid;
}

static void split_path(const char *path, std::string &dir, std::string &base)
{
	const char *sl = strrchr(path, '/');
	if (!sl) { dir = "."; base = path; return; }
	dir = sl == path ? std::string("/") : std::string(path, sl - path);
	base = sl + 1;
}

// Open directory DIR for the owner, checking it and every directory on the
// way on the descriptor that is then used: walk from / one component at a
// time with openat(O_DIRECTORY|O_NOFOLLOW) and fstat each fd. A path that
// was resolved first (realpath) and opened again by name left a window in
// which a directory the user owns could be swapped for a symlink to, say,
// /etc, and root would then create the user's file there. Symbolic links
// on the way are read once (readlinkat) and their target is walked the
// same way, so every directory actually used is checked. Every directory
// must belong to the owner or root; the last one must not be writable by
// others, the ones above it only if sticky (/tmp).
static int walk_dir(const char *dir, std::string &why, std::string *real_out)
{
	uid_t uid; gid_t gid;
	owner_ids(uid, gid);
	std::string path = dir;
	if (path.empty()) { why = "empty path"; return -1; }
	if (path[0] != '/') {
		char *cwd = getcwd(NULL, 0);
		if (!cwd) { why = std::string("current directory: ") + strerror(errno); return -1; }
		path = std::string(cwd) + "/" + path;
		free(cwd);
	}
	std::vector<std::string> todo;		// components still to walk, last first
	auto push_path = [&](const std::string &p) {
		std::vector<std::string> c;
		size_t i = 0;
		while (i <= p.size()) {
			size_t j = p.find('/', i);
			if (j == std::string::npos) j = p.size();
			if (j > i) c.push_back(p.substr(i, j - i));
			i = j + 1;
		}
		for (size_t k = c.size(); k-- > 0; ) todo.push_back(c[k]);
	};
	std::vector<int> fds;			// the walked directories, / first
	std::vector<std::string> names;
	auto close_all = [&]() { for (size_t i = 0; i < fds.size(); i++) close(fds[i]); fds.clear(); names.clear(); };
	auto real = [&]() {
		std::string r;
		for (size_t i = 0; i < names.size(); i++) r += "/" + names[i];
		return r.empty() ? std::string("/") : r;
	};
	auto check = [&](int fd, bool leaf) -> bool {
		struct stat st;
		std::string p = real();
		if (fstat(fd, &st) < 0) { why = p + ": " + strerror(errno); return false; }
		if (!S_ISDIR(st.st_mode)) { why = p + " is not a directory"; return false; }
		if (st.st_uid != uid && st.st_uid != 0) {
			why = p + " belongs to another user (uid " + std::to_string(st.st_uid) + ")";
			return false;
		}
		if ((st.st_mode & 022) && (leaf || !(st.st_mode & S_ISVTX))) {
			char m[16];
			snprintf(m, sizeof m, "%04o", (unsigned)(st.st_mode & 07777));
			why = p + " can be written by other users (mode " + m + ")";
			return false;
		}
		return true;
	};
	auto start_at_root = [&]() -> bool {
		close_all();
		int fd = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		if (fd < 0) { why = std::string("/: ") + strerror(errno); return false; }
		fds.push_back(fd);
		return check(fd, false);
	};
	if (!start_at_root()) { close_all(); return -1; }
	push_path(path);
	int links = 0;
	while (!todo.empty()) {
		std::string c = todo.back();
		todo.pop_back();
		if (c == ".") continue;
		if (c == "..") {			// back to the (already checked) parent fd
			if (fds.size() > 1) { close(fds.back()); fds.pop_back(); names.pop_back(); }
			continue;
		}
		int fd = openat(fds.back(), c.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		if (fd < 0 && (errno == ELOOP || errno == ENOTDIR)) {
			struct stat lst;
			if (fstatat(fds.back(), c.c_str(), &lst, AT_SYMLINK_NOFOLLOW) == 0 && S_ISLNK(lst.st_mode)) {
				char target[4096];
				ssize_t n = readlinkat(fds.back(), c.c_str(), target, sizeof target - 1);
				if (n <= 0 || ++links > 40) {
					why = real() + "/" + c + ": " + (n <= 0 ? strerror(errno) : "too many symbolic links");
					close_all();
					return -1;
				}
				target[n] = 0;
				if (target[0] == '/' && !start_at_root()) { close_all(); return -1; }
				push_path(target);		// walked from here (relative) or from / (absolute)
				continue;
			}
			errno = ENOTDIR;
		}
		if (fd < 0) {
			why = real() + (names.empty() ? "" : "/") + c + ": " + strerror(errno);
			close_all();
			return -1;
		}
		fds.push_back(fd);
		names.push_back(c);
		if (!check(fd, false)) { close_all(); return -1; }
	}
	if (!check(fds.back(), true)) { close_all(); return -1; }
	if (real_out) *real_out = real();
	int fd = fds.back();
	fds.pop_back();
	close_all();
	return fd;
}

bool snapshot_trusted_dir(const char *dir, std::string &why, std::string *real_out)
{
	int fd = walk_dir(dir, why, real_out);
	if (fd < 0) return false;
	close(fd);
	return true;
}

static int open_dir(const char *dir, std::string &why, std::string *real = NULL)
{
	return walk_dir(dir, why, real);
}

// A file for the owner: chown it if root creates it on the owner's behalf
static void give_to_owner(int fd)
{
	uid_t uid; gid_t gid;
	owner_ids(uid, gid);
	if (geteuid() == 0 && uid != 0)
		fchown(fd, uid, gid);
}

static int snap_dirfd = -1;		// snapshot directory (snapshots, screenshots)
static std::string snap_dir;	// its real path

// The snapshot directory's descriptor, for the sandbox's Landlock rule
// (docs/sandbox.md, "Snapshots"); -1 if there is none
int snapshot_dir_fd(void) { return snap_dirfd; }

/*
 *  The staging folder (sandbox review 3: "snapshot folder shared between a
 *  user's Macs"). A Mac's Landlock domain used to allow reading, writing,
 *  truncating and removing every file in its snapshot directory. That
 *  directory also holds the snapshots that clones map (MAP_PRIVATE: pages
 *  not yet copied still show later writes to the file) and, usually, the
 *  clones' deltas. So Mac code in one Mac could change another Mac's RAM
 *  while it ran, or its disk at the next start.
 *
 *  Now a Mac writes snapshots, screenshots and its own delta into a folder
 *  of its own inside the snapshot directory, .macbox-staging-INSTANCE, made
 *  here before the sandbox, and moves each finished file into the snapshot
 *  directory with renameat2(RENAME_NOREPLACE). Its Landlock domain has every
 *  file right in the staging folder but only "make a file" and "move a file
 *  in" (MAKE_REG, REFER) in the snapshot directory itself: it can add new
 *  names there, never write, truncate, replace or remove a file that is
 *  already there. A file name that exists is refused ("remove it first").
 *
 *  It could still add a file under a name a clone will use later (a delta
 *  that does not exist yet). So a delta (and a clone's PRAM next to it) is
 *  refused in any folder that has a staging folder in it: deltas go into a
 *  folder of their own (snapshot_open_private).
 */
static int stage_fd = -1;
#define STAGE_PREFIX ".macbox-staging-"

int snapshot_stage_fd(void) { return stage_fd; }

// The folders of every snapshot file this Mac uses (the snapshot directory,
// the restored snapshot's, the deltas' and the clone PRAM's), for the
// sandbox: none of them may be inside the Mac's share or state folder,
// where the Mac (and every other Mac with the same share) may write
// anything (MacboxSandboxInit). Descriptors, closed by the sandbox.
static std::vector<int> used_dirs;
static void note_dir(int dfd)
{
	int d = fcntl(dfd, F_DUPFD_CLOEXEC, 0);
	if (d >= 0) used_dirs.push_back(d);
}
std::vector<int> &snapshot_used_dirs(void) { return used_dirs; }

static bool open_stage(void)
{
	const char *inst = PrefsFindString("instance");
	std::string n = STAGE_PREFIX;
	for (const char *p = inst && *inst ? inst : "main"; *p; p++)
		n += isalnum((unsigned char)*p) || *p == '_' || *p == '-' ? *p : '-';
	mkdirat(snap_dirfd, n.c_str(), 0700);
	int fd = openat(snap_dirfd, n.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	uid_t uid; gid_t gid;
	owner_ids(uid, gid);
	struct stat st;
	const char *bad = NULL;
	if (fd < 0 || fstat(fd, &st) < 0 || !S_ISDIR(st.st_mode))
		bad = "not a folder (or a symbolic link)";
	else if (st.st_uid != uid && !(st.st_uid == 0 && geteuid() == 0 && uid != 0 && fchown(fd, uid, gid) == 0))
		bad = "belongs to another user";
	else if ((st.st_mode & 077) && fchmod(fd, 0700) < 0)
		bad = "cannot make it private";
	if (bad) {
		fprintf(stderr, "macbox: snapshot staging folder %s/%s: %s\n", snap_dir.c_str(), n.c_str(), bad);
		if (fd >= 0) close(fd);
		return false;
	}
	// Leftovers of an earlier run (a snapshot cut short): anything but folders
	int dd = fcntl(fd, F_DUPFD_CLOEXEC, 0);
	if (DIR *d = dd >= 0 ? fdopendir(dd) : NULL) {
		while (struct dirent *de = readdir(d)) {
			if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
			if (fstatat(fd, de->d_name, &st, AT_SYMLINK_NOFOLLOW) == 0 && !S_ISDIR(st.st_mode))
				unlinkat(fd, de->d_name, 0);
		}
		closedir(d);
	} else if (dd >= 0)
		close(dd);
	stage_fd = fd;
	return true;
}

// true if folder DFD holds a staging folder (some Mac can add files to it)
static bool has_stage(int dfd)
{
	int dd = fcntl(dfd, F_DUPFD_CLOEXEC, 0);
	DIR *d = dd >= 0 ? fdopendir(dd) : NULL;
	if (!d) { if (dd >= 0) close(dd); return true; }	// (cannot tell: as if it had)
	bool found = false;
	while (struct dirent *de = readdir(d))
		if (!strncmp(de->d_name, STAGE_PREFIX, sizeof STAGE_PREFIX - 1)) { found = true; break; }
	closedir(d);
	return found;
}

// A new file NAME in the snapshot directory: made in the staging folder and
// moved in without replacing anything. Returns a read-write descriptor.
static int stage_new_file(const std::string &name, std::string &why)
{
	if (stage_fd < 0) { why = "no staging folder"; return -1; }
	unlinkat(stage_fd, name.c_str(), 0);
	int fd = openat(stage_fd, name.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0) { why = strerror(errno); return -1; }
	if (renameat2(stage_fd, name.c_str(), snap_dirfd, name.c_str(), RENAME_NOREPLACE) < 0) {
		int e = errno;
		why = e == EEXIST ? "exists in the snapshot directory (a Mac never replaces files there: remove it first)" : strerror(e);
		close(fd);
		unlinkat(stage_fd, name.c_str(), 0);
		return -1;
	}
	give_to_owner(fd);
	return fd;
}

int snapshot_open_private(const char *path, bool create_new, std::string &why)
{
	std::string dir, base;
	split_path(path, dir, base);
	if (base.empty() || base == "." || base == "..") { why = "not a file name"; return -1; }
	// A file in the snapshot directory (the origin's delta after a
	// snapshot): a new file through the staging folder (see open_stage).
	// Under the sandbox a new walk from "/" would need Landlock's
	// read-directory right on every folder on the way, and in the Mac's
	// mount namespace /tmp is another folder (docs/sandbox.md, "Snapshots")
	if (snap_dirfd >= 0 && dir == snap_dir) {
		if (!create_new) { why = "is in the snapshot directory: keep deltas in a folder of their own"; return -1; }
		return stage_new_file(base, why);
	}
	int dfd = open_dir(dir.c_str(), why);
	if (dfd < 0) return -1;
	// Not where a Mac can add files: it could leave a delta there for a
	// clone that has not been started yet (see open_stage)
	if (has_stage(dfd)) {
		why = "is in a snapshot directory (it has a " STAGE_PREFIX "* folder: a Mac that takes snapshots or "
		      "screenshots there can add files to it); keep deltas in a folder of their own";
		close(dfd);
		return -1;
	}
	note_dir(dfd);
	int fd = openat(dfd, base.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	bool created = fd >= 0;
	if (fd < 0 && errno == EEXIST && !create_new)
		fd = openat(dfd, base.c_str(), O_RDWR | O_NOFOLLOW | O_CLOEXEC);
	int err = errno;
	close(dfd);
	if (fd < 0) { why = strerror(err); if (err == ELOOP) why += " (a symbolic link)"; return -1; }
	if (created) {
		give_to_owner(fd);
		return fd;
	}
	uid_t uid; gid_t gid;
	owner_ids(uid, gid);
	struct stat st;
	if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_nlink != 1 || st.st_uid != uid) {
		why = "exists and is not a regular file of the user's own with one link";
		close(fd);
		return -1;
	}
	if (st.st_mode & 077)
		fchmod(fd, st.st_mode & 0700);
	return fd;
}

// A file macbox only reads and trusts (a snapshot): owner or root, nobody
// else may write it or its directory
static int open_trusted(const char *path, std::string &why)
{
	std::string dir, base;
	split_path(path, dir, base);
	int dfd = open_dir(dir.c_str(), why);
	if (dfd < 0) return -1;
	note_dir(dfd);
	int fd = openat(dfd, base.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	int err = errno;
	close(dfd);
	if (fd < 0) { why = strerror(err); if (err == ELOOP) why += " (a symbolic link)"; return -1; }
	uid_t uid; gid_t gid;
	owner_ids(uid, gid);
	struct stat st;
	if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) why = "not a regular file";
	else if (st.st_uid != uid && st.st_uid != 0) why = "belongs to another user (uid " + std::to_string(st.st_uid) + ")";
	else if (st.st_mode & 022) why = "can be written by other users";
	else if (st.st_nlink != 1) why = "has more than one link";
	else return fd;
	close(fd);
	return -1;
}


/*
 *  Restore, phase A (before RAM/scratch/screen are mapped and InitAll)
 */

static int snap_fd = -1;
static snap_header snap_hdr;
static uint8 *snap_state;		// state area (anonymous mmap, low)
static size_t snap_state_map;
static std::vector<snap_chunk> chunks;
static uint32 fb_addr, fb_len, fb_x, fb_y, fb_bpp, fb_bpr;
static uint32 scratch_addr;
static int ctl_fd = -1;
static std::string save_name;	// --snapshot-save: its name in there

static bool find_chunk(const char *tag, SnapReader &r)
{
	for (size_t i = 0; i < chunks.size(); i++)
		if (!memcmp(chunks[i].tag, tag, 4)) { r = SnapReader(snap_state + chunks[i].off, chunks[i].len); return true; }
	r = SnapReader();
	return false;
}

bool snapshot_fb_fixed(uint32 &addr, uint32 &len, uint32 &x, uint32 &y, uint32 &bpp, uint32 &bpr)
{
	if (!opt_restore) return false;
	addr = fb_addr; len = fb_len; x = fb_x; y = fb_y; bpp = fb_bpp; bpr = fb_bpr;
	return true;
}

void *snapshot_scratch_addr(void) { return opt_restore ? (void *)scratch_addr : NULL; }

static bool reserve(uint32 addr, uint32 len, const char *what)
{
	void *p = mmap((void *)addr, len, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
	if (p == (void *)addr) return true;
	if (p != MAP_FAILED) munmap(p, len);	// old kernel: hint not honoured
	fprintf(stderr, "macbox: restore: cannot reserve %s at 0x%08x (%u KB): %s\n", what, addr, len >> 10,
	        p == MAP_FAILED ? strerror(errno) : "address taken");
	FILE *f = fopen("/proc/self/maps", "r");	// what is in the way
	char line[256];
	while (f && fgets(line, sizeof line, f)) {
		unsigned long lo, hi;
		if (sscanf(line, "%lx-%lx", &lo, &hi) == 2 && lo < addr + len && hi > addr)
			fprintf(stderr, "  in the way: %s", line);
	}
	if (f) fclose(f);
	return false;
}

static bool load_snapshot(void)
{
	std::string why;
	snap_fd = open_trusted(opt_restore, why);
	if (snap_fd < 0) {
		fprintf(stderr, "macbox: restore: refusing %s: %s\n"
		        "  (a snapshot runs as code: it must belong to you or root, in a directory only you or root can write)\n",
		        opt_restore, why.c_str());
		return false;
	}
	struct stat st;
	uint8 raw[sizeof(snap_header)];
	if (fstat(snap_fd, &st) < 0 || !read_full(snap_fd, raw, st.st_size < (off_t)sizeof raw ? 0 : sizeof raw, 0)) {
		fprintf(stderr, "macbox: restore: %s: cannot read the header\n", opt_restore);
		return false;
	}
	snap_header &h = snap_hdr;
	const char *e = snap_header_check(raw, st.st_size, h);
	if (e) {
		fprintf(stderr, "macbox: restore: %s: %s\n", opt_restore, e);
		return false;
	}
	// The state holds the screen pixels (hundreds of KB): a malloc that size
	// is an mmap in the top-down area, where the origin had its frame
	// buffer. Put it low (above Mac RAM) so the frame buffer and scratch
	// addresses can still be reserved. state_len is at most SNAP_STATE_MAX.
	snap_state_map = (h.state_len + 4095) & ~(size_t)4095;
	void *sp = mmap((void *)0x40000000, snap_state_map, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	snap_state = sp == MAP_FAILED ? NULL : (uint8 *)sp;
	if (!snap_state || !read_full(snap_fd, snap_state, h.state_len, h.state_off) ||
	    snapshot_crc32(0, snap_state, h.state_len) != h.state_crc) {
		fprintf(stderr, "macbox: restore: %s: device state damaged (CRC)\n", opt_restore);
		return false;
	}
	if ((e = snap_parse_chunks(snap_state, h.state_len, chunks)) != NULL ||
	    (e = snap_validate(h, snap_state, chunks, NULL)) != NULL) {
		fprintf(stderr, "macbox: restore: %s: invalid snapshot: %s\n", opt_restore, e);
		return false;
	}
	// Bindings that can be checked before init
	uint8 id[20];
	get_build_id(id);
	if (memcmp(id, h.build_id, 20)) {
		fprintf(stderr, "macbox: restore: snapshot was taken by another macbox build\n");
		return false;
	}
	uint32 rs = 0, rc = 0, r64 = 0;
	if (!rom_ident(rs, rc, r64) || rs != h.rom_size || rc != h.rom_checksum || r64 != h.rom_crc64k) {
		fprintf(stderr, "macbox: restore: ROM differs from the snapshot's (size %u/%u, checksum %08x/%08x)\n",
		        rs, h.rom_size, rc, h.rom_checksum);
		return false;
	}
	SnapReader r;
	find_chunk("BIND", r);
	std::string want = r.str(), have = prefs_binding();
	if (want != have) {
		fprintf(stderr, "macbox: restore: prefs differ from the snapshot's.\n  snapshot:\n%s  now:\n%s", want.c_str(), have.c_str());
		return false;
	}
	find_chunk("SCRN", r);		// validated: snapshot_format.cpp check_screen
	fb_addr = r.u32(); fb_len = r.u32(); fb_x = r.u32(); fb_y = r.u32(); fb_bpp = r.u32(); fb_bpr = r.u32();
	find_chunk("SCRA", r);
	scratch_addr = r.u32();
	return !r.bad;
}

// The control FIFO: the owner's own, mode 0600, in a trusted directory.
// An existing path that is anything else is refused, not replaced.
static bool open_ctl(void)
{
	std::string dir, base, why;
	split_path(opt_ctl, dir, base);
	int dfd = open_dir(dir.c_str(), why);
	if (dfd < 0) {
		fprintf(stderr, "macbox: control FIFO %s: %s\n", opt_ctl, why.c_str());
		return false;
	}
	struct stat st;
	if (fstatat(dfd, base.c_str(), &st, AT_SYMLINK_NOFOLLOW) < 0) {
		if (errno != ENOENT || mkfifoat(dfd, base.c_str(), 0600) < 0) {
			fprintf(stderr, "macbox: cannot create control FIFO %s: %s\n", opt_ctl, strerror(errno));
			close(dfd);
			return false;
		}
		uid_t uid; gid_t gid;
		owner_ids(uid, gid);
		if (geteuid() == 0 && uid != 0)
			fchownat(dfd, base.c_str(), uid, gid, AT_SYMLINK_NOFOLLOW);
	}
	// Check what the name refers to through an O_PATH descriptor first (no
	// open side effects, even as root), and only then open that very inode
	// for reading and writing through /proc/self/fd: the user who owns the
	// directory cannot swap the name between the check and the open.
	int pfd = openat(dfd, base.c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC);
	int err = errno;
	close(dfd);
	uid_t uid; gid_t gid;
	owner_ids(uid, gid);
	const char *bad = NULL;
	if (pfd < 0)
		bad = strerror(err);
	else if (fstat(pfd, &st) < 0 || !S_ISFIFO(st.st_mode) || st.st_uid != uid || (st.st_mode & 077))
		bad = "it is not";
	else {
		char proc[64];
		snprintf(proc, sizeof proc, "/proc/self/fd/%d", pfd);
		ctl_fd = open(proc, O_RDWR | O_NONBLOCK | O_CLOEXEC);
		if (ctl_fd < 0)
			bad = strerror(errno);
	}
	if (pfd >= 0) close(pfd);
	if (bad) {
		fprintf(stderr, "macbox: refusing control FIFO %s: it must be a FIFO of uid %u with mode 0600 (%s)\n",
		        opt_ctl, (unsigned)uid, bad);
		if (ctl_fd >= 0) close(ctl_fd);
		ctl_fd = -1;
		return false;
	}
	printf("macbox: control FIFO %s\n", opt_ctl);
	return true;
}

// A target for "snapshot NAME" / "screenshot NAME": a plain name, or a path
// whose directory is the snapshot directory
static bool target_name(const char *arg, std::string &name)
{
	std::string dir, base;
	split_path(arg, dir, base);
	if (base.empty() || base == "." || base == ".." || base[0] == '.')
		return false;
	if (strchr(arg, '/')) {
		char *real = realpath(dir.c_str(), NULL);
		bool same = real && snap_dir == real;
		free(real);
		if (!same) return false;
	}
	name = base;
	return true;
}

// Write a new file in the snapshot directory: a temporary name created with
// O_EXCL in this Mac's staging folder, then moved to NAME in the snapshot
// directory without replacing anything (renameat2 RENAME_NOREPLACE: an
// existing NAME, link or not, gives EEXIST; see open_stage)
struct dir_file {
	std::string name, tmp;
	int fd;
	dir_file() : fd(-1) {}
	bool create(const std::string &n) {
		name = n;
		if (stage_fd < 0) { errno = ENOENT; return false; }
		struct stat st;
		if (fstatat(snap_dirfd, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) { errno = EEXIST; return false; }
		static unsigned seq;
		char t[64];
		snprintf(t, sizeof t, ".new.%u.%u", (unsigned)getpid(), ++seq);
		tmp = std::string(t);
		fd = openat(stage_fd, tmp.c_str(), O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
		return fd >= 0;
	}
	bool commit(void) {
		if (renameat2(stage_fd, tmp.c_str(), snap_dirfd, name.c_str(), RENAME_NOREPLACE) < 0) { int e = errno; abort_(); errno = e; return false; }
		return true;
	}
	void abort_(void) { unlinkat(stage_fd, tmp.c_str(), 0); }
};

// A clone (--restore) runs alongside the origin and other clones of the
// same prefs: give it its own instance ("main" with --overlay a.delta:
// "main-a"), so that the sandbox's lock, cgroup, state folder and Remote
// Toolbox socket are its own (docs/sandbox.md, "Snapshots")
void snapshot_clone_instance(void)
{
	// (an installation's first launch and an in-place restore are that
	// installation's own Mac, not a clone beside it)
	if (!opt_restore || !opt_overlay || install_restore || opt_in_place)
		return;
	const char *inst = PrefsFindString("instance");
	std::string dir, base, name = inst && *inst ? inst : "main";
	split_path(opt_overlay, dir, base);
	if (base.size() > 6 && base.compare(base.size() - 6, 6, ".delta") == 0)
		base.erase(base.size() - 6);
	name += "-";
	for (size_t i = 0; i < base.size(); i++)
		name += isalnum((unsigned char)base[i]) || base[i] == '_' ? base[i] : '-';
	if (name.size() > 32)
		name.erase(32);
	PrefsReplaceString("instance", name.c_str());
	printf("macbox: clone of a snapshot: instance %s\n", name.c_str());
}

bool snapshot_early_init(void)
{
	if (!active)
		return true;
	uid_t ou; gid_t og;
	owner_ids(ou, og);			// now, before the sandbox (see owner_ids)
	uint32 rs, rc, r64;
	rom_ident(rs, rc, r64);			// now, while still root (cached)
	if (opt_save || opt_ctl) {
		// The snapshot directory: --snapshot-dir, else where --snapshot-save
		// or the FIFO is
		std::string d, b, why;
		if (opt_dir) d = opt_dir;
		else split_path(opt_save ? opt_save : opt_ctl, d, b);
		snap_dirfd = open_dir(d.c_str(), why, &snap_dir);
		if (snap_dirfd < 0) {
			fprintf(stderr, "macbox: snapshot directory %s: %s\n", d.c_str(), why.c_str());
			return false;
		}
		if (opt_save && !target_name(opt_save, save_name)) {
			fprintf(stderr, "macbox: --snapshot-save %s: must be a file name in the snapshot directory %s\n", opt_save, snap_dir.c_str());
			return false;
		}
		printf("macbox: snapshot directory %s\n", snap_dir.c_str());
		note_dir(snap_dirfd);
		if (!open_stage())
			return false;
	}
	if (opt_ctl && !open_ctl())
		return false;
	// --snapshot-save alone writes the base disks until the snapshot. With
	// --overlay the cold boot writes a delta instead, which the snapshot
	// freezes into a layer for its clones (app Macs, docs/app-macs.md).
	if (opt_save && opt_restore) {
		fprintf(stderr, "macbox: --snapshot-save cannot be combined with --restore (a snapshot of a clone is not supported)\n");
		return false;
	}
	// In place: the snapshot's disks are the deltas of this cold boot, left
	// as they are when the Mac exits at the snapshot (no layer is written)
	if (opt_in_place && !opt_restore && (!opt_save || !opt_exit || !opt_overlay || opt_ctl)) {
		fprintf(stderr, "macbox: --snapshot-in-place needs --snapshot-save, --snapshot-exit and --overlay (and no --snapshot-ctl)\n");
		return false;
	}
	if (opt_in_place && opt_restore && install_restore) {
		fprintf(stderr, "macbox: --restore-in-place and --restore-install exclude each other\n");
		return false;
	}
	if (opt_when == WHEN_APP && !appmac_name()) {
		fprintf(stderr, "macbox: --snapshot-when app needs the startupapp pref\n");
		return false;
	}
	if (opt_restore) {
		if (!opt_overlay) {
			fprintf(stderr, "macbox: --restore needs --overlay DELTA (the snapshot's disks are frozen)\n");
			return false;
		}
		if (!load_snapshot())
			return false;
		// Reserve the screen and scratch addresses before anything else can
		// land there; VideoInit and main map over these reservations.
		if (!reserve(fb_addr & ~4095, fb_len, "the screen") || !reserve(scratch_addr, SCRATCH_SIZE, "ScratchMem"))
			return false;
		overlay_set_snapshot_id(snap_hdr.snap_id, opt_in_place);
		// Each clone keeps its PRAM next to its delta. Create it 0600 now
		// (SaveXPRAM opens it later without O_NOFOLLOW and with mode 0666).
		// In place, the Mac is its installation's own: its PRAM stays in
		// the state folder (user_macbox.cpp).
		if (!opt_in_place) {
			xpram_name = std::string(opt_overlay) + ".xpram";
			std::string why;
			int fd = snapshot_open_private(xpram_name.c_str(), false, why);
			if (fd < 0) {
				fprintf(stderr, "macbox: restore: PRAM file %s: %s\n", xpram_name.c_str(), why.c_str());
				return false;
			}
			close(fd);
		}
	}
	// Disks: the overlay layer claims them when needed. Without any of
	// these options nothing is registered and the disk path is unchanged.
	bool passthrough = !opt_restore && !opt_overlay && (opt_save || opt_ctl);
	if (opt_restore || opt_overlay || passthrough) {
		const char *d;
		for (int i = 0; (d = PrefsFindString("disk", i)) != NULL; i++) {
			if (*d == '*') d++;
			char delta[1024];
			if (i == 0) snprintf(delta, sizeof delta, "%s", opt_overlay ? opt_overlay : "");
			else snprintf(delta, sizeof delta, "%s.%d", opt_overlay ? opt_overlay : "", i);
			overlay_register(i, d, delta, passthrough);
		}
		if (!overlay_preopen_deltas())
			return false;
	}
	// A clone of a snapshot whose origin ran on a delta: its layers, next
	// to the snapshot, trusted like it (the DSKB chunk says which disks
	// need one; overlay_check_base)
	if (opt_restore) {
		for (int i = 0; PrefsFindString("disk", i); i++) {
			std::string lp = std::string(opt_restore) + ".layer" + (i ? "." + std::to_string(i) : "");
			struct stat st;
			if (lstat(lp.c_str(), &st) < 0 && errno == ENOENT)
				continue;
			std::string why;
			int fd = open_trusted(lp.c_str(), why);
			if (fd < 0) {
				fprintf(stderr, "macbox: restore: refusing the layer %s: %s\n", lp.c_str(), why.c_str());
				return false;
			}
			overlay_set_layer(i, fd);
		}
	}
	return true;
}


/*
 *  Save
 */

struct out_chunk { char tag[4]; SnapBuf b; };

// Floppy images: their identity (path, present, size, mtime, CRCs). The
// snapshot refuses a writable floppy (SonySnapshotSave), so a floppy is
// frozen like a base disk; a restore checks it is still the same medium.
static bool floppy_idents(SnapBuf *save, SnapReader *check)
{
	uint32 n = 0;
	while (PrefsFindString("floppy", n)) n++;
	if (save) save->u32(n);
	else if (check->u32() != n) {
		fprintf(stderr, "macbox: restore: the snapshot has another number of floppy drives\n");
		return false;
	}
	for (uint32 i = 0; i < n; i++) {
		const char *path = PrefsFindString("floppy", i);
		if (*path == '*') path++;
		base_ident id;
		memset(&id, 0, sizeof id);
		bool present = false;
		int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
		if (fd >= 0) {
			struct stat st;
			uint64 size = 0;
			if (fstat(fd, &st) == 0)
				size = S_ISREG(st.st_mode) ? st.st_size : (ioctl(fd, BLKGETSIZE64, &size) == 0 ? size : 0);
			present = size > 0 && overlay_ident_fd(fd, 0, size, id);
			close(fd);
		}
		if (save) {
			save->str(path); save->u8(present); save->put(&id, sizeof id);
			continue;
		}
		std::string want_path = check->str();
		bool want_present = check->u8();
		base_ident want;
		check->get(&want, sizeof want);
		if (check->bad || want_path != path || want_present != present || memcmp(&want, &id, sizeof id)) {
			fprintf(stderr, "macbox: restore: floppy %s differs from the snapshot's\n", path);
			return false;
		}
	}
	return true;
}

static bool save_all(std::vector<out_chunk> &out, M68kRegisters *r, uint16 saved_sr)
{
	struct { const char *tag; bool (*fn)(SnapBuf &); } devs[] = {
		{"DISK", DiskSnapshotSave}, {"SONY", SonySnapshotSave}, {"CDRM", CDROMSnapshotSave},
		{"TIME", TimerSnapshotSave}, {"ADB ", ADBSnapshotSave}, {"VIDE", VideoSnapshotSave},
		{"SCRN", ScreenSnapshotSave}, {"ETHR", EtherSnapshotSave}, {"EXTF", ExtFSSnapshotSave},
		{"AUDI", AudioSnapshotSave},
	};
	out.resize(0);
	out.reserve(32);		// references into out stay valid
	#define ADD(t) do { out.push_back(out_chunk()); memcpy(out.back().tag, t, 4); } while (0)

	ADD("CPU ");
	SnapBuf &cpu = out.back().b;
	cpu.u32((uint32)r);
	cpu.u16(saved_sr);
	cpu.u32(macbox_vcpu.vbr); cpu.u32(macbox_vcpu.alt_sp);
	uint8 fpu[FPU_STATE];
	macbox_fpu_save(fpu);
	cpu.put(fpu, sizeof fpu);
	cpu.put(r, 70);		// the register block itself (also in RAM; for the log)

	ADD("IRQF");		// interrupt sources pending at the safe point
	out.back().b.u32(InterruptFlags);

	ADD("BIND");
	out.back().b.str(prefs_binding().c_str());

	ADD("XPRM");
	out.back().b.put(XPRAM, XPRAM_SIZE);

	ADD("SCRA");
	uint8 *sbase = ScratchMem - SCRATCH_SIZE / 2;
	out.back().b.u32((uint32)sbase);
	out.back().b.put(sbase, SCRATCH_SIZE);

	for (size_t i = 0; i < sizeof devs / sizeof devs[0]; i++) {
		ADD(devs[i].tag);
		if (!devs[i].fn(out.back().b))
			return false;
	}
	ADD("PTY ");		// .LinuxPTY: refuses while a terminal session is open
	if (!PtySnapshotSave(out.back().b))
		return false;
	ADD("RTB ");		// Remote Toolbox: refuses while a client or request is active
	if (!RtbSnapshotSave(out.back().b))
		return false;
	ADD("PVSR");		// paravirtual SR: the ROM's JMPs need the same trampolines
	{
		uint32 act, base, used, crc;
		PvsrSnapshotIdent(act, base, used, crc);
		SnapBuf &b = out.back().b;
		b.u32(act); b.u32(base); b.u32(used); b.u32(crc);
	}

	ADD("SERD");
	for (int i = 0; i < 2; i++) {
		SERDPort *p = the_serd_port[i];
		if (p && p->is_open && (p->read_pending || p->write_pending)) {	// flags are uninitialised until open
			snapshot_refusal = "a serial port read or write is pending";
			return false;
		}
		SnapBuf &b = out.back().b;
		b.u8(p != NULL);
		if (!p) continue;
		bool o = p->is_open;		// the done flags are uninitialised until the port opens
		b.u8(o); b.u8(p->cum_errors); b.u8(o && p->read_done); b.u8(o && p->write_done);
		b.u32(p->input_dt); b.u32(p->output_dt);
	}

	ADD("UPTM");
	uint32 hi, lo;
	Microseconds(hi, lo);
	out.back().b.u64(((uint64)hi << 32) | lo);

	ADD("DSKB");
	int n = 0;
	while (PrefsFindString("disk", n)) n++;
	out.back().b.u32(n);
	for (int i = 0; i < n; i++)
		if (!overlay_check_base(i, &out.back().b, NULL))
			return false;

	ADD("FLPB");
	if (!floppy_idents(&out.back().b, NULL))
		return false;
	#undef ADD
	return true;
}

// Write the snapshot file NAME in the snapshot directory: header, state
// chunks, RAM image (zero pages as holes). Mode 0600: it holds all Mac RAM.
static bool write_snapshot(const std::string &name, std::vector<out_chunk> &chunks_out, uint64 snap_id)
{
	double t0 = mono_now();
	const char *path = name.c_str();
	dir_file out;
	if (!out.create(name)) {
		fprintf(stderr, "macbox: snapshot: %s/%s: %s\n", snap_dir.c_str(), name.c_str(),
		        errno == EEXIST ? "exists (a Mac never replaces files in the snapshot directory: remove it first)" : strerror(errno));
		return false;
	}
	int fd = out.fd;

	snap_header h;
	memset(&h, 0, sizeof h);
	memcpy(h.magic, SNAP_MAGIC, 8);
	h.version = SNAP_VERSION;
	h.header_size = sizeof h;
	h.snap_id = snap_id;
	h.created = time(NULL);
	h.state_off = 4096;

	// State area
	SnapBuf st;
	// Reserve the complete serialized state once. Growing past the screen
	// chunk used to allocate and copy another full screen on small machines.
	size_t state_bytes = 0;
	for (const auto &chunk : chunks_out)
		state_bytes += 8 + ((chunk.b.v.size() + 3) & ~size_t(3));
	if (state_bytes <= SNAP_STATE_MAX) st.v.reserve(state_bytes);
	for (size_t i = 0; i < chunks_out.size(); i++) {
		uint32 n = chunks_out[i].b.v.size();
		st.put(chunks_out[i].tag, 4);
		st.u32(n);
		if (n) st.put(&chunks_out[i].b.v[0], n);
		static const uint8 zero[4] = {0};
		st.put(zero, ((n + 3) & ~3) - n);
	}
	// Serialization consumes the device buffers. Release the extra copy of
	// the screen before allocating or touching pages in the RAM image.
	chunks_out.clear();
	h.state_len = st.v.size();
	h.state_crc = snapshot_crc32(0, &st.v[0], st.v.size());
	h.ram_off = (h.state_off + h.state_len + 4095) & ~(uint64)4095;
	h.ram_len = RAMSize + ROM_AREA;
	h.ram_size = RAMSize;
	// The restore validates every chunk; check the same here so a layout
	// mismatch between a device's save code and snapshot_format.cpp shows
	// at once instead of as a snapshot that cannot be restored
	std::vector<snap_chunk> parsed;
	const char *e = st.v.size() > SNAP_STATE_MAX ? "state area too large" : snap_parse_chunks(&st.v[0], st.v.size(), parsed);
	if (!e) e = snap_validate(h, &st.v[0], parsed, NULL);
	if (e) {
		fprintf(stderr, "macbox: snapshot: the saved state does not validate: %s\n", e);
		close(fd);
		out.abort_();
		return false;
	}
	bool ok = write_full(fd, &st.v[0], st.v.size(), h.state_off);
	std::vector<uint8_t>().swap(st.v);

	const double state_done = mono_now();
	// RAM + ROM area: skip zero pages, batch runs of non-zero pages
	uint64 s1 = 0, s2 = 0;
	uint32 nonzero = 0, run_start = 0, run_len = 0;
	for (uint32 a = 0; ok && a < h.ram_len; a += 4096) {
		const uint32 *w = (const uint32 *)a;
		// desk's Opening dialog: pages so far (it sends four a second)
		if (!(a & 0x3ffff)) DeskLaunchProgress(DESK_LS_SNAPSHOT, a >> 12, h.ram_len >> 12);
		if (snapshot_page(w, s1, s2)) {
			nonzero++;
			if (run_len && run_start + run_len == a && run_len < 256 * 1024)
				run_len += 4096;
			else {
				if (run_len) ok = write_mac(fd, run_start, run_len, h.ram_off + run_start);
				run_start = a; run_len = 4096;
			}
		}
	}
	if (ok && run_len) ok = write_mac(fd, run_start, run_len, h.ram_off + run_start);
	ok = ok && ftruncate64(fd, h.ram_off + h.ram_len) == 0;
	h.ram_sum = s1 ^ (s2 << 32) ^ (s2 >> 32);
	h.rom_size = 0;
	rom_ident(h.rom_size, h.rom_checksum, h.rom_crc64k);
	get_build_id(h.build_id);
	h.cpu_type = CPUType;
	h.pages_nonzero = nonzero;
	std::string app = cur_app_name();
	strncpy(h.app, app.c_str(), sizeof h.app - 1);
	h.crc = 0;
	h.crc = snapshot_crc32(0, &h, sizeof h);
	const double ram_done = mono_now();
	ok = ok && write_full(fd, &h, sizeof h, 0) && fsync(fd) == 0;
	close(fd);
	if (!ok) {
		fprintf(stderr, "macbox: snapshot: writing %s failed: %s\n", path, strerror(errno));
		out.abort_();
		return false;
	}
	if (!out.commit()) {
		fprintf(stderr, "macbox: snapshot: cannot rename it to %s/%s: %s\n", snap_dir.c_str(), path, strerror(errno));
		return false;
	}
	printf("macbox: snapshot phases (ms): state %u, RAM and ROM %u, header and sync %u\n",
	       (unsigned)((state_done-t0)*1000), (unsigned)((ram_done-state_done)*1000),
	       (unsigned)((mono_now()-ram_done)*1000));
	printf("macbox: snapshot %016llx written to %s/%s in %.2f s: RAM+ROM %u KB (%u KB non-zero), state %u bytes, front app \"%s\"\n",
	       (unsigned long long)snap_id, snap_dir.c_str(), path, mono_now() - t0, (unsigned)(h.ram_len >> 10), nonzero * 4,
	       (unsigned)h.state_len, h.app);
	return true;
}

static uint64 new_snap_id(void)
{
	uint64 id = 0;
	int fd = open("/dev/urandom", O_RDONLY);
	if (fd >= 0) { read(fd, &id, sizeof id); close(fd); }
	if (!id) id = ((uint64)time(NULL) << 32) ^ getpid() ^ (uint64)(mono_now() * 1e6);
	return id;
}

static bool take_snapshot(M68kRegisters *r, const std::string &name, bool exit_after)
{
	snapshot_refusal = NULL;
	snapshot_refusal_final = false;
	uint16 saved_sr = ReadMacInt16((uint32)r - 2);	// EmulOpTrampoline's saved virtual SR
	if (saved_sr & 0x0700) { snapshot_refusal = "interrupts masked at the idle point"; return false; }
	if (!HasMacStarted()) { snapshot_refusal = "Mac OS has not started"; return false; }
	if ((uint32)r >= RAMSize) { snapshot_refusal = "registers not on the Mac stack"; return false; }
	// Either every disk still writes its base (the snapshot freezes the
	// bases and the origin goes on on a new delta), or every disk is on the
	// delta of a cold boot (its contents become the snapshot's layer; the
	// origin goes on on that same delta)
	bool layered = !overlay_all_passthrough();
	if (layered && !overlay_all_layerable()) {
		snapshot_refusal = "the disks are on a copy-on-write delta (snapshot of a clone, or a second snapshot): not supported";
		return false;
	}
	// Every file this snapshot makes must be new: a Mac never replaces a file
	// in the snapshot directory (open_stage). Checked now, before anything is
	// written, so that the origin does not have to exit after the snapshot.
	if (opt_in_place && (!layered || !exit_after)) {
		snapshot_refusal = "an in-place snapshot needs every disk on a cold boot's delta and --snapshot-exit";
		snapshot_refusal_final = true;
		return false;
	}
	{
		struct stat st;
		std::vector<std::string> names(1, name);
		for (int i = 0; PrefsFindString("disk", i); i++)
			if (layered && opt_in_place)
				;
			else if (layered)
				names.push_back(i == 0 ? name + ".layer" : name + ".layer." + std::to_string(i));
			else if (!exit_after)
				names.push_back(i == 0 ? name + ".origin.delta" : name + ".origin.delta." + std::to_string(i));
		for (size_t i = 0; i < names.size(); i++)
			if (fstatat(snap_dirfd, names[i].c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
				static std::string why;
				why = names[i] + " exists in the snapshot directory (a Mac never replaces files there: remove it first)";
				snapshot_refusal = why.c_str();
				return false;
			}
	}
	double t0 = mono_now();
	std::vector<out_chunk> out;
	if (!save_all(out, r, saved_sr))
		return false;
	if (!overlay_sync_bases()) { snapshot_refusal = "disk sync failed"; return false; }
	uint64 id = new_snap_id();
	// In place: the deltas carry the snapshot's id before the snapshot
	// exists. Nothing writes them again before the exit below.
	if (opt_in_place && !overlay_stamp_deltas(id)) {
		fprintf(stderr, "macbox: snapshot: cannot mark the disks for an in-place snapshot: %s\n", strerror(errno));
		snapshot_refusal = "write failed";
		return false;
	}
	// Layers first: a snapshot without its layers is refused by its clones
	for (int i = 0; layered && !opt_in_place && PrefsFindString("disk", i); i++) {
		dir_file f;
		std::string ln = i == 0 ? name + ".layer" : name + ".layer." + std::to_string(i);
		uint32 blocks = 0;
		double tl = mono_now();
		bool ok = f.create(ln) && overlay_write_layer(i, f.fd, id, &blocks);
		if (f.fd >= 0) close(f.fd);
		ok = ok ? f.commit() : (f.abort_(), false);
		if (!ok) {
			fprintf(stderr, "macbox: snapshot: cannot write the layer %s/%s: %s\n", snap_dir.c_str(), ln.c_str(), strerror(errno));
			snapshot_refusal = "write failed";
			return false;
		}
		printf("macbox: snapshot: disk %d layer %s/%s: %u blocks (%u KB) in %.2f s\n", i, snap_dir.c_str(), ln.c_str(),
		       blocks, blocks / 2, mono_now() - tl);
	}
	if (!write_snapshot(name, out, id)) { snapshot_refusal = "write failed"; return false; }
	printf("macbox: snapshot taken %.3f s after start (save %.2f s), registers at %08x, pc %08x, sr %04x\n",
	       t0 - t_start, mono_now() - t0, (unsigned)(uint32)r, (unsigned)ReadMacInt32((uint32)r + 66), saved_sr);
	if (exit_after) {
		printf("macbox: exiting after the snapshot (--snapshot-exit)\n");
		MacboxQuit(MACBOX_EXIT_RESTART);	// a normal end (QuitEmulator() is a fatal error)
	}
	if (layered) {
		printf("macbox: continuing on the same delta (it holds what the layer holds)\n");
		return true;
	}
	// Keep running, but the base disks are frozen now: continue on a delta
	std::string od = snap_dir + "/" + name + ".origin.delta";
	if (!overlay_switch_to_delta(od.c_str(), id)) {
		fprintf(stderr, "macbox: cannot switch to %s after the snapshot; exiting to keep the base frozen\n", od.c_str());
		MacboxQuit(MACBOX_EXIT_FATAL);
	}
	return true;
}


/*
 *  The idle safe point (every SynchIdleTime EMUL_OP)
 */

static bool restored, restored_logged, finder_logged, app_logged;
static double finder_since, app_since;
static std::string pending_path;		// a name in the snapshot directory
static bool pending_exit, auto_done;
static const char *last_refusal;

// The temporary Mac taking the initial app snapshot never owns the
// desktop. If writing fails it continues as a regular interactive Mac.
bool snapshot_preparing_app(void)
{
	return opt_save && opt_exit && (!auto_done || !pending_path.empty());
}

static void ctl_poll(M68kRegisters *r)
{
	static char buf[1024];
	static int have;
	ssize_t n = read(ctl_fd, buf + have, sizeof buf - 1 - have);
	if (n <= 0) return;
	have += n;
	buf[have] = 0;
	char *nl;
	while ((nl = strchr(buf, '\n')) != NULL) {
		*nl = 0;
		char cmd[32] = "", arg[900] = "";
		sscanf(buf, "%31s %899s", cmd, arg);
		if (!strncmp(buf, "open ", 5)) {
			// open REL: a document of the shared folder in an app Mac's
			// application (opendoc_macbox.cpp); the name may have spaces
			extern void OpenDocQueue(const char *rel, const char *from);
			OpenDocQueue(buf + 5, "control FIFO");
			cmd[0] = arg[0] = 0;		// (nothing more to do below)
		}
		std::string name;
		bool is_snap = !strcmp(cmd, "snapshot") || !strcmp(cmd, "snapshot-exit");
		if ((is_snap || !strcmp(cmd, "screenshot")) && (!*arg || !target_name(arg, name))) {
			printf("macbox: control: %s %s: refused: give a file name in the snapshot directory %s\n",
			       cmd, arg, snap_dir.c_str());
		} else if (is_snap) {
			pending_path = name;
			pending_exit = !strcmp(cmd, "snapshot-exit");
			printf("macbox: control: %s %s\n", cmd, name.c_str());
		} else if (!strcmp(cmd, "screenshot")) {
			dir_file f;
			bool ok = f.create(name);
			if (ok) {
				ok = ScreenSnapshotPPM(f.fd);		// closes the fd
				ok = ok ? f.commit() : (f.abort_(), false);
			}
			printf("macbox: control: screenshot %s/%s: %s\n", snap_dir.c_str(), name.c_str(), ok ? "ok" : strerror(errno));
		} else if (!strcmp(cmd, "quit")) {
			printf("macbox: control: quit\n");
			MacboxQuit(MACBOX_EXIT_RESTART);	// a normal end
		} else if (*cmd)
			printf("macbox: control: unknown command \"%s\"\n", cmd);
		have -= nl + 1 - buf;
		memmove(buf, nl + 1, have + 1);
	}
	if (have >= (int)sizeof buf - 1) have = 0;
}

// The Mac has booted and its INITs have patched the traps: the Finder or
// an app Mac's startup application has been in front, or this is a restored
// snapshot (sf_macbox.cpp patches _Pack3 only after that)
bool MacboxFinderSeen(void)
{
	return finder_logged || restored || app_logged || appmac_in_front();
}

void snapshot_emulop_done(uint16 opcode, M68kRegisters *r)
{
	if (opcode != M68K_EMUL_OP_IDLE_TIME || snapshot_emulop_depth != 0)
		return;
	if (!active) {
		// Without snapshot options only the one "Finder idle" line (boot
		// time): no clock call or allocation per idle point (about 260/s)
		if (!finder_logged && finder_in_front()) {
			finder_logged = true;
			printf("macbox: Finder idle %.3f s after start\n", mono_now() - t_start);
		}
		return;
	}
	// Restored Macs still service their control FIFO on every idle visit.
	// Only automatic saves and the first status lines need elapsed time.
	const bool first_restore = restored && !restored_logged;
	const bool first_finder = !finder_logged && finder_in_front();
	const bool first_app = opt_when == WHEN_APP && !app_logged && appmac_in_front();
	const bool timing = opt_save && !auto_done;
	const double now = timing || first_restore || first_finder || first_app ? mono_now() : 0;
	static uint32 idle_points;
	static double last_status;
	idle_points++;
	// Until the snapshot: each change of the current application (CurApName,
	// the process running at this idle point) with its time, so a Mac that
	// starts its application through the Finder can be timed as precisely
	// as a startupapp Mac (tools/appmacs/finderless-test.py)
	if (timing) {
		static std::string last_front;
		std::string front = cur_app_name();
		if (front != last_front) {
			last_front = front;
			printf("macbox: current application \"%s\" at %.3f s\n", front.c_str(), now - t_start);
		}
	}
	if (timing && now - last_status >= 10) {
		last_status = now;
		printf("macbox: snapshot: waiting at %.1f s: %u idle points, front app \"%s\", sr %04x\n",
		       now - t_start, idle_points, cur_app_name().c_str(), ReadMacInt16((uint32)r - 2));
	}
	if (first_restore) {
		restored_logged = true;
		printf("macbox: restore: first idle point %.3f s after start, front app \"%s\"\n",
		       now - t_start, cur_app_name().c_str());
	}
	if (first_finder) {
		finder_logged = true;
		finder_since = now;
		printf("macbox: Finder idle %.3f s after start%s\n", now - t_start, restored ? " (restored)" : "");
	}
	if (first_app) {
		app_logged = true;
		app_since = now;
		printf("macbox: startup application %s idle %.3f s after start%s\n", appmac_name(), now - t_start,
		       restored ? " (restored)" : "");
	}
	if (ctl_fd >= 0)
		ctl_poll(r);
	if (opt_save && !auto_done && pending_path.empty()) {
		bool go = false;
		if (opt_when == WHEN_FINDER)
			go = finder_logged && finder_in_front() && now - finder_since >= opt_when_secs;
		else if (opt_when == WHEN_APP)
			go = app_logged && appmac_in_front() && now - app_since >= opt_when_secs;
		else if (opt_when == WHEN_IDLE)
			go = now - t_start >= opt_when_secs;
		if (go) { pending_path = save_name; pending_exit = opt_exit; auto_done = true; }
	}
	if (!pending_path.empty()) {
		std::string path = pending_path;
		if (take_snapshot(r, path, pending_exit)) {
			pending_path.clear();
			last_refusal = NULL;
		} else if (snapshot_refusal && !strcmp(snapshot_refusal, "write failed")) {
			// An I/O error does not go away by waiting: give up on this request
			printf("macbox: snapshot to %s FAILED (see above); continuing without it\n", path.c_str());
			pending_path.clear();
			last_refusal = NULL;
		} else if (snapshot_refusal_final) {
			// (a lower screen depth that nobody will set back, video_fbdev.cpp)
			printf("macbox: no snapshot to %s: %s; continuing without it\n", path.c_str(),
			       snapshot_refusal ? snapshot_refusal : "?");
			pending_path.clear();
			last_refusal = NULL;
		} else if (snapshot_refusal != last_refusal) {
			last_refusal = snapshot_refusal;
			printf("macbox: snapshot postponed: %s\n", snapshot_refusal ? snapshot_refusal : "?");
		}
	}
}


/*
 *  Restore, phase B (after InitAll and the personality prctl, before the
 *  tick thread) and resume
 */

static M68kRegisters *resume_regs;
static uint16 resume_sr;
static uint8 resume_fpu[FPU_STATE];
static uint32 resume_irq;

bool snapshot_restore_prepare(uint8 *scratch_base, uint32 scratch_size)
{
	double t0 = mono_now();
	snap_header &h = snap_hdr;
	if (h.ram_size != RAMSize || h.ram_len != RAMSize + ROM_AREA) {
		fprintf(stderr, "macbox: restore: snapshot RAM is %u MB, this instance has %u MB (ramsize)\n",
		        h.ram_size >> 20, (unsigned)RAMSize >> 20);
		return false;
	}
	if ((int)h.cpu_type != CPUType) {
		fprintf(stderr, "macbox: restore: snapshot was taken on a 680%u0, this is a 680%d0\n", h.cpu_type, CPUType);
		return false;
	}
	if ((uint32)scratch_base != scratch_addr || scratch_size != SCRATCH_SIZE) {
		fprintf(stderr, "macbox: restore: ScratchMem not at the snapshot's address\n");
		return false;
	}
	SnapReader r;
	if (!find_chunk("DSKB", r)) return false;
	uint32 nd = r.u32();
	for (uint32 i = 0; i < nd; i++)
		if (!overlay_check_base(i, NULL, &r))
			return false;
	find_chunk("FLPB", r);
	if (!floppy_idents(NULL, &r))
		return false;
	// Paravirtual SR (pvsr_macbox.cpp, docs/performance-030.md): the
	// snapshot's ROM image holds the origin's JMPs into the trampoline area
	// (ROM + 1 MB, outside the image), and its stack may hold return PCs in
	// there. PvsrInstall has built this instance's area already: it must be
	// the same, byte for byte. A snapshot taken without the patches has an
	// unpatched ROM image, which runs with or without them.
	{
		find_chunk("PVSR", r);
		uint32 act = r.u32(), base = r.u32(), used = r.u32(), crc = r.u32();
		uint32 my_act, my_base, my_used, my_crc;
		PvsrSnapshotIdent(my_act, my_base, my_used, my_crc);
		if (r.bad || (act && (!my_act || base != my_base || used != my_used || crc != my_crc))) {
			fprintf(stderr, "macbox: restore: the snapshot was taken with the paravirtual SR patches "
			        "(trampolines at %08x, %u bytes); this instance has %s\n", base, used,
			        my_act ? "different trampolines" : "them off (MACBOX_PVSR=0, or they could not be set up)");
			return false;
		}
		if (my_act && !act)
			printf("macbox: restore: snapshot taken without the paravirtual SR patches: its ROM runs unpatched\n");
	}

	// Mac RAM + ROM: private file mapping over the anonymous one
	void *m = mmap((void *)0, h.ram_len, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_FIXED, snap_fd, h.ram_off);
	if (m != (void *)0) { fprintf(stderr, "macbox: restore: cannot map the RAM image: %s\n", strerror(errno)); return false; }
	double t_map = mono_now();
	if (opt_verify) {
		uint64 s1 = 0, s2 = 0;
		for (uint32 a = 0; a < h.ram_len; a += 4)
			{ s1 += *(const uint32 *)a; s2 += s1; }
		if ((s1 ^ (s2 << 32) ^ (s2 >> 32)) != h.ram_sum) {
			fprintf(stderr, "macbox: restore: RAM image checksum wrong\n");
			return false;
		}
		printf("macbox: restore: RAM image checksum ok\n");
	}

	// Devices
	if (!find_chunk("SCRA", r)) return false;
	r.u32();
	r.get(scratch_base, SCRATCH_SIZE);
	if (!find_chunk("XPRM", r)) return false;
	r.get(XPRAM, XPRAM_SIZE);
	struct { const char *tag; bool (*fn)(SnapReader &); } devs[] = {
		{"DISK", DiskSnapshotRestore}, {"SONY", SonySnapshotRestore}, {"CDRM", CDROMSnapshotRestore},
		{"TIME", TimerSnapshotRestore}, {"ADB ", ADBSnapshotRestore}, {"VIDE", VideoSnapshotRestore},
		{"SCRN", ScreenSnapshotRestore}, {"ETHR", EtherSnapshotRestore}, {"EXTF", ExtFSSnapshotRestore},
		{"AUDI", AudioSnapshotRestore},
	};
	for (size_t i = 0; i < sizeof devs / sizeof devs[0]; i++) {
		if (!find_chunk(devs[i].tag, r) || !devs[i].fn(r)) {
			fprintf(stderr, "macbox: restore: device state \"%.4s\" does not fit this instance\n", devs[i].tag);
			return false;
		}
	}
	if (!find_chunk("PTY ", r) || !PtySnapshotRestore(r)) {
		fprintf(stderr, "macbox: restore: .LinuxPTY state does not fit this instance\n");
		return false;
	}
	if (!find_chunk("RTB ", r) || !RtbSnapshotRestore(r)) {
		fprintf(stderr, "macbox: restore: Remote Toolbox state does not fit this instance\n");
		return false;
	}
	if (!find_chunk("SERD", r)) return false;
	for (int i = 0; i < 2; i++) {
		SERDPort *p = the_serd_port[i];
		if (!r.u8()) continue;
		bool open = r.u8(); uint8 ce = r.u8(); bool rd = r.u8(), wd = r.u8();
		uint32 idt = r.u32(), odt = r.u32();
		if (!p) continue;
		p->is_open = open; p->cum_errors = ce; p->read_done = rd; p->write_done = wd;
		p->read_pending = p->write_pending = false;
		p->input_dt = idt; p->output_dt = odt;
	}

	// Clocks: Microseconds() continues from the snapshot's uptime, Time is now
	if (!find_chunk("UPTM", r)) return false;
	uint64 up = r.u64();
	uint32 hi, lo;
	Microseconds(hi, lo);		// initialises host_clock
	tm_time_t now;
	timer_current_time(now);
	int64 base = (int64)now.tv_sec * 1000000000LL + now.tv_nsec - (int64)up * 1000;
	host_clock.tv_sec = base / 1000000000LL;
	host_clock.tv_nsec = base % 1000000000LL;
	WriteMacInt32(0x20c, TimerDateTime());

	// CPU
	if (!find_chunk("CPU ", r)) return false;
	resume_regs = (M68kRegisters *)r.u32();
	resume_sr = r.u16();
	macbox_vcpu.vbr = r.u32();
	macbox_vcpu.alt_sp = r.u32();
	r.get(resume_fpu, sizeof resume_fpu);
	if (r.bad || (uint32)resume_regs >= RAMSize || ReadMacInt16((uint32)resume_regs - 2) != resume_sr) {
		fprintf(stderr, "macbox: restore: saved registers not found on the Mac stack\n");
		return false;
	}
	find_chunk("IRQF", r);
	resume_irq = r.u32();
	// The next launch will cold-boot this installation without the login cache.
	if (install_restore && !overlay_seed_install()) {
		fprintf(stderr, "macbox: restore: could not seed the installation disk\n");
		return false;
	}
	restored = true;
	double t1 = mono_now();
	printf("macbox: restore: snapshot %016llx (front app \"%s\", %u KB non-zero RAM): init %.3f s, map %.3f s, devices %.3f s; resuming at pc %08x\n",
	       (unsigned long long)h.snap_id, h.app, h.pages_nonzero * 4, t0 - t_start, t_map - t0, t1 - t_map,
	       (unsigned)ReadMacInt32((uint32)resume_regs + 66));
	FlushCodeCache(NULL, 0);
	// Nothing points into the state area any more (each device copied what
	// it needs): give the memory back (hundreds of KB: the screen pixels)
	chunks.clear();
	munmap(snap_state, snap_state_map);
	snap_state = NULL;
	return true;
}

void snapshot_resume(void)
{
	// Open ExtFS forks are reopened only now: with the accounts work macbox
	// has given up root by this point, so a snapshot cannot make root open
	// a file for the user
	if (!ExtFSSnapshotReopen()) {
		fprintf(stderr, "macbox: restore: cannot reopen the open files of the Unix volume; giving up\n");
		exit(1);
	}
	macbox_mac_resets = 1;			// the boot reset happened before the snapshot: a Restart ends macbox
	if (resume_irq)					// interrupt sources pending at the safe point
		SetInterruptFlag(resume_irq);
	macbox_vcpu.sr = resume_sr;		// = EmulatedSR
	macbox_vcpu.pending = InterruptFlags ? 1 << 1 : 0;
	printf("macbox: restore: resumed %.3f s after start\n", mono_now() - t_start);
	macbox_resume(resume_regs, resume_fpu);
}
