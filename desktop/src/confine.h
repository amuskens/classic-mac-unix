/*
 * confine.h - a process shuts itself in: Landlock rules for files and the
 * network, and a seccomp list of the system calls it may still make.
 *
 * Used by Expedition (web_confine.c) and by its network helper
 * (tools/expedition/fetch.c), which is linked against another C library:
 * this file and confine.c use no kernel headers, only <sys/syscall.h>.
 * docs/expedition.md says what is confined; docs/sandbox.md 2.2 and 2.3
 * describe the two mechanisms on this kernel.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef DESK_CONFINE_H
#define DESK_CONFINE_H

#include <stddef.h>
#include <stdint.h>

/* The filters are written for one processor. Elsewhere confine_check()
 * says so and nothing is applied. */
#if defined(__linux__) && defined(__m68k__)
#define CONFINE_BUILT 1
#endif

enum { CONFINE_LANDLOCK = 1, CONFINE_SECCOMP = 2, CONFINE_ALL = 3 };

/* Why the last call here failed, as a sentence without its full stop. */
extern char confine_why[160];

/* Can this kernel apply these layers? 0, or -1 with confine_why. For
 * seccomp it sets NO_NEW_PRIVS and puts a first, harmless filter on the
 * process to learn where the kernel keeps system-call arguments
 * (getppid() fails from then on). */
int confine_check(int layers);
/* The kernel's Landlock version, 0 if it has none. Below
 * CONFINE_LANDLOCK_MIN nothing is confined: an older one cannot refuse
 * signals, TCP or truncating. */
int confine_landlock_abi(void);
#define CONFINE_LANDLOCK_MIN 6

/* ---------------------------------------------------------- Landlock */

/* Rights on files, with Landlock's own values. */
#define CONFINE_EXECUTE		(1u << 0)
#define CONFINE_WRITE_FILE	(1u << 1)
#define CONFINE_READ_FILE	(1u << 2)
#define CONFINE_READ_DIR	(1u << 3)
#define CONFINE_REMOVE_DIR	(1u << 4)
#define CONFINE_REMOVE_FILE	(1u << 5)
#define CONFINE_MAKE_DIR	(1u << 7)
#define CONFINE_MAKE_REG	(1u << 8)
#define CONFINE_MAKE_SYM	(1u << 12)
#define CONFINE_REFER		(1u << 13)
#define CONFINE_TRUNCATE	(1u << 14)

typedef struct {
	int fd;			/* the rule set being made, or -1 */
	uint32_t fs;		/* the rights this kernel can refuse */
	int rules;
} ConfineRules;

/* Start a rule set that refuses every right on files that Landlock's
 * version 6 knows, binding a TCP port, signals to processes outside and
 * abstract Unix sockets of processes outside; and connecting by TCP too
 * unless tcp_connect is set. 0, or -1 with confine_why. */
int confine_rules(ConfineRules *r, int tcp_connect);
/* Allow rights on a file, or on a folder and all beneath it. The path is
 * taken from the folder dirfd (or absolute, with -1). Unless follow is set
 * a symbolic link anywhere in it means no rule: a rule belongs to what the
 * path leads to, and a link would move it elsewhere (docs/sandbox.md B1).
 * 0, or -1 if there is no rule (errno says why; ENOENT is common). */
int confine_allow(ConfineRules *r, int dirfd, const char *path, uint32_t rights, int follow);
/* Shut the process in for good. 0, or -1 with confine_why. */
int confine_restrict(ConfineRules *r);

/* ----------------------------------------------------------- seccomp */

/* One system call that is let through. With values, only when
 * (argument arg & mask) is one of them; otherwise, and for a call with err
 * and no values, the call fails with err (or is refused like any call that
 * is not listed, if err is 0). The first entry for a number counts. */
typedef struct {
	int nr;
	const uint32_t *values;
	int nvalues;
	int arg;
	uint32_t mask;
	int err;
} ConfineCall;

/* Refuse every system call that is not listed, from now on and in every
 * program this process starts. A refused call fails with ENOSYS and the
 * first few are named on standard error with who. 0, or -1 with
 * confine_why. */
int confine_calls(const ConfineCall *calls, int n, const char *who);
/* How many calls have been refused that way. */
int confine_refused(void);

/* The filter itself, apart from the kernel, for the host test: a classic
 * BPF program over the kernel's seccomp_data. arg0 is the offset of the
 * low word of the first argument. Returns its length, or -1 if it does not
 * fit in max. */
typedef struct {
	uint16_t code;
	uint8_t jt, jf;
	uint32_t k;
} ConfineInsn;

#define CONFINE_RET_KILL	0x80000000u	/* the whole process */
#define CONFINE_RET_TRAP	0x00030000u
#define CONFINE_RET_ERRNO	0x00050000u	/* with the errno in the low bits */
#define CONFINE_RET_ALLOW	0x7fff0000u

int confine_filter(ConfineInsn *out, int max, const ConfineCall *calls, int n, uint32_t arch, int arg0, uint32_t refuse);

#endif
