/* Host test of passwd_rule.h, the rule of the set-user-ID passwd front end:
 * who may set a first password, and the /proc/self/stat parser it uses.
 * Run by "make -C desktop test".
 * SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include <stdio.h>
#include "passwd_rule.h"

static int checks;
#define CHECK(x) do { assert(x); checks++; } while (0)

/* in the foreground of tty1, reading the password from it */
static struct passwd_caller console(void)
{
	return (struct passwd_caller){ .ruid = 501, .entry = 1, .empty = 1,
		.tty_nr = PASSWD_CONSOLE_TTY_NR, .pgrp = 300, .tpgid = 300,
		.stdin_console = 1, .stdin_foreground = 1 };
}

int main(void)
{
	struct passwd_caller c = console();
	CHECK(passwd_rule(&c) == PASSWD_RUN);

	/* An existing password: BusyBox asks for it, wherever the caller is. */
	c = (struct passwd_caller){ .ruid = 501, .entry = 1, .empty = 0 };
	CHECK(passwd_rule(&c) == PASSWD_RUN);
	/* Root is not affected, even with nothing known about it. */
	c = (struct passwd_caller){ .ruid = 0 };
	CHECK(passwd_rule(&c) == PASSWD_RUN);
	/* The set-user-ID bit not honoured (no new privileges, a tracer): no entry. */
	c = console();
	c.entry = 0;
	CHECK(passwd_rule(&c) == PASSWD_NO_ENTRY);
	c.empty = 0;
	CHECK(passwd_rule(&c) == PASSWD_NO_ENTRY);

	/* First password: every condition matters. */
	c = console();
	c.tty_nr = 0;				/* no controlling terminal (desk's programs, setsid) */
	CHECK(passwd_rule(&c) == PASSWD_NOT_CONSOLE);
	c = console();
	c.tty_nr = (136ul << 8) | 0;		/* a pseudo-terminal it made, /dev/pts/0 */
	CHECK(passwd_rule(&c) == PASSWD_NOT_CONSOLE);
	c = console();
	c.tty_nr = (4ul << 8) | 64;		/* the serial port, ttyS0 */
	CHECK(passwd_rule(&c) == PASSWD_NOT_CONSOLE);
	c = console();
	c.tty_nr = (4ul << 8) | 2;		/* another virtual console */
	CHECK(passwd_rule(&c) == PASSWD_NOT_CONSOLE);
	c = console();
	c.tpgid = 301;				/* a background job of the console's shell */
	CHECK(passwd_rule(&c) == PASSWD_NOT_CONSOLE);
	c = console();
	c.tpgid = -1;
	c.pgrp = -1;
	CHECK(passwd_rule(&c) == PASSWD_NOT_CONSOLE);
	c = console();
	c.stdin_console = 0;			/* the password from a pipe or a file */
	CHECK(passwd_rule(&c) == PASSWD_NOT_CONSOLE);
	c = console();
	c.stdin_foreground = 0;			/* fd 0 tty1 opened by name, not its terminal */
	CHECK(passwd_rule(&c) == PASSWD_NOT_CONSOLE);
	c = console();
	c.ruid = 502;				/* any account, not only mac */
	CHECK(passwd_rule(&c) == PASSWD_RUN);

	/* /proc/self/stat */
	long pgrp = 0, tpgid = 0;
	unsigned long tty = 0;
	CHECK(!passwd_parse_stat("412 (passwd) R 400 412 400 1025 412 4194560 90 0 0 0\n", &pgrp, &tty, &tpgid));
	CHECK(pgrp == 412 && tty == PASSWD_CONSOLE_TTY_NR && tpgid == 412);
	/* a name that tries to shift the fields */
	CHECK(!passwd_parse_stat("77 (a) R 1 2 3 1025 2) S 9 77 77 0 -1 0\n", &pgrp, &tty, &tpgid));
	CHECK(pgrp == 77 && tty == 0 && tpgid == -1);
	CHECK(!passwd_parse_stat("5 (x y) S 1 5 5 34816 5 0", &pgrp, &tty, &tpgid));
	CHECK(pgrp == 5 && tty == 34816 && tpgid == 5);
	CHECK(passwd_parse_stat("5 (x) S 1 5", &pgrp, &tty, &tpgid) == -1);
	CHECK(passwd_parse_stat("5 x S 1 5 5 0 0", &pgrp, &tty, &tpgid) == -1);
	CHECK(passwd_parse_stat("", &pgrp, &tty, &tpgid) == -1);
	CHECK(passwd_parse_stat("5 (x) S 1 5 5 0 z", &pgrp, &tty, &tpgid) == -1);
	/* /etc/passwd and /etc/shadow as BusyBox reads them */
	const char *pw = "root:x:0:0:root:/root:/bin/sh\nmacx:x:5010:20::/home/macx:/bin/sh\n"
			 "mac:x:501:20:Mac User:/home/mac:/bin/sh\nbroken\nbob:x:502:20:Bob:/home/bob:/bin/sh";
	const char *sh = "root:!:20000:0:99999:7:::\nmac::20000:0:99999:7:::\nbob:$5$s$h:1::::::\nmacx:!";
	size_t len = 99;
	const char *f = passwd_field(pw, 2, "501", 0, &len);
	CHECK(f && len == 3 && !strncmp(f, "mac", 3));
	CHECK((f = passwd_field(pw, 2, "502", 0, &len)) && len == 3 && !strncmp(f, "bob", 3));
	CHECK(!passwd_field(pw, 2, "50", 0, &len) && !passwd_field(pw, 2, "", 0, &len));
	CHECK((f = passwd_field(sh, 0, "mac", 1, &len)) && len == 0);
	CHECK((f = passwd_field(sh, 0, "bob", 1, &len)) && len == 6 && !strncmp(f, "$5$s$h", 6));
	CHECK((f = passwd_field(sh, 0, "macx", 1, &len)) && len == 1 && *f == '!');
	CHECK((f = passwd_field(sh, 0, "root", 1, &len)) && len == 1 && *f == '!');
	CHECK(!passwd_field(sh, 0, "ma", 1, &len) && !passwd_field(sh, 0, "broken", 1, &len));
	CHECK(!passwd_field("", 0, "mac", 1, &len));
	printf("passwd rule: %d checks passed\n", checks);
	return 0;
}
