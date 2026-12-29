/* Host test of screenmode.c: modes from a synthetic declaration ROM
 * (tools/cards/mkdeclrom.py, made-up data) and the slot PRAM byte.
 *   test_screenmode ROM-264 ROM-PLAIN */
#include "screenmode.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;
#define CHECK(name, cond) do { int ok_ = (cond); fails += !ok_; printf("%s: %s\n", ok_ ? "PASS" : "FAIL", name); } while (0)

static size_t slurp(const char *path, uint8_t *buf, size_t max)
{
	FILE *f = fopen(path, "rb");
	if (!f) { perror(path); exit(2); }
	size_t n = fread(buf, 1, max, f);
	fclose(f);
	return n;
}

static void pram_init(uint8_t *p)
{
	memset(p, 0, SCREENMODE_PRAM);
	memcpy(p + 12, "NuMc", 4);
	p[0x78] = 0xff; p[0x79] = 0xff; p[0x7a] = 0xff; p[0x7b] = 0xdf;
}

int main(int argc, char **argv)
{
	static uint8_t rom[65536], plain[65536];
	if (argc < 3) return 2;
	size_t n = slurp(argv[1], rom, sizeof rom), np = slurp(argv[2], plain, sizeof plain);
	CardModes c;
	CHECK("264 ROM parses", screenmode_parse_rom(rom, n, 640, 480, &c) == 0);
	CHECK("board ID 0x0026", c.board_id == 0x26);
	CHECK("five modes", c.n == 5);
	const ScreenMode *m8 = screenmode_by_bpp(&c, 8), *m24 = screenmode_by_bpp(&c, 24);
	CHECK("8 bpp is mode 0x83 with 1024-byte rows", m8 && m8->id == 0x83 && m8->row == 1024);
	CHECK("24 bpp (Linux's name for 32) is mode 0x84 with 4096-byte rows", m24 && m24->id == 0x84 && m24->row == 4096);
	CHECK("1 bpp is mode 0x80", screenmode_by_bpp(&c, 1) && screenmode_by_bpp(&c, 1)->id == 0x80);
	CHECK("no Thousands", !screenmode_by_bpp(&c, 16));
	CHECK("modes of another size are not taken", screenmode_parse_rom(rom, n, 800, 600, &c) < 0 && c.n == 0);
	CHECK("a ROM without modes gives none", screenmode_parse_rom(plain, np, 640, 480, &c) < 0 && c.n == 0);
	uint8_t bad[64] = {0};
	CHECK("a short or broken ROM is refused", screenmode_parse_rom(bad, sizeof bad, 640, 480, &c) < 0 &&
	      screenmode_parse_rom(rom, 10, 640, 480, &c) < 0);

	uint8_t p[SCREENMODE_PRAM];
	pram_init(p);
	/* slot B at 0x46 + 16: board ID 0x0026, vendorUse1 = 0x83 */
	p[0x56] = 0x00; p[0x57] = 0x26; p[0x58] = 0x83;
	CHECK("slot B record at 0x56, mode byte at 0x58", screenmode_find_pram(p, 0xb, 0x26, 0x83) == 0x58);
	CHECK("wrong current mode: no byte", screenmode_find_pram(p, 0xb, 0x26, 0x84) < 0);
	CHECK("wrong board ID: no byte", screenmode_find_pram(p, 0xb, 0x27, 0x83) < 0);
	p[0x5b] = 0x83;
	CHECK("two bytes that hold the mode: refused", screenmode_find_pram(p, 0xb, 0x26, 0x83) < 0);
	p[0x5b] = 0;
	p[0x59] = 0x02;		/* some other card setting beside it */
	CHECK("mode in vendorUse1 with other bytes set", screenmode_find_pram(p, 0xb, 0x26, 0x83) == 0x58);
	memcpy(p + 12, "XXXX", 4);
	CHECK("PRAM without its NuMc signature: refused", screenmode_find_pram(p, 0xb, 0x26, 0x83) < 0);

	pram_init(p);
	/* a record elsewhere (the guessed place is wrong), mode in vendorUse3 */
	p[0xa0] = 0x00; p[0xa1] = 0x26; p[0xa4] = 0x83;
	CHECK("record found away from the guessed place", screenmode_find_pram(p, 0xb, 0x26, 0x83) == 0xa4);
	p[0xc0] = 0x00; p[0xc1] = 0x26; p[0xc2] = 0x83;
	CHECK("two such records away from the guessed place: refused", screenmode_find_pram(p, 0xb, 0x26, 0x83) < 0);
	pram_init(p);
	CHECK("no record: refused", screenmode_find_pram(p, 0xb, 0x26, 0x83) < 0);
	CHECK("not a NuBus slot: refused", screenmode_find_pram(p, 0, 0x26, 0x83) < 0);

	CHECK("slot of 0xFB000000", screenmode_slot(0xfb000000UL) == 0xb);
	CHECK("slot of super slot 0xB0100000", screenmode_slot(0xb0100000UL) == 0xb);
	CHECK("built-in video at 0x50F40000 is no slot", screenmode_slot(0x50f40000UL) == 0);
	CHECK("RAM is no slot", screenmode_slot(0x00100000UL) == 0);
	CHECK("names", !strcmp(screenmode_name(1), "Black & White") && !strcmp(screenmode_name(2), "4 Grays") &&
	      !strcmp(screenmode_name(24), "Millions") && !strcmp(screenmode_name(8), "256 Colors"));
	printf(fails ? "%d failed\n" : "all passed\n", fails);
	return fails != 0;
}
