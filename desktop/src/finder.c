/* System 7-style spatial Finder. The desktop and each open directory
 * have independent selection, scroll position and presentation. */
#define _GNU_SOURCE
#include "finder.h"
#include "patterns.h"
#include "../../tools/terminal/vt.h"
#include "clip.h"
#include "deskc.h"
#include "wm.h"
#include "finder_mac.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>

#define PROFILES "/etc/macbox/apps"
static char APPS[FIND_PATH], documents[FIND_PATH], downloads[FIND_PATH];
static const char volume[] = "/";
#define WINDOWS 8
typedef struct {
	char name[256];
	const char *shortcut;
	struct stat st;
	MacInfo mac;
	int selected, label;
	int placed, x, y; /* text size at placement, and position in icon view */
} Item;
typedef struct {
	DeskWin *win;
	char path[FIND_PATH];
	Item *items;
	int count, capacity, mode, scroll, hidden;
	int dialog, replace, box_info, volume, bar;
	int new_mode, new_hidden, new_bar;
	char prompt[512], input[FIND_PATH];
	int last, drag, x, y;
	unsigned when;
	struct timespec modified;
} View;
static View views[WINDOWS];
static DeskConn conn;
static char home[FIND_PATH], trash[FIND_PATH], share[FIND_PATH], desktop[FIND_PATH], clipboard[FIND_PATH];
static int colors[8];
static const char *labels[] = {"None", "Essential", "Hot",	 "In Progress",
			       "Cool", "Personal",  "Project 1", "Project 2"};
static const char *base(const char *p) { return strrchr(p, '/') + 1; }
static int below(const char *p, const char *dir)
{
	return !strncmp(p, dir, strlen(dir)) && p[strlen(dir)] == '/';
}
static int path_of(View *v, Item *i, char *p)
{
	if (i->shortcut) {
		strcpy(p, i->shortcut);
		return 0;
	}
	return find_join(p, v->path, i->name);
}
static int reserved(const char *p)
{
	return !strcmp(p, home) || !strcmp(p, share) || !strcmp(p, desktop) || !strcmp(p, trash) ||
	       !strcmp(p, "/") || !strcmp(p, APPS);
}
static int application(const char *p, const MacInfo *mac)
{
	const char *ext = strrchr(p, '.');
	return below(p, PROFILES) || (ext && !strcasecmp(ext, ".macapp")) ||
	       !memcmp(mac->type, "APPL", 4) || !memcmp(mac->type, "adrp", 4);
}

/* Follow Finder aliases for presentation and launching only. File operations
 * keep the link's own path and inode, including rename and Move to Trash. */
