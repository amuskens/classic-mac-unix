/* SPDX-License-Identifier: GPL-2.0-or-later */
/* About This Computer's memory rows (about_mem.h). */
#include "about_mem.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

long about_status_kb(const char *status, const char *key)
{
	size_t n = strlen(key);
	for (const char *p = status; p && *p; ) {
		if (!strncmp(p, key, n) && p[n] == ':')
			return strtol(p + n + 1, NULL, 10);
		p = strchr(p, '\n');
		if (p)
			p++;
	}
	return -1;
}

static int mb_of(const char *v)
{
	char *end;
	long x = strtol(v, &end, 10);
	if (end == v || *end || x <= 0)
		return 0;
	if (x > 1000)
		x /= 1024 * 1024;
	return x > 0 && x <= 1024 ? (int)x : 0;
}

const char *about_cmdline_value(const char *cmdline, size_t len, const char *opt)
{
	const char *val = NULL, *end = cmdline + len, *p = cmdline;
	size_t ol = strlen(opt);
	while (p < end) {
		const char *arg = p;
		size_t l = strnlen(arg, end - arg);
		p = arg + l + 1;
		if (p > end)
			break;	/* not NUL-terminated: the last argument is cut */
		if (!strcmp(arg, opt) && p < end && strnlen(p, end - p) < (size_t)(end - p))
			val = p;
		else if (!strncmp(arg, opt, ol) && arg[ol] == '=')
			val = arg + ol + 1;
	}
	return val;
}

int about_ramsize_mb(const char *cmdline, size_t len)
{
	const char *v = about_cmdline_value(cmdline, len, "--ramsize");
	return v ? mb_of(v) : 0;
}

int about_prefs_ramsize_mb(const char *prefs)
{
	for (const char *p = prefs; p && *p; ) {
		if (!strncmp(p, "ramsize", 7) && (p[7] == ' ' || p[7] == '\t')) {
			char v[24];
			size_t k = 0;
			p += 7;
			while (*p == ' ' || *p == '\t')
				p++;
			while (k < sizeof v - 1 && p[k] >= '0' && p[k] <= '9') {
				v[k] = p[k];
				k++;
			}
			v[k] = 0;
			return mb_of(v);
		}
		p = strchr(p, '\n');
		if (p)
			p++;
	}
	return 8;	/* macbox's default (prefs_items.cpp) */
}

int about_config_ok(const char *path)
{
	return !strncmp(path, "/etc/macbox/", 12) && !strstr(path, "/.") && !strstr(path, "//") &&
	       strlen(path) < 256;
}

pid_t about_stat_ppid(const char *stat)
{
	/* "pid (comm) state ppid ...": comm may hold spaces and ')' */
	const char *p = strrchr(stat, ')');
	if (!p || p[1] != ' ' || !p[2] || p[3] != ' ')
		return 0;
	long ppid = strtol(p + 4, NULL, 10);
	return ppid > 0 ? (pid_t)ppid : 0;
}

int about_cmdline_is(const char *cmdline, size_t len, const char *name)
{
	size_t l = strnlen(cmdline, len);
	if (l == len)
		return 0;
	const char *base = strrchr(cmdline, '/');
	return !strcmp(base ? base + 1 : cmdline, name);
}

int about_is_macbox(const char *cmdline, size_t len)
{
	return about_cmdline_is(cmdline, len, "macbox");
}

/* whether PID's command line is NAME's and, when PARENT is set, PID is
 * its child */
static int proc_is(about_read_fn rd, pid_t pid, pid_t parent, const char *name)
{
	char buf[512];
	int len;
	if (pid <= 1)
		return 0;
	if (parent && (rd(pid, "stat", buf, sizeof buf) <= 0 || about_stat_ppid(buf) != parent))
		return 0;
	return (len = rd(pid, "cmdline", buf, sizeof buf)) > 0 && about_cmdline_is(buf, len, name);
}

static pid_t child_named(about_read_fn rd, pid_t parent, const char *name)
{
	for (pid_t p = parent + 1; p > parent && p <= parent + ABOUT_CHILD_PIDS; p++)
		if (proc_is(rd, p, parent, name))
			return p;
	return 0;
}

