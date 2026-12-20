/* Shared panel controls, using desktop events without a server or Linux. */
#include "controls.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

enum { W = 300, H = 172, STRIDE = W + 13 };
enum { CHECK = 1, ONE, TWO, THREE, FIELD, LIST, POP, SAVE };
enum { ESC = 1, TAB = 15, ENTER = 28, SPACE = 57, HOME = 102, UP, PGUP, LEFT, RIGHT, END, DOWN, PGDN };
static UiState ui;
static int first;
static const char *names[] = {"Alpha", "Beta", "C", "D", "E", "F", "G", "H", "I", "J"};
static UiControl c[] = {
	{CHECK, UI_CHECK, {6, 6, 125, 26}, "Click me"},
	{ONE, UI_RADIO, {6, 29, 125, 49}, "One", 1, .group=1},
	{TWO, UI_RADIO, {6, 52, 125, 72}, "Two", 0, UI_DISABLED, 1},
	{THREE, UI_RADIO, {6, 75, 125, 95}, "Three", .group=1},
	{FIELD, UI_FIELD, {6, 98, 125, 118}},
	{LIST, UI_LIST, {140, 50, 290, 132}, .items=names, .count=10, .first=&first},
	{POP, UI_POPUP, {140, 8, 290, 30}, .items=names, .count=10},
	{SAVE, UI_BUTTON, {166, 142, 288, 164}, "Save", .flags=UI_DEFAULT},
};
#define N (sizeof c / sizeof c[0])
static int send_event(struct desk_event e)
{
	return ui_event(&ui, c, N, rect_make(0,0,W,H), &e);
}
static int key(int code)
{
	return send_event((struct desk_event){.kind=DESK_EV_KEY,.code=code,.value=1});
}
static int mouse(int kind, int x, int y)
{
	return send_event((struct desk_event){.kind=kind,.x=x,.y=y});
}
static int click(int x, int y)
{
	assert(mouse(DESK_EV_MOUSE_DOWN,x,y) == -1);
	return mouse(DESK_EV_MOUSE_UP,x,y);
}

static void tracking(void)
{
	assert(key(TAB) == -1 && ui.focus == CHECK);
	assert(key(SPACE) == CHECK && ui.value);
	assert(send_event((struct desk_event){.kind=DESK_EV_KEY,.code=SPACE,.value=2}) == -1);
	assert(click(68,17) == CHECK);
	assert(mouse(DESK_EV_MOUSE_DOWN,15,12) == -1);
	assert(mouse(DESK_EV_MOUSE_MOVE,155,15) == -1 && !ui.inside);
	assert(mouse(DESK_EV_MOUSE_UP,155,15) == -1 && !ui.pressed && !ui.popup);
	assert(mouse(DESK_EV_MOUSE_DOWN,15,12) == -1);
	assert(send_event((struct desk_event){.kind=DESK_EV_MOUSE_UP,.value=DESK_CANCEL,.x=15,.y=12}) == -1);
	assert(!ui.pressed && !ui.focus);
	assert(click(10,60) == 0 && !ui.focus);
	assert(click(12,39) == ONE && key(RIGHT) == THREE && ui.focus == THREE);
	assert(key(DOWN) == ONE && key(LEFT) == THREE);
	assert(key(TAB) == -1 && ui.focus == FIELD && !key(SPACE));
	assert(key(ENTER) == SAVE);
	assert(send_event((struct desk_event){.kind=DESK_EV_KEY,.code=TAB,.value=1,.mods=DESK_MOD_SHIFT}) == -1);
	assert(ui.focus == ONE);
	assert(mouse(DESK_EV_MOUSE_DOWN,170,152) == -1);
	c[SAVE-1].flags |= UI_DISABLED;
	assert(mouse(DESK_EV_MOUSE_UP,170,152) == -1 && !key(ENTER));
	c[SAVE-1].flags = UI_DEFAULT;
}

static void lists(void)
{
	ui = (UiState){.focus=LIST};
	assert(key(END) == LIST && ui.value == 9 && first == 6);
	c[LIST-1].value = 9;
	assert(key(PGUP) == LIST && ui.value == 5 && first == 5);
	assert(click(280,54) == -1 && first == 4);
	assert(click(280,128) == -1 && first == 5);
	assert(click(280,68) == -1 && first == 1);
	assert(click(143,84) == LIST && ui.value == 2);
	assert(send_event((struct desk_event){.kind=DESK_EV_SCROLL,.x=180,.y=88,.value=-3}) == -1 && !first);
	assert(key(END) == -1 && first == 6); /* reveal the unchanged selection */
	assert(mouse(DESK_EV_MOUSE_DOWN,280,112) == -1);
	assert(mouse(DESK_EV_MOUSE_MOVE,120,-20) == -1 && first == 0);
	assert(mouse(DESK_EV_MOUSE_UP,120,-20) == -1 && !ui.pressed);
	c[LIST-1].flags = UI_READONLY;
	assert(click(144,54) == 0 && !key(ENTER));
	assert(key(PGDN) == -1 && first == 4);
	c[LIST-1].flags = UI_DISABLED;
	assert(!key(PGDN) && first == 4);
	c[LIST-1].flags = 0;
}

