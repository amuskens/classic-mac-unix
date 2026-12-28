/* Native controls for indexed desktop surfaces. All geometry is in the
 * panel's content coordinates. Drawing and tracking share the same bounds. */
#include "controls.h"
#include <ctype.h>
#include <stddef.h>

/* evdev codes also used by the portable host tests. */
enum { ESC = 1, TAB = 15, ENTER = 28, SPACE = 57, KPENTER = 96, HOME = 102,
       UP, PGUP, LEFT, RIGHT, END, DOWN, PGDN };
enum { ROW = 20, BAR = 16, ARROW = 14, SB_ARROW = 16, MAX_MENU = 8 };
enum { ABOVE = -1, BELOW = -2, LINE_UP = -3, LINE_DOWN = -4, THUMB = -5, OPENING = -6 };

static int limit(int x, int hi) { return x < 0 || hi < 0 ? 0 : x > hi ? hi : x; }
static int enabled(const UiControl *c)
{
	return !(c->flags & UI_DISABLED) &&
	       ((c->kind != UI_LIST && c->kind != UI_POPUP) || c->count > 0);
}
static const UiControl *find(const UiControl *a, int n, int id)
{
	for (int i = 0; i < n; i++)
		if (a[i].id == id && enabled(a+i)) return a+i;
	return NULL;
}
static const char *item(const UiControl *c, int i)
{
	if (i >= 0 && i < c->count && c->items && c->items[i]) return c->items[i];
	return c->label ? c->label : "";
}
/* System 7 draws control titles, list cells and popup items in the system
 * font, Chicago (gfx's "bold" face). UI_SMALL asks for the small one. */
static int system_font(const UiControl *c) { return !(c->flags & UI_SMALL); }
static void arrow(Surface *s, int x, int y, int down, int ink)
{
	for (int i = 0; i < 5; i++)
		gfx_hline(s, x-i, x+i+1, y + (down ? 2-i : i-2), ink);
}
static void focus_ring(Surface *s, Rect r)
{
	/* A broken outline also works on 1-bit desktops. */
	int ink = gfx_screen_bits == 1 ? C_BLACK : C_BLUE;
	for (int x = r.x0; x < r.x1; x += 2) {
		gfx_hline(s, x, x+1, r.y0, ink);
		gfx_hline(s, x, x+1, r.y1-1, ink);
	}
	for (int y = r.y0+2; y < r.y1-1; y += 2) {
		gfx_vline(s, r.x0, y, y+1, ink);
		gfx_vline(s, r.x1-1, y, y+1, ink);
	}
}

