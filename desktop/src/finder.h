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
	F_BOOT_SPACE
};
/* The client describes the selection, the server owns all menu labels and commands. */
enum {
	FC_ITEM = 1, FC_SINGLE = 2, FC_FOLDER = 4, FC_FILES = 8, FC_EDIT = 16,
	FC_PASTE = 32, FC_TRASH = 64, FC_APP = 128, FC_NOW = 256, FC_VIEW = 512,
	FC_BOOT = 1024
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
#endif
