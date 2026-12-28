#ifndef FINDER_TYPES_H
#define FINDER_TYPES_H
#include "finder.h"

/* Stable per-user document keys. A handler names a Finder catalog entry,
 * never a command line or a filesystem path supplied by a document. */
typedef struct {
	char key[68], label[40];
	enum { FIND_OTHER, FIND_MOVIE, FIND_TEXT, FIND_HTML } kind;
} FindType;

/* Finder's own handlers, in the order Open with lists them after
 * Automatic: { stored id, menu label }. */
enum { FIND_BUILTIN_HANDLERS = 3 };
extern const char *const find_builtin_handlers[FIND_BUILTIN_HANDLERS][2];

int find_type(FindType *out, const char *name, const char type[4]);
int find_handler_read(const char *home, const FindType *type, char handler[264]);
int find_handler_write(const char *home, const FindType *type, const char *handler);
int find_movie_player(const char *name, const char creator[4]);
int find_app_alias(const char *apps, const char *path);
#endif
