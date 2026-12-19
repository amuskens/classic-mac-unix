/* Included by finder.c. Preferences are owned by the current Linux user. */
#include "controls.h"
static View accessibility;
static UiState access_ui;
static char size_path[FIND_PATH];
static int save_error;

static void size_controls(UiControl *c)
{
	static const char *labels[] = {"100%", "150%", "200%"};
	for (int k = 0; k < 3; k++)
		c[k] = (UiControl){k+2, UI_RADIO, rect_make(16+k*122,34,112,28),
		                   labels[k], text_size == k+2, UI_BOLD, 1};
}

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
	UiControl c[3];
	size_controls(c);
	ui_draw(s, &access_ui, c, 3);
	box(s, 16, 73, 356, 47, C_WHITE);
	const char *sample = "Everything";
	finder_label(s, (s->w - finder_width(sample))/2, 100 + extra()/4, sample, C_BLACK);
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
	if (accessibility.win) access_ui.focus = size;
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
			access_ui = (UiState){.focus=text_size};
			accessibility.win = desk_window(&conn, 388, 228, (conn.screen_w-388)/2,
			                                conn.screen_h < 365 ? 40 : (conn.screen_h-228)/2 + 12,
			                                "Accessibility", 0);
			draw_accessibility();
		}
		return 1;
	}
	if (!accessibility.win || e.h.win != accessibility.win->id) return 0;
	if (e.kind == DESK_EV_ACTIVATE) access_ui.focus = text_size;
	UiControl c[3];
	size_controls(c);
	int hit = ui_event(&access_ui, c, 3, rect_make(0,0,388,228), &e);
	if (hit > 0 && (text_size != hit || save_error)) set_text_size(hit);
	else if (e.kind == DESK_EV_CLOSE ||
	    (!hit && e.kind == DESK_EV_KEY && e.value && (e.code == KEY_ESC || e.code == KEY_ENTER ||
	     (e.code == KEY_W && (e.mods & DESK_MOD_META)))))
		close_view(&accessibility);
	else if (hit || e.kind == DESK_EV_ACTIVATE) draw_accessibility();
	else if (e.kind == DESK_EV_KEY) size_key(e);
	return 1;
}
