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

/* System 7's look (docs/desktop.md, "Control artwork"): the system font
 * by default, the List Manager's scroll bar, and 1-bit gray titles. */
static int count_ink(const Surface *s, Rect r, uint8_t ink)
{
	int n = 0;
	for (int y = r.y0; y < r.y1; y++)
		for (int x = r.x0; x < r.x1; x++) n += s->pix[y*s->stride+x] == ink;
	return n;
}
static void system7(void)
{
	static uint8_t pix[W*H];
	Surface s;
	surface_init(&s, pix, W, H, W);
	int top = 0;
	UiState u = {0};
	/* the default title is wider than UI_SMALL's, as Chicago is than the small face */
	UiControl t[2] = {{1, UI_CHECK, {6, 6, 290, 26}, "Show the time"},
	                  {2, UI_CHECK, {6, 30, 290, 50}, "Show the time", .flags = UI_SMALL}};
	gfx_fill(&s, rect_make(0,0,W,H), C_WHITE);
	ui_draw(&s, &u, t, 2);
	int right[2] = {0, 0};
	for (int k = 0; k < 2; k++)
		for (int y = t[k].r.y0; y < t[k].r.y1; y++)
			for (int x = 30; x < W; x++)
				if (pix[y*W+x] != C_WHITE && x > right[k]) right[k] = x;
	assert(right[0] > right[1]);

	/* a scroll bar over the frame's right, top and bottom lines: 16-pixel
	 * arrows, a 50% gray track, a 16-pixel white thumb at the top, and in
	 * System 7 neither arrow dimmed at the top */
	UiControl l = {1, UI_LIST, {10, 10, 160, 10 + 5*20 + 2}, .items = names, .count = 10, .first = &top};
	gfx_platinum = 0;
	gfx_fill(&s, rect_make(0,0,W,H), C_WHITE);
	ui_draw(&s, &u, &l, 1);
	int bx = l.r.x1 - 16;
	assert(pix[l.r.y0*W + bx+8] == C_BLACK && pix[(l.r.y1-1)*W + bx+8] == C_BLACK);
	Rect track = {bx+1, l.r.y0+40, bx+15, l.r.y1-20};
	int black = count_ink(&s, track, C_BLACK), area = (track.x1-track.x0)*(track.y1-track.y0);
	assert(black * 2 == area);
	Rect thumb = {bx+1, l.r.y0+17, bx+15, l.r.y0+31};
	assert(count_ink(&s, thumb, C_WHITE) == (thumb.x1-thumb.x0)*(thumb.y1-thumb.y0));
	assert(!count_ink(&s, rect_make(bx, l.r.y0, 16, 16), C_GRAY3));	/* the up arrow is not dimmed */
	/* the down arrow is the bar's last 16 rows: a press there scrolls a row */
	UiState lu = {0};
	struct desk_event e = {.kind = DESK_EV_MOUSE_DOWN, .x = bx+8, .y = l.r.y1-16};
	ui_event(&lu, &l, 1, rect_make(0,0,W,H), &e);
	e.kind = DESK_EV_MOUSE_UP;
	ui_event(&lu, &l, 1, rect_make(0,0,W,H), &e);
	assert(top == 1);
	top = 0;
	/* Platinum keeps its flat gray track */
	gfx_platinum = 1;
	gfx_fill(&s, rect_make(0,0,W,H), C_WHITE);
	ui_draw(&s, &u, &l, 1);
	assert(!count_ink(&s, (Rect){bx+1, l.r.y1-26, bx+15, l.r.y1-18}, C_BLACK));	/* under its thumb */
	gfx_platinum = 0;

	/* 1-bit: a dimmed title is grayed out (every other pixel cleared); its box stays black */
	UiControl d = {1, UI_CHECK, {6, 6, 200, 26}, "Dimmed", 1, UI_DISABLED};
	gfx_screen_bits = 1;
	gfx_fill(&s, rect_make(0,0,W,H), C_WHITE);
	ui_draw(&s, &u, &d, 1);
	Rect title = {20, 6, 200, 26};
	int on = 0, pairs = 0;
	for (int y = title.y0; y < title.y1; y++)
		for (int x = title.x0; x < title.x1-1; x++) {
			on += pix[y*W+x] != C_WHITE;
			pairs += pix[y*W+x] != C_WHITE && pix[y*W+x+1] != C_WHITE;
		}
	int gray = count_ink(&s, title, C_GRAY4);
	assert(on > 10 && !pairs && !gray);	/* black, every other pixel */
	assert(count_ink(&s, rect_make(6, 8, 16, 16), C_BLACK) > 20);
	gfx_screen_bits = 8;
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
	system7();
	paint(1,0); paint(1,1); paint(8,0); paint(8,1);
	puts("Native controls passed.");
	return 0;
}
