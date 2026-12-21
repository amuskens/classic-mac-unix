/*
 *  user_macbox.cpp - run macbox as an ordinary user (docs/accounts.md)
 *
 *  macbox is started as root, as "macbox --user NAME ..." (by
 *  /usr/sbin/macbox-start), because a few things need privileges, and only
 *  at start-up:
 *    - Mac RAM at address 0. That is below vm.mmap_min_addr (kernel default
 *      4096), which needs CAP_SYS_RAWIO (security/commoncap.c cap_mmap_addr).
 *      macbox maps it once; a Mac restart ends the process, nothing is
 *      mapped low again later.
 *    - the frame buffer, input devices, console VT and Mac disk: device nodes
 *      only root may open. macbox keeps the descriptors.
 *    - the kernel personality's cache flag (CAP_SYS_ADMIN when it is enabled).
 *  After that (MacboxDropPrivileges, just before the Mac starts) the whole
 *  process becomes NAME for good: no supplementary groups, real/effective/
 *  saved IDs all NAME's, no capabilities, no way back.
 *
 *  Everything macbox writes later belongs to NAME: XPRAM in /var/lib/macbox/main/NAME/xpram,
 *  the "Unix" volume (extfs, "~/Mac" = a folder in NAME's home), slirp's
 *  sockets.
 *
 *  Only root-controlled input is used while root: /etc/passwd, the prefs file
 *  (/etc/macbox/prefs, root-owned) and the devices and files it names.
 *  Per-user files (XPRAM) are read only after the switch, so a user cannot
 *  make root read another file for them with a symlink.
 *
 *  (C) 2026 apple-linux project, GPL v2 (same as Basilisk II).
 */

#include "sysdeps.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <dirent.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <string>
using std::string;

#include "prefs.h"
#include "xpram.h"
#include "user_macbox.h"

#ifndef PR_SET_NO_NEW_PRIVS
#define PR_SET_NO_NEW_PRIVS 38
#endif
#ifndef PR_CAP_AMBIENT
#define PR_CAP_AMBIENT 47
#define PR_CAP_AMBIENT_CLEAR_ALL 4
#endif

extern string xpram_name;	// xpram_unix.cpp

static bool have_user = false;	// --user given
static string user_name, user_home, state_dir;
static uid_t user_uid;
static gid_t user_gid;

const char *MacboxUserName(void) { return have_user ? user_name.c_str() : NULL; }
const char *MacboxUserHome(void) { return have_user ? user_home.c_str() : NULL; }
bool MacboxUserIds(uid_t *uid, gid_t *gid)
{
	if (!have_user) return false;
	*uid = user_uid;
	*gid = user_gid;
	return true;
}
const char *MacboxStateDir(void) { return state_dir.empty() ? NULL : state_dir.c_str(); }

void MacboxTargetIds(uid_t *uid, gid_t *gid)
{
	*uid = have_user ? user_uid : geteuid();
	*gid = have_user ? user_gid : getegid();
}

static void die(const char *fmt, const char *arg = "")
{
	fprintf(stderr, "macbox: ");
	fprintf(stderr, fmt, arg);
	fprintf(stderr, "\n");
	exit(1);
}

// /etc/passwd lookup without NSS (a static glibc binary cannot load it)
static bool lookup_user(const char *name)
{
	FILE *f = fopen("/etc/passwd", "r");
	if (!f) return false;
	char line[512];
	bool found = false;
	while (fgets(line, sizeof line, f)) {
		char *field[7];
		int n = 0;
		char *p = line;
		line[strcspn(line, "\n")] = 0;
		for (; n < 7; n++) {
			field[n] = p;
			p = strchr(p, ':');
			if (!p) { n++; break; }
			*p++ = 0;
		}
		if (n != 7 || strcmp(field[0], name) != 0)
			continue;
		char *end;
		unsigned long uid = strtoul(field[2], &end, 10);
		if (*field[2] == 0 || *end) break;
		unsigned long gid = strtoul(field[3], &end, 10);
		if (*field[3] == 0 || *end) break;
		user_name = field[0];
		user_uid = (uid_t)uid;
		user_gid = (gid_t)gid;
		user_home = field[5];
		found = true;
		break;
	}
	fclose(f);
	return found;
}

// "~" or "~/x" in the extfs pref: the (session) user's home folder
static void expand_extfs(const char *home)
{
	const char *share = PrefsFindString("extfs");
	if (!share || share[0] != '~' || (share[1] && share[1] != '/') || !home)
		return;
	string path = string(home) + (share + 1);
	PrefsReplaceString("extfs", path.c_str());
}

