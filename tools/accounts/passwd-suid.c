/*
 * /usr/bin/passwd: set-user-ID root front end for BusyBox's passwd applet,
 * so that people can change their own password (docs/accounts.md).
 *
 * BusyBox itself is not set-user-ID. Its passwd applet is written to run
 * set-user-ID (BB_SUID_REQUIRE): it uses the real UID to decide whose
 * password may change and asks for the current one unless that is empty.
 * This wrapper gives it a clean start: a fixed environment, fds 0-2 open,
 * and nothing but "passwd" as the applet name. It also refuses to set a
 * FIRST password (the caller has none yet) anywhere but in the foreground
 * of the screen's text console, tty1 (passwd_rule.h says why and how).
 * Built with musl, static.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include "passwd_rule.h"

/* A whole small file, NUL-terminated (no stdio: this stays a few KB) */
static char *slurp(const char *path, char *buf, size_t size)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	size_t got = 0;
	ssize_t n = 1;
	while (fd >= 0 && got < size - 1 && (n = read(fd, buf + got, size - 1 - got)) > 0)
		got += n;
	if (fd >= 0)
		close(fd);
	if (fd < 0 || n < 0 || got == size - 1)
		return NULL;
	buf[got] = 0;
	return buf;
}

static void caller(struct passwd_caller *c)
{
	static char users[16384], shadow[16384];
	*c = (struct passwd_caller){ .ruid = getuid(), .tpgid = -1 };
	char uid[24], *u = uid + sizeof uid - 1, name[64];
	*u = 0;
	unsigned long v = c->ruid;
	do *--u = '0' + v % 10; while (v /= 10);
	/* the account of the real uid, then its shadow entry, readable only
	 * while this runs as root (the set-user-ID bit honoured) */
	size_t len;
	const char *who = slurp("/etc/passwd", users, sizeof users) ? passwd_field(users, 2, u, 0, &len) : NULL;
	if (who && len && len < sizeof name && geteuid() == 0 && slurp("/etc/shadow", shadow, sizeof shadow)) {
		memcpy(name, who, len);
		name[len] = 0;
		if (passwd_field(shadow, 0, name, 1, &len)) {
			c->entry = 1;
			c->empty = len == 0;
		}
	}
	char text[512];
	if (slurp("/proc/self/stat", text, sizeof text) &&
	    passwd_parse_stat(text, &c->pgrp, &c->tty_nr, &c->tpgid))
		c->tty_nr = 0;
	struct stat st;
	c->stdin_console = !fstat(0, &st) && S_ISCHR(st.st_mode) &&
			   major(st.st_rdev) == 4 && minor(st.st_rdev) == 1;
	pid_t front = tcgetpgrp(0);
	c->stdin_foreground = front > 0 && front == getpgrp();
}

static void say(const char *text)
{
	if (write(2, text, strlen(text)) < 0)
		return;
}

int main(int argc, char **argv)
{
	(void)argc;
	/* stdin/stdout/stderr must exist, or the shadow file could become one */
	for (int fd = 0; fd < 3; fd++)
		if (fcntl(fd, F_GETFD) < 0 && open("/dev/null", O_RDWR) != fd)
			return 127;
	struct passwd_caller c;
	caller(&c);
	switch (passwd_rule(&c)) {
	case PASSWD_RUN:
		break;
	case PASSWD_NO_ENTRY:
		say("passwd: cannot read your account in /etc/shadow. passwd needs its\n"
		    "set-user-ID bit, which programs started from a Mac do not get.\n");
		return 1;
	default:
		say("passwd: this account has no password yet. The first one can be chosen only\n"
		    "at the computer itself: the desktop asks for it when it starts (or open\n"
		    "Apple menu > Control Panels > Users), or run passwd at the text console\n"
		    "on the screen (tty1). Changing a password later works anywhere.\n");
		return 1;
	}
	static char *envp[] = { "PATH=/bin:/usr/bin:/sbin:/usr/sbin", NULL };
	argv[0] = "passwd";
	execve("/bin/busybox", argv, envp);
	say("passwd: cannot run /bin/busybox\n");
	return 127;
}
