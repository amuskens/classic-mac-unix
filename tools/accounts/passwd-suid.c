/*
 * /usr/bin/passwd: set-user-ID root front end for BusyBox's passwd applet,
 * so that people can change their own password (docs/accounts.md).
 *
 * BusyBox itself is not set-user-ID. Its passwd applet is written to run
 * set-user-ID (BB_SUID_REQUIRE): it uses the real UID to decide whose
 * password may change and asks for the current one unless that is empty.
 * This wrapper only gives it a clean start: a fixed environment, fds 0-2
 * open, and nothing but "passwd" as the applet name. Built with musl, static.
 */
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	(void)argc;
	/* stdin/stdout/stderr must exist, or the shadow file could become one */
	for (int fd = 0; fd < 3; fd++)
		if (fcntl(fd, F_GETFD) < 0 && open("/dev/null", O_RDWR) != fd)
			return 127;
	static char *envp[] = { "PATH=/bin:/usr/bin:/sbin:/usr/sbin", NULL };
	argv[0] = "passwd";
	execve("/bin/busybox", argv, envp);
	perror("passwd: /bin/busybox");
	return 127;
}