int about_bluebox_mac(pid_t outer, about_read_fn rd, pid_t *mac)
{
	char buf[512];
	int len;
	if (outer <= 1 || (len = rd(outer, "cmdline", buf, sizeof buf)) <= 0)
		return *mac = 0, 0;
	if (about_is_macbox(buf, len))
		return *mac = outer, 1;	/* no namespaces: the Mac itself */
	if (!about_cmdline_is(buf, len, "macbox-ns"))
		return *mac = 0, 0;
	/* the kept Mac: still macbox, under a macbox-init under OUTER */
	if (*mac > 1 && rd(*mac, "stat", buf, sizeof buf) > 0) {
		pid_t init = about_stat_ppid(buf);
		if (proc_is(rd, *mac, 0, "macbox") && proc_is(rd, init, outer, "macbox-init"))
			return 1;
	}
	pid_t init = child_named(rd, outer, "macbox-init");
	*mac = init ? child_named(rd, init, "macbox") : 0;
	return 1;
}

void about_mac_note(const AboutRow *r, char *out, size_t len)
{
	char ram[24] = "", swap[40] = "";
	*out = 0;
	if (r->mac == ABOUT_NOT_MAC)
		return;
	if (r->mac_mb > 0)
		snprintf(ram, sizeof ram, " with %d MB RAM", r->mac_mb);
	if (r->swap_kb > 0)
		snprintf(swap, sizeof swap, ", %ld K swapped out", r->swap_kb);
	snprintf(out, len, "%s%s%s%s", r->starting ? "Starting: " : "",
		 r->mac == ABOUT_BLUEBOX ? "Mac OS" : "App Mac", ram, swap);
}

/* The figure right of a row's name: its K, or why there is none. */
static void about_row_amount(const AboutRow *r, char *out, size_t len)
{
	if (r->kb >= 0)
		snprintf(out, len, "%ld K", r->kb);
	else
		snprintf(out, len, "%s", r->starting ? "starting" : "?");
}

void about_row_key(const AboutRow *r, char *out, size_t len)
{
	char amount[24], note[96];
	about_row_amount(r, amount, sizeof amount);
	about_mac_note(r, note, sizeof note);
	snprintf(out, len, "%s|%s|%s", r->name, amount, note);
}

int about_row_next(const AboutRow *r, int y, int bottom)
{
	char note[96];
	about_mac_note(r, note, sizeof note);
	return *note && y + 13 < bottom ? y + 29 : y + 16;
}

int about_row_draw(Surface *s, const AboutRow *r, long total_kb, int y, int w, int bottom)
{
	char line[96];
	gfx_text(s, 12, y, r->name, C_BLACK, 0);
	about_row_amount(r, line, sizeof line);
	gfx_text(s, 150 - gfx_text_width(line, 0), y, line, r->kb >= 0 ? C_BLACK : C_GRAY5, 0);
	Rect bar = { 162, y - 9, w - 12, y + 1 };
	gfx_frame(s, bar, C_BLACK);
	int fill = total_kb > 0 && r->kb > 0 ? (int)((long long)(bar.x1 - bar.x0 - 2) * r->kb / total_kb) : 0;
	if (fill > bar.x1 - bar.x0 - 2) fill = bar.x1 - bar.x0 - 2;
	if (fill < 1 && r->kb > 0) fill = 1;
	gfx_fill(s, (Rect){ bar.x0 + 1, bar.y0 + 1, bar.x0 + 1 + fill, bar.y1 - 1 }, C_BAR);
	about_mac_note(r, line, sizeof line);
	int next = about_row_next(r, y, bottom);
	if (next > y + 16)
		gfx_text(s, 24, y + 13, line, C_GRAY5, 0);
	return next;
}

int about_rows_draw(Surface *s, const AboutRow *rows, int n, long total_kb, int y, int w, int bottom)
{
	for (int i = 0; i < n && y < bottom; i++)
		y = about_row_draw(s, &rows[i], total_kb, y, w, bottom);
	return y;
}
