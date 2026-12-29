/* tsamp SECONDS PERIOD_MS OUT PID...: every PERIOD_MS read /proc/uptime and
 * /proc/PID/stat whole (one pread each), keep them in memory, write OUT at
 * the end: a sampler cheap enough to run during a benchmark. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
static char buf[1 << 20];
int main(int argc, char **argv)
{
	if (argc < 5) return 2;
	int secs = atoi(argv[1]), ms = atoi(argv[2]), n = argc - 4, fd[16];
	if (n > 15) n = 15;
	fd[0] = open("/proc/uptime", O_RDONLY);
	for (int i = 0; i < n; i++) {
		char p[64];
		snprintf(p, sizeof p, "/proc/%s/stat", argv[4 + i]);
		fd[i + 1] = open(p, O_RDONLY);
	}
	size_t len = 0;
	struct timespec next;
	clock_gettime(CLOCK_MONOTONIC, &next);
	for (int k = 0; k < secs * 1000 / ms && len + 4096 < sizeof buf; k++) {
		for (int i = 0; i <= n; i++) {
			ssize_t r = fd[i] < 0 ? 0 : pread(fd[i], buf + len, 1024, 0);
			if (r < 0) r = 0;
			while (r > 0 && buf[len + r - 1] == '\n') r--;
			len += r;
			buf[len++] = i == n ? '\n' : '|';
		}
		next.tv_nsec += ms * 1000000L;
		while (next.tv_nsec >= 1000000000L) { next.tv_nsec -= 1000000000L; next.tv_sec++; }
		clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &next, NULL);
	}
	FILE *f = fopen(argv[3], "w");
	if (!f) return 1;
	fwrite(buf, 1, len, f);
	return fclose(f) ? 1 : 0;
}
