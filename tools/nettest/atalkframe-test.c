/*
 * atalkframe-test.c - host test of macbox's AppleTalk frame filter
 * (macbox/basilisk/atalk_frame.h, docs/appletalk.md): which frames go to
 * the Mac's AppleTalk tap, in both directions. Also every truncation and
 * 2 million random frames under AddressSanitizer (like tracetest.sh).
 *
 *   cc -fsanitize=address,undefined -I macbox/basilisk -o /tmp/aft tools/nettest/atalkframe-test.c && /tmp/aft
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "atalk_frame.h"

static int fails, checks;
#define CHECK(c) do { checks++; if (!(c)) { fails++; printf("FAIL line %d: %s\n", __LINE__, #c); } } while (0)

static int mk(uint8_t *f, int ethertype_or_len, const char *llc, int llclen, int payload)
{
	memset(f, 0, 1514);
	memcpy(f, "\x09\x00\x07\xff\xff\xff", 6);
	memcpy(f + 6, "\x52\x54\x00\x12\x34\x56", 6);
	f[12] = (uint8_t)(ethertype_or_len >> 8);
	f[13] = (uint8_t)ethertype_or_len;
	memcpy(f + 14, llc, llclen);
	int len = 14 + llclen + payload;
	return len < 60 ? 60 : len;
}

int main(void)
{
	uint8_t f[1514];
	const char *ddp = "\xaa\xaa\x03\x08\x00\x07\x80\x9b", *aarp = "\xaa\xaa\x03\x00\x00\x00\x80\xf3";
	CHECK(macbox_atalk_frame(f, mk(f, 8 + 30, ddp, 8, 30)) == 1);
	CHECK(macbox_atalk_frame(f, mk(f, 8 + 28, aarp, 8, 28)) == 2);
	/* a short DDP frame with Ethernet padding: the length field rules */
	CHECK(macbox_atalk_frame(f, mk(f, 8 + 13, ddp, 8, 13)) == 1);
	/* IPv4, ARP, IPv6, and AppleTalk Phase 1 (EtherType 0x809b, no SNAP) */
	CHECK(macbox_atalk_frame(f, mk(f, 0x0800, "\x45\x00", 2, 40)) == 0);
	CHECK(macbox_atalk_frame(f, mk(f, 0x0806, "\x00\x01", 2, 26)) == 0);
	CHECK(macbox_atalk_frame(f, mk(f, 0x86dd, "\x60", 1, 40)) == 0);
	CHECK(macbox_atalk_frame(f, mk(f, 0x809b, "\x00\x15", 2, 30)) == 0);
	CHECK(macbox_atalk_frame(f, mk(f, 0x80f3, "\x00\x01", 2, 26)) == 0);
	/* other SNAP protocols, other LLC SAPs (NetBEUI, IPX over 802.2) */
	CHECK(macbox_atalk_frame(f, mk(f, 8 + 30, "\xaa\xaa\x03\x08\x00\x07\x80\x9c", 8, 30)) == 0);
	CHECK(macbox_atalk_frame(f, mk(f, 8 + 30, "\xaa\xaa\x03\x00\x00\x00\x08\x00", 8, 30)) == 0);
	CHECK(macbox_atalk_frame(f, mk(f, 3 + 30, "\xf0\xf0\x03", 3, 30)) == 0);
	CHECK(macbox_atalk_frame(f, mk(f, 3 + 30, "\xe0\xe0\x03", 3, 30)) == 0);
	/* raw 802.3 (Novell): length followed by 0xffff */
	CHECK(macbox_atalk_frame(f, mk(f, 30, "\xff\xff", 2, 28)) == 0);
	/* a length that claims more than the frame has, or less than SNAP */
	int len = mk(f, 8 + 30, ddp, 8, 30);
	f[13] = 200;
	CHECK(macbox_atalk_frame(f, len) == 0);
	f[12] = 0; f[13] = 7;
	CHECK(macbox_atalk_frame(f, len) == 0);
	/* every truncation of a valid frame reads nothing past its end */
	len = mk(f, 8 + 100, ddp, 8, 100);
	int ok = 0;
	for (int n = 0; n <= len; n++) {
		uint8_t *c = malloc(n ? n : 1);
		memcpy(c, f, n);
		ok += macbox_atalk_frame(c, n) == 1;
		free(c);
	}
	CHECK(ok == 1);	/* only the whole frame (122 bytes) */
	srand(1);
	unsigned long hits = 0;
	for (int i = 0; i < 2000000; i++) {
		int n = rand() % 1600;
		uint8_t *c = malloc(n ? n : 1);
		for (int k = 0; k < n; k++) c[k] = (uint8_t)rand();
		if (n > 22 && (i & 1)) memcpy(c + 14, (i & 2) ? ddp : aarp, 8);
		hits += macbox_atalk_frame(c, n) != 0;
		free(c);
	}
	printf("random frames: %lu of 2000000 classified as AppleTalk\n", hits);
	printf("%s: %d checks, %d failed\n", fails ? "FAIL" : "PASS", checks, fails);
	return fails != 0;
}
