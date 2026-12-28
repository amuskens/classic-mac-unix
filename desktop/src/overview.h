/* Included by workspace.h. Geometry is rebuilt from the live window list.
 * Keep IDs, never client pointers, between animation frames and drag events. */
/* Progress runs from 0 to OV_STEPS. The Speed setting's frame period
 * times OV_STEPS/OV_UNIT is the length of the transition; frames come
 * every cadence ms and take their position from the clock. */
enum { OV_STEPS = 64, OV_UNIT = 8, OV_EDGE_LIMIT = 8, OV_CADENCE = 16 };
static struct {
	int style, frame_ms, cadence, late, from;
	size_t budget;
	int step, direction, finishing, focus, pressed, x, y, dragging, target, select, destination;
	uint32_t next, t0;
	Rect ghost;
	/* Geometry shared by the edge repaints within one outline tick. */
	Rect boxes[OV_EDGE_LIMIT];
	int nboxes;
} ov;

typedef struct {
	Win *win;
	Rect box, group;
	int count;
} Preview;

static const char *ov_name(Win *w)
{
	if ((w->flags & DESK_WF_FINDER) && (w->flags & DESK_WF_ZOOM)) return "Finder";
	if (w->flags & DESK_WF_TERMINAL) return "Terminal";
	if (w->flags & DESK_WF_BROWSER) return "Expedition";
	return *w->title ? w->title : "Untitled";
}

static int ov_top(void)
{
	int h = wm_screen->h / 7;
	return (h > 100 ? 100 : h < 54 ? 54 : h) + 32;
}

/* Keep four readable miniatures even at 512 x 342. Page by the whole
 * strip so the targets stay put as spaces are added or removed. */
enum { OV_SLOTS = 4 };
enum { OV_NONE, OV_ADD, OV_REMOVE, OV_PREV, OV_NEXT };
static int ov_page;

static void ov_reveal(int j)
{
	if (j >= space_count) j = space_count - 1;
	if (j < 0) j = 0;
	int page = j / OV_SLOTS * OV_SLOTS;
	if (page != ov_page) ov.target = -1;
	ov_page = page;
}

static int ov_page_by(int delta)
{
	if (delta < 0 && ov_page) ov_reveal(ov_page - 1);
	else if (delta > 0 && space_count - ov_page > OV_SLOTS) ov_reveal(ov_page + OV_SLOTS);
	else return 0;
	return 1;
}

static Rect space_box(int j)
{
	if (j < ov_page || j >= space_count || j - ov_page >= OV_SLOTS) return (Rect){0};
	int pitch = (wm_screen->w - 116) / OV_SLOTS;
	int max = ov_top() * 3 / 2;
	if (pitch > max) pitch = max;
	return rect_make((wm_screen->w - pitch*OV_SLOTS)/2 + pitch*(j-ov_page) + 4,
	                 6, pitch-8, ov_top()-12);
}

static int ov_space_at(int x, int y)
{
	for (int i = ov_page; i < space_count && i-ov_page < OV_SLOTS; i++)
		if (rect_contains(space_box(i), x, y)) return i;
	return -1;
}

static Rect ov_control(int action)
{
	int x = action == OV_PREV ? 46 : wm_screen->w - (action == OV_NEXT ? 46 : 18);
	return rect_make(x-11, ov_top()/2-11, 23, 23);
}

static Rect ov_remove_box(Rect b)
{
	return rect_make(b.x1-17, b.y0+2, 15, 15);
}

static int ov_action_at(int x, int y)
{
	if (rect_contains(ov_control(OV_ADD), x, y)) return OV_ADD;
	if (space_count > OV_SLOTS) {
		if (rect_contains(ov_control(OV_PREV), x, y)) return OV_PREV;
		if (rect_contains(ov_control(OV_NEXT), x, y)) return OV_NEXT;
	}
	int j = ov_space_at(x,y);
	if (j >= 0 && rect_contains(ov_remove_box(space_box(j)), x, y) && space_removable(j))
		return OV_REMOVE;
	return OV_NONE;
}

/* Choose rows to suit the screen, then centre the last incomplete row. */
static Rect ov_cell(Rect area, int i, int n)
{
	int width = area.x1-area.x0, height = area.y1-area.y0, cols = 1;
	while (cols < n && cols*(cols+1)*height*4 < n*width*3) cols++;
	int rows = (n+cols-1)/cols, row = i/cols;
	int w = width/cols, h = height/rows;
	int used = n-row*cols < cols ? n-row*cols : cols;
	return rect_make(area.x0+(width-used*w)/2+(i%cols)*w, area.y0+row*h, w, h);
}

