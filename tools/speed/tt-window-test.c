// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * Function test of the MacBox TT window (patch 0102, /dev/macbox-tt) on a
 * kernel booted with macbox_tt=16M@BASE, BASE 16M or more, or 0 with the
 * kernel moved to physical 16 MB (patches 0185/0186).  Root.  QEMU q800 implements the
 * 68040 TT registers, so the logic can be checked there; it has no ATC,
 * so nothing here is a timing.  Checks:
 *  - mmap at another address, a partial length, MAP_PRIVATE or without
 *    write or execute permission: EINVAL; without CAP_SYS_RAWIO: EPERM;
 *  - mmap at BASE, 16 MB, MAP_SHARED: works, reads zero, keeps writes;
 *  - a second open or mmap while it is owned: EBUSY;
 *  - mprotect, partial munmap and mremap of the window: refused;
 *  - a forked child does not have it: reading BASE faults in the child
 *    (with the TT left on, the read would succeed);
 *  - /proc/PID/mem of the owner cannot read the window (a PFN mapping;
 *    m68k has no HAVE_IOREMAP_PROT for vm_ops->access): an error, no oops;
 *  - an unrelated process at BASE sees its own memory, not the window;
 *  - after munmap the window can be mapped again, and it is zeroed;
 *  - an owner killed by SIGKILL, or one that execs, releases it;
 *  - with macbox_tt=16M@BASE,nopte (no page table entries) the owner's
 *    reads and writes work only through the TT: proof that it is engaged;
 *  - base 0: /proc/m68k_atc says kernel_moved 1, and the window covers
 *    the NULL page too (a fresh owner reads zero at address 0).
 * usage: tt-window-test
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define TT (16ul << 20)
static int failures;
static void check(int ok, const char *what)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	if (!ok) failures++;
}

/* the window's base; *size 0 if there is none (base 0 is a window) */
static unsigned long tt_base(unsigned long *size)
{
	unsigned long base = 0, sz = ~0ul, v;
	char line[96];
	FILE *f = fopen("/proc/m68k_atc", "r");

	while (f && fgets(line, sizeof line, f)) {
		if (sscanf(line, "macbox_tt_base %lx", &v) == 1)
			base = v;
		if (sscanf(line, "macbox_tt_size %lu", &v) == 1)
			sz = v;
	}
	if (f) fclose(f);
	*size = sz == ~0ul ? (base ? TT : 0) : sz;	/* a kernel before 0186 */
	return base;
}

static int tt_flag(const char *name)
{
	int v = -1, n;
	char line[96], fmt[64];
	FILE *f = fopen("/proc/m68k_atc", "r");

	snprintf(fmt, sizeof fmt, "%s %%d", name);
	while (f && fgets(line, sizeof line, f))
		if (sscanf(line, fmt, &n) == 1)
			v = n;
	if (f) fclose(f);
	return v;
}

/* a child maps the window, then ends by how: 0 SIGKILL, 1 exec */
static int child_releases(int how, unsigned long base)
{
	int st, p[2], go[2];
	char c;
	if (pipe(p) || pipe(go)) return 0;
	pid_t pid = fork();
	if (pid == 0) {
		int fd = open("/dev/macbox-tt", O_RDWR);	/* not CLOEXEC: exec must still release it */
		void *w = fd < 0 ? MAP_FAILED :
			mmap((void *)base, TT, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0);
		c = w == (void *)base ? 'y' : 'n';
		if (write(p[1], &c, 1) != 1) _exit(1);
		if (read(go[0], &c, 1) != 1) _exit(1);	/* after the parent saw it owned */
		if (how == 1) { execlp("sleep", "sleep", "5", (char *)NULL); _exit(7); }
		for (;;) pause();
	}
	close(p[1]);
	if (read(p[0], &c, 1) != 1) c = 'n';
	close(p[0]);
	int owned_while = tt_flag("macbox_tt_owned");
	if (write(go[1], "g", 1) != 1) owned_while = -1;
	close(go[0]);
	close(go[1]);
	int owned_exec = 1;
	if (how == 0)
		kill(pid, SIGKILL);
	else	/* while sleep runs: released once exec replaced the mm */
		for (int k = 0; k < 40 && (owned_exec = tt_flag("macbox_tt_owned")) != 0; k++)
			usleep(100000);
	if (how == 1)
		kill(pid, SIGKILL);
	waitpid(pid, &st, 0);
	if (how == 1)
		return c == 'y' && owned_while == 1 && owned_exec == 0;
	return c == 'y' && owned_while == 1 && tt_flag("macbox_tt_owned") == 0;
}