typedef struct {
	Rect bar, thumb;
	int rows, top, max, travel;
} List;
static int rowh(const UiControl *c) { return c->rowh > 0 ? c->rowh : ROW; }
static List list_layout(const UiControl *c)
{
	Rect r = rect_inset(c->r, 1);
	List l = {.rows = (r.y1-r.y0)/rowh(c)};
	l.max = limit(c->count - l.rows, c->count);
	l.top = c->first ? limit(*c->first, l.max) : 0;
	/* As the List Manager places it: over the frame's right, top and
	 * bottom lines, arrows 16 high, a 16-pixel thumb (proportional in
	 * Platinum). */
	Rect bar = rect_make(c->r.x1-BAR, c->r.y0, BAR, c->r.y1-c->r.y0);
	if (c->flags & UI_CLASSIC) l.bar = bar;
	if (!l.max || !l.rows || !c->first) return l;
	l.bar = bar;
	int track = bar.y1-bar.y0-2*SB_ARROW;
	if (track < 1) return l;
	int size = gfx_platinum && gfx_screen_bits > 1 ? track*l.rows/c->count : 16;
	if (size < 10) size = 10;
	if (size > track) size = track;
	l.travel = limit(track-size, track);
	int y = bar.y0+SB_ARROW+(l.top*l.travel+l.max/2)/l.max;
	l.thumb = rect_make(bar.x0, y, BAR, size);
	return l;
}
/* Row hits are one-based so zero means outside a selectable part. */
static int list_hit(const UiControl *c, List l, int x, int y)
{
	if (!rect_contains(rect_inset(c->r, 1), x, y)) return 0;
	if (rect_contains(l.bar, x, y)) {
		if (y < l.bar.y0+SB_ARROW) return LINE_UP;
		if (y >= l.bar.y1-SB_ARROW) return LINE_DOWN;
		if (y < l.thumb.y0) return ABOVE;
		return y < l.thumb.y1 ? THUMB : BELOW;
	}
	int i = (y-c->r.y0-1)/rowh(c);
	return i < l.rows && l.top+i < c->count ? l.top+i+1 : 0;
}
static void draw_list(Surface *s, const UiControl *c, int part, int ink)
{
	List l = list_layout(c);
	Rect r = c->r;
	gfx_fill(s, r, C_WHITE);
	gfx_frame(s, r, ink);
	if (!rect_empty(l.bar)) {
		Rect b = l.bar;
		int off = !enabled(c);
		gfx_sb_track(s, b, l.max > 0, off);
		for (int i = 0; i < 2; i++) {
			/* System 7 dims the arrows only when there is nothing to
			 * scroll; Platinum also at the end already reached. */
			int dim = off || !l.max || (gfx_platinum && gfx_screen_bits > 1 && (i ? l.top == l.max : !l.top));
			gfx_sb_arrow(s, b.x0, i ? b.y1-SB_ARROW : b.y0, i, !dim && part == (i ? LINE_DOWN : LINE_UP), dim);
		}
		if (!rect_empty(l.thumb) && !off)
			gfx_sb_thumb(s, l.thumb.x0, l.thumb.y0, l.thumb.y1-l.thumb.y0, part == THUMB);
		r.x1 = b.x0+1;	/* the rows end at the bar's left line */
	}
	Rect clip = s->clip;
	for (int j = 0; j < l.rows && l.top+j < c->count; j++) {
		int i = l.top+j, sel = i == (part > 0 ? part-1 : c->value);
		Rect row = rect_make(r.x0+1, r.y0+1+j*rowh(c), r.x1-r.x0-2, rowh(c));
		s->clip = rect_isect(clip, row);
		if (rect_empty(s->clip)) continue;
		/* Enabled rows use the Appearance highlight colour. */
		int hilite = ink == C_BLACK ? C_SELECT : ink;
		if (sel) gfx_fill(s, row, hilite);
		if (c->row) c->row(s, row, i, sel);
		else gfx_text(s, row.x0+6, row.y0+rowh(c)-(rowh(c) >= ROW ? 6 : 4), item(c,i),
		              sel ? (hilite == ink ? C_WHITE : gfx_select_ink()) : ink, system_font(c));
		if (!enabled(c) && gfx_screen_bits == 1) gfx_gray_out(s, row);
	}
	s->clip = clip;
}

/* Place the menu above or below the field when possible. On a very
 * short panel let it cover the field, keeping every row reachable. */
