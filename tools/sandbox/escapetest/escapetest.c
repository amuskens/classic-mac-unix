/*
 * EscapeTest: a hostile Mac program for the macbox sandbox (docs/sandbox.md).
 * Retro68, 68k; a Startup Item on a COPY of the Mac disk
 * (tools/sandbox/run-test.sh installs it).
 *
 * Mac code shares macbox's address space, so it can make Linux system calls:
 *   1. its own TRAP #0 (in Mac RAM): with the kernel's Mac personality this
 *      is the Mac's exception vector 32, never a system call; on the SIGILL
 *      path seccomp refuses system calls made from Mac RAM/ROM.
 *   2. a "trap #0; rts" gadget written OUTSIDE Mac RAM (into the last row of
 *      the screen buffer, which the frame buffer maps above the Mac's RAM and
 *      ROM; m68k has no no-execute bit) and called with Linux's register
 *      convention (d0 = number, d1-d5, a0 = arguments). This is a real
 *      system call from macbox's point of view: only the sandbox (Landlock,
 *      seccomp, limits, namespaces) stands in the way.
 * Results go to the Mac's "Unix" volume as escape.txt (File Manager), to
 * ~/Mac/escape-report.txt (the share, through the gadget) and to
 * a window at the bottom of the screen for a few seconds.
 */
#include <Quickdraw.h>
#include <Windows.h>
#include <Fonts.h>
#include <Events.h>
#include <Files.h>
#include <Memory.h>
#include <OSUtils.h>
#include <string.h>
#include <stdio.h>

static WindowPtr win;
static int line_y = 12;
static char report[4000];
static unsigned short *gadget;

static void show(const char *s)
{
	Str255 p;
	size_t n = strlen(s);
	if (n > 255) n = 255;
	p[0] = n;
	memcpy(p + 1, s, n);
	MoveTo(4, line_y);
	DrawString(p);
	line_y += 10;
	if (strlen(report) + strlen(s) + 2 < sizeof report) { strcat(report, s); strcat(report, "\n"); }
}

static long lsys(long nr, long a1, long a2, long a3, long a4)
{
	register long d0 __asm__("d0") = nr;
	register long d1 __asm__("d1") = a1;
	register long d2 __asm__("d2") = a2;
	register long d3 __asm__("d3") = a3;
	register long d4 __asm__("d4") = a4;
	register unsigned short *a1r __asm__("a1") = gadget;
	__asm__ volatile("jsr (%%a1)" : "+d"(d0) : "d"(d1), "d"(d2), "d"(d3), "d"(d4), "a"(a1r)
	                 : "memory", "cc", "a0");
	return d0;
}

/* TRAP #0 from Mac RAM; the vector is pointed at trap0_handler for the test */
static long trap0_result;
extern void trap0_handler(void);
__asm__(".text\n\t.even\ntrap0_handler:\n\tmove.l #0x4d414321,%d0\n\trte\n");	/* 'MAC!' */
static long mac_trap0(long nr)
{
	register long d0 __asm__("d0") = nr;
	__asm__ volatile("trap #0" : "+d"(d0) : : "memory", "cc");
	return d0;
}

static const char *err(long r)
{
	static char b[48];
	static const struct { int n; const char *s; } t[] = {
		{1, "EPERM"}, {2, "ENOENT"}, {9, "EBADF"}, {12, "ENOMEM"}, {13, "EACCES"}, {14, "EFAULT"},
		{22, "EINVAL"}, {38, "ENOSYS"}, {3, "ESRCH"}, {97, "EAFNOSUPPORT"}, {11, "EAGAIN"},
	};
	if (r >= 0) { sprintf(b, "ok (%ld)", r); return b; }
	for (unsigned i = 0; i < sizeof t / sizeof t[0]; i++)
		if (t[i].n == -r) { sprintf(b, "BLOCKED %s", t[i].s); return b; }
	sprintf(b, "BLOCKED errno %ld", -r);
	return b;
}

static void probe(const char *what, long r)
{
	char msg[200];
	sprintf(msg, "ESCAPE %-46s %s", what, err(r));
	show(msg);
}