static int resolve_app(char *p, MacInfo *mac)
{
	if (!below(p, home)) return 0;
	char *target = realpath(p, NULL);
	if (!target) return 0;
	struct stat st;
	MacInfo info = {0};
	int ok = strlen(target) < FIND_PATH && !lstat(target, &st) && S_ISREG(st.st_mode) &&
	         (below(target, home) || below(target, PROFILES) || mac_volume(st.st_dev));
	if (ok) {
		mac_info(target, &st, &info);
		ok = application(target, &info);
	}
	if (ok) {
		strcpy(p, target);
		free(mac->icon);
		*mac = info;
	} else free(info.icon);
	free(target);
	return ok;
}
static const char *kind(const Item *i)
{
	if (S_ISLNK(i->st.st_mode))
		return "Alias";
	if (!memcmp(i->mac.type, "APPL", 4))
		return "Application";
	if (!memcmp(i->mac.type, "cdev", 4))
		return "Control Panel";
	if (!memcmp(i->mac.type, "dfil", 4))
		return "Accessory";
	if (i->shortcut == trash)
		return "Trash";
	if (i->shortcut && (!strcmp(i->shortcut, "/") || !strcmp(i->shortcut, MAC_VOLUME)))
		return "Disk";
	if (S_ISDIR(i->st.st_mode))
		return "Folder";
	return S_ISREG(i->st.st_mode) ? "Document" : "Unix object";
}
static Item *selected(View *v)
{
	for (int n = 0; n < v->count; n++)
		if (v->items[n].selected)
			return v->items + n;
	return NULL;
}
static void select_one(View *v, int k)
{
	for (int n = 0; n < v->count; n++)
		v->items[n].selected = n == k;
}
static void message(View *v, const char *s)
{
	v->dialog = F_INFO;
	v->box_info = 0;
	snprintf(v->prompt, sizeof v->prompt, "%s", s);
	v->input[0] = 0;
}
static void failure(View *v) { message(v, strerror(errno)); }
static int order;
static int compare(const void *l, const void *r)
{
	const Item *a = l, *b = r;
	if (order == F_SIZE && a->st.st_size != b->st.st_size)
		return a->st.st_size > b->st.st_size ? -1 : 1;
	if (order == F_DATE && a->st.st_mtime != b->st.st_mtime)
		return a->st.st_mtime > b->st.st_mtime ? -1 : 1;
	if (order == F_KIND && strcmp(kind(a), kind(b)))
		return strcmp(kind(a), kind(b));
	if (order == F_LABEL && a->label != b->label)
		return a->label - b->label;
	return strcasecmp(a->name, b->name);
}
static int add(View *v, const char *name, const char *target)
{
	if (v->count == v->capacity) {
		int cap = v->capacity ? 2 * v->capacity : 32;
		Item *more = realloc(v->items, cap * sizeof(Item));
		if (!more)
			return -1;
		v->items = more;
		v->capacity = cap;
	}
	Item *i = v->items + v->count;
	*i = (Item){.shortcut = target};
	snprintf(i->name, sizeof i->name, "%s", name);
	char p[FIND_PATH];
	if (path_of(v, i, p) || lstat(p, &i->st))
		return 0;
	if (mac_volume(i->st.st_dev) || below(p, PROFILES) || below(p, share) || below(p, APPS) ||
	    below(p, home)) {
		mac_info(p, &i->st, &i->mac);
		if (i->mac.invisible && !v->hidden) {
			free(i->mac.icon);
			return 0;
		}
	}
	unsigned char label;
	if (!target && lgetxattr(p, "user.finder.label", &label, 1) == 1 && label < 8)
		i->label = label;
	if (S_ISLNK(i->st.st_mode)) resolve_app(p, &i->mac);
	v->count++;
	return 0;
}
static void free_items(Item *items, int n)
{
	for (int k = 0; k < n; k++)
		free(items[k].mac.icon);
	free(items);
}
static void scan(View *v)
{
	DIR *d = opendir(v->path);
	if (!d) {
		free_items(v->items, v->count);
		v->items = NULL;
		v->count = v->capacity = 0;
		message(v, strerror(errno));
		return;
	}
	Item *old = v->items;
	int count = v->count;
	v->count = v->capacity = 0;
	v->items = NULL;
	v->last = v->drag = -1;
	struct stat st;
	if (!fstat(dirfd(d), &st))
		v->modified = st.st_mtim;
	if (v == views) {
		add(v, "Macintosh HD", volume);
		add(v, "Trash", trash);
        /* An empty SCSI CD drive can have a device node. Only advertise media. */
		FILE *size = fopen("/sys/block/sr0/size", "r");
		if (size) {
			unsigned long sectors;
			if (fscanf(size, "%lu", &sectors) == 1 && sectors && !stat("/dev/sr0", &st) &&
			    S_ISBLK(st.st_mode))
				add(v, "CD-ROM", "/dev/sr0");
			fclose(size);
		}
	} else if (v->volume) {
		add(v, "Applications", APPS);
		add(v, "Library", "/usr/share");
		add(v, "Users", "/home");
		add(v, "System", "/usr");
	}
	if (!strcmp(v->path, APPS)) {
		static const char *profiles[] = {PROFILES "/Photoshop", PROFILES "/SimpleText"};
		for (unsigned j = 0; j < sizeof profiles / sizeof profiles[0]; j++)
			add(v, base(profiles[j]), profiles[j]);
	}
	struct dirent *e;
	while (!v->volume && (e = readdir(d))) {
		const char *s = e->d_name;
		if ((!v->hidden && *s == '.') || !find_name_ok(s) || !strcmp(s, ".Trash"))
			continue;
		if (add(v, s, NULL)) {
			failure(v);
			break;
		}
	}
	closedir(d);
	for (int n = 0; n < count; n++)
		if (old[n].selected || old[n].label || old[n].placed) {
			for (int k = 0; k < v->count; k++) {
				Item *i = v->items + k;
				if (i->st.st_ino == old[n].st.st_ino && i->st.st_dev == old[n].st.st_dev &&
				    i->shortcut == old[n].shortcut) {
					i->selected = old[n].selected;
					i->label = old[n].label;
					i->placed = old[n].placed;
					i->x = old[n].x;
					i->y = old[n].y;
					break;
				}
			}
		}
	free_items(old, count);
	order = v->mode;
	if (v != views && v->count)
		qsort(v->items, v->count, sizeof(Item), compare);
}
static void box(Surface *s, int x, int y, int w, int h, int color)
{
	Rect r = rect_make(x, y, w, h);
	gfx_fill(s, r, color);
	gfx_frame(s, r, C_BLACK);
}
#include "foldermarks.h"
static void alias_badge(Surface *s, int x, int y, int small)
{
	y += small ? 8 : 22;
	int size = small ? 8 : 10;
	box(s, x, y, size, size, C_WHITE);
	for (int k = 2; k < size-2; k++) {
		gfx_hline(s, x+2, x+3, y+k, C_BLACK);
		gfx_hline(s, x+k, x+k+1, y+2, C_BLACK);
		gfx_hline(s, x+k, x+k+1, y+k, C_BLACK);
	}
}
static void icon(Surface *s, Item *i, int x, int y, int small)
{
	if (i->mac.icon) {
		struct MacIcon *ic = i->mac.icon;
		Byte *im = small ? ic->small : ic->image, *mask = small ? ic->smask : ic->mask;
		int w = small ? 16 : 32;
		for (int j = 0; j < w * w; j++)
			if (mask[j / 8] & (128 >> (j % 8))) {
				int px = x + j % w, py = y + j / w;
				if (rect_contains(s->clip, px, py))
					s->pix[py * s->stride + px] = im[j] ^ (i->selected ? 255 : 0);
			}
		if (S_ISLNK(i->st.st_mode)) alias_badge(s, x, y, small);
		return;
	}
	int blue = palette_nearest(151, 192, 246), light = palette_nearest(213, 233, 255);
	if (gfx_screen_bits == 1) blue = light = C_WHITE;
	int folder = S_ISDIR(i->st.st_mode);
	if (folder && i->shortcut && special_folder(s, i->name, x, y, small)) {
		if (i->selected)
			gfx_invert(s, rect_make(x, y, small ? 16 : 32, small ? 16 : 32));
		return;
	}
    if (small) {
        if (folder)
			box(s, x, y + 2, 7, 5, blue);
		box(s, x, y + (folder ? 4 : 1), folder ? 15 : 11, folder ? 10 : 14, folder ? blue : C_WHITE);
		gfx_hline(s, x + 1, x + 10, y + 5, folder ? light : C_GRAY4);
	} else if (i->shortcut == trash) {
		box(s, x + 6, y + 7, 20, 23, C_GRAY2);
		for (int k = 9; k < 25; k += 4) {
			gfx_vline(s, x + k, y + 10, y + 28, C_GRAY5);
			gfx_vline(s, x + k + 1, y + 10, y + 28, C_WHITE);
		}
		box(s, x + 12, y + 1, 8, 5, C_GRAY3);
		box(s, x + 3, y + 4, 26, 5, C_GRAY1);
	} else if (i->shortcut && (!strcmp(i->shortcut, "/") || !strcmp(i->shortcut, MAC_VOLUME))) {
		for (int k = 0; k < 12; k++)
			gfx_hline(s, x + 6 - k / 2, x + 26 + k / 2, y + 5 + k, k ? C_GRAY2 : C_BLACK);
		gfx_line(s, x + 6, y + 5, x + 1, y + 16, C_BLACK);
		gfx_line(s, x + 25, y + 5, x + 30, y + 16, C_BLACK);
		box(s, x + 1, y + 16, 30, 11, C_GRAY3);
		gfx_hline(s, x + 2, x + 30, y + 17, C_WHITE);
		box(s, x + 4, y + 20, 15, 3, C_GRAY5);
		gfx_fill(s, rect_make(x + 24, y + 21, 4, 2), colors[4]);
	} else if (folder) {
		box(s, x + 1, y + 4, 13, 9, light);
		box(s, x + 1, y + 8, 30, 20, light);
		gfx_hline(s, x + 2, x + 13, y + 8, light);
		box(s, x, y + 11, 32, 18, blue);
		gfx_hline(s, x + 1, x + 31, y + 12, C_WHITE);
		gfx_vline(s, x + 1, y + 13, y + 28, light);
		gfx_hline(s, x + 2, x + 31, y + 27, C_BLUE);
	} else {
		box(s, x + 5, y + 1, 22, 29, C_WHITE);
		for (int k = 0; k < 7; k++)
			gfx_hline(s, x + 20 + k, x + 27, y + 1 + k, C_WHITE);
		gfx_line(s, x + 20, y + 1, x + 26, y + 7, C_BLACK);
		box(s, x + 19, y + 2, 1, 7, C_BLACK);
		gfx_hline(s, x + 19, x + 27, y + 8, C_BLACK);
		for (int k = 12; k < 26; k += 3)
			gfx_hline(s, x + 9, x + 23, y + k, C_GRAY4);
	}
	if (S_ISLNK(i->st.st_mode)) alias_badge(s, x, y, small);
	if (i->selected)
		gfx_invert(s, rect_make(x, y, small ? 16 : 32, small ? 16 : 32));
}
/* Half-size units keep measurement and rasterization on the same pixel grid. */
static int text_size = 2;
static int scaled(int n) { return n * text_size / 2; }
static int extra(void) { return scaled(14) - 14; }
static int heading(void) { return 26 + extra(); }
static int columns(View *v)
{
	int n = (v->win->s.w - 16) / scaled(100);
	return v->mode >= F_NAME || !n ? 1 : n;
}
static int rowheight(View *v) { return (v->mode == F_ICONS ? 66 : v->mode == F_SMALL ? 46 : 20) + extra(); }
static int bottom(View *v) { return v->win->s.h - (v->bar ? 20 + extra() : 0); }
static int page(View *v)
{
	int n = (bottom(v) - heading()) / rowheight(v);
	return n > 0 ? n : 1;
}
static int limit(View *v)
{
	int c = columns(v), m = (v->count + c - 1) / c - page(v);
	return m > 0 ? m : 0;
}
static Rect cell(View *v, int n)
{
	Surface *s = &v->win->s;
	Item *i = v->items + n;
	int cw = scaled(96), ch = 60 + extra();
	if (i->placed == text_size && v->mode == F_ICONS)
		return rect_make(i->x, i->y - (v == views ? 0 : v->scroll * rowheight(v)), cw, ch);
	if (v == views) {
		if (v->items[n].shortcut == trash)
			return rect_make(s->w - cw - 2, s->h - ch - 8, cw, ch);
		int rows = (s->h - ch - 10) / (ch + 4);
		if (rows < 1) rows = 1;
		return rect_make(s->w - (cw + 2) * (1 + n / rows), 10 + (ch + 4) * (n % rows), cw, ch);
	}
	int c = columns(v), w = (s->w - 16) / c, h = rowheight(v);
	return rect_make(n % c * w, heading() + (n / c - v->scroll) * h, w, h);
}
static int hit(View *v, int x, int y)
{
	if (v != views && (y < heading() || y >= bottom(v)))
		return -1;
	for (int k = v->count - 1; k >= 0; k--)
		if (rect_contains(cell(v, k), x, y))
			return k;
	return -1;
}
static void fit(char *out, const char *name, int width)
{
	snprintf(out, 256, "%s", name);
	int n = strlen(out);
	if (gfx_text_width(out, 0) > width) {
		while (n && gfx_text_width_n(out, n, 0) > width - 12)
			n--;
		strcpy(out + (n > 252 ? 252 : n), "...");
	}
}
static void finder_text(Surface *s, int x, int baseline, const char *text, int fg)
{
	if (text_size != 3) {
		gfx_text_scaled(s, x, baseline, text, fg, 0, text_size / 2);
		return;
	}
	/* Rasterize one label at native size, then expand runs of ink.
	 * The ROM and built-in strikes use the same path. */
	static uint8_t bits[18 * 1024];
	Surface mask;
	int width = gfx_text_width(text, 0) + 2;
	if (width > 1024) width = 1024;
	surface_init(&mask, bits, width, 18, width);
	memset(bits, 0, width * 18);
	gfx_text(&mask, 0, 12, text, 1, 0);
	for (int j = 0; j < 18; j++) {
		uint8_t *row = bits + j * width;
		for (int i = 0; i < width;) {
			if (!row[i]) { i++; continue; }
			int start = i;
			while (i < width && row[i]) i++;
			gfx_fill(s, rect_make(x + scaled(start), baseline - 18 + scaled(j),
			                      scaled(i) - scaled(start), scaled(j+1) - scaled(j)), fg);
		}
	}
}
static void field_text(Surface *s, int x, int y, int width, const char *value, int fg)
{
	char label[256];
	fit(label, value, width * 2 / text_size);
	finder_text(s, x, y, label, fg);
}
static Rect panel(Surface *s) { return rect_make((s->w - 360) / 2, (s->h - 126) / 2, 360, 126); }
static void draw_region(View *v, Rect dirty)
{
	Surface *s = &v->win->s;
	int w = s->w, h = s->h;
	Rect all = rect_make(0, 0, w, h);
	dirty = rect_isect(dirty, all);
	if (rect_empty(dirty)) return;
	gfx_set_clip(s, dirty);
	char text[512], name[256];
	if (v == views) {
		patterns_paint(s);
	} else {
		gfx_fill(s, all, C_WHITE);
		if (dirty.y0 < heading()) {
			struct statvfs fs;
			snprintf(text, sizeof text, "%d item%s", v->count, v->count == 1 ? "" : "s");
			int baseline = 16 + scaled(10) - 10;
			int space = scaled(100) + 10;
			field_text(s, 10, baseline, space - 16, text, C_BLACK);
			if (!statvfs(v->path, &fs) && fs.f_blocks) {
				snprintf(text, sizeof text, "%lluK in disk       %lluK available",
					 (unsigned long long)(fs.f_blocks - fs.f_bfree) * fs.f_frsize / 1024,
					 (unsigned long long)fs.f_bavail * fs.f_frsize / 1024);
				if (scaled(gfx_text_width(text, 0)) > w - space - 8)
					snprintf(text, sizeof text, "%lluK available",
						 (unsigned long long)fs.f_bavail * fs.f_frsize / 1024);
				field_text(s, space, baseline, w - space - 8, text, C_BLACK);
			}
			gfx_hline(s, 0, w, heading()-4, C_BLACK);
			gfx_hline(s, 0, w, heading()-2, C_GRAY4);
		}
		if (v->scroll > limit(v))
			v->scroll = limit(v);
		if (v->scroll < 0)
			v->scroll = 0;
		box(s, w - 16, heading()-3, 16, h - heading()+3, C_GRAY2);
		for (int k = 0; k < 2; k++) {
			int y = k ? h - 16 : heading()-3;
			box(s, w - 16, y, 16, 16, C_WHITE);
			for (int j = 0; j < 5; j++)
				gfx_hline(s, w - 8 - j, w - 7 + j, y + (k ? 10 - j : 5 + j), C_BLACK);
		}
		if (limit(v))
			box(s, w - 16, heading()+13 + (h - heading()-45) * v->scroll / limit(v), 16, 16, C_WHITE);
		if (v->bar) {
			gfx_hline(s, 0, w - 16, bottom(v), C_BLACK);
			const char *path = v->volume ? "Macintosh HD" : v->path;
			while (*path && scaled(gfx_text_width(path, 0)) > w - scaled(24) - 28)
				path++;
			finder_text(s, 7, h - 6 - extra()/4, "<", C_BLACK);
			finder_text(s, scaled(24), h - 6 - extra()/4, path, C_BLACK);
		}
		gfx_set_clip(s, rect_isect(dirty, rect_make(0, heading(), w - 16, bottom(v) - heading())));
	}
	for (int n = 0; n < v->count; n++) {
		Item *i = v->items + n;
		Rect r = cell(v, n);
		if (rect_empty(rect_isect(r, s->clip)))
			continue;
		int fg = i->selected ? C_WHITE : C_BLACK, bg = i->selected ? C_BLACK : colors[i->label];
		if (gfx_screen_bits == 1 && !i->selected) bg = C_WHITE;
		int y = r.y0 + 3;
		if (v != views && v->mode >= F_NAME) {
			gfx_fill(s, r, bg);
			icon(s, i, 5, y - 1 + extra()/2, 1);
			y += 11 + scaled(10) - 10;
			/* Keep names readable. Drop trailing columns as space runs out. */
			int date = w >= scaled(420), type = w >= scaled(330), size = w >= scaled(260);
			int x = w - 16 - scaled(85 * date + 89 * type + 60 * size);
			field_text(s, 26, y, x - 34, i->name, fg);
			if (size) {
				snprintf(text, sizeof text, "%ld K", (long)((i->st.st_size + 1023) / 1024));
				field_text(s, x, y, scaled(56), S_ISDIR(i->st.st_mode) ? "--" : text, fg);
				x += scaled(60);
			}
			if (type) {
				field_text(s, x, y, scaled(85), v->mode == F_LABEL ? labels[i->label] : kind(i), fg);
				x += scaled(89);
			}
			if (date) {
				strftime(text, sizeof text, "%d %b %Y", localtime(&i->st.st_mtime));
				field_text(s, x, y, scaled(81), text, fg);
			}
		} else {
			int x = (r.x0 + r.x1) / 2, small = v != views && v->mode == F_SMALL;
			icon(s, i, x - (small ? 8 : 16), y, small);
			fit(name, i->name, (r.x1 - r.x0 - 9) * 2 / text_size);
			int len = scaled(gfx_text_width(name, 0));
			y += small ? 18 : 34;
			gfx_fill(s, rect_make(x - len / 2 - 3, y, len + 6, 16 + extra()), bg);
			finder_text(s, x - len / 2, y + 12 + scaled(10) - 10, name, fg);
		}
	}
	gfx_set_clip(s, all);
	if (v->dialog) {
		Rect r = panel(s);
		int x = r.x0, y = r.y0;
		gfx_fill(s, rect_offset(r, 2, 2), C_BLACK);
		gfx_fill(s, r, C_WHITE);
		gfx_frame(s, r, C_BLACK);
		gfx_frame(s, rect_inset(r, 3), C_BLACK);
		if (v->dialog == F_OPTIONS) {
			gfx_text(s, x + 15, y + 21, "View Options", C_BLACK, 1);
			const char *modes[] = {"Icons", "Small icons", "List"};
			for (int k = 0; k < 3; k++) {
				int on = k == v->new_mode - F_ICONS;
				box(s, x + 15 + 110 * k, y + 30, 100, 22, on ? C_BLACK : C_WHITE);
				gfx_text(s, x + 24 + 110 * k, y + 45, modes[k], on ? C_WHITE : C_BLACK, 0);
			}
			gfx_text(s, x + 15, y + 74, v->new_bar ? "[x] Show path bar" : "[ ] Show path bar",
				 C_BLACK, 0);
			gfx_text(s, x + 173, y + 74,
				 v->new_hidden ? "[x] Show hidden files" : "[ ] Show hidden files", C_BLACK,
				 0);
			gfx_text(s, x + 15, y + 105, "This folder only", C_GRAY5, 0);
		}
		snprintf(text, sizeof text, "%s", v->dialog == F_OPTIONS ? "" : v->prompt);
		int yy = y + 23;
		for (char *p = strtok(text, "\n"); p; p = strtok(NULL, "\n")) {
			fit(name, p, 323);
			gfx_text(s, x + 15, yy, name, C_BLACK, 0);
			yy += 18;
		}
		if (v->dialog != F_INFO && v->dialog != F_EMPTY && v->dialog != F_OPTIONS) {
			box(s, x + 15, y + 40, 330, 24, v->replace ? C_BLACK : C_WHITE);
			const char *p = v->input;
			while (gfx_text_width(p, 0) > 312)
				p++;
			gfx_text(s, x + 20, y + 56, p, v->replace ? C_WHITE : C_BLACK, 0);
			if (!v->replace)
				gfx_vline(s, x + 21 + gfx_text_width(p, 0), y + 44, y + 60, C_BLACK);
		}
		if (v->dialog == F_INFO && v->box_info) {
			box(s, x + 15, y + 90, 114, 22, C_WHITE);
			gfx_text(s, x + 32, y + 105, "MacBox...", C_BLACK, 1);
		}
		if (v->dialog != F_INFO) {
			box(s, x + 168, y + 90, 74, 22, C_WHITE);
			gfx_text(s, x + 182, y + 105, "Cancel", C_BLACK, 0);
		}
		box(s, x + 264, y + 90, 74, 22, C_WHITE);
		gfx_frame(s, rect_make(x + 261, y + 87, 80, 28), C_BLACK);
		gfx_text(s, x + 282, y + 105, v->dialog == F_EMPTY ? "Empty" : "OK", C_BLACK, 1);
	}
	desk_damage(v->win, dirty);
}
static void draw(View *v)
{
	draw_region(v, rect_make(0, 0, v->win->s.w, v->win->s.h));
}
static View *lookup(unsigned id)
{
	for (View *v = views; v < views + WINDOWS; v++)
		if (v->win && v->win->id == id)
			return v;
	return NULL;
}
static void request(View *v, int type)
{
	struct desk_hdr h = {type, sizeof h, v->win->id};
	send(conn.fd, &h, sizeof h, MSG_NOSIGNAL);
}
static void close_view(View *v)
{
	if (v == views)
		return;
	request(v, DESK_DESTROY);
	munmap(v->win->s.pix, v->win->size);
	free(v->win);
	free_items(v->items, v->count);
	*v = (View){0};
}
#include "finder_access.h"
static int locate_view(const char *path, int background, int hd, View **result)
{
	char *p = realpath(path, NULL);
	if (!p)
		return -1;
	if (strlen(p) >= FIND_PATH) {
		free(p);
		errno = ENAMETOOLONG;
		return -1;
	}
	View *v = NULL;
	for (View *a = views; a < views + WINDOWS; a++) {
		if (a->win && a->volume == hd && (a == views) == background && !strcmp(a->path, p)) {
			request(a, DESK_SELECT);
			if (result) *result = a;
			free(p);
			return 0;
		}
		if (!a->win && !v)
			v = a;
	}
	if (!v) {
		free(p);
		errno = EMFILE;
		return -1;
	}
	DIR *d = opendir(p);
	if (!d) {
		free(p);
		return -1;
	}
	closedir(d);
	strcpy(v->path, p);
	free(p);
	int n = v - views;
	int width = conn.screen_w < 520 ? conn.screen_w - 32 : 470;
	int height = conn.screen_h < 400 ? conn.screen_h - 100 : 292;
	v->volume = hd;
	const char *title = hd				     ? "Macintosh HD"
			    : !strcmp(v->path, "/")	     ? "/"
			    : !strcmp(v->path, MAC_VOLUME)   ? "Classic Mac HD"
			    : !strcmp(v->path, "/home")	     ? "Users"
			    : !strcmp(v->path, "/usr")	     ? "System"
			    : !strcmp(v->path, "/usr/share") ? "Library"
			    : !strcmp(v->path, home)	     ? "Home"
			    : !strcmp(v->path, trash)	     ? "Trash"
			    : !strcmp(v->path, APPS)	     ? "Applications"
							     : base(v->path);
	v->mode = F_ICONS;
	if (background)
		v->win = desk_window(&conn, conn.screen_w, conn.screen_h - conn.menubar_h, 0, conn.menubar_h,
				     "Finder", DESK_WF_DESKTOP | DESK_WF_FINDER | DESK_WF_NOCLOSE);
	else
		v->win = desk_window(&conn, width, height, 32 + 32 * (n - 1), 72 + 36 * (n - 1), title,
				     DESK_WF_FINDER | DESK_WF_ZOOM);
	if (!v->win) {
		errno = ENOMEM;
		return -1;
	}
	scan(v);
	draw(v);
	if (result) *result = v;
	return 0;
}
static int location(const char *path, int background, int hd) { return locate_view(path, background, hd, NULL); }
static int open_folder(const char *path, int background) { return location(path, background, 0); }
static void refresh(void)
{
	for (View *v = views; v < views + WINDOWS; v++)
		if (v->win) {
			struct stat st;
			if (v != views && stat(v->path, &st) && errno == ENOENT) {
				close_view(v);
				continue;
			}
			scan(v);
			draw(v);
		}
}
/* Match open_item's profile and installation identities. */
static int box_path(View *v, Item *i, char *path)
{
	if (!i || path_of(v, i, path)) return 0;
	if (!S_ISREG(i->st.st_mode) && !(S_ISLNK(i->st.st_mode) && resolve_app(path, &i->mac)))
		return 0;
	if (below(path, PROFILES))
		return 1;
	const char *ext = strrchr(path, '.');
	if (ext && !strcasecmp(ext, ".macapp"))
		return 1;
	if (memcmp(i->mac.type, "APPL", 4))
		return 0;
	if (below(path, share))
		return 1;
	if (!memcmp(i->mac.creator, "8BIM", 4))
		strcpy(path, PROFILES "/Photoshop");
	else if (!memcmp(i->mac.creator, "ttxt", 4))
		strcpy(path, PROFILES "/SimpleText");
	else
		return 0;
	return 1;
}

