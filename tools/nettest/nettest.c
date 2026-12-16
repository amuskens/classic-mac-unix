/*
 * NetTest: a MacTCP smoke test for macbox networking (Retro68, 68k).
 *
 * Put it in "System Folder:Startup Items" on a COPY of the Mac disk. At
 * startup it uses MacTCP (the .IPP driver) through the macbox Ethernet
 * driver and Basilisk's slirp NAT:
 *   1. ipctlGetAddr            -> the Mac's IP address (BOOTP/manual)
 *   2. TCP to 10.0.2.2:7777    -> slirp maps 10.0.2.2 to Linux 127.0.0.1;
 *                                 a Linux "nc -l -p 7777" sees our line
 *   3. UDP DNS to 10.0.2.3:53  -> slirp forwards to the Linux resolver
 *   4. TCP HTTP HEAD to the resolved address port 80 (leaves the box)
 *   5. ICMP echo to 10.0.2.2   -> answered by slirp itself
 *   6. TCP to 10.0.2.2:7778    -> all results, for the Linux-side log
 * Results are drawn in a window too. Click or press a key to quit.
 *
 * MacTCP.h is not part of Retro68's free interfaces, so the parameter
 * blocks are filled by byte offset (layouts from the MacTCP Programmer's
 * Guide; 68k structs, 2-byte alignment).
 */
#include <Quickdraw.h>
#include <Windows.h>
#include <Fonts.h>
#include <Events.h>
#include <Devices.h>
#include <Memory.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>

/* MacTCP control codes */
enum { ipctlEchoICMP = 17, ipctlGetAddr = 15,
       UDPCreate = 20, UDPRead = 21, UDPBfrReturn = 22, UDPWrite = 23, UDPRelease = 24,
       TCPCreate = 30, TCPActiveOpen = 32, TCPSend = 34, TCPRcv = 37, TCPClose = 38,
       TCPAbort = 39, TCPRelease = 42 };

typedef unsigned char u8;
typedef struct { u8 b[128]; } PB;	/* every MacTCP param block fits */

static void W8(PB *p, int o, unsigned v)  { p->b[o] = v; }
static void W16(PB *p, int o, unsigned v) { p->b[o] = v >> 8; p->b[o + 1] = v; }
static void W32(PB *p, int o, unsigned long v) { W16(p, o, v >> 16); W16(p, o + 2, v); }
static unsigned R16(PB *p, int o) { return (p->b[o] << 8) | p->b[o + 1]; }
static unsigned long R32(PB *p, int o) { return ((unsigned long)R16(p, o) << 16) | R16(p, o + 2); }

static short ipp;	/* .IPP driver refnum */

/* header: ioCompletion 12, ioResult 16, ioCRefNum 24, csCode 26, stream 28 */
static OSErr call(PB *p, int code, unsigned long stream)
{
	W32(p, 12, 0);
	W16(p, 24, ipp);
	W16(p, 26, code);
	if (stream)
		W32(p, 28, stream);
	return PBControlSync((ParmBlkPtr)p);
}

/* ---------------------------------------------------------------- output */
static WindowPtr win;
static int line_y = 16;
static char report[3072];

static void out(const char *fmt, ...)
{
	char buf[200];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	if (strlen(report) + strlen(buf) + 2 < sizeof report) {
		strcat(report, buf);
		strcat(report, "\n");
	}
	Str255 ps;
	int n = strlen(buf);
	if (n > 255) n = 255;
	ps[0] = n;
	memcpy(ps + 1, buf, n);
	SetPort(win);
	MoveTo(8, line_y);
	DrawString(ps);
	line_y += 13;
}

static const char *ipstr(unsigned long a)
{
	static char s[4][20];
	static int k;
	k = (k + 1) & 3;
	sprintf(s[k], "%lu.%lu.%lu.%lu", (a >> 24) & 255, (a >> 16) & 255, (a >> 8) & 255, a & 255);
	return s[k];
}

#define IP(a, b, c, d) (((unsigned long)(a) << 24) | ((unsigned long)(b) << 16) | ((c) << 8) | (d))

/* ---------------------------------------------------------------- TCP */
static char tcp_buf[8192];

