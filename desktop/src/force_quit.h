/* Included by wm.c. The server owns the entire interaction so an application
 * that has stopped servicing its event socket cannot block Force Quit. */
enum { FQ_LIST = 1, FQ_CANCEL, FQ_QUIT };
typedef struct {
	int id, pid, mac, duplicate;
	char name[DESK_TITLE_LEN];
} QuitTarget;

static struct {
	QuitTarget items[MAX_WINDOWS];
	int count, selected, first, confirm;
	const char *error;
	UiState ui;
	Rect bounds;
} fq;

static int force_eligible(Win *w)
{
	if (!w || !w->cl || w->kind != WK_CLIENT) return 0;
	int pid = plat_app_pid(w);
	if (!pid) return 0;
	/* Quitting a process takes all of its windows with it. Protect the
	 * entire Finder, console Mac and maintenance jobs, including dialogs. */
	for (int i = 0; i < wm_nwins; i++) {
		Win *a = wm_wins[i];
		if ((a->flags & (DESK_WF_DESKTOP | DESK_WF_FINDER | DESK_WF_NOCLOSE |
		                 DESK_WF_PREPARE | DESK_WF_PRELOAD | WM_BOOT_MAC)) &&
		    a->cl && plat_app_pid(a) == pid) return 0;
	}
	return pid;
}

static void force_name(Surface *s, const QuitTarget *item, int x, int y, int right, int ink, int bold)
{
	Rect clip = s->clip;
	if (s->clip.x1 > right) s->clip.x1 = right;
	if (item->duplicate) {
		char pid[20];
		snprintf(pid, sizeof pid, "(%d) ", item->pid);
		gfx_text(s, x, y, pid, ink, bold);
		x += gfx_text_width(pid, bold);
	}
	gfx_text(s, x, y, item->name, ink, bold);
	s->clip = clip;
}

static void force_row(Surface *s, Rect r, int index, int selected)
{
	QuitTarget *item = fq.items + index;
	Win *w = wm_find(item->id);
	const char *kind = !w ? "Closed" : w->phase == WM_STARTING ? "Starting" :
	                   w->minimized ? "Minimized" : item->mac ? "MacBox" : "Native";
	int ink = selected ? C_WHITE : C_BLACK;
	force_name(s, item, r.x0+7, r.y0+14, r.x1-90, ink, 0);
	gfx_text(s, r.x1-8-gfx_text_width(kind, 0), r.y0+14, kind, selected ? ink : C_GRAY5, 0);
}

static int force_controls(UiControl *c)
{
	int w = fq.bounds.x1-fq.bounds.x0, h = fq.bounds.y1-fq.bounds.y0;
	int n = 0;
	if (!fq.confirm && fq.count)
		c[n++] = (UiControl){.id=FQ_LIST, .kind=UI_LIST, .r=rect_make(16, 51, w-32, h-117),
		                     .value=fq.selected, .first=&fq.first, .count=fq.count, .row=force_row};
	/* Separate the two action buttons vertically so a double-click on
	 * Force Quit... cannot also approve the destructive operation. */
	int y = h-(fq.confirm ? 64 : 38);
	c[n++] = (UiControl){.id=FQ_CANCEL, .kind=UI_BUTTON, .r=rect_make(w-215, y, 80, 22),
	                     .label=fq.count ? "Cancel" : "OK", .flags=fq.count ? 0 : UI_DEFAULT};
	if (fq.count)
		c[n++] = (UiControl){.id=FQ_QUIT, .kind=UI_BUTTON, .r=rect_make(w-119, y, 103, 22),
		                     .label=fq.confirm ? "Force Quit" : "Force Quit...", .flags=UI_DEFAULT};
	return n;
}

static void force_draw(Surface *s)
{
	const char *title = fq.confirm ? "Force Quit" : "Force Quit Applications";
	gfx_fill(s, s->clip, C_WHITE);
	gfx_frame(s, s->clip, C_BLACK);
	gfx_frame(s, rect_inset(s->clip, 3), C_BLACK);
	for (int y = 9; y <= 20; y += 2) gfx_hline(s, 9, s->w-9, y, C_BLACK);
	int width = gfx_text_width(title, 1);
	gfx_fill(s, rect_make((s->w-width)/2-7, 6, width+14, 18), C_WHITE);
	gfx_text(s, (s->w-width)/2, 19, title, C_BLACK, 1);
	if (fq.confirm) {
		QuitTarget *target = fq.items + fq.selected;
		gfx_text(s, 18, 53, "Force quit this application?", C_BLACK, 1);
		force_name(s, target, 18, 78, s->w-18, C_BLACK, 1);
		gfx_text(s, 18, 107, target->mac ? "This stops the entire private MacBox." :
		         "All of its windows will close.", C_BLACK, 0);
		gfx_text(s, 18, 126, "Unsaved changes will be lost.", C_BLACK, 0);
	} else if (fq.count) {
		gfx_text(s, 16, 41, "Select an application to force quit.", C_BLACK, 0);
		gfx_text(s, 16, s->h-49, fq.error ? fq.error : "Unsaved changes will be lost.", C_BLACK, 0);
	} else {
		gfx_text(s, 16, 80, "No applications are available to force quit.", C_BLACK, 0);
		gfx_text(s, 16, 104, "The desktop and the main Mac are protected.", C_BLACK, 0);
	}
	UiControl c[3];
	int n = force_controls(c);
	ui_draw(s, &fq.ui, c, n);
}