static int ov_layout(Preview *out)
{
	Win *heads[MAX_WINDOWS];
	int groups = 0, n = 0;
	for (int i = 0; i < wm_nwins; i++) {
		Win *w = wm_wins[i];
		if (!workspace_window(w) || w->space != space) continue;
		int j = 0;
		while (j < groups && strcmp(ov_name(heads[j]), ov_name(w))) j++;
		if (j == groups) heads[groups++] = w;
	}
	Rect field = {6, ov_top()+4, wm_screen->w-6, wm_screen->h-4};
	for (int g = 0; g < groups; g++) {
		int start = n;
		for (int j = 0; j < wm_nwins; j++) {
			Win *w = wm_wins[j];
			if (workspace_window(w) && w->space == space && !strcmp(ov_name(heads[g]), ov_name(w)))
				out[n++] = (Preview){.win = w};
		}
		Rect area = rect_inset(ov_cell(field, g, groups), 4);
		/* Preserve a usable hit area on compact screens at high counts. */
		int compact = area.y1-area.y0 < 54;
		out[start].count = compact ? 0 : n-start;
		if (!compact) area.y1 -= 26;
		int bottom = area.y0;
		for (int j = start; j < n; j++) {
			Win *w = out[j].win;
			Rect cell = ov_cell(area, j-start, n-start);
			Rect b = rect_inset(cell, cell.y1-cell.y0 < 24 ? 2 : 5);
			Rect src = window_area(w);
			int seamless = !w->exclusive && (w->flags & DESK_WF_APP);
			int sw = seamless ? src.x1-src.x0 : w->bw;
			int sh = seamless ? src.y1-src.y0 : w->bh;
			int width = b.x1-b.x0, height = b.y1-b.y0;
			/* Reserve the full-size title strip before fitting the content. */
			int bar = width >= 56 && height >= 42 ? 17 : 0;
			if (sw > 0 && sh > 0 && width > 2 && height > bar+2) {
				width -= 2;
				height -= bar+2;
				if (width > sw) width = sw;
				if (height > sh) height = sh;
				if (width*sh > height*sw) width = height*sw/sh;
				else height = width*sh/sw;
				width += 2;
				height += bar+2;
			}
			out[j].box = rect_make((b.x0+b.x1-width)/2, (b.y0+b.y1-height)/2, width, height);
			if (out[j].box.y1 > bottom) bottom = out[j].box.y1;
		}
		if (!compact) {
			char name[DESK_TITLE_LEN+16];
			if (n-start > 1) snprintf(name, sizeof name, "%s (%d)", ov_name(heads[g]), n-start);
			else snprintf(name, sizeof name, "%s", ov_name(heads[g]));
			int width = gfx_text_width(name,1)+36;
			if (width > area.x1-area.x0) width = area.x1-area.x0;
			out[start].group = rect_make((area.x0+area.x1-width)/2,bottom+7,width,22);
		}
	}
	return n;
}

static int ov_hit(Preview *list, int n, int x, int y)
{
	for (int i = 0; i < n; i++)
		if (rect_contains(rect_inset(list[i].box, -3), x, y) ||
		    rect_contains(list[i].group, x, y)) return list[i].win->id;
	return 0;
}

/* Smoothstep, 0..OV_EASE_FULL: gentle start and finish, fastest midway. */
#define OV_EASE_FULL 4096
static int ov_ease(int step)
{
	if (step <= 0) return 0;
	if (step >= OV_STEPS) return OV_EASE_FULL;
	int p = step * OV_EASE_FULL / OV_STEPS;
	return p * p / OV_EASE_FULL * (3 * OV_EASE_FULL - 2 * p) / OV_EASE_FULL;
}

static Rect ov_frame_at(Preview *p, int step)
{
	Rect b = p->box;
	if (step >= OV_STEPS) return b;
	Rect a = p->win->exclusive ? screen_rect() : window_area(p->win);
	if (p->win->minimized && p->win->id != ov.select) a = rect_make((b.x0+b.x1)/2-12, wm_screen->h-30, 24, 20);
	int full = OV_EASE_FULL, t = ov_ease(step);
	return (Rect){a.x0+(b.x0-a.x0)*t/full, a.y0+(b.y0-a.y0)*t/full,
	              a.x1+(b.x1-a.x1)*t/full, a.y1+(b.y1-a.y1)*t/full};
}

