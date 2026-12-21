/*
 *  opendoc_macbox.cpp - opening documents across Macs (docs/app-macs.md
 *  section 6)
 *
 *  Two halves, one per kind of Mac:
 *
 *  1. The console Mac (the one with the Finder, in a desktop window). When
 *     the Finder opens a document by launching its application, and that
 *     application's creator has an app Mac profile ("#@creator XXXX" in
 *     /etc/macbox/apps/APP), the launch is diverted: macbox patches
 *     _Launch ($A9F2) with a small trampoline in the system heap whose
 *     EMUL_OP lands in OpenDocEmulOp(). That hands the launch's Apple event
 *     (the 'odoc' in launchAppParameters, still in the Process Manager's
 *     flat form) to the Mac agent Linux Toolbox (rtb_macbox.cpp,
 *     RTB_T_OPEN_DOCS) and returns noErr to the Finder. The agent posts the
 *     event to itself, so the Apple Event Manager unpacks it, and answers
 *     with the documents that are on the shared folder (the ExtFS volume);
 *     those go to the desktop (DESK_OPEN), which starts or finds the app
 *     Mac. The agent opens the other documents (on the Mac's own disk,
 *     which no other Mac can open while this one has it) in the local copy
 *     of the application, launching it itself (RTB_CS_PASS: that launch is
 *     not diverted). Without the agent, a desktop, a profile for the
 *     creator, or with MACBOX_OPEN_IN_APPS=off, nothing is diverted.
 *
 *  2. An app Mac (startupapp or a private Finder launch): "open REL"
 *     on its control FIFO, or for a startupapp
 *     MACBOX_OPEN_DOC=REL at start (macbox-app), names a file in the shared
 *     folder by its path relative to the folder. macbox checks it (no link
 *     on the way, a plain file) and, at the next idle point with the
 *     application in front, sends the application an 'odoc' Apple event
 *     for it from Mac code (macbox_odoc_stub in asm_support.S), the way
 *     the close box sends Quit. Private launches also verify the
 *     current process's executable FSSpec before sending the event.
 *
 *  Nothing here trusts the Mac: Mac code shares macbox's address space and
 *  can send the desktop anything macbox could. The desktop (route.c),
 *  desk-app and macbox-app check every request again.
 *
 *  GPL v2, like the Basilisk II code it is linked with.
 */

#include "sysdeps.h"

#include <dirent.h>
#include <fcntl.h>
#include <string.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <deque>
#include <string>
#include <vector>

#include "cpu_emulation.h"
#include "main.h"
#include "prefs.h"
#include "user_strings.h"
#include "sandbox_macbox.h"

using std::deque;
using std::string;
using std::vector;

#include "macos_util.h"
extern const char *appmac_name(void);
extern bool DeskDocumentTargetFront(void);
extern const char *DeskDocumentTarget(uint8 *path);
extern bool desk_window_mode;
// rtb_macbox.cpp: hand a diverted launch to the Mac agent
extern bool RtbQueueOpenDocs(const uint8 *ae, uint32 len, uint32 refcon, uint16 vref, uint32 dir,
                             const uint8 *name, const char *app, uint32 creator);

enum { EMUL_OP_LAUNCH = 0x71f0 };

/*
 *  Console Mac: the routes, read as root before the sandbox
 */

struct Route { uint32 creator; char app[16]; };
static vector<Route> routes;
static bool route_on;

static bool app_name_ok(const char *n)
{
	size_t len = strlen(n);
	if (len == 0 || len > 15 || n[0] == '-')
		return false;
	for (size_t i = 0; i < len; i++)
		if (!((n[i] >= 'A' && n[i] <= 'Z') || (n[i] >= 'a' && n[i] <= 'z') ||
		      (n[i] >= '0' && n[i] <= '9') || n[i] == '-' || n[i] == '_'))
			return false;
	return true;
}

