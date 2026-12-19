/* Included by finder.c. Preferences are owned by the current Linux user. */
static View accessibility;
static char size_path[FIND_PATH];
static int save_error;

static void load_text_size(void)
{
	if (find_join(size_path, home, ".finder-text-size")) return;
	int fd = open(size_path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0) return;
	char c;
	if (read(fd, &c, 1) == 1 && c >= '2' && c <= '4') text_size = c - '0';
	close(fd);
}

static void draw_accessibility(void)
{
	if (!accessibility.win) return;
	Surface *s = &accessibility.win->s;
	gfx_fill(s, s->clip, C_WHITE);
	gfx_text(s, 16, 23, "Finder text size", C_BLACK, 1);
	for (int k = 0; k < 3; k++) {
		int x = 16 + k * 122, on = text_size == k + 2;
		box(s, x, 34, 112, 28, on ? C_BLACK : C_WHITE);
		const char *label = k == 0 ? "100%" : k == 1 ? "150%" : "200%";
		gfx_text(s, x + (112 - gfx_text_width(label, 1))/2, 52, label, on ? C_WHITE : C_BLACK, 1);
	}
	box(s, 16, 73, 356, 47, C_WHITE);
	const char *sample = "Macintosh HD";
	finder_text(s, (s->w - scaled(gfx_text_width(sample, 0)))/2, 100 + extra()/4, sample, C_BLACK);
	gfx_text(s, 16, 139, save_error ? "Could not save. This change lasts until logout." :
	         "In Finder, press Command + or - to adjust, 0 to reset.", C_BLACK, 0);
	gfx_hline(s, 16, 372, 152, C_GRAY4);
	gfx_text(s, 16, 173, "Magnifier for Linux and Mac OS", C_BLACK, 1);
	gfx_text(s, 16, 193, "Point at text and press Control-Option-Z for a 2x view.", C_BLACK, 0);
	gfx_text(s, 16, 211, "Press Escape to return to the live desktop.", C_BLACK, 0);
	desk_damage(accessibility.win, s->clip);
}

static void set_text_size(int size)
{
	if (size < 2 || size > 4 || (size == text_size && !save_error)) return;
	int old_columns[WINDOWS];
	for (int k = 0; k < WINDOWS; k++)
		if (views[k].win) old_columns[k] = columns(&views[k]);
	text_size = size;
	char temp[FIND_PATH];
	save_error = 1;
	if (!find_join(temp, home, ".finder-text-size.XXXXXX")) {
		int fd = mkstemp(temp);
		if (fd >= 0) {
			char data[] = {(char)('0'+size), '\n'};
			int ok = write(fd, data, sizeof data) == sizeof data;
			if (!close(fd) && ok && !rename(temp, size_path)) save_error = 0;
			else unlink(temp);
		}
	}
	for (int k = 0; k < WINDOWS; k++) {
		View *v = &views[k];
		if (!v->win) continue;
		v->last = v->drag = -1;
		if (k) {
			int first = v->scroll * old_columns[k];
			v->scroll = first / columns(v);
			Item *i = selected(v);
			if (i) {
				int row = (i - v->items) / columns(v);
				if (row < v->scroll || row >= v->scroll + page(v)) v->scroll = row;
			}
		}
		draw(v);
	}
	draw_accessibility();
}

static int size_key(struct desk_event e)
{
	if (!(e.mods & DESK_MOD_META) || !e.value) return 0;
	if (e.code == KEY_EQUAL || e.code == KEY_KPPLUS) set_text_size(text_size+1);
	else if (e.code == KEY_MINUS || e.code == KEY_KPMINUS) set_text_size(text_size-1);
	else if (e.code == KEY_0) set_text_size(2);
	else return 0;
	return 1;
}

static int accessibility_event(struct desk_event e)
{
	if (e.kind == DESK_EV_MENU && e.code == F_ACCESS) {
		if (accessibility.win) request(&accessibility, DESK_SELECT);
		else {
			accessibility.win = desk_window(&conn, 388, 228, (conn.screen_w-388)/2,
			                                (conn.screen_h-228)/2 + 12, "Accessibility", 0);
			draw_accessibility();
		}
		return 1;
	}
	if (!accessibility.win || e.h.win != accessibility.win->id) return 0;
	if (e.kind == DESK_EV_CLOSE ||
	    (e.kind == DESK_EV_KEY && e.value && (e.code == KEY_ESC || e.code == KEY_ENTER ||
	     (e.code == KEY_W && (e.mods & DESK_MOD_META)))))
		close_view(&accessibility);
	else if (e.kind == DESK_EV_MOUSE_DOWN && e.y >= 34 && e.y < 62 && e.x >= 16 &&
	         e.x < 372 && (e.x - 16) % 122 < 112)
		set_text_size(2 + (e.x - 16) / 122);
	else if (e.kind == DESK_EV_KEY) {
		if (e.value && e.code == KEY_LEFT) set_text_size(text_size - 1);
		else if (e.value && e.code == KEY_RIGHT) set_text_size(text_size + 1);
		else size_key(e);
	}
	return 1;
}
