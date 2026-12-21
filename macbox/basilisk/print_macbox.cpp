/*
 *  print_macbox.cpp - the PDF Printer's bridge to the Linux print service
 *  (docs/pdf-printer.md, docs/printing-spec.md 3.4).
 *
 *  The Mac's "PDF Printer" driver (tools/pdfprinter/) records each page as
 *  a QuickDraw picture and hands it to the ".LinuxPrint" driver that macbox
 *  installs here: a 68k stub whose Control entry is EMUL_OP 0x71ED and
 *  whose Close entry is 0x71EE (the next free numbers after the Remote
 *  Toolbox's 0x71E8-0x71EC; 0x71EF stays free). The Control calls map to
 *  the print service's packets on /run/macprint/socket (SOCK_SEQPACKET):
 *  JOB, PAGE (split into 60 KB continuation packets), END (waits for OK or
 *  ERR) and ABRT. macbox/macprint_client.h builds and sends them.
 *
 *  The sandbox (docs/sandbox.md) refuses socket(AF_UNIX) once it is locked.
 *  PrintPrepare() runs after macbox has become the user (macprintd takes the
 *  user from SO_PEERCRED at connect time) and before the seccomp filter:
 *  it makes PRINT_SOCKETS seqpacket sockets and connects the first one if
 *  the service is up. A job uses the connection; when it breaks (macprintd
 *  restarted), the next spare socket is connected. connect() itself stays
 *  allowed (slirp needs it). Seqpacket sockets reach only seqpacket
 *  listeners: the print service and the desktop's socket, which already
 *  refuses a box's second client. After PRINT_SOCKETS broken connections
 *  the Mac has to be restarted to print again.
 *
 *  Everything runs on the Mac thread, inside the EMUL_OP: no locks. Sends
 *  block for at most 10 s (SO_SNDTIMEO), END waits at most 30 s for the
 *  answer. Every guest pointer and length is checked against Mac RAM before
 *  it is read; the picture is sent straight from Mac RAM (no copy).
 *
 *  (C) 2026 apple-linux project, GPL v2 (same as Basilisk II).
 */

#include "sysdeps.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdarg.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include "cpu_emulation.h"
#include "main.h"
#include "macos_util.h"

#include "../macprint_client.h"
#include "../print_proto.h"
#include "../rtb_charset.h"

enum {
	EMUL_OP_PRINT_CONTROL = 0x71ed,
	EMUL_OP_PRINT_CLOSE = 0x71ee,
};

// The stub (tools: assembled with m68k-apple-macos-as; source in
// docs/pdf-printer.md). Open succeeds, Prime and Status fail, Control is
// the EMUL_OP, then the usual I/O return (as .LinuxToolbox's).
static const uint8 print_driver[] = {
	0x44, 0x00, 0, 0, 0, 0, 0, 0,		// dNeedLock, dCtlEnable
	0x00, 0x1e,							// Open() offset
	0x00, 0x22,							// Prime() offset
	0x00, 0x26,							// Control() offset
	0x00, 0x32,							// Status() offset
	0x00, 0x58,							// Close() offset
	0x0b, '.', 'L', 'i', 'n', 'u', 'x', 'P', 'r', 'i', 'n', 't',
	// Open() (0x1e)
	0x70, 0x00,							//  moveq	#0,d0
	0x4e, 0x75,							//  rts
	// Prime() (0x22)
	0x70, 0xce,							//  moveq	#-50,d0
	0x60, 0x0e,							//  bra		IOReturn
	// Control() (0x26)
	EMUL_OP_PRINT_CONTROL >> 8, EMUL_OP_PRINT_CONTROL & 0xff,
	0x0c, 0x68, 0x00, 0x01, 0x00, 0x1a,	//  cmp.w	#1,$1a(a0)	(killIO)
	0x66, 0x04,							//  bne		IOReturn
	0x4e, 0x75,							//  rts
	// Status() (0x32)
	0x70, 0xee,							//  moveq	#-18,d0
	// IOReturn (0x34)
	0x32, 0x28, 0x00, 0x06,				//  move.w	6(a0),d1
	0x08, 0x01, 0x00, 0x09,				//  btst	#9,d1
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
	// Close() (0x58)
	EMUL_OP_PRINT_CLOSE >> 8, EMUL_OP_PRINT_CLOSE & 0xff,
	0x4e, 0x75							//  rts
};

extern int InstallMacDriver(const uint8 *driver, unsigned size, const char *name, uint32 *address);	// rtb_macbox.cpp

enum { PRINT_SOCKETS = 4, SEND_TIMEOUT_S = 10, END_TIMEOUT_MS = 30000 };

static bool print_off;
static char sock_path[108];
static int socks[PRINT_SOCKETS] = { -1, -1, -1, -1 };
static int next_sock;			// first one not used yet
static int conn = -1;			// connected to the service
static bool job_open;
static uint32 job_pages, job_bytes;
static char err_text[256];		// UTF-8, for PRN_CS_ERRTEXT

