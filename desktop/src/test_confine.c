/*
 * test_confine.c - the system-call filter of confine.c, run here by a
 * small interpreter in place of the kernel: every listed call must be let
 * through, every other refused, and the argument checks must look at the
 * right word whichever way round the kernel's data is. Then two rules of
 * Expedition's that need no kernel: which addresses its helper does not
 * connect to (web_local.h), and how much of a folder a file named on the
 * command line opens (web_confine_file_scope).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include "confine.h"
#include "web_confine.h"
#include "web_local.h"

static int bad;

#define CHECK(what, ok) do { if (!(ok)) { printf("FAIL: %s (line %d)\n", what, __LINE__); bad++; } } while (0)

/* The kernel's seccomp_data for one call, in the byte order asked for. */
static void put32(uint8_t *p, uint32_t v, int big)
{
	for (int i = 0; i < 4; i++) p[i] = (uint8_t)(v >> (big ? 24 - 8 * i : 8 * i));
}

static uint32_t get32(const uint8_t *p, int big)
{
	uint32_t v = 0;
	for (int i = 0; i < 4; i++) v |= (uint32_t)p[i] << (big ? 24 - 8 * i : 8 * i);
	return v;
}

/* Classic BPF, the instructions confine_filter uses. ~0 for a program the
 * kernel would not have taken. */
static uint32_t run(const ConfineInsn *f, int len, const uint8_t data[64], int big)
{
	uint32_t a = 0;
	for (int pc = 0; pc < len; pc++) {
		const ConfineInsn *i = &f[pc];
		switch (i->code) {
		case 0x20:
			if (i->k > 60 || i->k % 4) return ~0u;
			a = get32(data + i->k, big);
			break;
		case 0x54: a &= i->k; break;
		case 0x15: pc += a == i->k ? i->jt : i->jf; break;
		case 0x06: return i->k;
		default: return ~0u;
		}
	}
	return ~0u;	/* ran off the end */
}

static const uint32_t families[] = { 2, 10 };
static const uint32_t none[] = { 0 };
static const ConfineCall calls[] = {
	{ 102, families, 2, 0, 0xffffffffu, 97 },	/* an argument, or errno 97 */
	{ 3 },
	{ 4 },
	{ 5, none, 1, 2, 07111, 0 },			/* some bits of an argument must be clear */
	{ 54, NULL, 0, 0, 0, 25 },			/* always errno 25 */
	{ 400, none, 1, 4, 0xffffffffu, 0 },		/* the last argument a filter can see when shifted */
	{ 3, NULL, 0, 0, 0, 1 },			/* a second entry for a number does not count */
};
enum { CALLS = sizeof calls / sizeof calls[0], ARCH = 4, REFUSE = CONFINE_RET_TRAP };

static uint32_t ask(const ConfineInsn *f, int len, int big, int shift, uint32_t arch, uint32_t nr, int arg, uint32_t value)
{
	uint8_t data[64];
	memset(data, 0, sizeof data);
	put32(data, nr, big);
	put32(data + 4, arch, big);
	/* as m68k's kernel does: the number where the first argument belongs */
	if (shift) put32(data + 16 + (big ? 4 : 0), nr, big);
	/* the high word is rubbish that must not be looked at */
	put32(data + 16 + 8 * (arg + shift) + (big ? 0 : 4), 0xdeadbeefu, big);
	put32(data + 16 + 8 * (arg + shift) + (big ? 4 : 0), value, big);
	return run(f, len, data, big);
}

/* An address as text, through the rule. */
static int local4(int a, int b, int c, int d)
{
	unsigned char v[4] = { (unsigned char)a, (unsigned char)b, (unsigned char)c, (unsigned char)d };
	return web_local_address(4, v);
}

static int local6(const char *hex)	/* 32 hex digits */
{
	unsigned char v[16];
	for (int i = 0; i < 16; i++) {
		unsigned byte = 0;
		sscanf(hex + 2 * i, "%2x", &byte);
		v[i] = (unsigned char)byte;
	}
	return web_local_address(16, v);
}

