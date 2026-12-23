/*
 *  sf_macbox.cpp - native Standard File: a Mac application's Open and Save
 *  dialogs are the desktop's (docs/native-file-dialogs.md).
 *
 *  macbox patches _Pack3 (the Standard File Package) with a trampoline in
 *  the system heap, once the Finder has first been in front (after boot).
 *  It writes the Toolbox trap table entry itself, as audio_macbox.cpp does
 *  for SoundDispatch: SetToolTrapAddress made at an idle point would be
 *  the current application's private patch. Its first
 *  EMUL_OP looks at the call. Four calls without application code in them
 *  go to the desktop:
 *    StandardGetFile and StandardPutFile (System 7), and SFGetFile and
 *    SFPutFile (System 6), when the application passes no file filter and
 *    no dialog hook, and asks for at most four file types.
 *  Everything else (the custom calls, hooks, filters) runs the Mac's own
 *  Standard File unchanged, and so does every call while the desktop says
 *  no: not in front, full screen, no shared folder, busy.
 *
 *  While the desktop's dialog is up, the trampoline calls WaitNextEvent
 *  with an empty mask in a loop (other applications keep running, as under
 *  the Mac's own modal dialog) and asks the second EMUL_OP whether the
 *  answer has come. The answer is a path relative to the shared folder;
 *  ExtFS finds the Mac's file for it (ExtFSFileForHostPath) and the reply
 *  record is filled in as Standard File would: sfGood, sfReplacing, the
 *  FSSpec and type for the System 7 calls, a working directory for the old
 *  ones; SFSaveDisk and CurDirStore remember the folder for the next
 *  dialog. The desktop keeps each application's last choice as well, so a
 *  newly started application begins there and not in its own folder. A refusal, or a path the Mac cannot use, falls back to the
 *  Mac's own dialog for this call: the stack is untouched until the end.
 *
 *  The trampoline (system heap, so a snapshot keeps it with the trap table):
 *    +0  EMUL_OP_SF_BEGIN       d0 = 0: the original, 1: wait for the desktop
 *    +2  tst.w d0 / bne.s +12
 *    +6  move.l orig(pc),-(sp) / rts            the original _Pack3
 *    +12 clr.w -(sp) / clr.w -(sp) / pea ev(pc) / moveq #6,d0 / move.l d0,-(sp)
 *        clr.l -(sp) / _WaitNextEvent / addq.w #2,sp
 *    +30 EMUL_OP_SF_POLL        d0 = 0: wait more, 1: answered (d1 = bytes
 *                               of selector and arguments), 2: the original
 *    +32 tst.w d0 / beq.s +12 / subq.w #1,d0 / bne.s +6
 *    +40 move.l (sp)+,a0 / adda.l d1,sp / jmp (a0)
 *    +46 an EventRecord (16), +62 the original address
 *
 *  (C) 2026 apple-linux project, GPL v2 (same as Basilisk II).
 */

#include "sysdeps.h"

#include <fcntl.h>
#include <pthread.h>
#include <time.h>
#include <sys/stat.h>
#include <string>
#include <vector>

#include "cpu_emulation.h"
#include "main.h"
#include "macos_util.h"
#include "emul_op.h"

#include "../../desktop/src/deskproto.h"

using std::string;
using std::vector;

enum { EMUL_OP_SF_BEGIN = 0x71f4, EMUL_OP_SF_POLL = 0x71f5 };
enum { SF_ORIGINAL = 0, SF_WAIT = 1, SF_DONE = 1, SF_FALLBACK = 2 };

extern bool desk_window_mode;
extern bool DeskFileAsk(struct desk_file_ask *m);
extern void DeskFileCancel(uint32 id);
extern void MacboxWakeOnInput(void);
extern bool ExtFSFileForHostPath(const char *rel, int16 *vref, uint32 *par_id, uint8 *name);
extern bool ExtFSHostPathForDir(int16 vref, uint32 dir_id, char *rel, size_t size);
extern const char *ExtFSLookupWhy(void);

static const uint8 tramp_code[] = {
	EMUL_OP_SF_BEGIN >> 8, EMUL_OP_SF_BEGIN & 0xff,	// +0
	0x4a, 0x40,				// +2  tst.w d0
	0x66, 0x06,				// +4  bne.s +12
	0x2f, 0x3a, 0x00, 0x36,			// +6  move.l orig(pc),-(sp)
	0x4e, 0x75,				// +10 rts
	0x42, 0x67,				// +12 clr.w -(sp)	(result)
	0x42, 0x67,				// +14 clr.w -(sp)	(no events)
	0x48, 0x7a, 0x00, 0x1c,			// +16 pea ev(pc)
	0x70, 0x06,				// +20 moveq #6,d0	(sleep 6 ticks)
	0x2f, 0x00,				// +22 move.l d0,-(sp)
	0x42, 0xa7,				// +24 clr.l -(sp)	(no mouse region)
	0xa8, 0x60,				// +26 _WaitNextEvent
	0x54, 0x4f,				// +28 addq.w #2,sp
	EMUL_OP_SF_POLL >> 8, EMUL_OP_SF_POLL & 0xff,	// +30
	0x4a, 0x40,				// +32 tst.w d0
	0x67, 0xe8,				// +34 beq.s +12
	0x53, 0x40,				// +36 subq.w #1,d0
	0x66, 0xde,				// +38 bne.s +6
	0x20, 0x5f,				// +40 move.l (sp)+,a0
	0xdf, 0xc1,				// +42 adda.l d1,sp
	0x4e, 0xd0,				// +44 jmp (a0)
	0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,	// +46 ev
	0, 0, 0, 0				// +62 orig
};
static const uint32 TRAMP_ORIG = 62;
static const uint32 PACK3_ENTRY = 0x0e00 + 4 * 0x1ea;	// the Toolbox trap table's _Pack3

static bool sf_on = true, patched;
static uint32 tramp, seen;		// our trampoline; the last _Pack3 address seen
static time_t next_check;
extern bool MacboxFinderSeen(void);	// snapshot_macbox.cpp
static vector<string> mac_dialog_apps;	// applications that keep the Mac's dialogs (MacRoman names)
// Applications, by creator, whose customised dialogs go to the desktop
// too. Their dialog hooks and file filters are then not run, so each is
// here only after it was tried: 8BIM is Adobe Photoshop (3.0.4 tried).
static vector<uint32> custom_native = { 0x3842494d };