static void *map(int fd, unsigned long at, size_t len, int flags)
{
	return mmap((void *)at, len, PROT_READ | PROT_WRITE | PROT_EXEC, flags | MAP_FIXED_NOREPLACE, fd, 0);
}

int main(void)
{
	unsigned long size, base = tt_base(&size);
	int fd, fd2, st;
	uint32_t *w;
	pid_t pid;
	char probe_at[32];

	if (!size) {
		printf("tt-window-test: no window (boot with macbox_tt=16M@16M or 16M@0); skipped\n");
		return 3;
	}
	printf("tt-window-test: window at %#lx\n", base);
	check(size == TT, "macbox_tt_size is 16 MB");
	if (!base)
		check(tt_flag("kernel_moved") == 1, "base 0: kernel_moved 1");
	/* the other process checks 2 MB inside the window, 1 MB above its base */
	snprintf(probe_at, sizeof probe_at, "%lx", base + 0x100000);
	fd = open("/dev/macbox-tt", O_RDWR | O_CLOEXEC);
	check(fd >= 0, "open /dev/macbox-tt");
	if (fd < 0) return 1;
	check(map(fd, base + TT, TT, MAP_SHARED) == MAP_FAILED && errno == EINVAL, "mmap elsewhere: EINVAL");
	check(map(fd, base, TT / 2, MAP_SHARED) == MAP_FAILED && errno == EINVAL, "mmap 8 MB: EINVAL");
	check(map(fd, base, TT, MAP_PRIVATE) == MAP_FAILED && errno == EINVAL, "mmap MAP_PRIVATE: EINVAL");
	check(mmap((void *)base, TT, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0) == MAP_FAILED &&
	      errno == EINVAL, "mmap without PROT_EXEC: EINVAL");
	check(mmap((void *)base, TT, PROT_READ | PROT_EXEC, MAP_SHARED | MAP_FIXED_NOREPLACE, fd, 0) == MAP_FAILED &&
	      errno == EINVAL, "mmap without PROT_WRITE: EINVAL");
	/* the device's mode is checked at open only; mmap checks the caller */
	pid = fork();
	if (pid == 0) {
		if (setresuid(65534, 65534, 65534)) _exit(2);
		_exit(map(fd, base, TT, MAP_SHARED) == MAP_FAILED && errno == EPERM ? 0 : 1);
	}
	waitpid(pid, &st, 0);
	check(WIFEXITED(st) && WEXITSTATUS(st) == 0, "mmap without CAP_SYS_RAWIO (an open fd, uid 65534): EPERM");
	w = map(fd, base, TT, MAP_SHARED);
	check(w == (void *)base, "mmap at the base, 16 MB, shared");
	if (w != (void *)base) return 1;
	if (tt_flag("macbox_tt_nopte") == 1) {
		/* no page table entries: without the TT the next access is SIGBUS */
		w[0] = 0x12345678;
		w[TT / 4 - 1] = w[0] ^ 1;
		check(w[0] == 0x12345678 && w[TT / 4 - 1] == 0x12345679,
		      "nopte: the owner reads and writes the window, so the TT is engaged");
		w[0] = w[TT / 4 - 1] = 0;
	}
	{
		unsigned long nz = 0;
		for (size_t i = 0; i < TT / 4; i += 1024)
			nz += w[i] != 0;
		check(nz == 0, "fresh window reads zero");
		if (!base)	/* volatile: a load from NULL, on purpose */
			check(*(volatile uint32_t *)base == 0 && w[1] == 0,
			      "base 0: address 0 is in the window and reads zero");
	}
	for (size_t i = 0; i < TT / 4; i += 1024)
		w[i] = 0xa5000000u ^ (uint32_t)i;
	fd2 = open("/dev/macbox-tt", O_RDWR | O_CLOEXEC);
	check(fd2 < 0 && errno == EBUSY, "second open while owned: EBUSY");
	check(map(fd, base, TT, MAP_SHARED) == MAP_FAILED, "second mmap: refused");
	check(mprotect(w, TT, PROT_READ) == -1, "mprotect of the window: refused");
	check(munmap((char *)w + TT / 2, 4096) == -1 && errno == EINVAL, "partial munmap: EINVAL");
	check(mremap(w, TT, TT, MREMAP_MAYMOVE | MREMAP_FIXED, (void *)(base + TT)) == MAP_FAILED,
	      "mremap to another address: refused");
	check(mremap(w, TT, 2 * TT, MREMAP_MAYMOVE) == MAP_FAILED, "mremap to grow it: refused");
	fd2 = open("/dev/macbox-tt", O_RDWR | O_CLOEXEC);
	check(fd2 < 0 && errno == EBUSY && w[1024] == (0xa5000000u ^ 1024),
	      "still owned and intact after the refused mremaps");

	/* a forked child must not see the window: its read faults */
	pid = fork();
	if (pid == 0) {
		signal(SIGSEGV, SIG_DFL);
		volatile uint32_t x = *(volatile uint32_t *)base;
		(void)x;
		_exit(0);			/* the TT leaked into the child */
	}
	waitpid(pid, &st, 0);
	check(WIFSIGNALED(st) && WTERMSIG(st) == SIGSEGV, "forked child: reading the window faults");

	/* /proc/PID/mem of the owner, from a child: refused for a PFN mapping */
	pid = fork();
	if (pid == 0) {
		char path[64];
		uint32_t v[4];
		snprintf(path, sizeof path, "/proc/%d/mem", getppid());
		int m = open(path, O_RDONLY);
		_exit(m < 0 ? 2 : pread(m, v, sizeof v, (off_t)base + 4096 * 4) < 0 ? 0 : 1);
	}
	waitpid(pid, &st, 0);
	check(WIFEXITED(st) && WEXITSTATUS(st) == 0, "/proc/PID/mem of the window: an error, no oops");

	/* an unrelated process at the same addresses: its own memory */
	pid = fork();
	if (pid == 0) {
		execlp("speedprobe", "speedprobe", "-L", probe_at, "-M", "2", (char *)NULL);
		_exit(9);
	}
	for (int k = 0; k < 40; k++) {		/* keep using the window meanwhile */
		for (size_t i = 0; i < TT / 4; i += 4096)
			w[i] ^= 0x5a5a5a5a;
		usleep(200000);
	}
	waitpid(pid, &st, 0);
	check(WIFEXITED(st) && WEXITSTATUS(st) == 0, "speedprobe -L at the window in another process passes");
	{
		unsigned long badv = 0;
		for (size_t i = 0; i < TT / 4; i += 4096)
			badv += w[i] != (0xa5000000u ^ (uint32_t)i);	/* 40 XORs: even */
		check(badv == 0, "the owner's data survived the other process");
	}

	check(munmap(w, TT) == 0, "munmap the whole window");
	w = map(fd, base, TT, MAP_SHARED);
	check(w == (void *)base, "mapped again after munmap");
	if (w == (void *)base) {
		unsigned long nz = 0;
		for (size_t i = 0; i < TT / 4; i += 1024)
			nz += w[i] != 0;
		check(nz == 0, "zeroed for the next owner");
		munmap(w, TT);
	}
	close(fd);
	check(child_releases(0, base), "an owner killed by SIGKILL releases the window");
	check(child_releases(1, base), "an owner that execs releases the window");
	printf("tt-window-test: %s\n", failures ? "FAILED" : "passed");
	return failures != 0;
}