static string fourcc(uint32 c)
{
	char s[5];
	for (int i = 0; i < 4; i++) {
		uint8 ch = c >> (24 - 8 * i);
		s[i] = ch >= 0x20 && ch < 0x7f ? ch : '?';
	}
	s[4] = 0;
	return s;
}

// Called once from main() as root, after the prefs and before the sandbox:
// the profiles macbox-app would take (regular files, root's, written only
// by root) with a "#@creator XXXX" line
void OpenDocPrepare(void)
{
	const char *off = getenv("MACBOX_OPEN_IN_APPS");
	if (off && !strcmp(off, "off"))
		return;
	if (appmac_name() || !getenv("MACBOX_DESKTOP"))
		return;		// an app Mac, or no desktop: nothing to route to
	DIR *d = opendir("/etc/macbox/apps");
	if (!d)
		return;
	struct dirent *e;
	while ((e = readdir(d)) != NULL && routes.size() < 32) {
		if (!app_name_ok(e->d_name))
			continue;
		int fd = openat(dirfd(d), e->d_name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
		struct stat st;
		if (fd < 0)
			continue;
		if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & 022) ||
		    st.st_size > 65536) {
			close(fd);
			continue;
		}
		FILE *f = fdopen(fd, "r");
		char line[256];
		while (f && fgets(line, sizeof line, f)) {
			// "#@creator XXXX": exactly four printable characters
			if (strncmp(line, "#@creator ", 10))
				continue;
			const char *c = line + 10;
			size_t n = strcspn(c, "\r\n");
			bool ok = n == 4;
			for (size_t i = 0; ok && i < 4; i++)
				ok = c[i] >= 0x20 && c[i] < 0x7f;
			if (!ok) {
				fprintf(stderr, "macbox: open in app Macs: %s: bad #@creator line\n", e->d_name);
				break;
			}
			Route r;
			r.creator = ((uint32)(uint8)c[0] << 24) | ((uint32)(uint8)c[1] << 16) | ((uint32)(uint8)c[2] << 8) | (uint8)c[3];
			snprintf(r.app, sizeof r.app, "%s", e->d_name);
			routes.push_back(r);
			printf("macbox: open in app Macs: documents of '%s' open in %s\n", fourcc(r.creator).c_str(), r.app);
			break;
		}
		if (f) fclose(f); else close(fd);
	}
	closedir(d);
	route_on = !routes.empty();
}

/*
 *  Console Mac: the _Launch patch
 *
 *  A trampoline in the system heap (part of Mac RAM, so a snapshot keeps it
 *  together with the trap table that points to it):
 *    +0  EMUL_OP_LAUNCH       OpenDocEmulOp: divert, or go on
 *    +2  move.l 6(pc),-(sp)   the original _Launch
 *    +6  rts
 *    +8  rts                  diverted: D0 holds the result
 *    +10 the original address
 */

static const uint8 tramp_code[] = {
	EMUL_OP_LAUNCH >> 8, EMUL_OP_LAUNCH & 0xff,
	0x2f, 0x3a, 0x00, 0x06,
	0x4e, 0x75,
	0x4e, 0x75,
	0, 0, 0, 0
};
static bool patched;
static time_t pass_until;		// RTB_CS_PASS: the agent's own launch
static uint32 n_diverted, n_passed;

static time_t mono_secs(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec;
}

// The agent launches an application itself (local documents): the next
// _Launch, within 3 s, goes through
void OpenDocPass(void)
{
	pass_until = mono_secs() + 3;
}

