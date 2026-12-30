/*
 *  rtb_macbox.cpp - Remote Toolbox: Linux programs use the Mac OS Toolbox
 *  of this macbox for their UI (alerts, text input, simple dialogs,
 *  Standard File), and the Linux <-> Mac shared clipboard.
 *  Protocol and design: docs/remote-toolbox.md, macbox/rtb_proto.h.
 *
 *  Three parts, one lock (rtb_lock):
 *
 *  1. A server thread (all signals blocked, like macbox's other helper
 *     threads) owns a Unix socket, by default
 *     /run/macbox/<uid>/<instance>/toolbox (one per Mac), mode 0600 in 0700
 *     directories. Every connection is checked with SO_PEERCRED: only the
 *     user macbox runs as (and root) may talk to it, and no process of
 *     another Mac's box (docs/sandbox.md: the Linux Terminal shells of the
 *     other Macs do not even see /run/macbox).
 *     It reads framed requests from the Linux tools (macbox/mactool.c),
 *     answers PING and the clipboard itself, and queues UI requests for
 *     the Mac, with their strings converted to MacRoman.
 *
 *  2. A Mac driver, ".LinuxToolbox", built like .LinuxPTY (pty_macbox.cpp):
 *     a 68k stub whose entries are EMUL_OPs 0x71E8-0x71EC, handed to
 *     RtbEmulOp() by main_macbox.cpp. The Mac agent "Linux Toolbox"
 *     (tools/toolbox/) polls it with Status calls from its event loop,
 *     shows the dialog with the real Toolbox, and returns the answer with a
 *     Control call. All of that runs on the Mac thread and never blocks:
 *     the reply is put in the client's output buffer and the server thread
 *     is woken through a pipe to send it.
 *
 *  3. The clipboard (Basilisk's clip.h interface, replacing clip_dummy):
 *     PutScrap('TEXT') from any Mac application is kept here (that is what
 *     macpaste reads), and text set from Linux (maccopy) is put into the
 *     Mac scrap the next time a Mac application calls GetScrap(), the way
 *     Basilisk's clip_unix.cpp does it. In a window of the native desktop
 *     the Mac also shares the desktop's session clipboard (TEXT, styl,
 *     PICT): what Mac applications copy goes to the desktop, and the
 *     desktop's clipboard comes in when the Mac's window is brought to the
 *     front (RtbDeskClip*, called from video_desk.cpp; docs/desktop.md).
 *
 *  The Mac side can only answer requests that Linux made: it cannot start
 *  programs, open files or reach the socket. Everything it hands back is
 *  bounds-checked here before anything is parsed.
 *
 *  (C) 2026 apple-linux project, GPL v2 (same as Basilisk II).
 */

#include "sysdeps.h"

#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <pthread.h>
#include <time.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <dirent.h>
#include <deque>
#include <new>
#include <vector>
#include <string>

#include "cpu_emulation.h"
#include "main.h"
#include "macos_util.h"
#include "user_macbox.h"
#include "sandbox_macbox.h"
#include "prefs.h"
#include "clip.h"
#include "emul_op.h"
#include "snapshot.h"

#include "../rtb_proto.h"
#include "../rtb_charset.h"
#include "../../desktop/src/deskproto.h"

using std::vector;
using std::deque;
using std::string;

enum {
	EMUL_OP_RTB_OPEN = 0x71e8,
	EMUL_OP_RTB_PRIME,
	EMUL_OP_RTB_CONTROL,
	EMUL_OP_RTB_STATUS,
	EMUL_OP_RTB_CLOSE,
	EMUL_OP_RTB_LAST = EMUL_OP_RTB_CLOSE
};

static const uint16 RtbDriverFlags = 0x4f00;	// dNeedLock, read/write/control/status

// Same layout as the .LinuxPTY stub (pty_macbox.cpp); the longer name moves
// every entry 4 bytes up, the branches are relative and unchanged
static const uint8 rtb_driver[] = {
	RtbDriverFlags >> 8, RtbDriverFlags & 0xff, 0, 0, 0, 0, 0, 0,
	0x00, 0x20,							// Open() offset
	0x00, 0x24,							// Prime() offset
	0x00, 0x28,							// Control() offset
	0x00, 0x34,							// Status() offset
	0x00, 0x5a,							// Close() offset
	0x0d, '.', 'L', 'i', 'n', 'u', 'x', 'T', 'o', 'o', 'l', 'b', 'o', 'x',

	// Open() (0x20)
	EMUL_OP_RTB_OPEN >> 8, EMUL_OP_RTB_OPEN & 0xff,
	0x4e, 0x75,							//  rts

	// Prime() (0x24)
	EMUL_OP_RTB_PRIME >> 8, EMUL_OP_RTB_PRIME & 0xff,
	0x60, 0x0e,							//  bra		IOReturn

	// Control() (0x28)
	EMUL_OP_RTB_CONTROL >> 8, EMUL_OP_RTB_CONTROL & 0xff,
	0x0c, 0x68, 0x00, 0x01, 0x00, 0x1a,	//  cmp.w	#1,$1a(a0)
	0x66, 0x04,							//  bne		IOReturn
	0x4e, 0x75,							//  rts

	// Status() (0x34)
	EMUL_OP_RTB_STATUS >> 8, EMUL_OP_RTB_STATUS & 0xff,

	// IOReturn (0x36)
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

	// Close() (0x5a)
	EMUL_OP_RTB_CLOSE >> 8, EMUL_OP_RTB_CLOSE & 0xff,
	0x4e, 0x75							//  rts
};


/*
 *  Frames
 */

static inline uint16 get16(const uint8 *p) { return (p[0] << 8) | p[1]; }
static inline uint32 get32(const uint8 *p) { return ((uint32)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3]; }
static inline void put16(vector<uint8> &v, uint16 x) { v.push_back(x >> 8); v.push_back(x); }
static inline void put32(vector<uint8> &v, uint32 x) { put16(v, x >> 16); put16(v, x); }

struct Field { uint16 tag; const uint8 *data; uint16 len; };

// Split a payload into fields. False if any field runs past the end.
static bool parse_fields(const uint8 *p, uint32 len, vector<Field> &out)
{
	uint32 i = 0;
	while (i < len) {
		if (len - i < 4 || out.size() >= 64)
			return false;
		Field f;
		f.tag = get16(p + i);
		f.len = get16(p + i + 2);
		if (f.len > len - i - 4)
			return false;
		f.data = p + i + 4;
		out.push_back(f);
		i += 4 + f.len;
	}
	return true;
}

static void begin_frame(vector<uint8> &v, uint16 type, uint32 id, int32 status)
{
	v.clear();
	put32(v, RTB_MAGIC);
	put16(v, RTB_VERSION);
	put16(v, type);
	put32(v, id);
	put32(v, (uint32)status);
	put32(v, 0);				// length, set by end_frame
}

static void add_field(vector<uint8> &v, uint16 tag, const void *data, size_t len)
{
	if (len > 0xffff) len = 0xffff;
	put16(v, tag);
	put16(v, (uint16)len);
	const uint8 *d = (const uint8 *)data;
	v.insert(v.end(), d, d + len);
}

static void add_u16(vector<uint8> &v, uint16 tag, uint16 x)
{
	uint8 b[2] = { (uint8)(x >> 8), (uint8)x };
	add_field(v, tag, b, 2);
}

static void end_frame(vector<uint8> &v)
{
	uint32 n = v.size() - RTB_HDR;
	v[16] = n >> 24; v[17] = n >> 16; v[18] = n >> 8; v[19] = n;
}

// Per-tag limits, in bytes, after conversion to MacRoman
static uint32 field_limit(uint16 tag)
{
	switch (tag) {
		case RTB_F_TEXT: case RTB_F_INFO: return RTB_MAX_STRING;
		case RTB_F_DIR: return 1024;
		case RTB_F_BUTTONIDX: case RTB_F_DEFAULT: case RTB_F_CANCELIDX: case RTB_F_ICON:
		case RTB_F_CHECKED: return 2;
		case RTB_F_TIMEOUT: case RTB_F_FILETYPE: return 4;
		default: return RTB_MAX_SHORT * 2 + 1;	// FIELD is "label\0default"
	}
}

// Fields a UI request of this type may carry (anything else is refused)
static bool field_allowed(uint16 type, uint16 tag)
{
	switch (tag) {
		case RTB_F_TEXT: case RTB_F_INFO: case RTB_F_TITLE: case RTB_F_BUTTON:
		case RTB_F_DEFAULT: case RTB_F_CANCELIDX: case RTB_F_ICON: case RTB_F_TIMEOUT:
			return true;
		case RTB_F_DEFTEXT:
			return type == RTB_T_ASK;
		case RTB_F_LABEL: case RTB_F_FIELD: case RTB_F_CHECK: case RTB_F_CHECKED:
			return type == RTB_T_DIALOG;
		case RTB_F_FILETYPE:
			return type == RTB_T_FILE_OPEN;
		case RTB_F_NAME:
			return type == RTB_T_FILE_SAVE || type == RTB_T_APPLE || type == RTB_T_PANEL || type == RTB_T_LAUNCH;
		case RTB_F_DIR:
			return type == RTB_T_FILE_OPEN || type == RTB_T_FILE_SAVE;
	}
	return false;
}


/*
 *  State (everything below is guarded by rtb_lock)
 */

const int MAX_CLIENTS = 8;
const int MAX_QUEUED = 8;			// UI requests waiting for or held by the Mac
const int AGENT_LIVE_SECS = 5;		// the agent polls several times a second
const int AGENT_START_SECS = 60;	// a request waits this long for an agent to appear
const int AGENT_LOST_SECS = 120;	// a shown request is given up after this without polls
const int CLIENT_IDLE_SECS = 30;	// a half-sent frame is dropped after this
const int CLIP_SYNC_SECS = 2;		// a busy agent (dialog up): answer the clipboard without it