static void info(View *v, Item *i)
{
	char stamp[64], path[FIND_PATH];
	v->box_info = box_path(v, i, path);
	strftime(stamp, sizeof stamp, "%d %b %Y, %H:%M", localtime(&i->st.st_mtime));
	v->dialog = F_INFO;
	if (i->mac.type[0] || i->mac.size) {
		snprintf(
		    v->prompt, sizeof v->prompt,
		    "%s\n%.4s / %.4s    %s %s\nData %lld bytes    Resources %u bytes\n%d resources    %s",
		    i->name, i->mac.type, i->mac.creator, kind(i), i->mac.version, (long long)i->st.st_size,
		    (unsigned)i->mac.size, i->mac.resources, stamp);
		return;
	}
	snprintf(v->prompt, sizeof v->prompt,
		 "%s\n%s, %lld bytes    Mode %04o    Owner %u\nModified %s\n%.126s", i->name, kind(i),
		 (long long)i->st.st_size, i->st.st_mode & 07777, (unsigned)i->st.st_uid, stamp, v->path);
}
static void import_item(View *v, const char *action, const char *path)
{
	pid_t child = fork();
	if (child < 0)
		failure(v);
	if (!child) {
		close(conn.fd);
		signal(SIGCHLD, SIG_DFL);
		execlp("desk-import", "desk-import", action, path, v->input, (char *)NULL);
		_exit(127);
	}
}