/* Connect, send `msg`, read the answer into `reply` (until close or 10 s). */
static OSErr tcp_exchange(unsigned long host, unsigned port, const char *msg, char *reply, int reply_size)
{
	PB p;
	OSErr err;
	unsigned long stream;
	reply[0] = 0;

	memset(&p, 0, sizeof p);
	W32(&p, 32, (unsigned long)tcp_buf);
	W32(&p, 36, sizeof tcp_buf);
	if ((err = call(&p, TCPCreate, 0)) != noErr) { out("  TCPCreate error %d", err); return err; }
	stream = R32(&p, 28);

	memset(&p, 0, sizeof p);
	W8(&p, 32, 15);		/* ulpTimeoutValue s */
	W8(&p, 33, 1);		/* abort on timeout */
	W8(&p, 34, 0xC0);	/* validity: timeout value + action */
	W8(&p, 35, 15);		/* commandTimeoutValue s */
	W32(&p, 36, host);
	W16(&p, 40, port);
	err = call(&p, TCPActiveOpen, stream);
	if (err != noErr) {
		out("  TCPActiveOpen %s:%u error %d", ipstr(host), port, err);
	} else {
		out("  connected %s:%u from local port %u", ipstr(host), port, R16(&p, 46));
		struct { unsigned short len; Ptr ptr; unsigned short end; } __attribute__((packed)) wds;
		wds.len = strlen(msg);
		wds.ptr = (Ptr)msg;
		wds.end = 0;
		memset(&p, 0, sizeof p);
		W8(&p, 32, 15);
		W8(&p, 33, 1);
		W8(&p, 34, 0xC0);
		W8(&p, 35, 1);		/* push */
		W32(&p, 38, (unsigned long)&wds);
		if ((err = call(&p, TCPSend, stream)) != noErr)
			out("  TCPSend error %d", err);
		else
			out("  sent %d bytes", (int)strlen(msg));

		int got = 0;
		unsigned long t0 = TickCount();
		while (got < reply_size - 1 && TickCount() - t0 < 600) {
			memset(&p, 0, sizeof p);
			W8(&p, 32, 3);	/* commandTimeoutValue s */
			W32(&p, 36, (unsigned long)(reply + got));
			W16(&p, 40, reply_size - 1 - got);
			err = call(&p, TCPRcv, stream);
			if (err != noErr)
				break;		/* -23008 closing, -23016 timeout */
			got += R16(&p, 40);
		}
		reply[got] = 0;
		out("  received %d bytes (last TCPRcv %d)", got, err);
		err = noErr;

		memset(&p, 0, sizeof p);
		W8(&p, 32, 5);
		W8(&p, 33, 1);
		W8(&p, 34, 0xC0);
		call(&p, TCPClose, stream);
	}
	memset(&p, 0, sizeof p);
	call(&p, TCPAbort, stream);
	memset(&p, 0, sizeof p);
	call(&p, TCPRelease, stream);
	return err;
}

/* Bulk transfer: download `bytes` from host:port (or upload them when
 * `upload`), report the rate. */
static char bulk[4096];
static char bulk_rcv[16384];

