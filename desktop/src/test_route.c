/*
 * test_route.c - host test of the checks for opening documents across Macs
 * (route.c). cc -O2 -o test_route test_route.c route.c && ./test_route
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "route.h"

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

static int req(RoutePeer *p, const char *app, const char *path, int is_mac, int used, uint32_t now)
{
	struct desk_open m;
	char a[DESK_APP_LEN], q[DESK_OPEN_PATH];
	memset(&m, 0, sizeof m);
	m.h.type = DESK_OPEN;
	m.h.len = sizeof m;
	snprintf(m.app, sizeof m.app, "%s", app);
	snprintf(m.path, sizeof m.path, "%s", path);
	return route_check(p, &m, sizeof m, is_mac, used, "/home/mac", now, a, q);
}

int main(void)
{
	static const char *const good_apps[] = { "SimpleText", "A", "word_6-0", "abcdefghijklmno" };
	static const char *const bad_apps[] = { "", "-x", "Simple Text", "../x", "a/b", "abcdefghijklmnop", "x;rm", "é" };
	for (unsigned i = 0; i < sizeof good_apps / sizeof *good_apps; i++)
		CHECK(route_app_ok(good_apps[i]), "app name \"%s\" accepted", good_apps[i]);
	for (unsigned i = 0; i < sizeof bad_apps / sizeof *bad_apps; i++)
		CHECK(!route_app_ok(bad_apps[i]), "app name \"%s\" refused", bad_apps[i]);

	static const char *const good_paths[] = { "/home/mac/Mac/note.txt", "/home/mac/Mac/a b/Read Me", "/home/mac/x",
						  "/home/mac/Mac/..x", "/home/mac/Mac/caf\xc3\xa9", "/home/mac/Mac/a:b" };
	static const char *const bad_paths[] = { "", "note.txt", "Mac/note.txt", "/home/mac", "/home/mac/", "/home/macx/a",
						 "/home/mac/Mac/../../../etc/shadow", "/home/mac/Mac/./a", "/home/mac/Mac//a",
						 "/home/mac/Mac/a/", "/home/mac/..", "/etc/shadow", "/home/mac/Mac/a\nb",
						 "/home/mac/Mac/a\x7f", "/home/mac/Mac/\x1b[31m" };
	for (unsigned i = 0; i < sizeof good_paths / sizeof *good_paths; i++)
		CHECK(route_path_ok(good_paths[i], "/home/mac"), "path \"%s\" accepted", good_paths[i]);
	for (unsigned i = 0; i < sizeof bad_paths / sizeof *bad_paths; i++)
		CHECK(!route_path_ok(bad_paths[i], "/home/mac"), "path \"%s\" refused", bad_paths[i]);
	char longp[DESK_OPEN_PATH + 8];
	memset(longp, 'a', sizeof longp);
	memcpy(longp, "/home/mac/", 10);
	longp[DESK_OPEN_PATH] = 0;
	CHECK(!route_path_ok(longp, "/home/mac"), "a path of %d bytes refused", DESK_OPEN_PATH);
	longp[DESK_OPEN_PATH - 1] = 0;
	CHECK(route_path_ok(longp, "/home/mac"), "a path of %d bytes accepted", DESK_OPEN_PATH - 1);
	CHECK(!route_path_ok("/home/mac/a", "/home/mac/"), "a home with a trailing / is refused");
	CHECK(!route_path_ok("/a", "/"), "home / is refused");

	/* who may ask */
	RoutePeer p;
	memset(&p, 0, sizeof p);
	CHECK(req(&p, "SimpleText", "/home/mac/Mac/n", 0, 1, 0) == EPERM, "a Linux client may not ask");
	CHECK(req(&p, "SimpleText", "/home/mac/Mac/n", 1, 0, 0) == EPERM, "a Mac in the background (or unused) may not ask");
	CHECK(req(&p, "SimpleText", "/home/mac/Mac/n", 1, 1, 0) == 0, "the Mac the user works in may ask");
	CHECK(req(&p, "Simple Text", "/home/mac/Mac/n", 1, 1, 0) == EINVAL, "a bad name is refused");
	CHECK(req(&p, "SimpleText", "/etc/passwd", 1, 1, 0) == EINVAL, "a path outside the home is refused");
	/* not NUL-terminated fields, wrong size */
	struct desk_open m;
	char a[DESK_APP_LEN], q[DESK_OPEN_PATH];
	memset(&m, 'A', sizeof m);
	memcpy(m.path, "/home/mac/x", 12);
	CHECK(route_check(&p, &m, sizeof m, 1, 1, "/home/mac", 0, a, q) == EINVAL, "an app name without NUL is refused");
	memset(&m, 0, sizeof m);
	strcpy(m.app, "SimpleText");
	memset(m.path, 'b', sizeof m.path);
	memcpy(m.path, "/home/mac/", 10);
	CHECK(route_check(&p, &m, sizeof m, 1, 1, "/home/mac", 0, a, q) == EINVAL, "a path without NUL is refused");
	strcpy(m.path, "/home/mac/Mac/n");
	CHECK(route_check(&p, &m, sizeof m - 1, 1, 1, "/home/mac", 0, a, q) == EINVAL, "a short message is refused");
	CHECK(route_check(&p, &m, sizeof m, 1, 1, "/home/mac", 0, a, q) == 0 && !strcmp(a, "SimpleText") &&
	      !strcmp(q, "/home/mac/Mac/n"), "the app and the path are copied out");
	/* rate: 8 per 10 s */
	memset(&p, 0, sizeof p);
	int ok = 0, busy = 0;
	for (int i = 0; i < 12; i++) {
		int e = req(&p, "SimpleText", "/home/mac/Mac/n", 1, 1, 1000 + i * 100);
		ok += e == 0;
		busy += e == EBUSY;
	}
	CHECK(ok == ROUTE_RATE_N && busy == 12 - ROUTE_RATE_N, "%d per 10 s, the rest refused (%d ok, %d busy)", ROUTE_RATE_N, ok, busy);
	CHECK(req(&p, "SimpleText", "/home/mac/Mac/n", 1, 1, 1000 + ROUTE_RATE_MS) == 0, "allowed again after 10 s");
	CHECK(p.opens == ROUTE_RATE_N + 1 && p.refused == 12 - ROUTE_RATE_N, "counted (%u opens, %u refused)", p.opens, p.refused);

	/* which launch */
	const char *t1[] = { "Bluebox", "SimpleText 2", "Clock", "SimpleText" };
	CHECK(route_target("SimpleText", t1, 4) == 2, "the front-most launch: SimpleText 2");
	const char *t2[] = { "SimpleText", "SimpleText 3" };
	CHECK(route_target("SimpleText", t2, 2) == 1, "\"SimpleText\" is launch 1");
	const char *t3[] = { "SimpleTextX", "SimpleText 9", "SimpleText 22", "SimpleText 1", "Simple", "SimpleText ", "Bluebox" };
	CHECK(route_target("SimpleText", t3, 7) == 0, "no launch among look-alike titles");
	CHECK(route_target("SimpleText", t3, 0) == 0, "no windows: none");

	printf("test_route: %d checks, %d failures\n", checks, fails);
	return fails != 0;
}
