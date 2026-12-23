/*
 * confine_test.h - what the two self-tests of Expedition's confinement
 * share (deskweb --confine-test in web_confine.c, expedition-fetch
 * --confine-test in tools/expedition/fetch.c): one line for each thing
 * tried, PASS or FAIL first, written with write() alone so that the test
 * itself asks for nothing a confined process may not do.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef DESK_CONFINE_TEST_H
#define DESK_CONFINE_TEST_H

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

static int test_bad;

static void say(const char *fmt, ...)
{
	char line[700];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(line, sizeof line - 1, fmt, ap);
	va_end(ap);
	if (n > (int)sizeof line - 2) n = sizeof line - 2;
	line[n++] = '\n';
	if (write(1, line, (size_t)n) < 0) test_bad++;
}

/* The call must have failed. */
static void refused(long result, const char *what)
{
	int err = errno;
	if (result < 0) say("PASS: %s is refused (%s)", what, strerror(err));
	else say("FAIL: %s is NOT refused", what), test_bad++;
}

static void allowed(long result, const char *what)
{
	int err = errno;
	if (result >= 0) say("PASS: %s works", what);
	else say("FAIL: %s does not work (%s)", what, strerror(err)), test_bad++;
}

static int put_file(const char *path, const char *text, int flags, int mode)
{
	int fd = open(path, O_WRONLY | flags, mode);
	if (fd < 0) return -1;
	ssize_t n = write(fd, text, strlen(text));
	return close(fd) || n != (ssize_t)strlen(text) ? -1 : 0;
}

/* How many bytes of it could be read, at most 16; -1 if none. */
static int get_file(const char *path)
{
	char buf[16];
	int fd = open(path, O_RDONLY);
	if (fd < 0) return -1;
	ssize_t n = read(fd, buf, sizeof buf);
	close(fd);
	return n < 0 ? -1 : (int)n;
}

static long now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000L + t.tv_nsec / 1000000;
}

#endif
