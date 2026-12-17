/*
 *  driver.c - classic Mac OS video driver for QEMU's "nubus-macfb" card,
 *  carried in the card's own declaration ROM (tools/nubus-testcard).
 *
 *  This is the stand-in for a real third-party NuBus card in the
 *  passthrough prototype (docs/nubus-passthrough.md): Mac OS finds the card
 *  through its declaration ROM and drives it with this driver, which talks
 *  to the card's registers directly. Nothing in it knows about macbox.
 *
 *  Hardware (QEMU hw/display/macfb.c, nubus-macfb): VRAM at slot base +0
 *  (4 MB), DAFB-style registers at slot base + 0x800000. One fixed mode:
 *  640x480, 8 bpp, 1024 bytes per row, picture at VRAM + 0x1000 (QEMU's
 *  default mode for this card). CLUT: write the index to +0x200, then R, G,
 *  B to +0x210. VBL interrupt: bit 2 of +0x104 (mask), acknowledged by a
 *  write to +0x10C; it raises the card's slot interrupt (/NMRQ).
 *
 *  Freestanding and PC-relative: no globals, state in a NewPtrSys block
 *  whose address is kept in dCtlStorage.
 *
 *  Written for apple-linux; GPL v2 like the rest of macbox.
 */

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned int u32;
typedef short s16;
typedef int s32;

#define R8(a)	(*(volatile u8 *)(a))
#define R16(a)	(*(volatile u16 *)(a))
#define R32(a)	(*(volatile u32 *)(a))

/* card */
#define DAFB		0x800000
#define INTR_MASK	0x104
#define INTR_CLEAR	0x10c
#define LUT_INDEX	0x200
#define LUT_DATA	0x210
#define INTR_VBL	4
#define FB_OFFSET	0x1000
#define ROWBYTES	1024
#define WIDTH		640
#define HEIGHT		480
#define MODE_8BPP	0x80	/* the only mode sResource (spID 0x80) */

/* DCE (AuxDCE) */
#define dCtlStorage	0x14
#define dCtlSlot	0x28
#define dCtlDevBase	0x2a

/* CntrlParam */
#define csCode		0x1a
#define csParam		0x1c

/* results */
#define noErr		0
#define controlErr	(-17)
#define statusErr	(-18)
#define memFullErr	(-108)

/* csCodes */
#define cscReset		0
#define cscKillIO		1
#define cscSetMode		2
#define cscSetEntries		3
#define cscSetGamma		4
#define cscGrayPage		5
#define cscSetGray		6
#define cscSetInterrupt		7
#define cscDirectSetEntries	8
#define cscSetDefaultMode	9
#define cscGetMode		2
#define cscGetEntries		3
#define cscGetPages		4
#define cscGetBaseAddr		5
#define cscGetGray		6
#define cscGetInterrupt		7
#define cscGetGamma		8
#define cscGetDefaultMode	9

struct state {
	u32 slot_base;		/* 0xFs000000 */
	u8 slot;
	u8 luminance;		/* SetGray */
	u8 irq_disabled;	/* SetInterrupt: 1 = VBL interrupts off */
	u8 def_mode;
	u32 sq[4];		/* SlotIntQElement: qLink, qType|sqPrio, sqAddr, sqParm */
	u8 clut[256 * 3];
};

/* glue.S */
extern void *t_newptr_sys_clear(long size);
extern void t_disposeptr(void *p);
extern short t_sintinstall(void *sq, short slot);
extern short t_sintremove(void *sq, short slot);
extern u32 isr_addr(void);
extern char t_swapmmu(char mode);

/*
 *  Mac OS may run in 24-bit mode (the Memory control panel; QEMU's q800
 *  starts with zeroed PRAM, which means 24-bit). The card's registers and
 *  frame buffer are only reachable through 32-bit addresses (0xFs000000),
 *  so every hardware access is bracketed by _SwapMMUMode. Nothing else
 *  (traps, the caller's tables) is touched in 32-bit mode: in 24-bit mode
 *  their pointers may carry Memory Manager flags in the high byte.
 *  Already in 32-bit mode (always under macbox) no trap is called.
 */
#define MMU32Bit	0x0cb2		/* low-memory global: current MMU mode */
static char hw_begin(void) { return R8(MMU32Bit) ? 1 : t_swapmmu(1); }
static void hw_end(char old) { if (!old) t_swapmmu(old); }

static struct state *st(u8 *dce) { return (struct state *)R32(dce + dCtlStorage); }

static void set_clut(struct state *s, int i, u8 r, u8 g, u8 b)
{
	if (s->luminance) {
		u8 l = (u8)(((u32)r * 30 + (u32)g * 59 + (u32)b * 11) / 100);
		r = g = b = l;
	}
	s->clut[i * 3] = r;
	s->clut[i * 3 + 1] = g;
	s->clut[i * 3 + 2] = b;
	u32 base = s->slot_base;	/* read before the swap: s is a 24-bit pointer */
	char old = hw_begin();
	R32(base + DAFB + LUT_INDEX) = i;
	R32(base + DAFB + LUT_DATA) = r;
	R32(base + DAFB + LUT_DATA) = g;
	R32(base + DAFB + LUT_DATA) = b;
	hw_end(old);
}

static void gray_page(struct state *s)
{
	/* 50% dither of indices 0 and 255 (white and black in every Mac CLUT) */
	u32 fb = s->slot_base + FB_OFFSET;
	char old = hw_begin();
	for (int y = 0; y < HEIGHT; y++) {
		u32 pat = (y & 1) ? 0x00ff00ff : 0xff00ff00;
		volatile u32 *p = (volatile u32 *)(fb + y * ROWBYTES);
		for (int x = 0; x < WIDTH / 4; x++)
			p[x] = pat;
	}
	hw_end(old);
}

