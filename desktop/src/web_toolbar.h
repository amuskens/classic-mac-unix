/* Expedition toolbar artwork, adapted to 16x16 native pixels from
 * docs/branding/concepts/expedition-buttons-v1.png (ImageGen design).
 * Kept inline with the view: no image decoder, allocation or file access. */
#ifndef DESK_WEB_TOOLBAR_H
#define DESK_WEB_TOOLBAR_H

enum { WEB_ICON_BACK, WEB_ICON_FORWARD, WEB_ICON_RELOAD, WEB_ICON_HOME, WEB_ICON_STOP };

static void web_toolbar_button(Surface *s, Rect r, int icon, int down, int dim)
{
	static const char *const back[] = {
		"                ",
		"       k        ",
		"      klk       ",
		"     kllk       ",
		"    kllbk       ",
		"   kllbbkkkkkk  ",
		"  kllbbbbbbbbk  ",
		" kllbbbbbbbbbk  ",
		"  klbbbbbbbbbk  ",
		"   kbbbbkkkkkk  ",
		"    kbbbk       ",
		"     kbbk       ",
		"      kbk       ",
		"       k        ",
		"                ",
		"                "};
	static const char *const forward[] = {
		"                ",
		"        k       ",
		"       klk      ",
		"       kllk     ",
		"       kbllk    ",
		"  kkkkkkbbllk   ",
		"  kbbbbbbbbllk  ",
		"  kbbbbbbbbbllk ",
		"  kbbbbbbbbblk  ",
		"  kkkkkkbbbbk   ",
		"       kbbbk    ",
		"       kbbk     ",
		"       kbk      ",
		"        k       ",
		"                ",
		"                "};
	static const char *const reload[] = {
		"                ",
		"     kkkkkk     ",
		"    kllllllk   k",
		"   kllkkkkbbk kk",
		"  kllk    kbbkbk",
		" kllk      kkbbk",
		" klk       kbbbk",
		" klk      kbbbbk",
		" klk     kkkkkkk",
		" klk            ",
		" klbk           ",
		"  kbbk    kb    ",
		"   kbbkkkkbbk   ",
		"    kbbbbbbk    ",
		"     kkkkkk     ",
		"                "};
	static const char *const home[] = {
		"                ",
		"           kkk  ",
		"        k  kgk  ",
		"       kbk kgk  ",
		"      klbbkkgk  ",
		"     klbbbbkgk  ",
		"    klbbbbbbk   ",
		"   bbbbbbbbbbb  ",
		" kkkkkkkkkkkkkkk",
		"   kccccccccck  ",
		"   kckkcckgkck  ",
		"   kckkcckgkck  ",
		"   kccccckgkck  ",
		"   kccccckgkck  ",
		"   kkkkkkkkkkk  ",
		"                "};
	static const char *const stop[] = {
		"                ",
		"     kkkkkk     ",
		"    krrrrrrk    ",
		"   kwrrrrrrrk   ",
		"  kwrrrrrrrrrk  ",
		" kwrrwwwwwwrrrk ",
		" krrrwwwwwwrrrk ",
		" krrrwwwwwwrrrk ",
		" krrrwwwwwwrrrk ",
		" krrrwwwwwwrrrk ",
		" krrrwwwwwwrrdk ",
		"  krrrrrrrrrdk  ",
		"   krrrrrrrdk   ",
		"    krrrrrrk    ",
		"     kkkkkk     ",
		"                "};
	const char *const *art[] = {back, forward, reload, home, stop};
	static const char keys[] = "kblrdwcg";
	int mono = gfx_screen_bits == 1;
	down = down && !dim;
	uint8_t face = mono ? C_WHITE : down ? C_GRAY3 : C_GRAY2;
	uint8_t ink = dim && !mono ? C_GRAY4 : C_BLACK;
	uint8_t light = down ? (mono ? C_BLACK : C_GRAY4) : C_WHITE;
	uint8_t shadow = down ? C_WHITE : (mono ? C_BLACK : C_GRAY4);
	gfx_fill(s, r, face);
	gfx_frame(s, r, ink);
	gfx_hline(s, r.x0+1, r.x1-1, r.y0+1, light);
	gfx_vline(s, r.x0+1, r.y0+1, r.y1-1, light);
	gfx_hline(s, r.x0+1, r.x1-1, r.y1-2, shadow);
	gfx_vline(s, r.x1-2, r.y0+1, r.y1-1, shadow);
	/* Classic palette: dark red, cream and bronze. */
	const uint8_t color[] = {C_BLACK, C_BLUE, C_FACE2, C_RED, 107, C_WHITE, 1, 94};
	const uint8_t gray[] = {C_GRAY4, C_GRAY3, C_GRAY1, C_GRAY3, C_GRAY4, C_GRAY1, C_GRAY2, C_GRAY4};
	const uint8_t bw[] = {C_BLACK, C_BLACK, C_WHITE, C_BLACK, C_BLACK, C_WHITE, C_WHITE, C_BLACK};
	const uint8_t *colors = mono ? bw : dim ? gray : color;
	int left = (r.x0+r.x1-16)/2 + down, top = (r.y0+r.y1-16)/2 + down;
	for (int y = 0; y < 16; y++)
		for (int x = 0; x < 16; x++) {
			char key = art[icon][y][x];
			const char *at = strchr(keys, key);
			if (!at) continue;
			uint8_t c = colors[at - keys];
			/* Dither coloured fills at one bit; fade the whole disabled glyph. */
			if (mono && ((x+y)&1) && (dim || key == 'b' || key == 'r')) c = C_WHITE;
			gfx_fill(s, rect_make(left+x, top+y, 1, 1), c);
		}
}
#endif