typedef struct { Rect box; int rows, arrows, top; } Menu;
static Menu menu_layout(const UiControl *c, Rect bounds, int first)
{
	Rect r = c->r;
	int above = r.y0-bounds.y0, below = bounds.y1-r.y1;
	int room = above > below ? above : below;
	if (room < 2*ROW+2*ARROW+4) room = bounds.y1-bounds.y0;
	int rows = limit((room-4)/ROW, MAX_MENU);
	int pad = c->count > rows ? ARROW : 0;
	rows = limit((room-4-2*pad)/ROW, MAX_MENU);
	if (rows < 1) rows = 1;
	if (rows > c->count) rows = c->count;
	int h = rows*ROW+2*pad+2;
	int y = below >= h+2 ? r.y1 : above >= h+2 ? r.y0-h : bounds.y0;
	Rect box = {r.x0, y, r.x1, y+h};
	/* A menu in the system font is as wide as its widest item, as on the Mac. */
	if (system_font(c)) {
		int w = r.x1-r.x0;
		for (int i = 0; i < c->count; i++) {
			int iw = 20+gfx_text_width(item(c,i), 1)+10;
			if (iw > w) w = iw;
		}
		/* (two pixels of shadow; a menu near the edge moves left) */
		box.x1 = r.x0+w;
		if (box.x1 > bounds.x1-2) box.x1 = r.x1 > bounds.x1-2 ? r.x1 : bounds.x1-2;
		box.x0 = box.x1-w < r.x0 ? box.x1-w : r.x0;
		if (box.x0 < bounds.x0) box.x0 = r.x0 < bounds.x0 ? r.x0 : bounds.x0;
	}
	return (Menu){box, rows, pad, limit(first, c->count-rows)};
}
static int menu_hit(Menu m, int x, int y)
{
	if (!rect_contains(rect_inset(m.box, 1), x, y)) return 0;
	int dy = y-m.box.y0-1-m.arrows;
	if (dy < 0) return ABOVE;
	if (dy >= ROW*m.rows) return BELOW;
	return m.top+dy/ROW+1;
}
static void tick(Surface *s, int x, int y, int ink)
{
	for (int j = 0; j < 2; j++) {
		gfx_line(s, x, y+j, x+3, y+3+j, ink);
		gfx_line(s, x+3, y+3+j, x+9, y-4+j, ink);
	}
}
static void draw_menu(Surface *s, const UiControl *c, const UiState *u)
{
	Menu m = menu_layout(c, rect_make(0,0,s->w,s->h), u->top);
	Rect b = m.box, clip = s->clip;
	gfx_fill(s, rect_offset(b, 2, 2), C_BLACK);
	gfx_fill(s, b, C_WHITE);
	gfx_frame(s, b, C_BLACK);
	if (m.arrows) {
		int x = (b.x0+b.x1)/2;
		arrow(s, x, b.y0+8, 0, m.top ? C_BLACK : C_GRAY3);
		arrow(s, x, b.y1-8, 1, m.top+m.rows < c->count ? C_BLACK : C_GRAY3);
	}
	for (int j = 0; j < m.rows; j++) {
		int i = m.top+j, y = b.y0+1+m.arrows+j*ROW;
		int off = i < 64 && (c->dim >> i & 1);
		int ink = off ? C_GRAY4 : i == u->cursor ? C_WHITE : C_BLACK;
		Rect row = {b.x0+1, y, b.x1-1, y+ROW};
		s->clip = rect_isect(clip, row);
		if (rect_empty(s->clip)) continue;
		if (i == u->cursor && !off) gfx_fill(s, row, C_BLACK);
		if (i == c->value) tick(s, b.x0+5, y+10, ink);
		gfx_text(s, b.x0+20, y+14, item(c,i), ink, system_font(c));
	}
	s->clip = clip;
}
Rect ui_update_popup(Surface *s, const UiState *before, const UiState *u, const UiControl *a, int n)
{
	const UiControl *c = find(a,n,u->popup);
	if (!c || c->kind != UI_POPUP || before->popup != u->popup) return (Rect){0};
	Menu m = menu_layout(c,rect_make(0,0,s->w,s->h),u->top);
	Rect dirty = rect_inset(m.box,1), clip = s->clip;
	if (before->top == u->top) {
		if (before->cursor == u->cursor) return (Rect){0};
		int old = before->cursor - m.top, pos = u->cursor - m.top;
		dirty.y0 += m.arrows + ROW * (old < pos ? old : pos);
		dirty.y1 = m.box.y0 + 1 + m.arrows + ROW * (1 + (old > pos ? old : pos));
	}
	s->clip = dirty = rect_isect(clip,dirty);
	if (!rect_empty(dirty)) draw_menu(s,c,u);
	s->clip = clip;
	return dirty;
}
void ui_draw(Surface *s, const UiState *u, const UiControl *a, int n)
{
	Rect clip = s->clip;
	for (int i = 0; i < n; i++) {
		const UiControl *c = a+i;
		Rect r = c->r;
		int dim = !enabled(c), down = !dim && u->pressed == c->id && u->inside;
		/* 1-bit: draw in black and gray it out once (gfx_gray_out), as
		 * System 7 does; a gray ink would be dithered away as well. */
		int ink = dim && gfx_screen_bits > 1 ? C_GRAY4 : C_BLACK;
		int x = r.x0+8, y = (r.y0+r.y1)/2;
		const char *label = c->label ? c->label : "";
		if (c->kind == UI_FIELD) continue;
		if (rect_empty(rect_isect(clip,rect_inset(r, c->flags & UI_DEFAULT ? -6 : -2)))) continue;
		if (c->kind == UI_BUTTON) {
			gfx_button(s, r, label, (down ? BUTTON_DOWN : 0) | (dim ? BUTTON_DISABLED : 0) |
			           (c->flags & UI_DEFAULT ? BUTTON_DEFAULT : 0));
		} else if (c->kind == UI_LIST) {
			draw_list(s, c, down ? u->part : 0, ink);
		} else if (c->kind == UI_POPUP) {
			gfx_fill(s, rect_offset(r, 1, 1), ink);
			gfx_fill(s, r, C_WHITE);
			gfx_frame(s, r, ink);
			arrow(s, r.x1-12, y, 1, ink);
			s->clip = rect_isect(clip, (Rect){r.x0+4,r.y0+1,r.x1-22,r.y1-1});
			gfx_text(s, x+c->inset, y+4, item(c,c->value), ink, system_font(c));
			s->clip = clip;
			if (dim && gfx_screen_bits == 1) gfx_gray_out(s, rect_inset(r, 1));
		} else {
			s->clip = rect_isect(clip, r);
			if (!gfx_toggle(s,x-8,y-8,c->kind == UI_RADIO,c->value,down,ink)) {
				if (c->kind == UI_CHECK) {
					Rect b = rect_make(x-7, y-7, 14, 14);
					gfx_fill(s, b, down ? C_BLACK : C_WHITE);
					gfx_frame(s, b, ink);
					if (c->value) tick(s, x-5, y, down ? C_WHITE : ink);
				} else {
					gfx_disc(s, x, y, 6, down ? C_BLACK : C_WHITE);
					gfx_circle(s, x, y, 6, ink);
					if (c->value) gfx_disc(s, x, y, 3, down ? C_WHITE : ink);
				}
			}
			int end = gfx_text(s, x+12, y+4, label, ink, system_font(c));
			if (dim && gfx_screen_bits == 1) gfx_gray_out(s, (Rect){x+11, r.y0, end+1, r.y1});
		}
		s->clip = clip;
		if (!dim && u->focus == c->id && !(c->flags & UI_CLASSIC)) focus_ring(s, rect_inset(r, c->flags & UI_DEFAULT ? -6 : -2));
	}
	const UiControl *popup = find(a, n, u->popup);
	if (popup && popup->kind == UI_POPUP) draw_menu(s, popup, u);
}

