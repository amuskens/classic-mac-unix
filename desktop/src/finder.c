/* System 7-style spatial Finder. The desktop and each open directory
 * have independent selection, scroll position and presentation. */
#define _GNU_SOURCE
#include "finder.h"
#include "deskc.h"
#include "finder_mac.h"
#include <dirent.h>
#include <errno.h>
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
static char APPS[FIND_PATH];
#define WINDOWS 8
typedef struct {
	char name[256];
	const char *shortcut;
	struct stat st;
	MacInfo mac;
	int selected, label;
	int placed, x, y; /* free placement in icon view */
} Item;
typedef struct {
	DeskWin *win;
	char path[FIND_PATH];
	Item *items;
	int count, capacity, mode, scroll, hidden;
	int dialog, replace, box_info;
	char prompt[512], input[256];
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
static const char *kind(const Item *i)
{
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
	if (S_ISLNK(i->st.st_mode))
		return "Alias";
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
		add(v, "Linux", "/");
		add(v, "Home", home);
		add(v, "Mac", share);
		add(v, "Applications", APPS);
		add(v, "Trash", trash);
		if (!stat("/dev/sr0", &st) && S_ISBLK(st.st_mode))
			add(v, "CD-ROM", "/dev/sr0");
		if (!stat(MAC_VOLUME, &st) && mac_volume(st.st_dev))
			add(v, "Macintosh HD", MAC_VOLUME);
	}
	if (!strcmp(v->path, APPS)) {
		static const char *profiles[] = {PROFILES "/Photoshop", PROFILES "/SimpleText"};
		for (unsigned j = 0; j < sizeof profiles / sizeof profiles[0]; j++)
			add(v, base(profiles[j]), profiles[j]);
	}
	struct dirent *e;
	while ((e = readdir(d))) {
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
		return;
	}
	int blue = palette_nearest(151, 192, 246), light = palette_nearest(213, 233, 255);
	int folder = S_ISDIR(i->st.st_mode);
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
		if (i->shortcut)
			gfx_text(s, x + 12, y + 24,
				 i->shortcut == home	? "H"
				 : i->shortcut == share ? "M"
							: "A",
				 C_BLUE, 1);
	} else {
		box(s, x + 5, y + 1, 22, 29, C_WHITE);
		for (int k = 0; k < 7; k++)
			gfx_hline(s, x + 20 + k, x + 27, y + 1 + k, C_WHITE);
		gfx_line(s, x + 20, y + 1, x + 26, y + 7, C_BLACK);
		box(s, x + 19, y + 2, 1, 7, C_BLACK);
		gfx_hline(s, x + 19, x + 27, y + 8, C_BLACK);
		for (int k = 12; k < 26; k += 3)
			gfx_hline(s, x + 9, x + 23, y + k, C_GRAY4);
		if (S_ISLNK(i->st.st_mode))
			gfx_text(s, x, y + 28, "->", C_BLACK, 1);
	}
	if (i->selected)
		gfx_invert(s, rect_make(x, y, small ? 16 : 32, small ? 16 : 32));
}
static int columns(View *v) { return v->mode >= F_NAME ? 1 : (v->win->s.w - 16) / 100; }
static int rowheight(View *v) { return v->mode == F_ICONS ? 66 : v->mode == F_SMALL ? 46 : 20; }
static int page(View *v) { return (v->win->s.h - 26) / rowheight(v); }
static int limit(View *v)
{
	int c = columns(v), m = (v->count + c - 1) / c - page(v);
	return m > 0 ? m : 0;
}
static Rect cell(View *v, int n)
{
	Surface *s = &v->win->s;
	Item *i = v->items + n;
	if (i->placed && v->mode == F_ICONS)
		return rect_make(i->x, i->y - (v == views ? 0 : v->scroll * rowheight(v)), 96, 60);
	if (v == views) {
		if (v->items[n].shortcut == trash)
			return rect_make(s->w - 98, s->h - 68, 96, 60);
		int rows = (s->h - 70) / 64;
		return rect_make(s->w - 98 - (n / rows) * 98, 10 + 64 * (n % rows), 96, 60);
	}
	int c = columns(v), w = (s->w - 16) / c, h = rowheight(v);
	return rect_make(n % c * w, 26 + (n / c - v->scroll) * h, w, h);
}
static int hit(View *v, int x, int y)
{
	if (v != views && y < 26)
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
static Rect panel(Surface *s) { return rect_make((s->w - 360) / 2, (s->h - 126) / 2, 360, 126); }
static void draw(View *v)
{
	Surface *s = &v->win->s;
	int w = s->w, h = s->h;
	Rect all = rect_make(0, 0, w, h);
	gfx_set_clip(s, all);
	char text[512], name[256];
	if (v == views) {
		static const uint8_t pat[] = {128, 0, 8, 0, 128, 0, 8, 0};
		gfx_pattern(s, all, pat, C_DESK_FG, C_DESK_BG);
	} else {
		gfx_fill(s, all, C_WHITE);
		struct statvfs fs;
		snprintf(text, sizeof text, "%d item%s", v->count, v->count == 1 ? "" : "s");
		gfx_text(s, 10, 16, text, C_BLACK, 0);
		if (!statvfs(v->path, &fs) && fs.f_blocks) {
			snprintf(text, sizeof text, "%lluK in disk       %lluK available",
				 (unsigned long long)(fs.f_blocks - fs.f_bfree) * fs.f_frsize / 1024,
				 (unsigned long long)fs.f_bavail * fs.f_frsize / 1024);
			gfx_text(s, 110, 16, text, C_BLACK, 0);
		}
		gfx_hline(s, 0, w, 22, C_BLACK);
		gfx_hline(s, 0, w, 24, C_GRAY4);
		if (v->scroll > limit(v))
			v->scroll = limit(v);
		if (v->scroll < 0)
			v->scroll = 0;
		box(s, w - 16, 23, 16, h - 23, C_GRAY2);
		for (int k = 0; k < 2; k++) {
			int y = k ? h - 16 : 23;
			box(s, w - 16, y, 16, 16, C_WHITE);
			for (int j = 0; j < 5; j++)
				gfx_hline(s, w - 8 - j, w - 7 + j, y + (k ? 10 - j : 5 + j), C_BLACK);
		}
		if (limit(v))
			box(s, w - 16, 39 + (h - 71) * v->scroll / limit(v), 16, 16, C_WHITE);
		gfx_set_clip(s, rect_make(0, 26, w - 16, h - 26));
	}
	for (int n = 0; n < v->count; n++) {
		Item *i = v->items + n;
		Rect r = cell(v, n);
		if (r.y1 <= 26 || r.y0 >= h)
			continue;
		int fg = i->selected ? C_WHITE : C_BLACK, bg = i->selected ? C_BLACK : colors[i->label];
		int y = r.y0 + 3;
		if (v != views && v->mode >= F_NAME) {
			gfx_fill(s, r, bg);
			icon(s, i, 5, y - 1, 1);
			fit(name, i->name, w - 285);
			gfx_text(s, 26, y + 11, name, fg, 0);
			snprintf(text, sizeof text, "%ld K", (long)((i->st.st_size + 1023) / 1024));
			gfx_text(s, w - 250, y + 11, S_ISDIR(i->st.st_mode) ? "--" : text, fg, 0);
			gfx_text(s, w - 190, y + 11, v->mode == F_LABEL ? labels[i->label] : kind(i), fg, 0);
			strftime(text, sizeof text, "%d %b %Y", localtime(&i->st.st_mtime));
			gfx_text(s, w - 101, y + 11, text, fg, 0);
		} else {
			int x = (r.x0 + r.x1) / 2, small = v != views && v->mode == F_SMALL;
			icon(s, i, x - (small ? 8 : 16), y, small);
			fit(name, i->name, r.x1 - r.x0 - 9);
			int len = gfx_text_width(name, 0);
			y += small ? 18 : 34;
			gfx_fill(s, rect_make(x - len / 2 - 3, y, len + 6, 16), bg);
			gfx_text(s, x - len / 2, y + 12, name, fg, 0);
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
		snprintf(text, sizeof text, "%s", v->prompt);
		int yy = y + 23;
		for (char *p = strtok(text, "\n"); p; p = strtok(NULL, "\n")) {
			fit(name, p, 323);
			gfx_text(s, x + 15, yy, name, C_BLACK, 0);
			yy += 18;
		}
		if (v->dialog != F_INFO && v->dialog != F_EMPTY) {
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
	desk_damage(v->win, all);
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
static int open_folder(const char *path, int background)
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
		if (a->win && !strcmp(a->path, p)) {
			request(a, DESK_SELECT);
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
	const char *title = !strcmp(v->path, "/")     ? "Linux"
			    : !strcmp(v->path, home)  ? "Home"
			    : !strcmp(v->path, trash) ? "Trash"
			    : !strcmp(v->path, APPS)  ? "Applications"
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
	return 0;
}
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
	if (!i || !S_ISREG(i->st.st_mode) || path_of(v, i, path)) return 0;
	if (below(path, PROFILES)) return 1;
	const char *ext = strrchr(path, '.');
	if (ext && !strcasecmp(ext, ".macapp")) return 1;
	if (memcmp(i->mac.type, "APPL", 4)) return 0;
	if (below(path, share)) return 1;
	if (!memcmp(i->mac.creator, "8BIM", 4)) strcpy(path, PROFILES "/Photoshop");
	else if (!memcmp(i->mac.creator, "ttxt", 4)) strcpy(path, PROFILES "/SimpleText");
	else return 0;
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
		if (open_folder(p, 0))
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
	const char *app = below(p, PROFILES) ? i->name : NULL;
	if (!app && (!memcmp(i->mac.type, "APPL", 4) || !memcmp(i->mac.type, "adrp", 4))) {
		if (!memcmp(i->mac.creator, "8BIM", 4))
			app = "Photoshop";
		else if (!memcmp(i->mac.creator, "ttxt", 4))
			app = "SimpleText";
		if (!app) {
			if (mac_volume(st.st_dev) && !memcmp(i->mac.type, "APPL", 4)) {
				char dest[FIND_PATH];
				if (find_join(dest, APPS, i->name) || find_transfer(p, dest, 1))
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
static int change(View *v, Item *i, int cmd, const char *dir)
{
	char p[FIND_PATH], to[FIND_PATH], leaf[256];
	if (path_of(v, i, p))
		return -1;
	if (i->shortcut || reserved(p)) {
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
static void apply(View *v, int cmd, const char *dir)
{
	if (!selected(v)) {
		message(v, "Select an item first.");
		return;
	}
	for (int n = 0; n < v->count; n++)
		if (v->items[n].selected) {
			if (change(v, v->items + n, cmd, dir)) {
				failure(v);
				break;
			}
			if (cmd == F_COPY || cmd == F_RENAME)
				break;
		}
	if (cmd != F_COPY)
		refresh();
}
static void confirm_dialog(View *v)
{
	int cmd = v->dialog;
	v->dialog = 0;
	if (cmd == F_INFO)
		return;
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
static void action(View *v, int cmd)
{
	Item *i = selected(v);
	char p[FIND_PATH];
	if (v->dialog)
		return;
	v->last = -1;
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
		strcpy(p, v->path);
		*strrchr(p, '/') = 0;
		if (open_folder(*p ? p : "/", 0))
			failure(v);
		break;
	case F_HOME:
		if (open_folder(home, 0))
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
		else if (v->dialog != F_INFO && v->dialog != F_EMPTY &&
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
	if (e.mods & DESK_MOD_META) {
		static const int cmds[KEY_MAX + 1] = {
		    [KEY_N] = F_NEW,	 [KEY_O] = F_OPEN,    [KEY_I] = F_INFO, [KEY_D] = F_DUP,
		    [KEY_M] = F_ALIAS,	 [KEY_Y] = F_PUTBACK, [KEY_F] = F_FIND, [KEY_BACKSPACE] = F_TRASH,
		    [KEY_C] = F_COPY,	 [KEY_V] = F_PASTE,   [KEY_A] = F_ALL,	[KEY_UP] = F_PARENT,
		    [KEY_DOWN] = F_OPEN, [KEY_R] = F_REFRESH};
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
static void mouse(View *v, struct desk_event e)
{
	int x = e.x, y = e.y;
	Surface *s = &v->win->s;
	if (e.kind == DESK_EV_MOUSE_UP) {
		if (v->drag < 0)
			return;
		int snapshot = v->drag < v->count && mac_volume(v->items[v->drag].st.st_dev);
		View *to = lookup(e.value);
		v->drag = -1;
		if (!to || (to == v && abs(x - v->x) + abs(y - v->y) < 6))
			return;
		if (to->dialog || (to != views && (y < 26 || x >= to->win->s.w - 16)))
			return;
		int n = hit(to, x, y);
		if (v == to && v->mode == F_ICONS && (n < 0 || v->items[n].selected)) {
			for (int k = 0; k < v->count; k++) {
				Item *item = v->items + k;
				if (!item->selected)
					continue;
				Rect r = rect_offset(cell(v, k), x - v->x, y - v->y);
				if (r.x0 < 0 || r.y0 < (v == views ? 0 : 26) ||
				    r.x0 + 96 > s->w - (v == views ? 0 : 16) || r.y0 + 60 > s->h)
					continue;
				item->placed = 1;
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
		if (!strcmp(path, v->path))
			return;
		if (!strcmp(path, trash))
			action(v, F_TRASH);
		else if (below(path, trash))
			message(v, "Drop items on the Trash icon.");
		else
			apply(v, ((e.mods & DESK_MOD_ALT) || snapshot) ? F_PASTE : F_OPEN, path);
		return;
	}
	if (v->dialog) {
		Rect r = panel(s);
		x -= r.x0;
		y -= r.y0;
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
	if (v != views && x >= s->w - 16) {
		if (y < 39)
			v->scroll--;
		else if (y >= s->h - 16)
			v->scroll++;
		else
			v->scroll = (y - 39) * limit(v) / (s->h - 55);
		return;
	}
	int n = hit(v, x, y);
	if (n < 0) {
		select_one(v, -1);
		v->last = -1;
		return;
	}
	if (e.mods & DESK_MOD_SHIFT)
		v->items[n].selected ^= 1;
	else if (v->last == n && e.time_ms - v->when < 500) {
		v->last = -1;
		open_item(v, v->items + n);
		return;
	} else if (!v->items[n].selected)
		select_one(v, n);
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
	if (!stat(MAC_VOLUME, &st) && mac_index("/dev/sdc", st.st_dev))
		fprintf(stderr, "Finder: cannot index HFS snapshot\n");
	signal(SIGCHLD, SIG_IGN);
	palette_init();
	int shades[][3] = {{255, 255, 255}, {255, 130, 130}, {255, 184, 99},  {255, 244, 120},
			   {136, 222, 140}, {130, 202, 255}, {191, 157, 254}, {200, 200, 200}};
	for (int n = 0; n < 8; n++)
		colors[n] = palette_nearest(shades[n][0], shades[n][1], shades[n][2]);
	if (desk_connect(&conn, "Finder") || open_folder(desktop, 1) || open_folder(home, 0))
		return 1;
	if (!stat(MAC_VOLUME, &st) && mac_volume(st.st_dev)) {
		menu_items(MAC_VOLUME "/System Folder/Apple Menu Items", DESK_APPLE_ITEM);
		menu_items(MAC_PANELS, DESK_PANEL_ITEM);
	}
	menu_items(APPS, DESK_DOCK_ITEM);
	struct desk_event e;
	for (;;) {
		int rc = desk_next_event(&conn, &e, 1500);
		if (rc < 0)
			break;
		if (!rc) {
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
		View *v = lookup(e.h.win);
		if (!v)
			continue;
		switch (e.kind) {
		case DESK_EV_RESIZE:
			surface_init(&v->win->s, v->win->s.pix, e.x, e.y, v->win->s.stride);
			v->scroll = 0;
			break;
		case DESK_EV_DOCK:
			if (e.code < npins) {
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
		case DESK_EV_MOUSE_UP:
			mouse(v, e);
			break;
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
