/*
 * web_confine.h - Expedition shuts itself in (web_confine.c,
 * docs/expedition.md "Confinement").
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef DESK_WEB_CONFINE_H
#define DESK_WEB_CONFINE_H

#include <stddef.h>

enum {
	WEB_UNCONFINED,		/* asked for with EXPEDITION_NOSANDBOX=1, or not Linux */
	WEB_CONFINED,
	WEB_CONFINE_FAILED	/* it could not be done: nothing is fetched from the network */
};

/* First thing, before the desktop is reached: decides which of the three
 * it will be and starts the process that starts the network helper, which
 * must not inherit a window or a connection. helper and jar are
 * web_fetch_helper() and web_fetch_jar(). */
int web_confine_start(const char *helper, const char *jar);
/* Once the window is made and the bookmarks are read, before any page is:
 * shuts this process in. file is the path of a file named on the command
 * line, or NULL: its folder may be read. Returns the state. */
int web_confine(const char *file);
int web_confine_state(void);
/* What the user is told when Expedition is not confined, for the home
 * page; NULL when it is. */
const char *web_confine_notice(void);

/* Start the helper for one address through the starter: out becomes its
 * standard output and in, if not -1, its standard input (-p). The helper
 * of the fetch before is ended. 0 or -1. */
int web_launch(const char *url, const char *accept, int in, int out);
/* Wait for that helper, ending it first if kill_it. Its wait status, or
 * -1. */
int web_launch_reap(int kill_it);

/* deskweb --confine-test [landlock|seccomp] */
int web_confine_test(int argc, char **argv);

/* From web_fetch.c: paths found and folders made before anything is
 * confined. NULL if there is none. */
void web_fetch_init(void);
const char *web_fetch_helper(void);
const char *web_fetch_jar(void);
/* The path in a file: address. 0, or -1 if it is not a valid one. */
int web_file_path(const char *url, char *path, size_t size);

#endif
