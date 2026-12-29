#ifndef DESK_FINDER_H
#define DESK_FINDER_H
/* Commands are sent to the focused Finder window. All filesystem work
 * belongs to the session user, never to the privileged desktop server. */
enum {
	F_NEW = 400,
	F_OPEN,
	F_PARENT,
	F_INFO,
	F_MEMORY,
	F_RENAME,
	F_DUP,
	F_ALIAS,
	F_PUTBACK,
	F_FIND,
	F_TRASH,
	F_COPY,
	F_PASTE,
	F_ALL,
	F_ICONS,
	F_SMALL,
	F_NAME,
	F_SIZE,
	F_KIND,
	F_DATE,
	F_LABEL,
	F_UNIX,
	F_CLEAN,
	F_EMPTY,
	F_REFRESH,
	F_HD,
	F_APPS,
	F_HOME,
	F_DESKTOP,
	F_DOCS,
	F_DOWNLOADS,
	F_SHARE,
	F_CLASSIC,
	F_NETWORK,
	F_CONNECT,
	F_GO,
	F_SEARCH,
	F_PATH,
	F_TERM,
	F_BAR,
	F_OPTIONS,
	F_PATTERNS,
	F_ACCESS,
	F_CUT,
	F_SHARING,
	F_PASTE_INTO,
	F_PIN,
	F_LABEL0,
	F_LABEL7 = F_LABEL0 + 7,
	/* Additional native Edit commands. Keep existing wire codes stable. */
	F_UNDO,
	F_CLEAR,
	F_BOOT,
	F_BOOT_SPACE,
	/* Modern Finder commands (docs/finder-spec.md section 3). */
	F_NEW_WINDOW,
	F_NEW_WITH,	/* New Folder with Selection */
	F_LOOK,		/* Quick Look */
	F_BACK,
	F_FORWARD,
	F_COLUMNS,
	F_EJECT,
	F_ORIGINAL,	/* Show Original */
	F_STATUS,	/* status bar */
	F_TOOLBAR,
	F_SIDEBAR,
	F_PREFS,
	F_HELP,		/* keyboard shortcuts */
	F_MOVE_HERE,	/* paste copied items as a move */
	F_RECENTS,
	F_EMPTY_NOW,	/* Empty Trash without asking */
	F_OPEN_RECENT,	/* from the Apple menu: value names the item (deskproto.h) */
	F_OPEN_BLUEBOX,	/* open a Mac application in the Bluebox, this time only */
	F_OPEN_PRIVATE	/* ... in a MacBox of its own, this time only */
};
/* The client describes the selection, the server owns all menu labels and commands. */
enum {
	FC_ITEM = 1, FC_SINGLE = 2, FC_FOLDER = 4, FC_FILES = 8, FC_EDIT = 16,
	FC_PASTE = 32, FC_TRASH = 64, FC_APP = 128, FC_NOW = 256, FC_VIEW = 512,
	FC_BOOT = 1024,
	FC_ROUTE = 4096,	/* a Mac application that can run in the Bluebox or its own MacBox */
	FC_MARQUEE = 2048 /* the press started a selection rectangle: forward plain moves */
};
#define FIND_PATH 1024
#define FIND_STAGE_MIB 64
#define FIND_STAGE_ENTRIES 2048
#define FIND_STAGE_DEPTH 16
int find_join(char *out, const char *dir, const char *leaf);
int find_transfer(const char *src, const char *dst, int copy);
int find_stage(const char *app, const char *dst, int with_folder);
int find_trash(const char *src, const char *trash);
int find_recover(const char *src, const char *trash, const char *target);
int find_restore(const char *src, const char *trash);
int find_empty(const char *trash);
int find_name_ok(const char *name);
/* Path of the last item find_trash moved, for Undo. */
extern char find_trashed[FIND_PATH];
/* Called after every block a copy writes. Nonzero cancels (ECANCELED). */
extern int (*find_progress)(long long bytes);
/* find_stage: the bytes it expects to copy, when find_progress is set */
extern unsigned long long find_stage_bytes;

/* finder_ops.c */
int find_name_cmp(const char *a, const char *b);
int find_free_name(const char *dir, const char *leaf, const char *suffix, char *out);
int find_type_select(const char *const *names, int n, const char *prefix);
int find_next_name(const char *const *names, int n, int current, int step);
#define FIND_HISTORY 16
typedef struct {
	char *back[FIND_HISTORY], *fwd[FIND_HISTORY];
	int nback, nfwd;
} FindHistory;
void find_history_clear(FindHistory *h);
int find_history_visit(FindHistory *h, const char *current);
int find_history_step(FindHistory *h, int dir, const char *current, char *out);
enum { FIND_UNDO_MOVE, FIND_UNDO_CREATE, FIND_UNDO_TRASH };
typedef struct {
	int kind;
	char *from, *to;
} FindStep;
#define FIND_UNDO_STEPS 256
void find_undo_begin(const char *label);
void find_undo_add(int kind, const char *from, const char *to);
void find_undo_end(void);
void find_undo_clear(void);
const char *find_undo_label(void);
int find_undo_count(void);
int find_undo_run(const char *trash);
#endif
