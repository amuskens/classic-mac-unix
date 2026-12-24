/* The registry of native applications: see appreg.h. */
#define _GNU_SOURCE
#include "appreg.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

const char *appreg_dir = APPREG_DIR;
uid_t appreg_owner = 0;

int appreg_name_ok(const char *name)
{
	size_t n = strlen(name);
	if (!n || n >= APPREG_NAME || *name == '.' || *name == '-' || *name == ' ' || name[n-1] == ' ')
		return 0;
	for (size_t k = 0; k < n; k++)
		if (name[k] < 32 || name[k] > 126 || name[k] == '/') return 0;
	return 1;
}

static int trusted(const struct stat *st)
{
	return st->st_uid == appreg_owner && !(st->st_mode & (S_IWGRP | S_IWOTH));
}

/* "TEXT" (exactly four characters, no dot) or ".ext" (1 to 31 more,
 * printable, no "/"), as Finder groups documents (finder_types.c). */
static int token_ok(const char *t)
{
	size_t n = strlen(t);
	if (*t != '.') return n == 4;
	if (n < 2 || n > 32) return 0;
	for (size_t k = 1; k < n; k++)
		if (t[k] == '/' || t[k] == '.') return 0;
	return 1;
}

static int parse(FILE *f, AppEntry *a)
{
	char line[512];
	while (fgets(line, sizeof line, f)) {
		size_t n = strlen(line);
		if (n && line[n-1] != '\n' && !feof(f)) return -1;	/* longer than a line may be */
		line[strcspn(line, "\r\n")] = 0;
		for (char *c = line; *c; c++)
			if ((unsigned char)*c < 32 && *c != '\t') return -1;
		char *key = line + strspn(line, " \t");
		if (!*key || *key == '#') continue;
		char *rest = key + strcspn(key, " \t");
		if (*rest) *rest++ = 0;
		rest += strspn(rest, " \t");
		if (!strcmp(key, "exec")) {
			size_t len = strlen(rest);
			while (len && (rest[len-1] == ' ' || rest[len-1] == '\t')) rest[--len] = 0;
			if (*a->exec || rest[0] != '/' || len >= APPREG_EXEC || strpbrk(rest, " \t")) return -1;
			strcpy(a->exec, rest);
		} else if (!strcmp(key, "open")) {
			for (char *t = strtok(rest, " \t"); t; t = strtok(NULL, " \t")) {
				if (!token_ok(t)) return -1;
				if (a->nopen < APPREG_OPENS) strcpy(a->open[a->nopen++], t);
			}
		} else if (!strcmp(key, "menu")) {
			if (!strcmp(rest, "no")) a->menu = 0;
			else if (!strcmp(rest, "yes")) a->menu = 1;
			else return -1;
		}
	}
	return *a->exec ? 0 : -1;
}

int appreg_get(const char *name, AppEntry *out)
{
	AppEntry a = {.menu = 1};
	struct stat st;
	if (!appreg_name_ok(name)) { errno = EINVAL; return -1; }
	int dir = open(appreg_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dir < 0) return -1;
	if (fstat(dir, &st) || !trusted(&st)) {
		close(dir);
		errno = EPERM;
		return -1;
	}
	int fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	int err = errno;
	close(dir);
	if (fd < 0) {
		errno = err == ELOOP ? EPERM : err;
		return -1;
	}
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) || !trusted(&st) || st.st_size > 4096) {
		close(fd);
		errno = EPERM;
		return -1;
	}
	FILE *f = fdopen(fd, "r");
	if (!f) {
		close(fd);
		return -1;
	}
	int bad = parse(f, &a);
	fclose(f);
	if (bad) { errno = EINVAL; return -1; }
	/* The program, with any links followed: what would run. */
	if (stat(a.exec, &st)) return -1;
	if (!S_ISREG(st.st_mode) || !(st.st_mode & S_IXUSR) || !trusted(&st)) { errno = EPERM; return -1; }
	strcpy(a.name, name);
	*out = a;
	return 0;
}

static int by_name(const void *a, const void *b) { return strcasecmp(a, b); }

int appreg_list(char names[][APPREG_NAME], int max, int menu_only)
{
	DIR *d = opendir(appreg_dir);
	if (!d) return 0;
	int n = 0;
	struct dirent *e;
	while (n < max && (e = readdir(d))) {
		AppEntry a;
		if (!appreg_name_ok(e->d_name) || appreg_get(e->d_name, &a) || (menu_only && !a.menu)) continue;
		strcpy(names[n++], a.name);
	}
	closedir(d);
	qsort(names, n, APPREG_NAME, by_name);
	return n;
}

static int no_type(const char type[4])
{
	return !type[0] || !memcmp(type, "????", 4) || !memcmp(type, "    ", 4);
}

int appreg_opens(const AppEntry *a, const char *name, const char type[4])
{
	const char *ext = strrchr(name, '.');
	if (ext == name || (ext && !ext[1])) ext = NULL;
	for (int k = 0; k < a->nopen; k++) {
		const char *t = a->open[k];
		if (!no_type(type)) {
			/* A Mac type decides, whatever the name (finder_types.c). */
			if (*t != '.' && !memcmp(t, type, 4)) return 1;
		} else if (ext) {
			if (*t == '.' ? !strcasecmp(t, ext)
			              : (!strcmp(t, "TEXT") && (!strcasecmp(ext, ".txt") || !strcasecmp(ext, ".text"))) ||
			                (!strcmp(t, "MooV") && (!strcasecmp(ext, ".mov") || !strcasecmp(ext, ".qt"))))
				return 1;
		}
	}
	return 0;
}
