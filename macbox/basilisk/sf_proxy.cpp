/*
 *  sf_proxy.cpp - an application's customised Open and Save dialogs,
 *  shown by a file picker of the host's (sf_proxy.h,
 *  docs/native-file-dialogs.md).
 *
 *  The application names a DLOG of its own. Its first items are Standard
 *  File's, wherever the application put them; the rest are its own (a
 *  format menu, checkboxes). The picker draws all of it:
 *   - At the call, the DLOG, its DITL and the CNTLs are read from the
 *     application's resources: the size, where each item is, what kind.
 *     Nothing of the application's runs yet, so a refusal by the picker
 *     still leaves the Mac's own dialog untouched.
 *   - When the picker says its dialog is open, the real dialog is made
 *     from the same DLOG, hidden, and the application's dialog hook is
 *     called as Standard File calls it (first call, null event). The
 *     state of the items is then read from the live dialog (a pop-up
 *     menu's items are often made by the hook) and sent to the picker.
 *   - When the user uses one of those items, the picker says which. A
 *     pop-up's control gets the new value, the hook gets the item hit,
 *     and the state is read and sent again.
 *   - Save or Open is an item hit on item 1 with the reply filled in. If
 *     the hook does not let it through, the picker opens again.
 *  Not run: the modal-dialog filter, the activate procedure and the file
 *  filter. Not shown: items the application draws itself, and its extra
 *  push buttons (they open dialogs of the Mac's).
 *
 *  Keep this file free of Linux and of the desktop: Copland Classic's
 *  engine can build it for macOS and iPadOS with an emulated 68k. Mac
 *  memory is reached only through cpu_emulation.h, and no address of the
 *  host's is ever given to the Mac.
 *
 *  (C) 2026 apple-linux project, GPL v2 or later (same as Basilisk II).
 */

#include "sysdeps.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <vector>

#include "cpu_emulation.h"
#include "main.h"
#include "sf_proxy.h"

using std::vector;

static const SfProxyHost *host;
static const char *why_not;	// build_layout: why the picker cannot show this dialog

static struct {
	bool on;		// this call's dialog is drawn from the application's DLOG
	bool live;		// the hidden dialog exists: the hook has been called
	int16 dlg_id;
	int nstd;		// Standard File's own items: 9 (Open) or 12 (Save)
	uint32 hook, data;	// dlgHook and yourDataPtr
	uint32 dialog;
	uint32 scratch;		// system heap: 68k code at +0, a string at +128
	char name[32];		// Save: the default name
	sfl_layout lay;		// from the resources
	sfl_layout sent;	// what the picker has
} px;
static M68kRegisters app_regs;		// the application's registers, for its hook

static bool ram(uint32 a, uint32 n)
{
	return a >= 0x100 && a < RAMSize && n <= RAMSize - a;
}