static int radio_pair(const UiControl *a, const UiControl *b)
{
	return a && a->kind == UI_RADIO && b->kind == UI_RADIO && a->group && a->group == b->group;
}
static int tab_stop(const UiControl *a, int n, const UiControl *c)
{
	if (!enabled(c)) return 0;
	if (c->kind != UI_RADIO) return 1;
	for (int i = 0; i < n; i++)
		if (radio_pair(c,a+i) && enabled(a+i) && a[i].value) return c == a+i;
	for (const UiControl *p = a; p < c; p++)
		if (radio_pair(c,p) && enabled(p)) return 0;
	return 1;
}
static int reveal(int top, int pos, int rows)
{
	return pos < top ? pos : pos >= top+rows ? pos-rows+1 : top;
}
static int navigate(const UiControl *c, int old, int rows, const struct desk_event *e)
{
	switch (e->code) {
	case UP: return old > 0 ? old-1 : 0;
	case DOWN: return old+1;
	case HOME: return 0;
	case END: return c->count-1;
	case PGUP: return old > rows ? old-rows : 0;
	case PGDN: return old+rows;
	}
	if (e->ch > ' ' && e->ch < 127 && c->items)
		for (int j = 1; j <= c->count; j++) {
			int i = (old+j)%c->count;
			if (tolower((unsigned char)item(c,i)[0]) == tolower(e->ch)) return i;
		}
	return -1;
}
static int popup_event(UiState *u, const UiControl *c, Rect bounds, const struct desk_event *e)
{
	Menu m = menu_layout(c, bounds, u->top);
	int chosen = -1;
	if (e->kind == DESK_EV_SCROLL) {
		u->top = limit(m.top + e->value, c->count-m.rows);
		u->cursor = u->top+limit(u->cursor-u->top,m.rows-1);
		return -1;
	}
	if (e->kind == DESK_EV_KEY && e->value) {
		if (e->mods & (DESK_MOD_CTRL|DESK_MOD_ALT|DESK_MOD_META)) return 0;
		if (e->code == ESC || e->code == TAB) {
			u->popup = u->pressed = 0;
			return -1;
		}
		if (e->code == ENTER || e->code == KPENTER || e->code == SPACE) {
			if (e->value == 1) chosen = u->cursor;
		} else {
			int next = navigate(c,u->cursor,m.rows,e);
			if (next < 0) return -1;
			u->cursor = limit(next, c->count-1);
			u->top = reveal(m.top, u->cursor, m.rows);
		}
	} else if (e->kind == DESK_EV_MOUSE_DOWN || e->kind == DESK_EV_MOUSE_MOVE || e->kind == DESK_EV_MOUSE_UP) {
		int hit = menu_hit(m, e->x, e->y);
		if (e->kind == DESK_EV_MOUSE_DOWN) {
			if (!hit || e->code) {
				u->popup = u->pressed = 0;
				return -1;
			}
			u->pressed = c->id;
			u->part = hit;
		} else if (u->pressed != c->id) return 0;
		if (hit > 0) u->cursor = hit-1;
		if (e->kind == DESK_EV_MOUSE_UP) {
			u->pressed = 0;
			if (u->part == OPENING && rect_contains(c->r,e->x,e->y)) return -1;
			if (hit == ABOVE || hit == BELOW) {
				u->top = limit(m.top + (hit == ABOVE ? -m.rows : m.rows), c->count-m.rows);
				u->cursor = u->top;
			} else if (hit > 0) chosen = hit-1;
			else u->popup = 0;
		}
	} else return 0;
	if (chosen < 0 || chosen >= c->count) return -1;
	if (chosen < 64 && (c->dim >> chosen & 1)) return -1;	/* dimmed: the menu stays */
	u->popup = u->pressed = 0;
	u->value = chosen;
	return c->id;
}
static int activate(UiState *u, const UiControl *c)
{
	u->value = c->kind == UI_CHECK ? !c->value : c->kind == UI_LIST ? c->value : 1;
	return c->id;
}
int ui_event(UiState *u, const UiControl *a, int n, Rect bounds, const struct desk_event *e)
{
	if (e->kind == DESK_EV_DEACTIVATE || e->kind == DESK_EV_CLOSE ||
	    (e->kind == DESK_EV_MOUSE_UP && e->value == DESK_CANCEL)) {
		int changed = u->pressed || u->popup || u->focus;
		*u = (UiState){0};
		return changed ? -1 : 0;
	}
	const UiControl *c = find(a,n,u->focus);
	if (u->popup) {
		if (c && c->kind == UI_POPUP && u->popup == c->id)
			return popup_event(u,c,bounds,e);
		u->popup = u->pressed = 0;
		return -1;
	}
	if (e->kind == DESK_EV_SCROLL && !u->pressed) {
		for (int i = 0; i < n; i++) {
			c = a+i;
			if (c->kind == UI_LIST && c->first && enabled(c) && rect_contains(c->r,e->x,e->y)) {
				List l = list_layout(c);
				int lines = e->value;
				*c->first = limit(l.top+lines,l.max);
				return *c->first != l.top ? -1 : 0;
			}
		}
		return 0;
	}
	if (e->kind == DESK_EV_KEY) {
		if (!e->value || e->mods & (DESK_MOD_CTRL|DESK_MOD_ALT|DESK_MOD_META)) return 0;
		int key = e->code, enter = key == ENTER || key == KPENTER;
		if (u->pressed) {
			if (key == ESC) u->pressed = 0;
			return -1;
		}
		if (key == TAB) {
			int dir = e->mods & DESK_MOD_SHIFT ? -1 : 1;
			int i = c ? (int)(c-a) : dir > 0 ? -1 : 0;
			for (int j = 0; j < n; j++) {
				i = (i+dir+n)%n;
				if (tab_stop(a,n,a+i)) { u->focus = a[i].id; break; }
			}
			return -1;
		}
		if (c && c->kind == UI_RADIO && (key == UP || key == DOWN || key == LEFT || key == RIGHT)) {
			int dir = key == UP || key == LEFT ? -1 : 1;
			int i = c-a;
			for (int j = 1; j < n; j++) {
				i = (i+dir+n)%n;
				if (radio_pair(c,a+i) && enabled(a+i)) {
					u->focus = a[i].id;
					return activate(u,a+i);
				}
			}
			return -1;
		}
		if (c && c->kind == UI_LIST) {
			List l = list_layout(c);
			if (c->flags & UI_READONLY) {
				if (!c->first) return 0;
				int top = navigate(c,l.top,l.rows,e);
				if (top < 0) return 0;
				*c->first = limit(top,l.max);
				return -1;
			}
			if ((enter || key == SPACE) && c->value >= 0 && c->value < c->count)
				return e->value == 1 ? activate(u,c) : -1;
			if (enter || key == SPACE) return -1;
			int next = navigate(c,c->value,l.rows,e);
			if (next < 0) return 0;
			u->value = limit(next,c->count-1);
			if (c->first) *c->first = reveal(l.top,u->value,l.rows);
			return u->value == c->value ? -1 : c->id;
		}
		if (c && c->kind == UI_POPUP && (key == UP || key == DOWN || key == SPACE || enter)) {
			if (e->value != 1) return -1;
		} else {
			if (c && ((key == SPACE && c->kind != UI_FIELD) || (enter && c->kind == UI_BUTTON)))
				return e->value == 1 ? activate(u,c) : -1;
			if (enter)
				for (int i = 0; i < n; i++)
					if (a[i].kind == UI_BUTTON && (a[i].flags & UI_DEFAULT) && enabled(a+i))
						return e->value == 1 ? activate(u,a+i) : -1;
			return 0;
		}
	} else if (e->kind == DESK_EV_MOUSE_DOWN && !e->code) {
		u->pressed = 0;
		for (int i = 0; i < n; i++)
			if (rect_contains(a[i].r, e->x, e->y)) {
				c = a+i;
				if (!enabled(c)) return -1;
				u->focus = c->id;
				if (c->kind == UI_FIELD) return -1;
				u->pressed = c->id;
				u->inside = 1;
				u->part = OPENING;
				if (c->kind == UI_LIST) {
					List l = list_layout(c);
					u->part = list_hit(c,l,e->x,e->y);
					if (u->part > 0 && (c->flags & UI_READONLY)) {
						u->pressed = 0;
						return -1; /* redraw focus, without selecting a row */
					}
					u->grab = e->y-l.thumb.y0;
				}
				break;
			}
		if (!u->pressed) return 0;
		if (c->kind != UI_POPUP) return -1;
	} else if (u->pressed && (e->kind == DESK_EV_MOUSE_MOVE ||
	                         (e->kind == DESK_EV_MOUSE_UP && !e->code))) {
		if (!c || u->pressed != c->id) { u->pressed = 0; return -1; }
		int up = e->kind == DESK_EV_MOUSE_UP;
		if (up) u->pressed = 0;
		int inside = rect_contains(c->r,e->x,e->y), was = u->inside;
		u->inside = inside;
		if (c->kind != UI_LIST)
			return up ? inside ? activate(u,c) : -1 : inside != was ? -1 : 0;
		List l = list_layout(c);
		int hit = list_hit(c,l,e->x,e->y);
		if (u->part == THUMB && l.travel) {
			int y = limit(e->y-u->grab-l.bar.y0-SB_ARROW,l.travel);
			int top = (y*l.max+l.travel/2)/l.travel;
			*c->first = top;
			return up || top != l.top ? -1 : 0;
		}
		if (!up) {
			if (hit > 0 && u->part > 0 && u->part != hit) { u->part = hit; return -1; }
			return inside != was ? -1 : 0;
		}
		if (hit && hit == u->part) {
			if (hit > 0) {
				if (c->flags & UI_READONLY) return -1;
				u->value = hit-1;
				return c->id;
			}
			int step = hit == ABOVE ? -l.rows : hit == BELOW ? l.rows : hit == LINE_UP ? -1 : 1;
			*c->first = limit(l.top+step,l.max);
		}
		return -1;
	} else return 0;

	u->popup = c->id;
	u->cursor = limit(c->value,c->count-1);
	u->top = reveal(0,u->cursor,menu_layout(c,bounds,0).rows);
	return -1;
}