static Rect ov_frame(Preview *p)
{
	return ov_frame_at(p,ov.step);
}

static Rect ov_expansion(int step)
{
	Rect a = rect_inset(space_box(ov.destination),2);
	a.y1 -= 17;
	int t = ov_ease(step), full = OV_EASE_FULL;
	int w = wm_screen->w, h = wm_screen->h;
	return (Rect){a.x0*t/full, a.y0*t/full,
	              w+(a.x1-w)*t/full, h+(a.y1-h)*t/full};
}

static void ov_outline(Surface *s, Rect b)
{
	if (rect_empty(b)) return;
	gfx_frame(s,b,C_BLACK);
	if (b.x1-b.x0 > 2 && b.y1-b.y0 > 2) gfx_frame(s,rect_inset(b,1),C_WHITE);
}

static void ov_paint_edges(Rect b)
{
	if (rect_empty(b)) return;
	if (b.x1-b.x0 <= 4 || b.y1-b.y0 <= 4) {
		paint(b);
		return;
	}
	paint((Rect){b.x0,b.y0,b.x1,b.y0+2});
	paint((Rect){b.x0,b.y1-2,b.x1,b.y1});
	paint((Rect){b.x0,b.y0+2,b.x0+2,b.y1-2});
	paint((Rect){b.x1-2,b.y0+2,b.x1,b.y1-2});
}

static void ov_label(Rect b, const char *title, int active)
{
	Surface *s = wm_screen;
	int n = strlen(title), width = b.x1-b.x0;
	if (width < 10) return;
	while (n && gfx_text_width_n(title,n,1) > width-8) n--;
	int x = (b.x0+b.x1-gfx_text_width_n(title,n,1))/2;
	gfx_fill(s, b, active ? C_BLACK : C_WHITE);
	gfx_frame(s, b, C_BLACK);
	gfx_text_n(s, x, (b.y0+b.y1)/2+5, title, n, active ? C_WHITE : C_BLACK, 1);
}

/* Keep only reusable, indexed images. The rail and the card can have
 * different scales. Transient animation sizes draw directly. */
enum { OV_DIRECT, OV_CARD, OV_RAIL, OV_GHOST };
typedef struct {
	int id, kind;
	Surface image;
	Rect dirty;
} OvImage;
static OvImage ov_images[2*MAX_WINDOWS+1];
static size_t ov_bytes;

static void ov_discard(OvImage *entry)
{
	ov_bytes -= entry->image.w * entry->image.h;
	free(entry->image.pix);
	*entry = (OvImage){0};
}

static void ov_forget(int id)
{
	for (unsigned i = 0; i < sizeof ov_images / sizeof ov_images[0]; i++)
		if (ov_images[i].id && (!id || ov_images[i].id == id))
			ov_discard(&ov_images[i]);
}

static OvImage *ov_image(int id, int kind, int width, int height)
{
	if (!ov.budget) return NULL;
	OvImage *slot = NULL;
	for (unsigned i = 0; i < sizeof ov_images / sizeof ov_images[0]; i++) {
		OvImage *e = &ov_images[i];
		if (!e->id) slot = e;
		if (e->kind != kind || (kind != OV_GHOST && e->id != id)) continue;
		if (e->id == id && e->image.w == width && e->image.h == height) return e;
		ov_discard(e);
		slot = e;
		break;
	}
	if (!slot || width > (ov.budget - ov_bytes) / height) return NULL;
	size_t bytes = (size_t)width * height;
	uint8_t *pixels = malloc(bytes);
	if (!pixels) return NULL;
	ov_bytes += bytes;
	slot->kind = kind;
	slot->id = id;
	surface_init(&slot->image,pixels,width,height,width);
	slot->dirty = slot->image.clip;
	return slot;
}

/* A dedicated Space shows the entire Mac screen, including the guest
 * desktop and menu bar. Ordinary Spaces only show exposed windows. */
static Rect ov_source(Win *w)
{
	return !w->exclusive && (w->flags & DESK_WF_APP) ? window_area(w)
		: rect_make(0,0,w->bw,w->bh);
}

