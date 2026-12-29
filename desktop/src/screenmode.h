/*
 * screenmode.h - the real screen's depth for the Displays panel.
 *
 * Two routes (docs/desktop.md, "Screen depth"):
 *  - live: the frame buffer driver changes depth itself (FBIOPUT_VSCREENINFO;
 *    kernel patch 0222 for the RasterOps ColorBoard 264 at 1-8 bpp);
 *  - at the next start: the card's slot PRAM, from which its primary init
 *    picks the mode before Mac OS and Penguin run.
 *
 * For the second, the card's declaration ROM (/sys/bus/nubus/devices/
 * slot.N/rom, patch 0221) says which video mode sResource (0x80, 0x81, ...)
 * has which depth and gives the board ID, and the Mac's PRAM (/dev/nvram)
 * holds each slot's 8 bytes: the board ID, then six bytes of the card's
 * own. Which of those six holds the mode is the card's business. Apple's
 * drivers use the first; here a byte is used only if it holds the mode
 * the card started in now, so that the panel writes the byte the card's
 * own driver last wrote, and nothing when it cannot tell.
 *
 * Pure functions on byte arrays: the host test is test_screenmode.c.
 */
#ifndef DESK_SCREENMODE_H
#define DESK_SCREENMODE_H
#include <stddef.h>
#include <stdint.h>

enum { SCREENMODE_MAX = 8, SCREENMODE_PRAM = 256 };

typedef struct {
	int id;			/* the mode's sResource ID, 0x80.. */
	int bpp;		/* vpPixelSize: 1, 2, 4, 8, 16 or 32 */
	unsigned row;		/* vpRowBytes */
} ScreenMode;

typedef struct {
	int board_id;		/* sRsrcBoardId, -1 if the ROM has none */
	int n;
	ScreenMode modes[SCREENMODE_MAX];
} CardModes;

/* Parse a declaration ROM image (format block last). Keep the modes of the
 * first display/video functional sResource whose modes are W x H. 0 when
 * it found board ID and modes, -1 otherwise. */
int screenmode_parse_rom(const uint8_t *rom, size_t n, int w, int h, CardModes *out);

/* The mode of depth BPP (24 counts as 32), or NULL. */
const ScreenMode *screenmode_by_bpp(const CardModes *c, int bpp);

/* Where the slot's PRAM record is and which of its bytes holds the mode:
 * the record starts with the board ID and exactly one of its six vendor
 * bytes holds CUR_MODE (the mode the card is in now). Records are looked
 * for at 0x46 + 8 * (slot - 9) first, then at any offset: an unproven
 * place must still be the only one that fits. Returns the PRAM offset of
 * the mode byte, or -1. */
int screenmode_find_pram(const uint8_t pram[SCREENMODE_PRAM], int slot, int board_id, int cur_mode);

/* The slot of a NuBus frame buffer address (0xFs000000-0xFsFFFFFF or
 * 0xs0000000-0xsFFFFFFF, s = 9..E), or 0 for built-in video. */
int screenmode_slot(unsigned long addr);

/* "Black & White", "4 Grays", "16 Colors", "256 Colors", "Thousands",
 * "Millions" */
const char *screenmode_name(int bpp);
#endif