static void open_item(View *v, Item *i)
{
	char p[FIND_PATH];
	struct stat st;
	if (path_of(v, i, p) || stat(p, &st)) {
		failure(v);
		return;
	}
	if (!strcmp(p, "/dev/sr0") && i->shortcut) {
		import_item(v, "cd", p);
		return;
	}
	if (S_ISDIR(st.st_mode)) {
		if (location(p, 0, v == views && i->shortcut == volume))
			failure(v);
		return;
	}
	if (!S_ISREG(st.st_mode)) {
		info(v, i);
		return;
	}
	if (!strcmp(v->path, MAC_PANELS) && strlen(i->name) <= 31) {
		struct desk_apple_item request = {.h = {DESK_PANEL_OPEN, sizeof request, views[0].win->id}};
		strcpy(request.name, i->name);
		send(conn.fd, &request, sizeof request, MSG_NOSIGNAL);
		return;
	}
	if (S_ISLNK(i->st.st_mode)) {
		/* Do not launch a stale target if the link changed since scan. */
		free(i->mac.icon);
		i->mac = (MacInfo){0};
		resolve_app(p, &i->mac);
	}
	/* ExtFS can finish writing sidecars after the data file appears. */
	if (below(p, share)) {
		free(i->mac.icon);
		i->mac = (MacInfo){0};
		mac_info(p, &st, &i->mac);
	}
	const char *ext = strrchr(p, '.');
	int simple = below(p, share) && ext && (!strcasecmp(ext, ".txt") || !strcasecmp(ext, ".text")) &&
		     !S_ISLNK(i->st.st_mode);
	if (ext && (!strcasecmp(ext, ".hqx") || !strcasecmp(ext, ".bin") || !strcasecmp(ext, ".sit") ||
		    !strcasecmp(ext, ".sitx") || !strcasecmp(ext, ".zip"))) {
		import_item(v, "expand", p);
		return;
	}
	if (ext && (!strcasecmp(ext, ".img") || !strcasecmp(ext, ".iso") || !strcasecmp(ext, ".toast") ||
		    !strcasecmp(ext, ".dsk"))) {
		import_item(v, "media", p);
		return;
	}
	if (ext && !strcasecmp(ext, ".macapp")) {
		import_item(v, "shortcut", p);
		return;
	}
	if (below(p, share) && (!memcmp(i->mac.type, "APPL", 4) || (ext && !strcasecmp(ext, ".sea")))) {
		import_item(v, "app", p);
		return;
	}
	const char *app = below(p, PROFILES) ? base(p) : NULL;
	if (!app && (!memcmp(i->mac.type, "APPL", 4) || !memcmp(i->mac.type, "adrp", 4))) {
		if (!memcmp(i->mac.creator, "8BIM", 4))
			app = "Photoshop";
		else if (!memcmp(i->mac.creator, "ttxt", 4))
			app = "SimpleText";
		if (!app) {
			if (mac_volume(st.st_dev) && !memcmp(i->mac.type, "APPL", 4)) {
				char dest[FIND_PATH];
				if (find_join(dest, APPS, base(p)) || find_transfer(p, dest, 1))
					failure(v);
				else
					import_item(v, "app", dest);
				return;
			}
			message(v, "Drag the application folder into Applications to install it.");
			return;
		}
		char profile[FIND_PATH];
		if (find_join(profile, PROFILES, app) || access(profile, R_OK)) {
			message(v, "The Mac application profile is not installed.");
			return;
		}
	}
	if (!app && !st.st_size && (i->mac.size || below(p, share))) {
		info(v, i);
		return;
	}
	if (simple && !app) {
		struct desk_open m = {.h = {DESK_OPEN, sizeof m, 0}, .app = "SimpleText"};
		if (strlen(p) >= sizeof m.path) {
			message(v, "This path is too long to open in SimpleText.");
			return;
		}
		strcpy(m.path, p);
		if (send(conn.fd, &m, sizeof m, MSG_NOSIGNAL) < 0)
			failure(v);
		return;
	}
	if (!app && st.st_size > 1024 * 1024) {
		info(v, i);
		return;
	}
	pid_t pid = fork();
	if (pid < 0)
		failure(v);
	else if (!pid) {
		close(conn.fd);
		if (app)
			execlp("desk-app", "desk-app", app, (char *)NULL);
		else
			execlp("desktext", "desktext", "-t", i->name, p, (char *)NULL);
		_exit(127);
	}
}
static int change(View *v, Item *i, int cmd, const char *dir, char *created)
{
	char p[FIND_PATH], to[FIND_PATH], leaf[256];
	if (path_of(v, i, p))
		return -1;
	int desktop_app = created && S_ISREG(i->st.st_mode) && application(p, &i->mac) &&
	                  strcmp(v->path, trash) && !below(v->path, trash);
	if (desktop_app) cmd = F_ALIAS;
	if ((i->shortcut && !desktop_app) || reserved(p)) {
		errno = EPERM;
		return -1;
	}
	if (cmd == F_COPY) {
		strcpy(clipboard, p);
		return 0;
	}
	if (cmd == F_PUTBACK)
		return find_restore(p, trash);

	if (!strcmp(v->path, trash) && cmd == F_OPEN) {
		if (find_join(to, dir, i->name))
			return -1;
		return find_recover(p, trash, to);
	}
	if (!strcmp(v->path, trash) || below(v->path, trash)) {
		errno = EPERM;
		return -1;
	}
	if (cmd == F_TRASH)
		return find_trash(p, trash);
	if (cmd == F_DUP || cmd == F_ALIAS) {
		for (int n = 1; n < 100; n++) {
			snprintf(leaf, sizeof leaf, "%.240s %s", i->name, cmd == F_DUP ? "copy" : "alias");
			if (n > 1)
				snprintf(leaf + strlen(leaf), 6, " %d", n);
			if (find_join(to, dir, leaf))
				return -1;
			int rc = cmd == F_DUP ? find_transfer(p, to, 1) : symlink(p, to);
			if (!rc && desktop_app && !*created) strcpy(created, leaf);
			if (!rc || errno != EEXIST)
				return rc;
		}
		errno = EEXIST;
		return -1;
	}
	if (find_join(to, dir, cmd == F_RENAME ? v->input : i->name))
		return -1;
	if (!strcmp(p, to))
		return 0;
	return find_transfer(p, to, cmd == F_PASTE);
}
static void apply_at(View *v, int cmd, const char *dir, int x, int y)
{
	char created[256] = {0};
	if (!selected(v)) {
		message(v, "Select an item first.");
		return;
	}
	for (int n = 0; n < v->count; n++)
		if (v->items[n].selected) {
			if (change(v, v->items + n, cmd, dir, x >= 0 ? created : NULL)) {
				failure(v);
				break;
			}
			if (cmd == F_COPY || cmd == F_RENAME)
				break;
		}
	if (cmd != F_COPY) refresh();
	if (!*created) return;
	/* Place the first alias under the pointer. Other selected applications
	 * keep their automatic grid positions. */
	Surface *s = &views->win->s;
	for (int n = 0; n < views->count; n++) {
		Item *i = views->items + n;
		if (i->shortcut || strcmp(i->name, created)) continue;
		int w = scaled(96), h = 60 + extra();
		i->placed = text_size;
		i->x = x - w/2;
		i->y = y - 19;
		if (i->x + w > s->w) i->x = s->w - w;
		if (i->y + h > s->h) i->y = s->h - h;
		if (i->x < 0) i->x = 0;
		if (i->y < 0) i->y = 0;
		select_one(views, n);
		draw(views);
		break;
	}
}
static void apply(View *v, int cmd, const char *dir) { apply_at(v, cmd, dir, -1, -1); }
static void confirm_dialog(View *v)
{
	int cmd = v->dialog;
	v->dialog = 0;
	if (cmd == F_INFO)
		return;
	if (cmd == F_OPTIONS) {
		if (v->new_mode != F_NAME || v->mode < F_NAME)
			v->mode = v->new_mode;
		v->hidden = v->new_hidden;
		v->bar = v->new_bar;
		v->scroll = 0;
		scan(v);
		return;
	}
	if (cmd == F_EMPTY) {
		if (find_empty(trash))
			failure(v);
		refresh();
		return;
	}
	if (cmd == F_FIND) {
		for (int n = 0; n < v->count; n++)
			if (strcasestr(v->items[n].name, v->input)) {
				select_one(v, n);
				v->scroll = n / columns(v);
				return;
			}
		message(v, "No matching item in this folder.");
		return;
	}
	if (!find_name_ok(v->input) || !strcmp(v->input, ".Trash") || (!v->hidden && v->input[0] == '.')) {
		message(v, "Please use a valid file name.");
		return;
	}
	if (cmd == F_RENAME) {
		apply(v, cmd, v->path);
		return;
	}
	char p[FIND_PATH];
	if (find_join(p, v->path, v->input) || mkdir(p, 0755)) {
		failure(v);
		return;
	}
	refresh();
	for (int n = 0; n < v->count; n++)
		if (!v->items[n].shortcut && !strcmp(v->items[n].name, v->input)) {
			select_one(v, n);
			v->scroll = n / columns(v);
			break;
		}
}
/* The command window belongs to Finder even when another app has focus.
 * Collect names once on opening it. Never traverse the whole disk. */
