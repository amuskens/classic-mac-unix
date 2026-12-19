/* Native 16 and 32 pixel device artwork. Black outlines carry the shape
 * even when a monochrome display cannot show the accent colors. */
static void compact_icon(Surface *s, int x, int y, int small)
{
	static const char *const large[] = {
		"..kkkkkkkkkkkkkkkkkkkk..",
		".kwwwwwwwwwwwwwwwwwwwwk.",
		"kwppppppppppppppppppppdk",
		"kwpddddddddddddddddddpmk",
		"kwpdkkkkkkkkkkkkkkkkwpmk",
		"kwpkdbbbbbbbbbbbbbbkwpmk",
		"kwpkbwwwwwwwwwwwwwbkwpmk",
		"kwpkbwllllllllllllbkwpmk",
		"kwpkbwllllllllllllbkwpmk",
		"kwpkbwllllllllllllbkwpmk",
		"kwpkbwllllllllllllbkwpmk",
		"kwpkbwllllllllllllbkwpmk",
		"kwpkbwllllllllllllbkwpmk",
		"kwpkbwllllllllllllbkwpmk",
		"kwpkblllllllllllllbkwpmk",
		"kwpkbbbbbbbbbbbbbbbkwpmk",
		"kwpmkkkkkkkkkkkkkkkwwpmk",
		"kwppwwwwwwwwwwwwwwwwppmk",
		"kwppppppppppppppppppppmk",
		"kwpppppppddddddddddddpmk",
		"kwpppppppkkkkkkkkkkkkpmk",
		"kwpppppppwwwwwwwwwwwwpmk",
		"kwpwwwppppppppppppppppmk",
		"kwpwbmppppppppppppppppmk",
		"kwpmmmppppppppppppppppmk",
		"kwppppppppppppppppppppmk",
		"kmmmmmmmmmmmmmmmmmmmmmdk",
		".kkkkkkkkkkkkkkkkkkkkkk.",
		"..kddddddddddddddddddk..",
		"..kmmmmmmmmmmmmmmmmmdk..",
		"..kpppppppppppppppppmk..",
		"...kkkkkkkkkkkkkkkkkk...",
	};
	static const char *const little[] = {
		".kkkkkkkkkk.", "kwwwwwwwwwwk", "kwkkkkkkkkmk", "kwkblllllkmk",
		"kwkllllllkmk", "kwkllllllkmk", "kwkllllllkmk", "kwkkkkkkkkmk",
		"kwpwwwwwwpmk", "kwpppkkkkkmk", "kwpppwwwwpmk", "kwbpppppppmk",
		"kmmmmmmmmmdk", ".kkkkkkkkkk.", ".kmmmmmmmdk.", "..kkkkkkkk..",
	};
	uint8_t ink[] = {C_BLACK, C_WHITE, C_GRAY1, C_GRAY3, C_GRAY5,
	                 palette_nearest(51, 102, 153), palette_nearest(153, 204, 255)};
	if (gfx_screen_bits == 1) {
		ink[2] = ink[3] = ink[6] = C_WHITE;
		ink[4] = ink[5] = C_BLACK;
	}
	gfx_picture(s, x+(small ? 2 : 4), y, small ? little : large, small ? 16 : 32, "kwpmdbl", ink);
}

