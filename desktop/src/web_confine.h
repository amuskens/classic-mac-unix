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

/* Where Expedition saves, in the home folder: a folder of its own, the
 * only one of the user's it can read and write (besides its bookmarks). */
#define WEB_SAVE_DIR "Downloads/Expedition"

/* Before all else: standard input is closed off, and standard output and
 * error too if they are a terminal or can be read (EXPEDITION_DEBUG=1
 * keeps those two). Every other descriptor the program that started this
 * one left open is closed (web_confine_inherited). */
void web_confine_descriptors(void);
/* Closes every descriptor above standard error. */
void web_confine_inherited(void);
/* First thing, before the desktop is reached: decides which of the three
 * it will be and starts the process that starts the network helper, which
 * must not inherit a window or a connection. helper and jar are
 * web_fetch_helper() and web_fetch_jar(). */
int web_confine_start(const char *helper, const char *jar);
/* Once the window is made, before any page, file or bookmark is read:
 * shuts this process in. file is what was named on the command line, or
 * NULL (see web_confine_file_scope). memory is the page budget, from which
 * the limit on its address space is taken. Returns the state. If the state
 * is already WEB_CONFINE_FAILED, the layers the kernel does have are
 * applied all the same. */
int web_confine(const char *file, long memory);
/* What of a file named on the command line may be read for this run:
 * nothing (not a file, or a hidden one: any part of its real path begins
 * with a dot), the file alone, or the file and its folder with all that
 * is in and below it.
 * real, of PATH_MAX bytes, gets its path with every link resolved. */
enum { WEB_FILE_NONE, WEB_FILE_ALONE, WEB_FILE_FOLDER };
int web_confine_file_scope(const char *file, char *real);
int web_confine_state(void);
/* What the user is told when Expedition is not confined, for the home
 * page; NULL when it is. */
const char *web_confine_notice(void);

/* The starter runs at most two helpers: one for a page or its pictures
 * and style sheets, and one for a download, which goes on while pages
 * are read. */
enum { WEB_SLOT_PAGE, WEB_SLOT_DOWNLOAD, WEB_SLOTS };
/* Start the helper for one address through the starter, in slot: out
 * becomes its standard output and in, if not -1, its standard input, with
 * a name and a password first if auth (-u) and a form's body if post (-p).
 * cookies is one of WEB_NO_COOKIES, WEB_COOKIES and WEB_COOKIES_HOST
 * (web.h): the starter turns it into the helper's -j and -s itself, with
 * the jar it was given at the start. The helper that was in that slot
 * before is ended. 0 or -1. */
int web_launch(int slot, const char *url, const char *accept, int cookies, int post, int auth, int in, int out);
/* Wait for the helper in slot, ending it first if kill_it. Its wait
 * status, or -1. */
int web_launch_reap(int slot, int kill_it);
/* The page's helper becomes the download's: a page turned out to be a
 * file to keep. One already in the download slot is ended. 0 or -1. */
int web_launch_keep(void);

/* deskweb --confine-test [landlock|seccomp|desk] */
int web_confine_test(int argc, char **argv);

/* From web_fetch.c: paths found and folders made before anything is
 * confined. NULL if there is none. */
void web_fetch_init(void);
const char *web_fetch_helper(void);
const char *web_fetch_jar(void);
/* The path in a file: address. 0, or -1 if it is not a valid one. */
int web_file_path(const char *url, char *path, size_t size);

#endif