static void set_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void set_error(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(err_text, sizeof err_text, fmt, ap);
	va_end(ap);
	fprintf(stderr, "macbox: print: %s\n", err_text);
}

// While still allowed to make sockets (after the user switch, before the
// seccomp filter; main_macbox.cpp)
void PrintPrepare(void)
{
	const char *e = getenv("MACBOX_PRINT");
	if (e && !strcmp(e, "off")) {
		print_off = true;
		return;
	}
	const char *path = e && *e == '/' ? e : "/run/macprint/socket";
	if (strlen(path) >= sizeof sock_path) {
		fprintf(stderr, "macbox: print: socket path too long, printing off\n");
		print_off = true;
		return;
	}
	strcpy(sock_path, path);
	for (int i = 0; i < PRINT_SOCKETS; i++) {
		// (macbox's own socket() makes the direct system call; the filter is not on yet)
		socks[i] = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
		if (socks[i] < 0) break;
		struct timeval tv = { SEND_TIMEOUT_S, 0 };
		setsockopt(socks[i], SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
	}
	struct sockaddr_un sa;
	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	strcpy(sa.sun_path, sock_path);
	if (socks[0] >= 0 && connect(socks[0], (struct sockaddr *)&sa, sizeof sa) == 0) {
		conn = socks[0];
		next_sock = 1;
		printf("macbox: print: connected to %s\n", sock_path);
	}
	// (not running yet: the first job connects; a failed connect leaves the
	// socket unconnected and usable)
}

// A connection to the service, or -1 (err_text set)
static int print_conn(void)
{
	if (print_off) {
		set_error("Printing is turned off for this Mac (MACBOX_PRINT=off).");
		return -1;
	}
	if (conn >= 0) {
		// Did the service go away since the last job? Then the socket
		// shows a hang-up (or unexpected data: drop it as well).
		struct pollfd p = { conn, POLLIN, 0 };
		if (poll(&p, 1, 0) > 0 && (p.revents & (POLLHUP | POLLERR | POLLIN))) {
			close(conn);
			conn = -1;
		}
	}
	if (conn >= 0) return conn;
	struct sockaddr_un sa;
	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	strcpy(sa.sun_path, sock_path);
	while (next_sock < PRINT_SOCKETS && socks[next_sock] >= 0) {
		int fd = socks[next_sock];
		if (connect(fd, (struct sockaddr *)&sa, sizeof sa) == 0) {
			next_sock++;
			conn = fd;
			return conn;
		}
		int err = errno;
		if (err == ENOENT || err == ECONNREFUSED || err == EAGAIN) {
			// the service is not running; the socket stays unconnected
			set_error("The Linux print service is not running (%s: %s).", sock_path, strerror(err));
			return -1;
		}
		close(fd);					// (any other failure: try the next socket)
		socks[next_sock++] = -1;
	}
	set_error("The connection to the Linux print service was lost. Restart this Mac to print again.");
	return -1;
}

static void drop_conn(void)
{
	if (conn >= 0) close(conn);
	conn = -1;
	job_open = false;
}

static bool mac_range_ok(uint32 buf, uint32 len)
{
	return buf >= 0x100 && len <= RAMSize && buf + len <= RAMSize && buf + len >= buf;
}

// A Mac string field (MacRoman, NUL-terminated in N bytes) as UTF-8
static void mac_field_utf8(uint32 addr, unsigned n, char *out /* 3 * n + 1 */)
{
	unsigned char mac[64];
	unsigned len = 0;
	if (n > sizeof mac) n = sizeof mac;
	while (len < n) {
		uint8 c = ReadMacInt8(addr + len);
		if (!c) break;
		mac[len++] = c < 0x20 || c == 0x7f ? ' ' : c;	// no control characters in names
	}
	size_t o = rtb_mac_to_utf8(mac, len, (unsigned char *)out);
	out[o] = 0;
}

static int16 print_job(uint32 p)
{
	uint32 blk = ReadMacInt32(p), len = ReadMacInt32(p + 4);
	if (len != PRN_JOB_LEN || !mac_range_ok(blk, len)) {
		set_error("Bad job block.");
		return PRN_E_PARAM;
	}
	uint32 kind = ReadMacInt32(blk), hint = ReadMacInt32(blk + 4);
	int32 w = (int32)ReadMacInt32(blk + 8), h = (int32)ReadMacInt32(blk + 12);
	if (kind != MP_KIND_PICT || w < 72 || h < 72 || w > 14400 || h > 14400) {
		set_error("Bad job (kind %u, page %d x %d).", (unsigned)kind, (int)w, (int)h);
		return PRN_E_PARAM;
	}
	char name[3 * 64 + 1], app[3 * 32 + 1], printer[3 * 32 + 1];
	mac_field_utf8(blk + 16, 64, name);
	mac_field_utf8(blk + 80, 32, app);
	mac_field_utf8(blk + 112, 32, printer);
	int fd = print_conn();
	if (fd < 0) return PRN_E_NOSERVICE;
	if (job_open) {				// the last one never ended (the application quit)
		mp_send_simple(fd, "ABRT");
		job_open = false;
	}
	uint8 pkt[MP_HDR + MP_JOB_BODY];
	mp_build_job(pkt, kind, hint > MP_MAX_PAGES ? 0 : hint, w, h, name, app, printer);
	int e = mp_send(fd, pkt, pkt + MP_HDR, MP_JOB_BODY);
	if (e) {
		drop_conn();
		set_error("Could not start the print job: %s.", strerror(-e));
		return PRN_E_IO;
	}
	job_open = true;
	job_pages = job_bytes = 0;
	printf("macbox: print: job \"%s\" from %s, %d x %d pt\n", name, app, (int)w, (int)h);
	return 0;
}

static int16 print_page(uint32 p)
{
	uint32 buf = ReadMacInt32(p), len = ReadMacInt32(p + 4);
	if (!job_open) {
		set_error("No print job is open.");
		return PRN_E_NOJOB;
	}
	if (!mac_range_ok(buf, len) || len < 10) {	// at least picSize and picFrame
		set_error("Bad page (%u bytes at 0x%08x).", (unsigned)len, (unsigned)buf);
		return PRN_E_PARAM;
	}
	if (job_pages >= MP_MAX_PAGES || len > MP_MAX_JOB - job_bytes) {
		mp_send_simple(conn, "ABRT");
		job_open = false;
		set_error("The document is too large to print (over %u pages or 64 MB).", MP_MAX_PAGES);
		return PRN_E_LIMIT;
	}
	int e = mp_send_page(conn, (const uint8_t *)Mac2HostAddr(buf), len);
	if (e) {
		drop_conn();
		set_error("Sending page %u failed: %s.", (unsigned)job_pages + 1, strerror(-e));
		return PRN_E_IO;
	}
	job_pages++;
	job_bytes += len;
	return 0;
}

static int16 print_end(uint32 p)
{
	WriteMacInt32(p + 8, 0);
	if (!job_open) {
		set_error("No print job is open.");
		return PRN_E_NOJOB;
	}
	uint32 id = 0;
	char msg[200];
	int r = mp_end(conn, END_TIMEOUT_MS, &id, msg, sizeof msg);
	job_open = false;
	if (r == 1) {
		WriteMacInt32(p + 8, id);
		printf("macbox: print: job %u queued, %u pages, %u bytes\n", (unsigned)id, (unsigned)job_pages, (unsigned)job_bytes);
		return 0;
	}
	if (r == 0) {
		set_error("%s", msg[0] ? msg : "The print service refused the job.");
		return PRN_E_REFUSED;
	}
	drop_conn();
	set_error("The print service did not answer: %s.", strerror(-r));
	return PRN_E_IO;
}

static int16 print_errtext(uint32 p)
{
	uint32 buf = ReadMacInt32(p), size = ReadMacInt32(p + 4);
	if (size < 2 || !mac_range_ok(buf, size)) return PRN_E_PARAM;
	unsigned char mac[256];
	size_t n = rtb_utf8_to_mac((const unsigned char *)err_text, strlen(err_text), mac);
	if (n > 255) n = 255;
	if (n > size - 1) n = size - 1;
	WriteMacInt8(buf, n);
	Host2Mac_memcpy(buf + 1, mac, n);
	return 0;
}

static int16 print_control(uint32 pb)
{
	uint16 code = ReadMacInt16(pb + csCode);
	uint32 p = pb + csParam;
	switch (code) {
		case 1:					// killIO
			return 0;
		case PRN_CS_JOB:
			return print_job(p);
		case PRN_CS_PAGE:
			return print_page(p);
		case PRN_CS_END:
			return print_end(p);
		case PRN_CS_ABORT:
			if (job_open && conn >= 0 && mp_send_simple(conn, "ABRT") != 0)
				drop_conn();
			job_open = false;
			return 0;
		case PRN_CS_ERRTEXT:
			return print_errtext(p);
		case PRN_CS_HELLO:
			WriteMacInt32(p + 8, PRN_SIG);
			WriteMacInt16(p + 12, PRN_VERSION);
			return 0;
	}
	return -18;		// controlErr
}

bool PrintEmulOp(uint16 opcode, M68kRegisters *r)
{
	switch (opcode) {
		case EMUL_OP_PRINT_CONTROL:
			r->d[0] = (uint32)(int32)print_control(r->a[0]);
			return true;
		case EMUL_OP_PRINT_CLOSE:
			if (job_open && conn >= 0) mp_send_simple(conn, "ABRT");
			job_open = false;
			r->d[0] = 0;
			return true;
	}
	return false;
}

void PrintInstallDriver(void)
{
	InstallMacDriver(print_driver, sizeof print_driver, ".LinuxPrint", NULL);
}