void MacboxUserInit(int argc, char **argv)
{
	const char *name = NULL;
	for (int i = 1; i < argc; i++)
		if (argv[i] && strcmp(argv[i], "--user") == 0 && i + 1 < argc)
			name = argv[i + 1];
	if (!name) {
		expand_extfs(getenv("HOME"));
		if (getuid() == 0)
			printf("macbox: WARNING: running as root (no --user); the Mac can change any Linux file\n");
		return;
	}
	if (!lookup_user(name))
		die("--user %s: no such user in /etc/passwd", name);
	if (user_uid == 0)
		die("--user %s: refusing to run the Mac as root", name);
	if (getuid() != 0) {
		if (getuid() != user_uid)
			die("--user %s: only root can start macbox for another user", name);
		return;		// already that user (and it will fail to map page 0)
	}
	have_user = true;
	// Per-Mac state (XPRAM): "statedir" in the prefs, "%u" = the user's
	// name, "%i" = the instance, "~" = the user's home; default
	// /var/lib/macbox/%i/%u. Several Macs need one each. The folder is the
	// user's, inside folders that only root can change, so that the user
	// cannot swap it for a link (docs/sandbox.md); MacboxSandboxInit makes
	// and checks it.
	const char *sd = PrefsFindString("statedir");
	string inst;
	for (const char *p = PrefsFindString("instance") ? PrefsFindString("instance") : "main"; *p && inst.size() < 32; p++)
		if (isalnum((unsigned char)*p) || *p == '-' || *p == '_') inst += *p;
	if (inst.empty()) inst = "main";
	string spec = sd && *sd ? sd : "/var/lib/macbox/%i/%u";
	if (spec[0] == '~' && (spec.size() == 1 || spec[1] == '/'))
		spec = user_home + spec.substr(1);
	if (spec[0] != '/')
		die("statedir %s: must be an absolute path", spec.c_str());
	for (size_t i = 0; i < spec.size(); i++) {
		if (spec[i] == '%' && i + 1 < spec.size() && (spec[i + 1] == 'u' || spec[i + 1] == 'i')) {
			state_dir += spec[i + 1] == 'u' ? user_name : inst;
			i++;
		} else
			state_dir += spec[i];
	}
	if (user_name.find('/') != string::npos || user_name == "." || user_name == "..")
		die("--user %s: not a usable name", name);
	setenv("HOME", user_home.c_str(), 1);
	setenv("USER", user_name.c_str(), 1);
	setenv("LOGNAME", user_name.c_str(), 1);
	expand_extfs(user_home.c_str());

	// XPRAM lives in the state folder; it is read after the switch
	// (MacboxDropPrivileges). Until then InitAll() sees an empty one.
	xpram_name = "/dev/null";

	// Before any thread exists, so that every thread inherits it: nothing
	// macbox or the Mac starts (the Linux Terminal's shells) can gain
	// privileges through exec (set-user-ID files such as doas, file
	// capabilities). Mac code can read and write all of macbox's memory,
	// keystrokes included, so admin work belongs on a real console.
	if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0)
		die("PR_SET_NO_NEW_PRIVS: %s", strerror(errno));
	// Empty bounding and ambient sets as well (needs CAP_SETPCAP, so now).
	for (int cap = 0; cap < 64; cap++)
		if (prctl(PR_CAPBSET_DROP, cap, 0, 0, 0) < 0 && errno == EINVAL)
			break;		// past CAP_LAST_CAP
	prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0);
}

// Capability/NoNewPrivs lines of a /proc status file
static bool check_status(const char *path, bool want_nnp, char *why, size_t whylen)
{
	FILE *f = fopen(path, "r");
	if (!f) { snprintf(why, whylen, "%s: %s", path, strerror(errno)); return false; }
	char line[256];
	bool ok = true;
	int seen = 0;
	while (fgets(line, sizeof line, f)) {
		unsigned a, b, c, d;
		unsigned long long caps;
		if (sscanf(line, "Uid: %u %u %u %u", &a, &b, &c, &d) == 4) {
			seen++;
			if (a != user_uid || b != user_uid || c != user_uid || d != user_uid) ok = false;
		} else if (sscanf(line, "Gid: %u %u %u %u", &a, &b, &c, &d) == 4) {
			seen++;
			if (a != user_gid || b != user_gid || c != user_gid || d != user_gid) ok = false;
		} else if (sscanf(line, "CapInh: %llx", &caps) == 1 || sscanf(line, "CapPrm: %llx", &caps) == 1 ||
		           sscanf(line, "CapEff: %llx", &caps) == 1 || sscanf(line, "CapAmb: %llx", &caps) == 1 ||
		           sscanf(line, "CapBnd: %llx", &caps) == 1) {
			seen++;
			if (caps) ok = false;
		} else if (sscanf(line, "NoNewPrivs: %u", &a) == 1) {
			seen++;
			if (want_nnp && a != 1) ok = false;
		}
		if (!ok) {
			line[strcspn(line, "\n")] = 0;
			snprintf(why, whylen, "%s: %s", path, line);
			break;
		}
	}
	fclose(f);
	if (ok && seen < 8) { snprintf(why, whylen, "%s: missing lines", path); ok = false; }
	return ok;
}

