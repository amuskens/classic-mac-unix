/* Fourteen-pixel menu glyphs. The outline follows the row highlight. */
static void panel_icon(Surface *s, int cmd, int x, int y, int on)
{
	static const char *const mac[] = {
		"..kkkkkkkkkk..", "..kwwwwwwwwk..", "..kwkkkkkkwk..", "..kwkbbbbkwk..",
		"..kwkbwbwkwk..", "..kwkbbbbkwk..", "..kwkwwwwkwk..", "..kwkkkkkkwk..",
		"..kwwwwwwwwk..", "..kwgwwkkkwk..", "..kwrwwwwwdk..", "..kddddddddk..",
		"..kkkkkkkkkk..", "...kkkkkkkk..."};
	static const char *const pattern[] = {
		"..............", "kkkkkkkkkkkkkk", "kbbbyybbbbbbbk", "kbbyyyybbbbbbk",
		"kbbyyyybbbbbbk", "kbbbyybbbwwbbk", "kbbbwbbbwwwwbk", "kbbwwwbwwggwwk",
		"kbwwggwwgggggk", "kwwgggggggdddk", "kgggggdddddbbk", "kggddddbbbbbbk",
		"kkkkkkkkkkkkkk", ".............."};
	static const char *const users[] = {
		"....kkk.......", "...kyyyk..kkk.", "..kyyyyrkkyyyk", "..kyyyyrkkyyrk",
		"..kyyyyrkkyyrk", "...krrrk..kkk.", "....kkk..kgggk", "..kkbbbkkggggk",
		".kbwbbbbbkgdgk", "kbwbbbbbbbkddk", "kbbbbbbbbdkkkk", "kbbbbbbbddk...",
		"kdddddddddk...", ".kkkkkkkkk...."};
	static const char *const access[] = {
		".....kkkk.....", "....kbbbbk....", "...kbbwwbbk...", "..kbbbwwbbbk..",
		".kbwwwwwwwwbk.", ".kbbbbwwbbbbk.", ".kbbbbwwbbbbk.", ".kbbbbwwbbbbk.",
		".kbbbwwwwbbbk.", ".kbbwbbbbwbbk.", "..kbwbbbwbbk..", "...kbbbbbbk...",
		"....kkkkkk....", ".............."};
	static const char *const snapshots[] = {
		"...kkkkkkkkkkk", "...kwwwwwwwwwk", ".kkkkkkkkkkkwk", ".kwwwwwwwwwkwk",
		"kkkkkkkkkkwkwk", "kbbbbbbbbkwkwk", "kbwwwwwbbkwkwk", "kbwbbbwbbkwkkk",
		"kbwbbwwbbkwk..", "kbwbbbbbbkkk..", "kbbwwwwbbk....", "kbbbbbbbbk....",
		"kwwwwwwwwk....", "kkkkkkkkkk...."};
	static const char *const remote[] = {
		"kkkkkkkkkkkkk.", "kwwwwwwwwwwwk.", "kwbbbbbbbbbwk.", "kwbwbbbbbbbwk.",
		"kwbwwbbbbbbwk.", "kwbwwwbbbbbwk.", "kwbwwwwbbbbwk.", "kwbwwwwwbbbwk.",
		"kwbwwwwwwwbwk.", "kwwwwkwkwwwwk.", "kkkkkkkwkkkkk.", "....kdkkwk....",
		"..kkkkkkkwk...", ".........k...."};
	const char *const *rows = cmd == CMD_BOX ? mac : cmd == F_PATTERNS ? pattern :
		cmd == CMD_USERS ? users : cmd == F_ACCESS ? access :
		cmd == CMD_SNAPSHOTS ? snapshots : remote;
	uint8_t ink = on ? C_WHITE : C_BLACK, paper = on ? C_BLACK : C_WHITE;
	uint8_t colors[] = {ink, paper, C_BLUE, C_GRAY3, 185, C_RED, 5};
	if (gfx_screen_bits == 1) {
		colors[2] = colors[3] = colors[5] = ink;
		colors[4] = colors[6] = paper;
	}
	gfx_picture(s, x, y, rows, 14, "kwbdgry", colors);
}
