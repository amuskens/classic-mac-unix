/* System 7.5.3 small Control Panels icons. The face and slider follow
 * Monitors and Sound. MacTCP has its slider on the left. */
static void panel_icon(Surface *s, int cmd, int x, int y, int on)
{
	static const char *const network[] = {
		"       dkd    ",
		" d   gkacakg  ",
		" d   kaaaack  ",
		" d  kaagkkkkkk",
		" d  kaaccaagk ",
		" d kkkkkkggcg ",
		"  k kgcgccck  ",
		"kkk  gkccckg  ",
		" d     dkd    ",
		" d      k     ",
		" d     kpk    ",
		" d     kkk    ",
		" d pggdkkddggp",
		"   gddk   dddd"};
	static const char *const monitor[] = {
		"              ",
		"   kkkkkkkkk  ",
		"  kpppppppppk ",
		"  kpgdddddwpk ",
		"  kpdwwwwwwpk ",
		"  kpdwwwwwwpk ",
		"  kpdwwwwwwpk ",
		"  kpwwwwwwwpk ",
		"  kpppppppppk ",
		"   kkkkkkkkk  "};
	static const char *const dock[] = {
		"     kkkk     ",
		"     krwk     ",
		"     krrk     ",
		"     kkkk     ",
		" kkkk    kkkk ",
		" kcwk    klwk ",
		" kcck    kllk ",
		"kkkkkkkkkkkkkk",
		" kwppppppppdk ",
		"  kkkkkkkkkk  "};
	static const char *const mission[] = {
		" kkkkkk kkkkk ",
		" kwwwwk kwwwk ",
		" kcccck klllk ",
		" kcccck klllk ",
		" kkkkkkkkkkkk ",
		"    kwwwwk    ",
		"    kkkkkk    ",
		"    kwpppk    ",
		"    kppprk    ",
		"    kkkkkk    "};
	static const char *const startup_disk[] = {
		"              ",
		"      kk      ",
		"     kcck     ",
		"    kcccck    ",
		"   kkkcckkk   ",
		"  kwpkcckpwk  ",
		" kkkkkkkkkkkk ",
		" kwrwwwwwwwpk ",
		" kpppppppppgk ",
		"  kkkkkkkkkk  "};
	static const char *const mac[] = {
		"              ",
		"  kkkkkkkkkk  ",
		"  kppppppppk  ",
		"  kpkkkkkkpk  ",
		"  kpkwllwkpk  ",
		"  kpkwllwkpk  ",
		"  kpkkkkkkpk  ",
		"  kprppkkkpk  ",
		"  kggggggggk  ",
		"   kkkkkkkk   "};
	static const char *const pattern[] = {
		"              ",
		" kkkkkkkkk    ",
		" kwmwmwmwk    ",
		" kmwmwmwmkkkk ",
		" kwmwmwmwkpdk ",
		" kmwmwmwmkdpk ",
		" kwmwmwmwkpdk ",
		"  kkkkkkkkdpk ",
		"    kdpdpdpdk ",
		"    kkkkkkkkk "};
	static const char *const sound[] = {
		"     k    k   ",
		"    kb  k  k  ",
		"   kbl  k  k  ",
		" kkbww   k  k ",
		" kwwwl   k  k ",
		" kmmll   k  k ",
		" kkbmm   k  k ",
		"   kbb  k  k  ",
		"    kb  k  k  ",
		"     k    k   "};
	static const char *const users[] = {
		"   kkk   kk   ",
		"  kpppk kppk  ",
		"  kppgk kpgk  ",
		"  kppgk  kk   ",
		"   kkk  kcck  ",
		"  kpppkkaaaak ",
		" kwwwwwkggggk ",
		" kwwwwlk kkkk ",
		" klllllmk     ",
		" kkkkkkkk     "};
	static const char *const access[] = {
		"      kk      ",
		"     kwwk     ",
		"      kk      ",
		"     k        ",
		"    kkkkk     ",
		"   k k        ",
		"  k  kkkkk    ",
		"  k     k k   ",
		"   k   k  kkk ",
		"    kkk       "};
	static const char *const snapshots[] = {
		"              ",
		"     kkkkkkkk ",
		"     kppppppk ",
		"   kkkkkkkkkk ",
		"   kppppppkpk ",
		" kkkkkkkkkkkk ",
		" kwwwwwwkpk   ",
		" kwmwwlwkkk   ",
		" kwlmllwk     ",
		" kkkkkkkk     "};
	static const char *const remote[] = {
		"              ",
		" kkkkkk       ",
		" kwwllk       ",
		" kwwllk       ",
		" kkkkkk       ",
		"   k          ",
		"   k   kkkkkk ",
		"   k   kcaack ",
		"   kkkkkcaack ",
		"       kkkkkk "};
	static const char *const energy[] = {
		"     kkkk     ",
		"    kyyyyk    ",
		"   kyywyyyk   ",
		"   kywyyyyk   ",
		"   kyyyyyyk   ",
		"    kyyyyk    ",
		"     kddk     ",
		"     kggk     ",
		"     kddk     ",
		"      kk      "};
	static const char *const region[] = {
		"    kkkkkk    ",
		"  kkooeeookk  ",
		" koeeeeeooook ",
		" kooeeeeooeek ",
		"koooooeeoeeeok",
		"kooooooooeeeok",
		" kooooooooeek ",
		" kooooeoooook ",
		"  kkoeeoookk  ",
		"    kkkkkk    "};
	static const char *const apple_menu[] = {
		" kkkkkkkkkkkk ",
		" kwwewwwwwwwk ",
		" kwrrrwwwwwwk ",
		" kwrrrwwwwwwk ",
		" kkkkkkkkkkkk ",
		" kwddddddwwwk ",
		" kwwwwwwwwwwk ",
		" kwdddddddwwk ",
		" kwwwwwwwwwwk ",
		" kkkkkkkkkkkk "};
	static const char *const sharing[] = {
		" kkkk         ",
		"kllllkkkkkkk  ",
		"klllllllllllk ",
		"kwwwwwwwwwwwk ",
		"kwlllllllllwk ",
		"kwlllllllllwk ",
		"kkkkkkkkkkkkk ",
		"      k       ",
		"  kkkkkkkkk   ",
		"  k       k   "};
	static const char *const printers[] = {
		"    kkkkkk    ",
		"    kwwwwk    ",
		"    kwddwk    ",
		" kkkkkkkkkkkk ",
		" kppppppppppk ",
		" kppppppppeek ",
		" kkkkkkkkkkkk ",
		"  kwwwwwwwwk  ",
		"  kwddddddwk  ",
		"  kkkkkkkkkk  "};
	static const char *const appearance[] = {
		" kkkkkkkkkkkk ",
		" kwkppppppppk ",
		" kkkkkkkkkkkk ",
		" kwwwwwwwwwwk ",
		" kwrryyccmmwk ",
		" kwrryyccmmwk ",
		" kwwwwwwwwwwk ",
		" kwllllllwwpk ",
		" kppppppppppk ",
		" kkkkkkkkkkkk "};
	static const char *const general[] = {
		"  kkkkkkkkkk  ",
		"  kppppppppk  ",
		"  kpkpppkppk  ",
		"  kpkppkkkpk  ",
		"  kpkppkwkpk  ",
		"  kpkkpkkkpk  ",
		"  kkwkppkppk  ",
		"  kkkkppkppk  ",
		"  kppppppppk  ",
		"  kkkkkkkkkk  "};
	static const char *const datetime[] = {
		"    kkkkkk    ",
		"   kwwkwwwk   ",
		"  kwwwkwwwwk  ",
		"  kwwwkwwwwk  ",
		"  kkwwkkkwkk  ",
		"  kwwwwwwwwk  ",
		"  kwwwwwwwwk  ",
		"   kwwkwwwk   ",
		"    kkkkkk    ",
		"              "};
	static const char *const keyboard[] = {
		"       kkk    ",
		"       k      ",
		" kkkkkkkkkkkk ",
		" kppppppppppk ",
		" kkwkwkwkwkwk ",
		" kppppppppppk ",
		" kwkwkwkwkwkk ",
		" kppkwwwwkppk ",
		" kggkkkkggggk ",
		"  kkkkkkkkkk  "};
	static const char *const mouse[] = {
		"       kkk    ",
		"      k   k   ",
		"      k       ",
		"    kkkkk     ",
		"   kwppppk    ",
		"   kwkkkkk    ",
		"   kwpppgk    ",
		"   kwpppgk    ",
		"    kppgk     ",
		"     kkk      "};
	static const char *const labels[] = {
		"  kkkkkkkkk   ",
		" krrwrrrrrrk  ",
		"  kkkkkkkkk   ",
		"              ",
		"  kkkkkkkkk   ",
		" kyywyyyyyyk  ",
		"  kkkkkkkkk   ",
		"  kkkkkkkkk   ",
		" kccwcccccck  ",
		"  kkkkkkkkk   "};
	static const char *const views[] = {
		" kkkkkkkkkkkk ",
		" kwkppppppppk ",
		" kkkkkkkkkkkk ",
		" kwllwddddwwk ",
		" kwllwwwwwwwk ",
		" kwwwwwwwwwwk ",
		" kwllwddddwwk ",
		" kwllwwwwwwwk ",
		" kwwwwwwwwwwk ",
		" kkkkkkkkkkkk "};
	static const char *const memory[] = {
		"   k k k k    ",
		"  kkkkkkkkk   ",
		"  kgggggggk   ",
		" kkgggggggkk  ",
		"  kgpppppgk   ",
		" kkgpppppgkk  ",
		"  kgggggggk   ",
		"  kgggggggk   ",
		"  kkkkkkkkk   ",
		"   k k k k    "};
	const char *const *rows;
	switch (cmd) {
	case CMD_TCPIP: rows = network; break;
	case CMD_DISPLAY: rows = monitor; break;
	case CMD_DOCK: rows = dock; break;
	case CMD_MISSION: rows = mission; break;
	case CMD_STARTUP_DISK: rows = startup_disk; break;
	case CMD_BOX: rows = mac; break;
	case F_PATTERNS: rows = pattern; break;
	case CMD_AUDIO: rows = sound; break;
	case CMD_USERS: rows = users; break;
	case F_ACCESS: rows = access; break;
	case CMD_SNAPSHOTS: rows = snapshots; break;
	case CMD_REMOTE: rows = remote; break;
	case CMD_PREFS + PANEL_APPEARANCE: rows = appearance; break;
	case CMD_PREFS + PANEL_GENERAL: rows = general; break;
	case CMD_PREFS + PANEL_DATETIME: rows = datetime; break;
	case CMD_PREFS + PANEL_KEYBOARD: rows = keyboard; break;
	case CMD_PREFS + PANEL_MOUSE: rows = mouse; break;
	case CMD_PREFS + PANEL_LABELS: rows = labels; break;
	case CMD_PREFS + PANEL_VIEWS: rows = views; break;
	case CMD_PREFS + PANEL_MEMORY: rows = memory; break;
	case CMD_PREFS + PANEL_ENERGY: rows = energy; break;
	case CMD_PREFS + PANEL_REGION: rows = region; break;
	case CMD_PREFS + PANEL_APPLE_MENU: rows = apple_menu; break;
	case CMD_PREFS + PANEL_SHARING: rows = sharing; break;
	case CMD_PREFS + PANEL_PRINTERS: rows = printers; break;
	default: return;
	}

	/* Keep the face light on the selected row and reverse the border.
	 * In monochrome use the menu's foreground and background throughout. */
	int mono = gfx_screen_bits == 1;
	uint8_t ink = on ? C_WHITE : C_BLACK;
	uint8_t paper = on ? C_BLACK : C_WHITE;
	/* Classic Mac palette indices for the lavender and aqua ramps, then
	 * yellow, green and blue for Energy Saver, Region and Printers. */
	const uint8_t color[] = {C_BLACK, C_GRAY5, C_GRAY3, 43, 42, 84, 127, 171, 72, 123, C_RED, 5, 160, 163};
	const uint8_t bw[] = {ink, ink, paper, paper, paper, ink, ink, ink, paper, ink, ink, paper, ink, paper};
	const uint8_t *colors = mono ? bw : color;
	gfx_fill(s, rect_make(x, y, 16, 16), ink);
	gfx_fill(s, rect_make(x + 1, y + 1, 14, 14), mono ? paper : C_GRAY2);
	gfx_picture(s, x + 1, y + 1, rows, cmd == CMD_TCPIP ? 14 : 10, "kdgpwlmbcaryeo", colors);
	if (cmd != CMD_TCPIP) {
		static const char *const slider[] = {"       k      ", " ddddd kddddd ", "      kk      "};
		gfx_picture(s, x + 1, y + 12, slider, 3, "kd", colors);
	}
}