// The call being answered by the desktop (Mac thread only, but for the
// answer, which the input thread sets under the lock)
static struct {
	bool active;
	uint32 id;
	uint16 selector;
	bool std, open;		// a StandardFileReply; an Open dialog
	uint32 sp;		// the stack at the trap: return address, selector, arguments
	uint32 reply;
	uint32 pop;		// selector and argument bytes
	time_t last_poll;
} call;
static uint32 next_id = 1;
static pthread_mutex_t answer_lock = PTHREAD_MUTEX_INITIALIZER;
static bool answered, desk_gone;
static desk_file_answer answer;
static uint32 n_native, n_mac, n_fallback;

static time_t mono_secs(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec;
}

/*
 *  Before the sandbox, as root (main_macbox.cpp): the switch and the list
 *  of applications that keep the Mac's own dialogs, /etc/macbox/mac-file-dialogs
 *  (one application name per line, as the Finder shows it; root's file).
 */
void SfPrepare(void)
{
	const char *e = getenv("MACBOX_NATIVE_FILES");
	if (e && !strcmp(e, "off")) {
		sf_on = false;
		return;
	}
	// The Linux Toolbox agent shows the Mac's Standard File on purpose
	// (macfile asks for the Mac's dialog)
	mac_dialog_apps.push_back("Linux Toolbox");
	// More creators for custom_native: /etc/macbox/native-custom-dialogs,
	// root's, four characters at the start of each line
	int cfd = open("/etc/macbox/native-custom-dialogs", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	struct stat cst;
	if (cfd >= 0 && !fstat(cfd, &cst) && S_ISREG(cst.st_mode) && cst.st_uid == 0 && !(cst.st_mode & 022) &&
	    cst.st_size <= 4096) {
		char text[4097];
		ssize_t n = read(cfd, text, 4096);
		text[n > 0 ? n : 0] = 0;
		for (char *l = text; *l && custom_native.size() < 64; ) {
			size_t len = strcspn(l, "\n");
			if (len >= 4 && l[0] != '#')
				custom_native.push_back((uint8)l[0] << 24 | (uint8)l[1] << 16 | (uint8)l[2] << 8 | (uint8)l[3]);
			l += len + (l[len] == '\n');
		}
	}
	if (cfd >= 0) close(cfd);
	int fd = open("/etc/macbox/mac-file-dialogs", O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	struct stat st;
	if (fd < 0)
		return;
	if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 || (st.st_mode & 022) || st.st_size > 16384) {
		close(fd);
		return;
	}
	FILE *f = fdopen(fd, "r");
	char line[256];
	while (f && fgets(line, sizeof line, f) && mac_dialog_apps.size() < 256) {
		size_t n = strcspn(line, "\r\n");
		line[n] = 0;
		if (n && n <= 31 && line[0] != '#')
			mac_dialog_apps.push_back(line);
	}
	if (f) fclose(f); else close(fd);
}

/*
 *  The desktop's answer (input thread)
 */
static bool pstr(uint32 a, char *out, size_t max);
static uint32 place_id;		// the request SfPlaceAsk waits for, or 0
static int place_status = -1;
static vector<string> places_asked;	// each place is asked about once in a run

void SfDeskAnswer(const desk_file_answer *a)
{
	pthread_mutex_lock(&answer_lock);
	if (place_id && a->id == place_id) {
		place_status = a->status;
		pthread_mutex_unlock(&answer_lock);
		return;
	}
	answer = *a;
	answer.path[sizeof answer.path - 1] = 0;
	answered = true;
	pthread_mutex_unlock(&answer_lock);
}

void SfDeskGone(void)
{
	pthread_mutex_lock(&answer_lock);
	desk_gone = true;
	pthread_mutex_unlock(&answer_lock);
}

/*
 *  The Mac lists a place it has not been given (extfs.cpp, Mac thread).
 *  The desktop asks the user and mounts the place before it answers. The
 *  Mac stands still meanwhile: this is inside a File Manager call, where
 *  nothing else of the Mac's can run. True if the place is there now.
 *  A place is asked about once in a run, so that a refusal is not asked
 *  again by every program that looks.
 */
bool SfPlaceAsk(const char *name)
{
	if (!sf_on || !desk_window_mode || strlen(name) > 31)
		return false;
	for (size_t i = 0; i < places_asked.size(); i++)
		if (places_asked[i] == name)
			return false;
	desk_file_ask m;
	memset(&m, 0, sizeof m);
	m.kind = DESK_FILE_PLACE;
	m.id = next_id++;
	strcpy(m.name, name);
	pstr(0x910, m.app, sizeof m.app);
	pthread_mutex_lock(&answer_lock);
	bool gone = desk_gone;
	place_id = m.id;
	place_status = -1;
	pthread_mutex_unlock(&answer_lock);
	int status = -1;
	if (!gone && DeskFileAsk(&m)) {
		printf("macbox: places: the Mac looks into \"%s\"; asking the desktop (request %u)\n", name, m.id);
		time_t until = mono_secs() + 120;
		while (status < 0 && mono_secs() < until) {
			struct timespec t = { 0, 50 * 1000 * 1000 };
			nanosleep(&t, NULL);
			pthread_mutex_lock(&answer_lock);
			status = place_status;
			if (desk_gone) until = 0;
			pthread_mutex_unlock(&answer_lock);
		}
		if (status < 0)
			DeskFileCancel(m.id);
		printf("macbox: places: \"%s\" %s\n", name, status == DESK_FILE_OK ? "allowed" :
		       status < 0 ? "not answered" : "not allowed");
	}
	pthread_mutex_lock(&answer_lock);
	place_id = 0;
	pthread_mutex_unlock(&answer_lock);
	// (a refusal by the desktop, as for a Mac that is not in front, is no answer of the user's)
	if (status == DESK_FILE_CANCELLED && places_asked.size() < 64)
		places_asked.push_back(name);
	return status == DESK_FILE_OK;
}

/*
 *  Installing the patch (task level, at an idle point)
 */
static void install_patch(void)
{
	patched = true;		// once, whatever happens
	M68kRegisters r;
	memset(&r, 0, sizeof r);
	r.d[0] = 0xa9ea;
	Execute68kTrap(0xa746, &r);			// GetToolTrapAddress(_Pack3)
	uint32 orig = r.a[0];
	if (!orig || ReadMacInt32(PACK3_ENTRY) != orig) {
		fprintf(stderr, "macbox: native file dialogs: _Pack3 is not in the trap table at 0x%x; off\n", PACK3_ENTRY);
		sf_on = false;
		return;
	}
	if (orig < RAMSize - 2 && ReadMacInt16(orig) == EMUL_OP_SF_BEGIN) {
		printf("macbox: native file dialogs: _Pack3 is patched already (a restored snapshot)\n");
		tramp = seen = orig;
		return;
	}
	memset(&r, 0, sizeof r);
	r.d[0] = sizeof tramp_code;
	Execute68kTrap(0xa71e, &r);			// NewPtrSysClear()
	uint32 t = r.a[0];
	if (!t) {
		fprintf(stderr, "macbox: native file dialogs: no system heap memory; off\n");
		sf_on = false;
		return;
	}
	Host2Mac_memcpy(t, tramp_code, sizeof tramp_code);
	WriteMacInt32(t + TRAMP_ORIG, orig);
	FlushCodeCache(Mac2HostAddr(t), sizeof tramp_code);
	// Into the Toolbox trap table itself: SetToolTrapAddress at an idle
	// point would make it the current application's own patch, which the
	// Process Manager takes out whenever another application runs (as
	// audio_macbox.cpp found for SoundDispatch)
	WriteMacInt32(PACK3_ENTRY, t);
	tramp = seen = t;
	printf("macbox: native file dialogs: _Pack3 patched (trampoline at 0x%08x, original 0x%08x)\n", t, orig);
}

static void px_forget(void);

// Every SynchIdleTime at depth 0 (main_macbox.cpp)
void SfIdlePoint(M68kRegisters *r)
{
	if (!sf_on || !HasMacStarted() || (uint32)r >= RAMSize)
		return;
	if (ReadMacInt16((uint32)r - 2) & 0x0700)
		return;			// not at task level (EmulOpTrampoline's saved SR)
	// After boot: an INIT or the System may still set _Pack3 while the
	// Mac starts, and one that sets it without calling the old one would
	// drop the patch
	if (!patched && desk_window_mode && MacboxFinderSeen())
		install_patch();
	if (patched && tramp && mono_secs() >= next_check) {
		next_check = mono_secs() + 5;
		M68kRegisters q;
		memset(&q, 0, sizeof q);
		q.d[0] = 0xa9ea;
		Execute68kTrap(0xa746, &q);		// GetToolTrapAddress(_Pack3)
		if (q.a[0] != seen) {
			seen = q.a[0];
			if (seen != tramp)
				printf("macbox: native file dialogs: _Pack3 is now 0x%08x (another patch; ours at 0x%08x is %s)\n",
				       seen, tramp, "called only if it calls through");
		}
	}
	// The application stopped asking (force quit): close the dialog
	if (call.active && mono_secs() - call.last_poll > 30) {
		printf("macbox: native file dialogs: request %u abandoned by the application\n", call.id);
		DeskFileCancel(call.id);
		call.active = false;
		px_forget();	// (its hidden dialog went with the application)
	}
}

/*
 *  The call
 */
static bool ram(uint32 a, uint32 n)
{
	return a >= 0x100 && a < RAMSize && n <= RAMSize - a;
}

// A Pascal string from Mac memory, at most MAX bytes, NUL-terminated
static bool pstr(uint32 a, char *out, size_t max)
{
	out[0] = 0;
	if (!a)
		return true;
	if (!ram(a, 1))
		return false;
	uint8 n = ReadMacInt8(a);
	if (!ram(a, 1 + n))
		return false;
	if (n >= max)
		n = max - 1;
	Mac2Host_memcpy(out, a + 1, n);
	out[n] = 0;
	for (size_t i = 0; i < n; i++)
		if (!out[i]) out[i] = ' ';
	return true;
}

static bool keeps_mac_dialog(void)
{
	char app[32];
	if (!pstr(0x910, app, sizeof app))	// CurApName
		return true;
	for (size_t i = 0; i < mac_dialog_apps.size(); i++)
		if (mac_dialog_apps[i] == app)
			return true;
	return false;
}

// The folder the running application's file is in (_GetFCBInfo on
// CurApRefNum). False if the Mac does not say.
static bool app_folder(int16 *vref, uint32 *dir)
{
	static uint8 fcb[128] __attribute__((aligned(4)));
	memset(fcb, 0, sizeof fcb);
	uint32 p = Host2MacAddr(fcb);
	WriteMacInt16(p + 24, ReadMacInt16(0x900));	// ioRefNum: CurApRefNum
	WriteMacInt16(p + 28, 0);			// ioFCBIndx: by reference number
	M68kRegisters r;
	memset(&r, 0, sizeof r);
	r.a[0] = p;
	r.d[0] = 8;
	Execute68kTrap(0xa260, &r);			// _GetFCBInfo
	if ((int16)r.d[0])
		return false;
	*vref = ReadMacInt16(p + 52);			// ioFCBVRefNum
	*dir = ReadMacInt32(p + 58);			// ioFCBParID
	return true;
}

static int16 cat_info(int16 vref, uint32 dir, const uint8 *name, uint32 *type, uint16 *flags, bool *folder);
static uint32 last_creator;	// cat_info: the creator of the file it last looked at

// Is the running application one whose customised dialogs go to the
// desktop (custom_native)? Its creator is that of the file CurApRefNum
// has open.
static bool custom_goes_native(void)
{
	static uint8 fcb[128] __attribute__((aligned(4)));
	static uint8 fname[64] __attribute__((aligned(2)));
	memset(fcb, 0, sizeof fcb);
	memset(fname, 0, sizeof fname);
	uint32 p = Host2MacAddr(fcb);
	WriteMacInt32(p + 18, Host2MacAddr(fname));	// ioNamePtr
	WriteMacInt16(p + 24, ReadMacInt16(0x900));	// ioRefNum: CurApRefNum
	M68kRegisters r;
	memset(&r, 0, sizeof r);
	r.a[0] = p;
	r.d[0] = 8;
	Execute68kTrap(0xa260, &r);			// _GetFCBInfo
	if ((int16)r.d[0] || !fname[0] || fname[0] > 31)
		return false;
	uint32 type;
	uint16 flags;
	bool folder;
	last_creator = 0;
	if (cat_info(ReadMacInt16(p + 52), ReadMacInt32(p + 58), fname, &type, &flags, &folder) || folder)
		return false;
	for (size_t i = 0; i < custom_native.size(); i++)
		if (custom_native[i] == last_creator)
			return true;
	return false;
}

// The start folder: Standard File's own (SFSaveDisk, CurDirStore) if it
// is in the shared folder. A new application's is the folder it was
// started from, which is no choice of the user's: then none is named, and
// the desktop starts where this application last chose a file, or at the
// top of the shared folder.
static void start_folder(char *rel, size_t size)
{
	rel[0] = 0;
	int16 vref = -(int16)ReadMacInt16(0x214);	// SFSaveDisk
	uint32 dir = ReadMacInt32(0x398);		// CurDirStore
	int16 app_vref;
	uint32 app_dir;
	if (app_folder(&app_vref, &app_dir) && app_vref == vref && app_dir == dir)
		return;
	if (!ExtFSHostPathForDir(vref, dir, rel, size))
		rel[0] = 0;
}

static const char *why_not;	// the last reason a plain call kept the Mac's dialog

/*
 *  Customised dialogs, by proxy (CustomGetFile and CustomPutFile of the
 *  applications in custom_native, docs/native-file-dialogs.md).
 *
 *  The application names a DLOG of its own. Its first items are Standard
 *  File's, wherever the application put them; the rest are its own (a
 *  format menu, checkboxes). The desktop draws all of it:
 *   - At the call, the DLOG, its DITL and the CNTLs are read from the
 *     application's resources: the size, where each item is, what kind.
 *     Nothing of the application's runs yet, so a refusal by the desktop
 *     still leaves the Mac's own dialog untouched.
 *   - When the desktop says its dialog is open, the real dialog is made
 *     from the same DLOG, hidden, and the application's dialog hook is
 *     called as Standard File calls it (first call, null event). The
 *     state of the items is then read from the live dialog (a pop-up
 *     menu's items are often made by the hook) and sent to the desktop.
 *   - When the user uses one of those items, the desktop says which. A
 *     pop-up's control gets the new value, the hook gets the item hit,
 *     and the state is read and sent again.
 *   - Save or Open is an item hit on item 1 with the reply filled in. If
 *     the hook does not let it through, the desktop's dialog opens again.
 *  Not run: the modal-dialog filter, the activate procedure and the file
 *  filter. Not shown: items the application draws itself, and its extra
 *  push buttons (they open dialogs of the Mac's).
 */
extern bool DeskFileLayout(struct desk_file_layout *m);
extern void Execute68k(uint32 addr, M68kRegisters *r);

static struct {
	bool on;		// this call's dialog is drawn from the application's DLOG
	bool live;		// the hidden dialog exists: the hook has been called
	int16 dlg_id;
	int nstd;		// Standard File's own items: 9 (Open) or 12 (Save)
	uint32 hook, data;	// dlgHook and yourDataPtr
	uint32 dialog;
	uint32 scratch;		// system heap: 68k code at +0, a string at +128
	desk_file_ask ask;
	desk_file_layout lay;	// from the resources
} px;
static vector<desk_file_hit> hits;	// from the desktop (under answer_lock)
static M68kRegisters app_regs;		// the application's registers, for its hook

void SfDeskHit(const desk_file_hit *h)
{
	pthread_mutex_lock(&answer_lock);
	if (hits.size() < 32)
		hits.push_back(*h);
	pthread_mutex_unlock(&answer_lock);
}

struct Code {
	uint8 b[64];
	int n;
	Code() : n(0) {}
	Code &w(uint16 v) { b[n++] = v >> 8; b[n++] = v; return *this; }
	Code &l(uint32 v) { return w(v >> 16).w(v); }
};

// Run 68k code with the application's registers; d0 afterwards
static uint32 run68k(Code &c)
{
	c.w(0x4e75);					// rts
	Host2Mac_memcpy(px.scratch, c.b, c.n);
	FlushCodeCache(Mac2HostAddr(px.scratch), c.n);
	M68kRegisters r = app_regs;
	Execute68k(px.scratch, &r);
	return r.d[0];
}

static uint32 deref(uint32 h)
{
	if (!ram(h, 4))
		return 0;
	uint32 p = ReadMacInt32(h);
	if (!ReadMacInt8(0xcb2))			// MMU32Bit: a 24-bit Mac's master pointers have flags
		p &= 0x00ffffff;
	return ram(p, 2) ? p : 0;
}

static uint32 handle_size(uint32 h)
{
	M68kRegisters r = app_regs;
	r.a[0] = h;
	Execute68kTrap(0xa025, &r);			// _GetHandleSize
	return (int32)r.d[0] > 0 ? r.d[0] : 0;
}

static uint32 get_resource(uint32 type, int16 id)
{
	Code c;
	c.w(0x598f).w(0x2f3c).l(type).w(0x3f3c).w(id).w(0xa9a0).w(0x201f);	// _GetResource
	return run68k(c);
}

static int16 call_hook(int16 item)
{
	Code c;
	c.w(0x558f).w(0x3f3c).w(item).w(0x2f3c).l(px.dialog).w(0x2f3c).l(px.data);
	c.w(0x4eb9).l(px.hook).w(0x301f);		// jsr hook; move.w (sp)+,d0
	return (int16)run68k(c);
}

// Text for the desktop from MacRoman bytes
static void host_text(char *out, size_t size, const uint8 *in, size_t n)
{
	size_t o = 0;
	for (size_t i = 0; i < n && o + 4 < size; i++) {
		uint8 ch = in[i];
		if (ch == 0xc9) { memcpy(out + o, "...", 3); o += 3; }	// an ellipsis
		else if (ch == 0xd2 || ch == 0xd3) out[o++] = '"';
		else if (ch == 0xd4 || ch == 0xd5) out[o++] = '\'';
		else out[o++] = ch >= 32 && ch < 127 ? ch : ch == 13 ? ' ' : '?';
	}
	out[o] = 0;
}

// The same from Mac memory, at most 255 bytes
static void mac_text(char *out, size_t size, uint32 at, uint32 n)
{
	uint8 buf[256];
	if (n > 255) n = 255;
	if (!ram(at, n)) n = 0;
	Mac2Host_memcpy(buf, at, n);
	host_text(out, size, buf, n);
}

static void px_forget(void)
{
	memset(&px, 0, sizeof px);
}

static void px_reset(void)
{
	if (px.scratch) {
		M68kRegisters r = app_regs;
		r.a[0] = px.scratch;
		Execute68kTrap(0xa01f, &r);		// DisposePtr
	}
	px_forget();
}

// A resource, copied out (the next Toolbox call may move it)
static bool resource_bytes(uint32 type, int16 id, vector<uint8> &out)
{
	uint32 h = get_resource(type, id), p = deref(h);
	uint32 n = p ? handle_size(h) : 0;
	p = deref(h);
	if (!p || !n || n > 16384 || !ram(p, n))
		return false;
	out.resize(n);
	Mac2Host_memcpy(&out[0], p, n);
	return true;
}

static int16 be16(const uint8 *p) { return (int16)(p[0] << 8 | p[1]); }

// The layout of the application's dialog, from its resources. False (and
// why_not): the desktop cannot show this one; the Mac's own dialog then.
static bool build_layout(void)
{
	desk_file_layout &L = px.lay;
	memset(&L, 0, sizeof L);
	vector<uint8> dlog, ditl;
	if (!resource_bytes(0x444c4f47, px.dlg_id, dlog) || dlog.size() < 20) {	// 'DLOG'
		why_not = "its dialog (DLOG) cannot be read";
		return false;
	}
	L.w = be16(&dlog[6]) - be16(&dlog[2]);
	L.h_ = be16(&dlog[4]) - be16(&dlog[0]);
	if (!resource_bytes(0x4449544c, be16(&dlog[18]), ditl) || ditl.size() < 2) {	// 'DITL'
		why_not = "its dialog's items (DITL) cannot be read";
		return false;
	}
	int n = be16(&ditl[0]) + 1;
	if (n < px.nstd) {
		why_not = "its dialog has fewer items than Standard File's";
		return false;
	}
	size_t q = 2, menu_used = 0;
	(void)menu_used;
	for (int i = 1; i <= n; i++) {
		if (q + 14 > ditl.size())
			break;
		const uint8 *it = &ditl[q];
		int16 top = be16(it + 4), left = be16(it + 6), bottom = be16(it + 8), right = be16(it + 10);
		uint8 kind = it[12] & 0x7f, len = it[13];
		bool off = it[12] & 0x80;
		const uint8 *data = it + 14;
		if (q + 14 + len > ditl.size())
			break;
		q += 14 + len + (len & 1);
		bool hidden = left >= 8192;
		if (i <= px.nstd) {
			// Standard File's own: 3 is balloon help; Eject, Desktop and
			// New Folder only where the application kept the button
			bool button = kind == 4;
			if (i == 3 || hidden || ((i == 5 || i == 6 || i == 12) && !button))
				continue;
			L.std[i - 1][0] = top; L.std[i - 1][1] = left; L.std[i - 1][2] = bottom; L.std[i - 1][3] = right;
			continue;
		}
		if (hidden)
			continue;
		desk_file_item x;
		memset(&x, 0, sizeof x);
		x.number = i;
		x.top = top; x.left = left; x.bottom = bottom; x.right = right;
		x.flags = off ? DESK_FI_DISABLED : 0;
		switch (kind) {
		case 5: case 6:			// a checkbox, a radio button
			x.kind = kind == 5 ? DESK_FI_CHECK : DESK_FI_RADIO;
			host_text(x.text, sizeof x.text, data, len);
			break;
		case 7: {			// a control from a CNTL resource
			vector<uint8> cntl;
			if (len < 2 || !resource_bytes(0x434e544c, be16(data), cntl) || cntl.size() < 23) {
				why_not = "a control of its dialog (CNTL) cannot be read";
				return false;
			}
			int16 proc = be16(&cntl[16]);
			if (proc >> 4 == 63) x.kind = DESK_FI_POPUP;		// the pop-up menu CDEF
			else if (proc == 1 || proc == 2) x.kind = proc == 1 ? DESK_FI_CHECK : DESK_FI_RADIO;
			else if (proc == 0) continue;				// a push button
			else {
				why_not = "a control of its dialog is of a kind the desktop does not have";
				return false;
			}
			size_t tl = cntl[22];
			if (23 + tl <= cntl.size())
				host_text(x.text, sizeof x.text, &cntl[23], tl);
			break;
		}
		case 8:				// static text
			x.kind = DESK_FI_TEXT;
			x.flags = 0;
			host_text(x.text, sizeof x.text, data, len);
			break;
		case 64:			// a picture: only a line is drawn
			if (bottom - top > 2)
				continue;
			x.kind = DESK_FI_LINE;
			break;
		case 4:				// a push button: not shown. One without a title is
						// named by the hook (a "Select" button): not ours.
			if (!len) {
				why_not = "its dialog has a button the application names itself";
				return false;
			}
			continue;
		case 0:				// drawn by the application
			if (!off) {
				why_not = "its dialog has an item the application draws and handles itself";
				return false;
			}
			continue;
		case 16:			// another text to edit
			why_not = "its dialog has a text field of its own";
			return false;
		default:
			continue;
		}
		if (L.nitems < DESK_FILE_ITEMS)
			L.items[L.nitems++] = x;
	}
	return true;
}

// Item NO of the live dialog: its handle, rectangle and type
static bool live_item(int no, uint32 *handle, int16 rect[4], uint8 *type)
{
	uint32 p = deref(ReadMacInt32(px.dialog + 156));	// DialogRecord.items
	if (!p)
		return false;
	int n = (int16)ReadMacInt16(p) + 1;
	uint32 q = p + 2;
	for (int i = 1; i <= n && ram(q, 14); i++) {
		uint8 len = ReadMacInt8(q + 13);
		if (i == no) {
			*handle = ReadMacInt32(q);
			for (int k = 0; k < 4; k++)
				rect[k] = ReadMacInt16(q + 4 + 2 * k);
			*type = ReadMacInt8(q + 12);
			return true;
		}
		q += 14 + len + (len & 1);
	}
	return false;
}

// The name in the dialog's text item, for a hook that reads it
static void set_name(const char *name)
{
	uint32 h;
	int16 rect[4];
	uint8 type;
	size_t n = strlen(name);
	if (px.nstd < 12 || n > 31 || !live_item(10, &h, rect, &type) || (type & 0x7f) != 16)
		return;
	WriteMacInt8(px.scratch + 128, n);
	Host2Mac_memcpy(px.scratch + 129, name, n);
	Code c;
	c.w(0x2f3c).l(h).w(0x2f3c).l(px.scratch + 128).w(0xa98f);	// _SetIText
	run68k(c);
}

// Read the application's items from the live dialog and tell the desktop
static void send_state(void)
{
	desk_file_layout out = px.lay;
	out.id = call.id;
	out.nitems = 0;
	size_t used = 0;
	for (int i = 0; i < px.lay.nitems; i++) {
		desk_file_item x = px.lay.items[i];
		uint32 h;
		int16 rect[4];
		uint8 type;
		if (!live_item(x.number, &h, rect, &type) || rect[1] >= 8192)
			continue;		// hidden by the hook
		x.top = rect[0]; x.left = rect[1]; x.bottom = rect[2]; x.right = rect[3];
		if (x.kind == DESK_FI_CHECK || x.kind == DESK_FI_RADIO || x.kind == DESK_FI_POPUP) {
			uint32 c = deref(h);
			if (!c || !ram(c, 296) || !ReadMacInt8(c + 16))		// contrlVis
				continue;
			x.flags = (type & 0x80) || ReadMacInt8(c + 17) == 255 ? DESK_FI_DISABLED : 0;	// contrlHilite
			x.value = (int16)ReadMacInt16(c + 18);			// contrlValue
			mac_text(x.text, sizeof x.text, c + 41, ReadMacInt8(c + 40));	// contrlTitle
			if (x.kind == DESK_FI_POPUP) {
				// contrlData: the pop-up's private data, which starts with its MenuHandle
				uint32 pd = deref(ReadMacInt32(c + 28));
				uint32 m = pd ? deref(ReadMacInt32(pd)) : 0;
				if (!m || !ram(m, 15))
					continue;
				uint32 flags = ReadMacInt32(m + 10);		// enableFlags
				uint32 at = m + 15 + ReadMacInt8(m + 14);	// past the title
				x.menu = used;
				x.dim = flags & 1 ? ~flags & ~1u : ~1u;
				while (x.nmenu < 64 && ram(at, 1) && ReadMacInt8(at)) {
					uint8 len = ReadMacInt8(at);
					char text[80];
					mac_text(text, sizeof text, at + 1, len);
					size_t tl = strlen(text) + 1;
					if (used + tl > sizeof out.menu - 1)
						break;
					memcpy(out.menu + used, text, tl);
					used += tl;
					x.nmenu++;
					at += 1 + len + 4;
				}
			}
		} else if (x.kind == DESK_FI_TEXT) {
			uint32 n = handle_size(h), t = deref(h);
			if (t && n)
				mac_text(x.text, sizeof x.text, t, n);
		}
		out.items[out.nitems++] = x;
	}
	DeskFileLayout(&out);
}

// The desktop's dialog is open: make the real one, hidden, and let the
// application's hook set it up
static void proxy_start(void)
{
	uint32 dh = get_resource(0x444c4f47, px.dlg_id), d = deref(dh);
	if (!d || !ram(d, 20)) {
		px.on = false;
		return;
	}
	uint8 visible = ReadMacInt8(d + 10);
	WriteMacInt8(d + 10, 0);			// (in memory only: the resource is not written)
	Code c;
	c.w(0x598f).w(0x3f3c).w(px.dlg_id).w(0x42a7).w(0x2f3c).l(0xffffffff).w(0xa97c).w(0x201f);	// _GetNewDialog
	px.dialog = run68k(c);
	if ((d = deref(dh)) != 0)
		WriteMacInt8(d + 10, visible);
	if (!px.dialog || !ram(px.dialog, 170)) {
		printf("macbox: native file dialogs: the application's dialog %d could not be made; its items stay as in the resource\n", px.dlg_id);
		px.on = false;
		return;
	}
	Code w;
	w.w(0x2f3c).l(px.dialog).w(0x2f3c).l(0x73746466).w(0xa918);	// _SetWRefCon: 'stdf', Standard File's main dialog
	run68k(w);
	px.live = true;
	set_name(px.ask.name);
	int16 first = call_hook(-1);			// sfHookFirstCall
	call_hook(100);					// sfHookNullEvent
	printf("macbox: native file dialogs: request %u: dialog %d made, its hook called (first call returned %d)\n",
	       call.id, px.dlg_id, first);
	send_state();
}

static void proxy_end(void)
{
	if (px.live) {
		call_hook(-2);				// sfHookLastCall
		Code c;
		c.w(0x2f3c).l(px.dialog).w(0xa983);	// _DisposDialog
		run68k(c);
	}
	px_reset();
}

// The user used one of the application's items in the desktop's dialog
static void proxy_hit(const desk_file_hit &h)
{
	if (h.item == 0) {
		if (!px.live) proxy_start();
		else send_state();		// (asked again after the hook refused)
		return;
	}
	if (!px.live)
		return;
	char name[32];
	memcpy(name, h.name, sizeof name);
	name[31] = 0;
	set_name(name);
	for (int i = 0; i < px.lay.nitems; i++) {
		const desk_file_item &x = px.lay.items[i];
		if (x.number != h.item)
			continue;
		uint32 ctl;
		int16 rect[4];
		uint8 type;
		if (x.kind == DESK_FI_POPUP && h.value >= 1 && h.value <= 64 && live_item(x.number, &ctl, rect, &type)) {
			Code c;
			c.w(0x2f3c).l(ctl).w(0x3f3c).w(h.value).w(0xa963);	// _SetCtlValue
			run68k(c);
		}
		int16 res = call_hook(h.item);
		call_hook(100);
		printf("macbox: native file dialogs: request %u: item %d used (value %d), the hook returned %d\n",
		       call.id, h.item, h.value, res);
		send_state();
		return;
	}
}


static bool begin(M68kRegisters *r)
{
	why_not = NULL;
	if (!sf_on || !desk_window_mode)
		return false;
	uint32 sp = r->a[7];
	if (!ram(sp, 32)) {
		why_not = "the stack is outside Mac RAM";
		return false;
	}
	uint16 sel = ReadMacInt16(sp + 4);
	uint32 a = sp + 6;			// the last argument (Pascal pushes left to right)
	desk_file_ask m;
	memset(&m, 0, sizeof m);
	uint32 reply, filter = 0, hook = 0, types = 0, prompt = 0, name = 0;
	int16 ntypes = -1;
	uint32 pop;
	switch (sel) {
	case 5:		// StandardPutFile(prompt, defaultName, VAR reply)
		reply = ReadMacInt32(a); name = ReadMacInt32(a + 4); prompt = ReadMacInt32(a + 8);
		m.kind = DESK_FILE_SAVE; pop = 2 + 12;
		break;
	case 6:		// StandardGetFile(fileFilter, numTypes, typeList, VAR reply)
		reply = ReadMacInt32(a); types = ReadMacInt32(a + 4); ntypes = ReadMacInt16(a + 8);
		filter = ReadMacInt32(a + 10);
		m.kind = DESK_FILE_OPEN; pop = 2 + 14;
		break;
	case 1:		// SFPutFile(where, prompt, origName, dlgHook, VAR reply)
		reply = ReadMacInt32(a); hook = ReadMacInt32(a + 4); name = ReadMacInt32(a + 8);
		prompt = ReadMacInt32(a + 12);
		m.kind = DESK_FILE_SAVE; pop = 2 + 20;
		break;
	case 2:		// SFGetFile(where, prompt, fileFilter, numTypes, typeList, dlgHook, VAR reply)
		reply = ReadMacInt32(a); hook = ReadMacInt32(a + 4); types = ReadMacInt32(a + 8);
		ntypes = ReadMacInt16(a + 12); filter = ReadMacInt32(a + 14);
		m.kind = DESK_FILE_OPEN; pop = 2 + 26;
		break;
	// The custom calls run the application's code in the dialog: the
	// Mac's own, but for the applications tried without it (custom_native)
	case 7:		// CustomPutFile(prompt, defaultName, VAR reply, dlgID, where, dlgHook, filterProc,
			//               activeList, activateProc, yourDataPtr)
		reply = ReadMacInt32(a + 26); name = ReadMacInt32(a + 30); prompt = ReadMacInt32(a + 34);
		hook = 1;
		m.kind = DESK_FILE_SAVE; pop = 2 + 38;
		break;
	case 8:		// CustomGetFile(fileFilter, numTypes, typeList, VAR reply, dlgID, where, dlgHook,
			//               filterProc, activeList, activateProc, yourDataPtr)
		reply = ReadMacInt32(a + 26); types = ReadMacInt32(a + 30); ntypes = ReadMacInt16(a + 34);
		hook = 1;
		m.kind = DESK_FILE_OPEN; pop = 2 + 40;
		break;
	default:
		why_not = sel == 3 || sel == 4 ? "a custom call (SFPGetFile or SFPPutFile)" : NULL;
		return false;
	}
	bool custom = false;
	if (hook || filter) {
		custom = custom_goes_native();
		if (!custom) {
			why_not = sel == 7 || sel == 8 ? "a custom call (CustomGetFile or CustomPutFile)"
						       : "the application passes a filter or a hook";
			return false;
		}
		if (ntypes > DESK_FILE_TYPES)
			ntypes = -1;	// (its filter chose among them: every file)
	}
	// A customised dialog with a hook: drawn from the application's DLOG
	app_regs = *r;
	px_reset();
	if (custom && (sel == 7 || sel == 8) && (int16)ReadMacInt16(a + 24) && ReadMacInt32(a + 16)) {
		M68kRegisters q = *r;
		q.d[0] = 256;
		Execute68kTrap(0xa71e, &q);			// NewPtrSysClear()
		px.scratch = q.a[0];
		px.dlg_id = ReadMacInt16(a + 24);
		px.hook = ReadMacInt32(a + 16);
		px.data = ReadMacInt32(a);
		px.nstd = sel == 7 ? 12 : 9;
		if (!px.scratch || !build_layout()) {
			if (!why_not) why_not = "no memory";
			px_reset();
			return false;
		}
		px.on = true;
	}
	if (!ram(reply, 88) || !ram(sp, pop + 4)) {
		why_not = "arguments outside Mac RAM";
		return false;
	}
	if (m.kind == DESK_FILE_OPEN) {
		if (ntypes > DESK_FILE_TYPES) {
			why_not = "more than four file types";
			return false;
		}
		if (ntypes > 0) {		// (-1, and 0, show every file)
			if (!ram(types, 4 * ntypes))
				return false;
			m.ntypes = ntypes;
			for (int i = 0; i < ntypes; i++)
				m.types[i] = ReadMacInt32(types + 4 * i);
		}
	}
	if (!pstr(prompt, m.prompt, sizeof m.prompt) || !pstr(name, m.name, sizeof m.name) ||
	    !pstr(0x910, m.app, sizeof m.app))
		return false;
	if (keeps_mac_dialog()) {
		why_not = "listed in /etc/macbox/mac-file-dialogs";
		return false;
	}
	// One at a time. One the application stopped asking about long ago
	// (force quit) is given up.
	if (call.active) {
		if (mono_secs() - call.last_poll < 5) {
			why_not = "another dialog is open";
			return false;
		}
		DeskFileCancel(call.id);
		call.active = false;
	}
	pthread_mutex_lock(&answer_lock);
	bool gone = desk_gone;
	answered = false;
	pthread_mutex_unlock(&answer_lock);
	if (gone) {
		why_not = "the desktop went away";
		return false;
	}
	start_folder(m.dir, sizeof m.dir);
	m.id = next_id++;
	pthread_mutex_lock(&answer_lock);
	hits.clear();
	pthread_mutex_unlock(&answer_lock);
	if (px.on) {
		px.lay.id = m.id;
		DeskFileLayout(&px.lay);
		px.ask = m;
	}
	if (!DeskFileAsk(&m)) {
		why_not = "could not ask the desktop";
		px_reset();
		return false;
	}
	printf("macbox: native file dialogs: %s asks for %s (selector %u%s), request %u\n", m.app,
	       m.kind == DESK_FILE_SAVE ? "Save" : "Open", sel,
	       px.on ? ", with the items of its own dialog" : custom ? ", its hooks not run" : "", m.id);
	call.active = true;
	call.id = m.id;
	call.selector = sel;
	call.std = sel >= 5;
	call.open = m.kind == DESK_FILE_OPEN;
	call.sp = sp;
	call.reply = reply;
	call.pop = pop;
	call.last_poll = mono_secs();
	return true;
}

// HFSDispatch (_OpenWD 1, _GetCatInfo 9) with a parameter block in Mac memory
static uint8 pb[128] __attribute__((aligned(4)));
static uint8 pb_name[64] __attribute__((aligned(2)));

static int16 cat_info(int16 vref, uint32 dir, const uint8 *name, uint32 *type, uint16 *flags, bool *folder)
{
	memset(pb, 0, sizeof pb);
	memcpy(pb_name, name, name[0] + 1);
	uint32 p = Host2MacAddr(pb);
	WriteMacInt32(p + 18, Host2MacAddr(pb_name));	// ioNamePtr
	WriteMacInt16(p + 22, vref);			// ioVRefNum
	WriteMacInt16(p + 28, 0);			// ioFDirIndex
	WriteMacInt32(p + 48, dir);			// ioDirID
	M68kRegisters r;
	memset(&r, 0, sizeof r);
	r.a[0] = p;
	r.d[0] = 9;
	Execute68kTrap(0xa260, &r);			// _GetCatInfo
	int16 err = (int16)r.d[0];
	if (!err) {
		*folder = ReadMacInt8(p + 30) & 0x10;	// ioFlAttrib
		*type = ReadMacInt32(p + 32);		// ioFlFndrInfo.fdType
		*flags = ReadMacInt16(p + 40);		// ioFlFndrInfo.fdFlags
		last_creator = ReadMacInt32(p + 36);	// ioFlFndrInfo.fdCreator
	}
	return err;
}

static int16 open_wd(int16 vref, uint32 dir, int16 *wd)
{
	memset(pb, 0, sizeof pb);
	uint32 p = Host2MacAddr(pb);
	WriteMacInt16(p + 22, vref);			// ioVRefNum
	WriteMacInt32(p + 28, 0x4552494b);		// ioWDProcID 'ERIK', Standard File's
	WriteMacInt32(p + 48, dir);			// ioWDDirID
	M68kRegisters r;
	memset(&r, 0, sizeof r);
	r.a[0] = p;
	r.d[0] = 1;
	Execute68kTrap(0xa260, &r);			// _OpenWD
	*wd = ReadMacInt16(p + 22);
	return (int16)r.d[0];
}

// Fill in the reply. False: the Mac cannot use the answer; its own dialog then.
static bool fill_reply(const desk_file_answer &a)
{
	bool std = call.std;
	uint32 rp = call.reply;
	if (a.status == DESK_FILE_CANCELLED) {
		WriteMacInt8(rp, 0);			// sfGood / good: false
		WriteMacInt8(rp + 1, 0);
		return true;
	}
	int16 vref;
	uint32 parent, type = 0;
	uint8 name[64];
	if (!ExtFSFileForHostPath(a.path, &vref, &parent, name)) {
		printf("macbox: native file dialogs: the Mac has no file for \"%s\" (%s)\n", a.path, ExtFSLookupWhy());
		return false;
	}
	uint16 flags = 0;
	bool folder = false;
	bool open = call.open;
	int16 err = cat_info(vref, parent, name, &type, &flags, &folder);
	if (open && (err || folder)) {
		printf("macbox: native file dialogs: \"%s\" is not a file the Mac sees (%d)\n", a.path, err);
		return false;
	}
	if (!open && !err && folder)
		return false;
	if (!open)
		type = 0;
	if (std) {
		// StandardFileReply
		Mac_memset(rp, 0, 88);
		WriteMacInt8(rp, 1);			// sfGood
		WriteMacInt8(rp + 1, !open && !err ? 1 : 0);	// sfReplacing
		WriteMacInt32(rp + 2, type);		// sfType
		WriteMacInt16(rp + 6, vref);		// sfFile.vRefNum
		WriteMacInt32(rp + 8, parent);		// sfFile.parID
		Host2Mac_memcpy(rp + 12, name, name[0] + 1);	// sfFile.name
		WriteMacInt16(rp + 76, 0);		// sfScript: smRoman
		WriteMacInt16(rp + 78, open ? flags : 0);	// sfFlags
	} else {
		// SFReply: a working directory for the folder
		int16 wd;
		if (open_wd(vref, parent, &wd))
			return false;
		Mac_memset(rp, 0, 74);
		WriteMacInt8(rp, 1);			// good
		WriteMacInt32(rp + 2, type);		// fType
		WriteMacInt16(rp + 6, wd);		// vRefNum
		Host2Mac_memcpy(rp + 10, name, name[0] + 1);	// fName
	}
	// the next dialog starts here, as with Standard File
	WriteMacInt16(0x214, -vref);			// SFSaveDisk
	WriteMacInt32(0x398, parent);			// CurDirStore
	return true;
}

// The call ends without a file, after the application's hook has run:
// its dialog is taken down as after Cancel
static int end_cancelled(M68kRegisters *r)
{
	call_hook(2);				// sfItemCancelButton
	proxy_end();
	WriteMacInt8(call.reply, 0);
	WriteMacInt8(call.reply + 1, 0);
	call.active = false;
	r->d[1] = call.pop;
	return SF_DONE;
}

static int poll_answer(M68kRegisters *r)
{
	if (!call.active || r->a[7] != call.sp) {
		px_forget();
		return SF_FALLBACK;	// (a snapshot restored meanwhile, or confusion)
	}
	call.last_poll = mono_secs();
	app_regs = *r;
	vector<desk_file_hit> hs;
	pthread_mutex_lock(&answer_lock);
	bool have = answered && answer.id == call.id, gone = desk_gone;
	desk_file_answer a = answer;
	if (have) answered = false;
	hs.swap(hits);
	pthread_mutex_unlock(&answer_lock);
	for (size_t i = 0; i < hs.size(); i++)
		if (px.on && hs[i].id == call.id)
			proxy_hit(hs[i]);
	if (!have && !gone)
		return 0;
	if (gone || a.status == DESK_FILE_REFUSED) {
		printf("macbox: native file dialogs: request %u: the desktop %s; %s\n", call.id,
		       gone ? "went away" : "refused (its log says why)",
		       px.live ? "cancelled, since the application's hook has run" : "the Mac's own dialog");
		if (px.live)
			return end_cancelled(r);
		n_mac++;
		call.active = false;
		px_reset();
		return SF_FALLBACK;
	}
	if (!fill_reply(a)) {
		if (px.live)
			return end_cancelled(r);
		n_fallback++;
		call.active = false;
		px_reset();
		return SF_FALLBACK;
	}
	if (px.live && a.status == DESK_FILE_OK) {
		// Standard File's default button, with the reply filled in
		const char *base = strrchr(a.path, '/');
		set_name(base ? base + 1 : a.path);
		int16 res = call_hook(1);
		if (res != 1) {
			// the hook does not let it through: the dialog again
			printf("macbox: native file dialogs: request %u: the hook answered %d to the default button; asking again\n",
			       call.id, res);
			WriteMacInt8(call.reply, 0);
			px.ask.id = call.id = next_id++;
			send_state();
			if (!DeskFileAsk(&px.ask))
				return end_cancelled(r);
			return 0;
		}
		proxy_end();
	} else if (px.live) {
		call_hook(2);
		proxy_end();
	} else
		px_reset();
	call.active = false;
	n_native++;
	printf("macbox: native file dialogs: request %u answered: %s\n", call.id,
	       a.status == DESK_FILE_CANCELLED ? "cancelled" : a.path);
	r->d[1] = call.pop;
	return SF_DONE;
}

bool SfEmulOp(uint16 opcode, M68kRegisters *r)
{
	if (opcode == EMUL_OP_SF_BEGIN) {
		r->d[0] = begin(r) ? SF_WAIT : SF_ORIGINAL;
		if (!r->d[0]) {
			n_mac++;
			if (why_not)
				printf("macbox: native file dialogs: the Mac's own dialog: %s\n", why_not);
		}
		return true;
	}
	if (opcode == EMUL_OP_SF_POLL) {
		r->d[0] = poll_answer(r);
		return true;
	}
	return false;
}