static void ov_thumbnail(Surface *s, Win *w, Rect map, int kind)
{
	if (rect_empty(rect_isect(map,s->clip))) return;
	int bg = w->exclusive ? C_BLACK : C_WHITE;
	Rect src = ov_source(w), dest = thumbnail_fit(src,map);
	if (!w->buf || rect_empty(dest)) {
		gfx_fill(s,map,bg);
		return;
	}
	/* Clear only the letterbox margins. The image covers the rest. */
	if (dest.x0 > map.x0) gfx_fill(s,(Rect){map.x0,map.y0,dest.x0,map.y1},bg);
	if (dest.x1 < map.x1) gfx_fill(s,(Rect){dest.x1,map.y0,map.x1,map.y1},bg);
	if (dest.y0 > map.y0) gfx_fill(s,(Rect){dest.x0,map.y0,dest.x1,dest.y0},bg);
	if (dest.y1 < map.y1) gfx_fill(s,(Rect){dest.x0,dest.y1,dest.x1,map.y1},bg);
	if (rect_empty(rect_isect(dest,s->clip))) return;
	int width = dest.x1-dest.x0, height = dest.y1-dest.y0;
	OvImage *e = kind ? ov_image(w->id,kind,width,height) : NULL;
	if (!e || !rect_empty(e->dirty)) {
		Surface *out = e ? &e->image : s;
		Rect box = e ? out->clip : dest;
		Rect clip = e ? e->dirty : s->clip;
		if (!w->exclusive && (w->flags & DESK_WF_APP)) {
			gfx_fill(out,rect_isect(box,clip),C_WHITE);
			for (int i = 0; i < w->nrects; i++)
				thumbnail_part(out,w,src,box,w->rects[i],clip);
		} else thumbnail_part(out,w,src,box,src,clip);
		if (e) e->dirty = (Rect){0};
	}
	if (e) gfx_blit(s,dest.x0,dest.y0,e->image.pix,width,width,height,NULL);
}

static Rect ov_miniature(Win *win, Rect map)
{
	Rect a = window_area(win);
	int w = map.x1-map.x0, h = map.y1-map.y0;
	return (Rect){map.x0+a.x0*w/wm_screen->w, map.y0+a.y0*h/wm_screen->h,
	              map.x0+a.x1*w/wm_screen->w, map.y0+a.y1*h/wm_screen->h};
}

static void ov_map(Rect map, int j, Rect clip, int kind)
{
	Surface *s = wm_screen;
	Win *owner = space_owner(j);
	if (owner) {
		ov_thumbnail(s,owner,map,kind);
		return;
	}
	int mono = gfx_screen_bits <= 4;
	Win *desktop = desktop_window();
	gfx_pattern(s, map, desk_pat, mono ? C_BLACK : C_DESK_FG, mono ? C_WHITE : C_DESK_BG);
	if (desktop) thumbnail(s,desktop,map,clip);
	gfx_set_clip(s, rect_isect(clip,map));
	for (int i = wm_nwins-1; i >= 0; i--) {
		Win *win = wm_wins[i];
		if (!workspace_window(win) || win->space != j || win->minimized) continue;
		Rect r = ov_miniature(win,map);
		if (rect_empty(rect_isect(r,s->clip))) continue;
		if (win->shaded) gfx_fill(s, r, C_WHITE);
		gfx_frame(s, r, C_BLACK);
		if (!win->shaded) ov_thumbnail(s,win,rect_inset(r,1),kind);
	}
	gfx_set_clip(s,clip);
}

static void ov_controls(void)
{
	Surface *s = wm_screen;
	Rect add = ov_control(OV_ADD);
	int x = add.x0+11, y = add.y0+11;
	gfx_button(s,add,"",0);
	gfx_fill(s,rect_make(x-5,y-1,11,3),C_BLACK);
	gfx_fill(s,rect_make(x-1,y-5,3,11),C_BLACK);
	if (space_count <= OV_SLOTS) return;
	for (int dir = -1; dir <= 1; dir += 2) {
		Rect b = ov_control(dir < 0 ? OV_PREV : OV_NEXT);
		int dim = dir < 0 ? !ov_page : space_count-ov_page <= OV_SLOTS;
		gfx_button(s,b,"",dim ? BUTTON_DISABLED : 0);
		for (int k = 0; k < 6; k++) {
			int col = b.x0+11+dir*(3-k);
			if (!dim || gfx_screen_bits > 1 || !(k&1))
				gfx_vline(s,col,y-k,y+k+1,dim && gfx_screen_bits > 1 ? C_GRAY4 : C_BLACK);
		}
	}
	char page[32];
	snprintf(page,sizeof page,"%d/%d",1+ov_page/OV_SLOTS,1+(space_count-1)/OV_SLOTS);
	int width = gfx_text_width(page,0);
	if (width <= 52) gfx_text(s,(58-width)/2,y+29,page,C_BLACK,0);
}