struct Client {
	int fd;					// -1: free
	uint32 gen;
	vector<uint8> in;		// partial frame
	vector<uint8> out;		// pending output
	time_t last_rx;
	bool busy;				// has a UI request in flight
	bool close_after_send;
};

enum { REQ_QUEUED, REQ_DELIVERED };

struct Request {
	uint32 iid;				// macbox's id (what the Mac sees)
	uint32 cid;				// the client's id
	int client;				// slot, -1 if the client went away
	uint32 client_gen;
	uint16 type;			// what the Mac gets
	uint16 client_type;		// what the client asked (CLIP_SET/GET go through CLIP_SYNC)
	int state;
	time_t queued_at;
	vector<uint8> frame;	// MacRoman frame for the Mac
	string app;				// OPEN_DOCS: the app Mac profile
};

static pthread_mutex_t rtb_lock = PTHREAD_MUTEX_INITIALIZER;
static Client clients[MAX_CLIENTS];
static deque<Request *> requests;			// in arrival order
static deque<vector<uint8> > cancels;		// CANCEL frames for the Mac, sent first
static uint32 next_iid = 1;
static time_t agent_last_poll;				// 0: never
static bool agent_registered, agent_open_docs;
static int listen_fd = -1;
static int wake_pipe[2] = { -1, -1 };
extern void MacboxWakeOnInput(void);
static string sock_path;
static string share_root;					// the extfs folder ("" if none)
static pthread_t server_thread;
static bool server_running;
static volatile bool server_quit;
static int rtb_unit = -1;

// Clipboard
static vector<uint8> clip_text;			// MacRoman, CR line ends
static bool clip_from_linux;			// true: maccopy set it, not yet in the Mac
static uint32 clip_gen, clip_injected_gen;
static uint16 clip_scrap_count;			// Mac ScrapCount when clip_text was taken
static bool clip_valid;					// clip_text is what the Mac clipboard holds
static bool we_put_this_data;			// our own ZeroScrap/PutScrap, not the user's
// The other flavours the Mac scrap holds (styl, PICT), shared with the
// desktop's session clipboard; same scrap count as clip_text
struct Flavor { uint32 type; vector<uint8> data; };
static vector<Flavor> clip_more;
static bool clip_text_dropped;			// the scrap's TEXT was too large to keep
static time_t clip_ext_since;			// when clip_from_linux was set
static bool desk_clip_on;				// in a desktop window: share its clipboard
static bool desk_clip_dirty;			// a Mac application copied: tell the desktop
static uint32 desk_clip_changed_ms;
static uint32 clip_injected_ms;			// when GetScrap put it into the scrap
static uint32 clip_ignored;				// stale exports ignored (PutScrap), for the log
static uint32 desk_clip_sent;			// clipboards sent to the desktop, for the log

static uint32 now_ms(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1000u + ts.tv_nsec / 1000000;
}

static time_t now_secs(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec;
}

static bool agent_live(time_t now)
{
	return agent_registered && agent_last_poll && now - agent_last_poll <= AGENT_LIVE_SECS;
}

static void wake_server(void)
{
	if (wake_pipe[1] >= 0) {
		char c = 1;
		ssize_t n = write(wake_pipe[1], &c, 1);
		(void)n;
	}
}

static void queue_reply_locked(int slot, uint32 gen, vector<uint8> &frame)
{
	if (slot < 0 || slot >= MAX_CLIENTS || clients[slot].fd < 0 || clients[slot].gen != gen)
		return;
	Client &c = clients[slot];
	c.out.insert(c.out.end(), frame.begin(), frame.end());
	c.busy = false;
}

static void reply_status_locked(int slot, uint32 gen, uint32 cid, int32 status)
{
	vector<uint8> f;
	begin_frame(f, RTB_T_REPLY, cid, status);
	end_frame(f);
	queue_reply_locked(slot, gen, f);
}

static void push_cancel_locked(uint32 iid)
{
	vector<uint8> f;
	begin_frame(f, RTB_T_CANCEL, iid, 0);
	end_frame(f);
	cancels.push_back(f);
}

static void reply_clip_locked(int slot, uint32 gen, uint32 cid, uint16 client_type);

// Finish a request without an answer from the Mac. The clipboard requests
// still get their answer, from what macbox has.
static void fail_request_locked(Request *r, int32 status)
{
	if (r->client >= 0) {
		if (r->client_type == RTB_T_CLIP_SET || r->client_type == RTB_T_CLIP_GET)
			reply_clip_locked(r->client, r->client_gen, r->cid, r->client_type);
		else
			reply_status_locked(r->client, r->client_gen, r->cid, status);
	}
	if (r->state == REQ_DELIVERED)
		push_cancel_locked(r->iid);
	for (deque<Request *>::iterator it = requests.begin(); it != requests.end(); ++it)
		if (*it == r) { requests.erase(it); break; }
	delete r;
}


/*
 *  Linux -> Mac: build the MacRoman request frame
 */

// Linux path under the shared folder -> Mac path components (raw bytes;
// ExtFS on Linux shows host ':' as Mac '/'). False if outside the folder.
static bool linux_dir_to_comps(const string &path, vector<string> &comps)
{
	if (share_root.empty() || path.empty() || path[0] != '/')
		return false;
	string root = share_root;
	while (root.size() > 1 && root[root.size() - 1] == '/')
		root.erase(root.size() - 1);
	if (path.compare(0, root.size(), root) != 0 ||
	    (path.size() > root.size() && path[root.size()] != '/' && root != "/"))
		return false;
	size_t i = root == "/" ? 0 : root.size();
	while (i < path.size()) {
		while (i < path.size() && path[i] == '/') i++;
		size_t j = path.find('/', i);
		if (j == string::npos) j = path.size();
		string c = path.substr(i, j - i);
		i = j;
		if (c.empty() || c == ".") continue;
		if (c == ".." || c.size() > 31 || comps.size() >= 32) return false;
		for (size_t k = 0; k < c.size(); k++)
			if (c[k] == ':') c[k] = '/';
		comps.push_back(c);
	}
	return true;
}

static int32 build_mac_request(uint16 type, uint32 iid, const vector<Field> &fields, vector<uint8> &out)
{
	begin_frame(out, type, iid, 0);
	int buttons = 0, items = 0, types = 0;
	vector<uint8> tmp;
	for (size_t i = 0; i < fields.size(); i++) {
		const Field &f = fields[i];
		if (!field_allowed(type, f.tag))
			return RTB_E_PROTO;
		if (f.tag == RTB_F_BUTTON && ++buttons > RTB_MAX_BUTTONS)
			return RTB_E_TOOBIG;
		if ((f.tag == RTB_F_LABEL || f.tag == RTB_F_FIELD || f.tag == RTB_F_CHECK) && ++items > RTB_MAX_ITEMS)
			return RTB_E_TOOBIG;
		if (f.tag == RTB_F_FILETYPE && ++types > 4)
			return RTB_E_TOOBIG;
		if (f.tag == RTB_F_DIR) {
			vector<string> comps;
			if (!linux_dir_to_comps(string((const char *)f.data, f.len), comps))
				return RTB_E_NOTSHARED;
			for (size_t k = 0; k < comps.size(); k++)
				add_field(out, RTB_F_COMP, comps[k].data(), comps[k].size());
			continue;
		}
		if (RTB_IS_STRING_TAG(f.tag)) {
			if (memchr(f.data, 0, f.len) && f.tag != RTB_F_FIELD)
				return RTB_E_PROTO;
			tmp.resize(f.len + 1);
			size_t n = rtb_utf8_to_mac(f.data, f.len, &tmp[0]);
			if (n > field_limit(f.tag))
				return RTB_E_TOOBIG;
			add_field(out, f.tag, &tmp[0], n);
		} else {
			if (f.len != field_limit(f.tag))
				return RTB_E_PROTO;
			add_field(out, f.tag, f.data, f.len);
		}
	}
	end_frame(out);
	if (out.size() - RTB_HDR > RTB_MAX_UI_PAYLOAD)
		return RTB_E_TOOBIG;
	return RTB_OK;
}


/*
 *  Mac -> Linux: the agent's reply
 */


// true if the path NAMES under the share has a symbolic link (or something
// else than a folder on the way, or cannot be checked). The last name may
// not exist yet (a new file from a Save dialog).
static bool share_link_in(const vector<string> &names)
{
	int dir = SandboxShareFd();
	if (dir < 0) return true;
	dir = fcntl(dir, F_DUPFD_CLOEXEC, 0);
	for (size_t i = 0; dir >= 0 && i < names.size(); i++) {
		bool last = i + 1 == names.size();
		int fd = openat(dir, names[i].c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC);
		int e = errno;
		close(dir);
		dir = -1;
		if (fd < 0) return !(last && e == ENOENT);
		struct stat st;
		if (fstat(fd, &st) < 0 || S_ISLNK(st.st_mode) || (!last && !S_ISDIR(st.st_mode))) { close(fd); return true; }
		if (last) { close(fd); return false; }
		dir = fd;
	}
	if (dir >= 0) close(dir);
	return true;
}

// Opening documents across Macs (opendoc_macbox.cpp): the agent's answer.
// Each DOC field is a Mac path on the shared folder's volume; it becomes a
// Linux path only if every name is one ExtFS could show (not empty, ".",
// "..", no NUL, at most 31 bytes; ':' on Linux is '/' on the Mac) and the
// file is a plain file reached without a symbolic link. Those go to the
// desktop (DeskOpenDoc), which checks them again; the agent's word that a
// file is on the shared volume counts for nothing here.
extern bool DeskOpenDoc(const char *app, const char *path);

static bool share_file_ok(const vector<string> &names)
{
	int dir = SandboxShareFd();
	if (dir < 0 || names.empty()) return false;
	dir = fcntl(dir, F_DUPFD_CLOEXEC, 0);
	for (size_t i = 0; dir >= 0 && i < names.size(); i++) {
		bool last = i + 1 == names.size();
		int fd = openat(dir, names[i].c_str(), O_PATH | O_NOFOLLOW | O_CLOEXEC);
		close(dir);
		dir = -1;
		struct stat st;
		if (fd < 0) return false;
		if (fstat(fd, &st) < 0 || (last ? !S_ISREG(st.st_mode) : !S_ISDIR(st.st_mode))) { close(fd); return false; }
		if (last) { close(fd); return true; }
		dir = fd;
	}
	if (dir >= 0) close(dir);
	return false;
}

