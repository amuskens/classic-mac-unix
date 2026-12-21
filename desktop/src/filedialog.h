/*
 * filedialog.h - the desktop's own Open and Save dialogs for Mac
 * applications (docs/native-file-dialogs.md).
 *
 * macbox sends DESK_FILE_ASK when a Mac application calls Standard File;
 * the server checks who asked and which folder that Mac shares, then calls
 * fdlg_open. The dialog answers through plat_file_answer exactly once,
 * unless fdlg_cancel or fdlg_owner_gone closes it first.
 */
#ifndef DESK_FILEDIALOG_H
#define DESK_FILEDIALOG_H

#include "wm.h"

#define FDLG_MAX 4		/* dialogs open at once (one per Mac) */

/* Open a dialog over OWNER (the Mac's window) for the client COOKIE.
 * ROOT is the Mac's shared folder (absolute). 0, or an errno value:
 * EBUSY (this Mac has one open, or too many), EINVAL (malformed request),
 * ENOENT (the shared folder cannot be read as the session's user). */
int fdlg_open(const struct desk_file_ask *ask, const char *root, Win *owner, void *cookie);
/* Events for a WK_FILE window (from plat_event). */
void fdlg_event(Win *w, struct desk_event *e);
/* macbox gave up on request ID: close its dialog without an answer. */
void fdlg_cancel(void *cookie, uint32_t id);
/* The client went away, or one of its windows closed: close its dialogs. */
void fdlg_owner_gone(void *cookie, Win *owner);
/* The dialog shown over the Mac window OWNER, or NULL. While there is one,
 * the server sends the Mac no mouse or keyboard input. */
Win *fdlg_for_owner(const Win *owner);

/* Is NAME usable as a file name on the Mac's ExtFS volume? 1..31 bytes,
 * no ':' or '/', no control characters, not starting with '.'. */
int fdlg_mac_name_ok(const char *name);
/* Is REL a safe relative path: empty, or at most 32 names joined by
 * single '/', none empty, "." or ".."? */
int fdlg_rel_ok(const char *rel);

/* What the dialog over OWNER lists, in order (tests and logs): up to MAX
 * names, and whether each can be chosen. Returns the count, -1 if none. */
int fdlg_entries(const Win *owner, const char **names, int *usable, int max);

/* Provided by the platform (server.c, or a test). */
void plat_file_answer(void *cookie, uint32_t id, int status, int replacing, uint32_t type, const char *rel);
/* In the child that reads a folder: become the session's user. 0 on
 * success; the child exits without reading anything otherwise. */
int plat_file_user(void);

#endif