static View command;
static int match;
static const char *destinations[] = {"Macintosh HD", "Applications",   "Home",	    "Desktop",
				     "Documents",    "Downloads",      "Mac Share", "Classic Mac HD",
				     "Terminal",     "System Profiler"};
static const char *paths[] = {"/", APPS, home, desktop, documents, downloads, share, MAC_VOLUME, NULL, NULL};
enum { DESTS = sizeof paths / sizeof paths[0] };
_Static_assert(F_CLASSIC - F_HD + 3 == DESTS && DESTS == sizeof destinations / sizeof destinations[0],
	       "Finder destinations");
static int go(int index, const char *path)
{
	if (index == F_CLASSIC - F_HD) {
		struct stat st;
		if (stat(MAC_VOLUME, &st) || !mac_volume(st.st_dev)) {
			errno = ENODEV;
			return -1;
		}
	}
	if (!paths[index]) {
		pid_t pid = fork();
		if (!pid) {
			const char *cmd = index == DESTS - 1 ? "system-profiler" : "deskterm";
			if (!strcmp(cmd, "deskterm") && chdir(path))
				_exit(1);
			unsetenv("PWD");
			execlp(cmd, cmd, (char *)NULL);
			_exit(127);
		}
		return pid < 0 ? -1 : 0;
	}
	return location(paths[index], 0, index == 0);
}
static void copy_path(View *v, const char *path)
{
	struct {
		struct desk_clip m;
		struct desk_flavor f;
		unsigned char text[FIND_PATH];
	} msg = {0};
	/* TEXT is MacRoman. Refuse paths which would paste as another name. */
	unsigned n = 0;
	while (*path) {
		if ((unsigned char)*path < 128)
			msg.text[n++] = *path++;
		else {
			int k;
			for (k = 128; k < 256; k++) {
				char bytes[4];
				int len = vt_utf8_encode(vt_macroman_to_unicode(k), bytes);
				if (!strncmp(path, bytes, len)) {
					msg.text[n++] = k;
					path += len;
					break;
				}
			}
			if (k == 256) {
				message(v, "This path cannot be copied as MacRoman text.");
				return;
			}
		}
	}
	msg.m.count = 1;
	msg.m.h.type = DESK_CLIP_SET;
	msg.m.h.len = sizeof msg.m + sizeof msg.f + ((n + 3) & ~3);
	msg.f.type = DESK_CLIP_TEXT;
	msg.f.len = n;
	if (send(conn.fd, &msg, msg.m.h.len, MSG_NOSIGNAL) < 0)
		failure(v);
}
static void paste_path(View *v)
{
	unsigned char *buf = malloc(DESK_CLIP_MSG_MAX);
	if (!buf)
		return;
	int n = desk_get_clip(&conn, buf, DESK_CLIP_MSG_MAX);
	if (n > 0 && !clip_check(buf, n)) {
		struct desk_clip *m = (void *)buf;
		unsigned char *p = (void *)(m + 1);
		for (int j = 0; j < m->count; j++) {
			struct desk_flavor f;
			memcpy(&f, p, sizeof f);
			p += sizeof f;
			if (f.type == DESK_CLIP_TEXT) {
				char result[FIND_PATH];
				size_t used = strlen(v->input);
				strcpy(result, v->input);
				for (unsigned i = 0; i < f.len; i++) {
					char bytes[4];
					int len = vt_utf8_encode(vt_macroman_to_unicode(p[i]), bytes);
					if (p[i] < 32 || used + len >= sizeof result)
						goto done;
					memcpy(result + used, bytes, len);
					used += len;
				}
				result[used] = 0;
				strcpy(v->input, result);
				break;
			}
			p += (f.len + 3) & ~3;
		}
	}
done:
	free(buf);
}
static const char *candidate(int k) { return k < DESTS ? destinations[k] : command.items[k - DESTS].name; }
static int next_match(int start, int step)
{
	int total = DESTS + command.count;
	for (int n = 0; n < total; n++) {
		start = (start + total + step) % total;
		if (strcasestr(candidate(start), command.input))
			return start;
	}
	return -1;
}
static void draw_command(void)
{
	View *v = &command;
	Surface *s = &v->win->s;
	Rect all = rect_make(0, 0, s->w, s->h);
	gfx_fill(s, all, C_WHITE);
	box(s, 12, 12, 376, 25, C_WHITE);
	const char *p = v->input;
	while (gfx_text_width(p, 0) > 360)
		p++;
	gfx_text(s, 18, 29, p, C_BLACK, 0);
	gfx_vline(s, 19 + gfx_text_width(p, 0), 16, 33, C_BLACK);
	int search = v->dialog == F_SEARCH;
	char name[256];
	fit(name,
	    *v->prompt ? v->prompt
	    : search   ? (match < 0 ? "No match" : candidate(match))
		       : "Enter a folder path, such as / or ~/Documents",
	    365);
	gfx_text(s, 15, 57, name, C_BLACK, 1);
	gfx_text(s, 15, 87, search ? "Up / Down to browse matches" : "Relative paths start in this folder",
		 C_GRAY5, 0);
	box(s, 252, 69, 67, 24, C_WHITE);
	gfx_text(s, 265, 85, "Cancel", C_BLACK, 0);
	box(s, 326, 69, 62, 24, C_WHITE);
	gfx_frame(s, rect_make(324, 67, 66, 28), C_BLACK);
	gfx_text(s, 341, 85, search ? "Open" : "Go", C_BLACK, 1);
	desk_damage(v->win, all);
}
static void show_command(View *from, int cmd)
{
	View *v = &command;
	if (v->win)
		close_view(v);
	strcpy(v->path, cmd == F_SEARCH ? APPS : from->path);
	v->win = desk_window(&conn, 400, 106, -1, -1, cmd == F_SEARCH ? "Quick Search" : "Go to Folder",
			     DESK_WF_FINDER);
	if (!v->win) {
		failure(from);
		return;
	}
	if (cmd == F_SEARCH)
		scan(v);
	v->dialog = cmd;
	match = 0;
	draw_command();
}
static void command_event(struct desk_event e)
{
	View *v = &command;
	int search = v->dialog == F_SEARCH;
	if (e.kind == DESK_EV_CLOSE) {
		close_view(v);
		return;
	}
	if (e.kind == DESK_EV_MOUSE_DOWN && e.y >= 69 && e.y < 93 && e.x >= 252 && e.x < 388) {
		e.code = e.x < 323 ? KEY_ESC : KEY_ENTER;
	} else if (e.kind != DESK_EV_KEY || !e.value)
		return;
	*v->prompt = 0;
	if (e.code == KEY_ESC || ((e.mods & DESK_MOD_META) && e.code == KEY_W)) {
		close_view(v);
		return;
	}
	if (e.code == KEY_ENTER) {
		int ok = -1;
		if (search) {
			if (match < 0)
				return;
			if (match < DESTS)
				ok = go(match, home);
			else {
				v->dialog = 0;
				open_item(v, v->items + match - DESTS);
				if (!v->dialog)
					ok = 0;
				v->dialog = F_SEARCH;
			}
		} else {
			char path[FIND_PATH], *p = v->input;
			if (!*p)
				return;
			if (*p == '/')
				ok = open_folder(p, 0);
			else if (!strcmp(p, "~"))
				ok = open_folder(home, 0);
			else {
				int tilde = !strncmp(p, "~/", 2);
				if (!find_join(path, tilde ? home : v->path, tilde ? p + 2 : p))
					ok = open_folder(path, 0);
			}
		}
		if (!ok) {
			close_view(v);
			return;
		}
		if (!*v->prompt)
			snprintf(v->prompt, sizeof v->prompt, "%s", strerror(errno));
	} else if (search && (e.code == KEY_UP || e.code == KEY_DOWN))
		match = next_match(match, e.code == KEY_UP ? -1 : 1);
	else {
		size_t n = strlen(v->input);
		if (e.mods & DESK_MOD_META) {
			if (e.code == KEY_V)
				paste_path(v);
			else
				return;
		} else if (e.code == KEY_BACKSPACE && n) {
			do
				n--;
			while (n && (v->input[n] & 0xc0) == 0x80);
			v->input[n] = 0;
		} else if (e.ch >= 32 && e.ch < 127 && n + 1 < sizeof v->input) {
			v->input[n] = e.ch;
			v->input[n + 1] = 0;
		} else
			return;
		if (search)
			match = next_match(-1, 1);
	}
	draw_command();
}

