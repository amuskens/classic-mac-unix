/* tonegen: write a test tone for /dev/quadra-pcm (unsigned 8-bit mono,
 * 22050 Hz, patches/kernel/0082-quadra-pcm.patch) to standard output.
 *
 *   tonegen [SECONDS [HZ]]        default 10 s of 440 Hz
 *   tonegen 10 440 > /dev/quadra-pcm
 *
 * A triangle wave in integer arithmetic: no FPU instructions, so it runs
 * the same on a Duo without an FPU (docs/overnight-tests.md, T6). */
#include <errno.h>
#include <stdlib.h>
#include <unistd.h>

#define RATE 22050

int main(int argc, char **argv)
{
	long seconds = argc > 1 ? strtol(argv[1], NULL, 10) : 10;
	long hz = argc > 2 ? strtol(argv[2], NULL, 10) : 440;
	unsigned char buf[1024];
	unsigned long phase = 0, step, total, done = 0;

	if (seconds < 1 || seconds > 3600 || hz < 20 || hz > 5000)
		return 2;
	/* 32-bit phase accumulator: 2^32 per period */
	step = (unsigned long)(((unsigned long long)hz << 32) / RATE);
	total = (unsigned long)seconds * RATE;
	while (done < total) {
		size_t n = total - done < sizeof buf ? total - done : sizeof buf, i, off = 0;
		for (i = 0; i < n; i++) {
			unsigned long p = phase >> 24;	/* 0..255 */
			unsigned int tri = p < 128 ? p * 2 : (255 - p) * 2;
			/* about -12 dB around the midpoint 128 */
			buf[i] = (unsigned char)(128 - 32 + tri / 4);
			phase += step;
		}
		while (off < n) {
			ssize_t w = write(1, buf + off, n - off);
			if (w < 0 && errno == EINTR)
				continue;
			if (w <= 0)
				return 1;
			off += (size_t)w;
		}
		done += n;
	}
	return 0;
}
