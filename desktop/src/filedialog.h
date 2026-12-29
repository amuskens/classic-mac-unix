/*
 * filedialog.h - the desktop's own Open and Save dialogs for Mac
 * applications (docs/native-file-dialogs.md).
 *
 * macbox sends DESK_FILE_ASK when a Mac application calls Standard File;
 * the server checks who asked and which folder that Mac shares, then calls
 * fdlg_open. The dialog answers through plat_file_answer exactly once,
 * unless fdlg_cancel or fdlg_owner_gone closes it first. It remembers each
 * application's last choice (plat_file_history) and starts the next dialog
 * there.
 */
#ifndef DESK_FILEDIALOG_H
#define DESK_FILEDIALOG_H

#include "wm.h"

#define FDLG_MAX 4		/* dialogs open at once (one per Mac) */
#define FDLG_PLACES 8
/* The question that grants a place takes no answer until it has been on
 * the screen for FDLG_ARM_MS: what the user typed or clicked for the Mac
 * just before it came is not an answer. Counted to the event's time_ms,
 * from plat_now_ms() when the question was put up or, if that is later,
 * from when its window last came to be in front and painted
 * (wm_shown_since): the time starts again when the question was hidden. */
#define FDLG_ARM_MS 1000

/* The words of that question for ROOM pixels of bold text, in FIRST and
 * SECOND: "Allow WHO to use "PLACE"?" on one line if it fits (1 is
 * returned, SECOND is empty), else the place on a line of its own (2).
 * Nothing is left to be cut off at the edge, where the user could not
 * tell what is missing: a WHO too long for its line is left out ("this
 * Mac"), and a place's name too long for its line ends in three dots,
 * before the closing mark and the question mark. */
#define FDLG_QUESTION 120
int fdlg_question(const char *who, const char *place, int room, char first[FDLG_QUESTION], char second[FDLG_QUESTION]);

/* A place beyond the shared folder that the dialog offers (grants.c): the
 * user's home folders, another volume. The Mac sees a granted place as
 * Volumes/NAME in its shared folder. */
typedef struct {
	char name[32];		/* a Mac name: the user sees it, and it is the folder under Volumes */
	char path[256];		/* where it is on Linux (absolute) */
	unsigned char home;	/* the home: only its folders are given, not what lies loose in it */
	unsigned char readonly;
	unsigned char granted;	/* this Mac has it already */
} FilePlace;

/* Open a dialog over OWNER (the Mac's window) for the client COOKIE.
 * ROOT is the Mac's shared folder (absolute). PLACES are the NPLACES other
 * places the user may choose in, and WHO names the Mac in the question
 * that grants one ("Photoshop", "Bluebox"; grants_who; fdlg_question says
 * when it is left out). 0, or an errno value:
 * EBUSY (this Mac has one open, or too many), EINVAL (malformed request),
 * ENOENT (the shared folder cannot be read as the session's user). */
int fdlg_open(const struct desk_file_ask *ask, const char *root, Win *owner, void *cookie,
	      const FilePlace *places, int nplaces, const char *who);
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

/* An application's customised dialog (deskproto.h): before fdlg_open for
 * the same cookie and request, where the items are and what the
 * application added; for an open dialog, the added items' new state. */
void fdlg_layout(void *cookie, const struct desk_file_layout *l);

/* Provided by the platform (server.c, or a test). */
/* The user used item NUMBER of the application's own (VALUE: the menu item
 * chosen, from 1). NAME is the name typed so far (Save). SFL_LIST: the file
 * NAME is selected now (Open; its path in the Mac's shared folder, or "").
 * Its dialog hook may set the application's items by the file. */
void plat_file_hit(void *cookie, uint32_t id, int number, int value, const char *name);
void plat_file_answer(void *cookie, uint32_t id, int status, int replacing, uint32_t type, const char *rel);
/* The user chose a file in the place NAME (and, the first time, said the
 * Mac may have it): record the grant and mount the place, or what is new
 * in it, in the Mac of COOKIE. 0, or -1: the dialog then does not answer. */
int plat_file_grant(void *cookie, const char *name);
/* The user said no when the Mac of COOKIE looked into the place NAME by
 * itself (DESK_FILE_PLACE): the platform does not let that Mac ask about
 * it again while it is connected. Not called when the question went away
 * unanswered. */
void plat_file_deny(void *cookie, const char *name);
/* The history of choices, a small text file in the session user's home.
 * WRITE 0: read it into TEXT (SIZE bytes, at most 4096); the count, or -1
 * if there is none. WRITE 1: replace it with the SIZE bytes of TEXT; 0 or
 * -1. The platform does this with the user's credentials, not root's. */
int plat_file_history(char *text, int size, int write);
/* Read the history again at the next dialog (another user's session, tests). */
void fdlg_history_forget(void);
/* In the child that reads a folder: become the session's user. 0 on
 * success; the child exits without reading anything otherwise. */
int plat_file_user(void);

#endif