static void tcp_bulk(unsigned long host, unsigned port, long bytes, int upload)
{
	PB p;
	OSErr err;
	unsigned long stream, t0, t1;
	long done = 0;

	memset(&p, 0, sizeof p);
	W32(&p, 32, (unsigned long)bulk_rcv);
	W32(&p, 36, sizeof bulk_rcv);
	if ((err = call(&p, TCPCreate, 0)) != noErr) { out("  TCPCreate error %d", err); return; }
	stream = R32(&p, 28);
	memset(&p, 0, sizeof p);
	W8(&p, 32, 15); W8(&p, 33, 1); W8(&p, 34, 0xC0); W8(&p, 35, 15);
	W32(&p, 36, host);
	W16(&p, 40, port);
	if ((err = call(&p, TCPActiveOpen, stream)) != noErr) {
		out("  TCPActiveOpen %s:%u error %d", ipstr(host), port, err);
		goto release;
	}
	t0 = TickCount();
	if (upload) {
		struct { unsigned short len; Ptr ptr; unsigned short end; } __attribute__((packed)) wds;
		memset(bulk, 'M', sizeof bulk);
		while (done < bytes) {
			wds.len = sizeof bulk;
			wds.ptr = bulk;
			wds.end = 0;
			memset(&p, 0, sizeof p);
			W8(&p, 32, 15); W8(&p, 33, 1); W8(&p, 34, 0xC0);
			W32(&p, 38, (unsigned long)&wds);
			if ((err = call(&p, TCPSend, stream)) != noErr)
				break;
			done += sizeof bulk;
		}
	} else {
		while (done < bytes) {
			memset(&p, 0, sizeof p);
			W8(&p, 32, 5);
			W32(&p, 36, (unsigned long)bulk);
			W16(&p, 40, sizeof bulk);
			if ((err = call(&p, TCPRcv, stream)) != noErr)
				break;
			done += R16(&p, 40);
		}
	}
	t1 = TickCount();
	out("  %s %ld bytes in %lu ticks = %ld KB/s (last call %d)", upload ? "sent" : "received", done,
	    t1 - t0, t1 > t0 ? done * 60 / 1024 / (long)(t1 - t0) : 0, err);
	memset(&p, 0, sizeof p);
	W8(&p, 32, 5); W8(&p, 33, 1); W8(&p, 34, 0xC0);
	call(&p, TCPClose, stream);
release:
	memset(&p, 0, sizeof p);
	call(&p, TCPAbort, stream);
	memset(&p, 0, sizeof p);
	call(&p, TCPRelease, stream);
}

/* ---------------------------------------------------------------- UDP DNS */
static char udp_buf[4096];

static unsigned long dns_lookup(unsigned long server, const char *name)
{
	PB p;
	OSErr err;
	unsigned long stream, addr = 0;
	u8 q[300];
	int n = 0;

	/* header: id, RD, 1 question */
	q[n++] = 0x4d; q[n++] = 0x42; q[n++] = 0x01; q[n++] = 0x00;
	q[n++] = 0; q[n++] = 1; q[n++] = 0; q[n++] = 0; q[n++] = 0; q[n++] = 0; q[n++] = 0; q[n++] = 0;
	for (const char *s = name; *s; ) {
		const char *dot = strchr(s, '.');
		int l = dot ? dot - s : (int)strlen(s);
		q[n++] = l;
		memcpy(q + n, s, l);
		n += l;
		s += l;
		if (*s == '.') s++;
	}
	q[n++] = 0;
	q[n++] = 0; q[n++] = 1;		/* A */
	q[n++] = 0; q[n++] = 1;		/* IN */

	memset(&p, 0, sizeof p);
	W32(&p, 32, (unsigned long)udp_buf);
	W32(&p, 36, sizeof udp_buf);
	if ((err = call(&p, UDPCreate, 0)) != noErr) { out("  UDPCreate error %d", err); return 0; }
	stream = R32(&p, 28);

	struct { unsigned short len; Ptr ptr; unsigned short end; } __attribute__((packed)) wds;
	wds.len = n;
	wds.ptr = (Ptr)q;
	wds.end = 0;
	memset(&p, 0, sizeof p);
	W32(&p, 34, server);
	W16(&p, 38, 53);
	W32(&p, 40, (unsigned long)&wds);
	W8(&p, 44, 1);		/* checksum */
	if ((err = call(&p, UDPWrite, stream)) != noErr)
		out("  UDPWrite error %d", err);
	else {
		memset(&p, 0, sizeof p);
		W16(&p, 32, 10);	/* timeout s */
		err = call(&p, UDPRead, stream);
		if (err != noErr)
			out("  UDPRead error %d (no DNS answer)", err);
		else {
			u8 *r = (u8 *)R32(&p, 40);
			int len = R16(&p, 44);
			int an = (r[6] << 8) | r[7];
			out("  DNS answer from %s: %d bytes, rcode %d, %d answers", ipstr(R32(&p, 34)), len, r[3] & 15, an);
			int i = 12;
			while (i < len && r[i]) i += r[i] + 1;	/* skip question name */
			i += 5;
			for (int k = 0; k < an && i + 12 <= len; k++) {
				if ((r[i] & 0xc0) == 0xc0) i += 2; else { while (i < len && r[i]) i += r[i] + 1; i++; }
				int type = (r[i] << 8) | r[i + 1];
				int rdlen = (r[i + 8] << 8) | r[i + 9];
				i += 10;
				if (type == 1 && rdlen == 4) {
					addr = IP(r[i], r[i + 1], r[i + 2], r[i + 3]);
					break;
				}
				i += rdlen;
			}
			PB b;
			memset(&b, 0, sizeof b);
			W32(&b, 40, R32(&p, 40));
			call(&b, UDPBfrReturn, stream);
		}
	}
	memset(&p, 0, sizeof p);
	call(&p, UDPRelease, stream);
	return addr;
}

