/* Included by wm.c. Keep IDs and copied labels across the hold, since
 * clients can exit and Finder can refresh its launchers between events. */
/* D_SPACE - j for Spaces 1 to 9, D_WINDOW - id for windows. */
enum { DOCK_HOLD_MS = 450, D_OPEN = -1, D_MIN = -2, D_CLOSE = -3,
       D_REVEAL = -4, D_NEW_TERM = -5, D_HIDE = -6, D_EMPTY = -7, D_UNPIN = -8,
       D_BLUEBOX = -30, D_PRIVATE = -31, /* Open in Bluebox, Open in Own MacBox */
       D_NEW_SPACE = -9, D_NEW_WEB = -11, D_SPACE = -20, D_WINDOW = -100 };
static char dock_titles[MAX_ITEMS][DESK_TITLE_LEN];

static int dock_target(Dock *d)
{
	if (!desktop_window() || !show_dock()) return 0;
	dock_layout(d);
	int i = popup.tile;
	if (i >= d->n || i == d->launch) return 0;
	Tile a = d->items[i];
	return (a.win ? a.win->id : 0) == popup.id && a.pin == popup.pin &&
	       popup.generation == pin_generation && !strcmp(a.name, popup.name);
}

static void dock_dismiss(void)
{
	int visible = popup.visible;
	popup.visible = 0;
	tracking = TR_NONE;
	hover = -1;
	if (visible) paint(rect_inset(popup.menu.box, -1));
	if (autohide && wm_ptr_y < wm_screen->h - 47) reveal = 0;
	paint(dock_area());
	update_cursor_visibility();
}

static void dock_add(const char *label, int cmd)
{
	Menu *m = &popup.menu;
	if (m->n >= MAX_ITEMS) return;
	m->items[m->n++] = (MenuItem){label, cmd, cmd != 0};
}

static void dock_open(void)
{
	Dock d;
	if (!dock_target(&d)) { dock_dismiss(); return; }
	int i = popup.tile;
	Win *w = d.items[i].win;
	Menu *m = &popup.menu;
	m->n = 0;
	popup.visible = 1;
	hover = -1;
	dock_add(popup.name, 0);
	dock_add("-", 0);
	if (i == SLOT_FINDER) {
		dock_add("Home", F_HOME);
		dock_add("Applications", F_APPS);
		dock_add("Documents", F_DOCS);
		dock_add("Downloads", F_DOWNLOADS);
	} else if (i == SLOT_OVERVIEW) {
		dock_add("Window Overview", D_OPEN);
		dock_add("New Space", D_NEW_SPACE);
		/* Keep the same quick destinations as Control-1 through 9.
		 * Overview pages through all the other Spaces. */
		for (int j = 0; j < space_count && j < 9; j++) {
			Win *mac = space_owner(j);
			char *name = dock_titles[m->n];
			if (mac) snprintf(name, DESK_TITLE_LEN, "%d. %.*s", j+1, DESK_TITLE_LEN-4, mac->title);
			else snprintf(name, DESK_TITLE_LEN, "Space %d", j+1);
			dock_add(name, D_SPACE - j);
		}
	} else if (i == d.n - 1) {
		dock_add("Open", D_OPEN);
		dock_add("Empty Trash...", D_EMPTY);
	} else {
		dock_add(w ? (w->minimized || w->shaded ? "Restore" : "Show") : "Open", D_OPEN);
		if (!w && popup.pin >= 0 && (pinned[popup.pin].flags & DESK_PIN_ROUTE)) {
			dock_add("Open in Bluebox", D_BLUEBOX);
			dock_add("Open in Own MacBox", D_PRIVATE);
		}
		if (i == SLOT_TERMINAL && w) dock_add("New Window", D_NEW_TERM);
		if (i == SLOT_BROWSER && w) dock_add("New Window", D_NEW_WEB);
		if (popup.pin >= 0) {
			dock_add("Show in Finder", D_REVEAL);
			if (pinned[popup.pin].h.type == DESK_DOCK_PIN)
				dock_add("Remove from Dock", D_UNPIN);
		}
		if (w && !w->minimized) dock_add("Minimize", D_MIN);
		if (w && closable(w))
			dock_add(w->flags & WM_BOOT_MAC ? "Hide Bluebox" :
			         w->flags & DESK_WF_RAW ? "Shut Down MacBox" : "Close Window", D_CLOSE);
	}
	dock_add("-", 0);
	dock_add(autohide ? "Keep Dock Visible" :
	         last_hiding == DOCK_OVERLAP ? "Hide Dock on Overlap" : "Hide Dock with Windows", D_HIDE);
	if (i == SLOT_FINDER || i == SLOT_TERMINAL || i == SLOT_BROWSER) {
		int flags = i == SLOT_TERMINAL ? DESK_WF_TERMINAL : i == SLOT_BROWSER ? DESK_WF_BROWSER : DESK_WF_FINDER;
		int first = 1;
		for (int j = 0; j < wm_nwins && m->n < MAX_ITEMS - 1; j++) {
			Win *a = wm_wins[j];
			if (a->phase || !(a->flags & flags) || (a->flags & DESK_WF_DESKTOP)) continue;
			if (first) dock_add("-", 0);
			first = 0;
			char *name = dock_titles[m->n];
			snprintf(name, DESK_TITLE_LEN, "%s", a->title);
			dock_add(name, D_WINDOW - a->id);
		}
	}
	int width = 168;
	for (int j = 0; j < m->n; j++) {
		int n = gfx_text_width(m->items[j].label, 1) + 26;
		if (width < n) width = n;
	}
	if (width > wm_screen->w - 4) width = wm_screen->w - 4;
	int x = tile_center(&d, i) - width / 2;
	place_menu(m, x, d.box.y0, width, d.box.y0 - 2);
	paint(dock_area());
	paint(rect_inset(m->box, -1));
	update_cursor_visibility();
}

