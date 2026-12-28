/*
 * test_sdk.c - the SDK's example application, built on the host from the
 * public headers alone (docs/sdk.md): it draws, and a click on Quit quits.
 */
#include <desk/desk.h>
#include <assert.h>
#include <stdio.h>
#include <string.h>

void hello_draw(Surface *s);
int hello_event(const struct desk_event *e);
int hello_menu(DeskMenuItem *items);
void hello_open(const char *path);

enum { W = 260, H = 112 };

static int ink(Surface *s, Rect r)
{
	int n = 0;
	for (int y = r.y0; y < r.y1; y++)
		for (int x = r.x0; x < r.x1; x++) n += s->pix[y * s->stride + x] != C_WHITE;
	return n;
}

int main(void)
{
	static uint8_t pix[W * H];
	Surface s;
	palette_init();
	surface_init(&s, pix, W, H, W);
	hello_draw(&s);
	assert(ink(&s, rect_make(16, 14, 200, 18)) > 100);		/* the greeting */
	assert(ink(&s, rect_make(16, 44, 140, 18)) > 50);		/* the checkbox and its label */
	assert(ink(&s, rect_make(W - 86, H - 34, 70, 20)) > 50);	/* Quit */
	assert(!ink(&s, rect_make(0, 66, 100, 10)));			/* nothing between them */

	struct desk_event e = {.kind = DESK_EV_MOUSE_DOWN, .x = 24, .y = 52};
	int before = ink(&s, rect_make(16, 44, 18, 18));
	hello_event(&e);
	e.kind = DESK_EV_MOUSE_UP;
	assert(hello_event(&e) == 1);					/* the checkbox changed */
	hello_draw(&s);
	assert(ink(&s, rect_make(16, 44, 18, 18)) != before);

	DeskMenuItem items[DESK_MENU_ITEMS];
	assert(hello_menu(items) == 1 && (items[0].flags & DESK_MI_CHECKED));	/* the menu follows */
	e = (struct desk_event){.kind = DESK_EV_MENU, .code = DESK_MENU_APP + items[0].cmd};
	assert(hello_event(&e) == 1);					/* Clock > Show the Time */
	assert(hello_menu(items) == 1 && !(items[0].flags & DESK_MI_CHECKED));
	e = (struct desk_event){.kind = DESK_EV_MENU, .code = 400};		/* a desktop command */
	assert(desk_menu_cmd(&e) == -1);

	e = (struct desk_event){.kind = DESK_EV_MOUSE_DOWN, .x = W - 50, .y = H - 24};
	assert(hello_event(&e) >= 0);
	e.kind = DESK_EV_MOUSE_UP;
	assert(hello_event(&e) == -1);					/* Quit */
	e = (struct desk_event){.kind = DESK_EV_CLOSE};
	assert(hello_event(&e) == -1);

	/* A document from Finder: the greeting names it, within the window. */
	static uint8_t greeted[W * H];
	assert(hello_menu(items) == 1 && !(items[0].flags & DESK_MI_CHECKED));
	memcpy(greeted, pix, sizeof pix);
	hello_open("/home/me/Documents/notes.hello");
	hello_draw(&s);
	assert(memcmp(greeted, pix, sizeof pix));
	hello_open("/home/me/a document with a name far too long for the window.hello");
	hello_draw(&s);
	assert(!ink(&s, rect_make(W - 14, 14, 14, 18)));			/* cut short with ... */
	assert(ink(&s, rect_make(16, 14, 200, 18)) > 100);
	puts("test_sdk: ok");
	return 0;
}