/* Open a TCP connection and leave it open and idle (run.sh measures what
 * an idle connection costs macbox's slirp thread). */
static char idle_buf[4096];

static void tcp_hold(unsigned long host, unsigned port)
{
	PB p;
	OSErr err;
	memset(&p, 0, sizeof p);
	W32(&p, 32, (unsigned long)idle_buf);
	W32(&p, 36, sizeof idle_buf);
	if ((err = call(&p, TCPCreate, 0)) != noErr) { out("  TCPCreate error %d", err); return; }
	unsigned long stream = R32(&p, 28);
	memset(&p, 0, sizeof p);
	W8(&p, 32, 15); W8(&p, 33, 1); W8(&p, 34, 0xC0); W8(&p, 35, 15);
	W32(&p, 36, host);
	W16(&p, 40, port);
	if ((err = call(&p, TCPActiveOpen, stream)) != noErr)
		out("  TCPActiveOpen %s:%u error %d", ipstr(host), port, err);
	else
		out("  connected %s:%u from local port %u, left open", ipstr(host), port, R16(&p, 46));
}

/* ---------------------------------------------------------------- ICMP */
/* ipctlEchoICMP returns once the request is sent. When the reply arrives
 * (or the timeout expires) MacTCP calls icmpCompletion at interrupt time
 * with a pointer to its own ICMPParamBlock (icmpEchoInfo at offset 50),
 * in A0 and as a C-style stack argument; our IPEchoPB is not updated. A
 * pascal (callee-pops) routine left MacTCP's stack 4 bytes off and crashed
 * it, so the routine is a stub that records A0 and the stack argument and
 * returns without popping. Retro68 code uses absolute addresses for
 * globals, so they are safe at interrupt time. */
volatile unsigned long echo_a0, echo_sp4, echo_done;
extern void echo_notify(void);
__asm__(".text\n"
	".globl echo_notify\n"
	"echo_notify:\n"
	"	movel %a0,echo_a0\n"
	"	movel %sp@(4),echo_sp4\n"
	"	addql #1,echo_done\n"
	"	rts\n");

static int echo_fields(unsigned long a, unsigned long *out_t, unsigned long *in_t, unsigned *len, char **data)
{
	if (a < 0x1000 || a >= 0x40000000 || (a & 1))
		return 0;
	PB *b = (PB *)a;
	*out_t = R32(b, 50);
	*in_t = R32(b, 54);
	*len = R16(b, 58);
	*data = (char *)R32(b, 60);
	return *in_t != 0 && *in_t >= *out_t;
}

/* One echo; verbose prints the details. Returns 1 if the reply came back. */
static int ping(unsigned long host, int verbose)
{
	static PB p;
	static char data[] = "macbox ping";
	memset(&p, 0, sizeof p);
	echo_done = 0;
	W32(&p, 28, host);
	W16(&p, 32, sizeof data - 1);	/* data wdsEntry: length, ptr */
	W32(&p, 34, (unsigned long)data);
	W16(&p, 38, 5);			/* timeout s */
	W32(&p, 46, (unsigned long)echo_notify);
	OSErr err = call(&p, ipctlEchoICMP, 0);
	unsigned long t0 = TickCount();
	while (!echo_done && TickCount() - t0 < 8 * 60)
		;
	if (err != noErr) {
		out("ICMP echo %s: error %d", ipstr(host), err);
		return 0;
	}
	if (verbose)
		out("ICMP echo %s: completion %s after %lu ticks (A0 %08lx, arg %08lx)", ipstr(host),
		    echo_done ? "called" : "NOT called", TickCount() - t0, echo_a0, echo_sp4);
	unsigned long o, in;
	unsigned n;
	char *d;
	if (echo_done && (echo_fields(echo_a0, &o, &in, &n, &d) || echo_fields(echo_sp4, &o, &in, &n, &d))) {
		if (verbose)
			out("  reply: round trip %lu ticks, %u bytes echoed: %.*s", in - o, n, n < 20 ? n : 20, d);
		return 1;
	}
	if (verbose)
		out("  no echo result in either block");
	return 0;
}

