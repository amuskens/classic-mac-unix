/* Indexed folder artwork. Each badge is drawn at its native size so that
 * fine outlines survive both icon and list views. */
#ifndef DESK_FOLDERMARKS_H
#define DESK_FOLDERMARKS_H
#include "gfx.h"

typedef struct {
    const char *name;
    const char *large[16];
    const char *small[8];
} FolderMark;

static const FolderMark marks[] = {
    {"Applications",
     {
	 "......kk..kk......",
	 ".....krrkkyyk.....",
	 ".....krrkyyyk.....",
	 "......kkkwwk......",
	 ".....kyykkwk......",
	 ".....kyykkwwk.....",
	 "....kyyk..kwk.....",
	 "....kyyk..kwwk....",
	 ".kkkkkkkkkkkkkkkk.",
	 "kwwwwwwwwwwwwwwwwk",
	 "kbbbbbbbbbbbbbbbbk",
	 ".kkkkkkkkkkkkkkkk.",
	 "..kwk........kwk..",
	 ".kwk.........kbbk.",
	 ".kk...........kbk.",
	 ".k.............kk.",
     },
     {
	 "...kk.kk..",
	 "...kykwk..",
	 "...kykwk..",
	 "..kyk.kwk.",
	 ".kkkkkkkk.",
	 "kwwwwwwwwk",
	 ".kk....kk.",
	 "kk......kk",
     }},
    {"Library",
     {
	 ".....kkkk.........",
	 ".kkkkkwwk..kkk....",
	 ".krwkkggk.kwwk....",
	 ".krrkkggk.kbybk...",
	 ".kyykkwwk.kbbbk...",
	 ".krrkkggk..kbbk...",
	 ".krrkkggk..kbbbk..",
	 ".krrkkggk..kbbbk..",
	 ".krrkkggk...kbbk..",
	 ".krrkkggk...kbbbk.",
	 ".krrkkggk...kbbbk.",
	 ".kyykkwwk....kyyk.",
	 ".krrkkggk....kbbbk",
	 ".krrkkggk....kbbbk",
	 ".kkkkkkkk.....kkk.",
	 "..................",
     },
     {
	 "...kk.kk..",
	 "kkkggkbbk.",
	 "krkwwkbbk.",
	 "kykggkkbk.",
	 "krkggkkbbk",
	 "krkggkkbbk",
	 "kykwwk.kyk",
	 "kkkkkk.kkk",
     }},
    {"Users",
     {
	 "..........kkkk....",
	 "....kkk..kwwwwk...",
	 "...kwwwkkkwwwwk...",
	 "..kwwwwwkkwwwsk...",
	 "..kwwwwskkwwssk...",
	 "..kwwwssk.kssk....",
	 "...kwssk..kkkk....",
	 "....kkk..kggggkk..",
	 "...kwwwkkgggggggk.",
	 ".kkbbbbbkggggggggk",
	 "kbbbbbbbbkkggggggk",
	 "kbwwbbbbbbkggggggk",
	 "kbwbbbbbbbkggggggk",
	 "kbbbbbbbbbbkkkkkkk",
	 "kbbbbbbbbbbk......",
	 ".kkkkkkkkkk.......",
     },
     {
	 "......kk..",
	 "..kk.kwwk.",
	 ".kwwkkwwk.",
	 ".kwwk.kk..",
	 "..kk.kggkk",
	 ".kbbkkgggk",
	 "kbbbbkkkkk",
	 "kkkkkk....",
     }},
    {"System",
     {
	 ".......kkkk.......",
	 "...kk..kwwk..kk...",
	 "..kwwkkkwwkkkwwk..",
	 "..kwsssssssssssk..",
	 "...kwsskkkksssk...",
	 "...kwskwwwwkssk...",
	 ".kkkwskw..wkskkk..",
	 ".kwwssk....kssswk.",
	 ".kwsssk....kssssk.",
	 ".kkkssk....kskkk..",
	 "...ksskwwwwkssk...",
	 "...kwsskkkksssk...",
	 "..kwsssssssssssk..",
	 "..ksskkksskkkssk..",
	 "...kk..kssk..kk...",
	 ".......kkkk.......",
     },
     {
	 "....kk....",
	 ".kkkwwkkk.",
	 ".ksskkssk.",
	 "kkwk..kskk",
	 "kssk..kssk",
	 ".ksskkssk.",
	 ".kkksskkk.",
	 "....kk....",
     }},
};

/* Soft periwinkle stipple, with a folded tab and a one-pixel bevel. */
static void native_folder(Surface *s, int x, int y, int small)
{
	int w = small ? 16 : 32, top = y + (small ? 5 : 12), h = small ? 10 : 19;
	int tab = small ? 2 : 4;
	int sky = gfx_screen_bits == 1 ? C_WHITE : palette_nearest(204, 204, 255);
	int edge = gfx_screen_bits == 1 ? C_WHITE : palette_nearest(153, 153, 204);
	for (int k = 0; k < tab; k++) {
		int l = x+tab-k, r = x+tab*3+k;
		gfx_hline(s, l, r, top-tab+k, k ? sky : C_BLACK);
		gfx_hline(s, l, l+1, top-tab+k, C_BLACK);
		gfx_hline(s, r-1, r, top-tab+k, C_BLACK);
	}
	box(s, x, top, w-1, h, sky);
	for (int j = 1; j < h-2; j++)
		for (int k = 1+(j&1); k < w-3; k += 2)
			if (rect_contains(s->clip, x+k, top+j))
				s->pix[(top+j)*s->stride+x+k] = C_WHITE;
	gfx_hline(s, x+1, x+w-2, top+1, C_WHITE);
	gfx_vline(s, x+w-3, top+2, top+h-1, edge);
	gfx_hline(s, x+1, x+w-2, top+h-2, edge);
}

static void folder_badge(Surface *s, const char *name, int x, int y, int small, int selected)
{
	const FolderMark *m = NULL;
	for (unsigned j = 0; j < sizeof marks / sizeof marks[0]; j++)
		if (!strcmp(marks[j].name, name)) {
			m = marks + j;
			break;
		}
	if (!m) return;
	uint8_t colors[] = {C_BLACK,    C_WHITE,
			    C_GRAY3, palette_nearest(51, 102, 204),
			    palette_nearest(204, 51, 51), palette_nearest(255, 204, 51),
			    palette_nearest(51, 153, 153)};
	if (gfx_screen_bits == 1)
		for (unsigned j = 0; j < sizeof colors; j++)
			colors[j] = j == 0 ? C_BLACK : C_WHITE;
	if (selected)
		for (unsigned j = 0; j < sizeof colors; j++) colors[j] = shade_icon(colors[j]);
	gfx_picture(s, x + (small ? 3 : 7), y + (small ? 6 : 13), small ? m->small : m->large,
		    small ? 8 : 16, "kwsbryg", colors);
}
#endif