static void open_docs_reply(int32 status, const vector<Field> &fields, const string &app)
{
	int sent = 0, refused = 0, local = -1;
	for (size_t i = 0; i < fields.size(); i++) {
		const Field &f = fields[i];
		if (f.tag == RTB_F_LOCAL && f.len == 2)
			local = get16(f.data);
		if (f.tag != RTB_F_DOC)
			continue;
		string mac((const char *)f.data, f.len);
		vector<string> names;
		bool ok = !share_root.empty() && mac.find('\0') == string::npos;
		size_t p = mac.find(':');			// (the volume's name: not used)
		while (ok && p != string::npos && names.size() <= 32) {
			size_t e = mac.find(':', p + 1);
			string c = mac.substr(p + 1, e == string::npos ? string::npos : e - p - 1);
			if (c.empty() || c == "." || c == ".." || c.size() > 31) ok = false;
			for (size_t k = 0; k < c.size(); k++)
				if (c[k] == '/') c[k] = ':';
				else if ((uint8)c[k] < 0x20 || c[k] == 0x7f) ok = false;
			names.push_back(c);
			p = e;
		}
		if (names.empty() || names.size() > 32) ok = false;
		if (ok && !share_file_ok(names)) ok = false;
		string path = share_root;
		while (path.size() > 1 && path[path.size() - 1] == '/')
			path.erase(path.size() - 1);
		for (size_t k = 0; ok && k < names.size(); k++)
			path += (path == "/" ? "" : "/") + names[k];
		if (ok && DeskOpenDoc(app.c_str(), path.c_str()))
			sent++;
		else {
			refused++;
			fprintf(stderr, "macbox: open in app Macs: refused a document the agent named (not a plain file "
			        "in the shared folder, reached without a link)\n");
		}
	}
	printf("macbox: open in app Macs: agent answered %d: %d document%s to %s via the desktop, %d refused, %d opened here\n",
	       (int)status, sent, sent == 1 ? "" : "s", app.c_str(), refused, local);
}

// The _Launch patch diverted the Finder's launch of an application with an
// app Mac: queue it for the agent (the Mac thread, inside the EMUL_OP).
// false: no agent, or the queue is full (the launch then goes on here).
bool RtbQueueOpenDocs(const uint8 *ae, uint32 len, uint32 refcon, uint16 vref, uint32 dir,
                      const uint8 *name, const char *app, uint32 creator)
{
	(void)creator;
	pthread_mutex_lock(&rtb_lock);
	time_t now = now_secs();
	if (!agent_open_docs || !agent_live(now) || requests.size() >= (size_t)MAX_QUEUED) {
		pthread_mutex_unlock(&rtb_lock);
		return false;
	}
	Request *r = new (std::nothrow) Request;
	if (!r) {
		pthread_mutex_unlock(&rtb_lock);
		return false;
	}
	r->iid = next_iid++;
	if (next_iid == 0) next_iid = 1;
	r->cid = 0;
	r->client = -1;
	r->client_gen = 0;
	r->type = RTB_T_OPEN_DOCS;
	r->client_type = RTB_T_OPEN_DOCS;	// no client
	r->state = REQ_QUEUED;
	r->queued_at = now;
	r->app = app;
	begin_frame(r->frame, RTB_T_OPEN_DOCS, r->iid, 0);
	add_field(r->frame, RTB_F_AEDATA, ae, len);
	uint8 b[4] = { (uint8)(refcon >> 24), (uint8)(refcon >> 16), (uint8)(refcon >> 8), (uint8)refcon };
	add_field(r->frame, RTB_F_AEREFCON, b, 4);
	add_u16(r->frame, RTB_F_APPVREF, vref);
	uint8 d[4] = { (uint8)(dir >> 24), (uint8)(dir >> 16), (uint8)(dir >> 8), (uint8)dir };
	add_field(r->frame, RTB_F_APPDIR, d, 4);
	add_field(r->frame, RTB_F_NAME, name + 1, name[0] < 64 ? name[0] : 63);
	end_frame(r->frame);
	requests.push_back(r);
	pthread_mutex_unlock(&rtb_lock);
	wake_server();		// its time-out: the server may be in an untimed poll
	return true;
}

static int32 mac_status(int32 s)
{
	if (s > 0 || s < RTB_E_PERM)
		return RTB_E_MAC;
	return s;
}

static void handle_mac_reply(const uint8 *buf, uint32 len)
{
	if (len < RTB_HDR || get32(buf) != RTB_MAGIC || get16(buf + 6) != RTB_T_REPLY)
		return;
	uint32 plen = get32(buf + 16);
	if (plen > len - RTB_HDR)
		return;
	vector<Field> fields;
	if (!parse_fields(buf + RTB_HDR, plen, fields))
		return;
	uint32 iid = get32(buf + 8);
	int32 status = mac_status((int32)get32(buf + 12));

	pthread_mutex_lock(&rtb_lock);
	Request *r = NULL;
	for (size_t i = 0; i < requests.size(); i++)
		if (requests[i]->iid == iid && requests[i]->state == REQ_DELIVERED) { r = requests[i]; break; }
	if (r == NULL) {		// cancelled meanwhile, or a stray id
		pthread_mutex_unlock(&rtb_lock);
		return;
	}

	if (r->client_type == RTB_T_CLIP_SET || r->client_type == RTB_T_CLIP_GET) {
		// The agent has been to the front and back: the scrap is in sync
		if (r->client >= 0)
			reply_clip_locked(r->client, r->client_gen, r->cid, r->client_type);
		for (deque<Request *>::iterator it = requests.begin(); it != requests.end(); ++it)
			if (*it == r) { requests.erase(it); break; }
		delete r;
		pthread_mutex_unlock(&rtb_lock);
		wake_server();
		return;
	}

	// Finder receives explicit agent launches asynchronously. Keep its
	// next _Launch local so a shared document cannot loop back to desk.
	if (r->type == RTB_T_LAUNCH && status == RTB_OK) {
		extern void OpenDocPass(void);
		OpenDocPass();
	}

	if (r->type == RTB_T_OPEN_DOCS) {
		string app = r->app;
		for (deque<Request *>::iterator it = requests.begin(); it != requests.end(); ++it)
			if (*it == r) { requests.erase(it); break; }
		delete r;
		pthread_mutex_unlock(&rtb_lock);
		open_docs_reply(status, fields, app);
		return;
	}

	vector<uint8> out;
	begin_frame(out, RTB_T_REPLY, r->cid, status);
	vector<uint8> tmp;
	vector<const Field *> comps;
	int fsid = -1, button = -1;
	for (size_t i = 0; i < fields.size(); i++) {
		const Field &f = fields[i];
		switch (f.tag) {
			case RTB_F_BUTTONIDX:
				if (f.len == 2) {
					add_field(out, f.tag, f.data, 2);
					button = get16(f.data);
				}
				break;
			case RTB_F_VALUE:
				tmp.resize(f.len * 3 + 1);
				add_field(out, f.tag, &tmp[0], rtb_mac_to_utf8(f.data, f.len, &tmp[0]));
				break;
			case RTB_F_COMP:
				if (f.len >= 1 && f.len <= 31 && comps.size() < 64) comps.push_back(&f);
				else status = RTB_E_PROTO;
				break;
			case RTB_F_FSID:
				if (f.len == 2) fsid = get16(f.data);
				break;
		}
	}
	if (status == RTB_OK && button == 0 && (r->type == RTB_T_FILE_OPEN || r->type == RTB_T_FILE_SAVE)) {
		// Mac path for display, and the Linux path if the file is in the
		// shared folder: the ExtFS volume (file system id 'ba'), whose
		// names are the Linux names byte for byte except ':' <-> '/'
		string mac;
		for (size_t i = 0; i < comps.size(); i++) {
			if (i) mac += ':';
			mac.append((const char *)comps[i]->data, comps[i]->len);
		}
		tmp.resize(mac.size() * 3 + 1);
		add_field(out, RTB_F_MACPATH, &tmp[0], rtb_mac_to_utf8((const uint8 *)mac.data(), mac.size(), &tmp[0]));
		bool ok = comps.size() >= 2 && fsid == EMULATOR_ID_2 && !share_root.empty();
		string path = share_root;
		while (path.size() > 1 && path[path.size() - 1] == '/')
			path.erase(path.size() - 1);
		vector<string> names;
		for (size_t i = 1; ok && i < comps.size(); i++) {
			string c((const char *)comps[i]->data, comps[i]->len);
			if (c == "." || c == ".." || c.empty() || c.find('\0') != string::npos) { ok = false; break; }
			for (size_t k = 0; k < c.size(); k++)
				if (c[k] == '/') c[k] = ':';
			if (path != "/") path += '/';
			path += c;
			names.push_back(c);
		}
		// Never a path through a symbolic link in the share: the Linux
		// program would write (or read) wherever the link points, as the
		// user (red-team E1). Each component is looked up from the share
		// folder checked at start-up, without following links.
		if (ok && share_link_in(names)) {
			fprintf(stderr, "macbox: toolbox: refused a Standard File path through a symbolic link in the share\n");
			ok = false;
		}
		if (ok)
			add_field(out, RTB_F_PATH, path.data(), path.size());
		else
			status = RTB_E_NOTSHARED;
		out[12] = status >> 24; out[13] = status >> 16; out[14] = status >> 8; out[15] = status;
	} else if (status != RTB_OK) {
		out[12] = status >> 24; out[13] = status >> 16; out[14] = status >> 8; out[15] = status;
	}
	end_frame(out);
	if (r->client >= 0)
		queue_reply_locked(r->client, r->client_gen, out);
	for (deque<Request *>::iterator it = requests.begin(); it != requests.end(); ++it)
		if (*it == r) { requests.erase(it); break; }
	delete r;
	pthread_mutex_unlock(&rtb_lock);
	wake_server();
}