static void install_patch(void)
{
	patched = true;		// once, whatever happens
	M68kRegisters r;
	memset(&r, 0, sizeof r);
	r.d[0] = 0xa9f2;
	Execute68kTrap(0xa746, &r);			// GetToolTrapAddress(_Launch)
	uint32 orig = r.a[0];
	if (!orig) {
		fprintf(stderr, "macbox: open in app Macs: no _Launch; not routing documents\n");
		route_on = false;
		return;
	}
	if (orig < RAMSize - 2 && ReadMacInt16(orig) == EMUL_OP_LAUNCH) {
		printf("macbox: open in app Macs: _Launch is patched already (a restored snapshot)\n");
		return;
	}
	memset(&r, 0, sizeof r);
	r.d[0] = sizeof tramp_code;
	Execute68kTrap(0xa71e, &r);			// NewPtrSysClear()
	uint32 t = r.a[0];
	if (!t) {
		fprintf(stderr, "macbox: open in app Macs: no system heap memory; not routing documents\n");
		route_on = false;
		return;
	}
	Host2Mac_memcpy(t, tramp_code, sizeof tramp_code);
	WriteMacInt32(t + 10, orig);
	FlushCodeCache(Mac2HostAddr(t), sizeof tramp_code);
	memset(&r, 0, sizeof r);
	r.a[0] = t;
	r.d[0] = 0xa9f2;
	Execute68kTrap(0xa647, &r);			// SetToolTrapAddress(_Launch)
	printf("macbox: open in app Macs: _Launch patched (trampoline at 0x%08x, original 0x%08x)\n", t, orig);
}

// The launched application's creator: HGetFileInfo on its FSSpec
static bool app_creator(uint32 spec, uint32 &creator)
{
	static uint8 pb[128] __attribute__((aligned(4)));
	static uint8 name[64];
	uint8 len = ReadMacInt8(spec + 6);
	if (len == 0 || len > 63)
		return false;
	name[0] = len;
	Mac2Host_memcpy(name + 1, spec + 7, len);
	memset(pb, 0, sizeof pb);
	uint32 a = Host2MacAddr(pb);
	WriteMacInt32(a + 18, Host2MacAddr(name));	// ioNamePtr
	WriteMacInt16(a + 22, ReadMacInt16(spec));	// ioVRefNum
	WriteMacInt16(a + 28, 0);			// ioFDirIndex
	WriteMacInt32(a + 48, ReadMacInt32(spec + 2));	// ioDirID
	M68kRegisters r;
	memset(&r, 0, sizeof r);
	r.a[0] = a;
	Execute68kTrap(0xa20c, &r);			// HGetFileInfo
	if ((int16)r.d[0] != 0)
		return false;
	creator = ReadMacInt32(a + 36);			// ioFlFndrInfo.fdCreator
	return true;
}

// The EMUL_OP of the trampoline, in the context of whoever called _Launch
// (the Finder), at task level. A0: the LaunchParamBlockRec.
static bool divert(M68kRegisters *r)
{
	if (!route_on)
		return false;
	if (pass_until && mono_secs() <= pass_until) {
		pass_until = 0;
		return false;
	}
	uint32 pb = r->a[0];
	if (pb < 0x100 || pb > RAMSize - 44 || ReadMacInt16(pb + 6) != 0x4c43)	// extendedBlock 'LC'
		return false;
	uint32 params = ReadMacInt32(pb + 40), spec = ReadMacInt32(pb + 16);
	if (!params || params > RAMSize - 24 || !spec || spec > RAMSize - 70)
		return false;
	// a high-level event 'aevt' 'odoc' (EventRecord: what, message, when, where)
	// Finder 7 leaves what zero in launchAppParameters.
	if ((ReadMacInt16(params) != 0 && ReadMacInt16(params) != 23) || ReadMacInt32(params + 2) != 0x61657674 ||
	    ReadMacInt32(params + 10) != 0x6f646f63)
		return false;
	uint32 refcon = ReadMacInt32(params + 16), len = ReadMacInt32(params + 20);
	if (len == 0 || len > 7000 || params + 24 + len > RAMSize) {
		printf("macbox: open in app Macs: an 'odoc' of %u bytes; opening it here\n", len);
		return false;
	}
	uint32 creator;
	if (!app_creator(spec, creator))
		return false;
	const Route *rt = NULL;
	for (size_t i = 0; i < routes.size(); i++)
		if (routes[i].creator == creator) rt = &routes[i];
	if (!rt)
		return false;
	vector<uint8> ae(len);
	Mac2Host_memcpy(&ae[0], params + 24, len);
	uint8 name[64];
	name[0] = ReadMacInt8(spec + 6);
	Mac2Host_memcpy(name + 1, spec + 7, name[0] < 64 ? name[0] : 63);
	if (!RtbQueueOpenDocs(&ae[0], len, refcon, ReadMacInt16(spec), ReadMacInt32(spec + 2), name, rt->app, creator)) {
		printf("macbox: open in app Macs: no available agent with document support; opening '%s' documents here\n",
		       fourcc(creator).c_str());
		return false;
	}
	printf("macbox: open in app Macs: the Finder opens '%s' documents: handed to the Mac agent (for %s)\n",
	       fourcc(creator).c_str(), rt->app);
	return true;
}