static void test_local(void)
{
	CHECK("127.0.0.1 is this computer", local4(127, 0, 0, 1));
	CHECK("all of 127/8 is", local4(127, 255, 255, 254) && local4(127, 1, 2, 3));
	CHECK("0.0.0.0 is (Linux connects it to itself)", local4(0, 0, 0, 0) && local4(0, 1, 2, 3));
	CHECK("169.254/16 is the link's own", local4(169, 254, 169, 254) && local4(169, 254, 0, 1));
	CHECK("a public address is not", !local4(93, 184, 216, 34) && !local4(8, 8, 8, 8) && !local4(128, 0, 0, 1));
	CHECK("private networks are left alone", !local4(10, 0, 2, 2) && !local4(192, 168, 1, 1) && !local4(172, 16, 0, 1));
	CHECK("neighbours of the refused ranges are not refused", !local4(126, 255, 255, 255) && !local4(1, 0, 0, 0) &&
	      !local4(169, 253, 1, 1) && !local4(169, 255, 1, 1));
	CHECK("::1 is this computer", local6("00000000000000000000000000000001"));
	CHECK(":: is", local6("00000000000000000000000000000000"));
	CHECK("fe80::/10 is the link's own", local6("fe800000000000000000000000000001") && local6("febf0000000000000000000000000001"));
	CHECK("fec0:: and fc00:: are not refused", !local6("fec00000000000000000000000000001") && !local6("fc000000000000000000000000000001"));
	CHECK("::ffff:127.0.0.1 is this computer", local6("00000000000000000000ffff7f000001"));
	CHECK("::ffff:169.254.169.254 is the link's own", local6("00000000000000000000ffffa9fea9fe"));
	CHECK("::ffff:8.8.8.8 is not", !local6("00000000000000000000ffff08080808"));
	CHECK("::127.0.0.1, the old way, is refused", local6("0000000000000000000000007f000001"));
	CHECK("64:ff9b::127.0.0.1 is this computer", local6("0064ff9b00000000000000007f000001"));
	CHECK("64:ff9b::8.8.8.8 is not", !local6("0064ff9b000000000000000008080808"));
	CHECK("a public IPv6 address is not", !local6("20010db8000000000000000000000001") && !local6("26062800022000010248189325c81946"));
	unsigned char odd[8] = { 8, 8, 8, 8, 8, 8, 8, 8 };
	CHECK("an address of no known length is refused", web_local_address(8, odd));
}

static void put(const char *base, const char *name)
{
	char path[PATH_MAX];
	snprintf(path, sizeof path, "%s/%s", base, name);
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd < 0 || write(fd, "x", 1) != 1) CHECK("the test's own file", 0);
	if (fd >= 0) close(fd);
}

static int scope(const char *base, const char *name, char *real)
{
	char path[PATH_MAX];
	snprintf(path, sizeof path, "%s/%s", base, name);
	real[0] = 0;
	return web_confine_file_scope(path, real);
}

static int ends(const char *s, const char *tail)
{
	size_t n = strlen(s), m = strlen(tail);
	return n >= m && !strcmp(s + n - m, tail);
}

/* A home folder made for the test, and what `deskweb FILE` would open for
 * files in and around it. */
