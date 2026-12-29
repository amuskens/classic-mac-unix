/*
 * web_local.h - the addresses Expedition's network helper does not connect
 * to (tools/expedition/fetch.c): this computer itself and its own link.
 *
 * A page chooses the addresses its links, pictures, forms and redirects
 * lead to, and a page that has taken Expedition over chooses any. Programs
 * that listen only on the loopback address do so because they trust
 * whoever reaches them there; a web page is not that. The link-local
 * addresses hold no web sites either (and, on a hosted machine, its
 * keys). Private networks (10.x, 192.168.x) are left alone: the user's
 * own router and file server live there, and the helper cannot tell an
 * address the user typed from one a page asked for.
 *
 * Platform-free, for the host test (test_confine.c).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#ifndef DESK_WEB_LOCAL_H
#define DESK_WEB_LOCAL_H

#include <string.h>

/* How the helper's answer begins when no server has the name asked for:
 * deskweb then searches for a name that was typed without a scheme
 * ("node.js"), in place of showing the failure. */
#define WEB_NO_SERVER "No server named "

/* How it begins when the server closed the connection before it answered,
 * in or just after the TLS handshake: deskweb then offers FrogFind's reader. */
#define WEB_HUNG_UP "The server hung up before it answered"

/* a: the 4 or 16 bytes of an IPv4 or IPv6 address, as they go on the wire.
 * 1 for 0.0.0.0/8, 127.0.0.0/8, 169.254.0.0/16, ::, ::1, fe80::/10, and
 * an IPv4 address of those written as IPv6 (::ffff:127.0.0.1, ::127.0.0.1,
 * 64:ff9b::127.0.0.1); and for a length that is neither. */
static inline int web_local_address(int len, const unsigned char *a)
{
	static const unsigned char zero[12];
	if (len == 4) return a[0] == 0 || a[0] == 127 || (a[0] == 169 && a[1] == 254);
	if (len != 16) return 1;
	if (!memcmp(a, zero, 12)) return 1;	/* ::, ::1, and IPv4 the old way, which nothing routes */
	if (!memcmp(a, zero, 10) && a[10] == 0xff && a[11] == 0xff) return web_local_address(4, a + 12);
	if (a[0] == 0 && a[1] == 0x64 && a[2] == 0xff && a[3] == 0x9b && !memcmp(a + 4, zero, 8)) return web_local_address(4, a + 12);
	return a[0] == 0xfe && (a[1] & 0xc0) == 0x80;
}

#endif