bool OpenDocEmulOp(uint16 opcode, M68kRegisters *r)
{
	if (opcode != EMUL_OP_LAUNCH)
		return false;
	if (divert(r)) {
		n_diverted++;
		r->d[0] = 0;					// noErr for the Finder
		uint32 pc_addr = (uint32)r + 66;		// EmulOpTrampoline: d0-d7, a0-a7, sr, pc
		WriteMacInt32(pc_addr, ReadMacInt32(pc_addr) + 6);	// the trampoline's second rts
	} else
		n_passed++;
	return true;
}


/*
 *  App Mac: documents to open
 */

extern "C" void macbox_odoc_stub(void);
extern "C" void macbox_close_stub(void);
extern "C" {
struct macbox_odoc_req {
	uint32 ret;		// +0 the PC the EMUL_OP returned to
	int16 err;		// +4 result of the last run
	uint16 pad;		// +6
	uint32 runs;		// +8
	uint8 path[256];	// +12 the document's full Mac path (Str255)
	uint8 app[256];		// +268 the executable's Mac path for a private Finder launch
} __attribute__((packed)) macbox_odoc_ae;
}
static deque<string> docs;		// Mac paths waiting (MacRoman)
static const char *recipient;		// one application per control FIFO
static uint32 odoc_runs_seen;
static bool odoc_busy, env_done;
static string odoc_shown;
bool OpenDocPending(void) { return odoc_busy || !docs.empty(); }

// A path relative to the shared folder: a file there, reached without a
// symbolic link. Builds the Mac path ("Unix:Folder:File"). false: refused,
// and why.
static bool doc_path(const char *rel, string &mac, const char **why)
{
	*why = "malformed";
	size_t len = strlen(rel);
	if (len == 0 || len > 900 || rel[0] == '/')
		return false;
	for (size_t i = 0; i < len; i++)
		if ((uint8)rel[i] < 0x20 || rel[i] == 0x7f)
			return false;
	vector<string> names;
	for (const char *p = rel; ; ) {
		const char *e = strchr(p, '/');
		string c = e ? string(p, e - p) : string(p);
		if (c.empty() || c == "." || c == "..")
			return false;
		if (c.size() > 31) {
			*why = "a name longer than 31 characters (Mac OS)";
			return false;
		}
		names.push_back(c);
		if (!e) break;
		p = e + 1;
	}
	if (names.size() > 32)
		return false;
	int dir = SandboxShareFd();
	if (dir < 0) {
		*why = "no shared folder";
		return false;
	}
	dir = fcntl(dir, F_DUPFD_CLOEXEC, 0);
	if (dir < 0) { *why = "cannot duplicate shared folder descriptor"; return false; }
	for (size_t i = 0; dir >= 0 && i < names.size(); i++) {
		bool last = i + 1 == names.size();
		int fd = openat(dir, names[i].c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC);
		close(dir);
		dir = -1;
		struct stat st;
		if (fd < 0) {
			*why = "no such file";
			return false;
		}
		if (fstat(fd, &st) < 0 || S_ISLNK(st.st_mode) || (last ? !S_ISREG(st.st_mode) : !S_ISDIR(st.st_mode))) {
			close(fd);
			*why = "a symbolic link, or not a plain file in folders";
			return false;
		}
		if (last) { close(fd); break; }
		dir = fd;
	}
	mac = GetString(STR_EXTFS_VOLUME_NAME);
	for (size_t i = 0; i < names.size(); i++) {
		string c = names[i];
		for (size_t k = 0; k < c.size(); k++)
			if (c[k] == ':') c[k] = '/';		// as ExtFS shows Linux names
		mac += ':';
		mac += c;
	}
	if (mac.size() > 255) {
		*why = "the Mac path is longer than 255 characters";
		return false;
	}
	return true;
}