static void menus(void)
{
	assert(click(150,16) == -1 && ui.popup == POP);
	assert(key(PGDN) == -1 && ui.cursor == 5);
	assert(key(ESC) == -1 && !ui.popup);
	assert(key(SPACE) == -1 && ui.popup == POP && !ui.cursor);
	assert(click(170,153) == -1 && ui.top == 5);
	assert(click(170,135) == POP && ui.value == 9 && !ui.popup);
	assert(mouse(DESK_EV_MOUSE_DOWN,150,16) == -1);
	assert(mouse(DESK_EV_MOUSE_MOVE,150,75) == -1 && ui.cursor == 1);
	assert(mouse(DESK_EV_MOUSE_UP,150,75) == POP && ui.value == 1);
	assert(key(ENTER) == -1 && ui.popup);
	assert(click(10,12) == 0 && !ui.popup); /* dismiss without toggling */
	assert(key(DOWN) == -1 && ui.popup == POP);
	assert(send_event((struct desk_event){.kind=DESK_EV_KEY,.value=1,.ch='j'}) == -1);
	assert(ui.cursor == 9 && key(ENTER) == POP && ui.value == 9);
	assert(key(SPACE) == -1 && mouse(DESK_EV_DEACTIVATE,0,0) == -1 && !ui.popup);
	assert(key(ESC) == 0);
}

static void popup_damage(void)
{
	static unsigned char ref[H*STRIDE], dst[H*STRIDE];
	Surface full, live;
	surface_init(&full, ref, W, H, STRIDE);
	surface_init(&live, dst, W, H, STRIDE);
	ui = (UiState){.focus=POP};
	assert(key(SPACE) == -1);
	ui_draw(&live,&ui,c,N);
	int keys[] = {DOWN, PGDN, END, END, HOME};
	for (int k = 0; k < 5; k++) {
		UiState before = ui;
		assert(key(keys[k]) == -1);
		Rect dirty = ui_update_popup(&live,&before,&ui,c,N);
		if (!k) assert(dirty.y1 - dirty.y0 == 40);
		if (k == 3) assert(rect_empty(dirty));
		ui_draw(&full,&ui,c,N);
		assert(!memcmp(ref,dst,sizeof dst));
	}
}

static void paint(int bits, int open)
{
	static unsigned char ref[H*STRIDE], dst[H*STRIDE];
	Surface s;
	gfx_screen_bits = bits;
	palette_init();
	ui = (UiState){.focus=open ? POP : SAVE};
	if (open) assert(key(SPACE) == -1);
	memset(ref, 123, sizeof ref);
	memset(dst, 123, sizeof dst);
	surface_init(&s, ref, W, H, STRIDE);
	ui_draw(&s, &ui, c, N);
	surface_init(&s, dst, W, H, STRIDE);
	/* Every partial repaint must match a full draw and preserve its clip. */
	for (int y = 0; y < H; y += 17)
		for (int x = 0; x < W; x += 29) {
			gfx_set_clip(&s, rect_make(x,y,29,17));
			Rect clip = s.clip;
			ui_draw(&s, &ui, c, N);
			assert(!memcmp(&clip,&s.clip,sizeof clip));
			for (int j = 0; j < H; j++)
				for (int i = 0; i < STRIDE; i++) {
					int done = i < W && (j < y || (j < clip.y1 && i < clip.x1));
					int k = j*STRIDE+i;
					assert(dst[k] == (done ? ref[k] : 123));
				}
		}
}

int main(void)
{
	palette_init();
	for (int i = 0; i < 256; i++) {
		const uint8_t *rgb = desk_palette[i];
		assert(palette_nearest(rgb[0],rgb[1],rgb[2]) == i);
	}
	const char *tm = "\342\204\242";
	for (int bold = 0; bold <= 1; bold++) {
		int w = gfx_text_width(tm,bold);
		assert(!strcmp(gfx_text_tail("A\342\204\242",w,bold),tm));
		assert(!*gfx_text_tail(tm,w-1,bold));
		assert(!*gfx_text_tail("Overflow",0,bold));
	}
	tracking();
	lists();
	menus();
	popup_damage();
	paint(1,0); paint(1,1); paint(8,0); paint(8,1);
	puts("Native controls passed.");
	return 0;
}
