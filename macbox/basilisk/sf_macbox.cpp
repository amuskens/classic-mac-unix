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
#include "sf_proxy.h"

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
		SfProxyForget();	// (its hidden dialog went with the application)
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
 *  Customised dialogs (CustomGetFile and CustomPutFile of the applications
 *  in custom_native): sf_proxy.cpp reads the application's dialog and runs
 *  its hook; here is what it needs of the desktop.
 */
extern bool DeskFileLayout(uint32 id, const struct sfl_layout *l);
static desk_file_ask asked;		// the request, to ask again when the hook refuses
static vector<desk_file_hit> hits;	// from the desktop (under answer_lock)

void SfDeskHit(const desk_file_hit *h)
{
	pthread_mutex_lock(&answer_lock);
	if (hits.size() < 32)
		hits.push_back(*h);
	pthread_mutex_unlock(&answer_lock);
}

// Text for the desktop from MacRoman bytes: ASCII, which its own font has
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

static void proxy_layout(uint32 id, const sfl_layout *l) { DeskFileLayout(id, l); }
static void proxy_log(const char *line) { printf("macbox: native file dialogs: %s\n", line); }
static const SfProxyHost proxy_host = { proxy_layout, host_text, proxy_log };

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
	SfProxyInit(&proxy_host);
	SfProxyEnter(r);
	SfProxyEnd();
	if (!pstr(name, m.name, sizeof m.name)) {
		why_not = "the file's name is outside Mac RAM";
		return false;
	}
	if (custom && (sel == 7 || sel == 8) && (int16)ReadMacInt16(a + 24) && ReadMacInt32(a + 16)) {
		SfProxyCall c = { (int16)ReadMacInt16(a + 24), ReadMacInt32(a + 16), ReadMacInt32(a), sel == 7, m.name };
		why_not = SfProxyPrepare(&c);
		if (why_not)
			return false;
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
			// The list may be at address 0: some applications pass NIL
			// for a list they wrote there, and Standard File reads it
			if (types >= RAMSize || RAMSize - types < 4 * (uint32)ntypes) {
				why_not = "the list of file types is outside Mac RAM";
				return false;
			}
			m.ntypes = ntypes;
			for (int i = 0; i < ntypes; i++)
				m.types[i] = ReadMacInt32(types + 4 * i);
		}
	}
	if (!pstr(prompt, m.prompt, sizeof m.prompt) || !pstr(0x910, m.app, sizeof m.app)) {
		why_not = "the prompt is outside Mac RAM";
		return false;
	}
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
	if (SfProxyOn())
		SfProxyShow(m.id);
	asked = m;
	if (!DeskFileAsk(&m)) {
		why_not = "could not ask the desktop";
		SfProxyEnd();
		return false;
	}
	printf("macbox: native file dialogs: %s asks for %s (selector %u%s), request %u\n", m.app,
	       m.kind == DESK_FILE_SAVE ? "Save" : "Open", sel,
	       SfProxyOn() ? ", with the items of its own dialog" : custom ? ", its hooks not run" : "", m.id);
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
	SfProxyCancel();
	WriteMacInt8(call.reply, 0);
	WriteMacInt8(call.reply + 1, 0);
	call.active = false;
	r->d[1] = call.pop;
	return SF_DONE;
}

// The file selected in the desktop's Open dialog, for the application's
// hook: in the reply record, with sfGood false, as Standard File has it
static void fill_selection(const char *path)
{
	desk_file_answer a;
	memset(&a, 0, sizeof a);
	a.status = DESK_FILE_OK;
	snprintf(a.path, sizeof a.path, "%s", path);
	uint16 disk = ReadMacInt16(0x214);		// SFSaveDisk and CurDirStore: only a choice moves them
	uint32 dir = ReadMacInt32(0x398);
	if (!path[0] || !fill_reply(a))
		Mac_memset(call.reply, 0, 88);
	WriteMacInt8(call.reply, 0);
	WriteMacInt16(0x214, disk);
	WriteMacInt32(0x398, dir);
}

static int poll_answer(M68kRegisters *r)
{
	if (!call.active || r->a[7] != call.sp) {
		SfProxyForget();
		return SF_FALLBACK;	// (a snapshot restored meanwhile, or confusion)
	}
	call.last_poll = mono_secs();
	SfProxyEnter(r);
	vector<desk_file_hit> hs;
	pthread_mutex_lock(&answer_lock);
	bool have = answered && answer.id == call.id, gone = desk_gone;
	desk_file_answer a = answer;
	if (have) answered = false;
	hs.swap(hits);
	pthread_mutex_unlock(&answer_lock);
	for (size_t i = 0; i < hs.size(); i++)
		if (hs[i].id == call.id) {
			hs[i].name[sizeof hs[i].name - 1] = 0;
			if (hs[i].item != SFL_LIST)
				SfProxyHit(call.id, hs[i].item, hs[i].value, hs[i].name);
			else if (SfProxyOn() && call.std && call.open)
				fill_selection(hs[i].name);
		}
	if (!have && !gone) {
		// (every other poll: about 5 times a second)
		static int turn;
		if (!hs.empty() || (++turn & 1))
			SfProxyIdle(call.id);
		return 0;
	}
	if (gone || a.status == DESK_FILE_REFUSED) {
		printf("macbox: native file dialogs: request %u: the desktop %s; %s\n", call.id,
		       gone ? "went away" : "refused (its log says why)",
		       SfProxyLive() ? "cancelled, since the application's hook has run" : "the Mac's own dialog");
		if (SfProxyLive())
			return end_cancelled(r);
		n_mac++;
		call.active = false;
		SfProxyEnd();
		return SF_FALLBACK;
	}
	if (!fill_reply(a)) {
		if (SfProxyLive())
			return end_cancelled(r);
		n_fallback++;
		call.active = false;
		SfProxyEnd();
		return SF_FALLBACK;
	}
	if (SfProxyLive() && a.status == DESK_FILE_OK) {
		const char *base = strrchr(a.path, '/');
		int16 res = SfProxyAccept(base ? base + 1 : a.path);
		if (res != 1) {
			// the hook does not let it through: the dialog again
			printf("macbox: native file dialogs: request %u: the hook answered %d to the default button; asking again\n",
			       call.id, res);
			WriteMacInt8(call.reply, 0);
			asked.id = call.id = next_id++;
			SfProxyShow(call.id);
			if (!DeskFileAsk(&asked))
				return end_cancelled(r);
			return 0;
		}
		SfProxyEnd();
	} else
		SfProxyCancel();	// (without a hook that ran: only forgotten)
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
