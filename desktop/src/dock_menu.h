/* Included by wm.c. Keep IDs and copied labels across the hold, since
 * clients can exit and Finder can refresh its launchers between events. */
enum { DOCK_HOLD_MS = 450, D_OPEN = -1, D_MIN = -2, D_CLOSE = -3,
       D_REVEAL = -4, D_NEW_TERM = -5, D_HIDE = -6, D_EMPTY = -7, D_UNPIN = -8,
       D_SPACE = -10, D_WINDOW = -100 };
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
	if (m->n >= MAX_ITEMS || (m->n + 1) * ITEM_H > wm_screen->h - MENUBAR_H - 56) return;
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
	popup.hit = -1;
	popup.visible = 1;
	hover = -1;
	dock_add(popup.name, 0);
	dock_add("-", 0);
	if (!i) {
		dock_add("Home", F_HOME);
		dock_add("Applications", F_APPS);
		dock_add("Documents", F_DOCS);
		dock_add("Downloads", F_DOWNLOADS);
	} else if (i == 1) {
		dock_add("Window Overview", D_OPEN);
		static const char *names[] = {"Space 1", "Space 2", "Space 3", "Space 4"};
		for (int j = 0; j < SPACES; j++) dock_add(names[j], D_SPACE - j);
	} else if (i == d.n - 1) {
		dock_add("Open", D_OPEN);
		dock_add("Empty Trash...", D_EMPTY);
	} else {
		dock_add(w ? (w->minimized || w->shaded ? "Restore" : "Show") : "Open", D_OPEN);
		if (i == 2 && w) dock_add("New Window", D_NEW_TERM);
		if (popup.pin >= 0) {
			dock_add("Show in Finder", D_REVEAL);
			if (pinned[popup.pin].h.type == DESK_DOCK_PIN)
				dock_add("Remove from Dock", D_UNPIN);
		}
		if (w && !w->minimized) dock_add("Minimize", D_MIN);
		if (w && closable(w))
			dock_add(w->flags & WM_BOOT_MAC ? "Hide Console" :
			         w->flags & DESK_WF_RAW ? "Shut Down MacBox" : "Close Window", D_CLOSE);
	}
	dock_add("-", 0);
	dock_add(autohide ? "Turn Hiding Off" : "Turn Hiding On", D_HIDE);
	if (i == 0 || i == 2) {
		int flags = i ? DESK_WF_TERMINAL : DESK_WF_FINDER;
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
	if (x + width > wm_screen->w - 2) x = wm_screen->w - width - 2;
	int height = m->n * ITEM_H + 2;
	m->box = rect_make(x < 1 ? 1 : x, d.box.y0 - height - 2, width, height);
	paint(dock_area());
	paint(rect_inset(m->box, -1));
	update_cursor_visibility();
}

static void dock_track(void)
{
	if (flash.left) return;
	if (!popup.visible) {
		if (dock_hit(wm_ptr_x, wm_ptr_y) != popup.tile) popup.cancel = 1;
		return;
	}
	Menu *m = &popup.menu;
	int row = -1;
	if (rect_contains(rect_inset(m->box, 1), wm_ptr_x, wm_ptr_y)) {
		row = (wm_ptr_y - m->box.y0 - 1) / ITEM_H;
		if (!m->items[row].enabled) row = -1;
	}
	if (row != popup.hit) {
		int old = popup.hit;
		popup.hit = row;
		if (old >= 0) paint(item_rect(m, old));
		if (row >= 0) paint(item_rect(m, row));
	}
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
	else if (cmd == D_NEW_TERM) plat_command(CMD_TERMINAL);
	else if (cmd == D_HIDE) {
		autohide = !autohide;
		reveal = 0;
		paint(dock_area());
	} else if (cmd == D_CLOSE && w && closable(w)) close_window(w);
	else if (cmd == D_MIN && w && !w->minimized) {
		wm_select(w);
		minimize_window(w);
	} else if (cmd == D_REVEAL || cmd == D_EMPTY || cmd == D_UNPIN) {
		struct desk_event e = {.kind = DESK_EV_DOCK, .value = cmd == D_UNPIN ? DESK_DOCK_UNPIN : DESK_DOCK_CONTEXT,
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