static void set_irq(struct state *s, int on)
{
	u32 base = s->slot_base;
	char old = hw_begin();
	/*
	 * Clear before enabling: besides dropping a stale VBL, this makes the
	 * card deassert /NMRQ once. QEMU's VIA2 model (mac_via.c, mos6522.c)
	 * starts the slot line "low" and only sees a falling edge after it
	 * went high, so without this the first VBL is lost and none follow.
	 */
	R32(base + DAFB + INTR_CLEAR) = 0;
	R32(base + DAFB + INTR_MASK) = on ? INTR_VBL : 0;
	hw_end(old);
	s->irq_disabled = !on;
}

short drv_open(u8 *pb, u8 *dce)
{
	if (R32(dce + dCtlStorage))
		return noErr;			/* already open */
	struct state *s = t_newptr_sys_clear(sizeof(struct state));
	if (!s)
		return memFullErr;
	s->slot = R8(dce + dCtlSlot);
	s->slot_base = 0xf0000000u | ((u32)s->slot << 24);
	s->def_mode = MODE_8BPP;
	R32(dce + dCtlStorage) = (u32)s;
	for (int i = 0; i < 256; i++)		/* gray ramp, index 0 = white */
		set_clut(s, i, 255 - i, 255 - i, 255 - i);
	gray_page(s);
	/* VBL interrupt through the Slot Manager's slot queue */
	s->sq[1] = (6 << 16) | 0;		/* qType sIQType, sqPrio 0 */
	s->sq[2] = isr_addr();
	s->sq[3] = s->slot_base;
#ifndef NO_VBL
	if (t_sintinstall(s->sq, s->slot) == noErr)
		set_irq(s, 1);
#endif
	return noErr;
}

short drv_close(u8 *pb, u8 *dce)
{
	struct state *s = st(dce);
	if (s) {
		set_irq(s, 0);
		t_sintremove(s->sq, s->slot);
		t_disposeptr(s);
		R32(dce + dCtlStorage) = 0;
	}
	return noErr;
}

static void entries(struct state *s, u8 *rec, int set)
{
	u8 *table = (u8 *)R32(rec);
	s16 start = (s16)R16(rec + 4);
	s16 count = (s16)R16(rec + 6);
	for (int i = 0; i <= count; i++) {
		u8 *cs = table + i * 8;
		int idx = start == -1 ? (R16(cs) & 0xff) : (start + i) & 0xff;
		if (set) {
			set_clut(s, idx, R8(cs + 2), R8(cs + 4), R8(cs + 6));
		} else {
			if (start != -1)
				R16(cs) = idx;
			R16(cs + 2) = s->clut[idx * 3] * 0x0101;
			R16(cs + 4) = s->clut[idx * 3 + 1] * 0x0101;
			R16(cs + 6) = s->clut[idx * 3 + 2] * 0x0101;
		}
	}
}

short drv_control(u8 *pb, u8 *dce)
{
	struct state *s = st(dce);
	u8 *p = (u8 *)R32(pb + csParam);
	if (!s)
		return controlErr;
	switch (R16(pb + csCode)) {
	case cscKillIO:
		return noErr;
	case cscReset:
		R16(p) = MODE_8BPP;		/* VDPageInfo csMode */
		R16(p + 6) = 0;			/* csPage */
		R32(p + 8) = s->slot_base + FB_OFFSET;	/* csBaseAddr */
		gray_page(s);
		return noErr;
	case cscSetMode:
		if (R16(p) != MODE_8BPP || R16(p + 6) != 0)
			return controlErr;
		R32(p + 8) = s->slot_base + FB_OFFSET;
		return noErr;
	case cscSetEntries:
		if (R32(p) == 0)
			return controlErr;
		entries(s, p, 1);
		return noErr;
	case cscSetGamma:
		return noErr;			/* linear gamma only */
	case cscGrayPage:
		if (R16(p + 6) != 0)
			return controlErr;
		gray_page(s);
		return noErr;
	case cscSetGray:
		s->luminance = R8(p) != 0;
		return noErr;
	case cscSetInterrupt:
		set_irq(s, R8(p) == 0);
		return noErr;
	case cscSetDefaultMode:
		s->def_mode = R8(p);
		return noErr;
	default:
		return controlErr;
	}
}

short drv_status(u8 *pb, u8 *dce)
{
	struct state *s = st(dce);
	u8 *p = (u8 *)R32(pb + csParam);
	if (!s)
		return statusErr;
	switch (R16(pb + csCode)) {
	case cscGetMode:
		R16(p) = MODE_8BPP;
		R16(p + 6) = 0;
		R32(p + 8) = s->slot_base + FB_OFFSET;
		return noErr;
	case cscGetEntries:
		if (R32(p) == 0)
			return statusErr;
		entries(s, p, 0);
		return noErr;
	case cscGetPages:
		R16(p + 6) = 1;
		return noErr;
	case cscGetBaseAddr:
		if (R16(p + 6) != 0)
			return statusErr;
		R32(p + 8) = s->slot_base + FB_OFFSET;
		return noErr;
	case cscGetGray:
		R8(p) = s->luminance;
		return noErr;
	case cscGetInterrupt:
		R8(p) = s->irq_disabled;
		return noErr;
	case cscGetDefaultMode:
		R8(p) = s->def_mode;
		return noErr;
	default:
		return statusErr;
	}
}
