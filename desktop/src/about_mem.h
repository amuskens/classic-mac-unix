/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef ABOUT_MEM_H
#define ABOUT_MEM_H
#include <stddef.h>
#include <sys/types.h>
#include "gfx.h"
/* The memory rows of About This Computer (server.c, about_draw): one row
 * per program, as "About This Macintosh" lists applications, with the
 * Bluebox and the app Macs marked as Macs. Free of system calls, for the
 * host test (test_render.c, test_about_memory).
 *
 * What a Mac's row counts (docs/desktop.md, "About This Computer"): the
 * resident set of the macbox process that runs it (VmRSS), the memory it
 * takes from Linux now. That is the Mac's RAM as far as Mac OS has
 * touched it, the ROM pages, macbox's own code and data, and the window's
 * pixels (which desk maps too, so they are in the Desktop row as well).
 * It is not the Mac's RAM size: a 4 MB Mac that has only touched 3 MB
 * holds 3 MB, and pages the kernel swapped out hold none. The RAM size
 * (macbox's --ramsize) and the swapped-out part (VmSwap) go on a second,
 * gray line, so neither is hidden in the bar. */

enum { ABOUT_NOT_MAC, ABOUT_BLUEBOX, ABOUT_APP_MAC };

typedef struct {
	char name[32];
	long kb;	/* resident (VmRSS), -1 unknown */
	long swap_kb;	/* swapped out (VmSwap), -1 unknown */
	int mac;	/* ABOUT_NOT_MAC, ABOUT_BLUEBOX or ABOUT_APP_MAC */
	int mac_mb;	/* the Mac's RAM in MB, 0 unknown */
	int starting;	/* the Bluebox runs but has not connected yet */
} AboutRow;

/* The value of KEY ("VmRSS") in the text of /proc/PID/status, in K;
 * -1 when it is missing. */
long about_status_kb(const char *status, const char *key);

/* The value of the last "OPT VALUE" or "OPT=VALUE" in a command line
 * (/proc/PID/cmdline: LEN bytes of NUL-separated arguments), NULL when
 * there is none or the line is cut off inside it. */
const char *about_cmdline_value(const char *cmdline, size_t len, const char *opt);

/* The Mac's RAM in MB from macbox's command line, as macbox reads
 * --ramsize (over 1000 is bytes). 0 when it has none. */
int about_ramsize_mb(const char *cmdline, size_t len);

/* Without --ramsize macbox takes "ramsize" from its --config file
 * (macbox-start passes none when the prefs' size fits): the MB in the
 * text of that file, macbox's default 8 MB when it has none. */
int about_prefs_ramsize_mb(const char *prefs);

/* Whether desk (root) reads the --config file named on a Mac's command
 * line: only one under /etc/macbox/ (root's), without "/." or "//". The
 * Mac's process can rewrite its own arguments. */
int about_config_ok(const char *path);

/* The parent pid in the text of /proc/PID/stat, 0 when it cannot be read. */
pid_t about_stat_ppid(const char *stat);

/* Whether the command line (as above) is NAME's: argv[0] ends in
 * "/NAME" or is "NAME". */
int about_cmdline_is(const char *cmdline, size_t len, const char *name);

/* Whether the command line is macbox's: about_cmdline_is(.., "macbox"). */
int about_is_macbox(const char *cmdline, size_t len);

/* Reads /proc/PID/WHAT into BUF (NUL-terminated, at most LEN - 1 bytes);
 * the length read, -1 on failure (server.c's read_proc; the host test
 * passes a fake /proc). */
typedef int (*about_read_fn)(pid_t pid, const char *what, char *buf, size_t len);

/* The Bluebox's processes from OUTER, the pid in macbox-supervise's
 * /run/macbox/macbox.pid (sandbox_macbox.cpp):
 *  - with namespaces, OUTER renames itself "macbox-ns" as soon as they
 *    are set up, its child is "macbox-init" (PID 1 inside), and the Mac
 *    is that one's child, which keeps macbox's own command line;
 *  - without, OUTER is the Mac itself ("macbox").
 * The Mac's other children ("macbox-pty", the Terminal's shells) are not
 * the Mac. Children are looked for in the next ABOUT_CHILD_PIDS pids, as
 * they are forked right after their parent.
 * Returns 0 when OUTER is not a macbox (no Bluebox runs, or the pid is
 * stale), else 1, with *MAC the Mac's pid or 0 when it is not found yet.
 * A *MAC that is still the Mac under OUTER is checked and kept, so a
 * found Mac costs a few reads per refresh. */
#define ABOUT_CHILD_PIDS 32
int about_bluebox_mac(pid_t outer, about_read_fn rd, pid_t *mac);

/* The gray line under a Mac's row ("" for other programs). */
void about_mac_note(const AboutRow *r, char *out, size_t len);

/* Everything a row shows (its name, its figure and the gray note; the
 * bar follows the figure), so about_draw redraws a row when any of it
 * changes: VmRSS, VmSwap, the RAM size or "Starting". */
void about_row_key(const AboutRow *r, char *out, size_t len);

/* The next row's baseline after a row at Y: Y + 16, or Y + 29 when it
 * has a note and the note's baseline (Y + 13) stays above BOTTOM. */
int about_row_next(const AboutRow *r, int y, int bottom);

/* Draws one row at baseline Y, its note under it while that stays above
 * BOTTOM; returns about_row_next. Does not clear behind it. */
int about_row_draw(Surface *s, const AboutRow *r, long total_kb, int y, int w, int bottom);

/* Draws the rows from Y (the first baseline) down, in a window W wide,
 * while the baseline stays above BOTTOM; bars against TOTAL_KB (MemTotal).
 * Returns the next free baseline. */
int about_rows_draw(Surface *s, const AboutRow *rows, int n, long total_kb, int y, int w, int bottom);

#endif
