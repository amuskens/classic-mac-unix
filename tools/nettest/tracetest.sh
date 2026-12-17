#!/bin/bash
# Host-side check of trace_frame() (MACBOX_NET_TRACE) in ether_unix.cpp:
# every truncation of a valid ICMP frame plus 2 million random frames (random
# lengths, IP header lengths, total lengths, protocols) under AddressSanitizer
# and UBSan. Needs clang++ (or CXX=g++). Prints "ok, N lines" on success.
#   tools/nettest/tracetest.sh [ether_unix.cpp]
set -euo pipefail
cd "$(dirname "$0")/../.."
SRC=${1:-third_party/basilisk/src/Unix/ether_unix.cpp}
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
python3 - "$SRC" "$T/tf.cpp" <<'PY'
import sys
s = open(sys.argv[1]).read()
body = s[s.index('static uint16 get16('):s.index('// Attached network protocols')]
open(sys.argv[2], 'w').write('''#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
typedef uint8_t uint8; typedef uint16_t uint16; typedef uint32_t uint32;
static int lines;
#define printf(...) (lines++, 0)
''' + body + '''
#undef printf
static void one(const uint8 *src, int len)
{
	uint8 *p = (uint8 *)malloc(len ? len : 1);	// exact size: ASan sees any overread
	memcpy(p, src, len);
	trace_frame("rx", p, len);
	free(p);
}
int main()
{
	uint8 f[98] = {0};	// ICMP echo request, IP total length 84
	f[12] = 8; f[14] = 0x45; f[17] = 84; f[23] = 1; f[34] = 8;
	for (int len = 0; len <= 98; len++)
		one(f, len);
	srand(1);
	uint8 r[120];
	for (int it = 0; it < 2000000; it++) {
		int len = rand() % 120;
		for (int i = 0; i < len; i++) r[i] = rand();
		if (len > 14 && (rand() & 1)) { r[12] = 8; r[13] = (rand() & 1) ? 0 : 6; }
		if (len > 24 && (rand() & 1)) r[23] = rand() % 3 == 0 ? 1 : (rand() & 1) ? 6 : 17;
		if (len > 15 && (rand() & 1)) r[14] = 0x40 | (rand() & 15);
		one(r, len);
	}
	fprintf(stderr, "ok, %d lines\\n", lines);
	return 0;
}
''')
PY
${CXX:-clang++} -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=all -w "$T/tf.cpp" -o "$T/tf"
"$T/tf"
