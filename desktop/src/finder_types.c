#define _GNU_SOURCE
#include "finder_types.h"
#include "route.h"
#include "appreg.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static void hex_byte(char *dst, unsigned char c)
{
	static const char digits[] = "0123456789abcdef";
	dst[0] = digits[c >> 4];
	dst[1] = digits[c & 15];
}

/* A web page by its name: Expedition opens it (docs/expedition.md). */
static int html_name(const char *ext)
{
	return ext && (!strcasecmp(ext, ".html") || !strcasecmp(ext, ".htm"));
}

int find_type(FindType *out, const char *name, const char type[4])
{
	const char *ext = strrchr(name, '.');
	*out = (FindType){0};
	if (!type[0] || !memcmp(type, "????", 4) || !memcmp(type, "    ", 4)) {
		if (!ext || ext == name || !ext[1] || strlen(ext+1) > 31) return 0;
		if (!strcasecmp(ext+1, "mov") || !strcasecmp(ext+1, "qt")) type = "MooV";
		else if (!strcasecmp(ext+1, "txt") || !strcasecmp(ext+1, "text")) type = "TEXT";
		else {
			strcpy(out->key, "ext-");
			out->label[0] = '.';
			for (int k = 0; ext[k+1]; k++) {
				unsigned char c = ext[k+1];
				if (c < 32 || c == 127 || c == '/') return 0;
				if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
				out->label[k+1] = c;
				hex_byte(out->key+4+2*k, c);
			}
			if (html_name(ext)) out->kind = FIND_HTML;
			return 1;
		}
	}
	strcpy(out->key, "type-");
	for (int k = 0; k < 4; k++) {
		unsigned char c = type[k];
		hex_byte(out->key+5+2*k, c);
		out->label[k] = c >= 32 && c < 127 ? c : '?';
	}
	if (!memcmp(type, "MooV", 4)) {
		out->kind = FIND_MOVIE;
		strcpy(out->label, "QuickTime");
	} else if (!memcmp(type, "TEXT", 4)) {
		/* A Mac's TEXT file stays text whatever its name: a page saved on
		 * the Mac is MacRoman with CR line ends, which Expedition does
		 * not read, and its Open with choice is the one for all TEXT
		 * files. Only an untyped .html or .htm is a web page. */
		out->kind = FIND_TEXT;
	}
	return 1;
}

/* Rank official application names above a renamed TVOD application.
 * A document creator alone never identifies the file as a movie. */
int find_movie_player(const char *name, const char creator[4])
{
	if (!strcasecmp(name, "MoviePlayer") || !strcasecmp(name, "Movie Player")) return 3;
	if (!strcasecmp(name, "QuickTime Player") || !strcasecmp(name, "QuickTimePlayer") ||
	    !strcasecmp(name, "QuickTime™ Player")) return 2;
	return !memcmp(creator, "TVOD", 4);
}

const char *const find_builtin_handlers[FIND_BUILTIN_HANDLERS][2] = {
	{"viewer", "Text Viewer"},
	{"preview", "Preview"},
	{"web", "Expedition"},
};

static int valid(const char *handler)
{
	for (int k = 0; k < FIND_BUILTIN_HANDLERS; k++)
		if (!strcmp(handler, find_builtin_handlers[k][0])) return 1;
	return (!strncmp(handler, "profile/", 8) && route_app_ok(handler+8)) ||
	       (!strncmp(handler, "native/", 7) && appreg_name_ok(handler+7)) ||
	       (!strncmp(handler, "app/", 4) && handler[4] != '.' && find_name_ok(handler+4));
}

static int settings_dir(const char *home, int create)
{
	char dir[FIND_PATH];
	if (find_join(dir, home, ".finder-open")) return -1;
	if (create && mkdir(dir, 0700) && errno != EEXIST) return -1;
	return open(dir, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

int find_handler_read(const char *home, const FindType *type, char handler[264])
{
	handler[0] = 0;
	int dir = settings_dir(home, 0);
	if (dir < 0) return errno == ENOENT ? 0 : -1;
	int fd = openat(dir, type->key, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	int saved = errno;
	close(dir);
	if (fd < 0) {
		errno = saved;
		return errno == ENOENT ? 0 : -1;
	}
	struct stat st;
	ssize_t n = !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size < 264 ? read(fd, handler, 264) : -1;
	close(fd);
	if (n > 1 && n == st.st_size && handler[n-1] == '\n' && !memchr(handler, 0, n)) {
		handler[n-1] = 0;
		if (valid(handler)) return 0;
	}
	handler[0] = 0;
	errno = EINVAL;
	return -1;
}

int find_handler_write(const char *home, const FindType *type, const char *handler)
{
	if (*handler && !valid(handler)) { errno = EINVAL; return -1; }
	int dir = settings_dir(home, *handler != 0);
	if (dir < 0) return !*handler && errno == ENOENT ? 0 : -1;
	int rc;
	if (!*handler) {
		rc = unlinkat(dir, type->key, 0);
		if (rc && errno == ENOENT) rc = 0;
	} else {
		char tmp[40];
		snprintf(tmp, sizeof tmp, ".tmp-%ld", (long)getpid());
		int fd = openat(dir, tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
		rc = -1;
		if (fd >= 0) {
			int n = dprintf(fd, "%s\n", handler);
			if (!close(fd) && n == (int)strlen(handler)+1)
				rc = renameat(dir, tmp, dir, type->key);
			if (rc) {
				int saved = errno;
				unlinkat(dir, tmp, 0);
				errno = saved;
			}
		}
	}
	int saved = errno;
	close(dir);
	errno = saved;
	return rc;
}

int find_app_alias(const char *apps, const char *path)
{
	const char *leaf = strrchr(path, '/');
	if (!leaf || !find_name_ok(++leaf)) { errno = EINVAL; return -1; }
	int dir = open(apps, O_DIRECTORY | O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (dir < 0) return -1;
	int rc = -1;
	for (int k = 1; k < 100; k++) {
		char name[256], target[FIND_PATH];
		if (k == 1) strcpy(name, leaf);
		else snprintf(name, sizeof name, "%.246s (%d)", leaf, k);
		if (!symlinkat(path, dir, name)) { rc = 0; break; }
		if (errno != EEXIST) break;
		ssize_t n = readlinkat(dir, name, target, sizeof target);
		if (n == (ssize_t)strlen(path) && !memcmp(target, path, n)) { rc = 0; break; }
		errno = EEXIST;
	}
	int saved = errno;
	close(dir);
	errno = saved;
	return rc;
}