#include "finder_network.h"

static void action(View *v, int cmd)
{
	if (cmd == F_CONNECT || cmd == F_NETWORK) {
		network_show(cmd);
		return;
	}
	Item *i = selected(v);
	char p[FIND_PATH];
	if (cmd == F_SEARCH || cmd == F_GO) {
		show_command(v, cmd);
		return;
	}
	if (v->dialog)
		return;
	if (cmd >= F_HD && cmd <= F_CLASSIC) {
		if (go(cmd - F_HD, home))
			failure(v);
		return;
	}
	if (cmd == F_PATH || cmd == F_TERM) {
		if (i && path_of(v, i, p)) {
			failure(v);
			return;
		}
		if (!i)
			strcpy(p, v->path);
		if (cmd == F_PATH)
			copy_path(v, p);
		else {
			struct stat st;
			if (stat(p, &st)) {
				failure(v);
				return;
			}
			if (!S_ISDIR(st.st_mode))
				strcpy(p, v->path);
			if (access(p, X_OK) || go(DESTS - 2, p))
				failure(v);
		}
		return;
	}
	v->last = -1;
	if (v->volume && (cmd == F_NEW || cmd == F_PASTE)) {
		message(v, "Choose a folder first.");
		return;
	}
	if ((cmd == F_NEW || cmd == F_PASTE) && (!strcmp(v->path, trash) || below(v->path, trash))) {
		message(v, "Use Move to Trash to discard an item.");
		return;
	}
	if (cmd >= F_LABEL0 && cmd <= F_LABEL7) {
		for (int n = 0; n < v->count; n++)
			if (v->items[n].selected) {
				Item *item = &v->items[n];
				unsigned char label = cmd - F_LABEL0;
				item->label = label;
				/* On filesystems without user attributes retain the label in the view. */
				if (!item->shortcut && !path_of(v, item, p))
					lsetxattr(p, "user.finder.label", &label, 1, 0);
			}
		if (v->mode == F_LABEL)
			scan(v);
		return;
	}
	if (cmd >= F_ICONS && cmd <= F_LABEL) {
		if (v != views) {
			v->mode = cmd;
			v->scroll = 0;
			scan(v);
		}
		return;
	}
	switch (cmd) {
	case F_NEW:
	case F_RENAME:
	case F_FIND:
	case F_EMPTY:
		if (cmd == F_RENAME && !i)
			return;
		v->dialog = cmd;
		strcpy(v->prompt,
		       cmd == F_NEW	 ? "Name of new folder:"
		       : cmd == F_RENAME ? "Rename to:"
		       : cmd == F_FIND
			   ? "Find a name in this folder:"
			   : "Permanently erase everything in the Trash?\nYou cannot undo this action.");
		strcpy(v->input, cmd == F_NEW ? "untitled folder" : cmd == F_RENAME ? i->name : "");
		v->replace = 1;
		break;
	case F_OPEN:
		if (i)
			open_item(v, i);
		break;
	case F_PARENT:
		if (v->volume)
			break;
		if (!strcmp(v->path, APPS) || !strcmp(v->path, "/usr") || !strcmp(v->path, "/usr/share") ||
		    !strcmp(v->path, "/home")) {
			if (location("/", 0, 1))
				failure(v);
			break;
		}
		strcpy(p, v->path);
		*strrchr(p, '/') = 0;
		if (!strcmp(p, NETWORK_DIR)) { network_show(F_NETWORK); break; }
		if (open_folder(*p ? p : "/", 0))
			failure(v);
		break;

	case F_MEMORY:
		if (box_path(v, i, p))
			import_item(v, "settings", p);
		else
			message(v, "Select a Mac app in Applications or the shared Mac folder.");
		break;
	case F_INFO:
		if (i)
			info(v, i);
		break;
	case F_COPY:
	case F_DUP:
	case F_ALIAS:
	case F_PUTBACK:
	case F_TRASH:
		apply(v, cmd, cmd == F_TRASH ? trash : v->path);
		break;
	case F_PASTE:
		if (!*clipboard) {
			message(v, "Copy a file or folder first.");
			break;
		}
		if (find_join(p, v->path, base(clipboard)) || find_transfer(clipboard, p, 1))
			failure(v);
		else
			refresh();
		break;
	case F_ALL:
		for (int n = 0; n < v->count; n++)
			v->items[n].selected = !v->items[n].shortcut;
		break;
	case F_OPTIONS:
		if (v == views) {
			message(v, "Open a folder to change its view.");
			break;
		}
		v->new_mode = v->mode >= F_NAME ? F_NAME : v->mode;
		v->new_hidden = v->hidden;
		v->new_bar = v->bar;
		v->dialog = F_OPTIONS;
		break;
	case F_BAR:
		if (v != views)
			v->bar = !v->bar;
		break;
	case F_UNIX:
		v->hidden = !v->hidden;
		scan(v);
		break;
	case F_CLEAN:
		for (int n = 0; n < v->count; n++)
			v->items[n].placed = 0;
		v->scroll = 0;
		select_one(v, -1);
		scan(v);
		break;
	case F_REFRESH:
		refresh();
		break;
	}
}
static void key(View *v, struct desk_event e)
{
	if (v->dialog) {
		if (e.code == KEY_ESC)
			v->dialog = 0;
		else if (e.code == KEY_ENTER)
			confirm_dialog(v);
		else if (v->dialog != F_INFO && v->dialog != F_EMPTY && v->dialog != F_OPTIONS &&
			 (e.code == KEY_BACKSPACE || (e.ch >= 32 && e.ch < 127))) {
			if (v->replace)
				v->input[0] = 0;
			v->replace = 0;
			int len = strlen(v->input);
			if (e.code == KEY_BACKSPACE) {
				if (len)
					v->input[len - 1] = 0;
			} else if (len < 255) {
				v->input[len] = e.ch;
				v->input[len + 1] = 0;
			}
		}
		return;
	}
	if (size_key(e)) return;
	if (e.mods & DESK_MOD_META) {
		if (e.value == 1 && e.mods & DESK_MOD_SHIFT) {
			int cmd = e.code == KEY_DOT ? F_UNIX
				  : e.code == KEY_K ? F_NETWORK
				  : e.code == KEY_G ? F_GO
				  : e.code == KEY_H ? F_HOME
				  : e.code == KEY_A ? F_APPS
				  : e.code == KEY_D ? F_DESKTOP
				  : e.code == KEY_O ? F_DOCS
				  : e.code == KEY_T ? F_TERM
				  : e.code == KEY_C ? F_HD
						    : 0;
			if (cmd) {
				action(v, cmd);
				return;
			}
		}
		if ((e.mods & DESK_MOD_ALT) && e.code == KEY_P) {
			if (e.value == 1)
				action(v, F_BAR);
			return;
		}
		if (e.mods & DESK_MOD_ALT && e.code == KEY_C) {
			if (e.value == 1)
				action(v, F_PATH);
			return;
		}
		if (e.mods & DESK_MOD_ALT && e.code == KEY_L) {
			if (e.value == 1)
				action(v, F_DOWNLOADS);
			return;
		}
		static const int cmds[KEY_MAX + 1] = {
		    [KEY_K] = F_CONNECT, [KEY_1] = F_ICONS,	 [KEY_2] = F_NAME, [KEY_J] = F_OPTIONS,	      [KEY_N] = F_NEW,
		    [KEY_O] = F_OPEN,	 [KEY_I] = F_INFO, [KEY_D] = F_DUP,	      [KEY_M] = F_ALIAS,
		    [KEY_Y] = F_PUTBACK, [KEY_F] = F_FIND, [KEY_BACKSPACE] = F_TRASH, [KEY_C] = F_COPY,
		    [KEY_V] = F_PASTE,	 [KEY_A] = F_ALL,  [KEY_UP] = F_PARENT,	      [KEY_DOWN] = F_OPEN,
		    [KEY_R] = F_REFRESH};
		if (e.code == KEY_W)
			close_view(v);
		else if (e.code <= KEY_MAX && cmds[e.code] && e.value == 1)
			action(v, cmds[e.code]);
		return;
	}
	if (e.code == KEY_ENTER)
		action(v, F_RENAME);
	else if (e.code == KEY_PAGEUP)
		v->scroll -= page(v);
	else if (e.code == KEY_PAGEDOWN)
		v->scroll += page(v);
	else if (e.code == KEY_ESC)
		select_one(v, -1);
	else if (e.code == KEY_UP || e.code == KEY_DOWN || e.code == KEY_LEFT || e.code == KEY_RIGHT) {
		Item *i = selected(v);
		int c = v == views ? 1 : columns(v);
		int n = i ? (int)(i - v->items) + (e.code == KEY_UP	? -c
						   : e.code == KEY_DOWN ? c
						   : e.code == KEY_LEFT ? -1
									: 1)
			  : 0;
		if (n >= 0 && n < v->count) {
			select_one(v, n);
			if (n / c < v->scroll)
				v->scroll = n / c;
			else if (n / c >= v->scroll + page(v))
				v->scroll = n / c - page(v) + 1;
		}
	}
}
static void mouse(View *v, struct desk_event e, Rect *dirty)
{
	int x = e.x, y = e.y;
	Surface *s = &v->win->s;
	if (e.kind == DESK_EV_MOUSE_UP) {
		*dirty = (Rect){0};
		if (v->drag < 0)
			return;
		int snapshot = v->drag < v->count && mac_volume(v->items[v->drag].st.st_dev);
		if (e.value == DESK_DROP_TRASH) {
			v->drag = -1;
			*dirty = rect_make(0, 0, s->w, s->h);
			action(v, F_TRASH);
			return;
		}
		View *to = lookup(e.value);
		v->drag = -1;
		if (!to || (to == v && abs(x - v->x) + abs(y - v->y) < 6))
			return;
		if (to->dialog || (to != views && (y < heading() || x >= to->win->s.w - 16)))
			return;
		*dirty = rect_make(0, 0, s->w, s->h);
		int n = hit(to, x, y);
		if (v == to && v->mode == F_ICONS && (n < 0 || v->items[n].selected)) {
			for (int k = 0; k < v->count; k++) {
				Item *item = v->items + k;
				if (!item->selected)
					continue;
				Rect r = rect_offset(cell(v, k), x - v->x, y - v->y);
				if (r.x0 < 0 || r.y0 < (v == views ? 0 : heading()) ||
				    r.x0 + scaled(96) > s->w - (v == views ? 0 : 16) || r.y0 + 60 + extra() > bottom(v))
					continue;
				item->placed = text_size;
				item->x = r.x0;
				item->y = r.y0 + (v == views ? 0 : v->scroll * rowheight(v));
			}
			v->last = -1;
			return;
		}
		char path[FIND_PATH];
		strcpy(path, to->path);
		if (n >= 0 && S_ISDIR(to->items[n].st.st_mode)) {
			if (path_of(to, to->items + n, path)) {
				failure(v);
				return;
			}
		}
		if (!strcmp(path, v->path) || !strcmp(path, "/"))
			return;
		if (!strcmp(path, trash))
			action(v, F_TRASH);
		else if (below(path, trash))
			message(v, "Drop items on the Trash icon.");
		else {
			struct stat dest;
			int across = (below(path, NETWORK_DIR) || below(v->path, NETWORK_DIR)) &&
			             selected(v) && !stat(path, &dest) && selected(v)->st.st_dev != dest.st_dev;
			int copy = (e.mods & DESK_MOD_ALT) || snapshot || across;
			apply_at(v, copy ? F_PASTE : F_OPEN, path, !strcmp(path, desktop) ? x : -1, y);
		}
		return;
	}
	if (v->dialog) {
		Rect r = panel(s);
		x -= r.x0;
		y -= r.y0;
		if (v->dialog == F_OPTIONS) {
			if (y >= 30 && y < 52 && x >= 15 && x < 345)
				v->new_mode = F_ICONS + (x - 15) / 110;
			if (y >= 57 && y < 82 && x >= 15 && x < 345) {
				if (x < 170)
					v->new_bar = !v->new_bar;
				else
					v->new_hidden = !v->new_hidden;
			}
		}
		if (y >= 90 && y < 112) {
			if (v->dialog == F_INFO && v->box_info && x >= 15 && x < 129) {
				v->dialog = 0;
				action(v, F_MEMORY);
			} else if (x >= 264 && x < 338)
				confirm_dialog(v);
			else if (x >= 168 && x < 242)
				v->dialog = 0;
		}
		return;
	}
	if (v->bar && y >= bottom(v) && x < s->w - 16) {
		if (x < scaled(23))
			action(v, F_PARENT);
		else
			action(v, F_GO);
		return;
	}
	if (v != views && x >= s->w - 16) {
		if (y < heading()+13)
			v->scroll--;
		else if (y >= s->h - 16)
			v->scroll++;
		else
			v->scroll = (y - heading()-13) * limit(v) / (s->h - heading()-29);
		return;
	}
	int n = hit(v, x, y);
	/* A selection changes only the new and previously selected cells.
	 * Repaint all intersecting icons in z order for free placement. */
	Rect changed = {0};
	if (n < 0 || (!(e.mods & DESK_MOD_SHIFT) && !v->items[n].selected))
		for (int k = 0; k < v->count; k++)
			if (v->items[k].selected) changed = rect_union(changed, cell(v, k));
	if (n < 0) {
		*dirty = changed;
		select_one(v, -1);
		v->last = -1;
		return;
	}
	if (e.mods & DESK_MOD_SHIFT)
		v->items[n].selected ^= 1;
	else if (v->last == n && e.time_ms - v->when < wm_click_ms(500)) {
		v->last = -1;
		int folder = S_ISDIR(v->items[n].st.st_mode);
		open_item(v, v->items + n);
		if (folder && !v->dialog) *dirty = (Rect){0};
		return;
	} else if (!v->items[n].selected)
		select_one(v, n);
	*dirty = rect_union(changed, cell(v, n));
	v->last = n;
	v->when = e.time_ms;
	v->drag = n;
	v->x = x;
	v->y = y;
}
/* Send only names and flattened icons to the window manager. All HFS
 * parsing is done here, under the session account. */