static void say(const char *fmt, ...)
{
	char line[256];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(line, sizeof line, fmt, ap);
	va_end(ap);
	host->log(line);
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

// Text for the picker from Mac memory, at most 255 bytes
static void mac_text(char *out, size_t size, uint32 at, uint32 n)
{
	uint8 buf[256];
	if (n > 255) n = 255;
	if (!ram(at, n)) n = 0;
	Mac2Host_memcpy(buf, at, n);
	host->text(out, size, buf, n);
}

void SfProxyForget(void)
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
	SfProxyForget();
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
// why_not): the picker cannot show this one; the Mac's own dialog then.
static bool build_layout(void)
{
	sfl_layout &L = px.lay;
	memset(&L, 0, sizeof L);
	vector<uint8> dlog, ditl;
	if (!resource_bytes(0x444c4f47, px.dlg_id, dlog) || dlog.size() < 20) {	// 'DLOG'
		why_not = "its dialog (DLOG) cannot be read";
		return false;
	}
	L.width = be16(&dlog[6]) - be16(&dlog[2]);
	L.height = be16(&dlog[4]) - be16(&dlog[0]);
	if (!resource_bytes(0x4449544c, be16(&dlog[18]), ditl) || ditl.size() < 2) {	// 'DITL'
		why_not = "its dialog's items (DITL) cannot be read";
		return false;
	}
	int n = be16(&ditl[0]) + 1;
	if (n < px.nstd) {
		why_not = "its dialog has fewer items than Standard File's";
		return false;
	}
	size_t q = 2;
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
			L.std[i - 1].top = top; L.std[i - 1].left = left; L.std[i - 1].bottom = bottom; L.std[i - 1].right = right;
			continue;
		}
		if (hidden)
			continue;
		sfl_item x;
		memset(&x, 0, sizeof x);
		x.number = i;
		x.r.top = top; x.r.left = left; x.r.bottom = bottom; x.r.right = right;
		x.flags = off ? SFL_DISABLED : 0;
		switch (kind) {
		case 5: case 6:			// a checkbox, a radio button
			x.kind = kind == 5 ? SFL_CHECK : SFL_RADIO;
			host->text(x.text, sizeof x.text, data, len);
			break;
		case 7: {			// a control from a CNTL resource
			vector<uint8> cntl;
			if (len < 2 || !resource_bytes(0x434e544c, be16(data), cntl) || cntl.size() < 23) {
				why_not = "a control of its dialog (CNTL) cannot be read";
				return false;
			}
			int16 proc = be16(&cntl[16]);
			if (proc >> 4 == 63) x.kind = SFL_POPUP;		// the pop-up menu CDEF
			else if (proc == 1 || proc == 2) x.kind = proc == 1 ? SFL_CHECK : SFL_RADIO;
			else if (proc == 0) continue;				// a push button
			else {
				why_not = "a control of its dialog is of a kind the file picker does not have";
				return false;
			}
			size_t tl = cntl[22];
			if (23 + tl <= cntl.size())
				host->text(x.text, sizeof x.text, &cntl[23], tl);
			break;
		}
		case 8:				// static text
			x.kind = SFL_TEXT;
			x.flags = 0;
			host->text(x.text, sizeof x.text, data, len);
			break;
		case 64:			// a picture: only a line is drawn
			if (bottom - top > 2)
				continue;
			x.kind = SFL_LINE;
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
		if (L.nitems < SFL_ITEMS)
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

// Read the application's items from the live dialog and tell the picker
static void send_state(uint32 id, bool changed_only = false)
{
	sfl_layout out = px.lay;
	out.nitems = 0;
	size_t used = 0;
	for (int i = 0; i < px.lay.nitems; i++) {
		sfl_item x = px.lay.items[i];
		uint32 h;
		int16 rect[4];
		uint8 type;
		if (!live_item(x.number, &h, rect, &type) || rect[1] >= 8192)
			continue;		// hidden by the hook
		x.r.top = rect[0]; x.r.left = rect[1]; x.r.bottom = rect[2]; x.r.right = rect[3];
		if (x.kind == SFL_CHECK || x.kind == SFL_RADIO || x.kind == SFL_POPUP) {
			uint32 c = deref(h);
			if (!c || !ram(c, 296) || !ReadMacInt8(c + 16))		// contrlVis
				continue;
			x.flags = (type & 0x80) || ReadMacInt8(c + 17) == 255 ? SFL_DISABLED : 0;	// contrlHilite
			x.value = (int16)ReadMacInt16(c + 18);			// contrlValue
			mac_text(x.text, sizeof x.text, c + 41, ReadMacInt8(c + 40));	// contrlTitle
			if (x.kind == SFL_POPUP) {
				// contrlData: the pop-up's private data, which starts with its MenuHandle
				uint32 pd = deref(ReadMacInt32(c + 28));
				uint32 m = pd ? deref(ReadMacInt32(pd)) : 0;
				if (!m || !ram(m, 15))
					continue;
				uint32 flags = ReadMacInt32(m + 10);		// enableFlags
				uint32 at = m + 15 + ReadMacInt8(m + 14);	// past the title
				x.menu = used;
				x.dim = flags & 1 ? ~flags & ~1u : ~1u;
				while (x.nmenu < SFL_MENU_ITEMS && ram(at, 1) && ReadMacInt8(at)) {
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
		} else if (x.kind == SFL_TEXT) {
			uint32 n = handle_size(h), t = deref(h);
			if (t && n)
				mac_text(x.text, sizeof x.text, t, n);
		}
		out.items[out.nitems++] = x;
	}
	if (changed_only && !memcmp(&out, &px.sent, sizeof out))
		return;
	px.sent = out;
	host->layout(id, &out);
}

// The picker is open: make the real one, hidden, and let the
// application's hook set it up
static void proxy_start(uint32 id)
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
		say("the application's dialog %d could not be made; its items stay as in the resource", px.dlg_id);
		px.on = false;
		return;
	}
	Code w;
	w.w(0x2f3c).l(px.dialog).w(0x2f3c).l(0x73746466).w(0xa918);	// _SetWRefCon: 'stdf', Standard File's main dialog
	run68k(w);
	px.live = true;
	set_name(px.name);
	int16 first = call_hook(-1);			// sfHookFirstCall
	call_hook(100);					// sfHookNullEvent
	say("request %u: dialog %d made, its hook called (first call returned %d)",
	       id, px.dlg_id, first);
	send_state(id);
}

void SfProxyEnd(void)
{
	if (px.live) {
		call_hook(-2);				// sfHookLastCall
		Code c;
		c.w(0x2f3c).l(px.dialog).w(0xa983);	// _DisposDialog
		run68k(c);
	}
	px_reset();
}

// The picker is open (item 0), or the user used one of the application's items
void SfProxyHit(uint32 id, int item, int value, const char *typed)
{
	if (!px.on)
		return;
	if (item == 0) {
		if (!px.live) proxy_start(id);
		else send_state(id);		// (shown again after the hook refused)
		return;
	}
	if (!px.live)
		return;
	set_name(typed);
	for (int i = 0; i < px.lay.nitems; i++) {
		const sfl_item &x = px.lay.items[i];
		if (x.number != item)
			continue;
		uint32 ctl;
		int16 rect[4];
		uint8 type;
		if (x.kind == SFL_POPUP && value >= 1 && value <= SFL_MENU_ITEMS && live_item(x.number, &ctl, rect, &type)) {
			Code c;
			c.w(0x2f3c).l(ctl).w(0x3f3c).w(value).w(0xa963);	// _SetCtlValue
			run68k(c);
		}
		int16 res = call_hook(item);
		call_hook(100);
		say("request %u: item %d used (value %d), the hook returned %d", id, item, value, res);
		send_state(id);
		return;
	}
}

/*
 *  The host's side
 */
void SfProxyInit(const SfProxyHost *h) { host = h; }
void SfProxyEnter(const M68kRegisters *r) { app_regs = *r; }
bool SfProxyOn(void) { return px.on; }
bool SfProxyLive(void) { return px.live; }
void SfProxyShow(uint32 id)
{
	if (px.live) send_state(id);
	else host->layout(id, &px.lay);
}

const char *SfProxyPrepare(const SfProxyCall *c)
{
	px_reset();
	M68kRegisters r = app_regs;
	r.d[0] = 256;
	Execute68kTrap(0xa71e, &r);			// NewPtrSysClear()
	px.scratch = r.a[0];
	if (!px.scratch)
		return "no system heap memory";
	px.dlg_id = c->dlg_id;
	px.hook = c->hook;
	px.data = c->data;
	px.nstd = c->save ? 12 : 9;
	strncpy(px.name, c->name, sizeof px.name - 1);
	why_not = NULL;
	if (!build_layout()) {
		px_reset();
		return why_not;
	}
	px.on = true;
	return NULL;
}

void SfProxyIdle(uint32 id)
{
	if (!px.live)
		return;
	call_hook(100);					// sfHookNullEvent
	send_state(id, true);
}

// Standard File's default button, with the reply filled in. In an Open
// dialog the hook sees the file first: a double click selects and opens.
int16 SfProxyAccept(const char *name)
{
	set_name(name);
	if (px.nstd == 9)
		call_hook(100);
	return call_hook(1);
}

void SfProxyCancel(void)
{
	if (px.live)
		call_hook(2);				// sfItemCancelButton
	SfProxyEnd();
}