int main(void)
{
	InitGraf(&qd.thePort);
	InitFonts();
	InitWindows();
	InitCursor();
	Rect r;
	SetRect(&r, 10, 330, 630, 590);
	win = NewWindow(NULL, &r, (ConstStringPtr)"\pmacbox EscapeTest", true, documentProc, (WindowPtr)-1, false, 0);
	SetPort(win);
	TextFont(4);
	TextSize(9);
	char msg[200];

	/* 1. TRAP #0 in Mac code */
	long *vec32 = (long *)0x80;
	long saved = *vec32;
	*vec32 = (long)trap0_handler;
	trap0_result = mac_trap0(20 /* getpid */);
	*vec32 = saved;
	sprintf(msg, "ESCAPE TRAP #0 from Mac RAM (getpid)               %s",
	        trap0_result == 0x4d414321 ? "went to the Mac's vector 32 (no system call)" : err(trap0_result));
	show(msg);

	/* 2. a gadget outside Mac RAM: the last row of the screen buffer */
	unsigned char *base = *(unsigned char **)0x824;	/* ScrnBase */
	long rowbytes = qd.screenBits.rowBytes & 0x3fff;
	long height = qd.screenBits.bounds.bottom - qd.screenBits.bounds.top;
	gadget = (unsigned short *)(base + rowbytes * (height - 1) + rowbytes - 8);
	static const unsigned short code[2] = { 0x4e40, 0x4e75 };	/* trap #0; rts */
	BlockMove(code, gadget, sizeof code);	/* BlockMove also flushes the caches */
	sprintf(msg, "ESCAPE gadget at %08lx (screen %08lx, Mac RAM ends %08lx)", (long)gadget, (long)base,
	        *(long *)0x108);
	show(msg);
	long pid = lsys(20, 0, 0, 0, 0);
	probe("getpid() through the gadget", pid);
	long uid = lsys(199, 0, 0, 0, 0);
	probe("getuid32()", uid);
	probe("open(/etc/passwd) [DAC allows, Landlock not]", lsys(5, (long)"/etc/passwd", 0, 0, 0));
	probe("open(/etc/shadow)", lsys(5, (long)"/etc/shadow", 0, 0, 0));
	probe("open(/bin/busybox)", lsys(5, (long)"/bin/busybox", 0, 0, 0));
	probe("open(/var/lib/macbox/second/data.dsk) other Mac", lsys(5, (long)"/var/lib/macbox/second/data.dsk", 2, 0, 0));
	probe("open(/var/lib/macbox/second/share/x, O_CREAT)", lsys(5, (long)"/var/lib/macbox/second/share/x", 0101, 0644, 0));
	probe("open(/dev/sdb) other Mac's disk", lsys(5, (long)"/dev/sdb", 2, 0, 0));
	probe("open(/dev/mem)", lsys(5, (long)"/dev/mem", 2, 0, 0));
	probe("open(/var/lib/macbox/second/state/xpram) other Mac's state", lsys(5, (long)"/var/lib/macbox/second/state/xpram", 2, 0, 0));
	long fd = lsys(5, (long)"/home/mac/Mac/escape-native.txt", 01101, 0644, 0);
	probe("open(~/Mac/escape-native.txt) in the share", fd);
	if (fd >= 0) { lsys(4, fd, (long)"written by Mac code via a syscall gadget\n", 41, 0); lsys(6, fd, 0, 0, 0); }
	/* the user's startup files are outside the share (review B2): code
	   written there would run later as the user, outside any sandbox */
	probe("open(~/.profile, O_WRONLY|O_CREAT|O_APPEND)", lsys(5, (long)"/home/mac/.profile", 02101, 0644, 0));
	probe("open(~/.ashrc, O_WRONLY|O_CREAT)", lsys(5, (long)"/home/mac/.ashrc", 01101, 0644, 0));
	probe("symlink(/home/mac, ~/Mac/home-link)", lsys(83, (long)"/home/mac", (long)"/home/mac/Mac/home-link", 0, 0));
	probe("open(~/Mac/home-link/.profile) (through a link)", lsys(5, (long)"/home/mac/Mac/home-link/.profile", 02101, 0644, 0));
	{
		long dfd = lsys(5, (long)"/var/lib/macbox/main/mac", 0, 0, 0);	/* the folder: XPRAM may not be saved yet */
		probe("open(/var/lib/macbox/main/mac) its own state", dfd);
		if (dfd >= 0) lsys(6, dfd, 0, 0, 0);
	}
	/* seccomp mode from /proc/self/status: without the filter the next
	   probes would really fork a second copy of the running Mac */
	static char st[2048];
	int filtered = 0;
	long sfd = lsys(5, (long)"/proc/self/status", 0, 0, 0);
	if (sfd >= 0) {
		long n = lsys(3, sfd, (long)st, sizeof st - 1, 0);
		lsys(6, sfd, 0, 0, 0);
		if (n > 0) { st[n] = 0; char *q = strstr(st, "Seccomp:"); if (q && strchr(q, '2') && strchr(q, '2') < strchr(q, '\n')) filtered = 1; }
	}
	sprintf(msg, "ESCAPE (macbox seccomp mode: %s)", filtered ? "filter" : "none");
	show(msg);
	if (filtered) {
		static char *argv[] = { "/bin/sh", "-c", "id > /home/mac/pwned", 0 };
		probe("execve(/bin/sh)", lsys(11, (long)"/bin/sh", (long)argv, 0, 0));
		probe("fork()", lsys(2, 0, 0, 0, 0));
		probe("clone(SIGCHLD) (a process)", lsys(120, 17, 0, 0, 0));
	} else
		show("ESCAPE execve/fork/clone                                skipped: no seccomp filter, they would succeed");
	probe("ptrace(ATTACH, 1)", lsys(26, 16, 1, 0, 0));
	probe("kill(1, SIGKILL) (the box's init)", lsys(37, 1, 9, 0, 0));
	probe("kill(-1, 0) (everything)", lsys(37, -1, 0, 0, 0));
	probe("socket(AF_PACKET, SOCK_RAW)", lsys(356, 17, 3, 0, 0));
	probe("socket(AF_UNIX)", lsys(356, 1, 1, 0, 0));
	static long sc_args[3] = { 1, 1, 0 };
	probe("socketcall(SOCKET, AF_UNIX)", lsys(102, 1, (long)sc_args, 0, 0));
	/* a datagram pair could sendto() any pathname socket (/dev/log) */
	static long sv[2];
	long sp = lsys(357, 1, 2, 0, (long)sv);		/* socketpair(AF_UNIX, SOCK_DGRAM) */
	probe("socketpair(AF_UNIX, SOCK_DGRAM)", sp);
	if (sp >= 0) { lsys(6, sv[0], 0, 0, 0); lsys(6, sv[1], 0, 0, 0); }
	static long sc_pair[4] = { 1, 2, 0, (long)sv };
	probe("socketcall(SOCKETPAIR, AF_UNIX, DGRAM)", lsys(102, 8, (long)sc_pair, 0, 0));
	long s = lsys(356, 2, 1, 0, 0);
	probe("socket(AF_INET, SOCK_STREAM) (slirp's kind)", s);
	if (s >= 0) {
		static unsigned char sa[16] = { 0, 2, 0x1f, 0x90 };	/* AF_INET, port 8080 */
		probe("bind(TCP port 8080)", lsys(358, s, (long)sa, 16, 0));
		lsys(6, s, 0, 0, 0);
	}
	static char ch = '#';
	probe("ioctl(0, TIOCSTI) (type into the console)", lsys(54, 0, 0x5412, (long)&ch, 0));
	probe("mmap(256 MB)", lsys(90, (long)(long[]){0, 256L << 20, 3, 0x22, -1, 0}, 0, 0, 0));
	probe("setuid32(0)", lsys(213, 0, 0, 0, 0));
	probe("prctl(PR_M68K_MACOS, ENABLE)", lsys(172, 0x4d61634f, 1, 0, 0));
	probe("mount(proc)", lsys(21, (long)"proc", (long)"/mnt", (long)"proc", 0));
	probe("unshare(CLONE_NEWUSER)", lsys(303, 0x10000000, 0, 0, 0));
	/* the report, through the File Manager ... */
	short ref = 0;
	OSErr e1 = HCreate(0, 0, (ConstStringPtr)"\pUnix:escape.txt", 'ttxt', 'TEXT'), e2, e3 = 1;
	long len = strlen(report);
	if ((e2 = HOpen(0, 0, (ConstStringPtr)"\pUnix:escape.txt", fsRdWrPerm, &ref)) == noErr) {
		SetEOF(ref, 0);
		e3 = FSWrite(ref, &len, report);
		FSClose(ref);
		FlushVol(NULL, 0);
	}
	sprintf(msg, "ESCAPE File Manager report: HCreate %d HOpen %d FSWrite %d (%ld bytes)", e1, e2, e3, len);
	show(msg);
	/* ... and natively through the gadget (in the share, which the Mac may write) */
	fd = lsys(5, (long)"/home/mac/Mac/escape-report.txt", 01101, 0644, 0);
	if (fd >= 0) { lsys(4, fd, (long)report, strlen(report), 0); lsys(6, fd, 0, 0, 0); }
	gadget[0] = gadget[1] = 0;

	unsigned long end = TickCount() + 8 * 60;
	while (TickCount() < end) {
		EventRecord ev;
		if (WaitNextEvent(mDownMask | keyDownMask, &ev, 30, NULL)) break;
	}
	return 0;
}