static char pins[12][256];
static int npins;
static struct timespec pins_time;
static void menu_items(const char *folder, int type)
{
	View menu = {.mode = F_NAME};
	strcpy(menu.path, folder);
	scan(&menu);
	if (type == DESK_DOCK_ITEM) {
		struct desk_apple_item reset = {.h = {type, sizeof reset, views[0].win->id}};
		send(conn.fd, &reset, sizeof reset, MSG_NOSIGNAL);
		npins = 0;
		pins_time = menu.modified;
	}
	for (int k = 0; k < menu.count && k < 32; k++) {
		Item *i = menu.items + k;
		struct desk_apple_item m = {.h = {type, sizeof m, views[0].win->id}};
		if (type == DESK_DOCK_ITEM) {
			if (npins >= 12)
				break;
			if (!i->shortcut && !S_ISDIR(i->st.st_mode) && memcmp(i->mac.type, "APPL", 4) &&
			    !strstr(i->name, ".macapp"))
				continue;
			strcpy(pins[npins++], i->name);
			snprintf(m.name, sizeof m.name, "%.47s", i->name);
			char *suffix = strstr(m.name, ".macapp");
			if (suffix)
				*suffix = 0;
		} else {
			if (strlen(i->name) > 31)
				continue;
			strcpy(m.name, i->name);
			send(conn.fd, &m, sizeof m, MSG_NOSIGNAL);
			continue;
		}
		if (i->mac.icon) {
			memcpy(m.pixels, i->mac.icon->small, sizeof m.pixels);
			memcpy(m.mask, i->mac.icon->smask, sizeof m.mask);
		} else {
			Surface s;
			surface_init(&s, m.pixels, 16, 16, 16);
			icon(&s, i, 0, 0, 1);
			memset(m.mask, 255, sizeof m.mask);
		}
		send(conn.fd, &m, sizeof m, MSG_NOSIGNAL);
	}
	free_items(menu.items, menu.count);
}
int desk_finder_main(void)
{
	const char *user = getenv("HOME");
	if (!user || *user != '/' || strlen(user) >= sizeof home)
		return 1;
	strcpy(home, user);
	if (find_join(trash, home, ".Trash") || find_join(share, home, "Mac") ||
	    find_join(desktop, home, "Desktop") || find_join(APPS, share, "Applications"))
		return 1;
	struct stat st;
	if ((mkdir(share, 0700) && errno != EEXIST) || lstat(share, &st) || !S_ISDIR(st.st_mode) ||
	    (mkdir(APPS, 0700) && errno != EEXIST) || lstat(APPS, &st) || !S_ISDIR(st.st_mode))
		return 1;
	if ((mkdir(desktop, 0700) && errno != EEXIST) || lstat(desktop, &st) || !S_ISDIR(st.st_mode))
		return 1;
	if ((mkdir(trash, 0700) && errno != EEXIST) || lstat(trash, &st) || !S_ISDIR(st.st_mode))
		return 1;
	if (find_join(documents, home, "Documents") || find_join(downloads, home, "Downloads"))
		return 1;
	const char *folders[] = {"Documents", "Downloads", "Pictures", "Music", "Movies", "Public"};
	for (unsigned j = 0; j < sizeof folders / sizeof folders[0]; j++) {
		char path[FIND_PATH];
		if (!find_join(path, home, folders[j]))
			mkdir(path, 0700);
	}
	if (!stat(MAC_VOLUME, &st) && mac_index("/dev/sdc", st.st_dev))
		fprintf(stderr, "Finder: cannot index HFS snapshot\n");
	signal(SIGCHLD, SIG_IGN);
	palette_init();
	int shades[][3] = {{255, 255, 255}, {255, 130, 130}, {255, 184, 99},  {255, 244, 120},
			   {136, 222, 140}, {130, 202, 255}, {191, 157, 254}, {200, 200, 200}};
	for (int n = 0; n < 8; n++)
		colors[n] = palette_nearest(shades[n][0], shades[n][1], shades[n][2]);
	if (desk_connect(&conn, "Finder"))
		return 1;
	patterns_init(&conn, home);
	load_text_size();
	if (open_folder(desktop, 1))
		return 1;
	if (!stat(MAC_VOLUME, &st) && mac_volume(st.st_dev)) {
		menu_items(MAC_PANELS, DESK_PANEL_ITEM);
	}
	menu_items(APPS, DESK_DOCK_ITEM);
	struct desk_event e;
	for (;;) {
		int rc = desk_next_event(&conn, &e, network.fd >= 0 ? 100 : 1500);
		if (network.fd >= 0) network_poll();
		if (rc < 0)
			break;
		if (!rc) {
			if (network.fd >= 0) continue;
			if (!stat(APPS, &st) && (st.st_mtim.tv_sec != pins_time.tv_sec ||
						 st.st_mtim.tv_nsec != pins_time.tv_nsec))
				menu_items(APPS, DESK_DOCK_ITEM);
			for (View *v = views; v < views + WINDOWS; v++)
				if (v->win && !v->dialog && v->drag < 0) {
					struct stat st;
					if (!stat(v->path, &st) &&
					    (st.st_mtim.tv_sec != v->modified.tv_sec ||
					     st.st_mtim.tv_nsec != v->modified.tv_nsec)) {
						scan(v);
						draw(v);
					}
				}
			continue;
		}
		if (network.view.win && e.h.win == network.view.win->id) {
			network_event(e);
			continue;
		}
		if (accessibility_event(e)) continue;
		if (patterns_event(&e)) {
			draw(views);
			continue;
		}
		if (command.win && e.h.win == command.win->id) {
			command_event(e);
			continue;
		}
		View *v = lookup(e.h.win);
		if (!v)
			continue;
		switch (e.kind) {
		case DESK_EV_RESIZE:
			surface_init(&v->win->s, v->win->s.pix, e.x, e.y, v->win->s.stride);
			v->scroll = 0;
			break;
		case DESK_EV_DOCK:
			if (e.value == DESK_DOCK_CONTEXT) {
				View *folder;
				int empty = e.code == DESK_DOCK_TRASH;
				if (!empty && e.code >= npins) break;
				if (locate_view(empty ? trash : APPS, 0, 0, &folder)) {
					failure(v);
					break;
				}
				if (empty) action(folder, F_EMPTY);
				else {
					scan(folder);
					for (int j = 0; j < folder->count; j++)
						if (!strcmp(folder->items[j].name, pins[e.code])) {
							select_one(folder, j);
							folder->scroll = j / columns(folder);
							break;
						}
				}
				draw(folder);
			} else if (e.code == DESK_DOCK_TRASH) {
				if (open_folder(trash, 0))
					failure(v);
			} else if (e.code < npins) {
				View menu = {.mode = F_NAME};
				strcpy(menu.path, APPS);
				scan(&menu);
				for (int j = 0; j < menu.count; j++)
					if (!strcmp(menu.items[j].name, pins[e.code])) {
						open_item(&menu, menu.items + j);
						if (menu.dialog)
							message(v, menu.prompt);
						break;
					}
				free_items(menu.items, menu.count);
			}
			break;
		case DESK_EV_MENU:
			action(v, e.code);
			break;
		case DESK_EV_KEY:
			if (!e.value)
				continue;
			key(v, e);
			break;
		case DESK_EV_MOUSE_DOWN:
		case DESK_EV_MOUSE_UP: {
			Rect dirty = rect_make(0, 0, v->win->s.w, v->win->s.h);
			mouse(v, e, &dirty);
			if (v->win) draw_region(v, dirty);
			continue;
		}
		case DESK_EV_CLOSE:
			close_view(v);
			break;
		default:
			continue;
		}
		if (v->win)
			draw(v);
	}
	return 0;
}