static void device_icon(Surface *s, int badge, int x, int y, int small)
{
	int u = small ? 1 : 2, w = 16*u;
	int blue = gfx_screen_bits == 1 ? C_WHITE : C_FACE2;
	int pale = gfx_screen_bits == 1 ? C_WHITE : C_GRAY2;
	int mid = gfx_screen_bits == 1 ? C_WHITE : C_GRAY3;
	int cx = x + w/2, cy = y + w/2;
	switch (badge) {
	case B_COMPUTER:
		compact_icon(s, x, y, small);
		break;
	case B_NETWORK:
	case B_SERVER:
		if (badge == B_NETWORK) {
			for (int k = 0; k < 2; k++) {
				int a = x+k*9*u;
				if (!small) compact_icon(s, a-1, y+2, 1);
				else {
					box(s, a, y+2, 7, 7, pale);
					box(s, a+1, y+3, 5, 4, blue);
				}
				gfx_vline(s, a+3*u, y+9*u, y+12*u, C_BLACK);
				gfx_vline(s, a+3*u+1, y+9*u, y+12*u, C_GRAY5);
			}
		} else {
			box(s, x+2*u, y+u, 12*u, 9*u, mid);
			for (int k = 2; k <= 6; k += 4) {
				box(s, x+3*u, y+k*u, 10*u, 3*u, C_WHITE);
				gfx_hline(s, x+4*u, x+8*u, y+k*u+1, C_BLACK);
				gfx_hline(s, x+10*u, x+12*u, y+k*u+1, C_BLUE);
			}
			gfx_vline(s, cx, y+10*u, y+12*u, C_BLACK);
		}
		box(s, x, y+12*u, w, 2*u, blue);
		box(s, cx-2*u, y+11*u, 4*u, 4*u, C_WHITE);
		break;
	case B_CD:
		gfx_disc(s, cx, cy, 7*u, pale);
		if (!small) {
			/* Two bands of spectral reflections across the silver surface. */
			uint8_t bands[] = {C_WHITE, C_FACE1, C_RED, C_BAR, C_FACE2, C_WHITE};
			for (int j = 0; j < 6; j++)
				for (int sign = -1; sign <= 1; sign += 2)
					gfx_line(s, cx, cy, cx+sign*(6+j), cy+sign*(12-j),
					         gfx_screen_bits == 1 ? C_WHITE : bands[j]);
			gfx_circle(s, cx, cy, 13, C_WHITE);
			gfx_circle(s, cx, cy, 12, C_GRAY3);
		}
		gfx_circle(s, cx, cy, 7*u, C_BLACK);
		gfx_disc(s, cx, cy, 3*u, C_WHITE);
		gfx_circle(s, cx, cy, 3*u, C_GRAY5);
		gfx_disc(s, cx, cy, u, mid);
		gfx_circle(s, cx, cy, u, C_BLACK);
		break;
	case B_FLOPPY:
		box(s, x+u, y+u, 14*u, 14*u, blue);
		box(s, x+4*u, y+u, 8*u, 6*u, mid);
		box(s, x+9*u, y+2*u, 2*u, 4*u, C_BLACK);
		box(s, x+3*u, y+8*u, 10*u, 7*u, C_WHITE);
		for (int k = 10; k < 14; k += 2)
			gfx_hline(s, x+4*u, x+12*u, y+k*u, C_GRAY5);
		break;
	default:
		for (int j = 0; j < 5*u; j++)
			gfx_hline(s, x+3*u-j/2, x+13*u+j/2, y+3*u+j, j ? pale : C_BLACK);
		gfx_line(s, x+3*u, y+3*u, x, cy, C_BLACK);
		gfx_line(s, x+13*u-1, y+3*u, x+w-1, cy, C_BLACK);
		box(s, x, cy, w, 6*u, mid);
		gfx_hline(s, x+1, x+w-1, cy+1, C_WHITE);
		gfx_vline(s, x+1, cy+1, cy+6*u-1, C_WHITE);
		gfx_hline(s, x+1, x+w-1, cy+6*u-2, C_GRAY5);
		gfx_vline(s, x+w-2, cy+2, cy+6*u-1, C_GRAY5);
		gfx_hline(s, x+2*u, x+w-2*u, cy+3*u, C_GRAY5);
		gfx_hline(s, x+2*u, x+w-2*u, cy+3*u+1, C_WHITE);
		box(s, x+11*u, cy+2*u, 3*u, 2*u, colors[4]);
		if (!small) {
			gfx_hline(s, x+7, x+25, y+7, C_WHITE);
			gfx_line(s, x+6, y+8, x+2, cy-1, C_WHITE);
			gfx_line(s, x+25, y+8, x+29, cy-1, C_GRAY4);
			if (badge == B_SCSI)
				for (int k = 0; k < 5; k++)
					gfx_line(s, x+8+k*2, y+10, x+7+k*2, y+13, C_GRAY5);
		}
	}
}

/* Cache only shades actually used. Mac resources can use any palette
 * index, so those icons use their own mask directly. */
static uint8_t shade_icon(uint8_t c)
{
	static uint8_t darker[256];
	if (gfx_screen_bits == 1) return C_BLACK;
	if (!darker[c]) {
		const uint8_t *rgb = desk_palette[c];
		darker[c] = palette_nearest(rgb[0]/2, rgb[1]/2, rgb[2]/2);
	}
	return darker[c];
}