static void ov_rail(Rect clip)
{
	Surface *s = wm_screen;
	Rect rail = {0, 0, s->w, ov_top()};
	if (rect_empty(rect_isect(rail, clip))) return;
	int mono = gfx_screen_bits <= 4;
	gfx_fill(s, rail, mono ? C_WHITE : C_GRAY2);
	gfx_hline(s, 0, s->w, rail.y0, C_WHITE);
	gfx_hline(s, 0, s->w, rail.y1-2, C_GRAY4);
	gfx_hline(s, 0, s->w, rail.y1-1, C_BLACK);
	ov_controls();
	for (int j = ov_page; j < space_count && j-ov_page < OV_SLOTS; j++) {
		Rect b = space_box(j);
		if (rect_empty(rect_isect(clip, rect_inset(b,-3)))) continue;
		Rect map = rect_inset(b, 2);
		map.y1 -= 17;
		int hot = j == ov.target;
		gfx_fill(s, rect_offset(b,1,1), C_BLACK);
		gfx_fill(s, b, (hot || j == space) ? C_BLACK : C_WHITE);
		gfx_frame(s, b, C_BLACK);
		ov_map(map,j,clip,OV_RAIL);
		char label[24];
		Win *owner = space_owner(j);
		if (!owner) snprintf(label,sizeof label,"Space %d",j+1);
		ov_label((Rect){b.x0,b.y1-18,b.x1,b.y1},owner ? ov_name(owner) : label,j == space || hot);
		if (space_removable(j)) {
			Rect close = ov_remove_box(b);
			gfx_fill(s,close,C_WHITE);
			gfx_frame(s,close,C_BLACK);
			gfx_line(s,close.x0+4,close.y0+4,close.x1-5,close.y1-5,C_BLACK);
			gfx_line(s,close.x0+4,close.y1-5,close.x1-5,close.y0+4,C_BLACK);
		}
		if (hot || j == space) {
			gfx_frame(s,rect_inset(b,-2), mono ? C_BLACK : C_HILITE);
			gfx_frame(s,rect_inset(b,-1), mono ? C_WHITE : hot ? C_FACE1 : C_FACE2);
		}
	}
}

static Rect ov_content(Rect b)
{
	Rect box = rect_inset(b,1);
	if (b.y1-b.y0 >= 42 && b.x1-b.x0 >= 56) box.y0 += 17;
	return box;
}

static void ov_preview(Preview *p, Rect clip)
{
	Surface *s = wm_screen;
	Win *w = p->win;
	Rect b = ov_frame(p);
	if (rect_empty(b) || rect_empty(rect_isect(clip,rect_inset(b,-4)))) return;
	int hot = ov.focus == w->id && ov.step == OV_STEPS;
	if (hot) {
		gfx_frame(s,rect_inset(b,-3),C_BLACK);
		gfx_frame(s,rect_inset(b,-2),gfx_screen_bits <= 4 ? C_WHITE : C_FACE1);
		gfx_frame(s,rect_inset(b,-1),C_WHITE);
	} else {
		gfx_fill(s,(Rect){b.x1,b.y0+2,b.x1+2,b.y1+2},C_BLACK);
		gfx_fill(s,(Rect){b.x0+2,b.y1,b.x1,b.y1+2},C_BLACK);
	}
	if (rect_empty(rect_isect(clip,b))) return;
	gfx_frame(s,b,C_BLACK);
	Rect dest = ov_content(b);
	if (dest.y0 > b.y0+1 && clip.y0 < dest.y0) {
		Rect bar = {dest.x0,b.y0+1,dest.x1,dest.y0-1};
		gfx_fill(s,bar,gfx_screen_bits <= 4 ? C_WHITE : C_GRAY1);
		for (int y = bar.y0+3; y < bar.y1-2; y+=2)
			gfx_hline(s,bar.x0+3,bar.x1-3,y,C_BLACK);
		int width = gfx_text_width(w->title,1)+12;
		if (width > bar.x1-bar.x0-8) width = bar.x1-bar.x0-8;
		Rect label = rect_make((bar.x0+bar.x1-width)/2,bar.y0,width,16);
		gfx_fill(s,label,C_WHITE);
		gfx_set_clip(s,rect_isect(clip,rect_inset(label,1)));
		gfx_text(s,label.x0+5,label.y0+13,w->title,C_BLACK,1);
		gfx_set_clip(s,clip);
		gfx_hline(s,bar.x0,bar.x1,bar.y1,C_BLACK);
	}
	ov_thumbnail(s,w,dest,ov.step == OV_STEPS ? OV_CARD : OV_DIRECT);
}

