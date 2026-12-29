/* Included by wm.c. Finder sends only capabilities for one mouse press.
 * Reuse the Dock popup's compositor, tracking, dismissal and menu flash. */
static void context_add(const char *label, int cmd, int enabled)
{
	Menu *m = &popup.menu;
	m->items[m->n++] = (MenuItem){label, cmd, !!enabled};
}

static void context_open(void)
{
	Win *w = wm_find(context.id);
	unsigned f = context.flags;
	context.id = 0;
	if (!w || w != wm_front() || private_panel || overview || flash.left) return;
	if (context.released ? tracking != TR_NONE : tracking != TR_CONTENT || track_win != w) return;
	outline_hide();
	w->button_down = 0;
	track_win = NULL;
	struct desk_event cancel = {.kind = DESK_EV_MOUSE_UP, .value = DESK_DROP_CONTEXT};
	plat_event(w, &cancel);
	tracking = TR_DOCK;
	popup.tile = -1;
	popup.id = w->id;
	popup.visible = 1;
	popup.sticky = context.released;
	Menu *m = &popup.menu;
	m->n = 0;
	if (f & FC_ITEM) {
		context_add("Open", F_OPEN, f & FC_SINGLE);
		if (f & FC_ROUTE) {
			context_add("Open in Bluebox", F_OPEN_BLUEBOX, 1);
			context_add("Open in Own MacBox", F_OPEN_PRIVATE, 1);
		}
		context_add("Get Info", F_INFO, f & FC_SINGLE);
		if ((f & (FC_BOOT | FC_SINGLE)) == (FC_BOOT | FC_SINGLE)) {
			context_add("Boot in MacBox...", F_BOOT, 1);
			context_add("Boot in Space...", F_BOOT_SPACE, 1);
		}
		if (f & FC_APP) context_add("Add to Dock", F_PIN, 1);
		context_add("-", 0, 0);
		context_add("Cut", F_CUT, f & FC_EDIT);
		context_add("Copy", F_COPY, f & FC_FILES);
		context_add(f & FC_FOLDER ? "Paste Into Folder" : "Paste",
		            f & FC_FOLDER ? F_PASTE_INTO : F_PASTE, f & FC_PASTE);
		context_add("Copy Pathname", F_PATH, f & FC_SINGLE);
		context_add("-", 0, 0);
		context_add("Rename...", F_RENAME, (f & FC_EDIT) && (f & FC_SINGLE));
		context_add("Duplicate", F_DUP, f & FC_EDIT);
		context_add("Make Alias", F_ALIAS, f & FC_EDIT);
		context_add("Sharing...", F_SHARING, f & FC_FILES);
		context_add("-", 0, 0);
		if (f & FC_TRASH) context_add("Put Away", F_PUTBACK, 1);
		else context_add("Move to Trash", F_TRASH, f & FC_EDIT);
	} else {
		context_add("New Folder...", F_NEW, f & FC_EDIT);
		context_add("Get Info", F_INFO, 1);
		context_add("Paste", F_PASTE, f & FC_PASTE);
		context_add("Select All", F_ALL, 1);
		context_add("-", 0, 0);
		context_add("Clean Up", F_CLEAN, 1);
		if (f & FC_VIEW) context_add("View Options...", F_OPTIONS, 1);
		context_add("Open Terminal Here", F_TERM, 1);
		context_add("Connect to Server...", F_CONNECT, 1);
	}
	int width = 168;
	for (int i = 0; i < m->n; i++) {
		const char *key = shortcut(m->items[i].cmd);
		if (!key) continue;
		int need = gfx_text_width(m->items[i].label, 1) + 52 +
		           gfx_text_width(gfx_rom_fonts() ? "\021" : "Cmd+", 1) + gfx_text_width(key, 1);
		if (need > width) width = need;
	}
	int x = drag_dx + 4, y = drag_dy + 3;
	if (x + width >= wm_screen->w) x = drag_dx - width - 4;
	place_menu(m, x, y, width, wm_screen->h - 2);
	paint(rect_inset(m->box, -1));
	update_cursor_visibility();
}

void wm_context(Win *w, const struct desk_context *m)
{
	/* A press on empty space draws a selection rectangle in Finder: no
	 * drag outline or drop targets, just plain moves (as for the scroll
	 * thumb). The reply can arrive after the pointer started moving. */
	if ((m->flags & FC_MARQUEE) && tracking == TR_CONTENT && track_win == w && !finder_scroll) {
		finder_scroll = 1;
		outline_hide();
		trash_highlight(0);
		spring_stage = 0;
		if (context.id == w->id && context.time == m->time_ms && !context.flags)
			context.flags = m->flags & ~FC_MARQUEE;
		return;
	}
	if (context.id != w->id || context.time != m->time_ms || context.flags) return;
	context.flags = m->flags;
	if (m->flags & FC_NOW) context_open();
}