static void dock_track(uint32_t now)
{
	if (flash.left) return;
	if (!popup.visible) {
		if (dock_hit(wm_ptr_x, wm_ptr_y) != popup.tile) popup.cancel = 1;
		return;
	}
	Menu *m = &popup.menu;
	set_menu_hit(m, menu_hit(m), now);
}

static void dock_run(int cmd)
{
	Dock d;
	int valid = dock_target(&d);
	int tile = popup.tile;
	Win *desk = desktop_window();
	dock_dismiss();
	if (!valid) return;
	Win *w = d.items[tile].win;
	if (cmd == D_OPEN) workspace_click(tile);
	else if (cmd == D_NEW_SPACE) {
		if (space_count < INT_MAX) {
			space_count++;
			choose_space(space_count-1, 0);
		}
	}
	else if (cmd == D_NEW_TERM) plat_command(CMD_TERMINAL);
	else if (cmd == D_NEW_WEB) plat_command(CMD_BROWSER);
	else if (cmd == D_HIDE) dock_toggle_hiding();
	else if (cmd == D_CLOSE && w && closable(w)) close_window(w);
	else if (cmd == D_MIN && w && !w->minimized) {
		wm_select(w);
		minimize_window(w);
	} else if (cmd == D_REVEAL || cmd == D_EMPTY || cmd == D_UNPIN || cmd == D_BLUEBOX || cmd == D_PRIVATE) {
		struct desk_event e = {.kind = DESK_EV_DOCK, .value = cmd == D_UNPIN ? DESK_DOCK_UNPIN :
		                       cmd == D_BLUEBOX ? DESK_DOCK_BLUEBOX : cmd == D_PRIVATE ? DESK_DOCK_PRIVATE : DESK_DOCK_CONTEXT,
			.code = cmd == D_EMPTY ? DESK_DOCK_TRASH : popup.pin};
		plat_event(desk, &e);
	} else if (cmd <= D_WINDOW) {
		Win *a = wm_find(D_WINDOW - cmd);
		if (a && !a->phase) {
			a->shaded = 0;
			wm_select(a);
			paint(win_bounds(a));
		}
	} else if (cmd <= D_SPACE) choose_space(D_SPACE - cmd, 0);
	else if (cmd > 0) {
		struct desk_event e = {.kind = DESK_EV_MENU, .code = cmd};
		plat_event(desk, &e);
	}
	update_cursor_visibility();
}