static void force_open(void)
{
	if (wm_screen->w < 320 || wm_screen->h < 199) return;
	/* Cancel a menu or an unfinished drag, including a held Finder item.
	 * Don't finish a pending menu command underneath the dialog. */
	flash.left = context.id = page.held = 0;
	if (tracking == TR_DOCK || popup.visible) dock_dismiss();
	menu_close();
	motion_finish();
	outline_hide();
	if (tracking == TR_CONTENT && track_win) release_input(track_win);
	tracking = TR_NONE;
	track_win = NULL;
	spring_stage = spring_trash = close_pressed = 0;
	if (overview) ov_forget(0);
	overview = 0;
	memset(&fq, 0, sizeof fq);
	int width = wm_screen->w < 390 ? wm_screen->w-10 : 380;
	int rows = wm_screen->h < 239 ? 4 : 6, height = rows*20+119;
	fq.bounds = rect_make((wm_screen->w-width)/2, (wm_screen->h-height)/2, width, height);
	Win *front = wm_front();
	for (int i = 0; i < wm_nwins; i++) {
		Win *w = wm_wins[i];
		int pid = force_eligible(w);
		if (!pid) continue;
		int j = 0;
		while (j < fq.count && fq.items[j].pid != pid) j++;
		if (j == fq.count) fq.count++;
		else if (w != front) continue;
		if (w == front) fq.selected = j;
		QuitTarget *item = fq.items+j;
		item->id = w->id;
		item->pid = pid;
		item->mac = !!(w->flags & DESK_WF_RAW);
		snprintf(item->name, sizeof item->name, "%s", *w->title ? w->title : "Untitled");
	}
	for (int i = 0; i < fq.count; i++)
		for (int j = 0; j < i; j++)
			if (!strcmp(fq.items[i].name, fq.items[j].name))
				fq.items[i].duplicate = fq.items[j].duplicate = 1;
	if (fq.selected >= rows) fq.first = fq.selected-rows+1;
	fq.ui.focus = fq.count ? FQ_LIST : FQ_CANCEL;
	force_active = 1;
	wm_private_panel(force_draw, fq.bounds);
}

static void force_close(void)
{
	force_active = 0;
	wm_private_panel(NULL, (Rect){0});
}

static void force_event(int kind, int code, int value, int mods)
{
	if (kind == DESK_EV_KEY && (!value || (value == 2 && code != 103 && code != 108))) return;
	if (kind == DESK_EV_MOUSE_MOVE && !fq.ui.pressed) return;
	UiControl c[3];
	int n = force_controls(c);
	struct desk_event e = {.kind=kind, .code=code, .value=value, .mods=mods,
	                       .x=wm_ptr_x-fq.bounds.x0, .y=wm_ptr_y-fq.bounds.y0};
	Rect bounds = rect_offset(fq.bounds, -fq.bounds.x0, -fq.bounds.y0);
	int id = ui_event(&fq.ui, c, n, bounds, &e);
	if (kind == DESK_EV_KEY && code == 1 && !mods) id = FQ_CANCEL;
	if (!id) return;
	if (id == FQ_CANCEL) {
		if (!fq.confirm) { force_close(); return; }
		fq.confirm = 0;
		fq.ui = (UiState){.focus=FQ_LIST};
	} else if (id == FQ_LIST && !(kind == DESK_EV_KEY && (code == 28 || code == 96))) {
		fq.selected = fq.ui.value;
		fq.error = NULL;
	} else if ((id == FQ_LIST || id == FQ_QUIT) && fq.count) {
		/* Do not hold a Win or Client pointer across a user decision.
		 * Window IDs are monotonic, even when a client slot is reused. */
		QuitTarget *item = fq.items + fq.selected;
		Win *w = wm_find(item->id);
		if (force_eligible(w) != item->pid) {
			fq.error = "That application is no longer available.";
		} else if (!fq.confirm) {
			fq.confirm = 1;
			fq.ui = (UiState){.focus=FQ_QUIT};
			fq.error = NULL;
		} else if (!plat_force_quit(w)) {
			force_close();
			return;
		} else fq.error = "Could not force quit this application.";
		if (fq.error) {
			fq.confirm = 0;
			fq.ui = (UiState){.focus=FQ_LIST};
		}
	}
	wm_private_panel(force_draw, fq.bounds);
}
