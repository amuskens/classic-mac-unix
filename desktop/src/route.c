/*
 * route.c - the desktop's checks for opening documents across Macs
 * (route.h, docs/app-macs.md section 6).
 */
#include <errno.h>
#include <string.h>
#include "route.h"

int route_app_ok(const char *n)
{
	size_t len = strnlen(n, DESK_APP_LEN);
	if (len == 0 || len > 15 || n[0] == '-')
		return 0;
	for (size_t i = 0; i < len; i++)
		if (!((n[i] >= 'A' && n[i] <= 'Z') || (n[i] >= 'a' && n[i] <= 'z') ||
		      (n[i] >= '0' && n[i] <= '9') || n[i] == '-' || n[i] == '_'))
			return 0;
	return 1;
}

int route_path_ok(const char *path, const char *home)
{
	size_t len = strnlen(path, DESK_OPEN_PATH), hl = strlen(home);
	if (len == 0 || len >= DESK_OPEN_PATH || hl < 2 || home[0] != '/' || home[hl - 1] == '/')
		return 0;
	if (strncmp(path, home, hl) || path[hl] != '/')
		return 0;
	for (size_t i = 0; i < len; i++)
		if ((unsigned char)path[i] < 0x20 || path[i] == 0x7f)
			return 0;
	/* every component after the home folder: not empty, ".", ".." */
	const char *p = path + hl;
	while (*p == '/') {
		const char *c = p + 1, *e = strchr(c, '/');
		size_t n = e ? (size_t)(e - c) : strlen(c);
		if (n == 0 || (n == 1 && c[0] == '.') || (n == 2 && c[0] == '.' && c[1] == '.'))
			return 0;
		if (!e)
			return 1;
		p = e;
	}
	return 0;
}

int route_check(RoutePeer *p, const void *msg, size_t n, int is_mac, int front_used,
		const char *home, uint32_t now, char app[DESK_APP_LEN], char path[DESK_OPEN_PATH])
{
	const struct desk_open *m = msg;
	int err = 0;
	if (n != sizeof *m)
		err = EINVAL;
	else if (!is_mac || !front_used)
		err = EPERM;
	else if (memchr(m->app, 0, sizeof m->app) == NULL || memchr(m->path, 0, sizeof m->path) == NULL ||
		 !route_app_ok(m->app) || !route_path_ok(m->path, home))
		err = EINVAL;
	else {
		if (p->rate_n == 0 || now - p->rate_ms >= ROUTE_RATE_MS) {
			p->rate_ms = now;
			p->rate_n = 0;
		}
		if (p->rate_n >= ROUTE_RATE_N)
			err = EBUSY;
		else
			p->rate_n++;
	}
	if (err) {
		p->refused++;
		return err;
	}
	memcpy(app, m->app, DESK_APP_LEN);
	memcpy(path, m->path, DESK_OPEN_PATH);
	p->opens++;
	return 0;
}

int route_target(const char *app, const char *const *titles, int n)
{
	size_t al = strlen(app);
	for (int i = 0; i < n; i++) {
		const char *t = titles[i];
		if (strncmp(t, app, al))
			continue;
		if (t[al] == 0)
			return 1;
		if (t[al] == ' ' && t[al + 1] >= '2' && t[al + 1] <= '8' && t[al + 2] == 0)
			return t[al + 1] - '0';
	}
	return 0;
}