// The user's saved XPRAM, keeping what InitAll() derived from the prefs
// (boot drive, screen mode)
bool snapshot_restoring(void);	// snapshot_macbox.cpp
bool snapshot_restoring_in_place(void);

static void load_user_xpram(void)
{
	// A clone (macbox --restore) keeps the snapshot's XPRAM, saved next to
	// its delta (DELTA.xpram, docs/snapshots.md): the user's own file
	// would overwrite it and every clone would share it.
	if (snapshot_restoring() && !snapshot_restoring_in_place()) {
		printf("macbox: XPRAM from the snapshot (kept in its clone's .xpram file)\n");
		return;
	}
	if (mkdir(state_dir.c_str(), 0700) < 0 && errno != EEXIST)
		fprintf(stderr, "macbox: cannot create %s: %s\n", state_dir.c_str(), strerror(errno));
	string path = state_dir + "/xpram";
	uint8 saved[XPRAM_SIZE];
	ssize_t n = -1;
	int fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW);
	if (fd >= 0) {
		struct stat st;
		if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode))
			n = read(fd, saved, XPRAM_SIZE);
		close(fd);
	}
	// From here on the tick thread saves changes to the user's file. XPRAM
	// itself is unchanged until the copy below, so it does not read
	// xpram_name while it changes.
	xpram_name = path;
	// In place: the installation's own Mac resumes. The snapshot's XPRAM
	// (read from this file when it was taken) stays; later changes go here.
	if (snapshot_restoring_in_place()) {
		printf("macbox: XPRAM from the snapshot, kept in %s\n", path.c_str());
		return;
	}
	if (n == XPRAM_SIZE && saved[0x0c] == 0x4e && saved[0x0d] == 0x75 &&
	    saved[0x0e] == 0x4d && saved[0x0f] == 0x63) {
		memcpy(saved + 0x56, XPRAM + 0x56, 4);	// screen mode (VideoInit)
		memcpy(saved + 0x78, XPRAM + 0x78, 4);	// boot drive/driver (prefs)
		memcpy(XPRAM, saved, XPRAM_SIZE);
		printf("macbox: XPRAM from %s\n", path.c_str());
	} else
		printf("macbox: no saved XPRAM yet, will keep it in %s\n", path.c_str());
}

void MacboxDropPrivileges(void)
{
	if (!have_user)
		return;

	// glibc applies set*id() to every thread of the process
	if (setgroups(1, &user_gid) < 0)
		die("setgroups: %s", strerror(errno));
	if (setresgid(user_gid, user_gid, user_gid) < 0)
		die("setresgid: %s", strerror(errno));
	if (setresuid(user_uid, user_uid, user_uid) < 0)
		die("setresuid: %s", strerror(errno));

	// Verify; any surprise is fatal (the Mac never runs with privileges)
	uid_t r, e, s;
	gid_t gr, ge, gs;
	if (getresuid(&r, &e, &s) < 0 || r != user_uid || e != user_uid || s != user_uid ||
	    getresgid(&gr, &ge, &gs) < 0 || gr != user_gid || ge != user_gid || gs != user_gid)
		die("%s", "credentials did not change");
	gid_t groups[4];
	int ng = getgroups(4, groups);
	if (ng != 1 || groups[0] != user_gid)
		die("%s", "supplementary groups did not change");
	if (setuid(0) == 0 || seteuid(0) == 0 || setgid(0) == 0 || errno != EPERM)
		die("%s", "could regain root");
	char why[256];
	if (!check_status("/proc/self/status", true, why, sizeof why))
		die("still privileged: %s", why);
	int threads = 0;
	if (DIR *d = opendir("/proc/self/task")) {
		while (struct dirent *de = readdir(d)) {
			if (de->d_name[0] == '.') continue;
			string p = string("/proc/self/task/") + de->d_name + "/status";
			// NoNewPrivs is per thread: threads created before
			// MacboxUserInit (none today) would not have it
			if (!check_status(p.c_str(), false, why, sizeof why))
				die("thread still privileged: %s", why);
			threads++;
		}
		closedir(d);
	}
	if (chdir(user_home.c_str()) < 0)
		chdir("/");
	printf("macbox: running as %s (uid %u gid %u, %d threads checked): no capabilities, no new privileges\n",
	       user_name.c_str(), (unsigned)user_uid, (unsigned)user_gid, threads);

	load_user_xpram();
}
