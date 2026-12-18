/*
 * route.h - opening documents across Macs (docs/app-macs.md section 6): the
 * desktop's checks of a DESK_OPEN request from a Mac. Platform-free: server.c
 * does the socket, the profile files and the spawning; test_route.c tests
 * the rules on the host.
 *
 * A Mac's macbox (whose address space Mac code shares) may only ask "open
 * this file in application APP". It is not trusted: the request must come
 * while the user works in that Mac (its window in front, a key or a click
 * since it came there, as for the clipboard), at most ROUTE_RATE_N per
 * ROUTE_RATE_MS, name a valid profile, and a plain absolute path inside the
 * session user's home. desk-app (as the user) and macbox-app (as root) check
 * the name and the path again, each from its own side.
 */
#ifndef DESK_ROUTE_H
#define DESK_ROUTE_H

#include <stddef.h>
#include <stdint.h>
#include "deskproto.h"

#define ROUTE_RATE_N	8	/* documents per ROUTE_RATE_MS and client */
#define ROUTE_RATE_MS	10000

typedef struct RoutePeer {
	uint32_t rate_ms;	/* start of the current period, and opens in it */
	int rate_n;
	uint32_t opens, refused;	/* totals, for the log */
} RoutePeer;

/* An app Mac profile name as macbox-app takes it: [A-Za-z0-9_-], 1 to 15
 * characters, not starting with '-' */
int route_app_ok(const char *name);

/* A document path: absolute, inside HOME ("HOME/..."), no empty, "." or
 * ".." component, no control characters, shorter than DESK_OPEN_PATH */
int route_path_ok(const char *path, const char *home);

/* Check a DESK_OPEN message of N bytes from a client. is_mac: the client is
 * a Mac; front_used: its window is in front and the user pressed a key or a
 * button in it since. 0 and the app and path copied out, or EPERM (not a
 * Mac, or not the user's Mac at the moment), EBUSY (rate), EINVAL (malformed,
 * bad name or path). */
int route_check(RoutePeer *p, const void *msg, size_t n, int is_mac, int front_used,
		const char *home, uint32_t now_ms, char app[DESK_APP_LEN], char path[DESK_OPEN_PATH]);

/* Which launch of APP gets the document: TITLES lists the windows front to
 * back. A window titled APP is launch 1, "APP N" launch N (2-8, as
 * macbox-app names them). Returns the launch number of the first one, or 0
 * (none: start one). */
int route_target(const char *app, const char *const *titles, int n);

#endif
