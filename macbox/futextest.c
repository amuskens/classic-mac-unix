/*
 * futextest - check that contended futexes work on this kernel/CPU.
 * 1) raw FUTEX_WAIT on a value that doesn't match: must return EAGAIN
 * 2) raw FUTEX_WAIT with a 10 ms timeout: must return ETIMEDOUT
 * 3) two threads contending on one pthread mutex (glibc aborts on futex errors)
 * 4) the same with localtime() in both threads (glibc's tzset lock)
 * Optional arg: map low memory at 0 first, like macbox does.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <linux/futex.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static long futex(int *uaddr, int op, int val, const struct timespec *ts)
{
	return syscall(SYS_futex, uaddr, op, val, ts, NULL, 0);
}

static pthread_mutex_t m = PTHREAD_MUTEX_INITIALIZER;
static volatile long counter;
static int mode;

static void *worker(void *arg)
{
	for (int i = 0; i < 20000; i++) {
		if (mode == 0) {
			pthread_mutex_lock(&m);
			counter++;
			pthread_mutex_unlock(&m);
		} else {
			time_t t = time(NULL) + i;
			struct tm tm;
			localtime_r(&t, &tm);
			counter++;
		}
	}
	return NULL;
}

static void contend(int which, const char *name)
{
	pthread_t a, b;
	mode = which;
	counter = 0;
	pthread_create(&a, NULL, worker, NULL);
	pthread_create(&b, NULL, worker, NULL);
	pthread_join(a, NULL);
	pthread_join(b, NULL);
	printf("%-28s ok (%ld iterations)\n", name, counter);
}

int main(int argc, char **argv)
{
	if (argc > 1) {
		void *p = mmap(0, 32 << 20, PROT_READ | PROT_WRITE | PROT_EXEC,
		               MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
		printf("mapped 32 MB at 0: %s\n", p == MAP_FAILED ? strerror(errno) : "ok");
	}
	static int word __attribute__((aligned(4))) = 1;
	long r = futex(&word, FUTEX_WAIT_PRIVATE, 0, NULL);
	printf("FUTEX_WAIT mismatch:         r=%ld errno=%d (%s) [want EAGAIN]\n", r, errno, strerror(errno));
	struct timespec ts = { 0, 10 * 1000 * 1000 };
	r = futex(&word, FUTEX_WAIT_PRIVATE, 1, &ts);
	printf("FUTEX_WAIT timeout:          r=%ld errno=%d (%s) [want ETIMEDOUT]\n", r, errno, strerror(errno));
	r = futex(&word, FUTEX_WAIT, 1, &ts);
	printf("FUTEX_WAIT shared timeout:   r=%ld errno=%d (%s) [want ETIMEDOUT]\n", r, errno, strerror(errno));
	contend(0, "pthread mutex contention:");
	contend(1, "localtime contention:");
	return 0;
}
