/*
 * test_rtb.c - host unit test for the Remote Toolbox charset conversion
 * (macbox/rtb_charset.h). Run by tools/toolbox/build.sh.
 */
#include <stdio.h>
#include <string.h>
#include "rtb_charset.h"

static int fails;

static void check(const char *what, const unsigned char *got, size_t gn, const char *want, size_t wn)
{
	if (gn != wn || memcmp(got, want, wn)) {
		size_t i;
		printf("FAIL %s: got", what);
		for (i = 0; i < gn; i++) printf(" %02x", got[i]);
		printf(", want");
		for (i = 0; i < wn; i++) printf(" %02x", (unsigned char)want[i]);
		printf("\n");
		fails++;
	}
}

#define TO_MAC(what, in, want) do { unsigned char o[256]; \
	size_t n = rtb_utf8_to_mac((const unsigned char *)(in), sizeof(in) - 1, o); \
	check(what, o, n, want, sizeof(want) - 1); } while (0)
#define TO_UTF(what, in, want) do { unsigned char o[768]; \
	size_t n = rtb_mac_to_utf8((const unsigned char *)(in), sizeof(in) - 1, o); \
	check(what, o, n, want, sizeof(want) - 1); } while (0)

int main(void)
{
	unsigned char all[256], u[768], back[768];
	size_t n, m;
	int i;

	TO_MAC("ascii", "hello", "hello");
	TO_MAC("e acute", "caf\xc3\xa9", "caf\x8e");
	TO_MAC("curly quotes", "\xe2\x80\x9cq\xe2\x80\x9d \xe2\x80\x98s\xe2\x80\x99", "\xd2q\xd3 \xd4s\xd5");
	TO_MAC("ellipsis, em dash", "\xe2\x80\xa6\xe2\x80\x94", "\xc9\xd1");
	TO_MAC("euro -> 0xDB", "\xe2\x82\xac", "\xdb");
	TO_MAC("apple logo", "\xef\xa3\xbf", "\xf0");
	TO_MAC("LF -> CR", "a\nb", "a\rb");
	TO_MAC("CRLF -> CR", "a\r\nb\r\n", "a\rb\r");
	TO_MAC("unmappable CJK", "\xe6\x97\xa5x", "?x");
	TO_MAC("emoji (4 bytes)", "\xf0\x9f\x98\x80!", "?!");
	TO_MAC("overlong", "\xc0\xaf", "??");
	TO_MAC("surrogate", "\xed\xa0\x80", "???");
	TO_MAC("truncated", "ab\xe2\x80", "ab??");
	TO_MAC("stray continuation", "\x80z", "?z");
	TO_UTF("e acute", "caf\x8e", "caf\xc3\xa9");
	TO_UTF("curly quotes", "\xd2q\xd3", "\xe2\x80\x9cq\xe2\x80\x9d");
	TO_UTF("CR -> LF", "a\rb", "a\nb");
	TO_UTF("currency 0xDB", "\xdb", "\xc2\xa4");

	/* every MacRoman byte survives the round trip (CR becomes LF and back;
	   a bare LF in Mac text comes back as CR) */
	for (i = 0; i < 256; i++) all[i] = (unsigned char)i;
	n = rtb_mac_to_utf8(all, 256, u);
	m = rtb_utf8_to_mac(u, n, back);
	all['\n'] = '\r';
	check("round trip", back, m, (const char *)all, 256);
	/* the inverse table is a bijection on 0x80..0xFF */
	for (i = 0; i < 128; i++)
		if (rtb_uni_to_mac(rtb_mac_hi[i]) != 0x80 + i) { printf("FAIL inverse %02x\n", 0x80 + i); fails++; }

	printf("test_rtb: %s (%d failures)\n", fails ? "FAILED" : "ok", fails);
	return fails != 0;
}