static void test_scope(void)
{
	char base[PATH_MAX] = "/tmp/test_confine.XXXXXX", home[PATH_MAX], path[PATH_MAX], real[PATH_MAX], cwd[PATH_MAX];
	static const char *const folders[] = { "home", "home/site", "home/.config", "home/site/.finf", "home/shared", "home/drop", "elsewhere" };
	if (!mkdtemp(base)) {
		CHECK("a folder for the test", 0);
		return;
	}
	for (unsigned i = 0; i < sizeof folders / sizeof folders[0]; i++) {
		snprintf(path, sizeof path, "%s/%s", base, folders[i]);
		mkdir(path, 0755);
	}
	snprintf(path, sizeof path, "%s/home/shared", base);
	chmod(path, 0777);	/* others write here */
	snprintf(path, sizeof path, "%s/home/drop", base);
	chmod(path, 01777);	/* as /tmp is */
	snprintf(home, sizeof home, "%s/home", base);
	setenv("HOME", home, 1);
	put(base, "home/site/page.html");
	put(base, "home/site/.hidden.html");
	put(base, "home/site/.finf/page.html");
	put(base, "home/page.html");
	put(base, "home/.config/cookies.html");
	put(base, "home/shared/page.html");
	put(base, "home/drop/page.html");
	put(base, "elsewhere/page.html");
	put(base, "above.html");
	snprintf(path, sizeof path, "%s/home/link.html", base);
	if (symlink("site/page.html", path)) CHECK("a link for the test", 0);
	snprintf(path, sizeof path, "%s/home/sitelink", base);
	if (symlink("site", path)) CHECK("a link for the test", 0);
	snprintf(path, sizeof path, "%s/home/site/jar.html", base);
	if (symlink("../.config/cookies.html", path)) CHECK("a link for the test", 0);

	CHECK("a page in a folder of the home: the folder too", scope(base, "home/site/page.html", real) == WEB_FILE_FOLDER && ends(real, "/home/site/page.html"));
	CHECK("a file in the home folder itself: the file alone", scope(base, "home/page.html", real) == WEB_FILE_ALONE);
	CHECK("a file above the home folder: the file alone", scope(base, "above.html", real) == WEB_FILE_ALONE);
	CHECK("a folder apart from the home, the user's own: the folder too", scope(base, "elsewhere/page.html", real) == WEB_FILE_FOLDER);
	CHECK("a hidden file: nothing", scope(base, "home/site/.hidden.html", real) == WEB_FILE_NONE);
	CHECK("a file in a hidden folder of the home: nothing", scope(base, "home/.config/cookies.html", real) == WEB_FILE_NONE);
	CHECK("a Mac's sidecar file: nothing", scope(base, "home/site/.finf/page.html", real) == WEB_FILE_NONE);
	CHECK("a link to a hidden file: nothing", scope(base, "home/site/jar.html", real) == WEB_FILE_NONE);
	CHECK("a folder others may write in: the file alone", scope(base, "home/shared/page.html", real) == WEB_FILE_ALONE);
	CHECK("a folder like /tmp: the file alone", scope(base, "home/drop/page.html", real) == WEB_FILE_ALONE);
	CHECK("a folder: nothing", scope(base, "home/site", real) == WEB_FILE_NONE);
	CHECK("no such file: nothing", scope(base, "home/site/none.html", real) == WEB_FILE_NONE);
	CHECK("no name: nothing", web_confine_file_scope(NULL, real) == WEB_FILE_NONE && web_confine_file_scope("", real) == WEB_FILE_NONE);
	/* (root's links are taken for the system's own layout: not as root) */
	if (getuid()) {
		CHECK("a link somebody made: what it leads to, alone", scope(base, "home/link.html", real) == WEB_FILE_ALONE && ends(real, "/home/site/page.html"));
		CHECK("a file reached through a linked folder: alone", scope(base, "home/sitelink/page.html", real) == WEB_FILE_ALONE);
	}
	/* a name that is relative to where the program was started */
	snprintf(path, sizeof path, "%s/home/site", base);
	if (getcwd(cwd, sizeof cwd) && !chdir(path)) {
		CHECK("a relative name", web_confine_file_scope("page.html", real) == WEB_FILE_FOLDER && ends(real, "/home/site/page.html"));
		CHECK("a relative name through ..", web_confine_file_scope("../page.html", real) == WEB_FILE_ALONE);
		if (chdir(cwd)) CHECK("back to where the test started", 0);
	}
	snprintf(path, sizeof path, "rm -rf '%s'", base);
	if (strstr(base, "/test_confine.") && system(path)) CHECK("removing the test's folder", 0);
}

/* What the program that started Expedition left open is closed at the
 * start: tried in a child, which holds a file, a pipe and two descriptors
 * with high numbers, as a careless launcher might leave them. */
