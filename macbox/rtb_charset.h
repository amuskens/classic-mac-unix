/*
 * rtb_charset.h - MacRoman <-> UTF-8 for the Remote Toolbox and the shared
 * clipboard (docs/remote-toolbox.md). Header-only, plain C; used by
 * macbox (rtb_macbox.cpp) and the host unit test (tools/toolbox/test_rtb.c).
 *
 * Line ends: UTF-8 text uses LF, Mac text CR. CR LF and lone LF become CR
 * on the way in; CR becomes LF on the way out.
 * MacRoman 0xDB is the currency sign (U+00A4) in System 7's fonts (it
 * became the euro sign in Mac OS 8.5); U+20AC is accepted for it as well.
 * Characters with no MacRoman equivalent become '?'. Invalid UTF-8 bytes
 * (overlong forms, surrogates, stray continuation bytes) become '?', one
 * per bad byte, so the output is never longer than the input.
 */
#ifndef RTB_CHARSET_H
#define RTB_CHARSET_H

#include <stddef.h>
#include <stdint.h>

static const uint16_t rtb_mac_hi[128] = {
	0x00C4, 0x00C5, 0x00C7, 0x00C9, 0x00D1, 0x00D6, 0x00DC, 0x00E1,	/* 80 */
	0x00E0, 0x00E2, 0x00E4, 0x00E3, 0x00E5, 0x00E7, 0x00E9, 0x00E8,
	0x00EA, 0x00EB, 0x00ED, 0x00EC, 0x00EE, 0x00EF, 0x00F1, 0x00F3,	/* 90 */
	0x00F2, 0x00F4, 0x00F6, 0x00F5, 0x00FA, 0x00F9, 0x00FB, 0x00FC,
	0x2020, 0x00B0, 0x00A2, 0x00A3, 0x00A7, 0x2022, 0x00B6, 0x00DF,	/* A0 */
	0x00AE, 0x00A9, 0x2122, 0x00B4, 0x00A8, 0x2260, 0x00C6, 0x00D8,
	0x221E, 0x00B1, 0x2264, 0x2265, 0x00A5, 0x00B5, 0x2202, 0x2211,	/* B0 */
	0x220F, 0x03C0, 0x222B, 0x00AA, 0x00BA, 0x03A9, 0x00E6, 0x00F8,
	0x00BF, 0x00A1, 0x00AC, 0x221A, 0x0192, 0x2248, 0x2206, 0x00AB,	/* C0 */
	0x00BB, 0x2026, 0x00A0, 0x00C0, 0x00C3, 0x00D5, 0x0152, 0x0153,
	0x2013, 0x2014, 0x201C, 0x201D, 0x2018, 0x2019, 0x00F7, 0x25CA,	/* D0 */
	0x00FF, 0x0178, 0x2044, 0x00A4, 0x2039, 0x203A, 0xFB01, 0xFB02,
	0x2021, 0x00B7, 0x201A, 0x201E, 0x2030, 0x00C2, 0x00CA, 0x00C1,	/* E0 */
	0x00CB, 0x00C8, 0x00CD, 0x00CE, 0x00CF, 0x00CC, 0x00D3, 0x00D4,
	0xF8FF, 0x00D2, 0x00DA, 0x00DB, 0x00D9, 0x0131, 0x02C6, 0x02DC,	/* F0 */
	0x00AF, 0x02D8, 0x02D9, 0x02DA, 0x00B8, 0x02DD, 0x02DB, 0x02C7
};

/* Unicode code point -> MacRoman byte, '?' if none */
static unsigned char rtb_uni_to_mac(uint32_t u)
{
	int i;
	if (u < 0x80)
		return (unsigned char)u;
	if (u == 0x20AC)
		return 0xDB;
	for (i = 0; i < 128; i++)
		if (rtb_mac_hi[i] == u)
			return (unsigned char)(0x80 + i);
	return '?';
}

/* UTF-8 (LF) -> MacRoman (CR). out needs n bytes. Returns the length. */
static size_t rtb_utf8_to_mac(const unsigned char *in, size_t n, unsigned char *out)
{
	size_t i = 0, o = 0;
	while (i < n) {
		unsigned char c = in[i];
		uint32_t u;
		int len, k;
		if (c < 0x80) {
			if (c == '\r' && i + 1 < n && in[i + 1] == '\n')
				i++;				/* CR LF -> CR */
			out[o++] = c == '\n' ? '\r' : c;
			i++;
			continue;
		}
		if (c >= 0xC2 && c <= 0xDF) { len = 2; u = c & 0x1F; }
		else if (c >= 0xE0 && c <= 0xEF) { len = 3; u = c & 0x0F; }
		else if (c >= 0xF0 && c <= 0xF4) { len = 4; u = c & 0x07; }
		else { out[o++] = '?'; i++; continue; }
		if (i + len > n) { out[o++] = '?'; i++; continue; }
		for (k = 1; k < len; k++) {
			if ((in[i + k] & 0xC0) != 0x80)
				break;
			u = (u << 6) | (in[i + k] & 0x3F);
		}
		if (k < len ||
		    (len == 3 && u < 0x800) || (len == 4 && (u < 0x10000 || u > 0x10FFFF)) ||
		    (u >= 0xD800 && u <= 0xDFFF)) {
			out[o++] = '?';
			i++;
			continue;
		}
		out[o++] = rtb_uni_to_mac(u);
		i += len;
	}
	return o;
}

/* MacRoman (CR) -> UTF-8 (LF). out needs 3 * n bytes. Returns the length. */
static size_t rtb_mac_to_utf8(const unsigned char *in, size_t n, unsigned char *out)
{
	size_t i, o = 0;
	for (i = 0; i < n; i++) {
		unsigned char c = in[i];
		uint32_t u;
		if (c < 0x80) {
			out[o++] = c == '\r' ? '\n' : c;
			continue;
		}
		u = rtb_mac_hi[c - 0x80];
		if (u < 0x800) {
			out[o++] = (unsigned char)(0xC0 | (u >> 6));
			out[o++] = (unsigned char)(0x80 | (u & 0x3F));
		} else {
			out[o++] = (unsigned char)(0xE0 | (u >> 12));
			out[o++] = (unsigned char)(0x80 | ((u >> 6) & 0x3F));
			out[o++] = (unsigned char)(0x80 | (u & 0x3F));
		}
	}
	return o;
}

#endif
