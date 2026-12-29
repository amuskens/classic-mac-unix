/* The real screen's depth: declaration ROM modes and slot PRAM (screenmode.h). */
#include "screenmode.h"
#include <string.h>

typedef struct { const uint8_t *rom; size_t n; } Rom;

/* (int64_t: a long is 32 bits on m68k, and a directory entry with an ID
 * of 0x80 or more would read as negative there) */
static int64_t be(const Rom *r, long off, int len)
{
	if (off < 0 || (size_t)off + len > r->n) return -1;
	int64_t v = 0;
	for (int i = 0; i < len; i++) v = v << 8 | r->rom[off + i];
	return v;
}

static long s24(long v) { return v & 0x800000 ? v - 0x1000000 : v; }

/* Entry I of the directory at DIR: its ID, and where its offset points */
static int entry(const Rom *r, long dir, int i, int *id, long *target, long *value)
{
	int64_t e = be(r, dir + 4L * i, 4);
	if (e < 0 || (e >> 24) == 0xff || i > 255) return 0;
	*id = (int)(e >> 24);
	*value = (long)(e & 0xffffff);
	*target = dir + 4L * i + s24(*value);
	return 1;
}

static int find(const Rom *r, long dir, int want, long *target, long *value)
{
	int id;
	for (int i = 0; entry(r, dir, i, &id, target, value); i++)
		if (id == want) return 1;
	return 0;
}

int screenmode_parse_rom(const uint8_t *rom, size_t n, int w, int h, CardModes *out)
{
	Rom r = { rom, n };
	memset(out, 0, sizeof *out);
	out->board_id = -1;
	if (n < 20 || be(&r, n - 6, 4) != 0x5A932BC7L) return -1;
	long fb = n - 20, root = fb + s24(be(&r, fb, 4) & 0xffffff), t, v;
	int id, found = 0;
	for (int i = 0; entry(&r, root, i, &id, &t, &v); i++) {
		long dir = t;
		if (id < 0x80) {
			if (find(&r, dir, 0x20, &t, &v)) out->board_id = v & 0xffff;
			continue;
		}
		if (found || !find(&r, dir, 1, &t, &v) || be(&r, t, 2) != 3 || be(&r, t + 2, 2) != 1)
			continue;	/* not display/video */
		CardModes c = { .board_id = out->board_id };
		int mid;
		for (int j = 0; entry(&r, dir, j, &mid, &t, &v); j++) {
			if (mid < 0x80 || mid == 0xff || c.n == SCREENMODE_MAX) continue;
			long params, pv;
			if (!find(&r, t, 1, &params, &pv)) continue;
			long len = be(&r, params, 4), vp = params + 4;
			if (len < 46) continue;
			long top = be(&r, vp + 6, 2), left = be(&r, vp + 8, 2);
			long bottom = be(&r, vp + 10, 2), right = be(&r, vp + 12, 2);
			long row = be(&r, vp + 4, 2), bpp = be(&r, vp + 32, 2);
			if (bottom - top != h || right - left != w) continue;
			if (bpp != 1 && bpp != 2 && bpp != 4 && bpp != 8 && bpp != 16 && bpp != 32) continue;
			c.modes[c.n++] = (ScreenMode){ mid, (int)bpp, (unsigned)row };
		}
		if (c.n) {
			memcpy(out->modes, c.modes, sizeof c.modes);
			out->n = c.n;
			found = 1;
		}
	}
	return found && out->board_id >= 0 ? 0 : -1;
}

const ScreenMode *screenmode_by_bpp(const CardModes *c, int bpp)
{
	if (bpp == 24) bpp = 32;
	for (int i = 0; i < c->n; i++)
		if (c->modes[i].bpp == bpp) return &c->modes[i];
	return NULL;
}

/* The mode byte of a record at OFF, or -1 if it is not exactly one */
static int mode_byte(const uint8_t *p, int off, int board_id, int cur_mode)
{
	if (off < 0 || off + 8 > SCREENMODE_PRAM || (p[off] << 8 | p[off + 1]) != board_id) return -1;
	int at = -1;
	for (int i = 2; i < 8; i++)
		if (p[off + i] == cur_mode) {
			if (at >= 0) return -1;
			at = off + i;
		}
	return at;
}

int screenmode_find_pram(const uint8_t pram[SCREENMODE_PRAM], int slot, int board_id, int cur_mode)
{
	if (slot < 9 || slot > 14 || board_id < 0 || cur_mode < 0x80 || cur_mode > 0xfe) return -1;
	/* the signature that every valid Mac II PRAM carries */
	if (memcmp(pram + 12, "NuMc", 4)) return -1;
	int at = mode_byte(pram, 0x46 + 8 * (slot - 9), board_id, cur_mode);
	if (at >= 0) return at;
	int only = -1;
	for (int off = 0x10; off + 8 <= SCREENMODE_PRAM; off++) {
		int m = mode_byte(pram, off, board_id, cur_mode);
		if (m < 0) continue;
		if (only >= 0) return -1;
		only = m;
	}
	return only;
}

int screenmode_slot(unsigned long addr)
{
	int s = addr >> 24 & 0xf;
	if ((addr >> 28) == 0xf && s >= 9 && s <= 14) return s;
	s = addr >> 28;
	return s >= 9 && s <= 14 ? s : 0;
}

const char *screenmode_name(int bpp)
{
	switch (bpp) {
	case 1: return "Black & White";
	case 2: return "4 Grays";
	case 4: return "16 Colors";
	case 8: return "256 Colors";
	case 16: return "Thousands";
	case 24: case 32: return "Millions";
	}
	return "?";
}
