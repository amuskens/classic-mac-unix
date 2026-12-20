/*
 * Time Photoshop File-menu input on the Quadra without including SSH,
 * framebuffer encoding or network latency. Needs a verbose desktop and
 * local Remote Access input. Use on a disposable 640x480 session with
 * Photoshop in front, no modal dialog, and File at (48,10). No menu item
 * is chosen. Compare against the desktop's post-wm_shape timestamps.
 * Output is monotonic milliseconds before sending each event. This is
 * time to process layout, not a measure of when pixels become visible.
 *
 * m68k-linux-gnu-gcc -m68030 -Os -nostdlib -static -s -o menu quadra-menu.c
 * ./menu >events && grep 'app Photoshop:' /run/desk/desk.log >>events
 *
 * Alternatively compile with -DCANVAS to time 16 moves on a settled,
 * blank white RGB document with the rectangular marquee tool selected.
 * The small RFB readbacks add measurement overhead. Output is milliseconds
 * until a complete crosshair is observable, or ! for a timeout.
 * Add -DSPACE when starting in integrated mode to toggle the Mac into
 * its own Space, settle for three seconds, and return after the run.
 *
 * -DINVERT exercises Command-I on a disposable flat black or white RGB
 * document. It modifies the document. Four toggles, two sampled patches
 * per toggle. I is time until both patches have changed, ! is timeout.
 *
 * Using the m68k syscall ABI keeps the upload below a few KiB.
 */
#include <asm/unistd.h>
#include <linux/un.h>
#include <stddef.h>

static int call(int n, int a, long b, int c)
{
	register long d0 asm("d0") = n;
	register long d1 asm("d1") = a;
	register long d2 asm("d2") = b;
	register long d3 asm("d3") = c;
	asm volatile("trap #0" : "+d"(d0) : "d"(d1), "d"(d2), "d"(d3) : "cc", "memory");
	return d0;
}

static void stop(int code)
{
	call(__NR_exit, code, 0, 0);
	__builtin_unreachable();
}

static int fd;
static void exchange(int reading, void *p, int n)
{
	while (n) {
		int r = call(reading ? __NR_read : __NR_write, fd, (long)p, n);
		if (r <= 0) stop(2);
		p = (char *)p + r;
		n -= r;
	}
}

static void wait_ms(int ms)
{
	long t[2] = {ms / 1000, (ms % 1000) * 1000000};
	while (call(__NR_nanosleep, (long)t, (long)t, 0) == -4) {}
}

static char results[16][12];
static unsigned long now(void)
{
	long t[2];
	if (call(__NR_clock_gettime, 1, (long)t, 0)) stop(7);
	return t[0]*1000UL + t[1]/1000000;
}

#if defined(CANVAS) || defined(INVERT)
static int sample(int x, int y, int color)
{
	unsigned char query[10] = {3, 0, (x-7)>>8, x-7, (y-7)>>8, y-7, 0, 15, 0, 15};
	unsigned char b[16+225];
	exchange(0, query, sizeof query);
	exchange(1, b, 16);
	if (b[0] || b[2] || b[3] != 1 || b[10] || b[11] != 15 || b[15]) stop(8);
	for (int k = 0; k < 8; ++k)
		if (b[k+4] != query[k+2]) stop(8);
	exchange(1, b+16, 225);
	for (int i = 0; i < 225; ++i) {
		int want = color < 0 ? (i % 15 == 7 || i / 15 == 7 ? 0 : 255) : color;
		if (b[16+i] != want) return 0;
	}
	return 1;
}
#endif

#if defined(INVERT) || defined(SPACE)
static void key(unsigned short sym, int down)
{
	unsigned char msg[8] = {4, down, 0, 0, 0, 0, sym >> 8, sym};
	exchange(0, msg, sizeof msg);
}
#endif

#ifdef SPACE
static void toggle_space(void)
{
	key(0xffe3, 1);
	key(0xffeb, 1);
	key('f', 1);
	wait_ms(180);
	key('f', 0);
	key(0xffeb, 0);
	key(0xffe3, 0);
	wait_ms(3000);
}
#endif

#ifdef INVERT
static int patches(int color)
{
	return sample(380, 286, color) && sample(157, 154, color);
}
#endif

void _start(void)
{
	static struct sockaddr_un addr = {1, "/run/desk/screen"};
	unsigned char b[32];
	unsigned char ev[6] = {5, 0, 0, 48, 0, 10};
	fd = call(__NR_socket, 1, 1, 0);
	if (fd < 0 || call(__NR_connect, fd, (long)&addr, sizeof addr)) stop(1);
	exchange(1, b, 12);
	for (int i = 0; i < 12; i++) if (b[i] != "RFB 003.008\n"[i]) stop(3);
	exchange(0, b, 12);
	exchange(1, b, 2);
	if (b[0] != 1 || b[1] != 1) stop(4);
	exchange(0, b, 1);
	exchange(1, b, 4);
	if (b[0] | b[1] | b[2] | b[3]) stop(5);
	b[0] = 1;
	exchange(0, b, 1);
	exchange(1, b, 24);
	if (b[0] != 2 || b[1] != 128 || b[2] != 1 || b[3] != 224 || b[23] != 7) stop(6);
	exchange(1, b, 7);
	for (int i = 0; i < 7; ++i) if (b[i] != "Copland"[i]) stop(6);
#ifdef SPACE
	toggle_space();
#endif
#ifdef CANVAS
	ev[3] = 180;
	ev[5] = 130;
#endif
	exchange(0, ev, 6);
	int count = 16;
#ifdef INVERT
	count = 4;
	wait_ms(900);
	int color = patches(255) ? 255 : 0;
	if (!patches(color)) stop(9);
#endif
	for (int i = 0; i < count; ++i) {
#ifdef INVERT
		wait_ms(2000);
		color ^= 255;
		unsigned long start = now();
		key(0xffeb, 1);
		key('i', 1);
		wait_ms(180);
		key('i', 0);
		key(0xffeb, 0);
		int hit;
		do {
			wait_ms(180);
			hit = patches(color);
		} while (!hit && now() - start < 30000);
		unsigned long ms = now() - start;
		results[i][0] = hit ? 'I' : '!';
		if (!hit) count = i+1;
#elif defined(CANVAS)
		wait_ms(450);
		ev[3] = i % 2 ? 180 : 240;
		ev[5] = i % 2 ? 130 : 160;
		unsigned long start = now();
		exchange(0, ev, 6);
		int hit;
		do {
			wait_ms(10);
			hit = sample(ev[3], ev[5], -1);
		} while (!hit && now() - start < 2000);
		unsigned long ms = now() - start;
		results[i][0] = hit ? 'M' : '!';
#else
		wait_ms(1600);
		ev[1] ^= 1;
		unsigned long ms = now();
		exchange(0, ev, 6);
		results[i][0] = ev[1] ? '+' : '-';
#endif
		for (int j = 10; j; --j, ms /= 10) results[i][j] = '0' + ms % 10;
		results[i][11] = '\n';
	}
	wait_ms(1600);
#ifdef SPACE
	toggle_space();
#endif
	fd = 1;
	exchange(0, results, count * sizeof results[0]);
	stop(0);
}