/*
 *  Requests from a Linux client (server thread, rtb_lock held)
 */

static void reply_clip_locked(int slot, uint32 gen, uint32 cid, uint16 client_type)
{
	if (client_type == RTB_T_CLIP_SET) {
		reply_status_locked(slot, gen, cid, RTB_OK);
		return;
	}
	if (!clip_valid) {
		reply_status_locked(slot, gen, cid, RTB_E_EMPTY);
		return;
	}
	vector<uint8> utf(clip_text.size() * 3 + 1);
	size_t n = rtb_mac_to_utf8(clip_text.empty() ? NULL : &clip_text[0], clip_text.size(), &utf[0]);
	vector<uint8> f;
	begin_frame(f, RTB_T_REPLY, cid, RTB_OK);
	for (size_t i = 0; i < n || i == 0; i += 0xffff)
		add_field(f, RTB_F_CLIPTEXT, n ? &utf[i] : NULL, n - i > 0xffff ? 0xffff : n - i);
	end_frame(f);
	queue_reply_locked(slot, gen, f);
}

// With the agent running, a clipboard request goes through it (CLIP_SYNC);
// false: answer it right away
static bool queue_clip_sync_locked(int slot, uint32 cid, uint16 client_type)
{
	Client &c = clients[slot];
	time_t now = now_secs();
	if (!agent_live(now) || c.busy || requests.size() >= (size_t)MAX_QUEUED)
		return false;
	Request *r = new Request;
	r->iid = next_iid++;
	if (next_iid == 0) next_iid = 1;
	r->cid = cid;
	r->client = slot;
	r->client_gen = c.gen;
	r->type = RTB_T_CLIP_SYNC;
	r->client_type = client_type;
	r->state = REQ_QUEUED;
	r->queued_at = now;
	begin_frame(r->frame, RTB_T_CLIP_SYNC, r->iid, 0);
	end_frame(r->frame);
	c.busy = true;
	requests.push_back(r);
	MacboxWakeOnInput();
	return true;
}

static void handle_frame_locked(int slot, const uint8 *buf, uint32 len)
{
	Client &c = clients[slot];
	uint16 type = get16(buf + 6);
	uint32 cid = get32(buf + 8);
	vector<Field> fields;
	if (!parse_fields(buf + RTB_HDR, len - RTB_HDR, fields)) {
		reply_status_locked(slot, c.gen, cid, RTB_E_PROTO);
		return;
	}

	if (type == RTB_T_PING) {
		vector<uint8> f;
		begin_frame(f, RTB_T_REPLY, cid, RTB_OK);
		add_u16(f, RTB_F_AGENT, agent_live(now_secs()) ? 1 : 0);
		add_u16(f, RTB_F_VERSIONF, RTB_VERSION);
		end_frame(f);
		queue_reply_locked(slot, c.gen, f);
		return;
	}

	if (type == RTB_T_CLIP_SET) {
		const Field *t = NULL;
		for (size_t i = 0; i < fields.size(); i++) {
			if (fields[i].tag == RTB_F_CLIPTEXT) t = &fields[i];
			if (fields[i].tag == RTB_F_CLIPTYPE &&
			    (fields[i].len != 4 || get32(fields[i].data) != FOURCC('T','E','X','T'))) {
				reply_status_locked(slot, c.gen, cid, RTB_E_TYPE);	// PICT: later
				return;
			}
		}
		if (t == NULL) {
			reply_status_locked(slot, c.gen, cid, RTB_E_PROTO);
			return;
		}
		// A frame field holds at most 64 KB; longer text comes as several
		// RTB_F_CLIPTEXT fields, concatenated
		vector<uint8> utf;
		for (size_t i = 0; i < fields.size(); i++)
			if (fields[i].tag == RTB_F_CLIPTEXT)
				utf.insert(utf.end(), fields[i].data, fields[i].data + fields[i].len);
		clip_text.resize(utf.size() + 1);
		clip_text.resize(rtb_utf8_to_mac(utf.empty() ? NULL : &utf[0], utf.size(), &clip_text[0]));
		clip_from_linux = true;
		clip_ext_since = now_secs();
		clip_valid = true;
		clip_more.clear();
		clip_text_dropped = false;
		clip_gen++;
		// the Mac's clipboard changed: the desktop takes it if this Mac's
		// window is in front
		if (desk_clip_on) {
			desk_clip_dirty = true;
			desk_clip_changed_ms = now_ms();
		}
		if (!queue_clip_sync_locked(slot, cid, type))
			reply_clip_locked(slot, c.gen, cid, type);
		return;
	}

	if (type == RTB_T_CLIP_GET) {
		if (!queue_clip_sync_locked(slot, cid, type))
			reply_clip_locked(slot, c.gen, cid, type);
		return;
	}

	if (!RTB_IS_UI(type) || (type > RTB_T_FILE_SAVE && type != RTB_T_APPLE && type != RTB_T_PANEL && type != RTB_T_LAUNCH && type != RTB_T_CATALOG)) {
		reply_status_locked(slot, c.gen, cid, RTB_E_TYPE);
		return;
	}
	if (len - RTB_HDR > RTB_MAX_UI_PAYLOAD) {
		reply_status_locked(slot, c.gen, cid, RTB_E_TOOBIG);
		return;
	}
	if (c.busy || requests.size() >= (size_t)MAX_QUEUED) {
		reply_status_locked(slot, c.gen, cid, RTB_E_BUSY);
		return;
	}
	time_t now = now_secs();
	Request *r = new Request;
	r->iid = next_iid++;
	if (next_iid == 0) next_iid = 1;
	r->cid = cid;
	r->client = slot;
	r->client_gen = c.gen;
	r->type = type;
	r->client_type = type;
	r->state = REQ_QUEUED;
	r->queued_at = now;
	int32 err = build_mac_request(type, r->iid, fields, r->frame);
	if (err != RTB_OK) {
		reply_status_locked(slot, c.gen, cid, err);
		delete r;
		return;
	}
	c.busy = true;
	requests.push_back(r);
	MacboxWakeOnInput();
}

// The client's connection closed: its request is withdrawn
static void drop_client_locked(int slot)
{
	Client &c = clients[slot];
	for (size_t i = 0; i < requests.size(); ) {
		Request *r = requests[i];
		if (r->client == slot && r->client_gen == c.gen) {
			r->client = -1;
			if (r->state == REQ_QUEUED) {
				requests.erase(requests.begin() + i);
				delete r;
				continue;
			}
			// on the Mac: tell the agent to close the dialog; the request
			// stays until it answers (or says goodbye)
			push_cancel_locked(r->iid);
		}
		i++;
	}
	close(c.fd);
	c.fd = -1;
	c.gen++;
	c.in.clear();
	c.out.clear();
	c.busy = false;
	c.close_after_send = false;
}

// Bytes arrived on a client: true to keep it open
static bool client_input_locked(int slot)
{
	Client &c = clients[slot];
	uint8 buf[4096];
	ssize_t n = recv(c.fd, buf, sizeof buf, MSG_DONTWAIT);
	if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR))
		return false;
	if (n < 0)
		return true;
	c.last_rx = now_secs();
	c.in.insert(c.in.end(), buf, buf + n);
	while (c.in.size() >= RTB_HDR) {
		const uint8 *h = &c.in[0];
		if (get32(h) != RTB_MAGIC) {
			reply_status_locked(slot, c.gen, 0, RTB_E_PROTO);
			c.close_after_send = true;
			c.in.clear();
			return true;
		}
		if (get16(h + 4) != RTB_VERSION) {
			reply_status_locked(slot, c.gen, get32(h + 8), RTB_E_VERSION);
			c.close_after_send = true;
			c.in.clear();
			return true;
		}
		uint32 plen = get32(h + 16);
		if (plen > RTB_MAX_PAYLOAD) {
			reply_status_locked(slot, c.gen, get32(h + 8), RTB_E_TOOBIG);
			c.close_after_send = true;
			c.in.clear();
			return true;
		}
		if (c.in.size() < RTB_HDR + plen)
			break;
		handle_frame_locked(slot, &c.in[0], RTB_HDR + plen);
		c.in.erase(c.in.begin(), c.in.begin() + RTB_HDR + plen);
	}
	return true;
}

// The user this macbox runs as after the privilege drop (docs/accounts.md);
// set in open_socket, which runs while macbox may still be root
static uid_t owner_uid;
static gid_t owner_gid;

// The peer's cgroup ("" if it cannot be read): /proc/PID/cgroup, "0::/PATH"
static string peer_cgroup(pid_t pid)
{
	char p[48], buf[256];
	snprintf(p, sizeof p, "/proc/%d/cgroup", (int)pid);
	int fd = open(p, O_RDONLY | O_CLOEXEC);
	if (fd < 0) return "";
	ssize_t n = read(fd, buf, sizeof buf - 1);
	close(fd);
	if (n <= 0) return "";
	buf[n] = 0;
	string c = buf;
	size_t at = c.find("0::");
	if (at == string::npos) return "";
	c = c.substr(at + 3);
	return c.substr(0, c.find('\n'));
}

// The user macbox runs as, or root; and not a process in another Mac's box
// (red-team E2: Mac code can drive a Linux Terminal shell, and a shell of
// Mac A must not reach Mac B's clipboard or dialogs). A peer in this Mac's
// own PID namespace (pid != 0) is one of its own shells: its cgroup must be
// this Mac's. A peer outside the namespace (pid 0 here) cannot be another
// Mac's shell: their /run is a private empty tmpfs (sandbox_macbox.cpp,
// helper_private_run), so they cannot reach this socket at all.
static bool peer_allowed(int fd, const char **why)
{
	struct ucred cred;
	socklen_t len = sizeof cred;
	*why = "another user";
	if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &len) < 0 || len != sizeof cred)
		return false;
	if (cred.uid != owner_uid && cred.uid != 0)
		return false;
	if (cred.pid > 0) {
		string cg = peer_cgroup(cred.pid);
		string mine = string("/macbox-") + SandboxInstance();
		if (cg.compare(0, 8, "/macbox-") == 0 && cg != mine && cg.compare(0, mine.size() + 1, mine + "/") != 0) {
			*why = "another Mac's box";
			return false;
		}
	}
	return true;
}