// "open REL" (control FIFO) or MACBOX_OPEN_DOC: queue a document for the
// startup application or the private launch's explicit target
void OpenDocQueue(const char *rel, const char *from)
{
	if (!recipient) {
		// A private launch names its application, also when the Linux
		// Toolbox agent is its startup application instead of the Finder
		// (macbox-local): documents never go to the agent
		if (getenv("MACBOX_DESKTOP_TARGET_PATH"))
			recipient = desk_window_mode ? DeskDocumentTarget(macbox_odoc_ae.app) : NULL;
		else
			recipient = appmac_name();
	}
	if (!recipient) {
		printf("macbox: open %s (%s): refused: not an app Mac\n", rel, from);
		return;
	}
	string mac;
	const char *why;
	if (!doc_path(rel, mac, &why)) {
		printf("macbox: open (%s): refused: %s\n", from, why);
		return;
	}
	if (docs.size() >= 16) {
		printf("macbox: open (%s): refused: 16 documents are waiting\n", from);
		return;
	}
	docs.push_back(mac);
	printf("macbox: open (%s): %s, when %s is in front\n", from, rel, recipient);
}

// Every SynchIdleTime EMUL_OP at depth 0 (main_macbox.cpp): install the
// patch on the console Mac; send queued documents to the application of an
// app Mac
void OpenDocIdlePoint(M68kRegisters *r)
{
	if (macbox_odoc_ae.runs != odoc_runs_seen) {
		odoc_runs_seen = macbox_odoc_ae.runs;
		odoc_busy = false;
		printf("macbox: open: 'odoc' for %s sent to %s (result %d)\n", odoc_shown.c_str(),
		       recipient ? recipient : "?", macbox_odoc_ae.err);
	}
	if (!HasMacStarted() || (uint32)r >= RAMSize)
		return;
	if (ReadMacInt16((uint32)r - 2) & 0x0700)
		return;			// not at task level (EmulOpTrampoline's saved SR)
	if (route_on && !patched && desk_window_mode)
		install_patch();
	if (!env_done && appmac_name()) {
		env_done = true;
		const char *e = getenv("MACBOX_OPEN_DOC");
		if (e && *e)
			OpenDocQueue(e, "MACBOX_OPEN_DOC");
	}
	if (docs.empty() || odoc_busy || !DeskDocumentTargetFront() || !ReadMacInt32(0xa1c))
		return;
	uint32 pc_addr = (uint32)r + 66;	// EmulOpTrampoline: d0-d7, a0-a7, sr, pc
	if (ReadMacInt32(pc_addr) == (uint32)macbox_close_stub)
		return;			// the close box's request goes first (video_desk.cpp)
	string mac = docs.front();
	docs.pop_front();
	odoc_shown = mac;
	macbox_odoc_ae.path[0] = (uint8)mac.size();
	memcpy(macbox_odoc_ae.path + 1, mac.data(), mac.size());
	macbox_odoc_ae.ret = ReadMacInt32(pc_addr);
	WriteMacInt32(pc_addr, (uint32)macbox_odoc_stub);
	odoc_busy = true;
}
