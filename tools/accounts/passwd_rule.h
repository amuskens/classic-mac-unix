/*
 * The rule of /usr/bin/passwd, the set-user-ID front end (passwd-suid.c),
 * apart from the code that gathers its inputs, so that the host tests
 * (test_passwd_rule.c, run by "make -C desktop test") can check it.
 *
 * BusyBox's passwd asks for the old password unless it is empty. So while
 * an account has no password, anything running as that user could choose
 * the first one and then use doas with it (docs/accounts.md, "First
 * password"). The front end therefore lets a user set a FIRST password only
 * from the foreground of the text console on the screen, /dev/tty1:
 *
 *  - the caller's controlling terminal is tty1 (tty_nr in /proc/self/stat,
 *    which the kernel fills in; not the name of fd 0, which any process
 *    can open),
 *  - the caller is in that terminal's foreground process group (tpgid in
 *    /proc/self/stat, and tcgetpgrp() on fd 0 agrees),
 *  - fd 0, where BusyBox reads the new password, is that same terminal,
 *    so the password comes from the keyboard and not from a pipe.
 *
 * Root (real uid 0) and a change of an existing password (BusyBox asks for
 * the old one) are not affected. When the caller's own entry cannot be
 * read, for example because the set-user-ID bit was not honoured (no new
 * privileges, or a tracer), it refuses: BusyBox could not write the shadow
 * file anyway.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef PASSWD_RULE_H
#define PASSWD_RULE_H

#include <stdlib.h>
#include <string.h>

/* /dev/tty1 (major 4, minor 1) as /proc/PID/stat encodes it (new_encode_dev) */
#define PASSWD_CONSOLE_TTY_NR ((4ul << 8) | 1ul)

struct passwd_caller {
	unsigned long ruid;
	int entry;		/* the caller's own shadow entry was read */
	int empty;		/* ... and its password field is empty */
	unsigned long tty_nr;	/* controlling terminal, /proc/self/stat field 7 (0: none) */
	long pgrp, tpgid;	/* fields 5 and 8: own process group, the terminal's foreground group */
	int stdin_console;	/* fd 0 is the character device 4:1 */
	int stdin_foreground;	/* tcgetpgrp(0) == getpgrp(): fd 0 is the controlling terminal, in front */
};

enum { PASSWD_RUN, PASSWD_NO_ENTRY, PASSWD_NOT_CONSOLE };

static inline int passwd_rule(const struct passwd_caller *c)
{
	if (c->ruid == 0)
		return PASSWD_RUN;
	if (!c->entry)
		return PASSWD_NO_ENTRY;
	if (!c->empty)
		return PASSWD_RUN;
	if (c->tty_nr == PASSWD_CONSOLE_TTY_NR && c->pgrp > 0 && c->tpgid == c->pgrp &&
	    c->stdin_console && c->stdin_foreground)
		return PASSWD_RUN;
	return PASSWD_NOT_CONSOLE;
}

/* The fields after the command name of /proc/self/stat. The name is in
 * parentheses and may itself hold ") " and spaces: start after the LAST
 * ")". Returns 0 on success. */
static inline int passwd_parse_stat(const char *text, long *pgrp, unsigned long *tty_nr, long *tpgid)
{
	const char *p = strrchr(text, ')');
	if (!p || p[1] != ' ')
		return -1;
	p += 2;
	/* state ppid pgrp session tty_nr tpgid */
	long v[6];
	char *end;
	if (!*p || *p == ' ')
		return -1;
	p++;	/* state, one letter */
	for (int i = 1; i < 6; i++) {
		if (*p != ' ')
			return -1;
		v[i] = strtol(p + 1, &end, 10);
		if (end == p + 1)
			return -1;
		p = end;
	}
	if (*p != ' ' && *p != '\n' && *p)
		return -1;
	*pgrp = v[2];
	*tty_nr = (unsigned long)v[4];
	*tpgid = v[5];
	return 0;
}

/* Field FIELD (0-based) of the line whose field KEY_FIELD is KEY, as BusyBox
 * reads /etc/passwd and /etc/shadow; its length in *LEN */
static inline const char *passwd_field(const char *text, int key_field, const char *key, int fieldno, size_t *len)
{
	size_t klen = strlen(key);
	for (const char *line = text; line && *line; line = strchr(line, '\n'), line = line ? line + 1 : NULL) {
		const char *f[8], *p = line;
		int n = 0;
		for (f[n++] = p; n < 8 && *p && *p != '\n'; p++)
			if (*p == ':')
				f[n++] = p + 1;
		if (n <= key_field || n <= fieldno)
			continue;
		size_t kl = strcspn(f[key_field], ":\n");
		if (kl != klen || strncmp(f[key_field], key, klen))
			continue;
		*len = strcspn(f[fieldno], ":\n");
		return f[fieldno];
	}
	return NULL;
}

#endif
