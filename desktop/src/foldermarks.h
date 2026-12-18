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

static int special_folder(Surface *s, const char *name, int x, int y, int small)
{
	const FolderMark *m = NULL;
	for (unsigned j = 0; j < sizeof marks / sizeof marks[0]; j++)
		if (!strcmp(marks[j].name, name)) {
			m = marks + j;
			break;
		}
	if (!m)
		return 0;
	uint8_t colors[] = {palette_nearest(0, 51, 102),    C_WHITE,
			    palette_nearest(153, 170, 187), palette_nearest(51, 102, 204),
			    palette_nearest(255, 102, 102), palette_nearest(255, 204, 51),
			    palette_nearest(51, 204, 153)};
	int width = small ? 16 : 32, top = y + (small ? 5 : 9), bottom = y + (small ? 15 : 30);
	int sky = palette_nearest(153, 204, 255), light = palette_nearest(204, 255, 255);
	int shadow = palette_nearest(51, 102, 153);
	if (gfx_screen_bits == 1) {
		sky = light = shadow = C_WHITE;
		for (unsigned j = 0; j < sizeof colors; j++)
			colors[j] = j == 0 ? C_BLACK : C_WHITE;
	}
	box(s, x + 1, y + (small ? 1 : 2), small ? 7 : 13, small ? 6 : 9, light);
	box(s, x + 1, y + (small ? 3 : 5), width - 2, small ? 5 : 8, sky);
	gfx_hline(s, x + 2, x + (small ? 7 : 13), y + (small ? 3 : 5), light);
	box(s, x, top, width, bottom - top, sky);
	gfx_hline(s, x + 1, x + width - 1, top + 1, C_WHITE);
	gfx_vline(s, x + 1, top + 2, bottom - 1, light);
	gfx_vline(s, x + width - 2, top + 2, bottom - 1, shadow);
	gfx_hline(s, x + 1, x + width - 1, bottom - 2, shadow);
	gfx_picture(s, x + (small ? 3 : 7), top + (small ? 1 : 2), small ? m->small : m->large,
		    small ? 8 : 16, "kwsbryg", colors);
	return 1;
}
#endif
