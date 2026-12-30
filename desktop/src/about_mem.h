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

/* Whether the command line (as above) is macbox's: argv[0] ends in
 * "/macbox" or is "macbox". */
int about_is_macbox(const char *cmdline, size_t len);

/* The gray line under a Mac's row ("" for other programs). */
void about_mac_note(const AboutRow *r, char *out, size_t len);

/* Draws the rows from Y (the first baseline) down, in a window W wide,
 * while the baseline stays above BOTTOM; bars against TOTAL_KB (MemTotal).
 * Returns the next free baseline. */
int about_rows_draw(Surface *s, const AboutRow *rows, int n, long total_kb, int y, int w, int bottom);

#endif