// MACBOX_RTB_IDLE_WAKE=1 or /etc/macbox/no-quiet-wakes: the server wakes
// once a second even with no client and no request (before 2026-12)
static bool idle_wake;

static void *server_func(void *arg)
{
	while (!server_quit) {
		struct pollfd pfd[2 + MAX_CLIENTS];
		int slot_of[2 + MAX_CLIENTS];
		int n = 0;
		pfd[n].fd = listen_fd; pfd[n].events = POLLIN; slot_of[n++] = -1;
		pfd[n].fd = wake_pipe[0]; pfd[n].events = POLLIN; slot_of[n++] = -2;
		pthread_mutex_lock(&rtb_lock);
		for (int i = 0; i < MAX_CLIENTS; i++) {
			if (clients[i].fd < 0) continue;
			pfd[n].fd = clients[i].fd;
			// mactool is strictly request/response: while replies are
			// unsent, read nothing more from it (a client that pipelines
			// requests without reading cannot grow macbox's heap)
			pfd[n].events = (clients[i].close_after_send || !clients[i].out.empty() ? 0 : POLLIN) |
			                (clients[i].out.empty() ? 0 : POLLOUT);
			slot_of[n++] = i;
		}
		// The timed checks below need a wake only while a client is
		// connected (CLIENT_IDLE_SECS) or a request waits for one of its
		// time-outs; every new client, request and agent event wakes the
		// poll at once (listen_fd, a client's socket, the wake pipe). So
		// an unused Remote Toolbox sleeps instead of waking once a second
		// (docs/background-wakes.md). MACBOX_RTB_IDLE_WAKE=1 or
		// /etc/macbox/no-quiet-wakes keeps the old 1 s wake.
		const bool timed = idle_wake || n > 2 || !requests.empty();
		pthread_mutex_unlock(&rtb_lock);

		int r = poll(pfd, n, timed ? 1000 : -1);
		if (r < 0 && errno != EINTR)
			break;
		time_t now = now_secs();

		pthread_mutex_lock(&rtb_lock);
		for (int k = 0; k < n && r > 0; k++) {
			if (!pfd[k].revents) continue;
			if (slot_of[k] == -1) {
				// (the direct system call: the sandbox's seccomp filter
				// allows accept4 on listen_fd only, which it cannot check
				// inside glibc's socketcall)
				int fd = syscall(__NR_accept4, listen_fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
				if (fd < 0) continue;
				const char *why;
				if (!peer_allowed(fd, &why)) {
					fprintf(stderr, "macbox: toolbox: refused a connection from %s\n", why);
					close(fd);
					continue;
				}
				int s = -1;
				for (int i = 0; i < MAX_CLIENTS; i++)
					if (clients[i].fd < 0) { s = i; break; }
				if (s < 0) {
					vector<uint8> f;
					begin_frame(f, RTB_T_REPLY, 0, RTB_E_BUSY);
					end_frame(f);
					ssize_t w = send(fd, &f[0], f.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
					(void)w;
					close(fd);
					continue;
				}
				clients[s].fd = fd;
				clients[s].last_rx = now;
				clients[s].busy = false;
				clients[s].close_after_send = false;
			} else if (slot_of[k] == -2) {
				char b[64];
				while (read(wake_pipe[0], b, sizeof b) > 0) ;
			} else {
				int s = slot_of[k];
				Client &c = clients[s];
				if (c.fd != pfd[k].fd) continue;
				if (pfd[k].revents & POLLIN) {
					bool ok;
					try {
						ok = client_input_locked(s);
					} catch (const std::bad_alloc &) {
						fprintf(stderr, "macbox: toolbox: out of memory; dropping a client\n");
						ok = false;
					}
					if (!ok) { drop_client_locked(s); continue; }
				} else if (pfd[k].revents & (POLLHUP | POLLERR | POLLNVAL)) {
					drop_client_locked(s);
					continue;
				}
			}
		}

		// Requests nobody will pick up: no agent within AGENT_START_SECS
		for (size_t i = 0; i < requests.size(); ) {
			Request *q = requests[i];
			if (q->state == REQ_QUEUED && !agent_live(now) && now - q->queued_at > AGENT_START_SECS) {
				fail_request_locked(q, RTB_E_NOAGENT);
				continue;
			}
			// shown, but the agent stopped polling long ago (crashed, or the
			// Mac hangs): give up on it
			if (q->state == REQ_DELIVERED && now - agent_last_poll > AGENT_LOST_SECS) {
				fail_request_locked(q, q->client >= 0 ? RTB_E_NOAGENT : RTB_E_CANCELLED);
				continue;
			}
			if (q->state == REQ_QUEUED && q->type == RTB_T_CLIP_SYNC && now - q->queued_at >= CLIP_SYNC_SECS) {
				fail_request_locked(q, RTB_OK);		// answered from macbox's copy
				continue;
			}
			i++;
		}

		// Output, idle half-frames
		for (int i = 0; i < MAX_CLIENTS; i++) {
			Client &c = clients[i];
			if (c.fd < 0) continue;
			while (!c.out.empty()) {
				ssize_t w = send(c.fd, &c.out[0], c.out.size(), MSG_NOSIGNAL | MSG_DONTWAIT);
				if (w <= 0) break;
				c.out.erase(c.out.begin(), c.out.begin() + w);
			}
			if (c.out.empty() && c.close_after_send)
				drop_client_locked(i);
			else if (!c.in.empty() && now - c.last_rx > CLIENT_IDLE_SECS)
				drop_client_locked(i);
		}
		pthread_mutex_unlock(&rtb_lock);
	}
	return NULL;
}


/*
 *  Socket setup
 */

// A directory only the box's user can enter, NAME in the folder PARENT
// (a descriptor): made if missing, never through a symbolic link, handed
// to the user only if root has just made it or it is root's. Returns an
// O_RDONLY|O_DIRECTORY descriptor, or -1.
static int private_dir_at(int parent, const char *name, const string &shown)
{
	mkdirat(parent, name, 0700);
	int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	struct stat st;
	if (fd < 0 || fstat(fd, &st) < 0) {
		fprintf(stderr, "macbox: toolbox: %s is not a directory\n", shown.c_str());
		if (fd >= 0) close(fd);
		return -1;
	}
	if (st.st_uid != owner_uid) {
		if (!(st.st_uid == 0 && geteuid() == 0 && fchown(fd, owner_uid, owner_gid) == 0)) {
			fprintf(stderr, "macbox: toolbox: %s is not a directory owned by uid %d\n", shown.c_str(), (int)owner_uid);
			close(fd);
			return -1;
		}
	}
	if ((st.st_mode & 07777) != 0700 && fchmod(fd, 0700) < 0) {
		close(fd);
		return -1;
	}
	return fd;
}

// SOCKET.share next to the socket: the shared folder's Linux path, written
// now (before the Mac runs; under the sandbox while still root, before
// Landlock), one line. mactool reads it to check every path a Mac returns
// (macfile) by itself, outside the box: macbox's own check of that path
// runs in the Mac's address space, so Mac code can skip it and hand a
// Linux program any path at all, say ~/.profile (sandbox review 3). The
// confined macbox has no rights in /run, so Mac code cannot change the
// record either. No share: no record, and macfile gets no Linux paths.
static void write_share_record(int at, const char *leaf)
{
	string name = string(leaf) + ".share";
	struct stat st;
	if (fstatat(at, name.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
		if (!S_ISREG(st.st_mode)) {
			fprintf(stderr, "macbox: toolbox: %s exists and is not a file; macfile will refuse Linux paths\n", name.c_str());
			return;
		}
		unlinkat(at, name.c_str(), 0);
	}
	const char *share = PrefsFindString("extfs");
	if (!share || share[0] != '/')
		return;
	string root = share;
	while (root.size() > 1 && root[root.size() - 1] == '/')
		root.erase(root.size() - 1);
	if (root.find('\n') != string::npos)
		return;
	root += '\n';
	int fd = openat(at, name.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
	if (fd < 0) {
		fprintf(stderr, "macbox: toolbox: cannot write %s: %s; macfile will refuse Linux paths\n", name.c_str(), strerror(errno));
		return;
	}
	if (write(fd, root.data(), root.size()) != (ssize_t)root.size()) {
		close(fd);
		unlinkat(at, name.c_str(), 0);
		return;
	}
	fchmod(fd, 0644);		// (whatever the umask)
	close(fd);
}

static bool open_socket(void)
{
	MacboxTargetIds(&owner_uid, &owner_gid);
	const char *env = getenv("MACBOX_TOOLBOX");
	if (env && strcmp(env, "off") == 0)
		return false;
	struct sockaddr_un sa;
	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	int dir = -1;			// the socket's folder (default path)
	if (env && *env) {
		sock_path = env;
		if (sock_path.size() >= sizeof sa.sun_path) {
			fprintf(stderr, "macbox: toolbox: socket path too long\n");
			return false;
		}
		strcpy(sa.sun_path, sock_path.c_str());
	} else {
		// /run/macbox/<uid>/<instance>/toolbox: one socket per Mac. The
		// folders are opened one at a time without following links, and the
		// socket is bound through the folder's descriptor, so nobody can
		// redirect root's bind or chown with a link
		char u[16];
		snprintf(u, sizeof u, "%d", (int)owner_uid);
		mkdir("/run", 0755);
		mkdir("/run/macbox", 0755);
		int run = open("/run/macbox", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		struct stat st;
		// root's only: whoever owns /run/macbox can rename or replace the
		// other users' folders in it (it used to accept the box's user too,
		// who could make it first while /run was world-writable)
		if (run < 0 || fstat(run, &st) < 0 || st.st_uid != 0 || (st.st_mode & 022)) {
			fprintf(stderr, "macbox: toolbox: /run/macbox is not root's folder; Remote Toolbox off\n");
			if (run >= 0) close(run);
			return false;
		}
		int ud = private_dir_at(run, u, string("/run/macbox/") + u);
		close(run);
		if (ud < 0) return false;
		dir = private_dir_at(ud, SandboxInstance(), string("/run/macbox/") + u + "/" + SandboxInstance());
		close(ud);
		if (dir < 0) return false;
		sock_path = string("/run/macbox/") + u + "/" + SandboxInstance() + "/toolbox";
		snprintf(sa.sun_path, sizeof sa.sun_path, "/proc/self/fd/%d/toolbox", dir);
	}

	// Another macbox already serving here? Leave it alone.
	int probe = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (probe >= 0) {
		if (connect(probe, (struct sockaddr *)&sa, sizeof sa) == 0) {
			fprintf(stderr, "macbox: toolbox: %s is in use by another macbox; Remote Toolbox off "
			        "(set MACBOX_TOOLBOX to another path)\n", sock_path.c_str());
			close(probe);
			if (dir >= 0) close(dir);
			return false;
		}
		close(probe);
	}
	// A stale socket from an earlier run is removed; anything else at that
	// path (MACBOX_TOOLBOX naming a file) is left alone
	struct stat st;
	int at = dir >= 0 ? dir : AT_FDCWD;
	const char *leaf = dir >= 0 ? "toolbox" : sock_path.c_str();
	if (fstatat(at, leaf, &st, AT_SYMLINK_NOFOLLOW) == 0) {
		if (!S_ISSOCK(st.st_mode)) {
			fprintf(stderr, "macbox: toolbox: %s exists and is not a socket; Remote Toolbox off\n", sock_path.c_str());
			if (dir >= 0) close(dir);
			return false;
		}
		unlinkat(at, leaf, 0);
	}

	listen_fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (listen_fd < 0) {
		if (dir >= 0) close(dir);
		return false;
	}
	// umask 0177 gives the socket mode 0600 at creation, so no chmod is
	// needed afterwards
	mode_t old = umask(0177);
	int r = bind(listen_fd, (struct sockaddr *)&sa, sizeof sa);
	umask(old);
	// bound as root: the socket file must belong to the box's user, who
	// connects to it
	if (r == 0 && geteuid() == 0 && owner_uid != 0 && fchownat(at, leaf, owner_uid, owner_gid, AT_SYMLINK_NOFOLLOW) < 0)
		r = -1;
	if (r == 0)
		write_share_record(at, leaf);
	if (dir >= 0) close(dir);
	if (r < 0 || listen(listen_fd, 4) < 0) {
		fprintf(stderr, "macbox: toolbox: cannot listen on %s: %s\n", sock_path.c_str(), strerror(errno));
		close(listen_fd);
		listen_fd = -1;
		return false;
	}
	return true;
}

// The socket is made once, as early as possible: MacboxSandboxInit calls
// RtbPrepare while macbox is still root and before Landlock (docs/sandbox.md),
// so the confined macbox needs no rights in /run/macbox. Without the
// sandbox, ClipInit makes it.
static bool socket_tried;
void RtbPrepare(void)
{
	if (socket_tried) return;
	socket_tried = true;
	open_socket();
}
int RtbListenFd(void) { return listen_fd; }
// The Mac's Linux Toolbox agent has registered (the Bluebox's login
// progress, appmac_macbox.cpp: its Startup Items have run)
bool RtbAgentRegistered(void)
{
	pthread_mutex_lock(&rtb_lock);
	bool r = agent_registered;
	pthread_mutex_unlock(&rtb_lock);
	return r;
}
const char *RtbSocketPath(void) { return listen_fd >= 0 ? sock_path.c_str() : ""; }

static void rtb_start(void)
{
	const char *iw = getenv("MACBOX_RTB_IDLE_WAKE");
	idle_wake = (iw && strcmp(iw, "0")) || access("/etc/macbox/no-quiet-wakes", F_OK) == 0;
	for (int i = 0; i < MAX_CLIENTS; i++)
		clients[i].fd = -1;
	const char *root = PrefsFindString("extfs");
	if (root) share_root = root;
	RtbPrepare();
	if (listen_fd < 0)
		return;
	if (pipe2(wake_pipe, O_CLOEXEC | O_NONBLOCK) < 0) {
		close(listen_fd);
		listen_fd = -1;
		return;
	}
	sigset_t all, old;
	sigfillset(&all);
	pthread_sigmask(SIG_BLOCK, &all, &old);
	pthread_attr_t attr;
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, 64 * 1024);
	server_running = pthread_create(&server_thread, &attr, server_func, NULL) == 0;
	pthread_attr_destroy(&attr);
	pthread_sigmask(SIG_SETMASK, &old, NULL);
	if (server_running)
		fprintf(stderr, "macbox: Remote Toolbox on %s\n", sock_path.c_str());
}

static void rtb_stop(void)
{
	if (server_running) {
		server_quit = true;
		wake_server();
		pthread_join(server_thread, NULL);
		server_running = false;
	}
	if (listen_fd >= 0) {
		close(listen_fd);
		listen_fd = -1;
		unlink(sock_path.c_str());
	}
}


/*
 *  .LinuxToolbox driver (Mac thread)
 */

static bool mac_buffer_ok(uint32 buf, uint32 len)
{
	return buf >= 0x100 && len <= RAMSize && buf + len <= RAMSize && buf + len >= buf;
}

static int16 rtb_status(uint32 pb)
{
	uint16 code = ReadMacInt16(pb + csCode);
	uint32 p = pb + csParam;
	switch (code) {
		case RTB_CS_VERSION:
			WriteMacInt32(p + 10, RTB_DRVR_SIG);
			WriteMacInt16(p + 14, RTB_VERSION);
			WriteMacInt32(p + 16, RTB_HDR + RTB_MAX_UI_PAYLOAD);
			return 0;
		case RTB_CS_NEXT: {
			uint32 buf = ReadMacInt32(p + 2), len = ReadMacInt32(p + 6);
			uint16 flags = ReadMacInt16(p + 14);
			bool cancels_only = flags & 1;	// a dialog is up
			WriteMacInt32(p + 10, 0);
			if (!mac_buffer_ok(buf, len))
				return -50;		// paramErr
			pthread_mutex_lock(&rtb_lock);
			agent_last_poll = now_secs();
			agent_open_docs = flags & RTB_NEXT_OPEN_DOCS;
			agent_registered = true;
			uint32 n = 0;
			if (!cancels.empty()) {
				vector<uint8> &f = cancels.front();
				if (f.size() <= len) {
					Host2Mac_memcpy(buf, &f[0], f.size());
					n = f.size();
				}
				cancels.pop_front();
			} else if (!cancels_only) {
				for (size_t i = 0; i < requests.size(); i++) {
					Request *r = requests[i];
					if (r->state != REQ_QUEUED) continue;
					if (r->frame.size() > len) {		// the agent's buffer is too small
						fail_request_locked(r, RTB_E_TOOBIG);
						break;
					}
					Host2Mac_memcpy(buf, &r->frame[0], r->frame.size());
					n = r->frame.size();
					r->state = REQ_DELIVERED;
					break;
				}
			}
			pthread_mutex_unlock(&rtb_lock);
			WriteMacInt32(p + 10, n);
			return 0;
		}
	}
	return -18;	// statusErr
}

static int16 rtb_control(uint32 pb)
{
	uint16 code = ReadMacInt16(pb + csCode);
	uint32 p = pb + csParam;
	if (code == 1)		// killIO
		return 0;
	switch (code) {
		case RTB_CS_REPLY: {
			uint32 buf = ReadMacInt32(p + 2), len = ReadMacInt32(p + 6);
			if (!mac_buffer_ok(buf, len) || len > RTB_HDR + RTB_MAX_UI_PAYLOAD)
				return -50;
			vector<uint8> copy(len);
			if (len) Mac2Host_memcpy(&copy[0], buf, len);
			handle_mac_reply(len ? &copy[0] : NULL, len);
			return 0;
		}
		case RTB_CS_REGISTER:
			pthread_mutex_lock(&rtb_lock);
			agent_registered = true;
			agent_open_docs = false;
			agent_last_poll = now_secs();
			pthread_mutex_unlock(&rtb_lock);
			fprintf(stderr, "macbox: toolbox: Mac agent running\n");
			return 0;
		case RTB_CS_GOODBYE:
			pthread_mutex_lock(&rtb_lock);
			agent_registered = false;
			while (!requests.empty())
				fail_request_locked(requests.front(), RTB_E_NOAGENT);
			cancels.clear();
			pthread_mutex_unlock(&rtb_lock);
			wake_server();
			fprintf(stderr, "macbox: toolbox: Mac agent quit\n");
			return 0;
		case RTB_CS_PASS: {
			extern void OpenDocPass(void);		// opendoc_macbox.cpp
			OpenDocPass();
			return 0;
		}
		case RTB_CS_LOG: {
			uint32 buf = ReadMacInt32(p + 2), len = ReadMacInt32(p + 6);
			if (!mac_buffer_ok(buf, len))
				return -50;
			char line[201];
			uint32 n = len < 200 ? len : 200;
			for (uint32 i = 0; i < n; i++) {
				uint8 ch = ReadMacInt8(buf + i);
				line[i] = ch >= 0x20 && ch < 0x7f ? ch : '.';
			}
			line[n] = 0;
			fprintf(stderr, "macbox: toolbox agent: %s\n", line);
			return 0;
		}
	}
	return -18;	// controlErr
}

bool RtbEmulOp(uint16 opcode, M68kRegisters *r)
{
	if (opcode < EMUL_OP_RTB_OPEN || opcode > EMUL_OP_RTB_LAST)
		return false;
	uint32 pb = r->a[0];
	switch (opcode) {
		case EMUL_OP_RTB_OPEN:
		case EMUL_OP_RTB_CLOSE:
			r->d[0] = 0;
			break;
		case EMUL_OP_RTB_PRIME:
			WriteMacInt32(pb + ioActCount, 0);
			r->d[0] = (uint32)(int32)-50;
			break;
		case EMUL_OP_RTB_CONTROL:
			r->d[0] = (uint32)(int32)rtb_control(pb);
			if ((int16)r->d[0] == 0)
				wake_server();
			break;
		case EMUL_OP_RTB_STATUS:
			r->d[0] = (uint32)(int32)rtb_status(pb);
			break;
	}
	return true;
}

// Called right after Basilisk's InstallDrivers (and .LinuxPTY's). Also used
// by the .LinuxPrint driver (print_macbox.cpp); the DCE's flags are the
// driver header's first word.
int InstallMacDriver(const uint8 *driver, unsigned size, const char *name, uint32 *address)
{
	M68kRegisters r;
	r.d[0] = size;
	Execute68kTrap(0xa71e, &r);		// NewPtrSysClear()
	uint32 drvr = r.a[0];
	if (drvr == 0) {
		fprintf(stderr, "macbox: %s: no system heap memory\n", name);
		return -1;
	}
	Host2Mac_memcpy(drvr, driver, size);
	FlushCodeCache(Mac2HostAddr(drvr), size);

	uint32 utable = ReadMacInt32(0x11c);	// UTableBase
	int count = ReadMacInt16(0x1d2);		// UnitNtryCnt
	int unit = -1;
	for (int u = count - 1; u >= 48; u--)
		if (ReadMacInt32(utable + u * 4) == 0) { unit = u; break; }
	if (unit < 0) {
		fprintf(stderr, "macbox: %s: no free unit-table entry (%d entries)\n", name, count);
		return -1;
	}
	r.a[0] = drvr;
	r.d[0] = (uint32)~unit;
	Execute68kTrap(0xa43d, &r);		// DrvrInstallRsrvMem()
	if ((int16)r.d[0] != 0) {
		fprintf(stderr, "macbox: %s: DrvrInstall error %d\n", name, (int16)r.d[0]);
		return -1;
	}
	r.a[0] = ReadMacInt32(ReadMacInt32(0x11c) + unit * 4);	// DCE handle
	Execute68kTrap(0xa029, &r);		// HLock()
	uint32 dce = ReadMacInt32(r.a[0]);
	WriteMacInt32(dce + dCtlDriver, drvr);
	WriteMacInt16(dce + dCtlFlags, (driver[0] << 8) | driver[1]);
	if (address) *address = drvr;
	fprintf(stderr, "macbox: %s driver installed, unit %d (refNum %d)\n", name, unit, ~unit);
	return unit;
}

void RtbInstallDriver(void)
{
	rtb_unit = InstallMacDriver(rtb_driver, sizeof rtb_driver, ".LinuxToolbox", NULL);
}

/* Both drivers use the same Device Manager calling convention and return
 * path. Only their Pascal names and five EMUL_OP dispatches differ. */
int InstallSoundDriver(uint32 *address)
{
	uint8 driver[sizeof rtb_driver];
	memcpy(driver, rtb_driver, sizeof driver);
	memcpy(driver + 18, "\013.LinuxAudio", 12);
	for (int i = 0; i < 5; i++) {
		unsigned offset = driver[9 + 2 * i];
		uint16 op = M68K_EMUL_OP_SOUNDIN_OPEN + i;
		driver[offset] = op >> 8;
		driver[offset + 1] = op;
	}
	return InstallMacDriver(driver, sizeof driver, ".LinuxAudio", address);
}


/*
 *  Clipboard (clip.h; Basilisk's PutScrap/GetScrap patches call these on
 *  the Mac thread)
 */

const uint32 CLIP_MAX = RTB_MAX_PAYLOAD;
const uint32 ScrapCount = 0x968;		// low-memory global, bumped by ZeroScrap

void ClipInit(void)
{
	rtb_start();
}

void ClipExit(void)
{
	rtb_stop();
}

void ZeroScrap()
{
}

static bool shared_flavor(uint32 type)
{
	return type == FOURCC('s','t','y','l') || type == FOURCC('P','I','C','T');
}

// A Mac application wrote to the clipboard
void PutScrap(uint32 type, void *scrap, int32 length)
{
	if (we_put_this_data)		// our own ZeroScrap/PutScrap (GetScrap below)
		return;
	uint16 count = ReadMacInt16(ScrapCount);
	if (length < 0) length = 0;
	pthread_mutex_lock(&rtb_lock);
	// Text from Linux or the desktop is on its way into the scrap (the
	// Mac agent's CLIP_SYNC, or the next GetScrap): the front application
	// exporting its old private scrap as it is suspended for the agent
	// must not win over it. After 3 s without a sync a copy in the Mac wins.
	// An export that comes after the sync's GetScrap already put the new
	// clipboard in (the application was slow to handle its suspend event)
	// is just as stale: it is ignored and the clipboard goes in again at
	// the next GetScrap (the application's own, when it is resumed).
	if (clip_from_linux) {
		bool syncing = false;
		for (size_t i = 0; i < requests.size(); i++)
			if (requests[i]->type == RTB_T_CLIP_SYNC) syncing = true;
		bool pending = clip_injected_gen != clip_gen;
		if ((pending && (syncing || now_secs() - clip_ext_since < 3)) ||
		    (!pending && syncing && now_ms() - clip_injected_ms < 3000)) {
			if (!pending)
				clip_injected_gen = clip_gen - 1;	// put it in again
			uint32 n = ++clip_ignored;
			pthread_mutex_unlock(&rtb_lock);
			if (n <= 5 || n % 100 == 0)
				fprintf(stderr, "macbox: clipboard: ignored a Mac application's old clipboard (%.4s, %d bytes): "
				        "Linux's is newer (%u ignored)\n", (const char *)&type, (int)length, (unsigned)n);
			return;
		}
	}
	if (count != clip_scrap_count) {
		// ZeroScrap since the last PutScrap: a new clipboard
		clip_valid = false;
		clip_text.clear();
		clip_more.clear();
		clip_text_dropped = false;
		clip_scrap_count = count;
	}
	if (type == FOURCC('T','E','X','T')) {
		if ((uint32)length > CLIP_MAX) {
			clip_valid = false;			// too big to share; macpaste says empty
			clip_text_dropped = true;
			clip_text.clear();
		} else {
			clip_text.assign((uint8 *)scrap, (uint8 *)scrap + length);
			clip_valid = true;
		}
	} else if (shared_flavor(type)) {
		size_t i;
		for (i = 0; i < clip_more.size() && clip_more[i].type != type; i++)
			;
		if (i == clip_more.size()) {
			clip_more.push_back(Flavor());
			clip_more[i].type = type;
		}
		if ((uint32)length <= DESK_CLIP_MSG_MAX)
			clip_more[i].data.assign((uint8 *)scrap, (uint8 *)scrap + length);
		else
			clip_more.erase(clip_more.begin() + i);		// too big for the desktop
	}
	clip_from_linux = false;
	clip_gen++;
	clip_injected_gen = clip_gen;
	if (desk_clip_on) {
		desk_clip_dirty = true;
		desk_clip_changed_ms = now_ms();
	}
	pthread_mutex_unlock(&rtb_lock);
}

// A Mac application reads the clipboard: put Linux's (or the desktop's)
// clipboard there first: ZeroScrap, then PutScrap for each flavour
void GetScrap(void **handle, uint32 type, int32 offset)
{
	pthread_mutex_lock(&rtb_lock);
	bool inject = clip_from_linux && clip_injected_gen != clip_gen;
	vector<Flavor> fl;
	uint32 gen = clip_gen;
	if (inject) {
		if (clip_valid) {
			fl.push_back(Flavor());
			fl.back().type = FOURCC('T','E','X','T');
			fl.back().data = clip_text;
		}
		fl.insert(fl.end(), clip_more.begin(), clip_more.end());
	}
	pthread_mutex_unlock(&rtb_lock);
	if (!inject)
		return;

	M68kRegisters r;
	uint32 total = 0;
	for (size_t i = 0; i < fl.size(); i++)
		total += (fl[i].data.size() + 1) & ~1;
	r.d[0] = total ? total : 2;
	Execute68kTrap(0xa71e, &r);			// NewPtrSysClear()
	uint32 scrap_area = r.a[0];
	if (!scrap_area)
		return;

	// subq.l #4,sp; ZeroScrap; per flavour: move.l #length,-(sp);
	// move.l #type,-(sp); move.l #data,-(sp); PutScrap; then addq.l #4,sp;
	// rts. (ZeroScrap's result slot is each PutScrap's result slot.)
	vector<uint8> proc;
	proc.push_back(0x59); proc.push_back(0x8f);
	proc.push_back(0xa9); proc.push_back(0xfc);
	uint32 at = scrap_area;
	for (size_t i = 0; i < fl.size(); i++) {
		uint32 v[3] = { (uint32)fl[i].data.size(), fl[i].type, at };
		for (int k = 0; k < 3; k++) {
			proc.push_back(0x2f); proc.push_back(0x3c);
			for (int b = 24; b >= 0; b -= 8) proc.push_back(v[k] >> b);
		}
		proc.push_back(0xa9); proc.push_back(0xfe);
		if (fl[i].data.size())
			Host2Mac_memcpy(at, &fl[i].data[0], fl[i].data.size());
		at += (fl[i].data.size() + 1) & ~1;
	}
	proc.push_back(0x58); proc.push_back(0x8f);
	proc.push_back(M68K_RTS >> 8); proc.push_back(M68K_RTS & 0xff);

	r.d[0] = proc.size();
	Execute68kTrap(0xa71e, &r);			// NewPtrSysClear()
	uint32 proc_area = r.a[0];
	if (proc_area) {
		Host2Mac_memcpy(proc_area, &proc[0], proc.size());
		FlushCodeCache(Mac2HostAddr(proc_area), proc.size());
		we_put_this_data = true;
		Execute68k(proc_area, &r);
		we_put_this_data = false;
		r.a[0] = proc_area;
		Execute68kTrap(0xa01f, &r);		// DisposePtr
		pthread_mutex_lock(&rtb_lock);
		if (clip_gen == gen) {
			clip_injected_gen = gen;
			clip_injected_ms = now_ms();
			clip_scrap_count = ReadMacInt16(ScrapCount);
		}
		pthread_mutex_unlock(&rtb_lock);
	}
	r.a[0] = scrap_area;
	Execute68kTrap(0xa01f, &r);			// DisposePtr
}


/*
 *  The desktop's session clipboard (docs/desktop.md, "Clipboard"). The
 *  input thread of video_desk.cpp calls these: RtbDeskClipTake when it may
 *  send (what Mac applications copied goes to the desktop; the desktop
 *  takes it only while this Mac's window is in front), RtbDeskClipGive
 *  with a DESK_CLIP message (the desktop sends it only when the user
 *  brings this Mac's window to the front). Never from Mac code's own
 *  requests: a Mac cannot ask the desktop for the clipboard.
 */

void RtbDeskClipStart(void)
{
	pthread_mutex_lock(&rtb_lock);
	desk_clip_on = true;
	pthread_mutex_unlock(&rtb_lock);
}

static void put_flavor(vector<uint8> &m, uint32 type, const vector<uint8> &d)
{
	struct desk_flavor f = { type, (uint32_t)d.size() };
	m.insert(m.end(), (uint8 *)&f, (uint8 *)&f + sizeof f);
	m.insert(m.end(), d.begin(), d.end());
	m.resize((m.size() + 3) & ~3);
}

// A DESK_CLIP_SET with what the Mac's applications copied, once the scrap
// has been quiet for 50 ms (TEXT and styl come one after the other); false:
// nothing to send
bool RtbDeskClipTake(vector<uint8> &m)
{
	pthread_mutex_lock(&rtb_lock);
	if (!desk_clip_dirty || now_ms() - desk_clip_changed_ms < 50) {
		pthread_mutex_unlock(&rtb_lock);
		return false;
	}
	desk_clip_dirty = false;
	struct desk_clip h;
	memset(&h, 0, sizeof h);
	h.h.type = DESK_CLIP_SET;
	m.assign((uint8 *)&h, (uint8 *)&h + sizeof h);
	const size_t fh = sizeof(struct desk_flavor);
	// TEXT first; what does not fit in the desktop's 64 KB is left out
	// (styl, then PICT). Text that does not fit at all empties the
	// clipboard, so that nobody pastes what was copied before.
	if (clip_valid && m.size() + fh + clip_text.size() + 3 <= DESK_CLIP_MSG_MAX) {
		put_flavor(m, FOURCC('T','E','X','T'), clip_text);
		h.count++;
	}
	if (h.count || (!clip_valid && !clip_text_dropped))
		for (size_t i = 0; i < clip_more.size() && h.count < DESK_CLIP_FLAVORS; i++)
			if (m.size() + fh + clip_more[i].data.size() + 3 <= DESK_CLIP_MSG_MAX) {
				put_flavor(m, clip_more[i].type, clip_more[i].data);
				h.count++;
			}
	h.h.len = m.size();
	memcpy(&m[0], &h, sizeof h);
	uint32 n = ++desk_clip_sent;
	pthread_mutex_unlock(&rtb_lock);
	// Mac code can copy as often as it likes: log the first ones, then
	// every 100th
	if (n <= 20 || n % 100 == 0)
		fprintf(stderr, "macbox: clipboard: copied in the Mac, %d flavour%s, %u bytes to the desktop (%u sent)\n",
		        (int)h.count, h.count == 1 ? "" : "s", (unsigned)m.size(), (unsigned)n);
	return true;
}

// Have the Mac agent come forward and back: the front application exports
// its private scrap as it is suspended, and imports the scrap (with what
// macbox put there at the agent's GetScrap) as it is resumed. No client
// waits for the answer. One such sync at a time; false: none queued (no
// agent, or one is queued already: *queued)
static bool queue_desk_sync_locked(bool *queued)
{
	*queued = false;
	for (size_t i = 0; i < requests.size(); i++)
		if (requests[i]->type == RTB_T_CLIP_SYNC && requests[i]->state == REQ_QUEUED) *queued = true;
	time_t now = now_secs();
	if (*queued || !agent_live(now) || requests.size() >= (size_t)MAX_QUEUED)
		return false;
	Request *r = new (std::nothrow) Request;
	if (!r)
		return false;
	r->iid = next_iid++;
	if (next_iid == 0) next_iid = 1;
	r->cid = 0;
	r->client = -1;
	r->client_gen = 0;
	r->type = RTB_T_CLIP_SYNC;
	r->client_type = RTB_T_CLIP_GET;	// no client: answered by nobody
	r->state = REQ_QUEUED;
	r->queued_at = now;
	begin_frame(r->frame, RTB_T_CLIP_SYNC, r->iid, 0);
	end_frame(r->frame);
	requests.push_back(r);
	wake_server();		// its time-out: the server may be in an untimed poll
	return true;
}

// This Mac's window lost the front: an application that copies into a
// private scrap exports it only when it is suspended, so have the agent
// sync now; the desktop still takes the copy for a few seconds
// (CLIP_GRACE_MS in desktop/src/clip.h)
void RtbDeskClipLeave(void)
{
	pthread_mutex_lock(&rtb_lock);
	bool queued;
	if (desk_clip_on)
		queue_desk_sync_locked(&queued);
	pthread_mutex_unlock(&rtb_lock);
}

// The desktop's clipboard, sent because this Mac's window came to the
// front: into the Mac scrap before the front application looks (with the
// Mac agent: CLIP_SYNC suspends and resumes it, so it imports the scrap;
// without it: at the next GetScrap)
void RtbDeskClipGive(const uint8 *msg, size_t n)
{
	struct desk_clip h;
	if (n < sizeof h || n > DESK_CLIP_MSG_MAX)
		return;
	memcpy(&h, msg, sizeof h);
	if (h.h.len != n || h.count > DESK_CLIP_FLAVORS)
		return;
	vector<uint8> text;
	bool has_text = false;
	vector<Flavor> more;
	size_t off = sizeof h;
	for (int i = 0; i < h.count; i++) {
		struct desk_flavor f;
		if (n - off < sizeof f)
			return;
		memcpy(&f, msg + off, sizeof f);
		off += sizeof f;
		if (f.len > n - off)
			return;
		if (f.type == FOURCC('T','E','X','T')) {
			text.assign(msg + off, msg + off + f.len);
			has_text = true;
		} else if (shared_flavor(f.type)) {
			more.push_back(Flavor());
			more.back().type = f.type;
			more.back().data.assign(msg + off, msg + off + f.len);
		}
		off += (f.len + 3) & ~3u;
	}
	pthread_mutex_lock(&rtb_lock);
	clip_text.swap(text);
	clip_valid = has_text;
	clip_text_dropped = false;
	clip_more.swap(more);
	clip_from_linux = true;
	clip_ext_since = now_secs();
	clip_gen++;
	desk_clip_dirty = false;
	bool queued = false;
	bool sync = queue_desk_sync_locked(&queued);
	pthread_mutex_unlock(&rtb_lock);
	fprintf(stderr, "macbox: clipboard: from the desktop (window in front), %d flavour%s, %u bytes%s\n",
	        (int)h.count, h.count == 1 ? "" : "s", (unsigned)n,
	        sync ? "; Mac agent syncs the scrap" : queued ? "" : "; into the scrap at the next GetScrap");
}


/*
 *  Snapshots (docs/snapshots.md): only when no Toolbox request is queued,
 *  delivered to the Mac agent or being cancelled, and no client waits for
 *  an answer (their sockets cannot be in a clone). Saved: the driver's
 *  unit, the next request id and whether the Mac agent had registered (it
 *  keeps running in the clone's RAM and polls again). The clone's
 *  clipboard bookkeeping starts afresh (clip_valid false: it asks the Mac).
 */

static bool toolbox_busy_locked()
{
	bool busy = !requests.empty() || !cancels.empty();
	for (int i = 0; i < MAX_CLIENTS; i++)
		if (clients[i].fd >= 0 && clients[i].busy) busy = true;
	return busy;
}

bool RtbBusy(void)
{
	pthread_mutex_lock(&rtb_lock);
	bool busy = toolbox_busy_locked();
	pthread_mutex_unlock(&rtb_lock);
	return busy;
}

bool RtbSnapshotSave(SnapBuf &b)
{
	pthread_mutex_lock(&rtb_lock);
	bool busy = toolbox_busy_locked();
	uint32 iid = next_iid;
	bool reg = agent_registered;
	pthread_mutex_unlock(&rtb_lock);
	if (busy) {
		snapshot_refusal = "a Remote Toolbox request is in progress";
		return false;
	}
	b.u32((uint32)rtb_unit);
	b.u32(iid);
	b.u8(reg);
	return true;
}

bool RtbSnapshotRestore(SnapReader &r)
{
	int32 unit = (int32)r.u32();
	uint32 iid = r.u32();
	bool reg = r.flag();
	if (!r.done() || unit < -1 || unit >= 4096 || iid == 0)	// validated: snapshot_format.cpp
		return false;
	pthread_mutex_lock(&rtb_lock);
	rtb_unit = unit;
	next_iid = iid;
	agent_registered = reg;
	agent_last_poll = reg ? now_secs() : 0;
	clip_valid = false;
	clip_more.clear();
	clip_text_dropped = false;
	desk_clip_dirty = false;
	pthread_mutex_unlock(&rtb_lock);
	return true;
}