static void ov_group(Preview *p, Rect clip)
{
	Surface *s = wm_screen;
	const char *app = ov_name(p->win);
	char name[DESK_TITLE_LEN+16];
	if (p->count > 1) snprintf(name, sizeof name, "%s (%d)", app, p->count);
	else snprintf(name, sizeof name, "%s", app);
	Rect tag = p->group;
	if (tag.x1-tag.x0 < 24 || rect_empty(rect_isect(clip,rect_inset(tag,-1)))) return;
	gfx_fill(s,rect_offset(tag,1,1),C_BLACK);
	gfx_fill(s,tag,C_WHITE);
	gfx_frame(s,tag,C_BLACK);
	Tile art = {p->win,-1,app};
	for (int k=0; k<npins; k++)
		if (!strcmp(app,pinned[k].name)) { art.pin = k; break; }
	int kind = !strcmp(app,"Finder") ? TILE_FINDER :
	           (p->win->flags & DESK_WF_TERMINAL) ? TILE_TERM :
	           (p->win->flags & DESK_WF_BROWSER) ? TILE_WEB : TILE_APP;
	uint8_t pixels[32*32];
	tile_art(pixels,&art,kind,C_WHITE);
	int x = tag.x0+4, y = tag.y0+3;
	for (int v=0; v<16; v++)
		for (int u=0; u<16; u++)
			if (rect_contains(clip,x+u,y+v))
				s->pix[(y+v)*s->stride+x+u] = pixels[2*v*32+2*u];
	gfx_set_clip(s,rect_isect(clip,rect_inset(tag,2)));
	gfx_text(s,x+21,y+13,name,C_BLACK,1);
	gfx_set_clip(s,clip);
}

static void draw_overview(Rect clip)
{
	Surface *s = wm_screen;
	Preview list[MAX_WINDOWS];
	gfx_set_clip(s,clip);
	Rect field = clip;
	if (field.y0 < ov_top()) field.y0 = ov_top();
	gfx_pattern(s,field,desk_pat,gfx_screen_bits <= 4 ? C_WHITE : C_DESK_FG,
	            gfx_screen_bits <= 4 ? C_BLACK : C_HILITE);
	ov_rail(clip);
	if (!rect_empty(space_box(ov.destination))) {
		/* Expand the chosen miniature into its full desktop. */
		Rect map = ov_expansion(ov.step);
		if (ov.style == MISSION_BOXES) {
			ov_outline(s,map);
			return;
		}
		ov_map(map,ov.destination,clip,OV_DIRECT);
		gfx_frame(s,map,C_BLACK);
		return;
	}
	if (ov.nboxes) {
		for (int i = ov.nboxes-1; i >= 0; i--) ov_outline(s,ov.boxes[i]);
		return;
	}
	int n = ov.step == OV_STEPS && clip.y1 <= ov_top() ? 0 : ov_layout(list);
	if (ov.style == MISSION_BOXES && ov.step < OV_STEPS) {
		for (int i = n-1; i >= 0; i--) ov_outline(s,ov_frame(list+i));
		return;
	}
	Preview *selected = NULL;
	for (int i = n-1; i >= 0; i--) {
		if (list[i].win->id == ov.select) selected = list+i;
		else ov_preview(list+i,clip);
	}
	if (selected) ov_preview(selected,clip);
	if (ov.step == OV_STEPS) {
		for (int i = 0; i < n; i++)
			if (list[i].count) ov_group(list+i,clip);
		if (!n && clip.y1 > ov_top()) ov_label(rect_make(s->w/2-76,(s->h+ov_top())/2-11,152,22),"No open windows",0);
	}
	if (ov.dragging) {
		Win *w = wm_find(ov.pressed);
		if (w && workspace_window(w)) {
			if (ov.style == MISSION_BOXES) {
				ov_outline(s,ov.ghost);
				return;
			}
			gfx_fill(s,ov.ghost,C_WHITE);
			gfx_frame(s,ov.ghost,C_BLACK);
			ov_thumbnail(s,w,rect_inset(ov.ghost,2),OV_GHOST);
		}
	}
}