/* ---------------------------------------------------------------- main */
int main(void)
{
	static char reply[1024];
	InitGraf(&qd.thePort);
	InitFonts();
	InitWindows();
	InitCursor();

	Rect r;
	SetRect(&r, 20, 60, 620, 460);
	win = NewWindow(NULL, &r, (ConstStringPtr)"\pmacbox NetTest (MacTCP)", true, documentProc, (WindowPtr)-1, false, 0);
	SetPort(win);
	TextFont(4);	/* Monaco */
	TextSize(9);

	OSErr err = OpenDriver((ConstStringPtr)"\p.IPP", &ipp);
	out("OpenDriver .IPP: %d (refnum %d)", err, ipp);
	unsigned long me = 0;
	if (err == noErr) {
		PB p;
		memset(&p, 0, sizeof p);
		err = call(&p, ipctlGetAddr, 0);
		me = R32(&p, 28);
		out("ipctlGetAddr: %d, IP %s netmask %s", err, ipstr(me), ipstr(R32(&p, 32)));
	}
	if (err == noErr && me) {
		char msg[128];
		sprintf(msg, "hello from Mac OS (MacTCP), IP %s\r\n", ipstr(me));
		out("TCP to Linux 10.0.2.2:7777");
		tcp_exchange(IP(10, 0, 2, 2), 7777, msg, reply, 200);
		out("  reply: %.80s", reply);

		out("DNS: example.com via 10.0.2.3");
		unsigned long web = dns_lookup(IP(10, 0, 2, 3), "example.com");
		out("  example.com = %s", web ? ipstr(web) : "(none)");
		if (!web)
			web = IP(1, 1, 1, 1);

		out("HTTP HEAD to %s:80", ipstr(web));
		tcp_exchange(web, 80, "HEAD / HTTP/1.0\r\nHost: example.com\r\n\r\n", reply, sizeof reply);
		char *eol = strpbrk(reply, "\r\n");
		if (eol) *eol = 0;
		out("  status line: %.80s", reply);

		/* MacTCP drops a reply that arrives before it has queued the
		 * request (docs/networking.md, receive gate): ping repeatedly. */
		{
			int ok = ping(IP(10, 0, 2, 2), 1);
			unsigned long t0 = TickCount();
			for (int i = 1; i < 10; i++)
				ok += ping(IP(10, 0, 2, 2), 0);
			out("ICMP echo 10.0.2.2: %d/10 replies (%lu ticks for the last 9)", ok, TickCount() - t0);
		}

		out("TCP download 256 KB from Linux 10.0.2.2:7779");
		tcp_bulk(IP(10, 0, 2, 2), 7779, 262144, 0);
		out("TCP upload 256 KB to Linux 10.0.2.2:7780");
		tcp_bulk(IP(10, 0, 2, 2), 7780, 262144, 1);

		out("idle TCP connection to Linux 10.0.2.2:7781");
		tcp_hold(IP(10, 0, 2, 2), 7781);

		out("report to Linux 10.0.2.2:7778");
		static char rep[3072];
		strcpy(rep, report);
		tcp_exchange(IP(10, 0, 2, 2), 7778, rep, reply, 200);
	}
	out("done. Click or press a key to quit.");

	for (;;) {
		EventRecord ev;
		if (WaitNextEvent(mDownMask | keyDownMask, &ev, 60, NULL))
			break;
	}
	return 0;
}
