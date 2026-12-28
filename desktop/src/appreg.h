/* The registry of native applications (docs/sdk.md, "Installing an
 * application"). Each application is a small text file in APPREG_DIR,
 * named as the Apple menu and Finder show it:
 *
 *	# Hello, from the SDK's example
 *	exec /usr/bin/hello
 *	open TEXT .txt .md
 *	menu no
 *
 * exec is the program, an absolute path, started with no arguments from
 * the Apple menu, the Dock or Finder, or with one document's path when a
 * document opens with it. open lists the documents it takes: four-
 * character Mac file types and ".extension"s. "menu no" leaves it out of
 * the Apple menu. Other keys are ignored, so later keys do not break an
 * older desktop.
 *
 * A descriptor names a program to run, so the registry trusts only root:
 * the folder, each descriptor and the program must be root's and not
 * writable by group or others. The icon is the descriptor's resource fork,
 * .rsrc/NAME beside it, as for a MacBox profile (ICN# 128 and its colour
 * variants). */
#ifndef APPREG_H
#define APPREG_H
#include <sys/types.h>

#define APPREG_DIR "/usr/share/desk/apps"
enum { APPREG_NAME = 32, APPREG_EXEC = 256, APPREG_OPENS = 8, APPREG_TOKEN = 36, APPREG_MAX = 16 };

typedef struct {
	char name[APPREG_NAME];
	char exec[APPREG_EXEC];
	char open[APPREG_OPENS][APPREG_TOKEN];	/* "TEXT" or ".txt" */
	int nopen;
	int menu;	/* listed in the Apple menu */
} AppEntry;

/* The folder and the owner it must have. Tests point them at a temporary
 * folder of their own. */
extern const char *appreg_dir;
extern uid_t appreg_owner;

/* A name the registry accepts: 1 to 31 printable ASCII characters, not
 * starting with ".", "-" or a space, not ending with a space, no "/". */
int appreg_name_ok(const char *name);

/* Read and check one application. 0, or -1 with errno: ENOENT, EPERM (an
 * owner or a mode the registry does not trust), EINVAL (malformed). */
int appreg_get(const char *name, AppEntry *out);

/* The usable applications' names in name order, case ignored; at most max.
 * menu_only: only those listed in the Apple menu. */
int appreg_list(char names[][APPREG_NAME], int max, int menu_only);

/* Whether the application takes a document with this name and four-
 * character Mac type (all zeros, "????" or spaces for none). An extension
 * matches case ignored; TEXT also takes .txt and .text, as Finder groups
 * them. */
int appreg_opens(const AppEntry *a, const char *name, const char type[4]);
#endif