static Rect ov_project(Rect src, Rect box, Rect damage)
{
	Rect dest = thumbnail_fit(src,box);
	if (rect_empty(dest)) return (Rect){0};
	return thumbnail_project(src,dest,damage);
}

static void ov_damage(Win *w, Rect damage)
{
	Rect src = ov_source(w);
	damage = rect_isect(damage,src);
	if (!w->exclusive && (w->flags & DESK_WF_APP)) {
		Rect visible = {0};
		for (int i = 0; i < w->nrects; i++)
			visible = rect_union(visible,rect_isect(damage,w->rects[i]));
		damage = visible;
	}
	if (rect_empty(damage)) return;
	for (unsigned i = 0; i < sizeof ov_images / sizeof ov_images[0]; i++) {
		OvImage *e = &ov_images[i];
		if (e->id == w->id)
			e->dirty = rect_union(e->dirty,thumbnail_project(src,e->image.clip,damage));
	}
	if (ov.destination >= 0) return; /* animation tick repaints the whole map */
	if (w->flags & DESK_WF_DESKTOP) {
		for (int j = ov_page; j < space_count && j-ov_page < OV_SLOTS; j++) {
			if (space_owner(j)) continue;
			Rect map = rect_inset(space_box(j),2);
			map.y1 -= 17;
			paint(ov_project(src,map,damage));
		}
		return;
	}
	if (!workspace_window(w)) return;
	Rect map = space_box(w->space);
	if (!rect_empty(map) && (w->exclusive || (!w->minimized && !w->shaded))) {
		map = rect_inset(map,2);
		map.y1 -= 17;
		Rect box = w->exclusive ? map : rect_inset(ov_miniature(w,map),1);
		paint(rect_isect(map,ov_project(src,box,damage)));
	}
	if (w->space != space || (ov.style == MISSION_BOXES && ov.step < OV_STEPS)) return;
	Preview list[MAX_WINDOWS];
	int n = ov_layout(list);
	for (int i = 0; i < n; i++)
		if (list[i].win == w) {
			Rect box = ov_content(ov_frame(list+i));
			paint(ov_project(src,box,damage));
			break;
		}
	if (ov.style != MISSION_BOXES && ov.dragging && ov.pressed == w->id)
		paint(ov_project(src,rect_inset(ov.ghost,2),damage));
}

static void ov_focus(Preview *list, int n, int id)
{
	if (id == ov.focus) return;
	int old = ov.focus;
	ov.focus = id;
	/* Only the shadow and focus ring outside the card change. */
	for (int i=0; i<n; i++) {
		if (list[i].win->id != old && list[i].win->id != id) continue;
		Rect b = ov_frame(list+i), r = rect_inset(b,-3);
		paint((Rect){r.x0,r.y0,r.x1,b.y0});
		paint((Rect){r.x0,b.y1,r.x1,r.y1});
		paint((Rect){r.x0,b.y0,b.x0,b.y1});
		paint((Rect){b.x1,b.y0,r.x1,b.y1});
	}
}

static void ov_pointer(void)
{
	if (ov.direction) return;
	int x = wm_ptr_x, y = wm_ptr_y;
	if (ov.pressed && !ov.dragging && abs(x-ov.x)+abs(y-ov.y) >= 5)
		ov.dragging = 1;
	if (ov.dragging) {
		Rect old = ov.ghost;
		ov.ghost = rect_make(x-40,y-24,80,48);
		if (ov.style == MISSION_BOXES) {
			ov_paint_edges(old);
			ov_paint_edges(ov.ghost);
		} else paint_pair(old,ov.ghost);
	} else if (!ov.pressed) {
		Preview list[MAX_WINDOWS];
		int n = ov_layout(list);
		ov_focus(list,n,ov_hit(list,n,x,y));
	}
	int target = ov_space_at(x,y);
	if (target != ov.target) {
		int old = ov.target;
		ov.target = target;
		if (!rect_empty(space_box(old))) paint(rect_inset(space_box(old),-3));
		if (target >= 0) paint(rect_inset(space_box(target),-3));
	}
}
