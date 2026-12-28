/*
 * hello.c - a first Copland OS desktop application (docs/sdk.md).
 *
 * One window with a line of text, a checkbox and a button, and a menu of
 * its own. The desktop draws the frame, the title bar and the menus; this
 * program draws the contents into the window's buffer and says which
 * rectangle changed.
 *
 * Installed with "make install" it is in the Apple menu, Finder and the
 * Dock, and Finder can open a text document with it (see the Makefile):
 * the document's path is the one argument, and the greeting names it.
 */
#include <desk/desk.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

enum { W = 260, H = 112 };
enum { SHOW_TIME = 1, QUIT };

static int show_time;
static UiState ui;
static char greeting[64] = "Hello from outside the tree.";

/* A document from Finder: say its name, as far as the window has room. */
void hello_open(const char *path)
{
	const char *name = strrchr(path, '/');
	snprintf(greeting, sizeof greeting, "Hello, %s.", name ? name + 1 : path);
	while (gfx_text_width(greeting, 1) > W - 32 && strlen(greeting) > 10)
		strcpy(greeting + strlen(greeting) - 4, "...");
}

static int controls(UiControl *c)
{
	c[0] = (UiControl){SHOW_TIME, UI_CHECK, rect_make(16, 44, 140, 18), "Show the time", .value = show_time};
	c[1] = (UiControl){QUIT, UI_BUTTON, rect_make(W - 86, H - 34, 70, 20), "Quit", .flags = UI_DEFAULT};
	return 2;
}

void hello_draw(Surface *s)
{
	char line[64];
	snprintf(line, sizeof line, "%s", greeting);
	if (show_time) {
		time_t t = time(NULL);
		struct tm tm;
		localtime_r(&t, &tm);
		prefs_format_time(&tm, 1, line, sizeof line);
	}
	gfx_fill(s, rect_make(0, 0, W, H), C_WHITE);
	gfx_text(s, 16, 28, line, C_BLACK, 1);
	UiControl c[2];
	ui_draw(s, &ui, c, controls(c));
}

/* The Clock menu after Edit: the same command as the checkbox, with
 * Command-T, and a check mark while the time shows. */
int hello_menu(DeskMenuItem *items)
{
	items[0] = (DeskMenuItem){"Show the Time", SHOW_TIME, 'T', DESK_MI_ENABLED | (show_time ? DESK_MI_CHECKED : 0)};
	return 1;
}

/* 1: draw again. -1: quit. 0: nothing changed. */
int hello_event(const struct desk_event *e)
{
	if (desk_menu_cmd(e) == SHOW_TIME) {
		show_time = !show_time;
		return 1;
	}
	UiControl c[2];
	int id = ui_event(&ui, c, controls(c), rect_make(0, 0, W, H), e);
	if (id == SHOW_TIME) show_time = ui.value;
	return id == QUIT || e->kind == DESK_EV_CLOSE ? -1 : id != 0;
}

#ifndef HELLO_TEST
int main(int argc, char **argv)
{
	DeskConn conn;
	palette_init();
	if (argc > 1) hello_open(argv[1]);
	if (desk_connect(&conn, "Hello") < 0) return 1;
	DeskWin *w = desk_window(&conn, W, H, (conn.screen_w - W) / 2, conn.screen_h / 3, "Hello", 0);
	if (!w) return 1;
	for (int draw = 1;;) {
		if (draw) {
			hello_draw(&w->s);
			desk_damage(w, rect_make(0, 0, W, H));
			DeskMenuItem items[1];
			desk_menu(w, 0, "Clock", items, hello_menu(items));	/* sent only when it changed */
		}
		/* Idle costs nothing: wake once a second only while the time shows. */
		struct desk_event e;
		int got = desk_next_event(&conn, &e, show_time ? 1000 : -1);
		if (got < 0) return 0;
		draw = got == 1 ? hello_event(&e) : show_time;
		if (draw < 0) return 0;
	}
}
#endif