static void test_inherited(void)
{
	fflush(stdout);
	pid_t pid = fork();
	if (!pid) {
		int p[2], file = open("/dev/null", O_RDWR);
		if (file < 0 || pipe(p) || dup2(file, 40) != 40 || dup2(p[1], 200) != 200) _exit(2);
		int std = fcntl(0, F_GETFD) != -1 && fcntl(1, F_GETFD) != -1 && fcntl(2, F_GETFD) != -1;
		web_confine_inherited();
		int left = 0;
		for (int fd = 3; fd < 256; fd++) left += fcntl(fd, F_GETFD) != -1;
		if (left) _exit(3);
		/* standard input, output and error are not its business */
		if (std && (fcntl(0, F_GETFD) == -1 || fcntl(1, F_GETFD) == -1 || fcntl(2, F_GETFD) == -1)) _exit(4);
		_exit(0);
	}
	int status = -1;
	CHECK("a child for the test", pid > 0 && waitpid(pid, &status, 0) == pid);
	CHECK("the descriptors for the test", !(WIFEXITED(status) && WEXITSTATUS(status) == 2));
	CHECK("every inherited descriptor above standard error is closed", !(WIFEXITED(status) && WEXITSTATUS(status) == 3));
	CHECK("standard input, output and error stay open", !(WIFEXITED(status) && WEXITSTATUS(status) == 4));
	CHECK("the child ended as it should", WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

int main(void)
{
	ConfineInsn f[256];
	test_local();
	test_scope();
	test_inherited();
	for (int big = 0; big < 2; big++)
		for (int shift = 0; shift < 2; shift++) {
			int arg0 = 16 + 8 * shift + (big ? 4 : 0);
			int len = confine_filter(f, 256, calls, CALLS, ARCH, arg0, REFUSE);
			CHECK("the filter is made", len > 0);
			CHECK("another processor's calls end the process", ask(f, len, big, shift, 99, 3, 0, 0) == CONFINE_RET_KILL);
			CHECK("a listed call", ask(f, len, big, shift, ARCH, 3, 0, 0) == CONFINE_RET_ALLOW);
			CHECK("a listed call, whatever its arguments", ask(f, len, big, shift, ARCH, 4, 1, 77) == CONFINE_RET_ALLOW);
			CHECK("the first value", ask(f, len, big, shift, ARCH, 102, 0, 2) == CONFINE_RET_ALLOW);
			CHECK("the last value", ask(f, len, big, shift, ARCH, 102, 0, 10) == CONFINE_RET_ALLOW);
			CHECK("another value", ask(f, len, big, shift, ARCH, 102, 0, 1) == (CONFINE_RET_ERRNO | 97));
			/* shifted, args[0] holds the number 102: it must not be taken for the argument */
			CHECK("the number is not the argument", ask(f, len, big, shift, ARCH, 102, 0, 0) == (CONFINE_RET_ERRNO | 97));
			CHECK("masked bits clear", ask(f, len, big, shift, ARCH, 5, 2, 0644) == CONFINE_RET_ALLOW);
			CHECK("a masked bit set", ask(f, len, big, shift, ARCH, 5, 2, 0755) == REFUSE);
			CHECK("always an error", ask(f, len, big, shift, ARCH, 54, 0, 0) == (CONFINE_RET_ERRNO | 25));
			CHECK("the fifth argument", ask(f, len, big, shift, ARCH, 400, 4, 0) == CONFINE_RET_ALLOW);
			CHECK("the fifth argument, set", ask(f, len, big, shift, ARCH, 400, 4, 1) == REFUSE);
			for (uint32_t nr = 0; nr < 600; nr++) {
				int listed = 0;
				for (int i = 0; i < CALLS; i++) listed |= calls[i].nr == (int)nr;
				if (!listed) CHECK("a call that is not listed", ask(f, len, big, shift, ARCH, nr, 0, 0) == REFUSE);
			}
			CHECK("a filter that does not fit", confine_filter(f, len - 1, calls, CALLS, ARCH, arg0, REFUSE) < 0);
		}
	/* The sixth argument is past the kernel's data when the arguments are shifted. */
	static const ConfineCall sixth[] = { { 7, none, 1, 5, 0xffffffffu, 0 } };
	CHECK("the sixth argument, in place", confine_filter(f, 256, sixth, 1, ARCH, 16 + 4, REFUSE) > 0);
	CHECK("the sixth argument, shifted", confine_filter(f, 256, sixth, 1, ARCH, 16 + 8 + 4, REFUSE) < 0);
	static const ConfineCall empty[] = { { 7, none, 0, 0, 0xffffffffu, 0 } };
	CHECK("values without any", confine_filter(f, 256, empty, 1, ARCH, 16, REFUSE) < 0);
	printf("test_confine: %s\n", bad ? "FAILED" : "ok");
	return bad != 0;
}
