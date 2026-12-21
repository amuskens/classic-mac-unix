/* System 7-style spatial Finder. The desktop and each open directory
 * have independent selection, scroll position and presentation. */
#define _GNU_SOURCE
#include "finder.h"
#include "finder_types.h"
#include "controls.h"
#include "route.h"
#include "patterns.h"
#include "../../tools/terminal/vt.h"
#include "clip.h"
#include "deskc.h"
#include "wm.h"
#include "finder_mac.h"
#include "netshare.h"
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
enum { B_NONE, B_COMPUTER, B_NETWORK, B_DISK, B_SCSI, B_CD, B_FLOPPY, B_SERVER };
static const char everything[] = "Everything";
static void network_show(int cmd);
#define WINDOWS 8
typedef struct {
	char name[256];
	const char *shortcut;
	char *owned;
	int badge, app;
	struct stat st;
	MacInfo mac;
	int selected, label;
	int placed, x, y; /* text size at placement, and position in icon view */
} Item;
typedef struct OpenWith OpenWith;
typedef struct {
	DeskWin *win;
	OpenWith *open_with;
	char path[FIND_PATH];
	Item *items;
	int count, capacity, mode, scroll, hidden, trash_index;
	int dialog, replace, box_info, volume, bar, mounts_dirty, sidecars;
	int new_mode, new_hidden, new_bar;
	char prompt[512], input[FIND_PATH];
	int last, drag, x, y, hover, temporary, thumb;
	unsigned when;
	dev_t catalog_dev;
	int waiting, next_icon, links_waiting;
	struct timespec modified;
} View;
static void free_open_with(View *v);
static View views[WINDOWS];
static int catalog_delay, pins_waiting;
static void refresh_pins(void);
static DeskConn conn;
static char home[FIND_PATH], trash[FIND_PATH], share[FIND_PATH], desktop[FIND_PATH];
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
static int resolve_app(char *p, MacInfo *mac, int *waiting)
{
	if (!below(p, home)) return 0;
	char *target = realpath(p, NULL);
	if (!target) return 0;
	struct stat st;
	MacInfo info = {0};
	int ok = strlen(target) < FIND_PATH && !lstat(target, &st) && S_ISREG(st.st_mode);
	if (ok && mac_pending(st.st_dev)) {
		if (waiting) *waiting = 1;
		ok = 0;
	}
	if (ok) {
		mac_index_scsi(target, st.st_dev);
		ok = below(target, home) || below(target, NETWORK_DIR) || below(target, PROFILES) || mac_volume(st.st_dev);
	}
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
static int launcher(const char *name)
{
	const char *suffix = strrchr(name, '.');
	return suffix && suffix != name && !strcasecmp(suffix, ".macapp");
}

/* Keep the actual Unix name and the exact HFS path for launching. */
static const char *display_name(const Item *i, char *out)
{
	if (!S_ISREG(i->st.st_mode) || !launcher(i->name)) return i->name;
	size_t n = strlen(i->name) - 7;
	memcpy(out, i->name, n);
	out[n] = 0;
	char *mark = strstr(out, "™");
	if (mark) memmove(mark, mark+3, strlen(mark+3)+1);
	return out;
}

static const char *kind(const Item *i)
{
	if (S_ISLNK(i->st.st_mode))
		return "Alias";
	if (i->app)
		return "Application";
	if (!memcmp(i->mac.type, "cdev", 4))
		return "Control Panel";
	if (!memcmp(i->mac.type, "dfil", 4))
		return "Accessory";
	if (i->badge) {
		static const char *types[] = {"", "Computer", "Network", "Disk",
		                              "SCSI disk", "CD-ROM", "Floppy", "Server volume"};
		return types[i->badge];
	}
	if (i->shortcut == trash)
		return "Trash";
	if (i->shortcut && (!strcmp(i->shortcut, "/") || !strcmp(i->shortcut, MAC_VOLUME)))
		return "Disk";
	if (S_ISDIR(i->st.st_mode))
		return "Folder";
	FindType type;
	if (S_ISREG(i->st.st_mode) && find_type(&type, i->name, i->mac.type) && type.kind == FIND_MOVIE)
		return "QuickTime movie";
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
	free_open_with(v);
	v->dialog = F_INFO;
	v->box_info = 0;
	snprintf(v->prompt, sizeof v->prompt, "%s", s);
	v->input[0] = 0;
}
static void failure(View *v) { message(v, strerror(errno)); }
static int order, categories_first;
static int compare(const void *l, const void *r)
{
	const Item *a = l, *b = r;
	if (categories_first && (a->badge >= B_DISK) != (b->badge >= B_DISK))
		return (a->badge >= B_DISK) ? 1 : -1;
	if (order == F_SIZE && a->st.st_size + a->mac.size != b->st.st_size + b->mac.size)
		return a->st.st_size + a->mac.size > b->st.st_size + b->mac.size ? -1 : 1;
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
	/* External HFS views fetch metadata after the names are visible. */
	if (!v->catalog_dev &&
	    (mac_volume(i->st.st_dev) || below(p, PROFILES) || below(p, share) || below(p, APPS) ||
	     below(p, home) || (v->sidecars && S_ISREG(i->st.st_mode)))) {
		mac_info(p, &i->st, &i->mac);
		if (i->mac.invisible && !v->hidden) {
			free(i->mac.icon);
			return 0;
		}
	}
	unsigned char label;
	if (!target && lgetxattr(p, "user.finder.label", &label, 1) == 1 && label < 8)
		i->label = label;
	/* A profile is a Linux file, often without any Mac metadata. Keep
	 * the launch identity even when displaying a link under another name. */
	i->app = S_ISLNK(i->st.st_mode) ? resolve_app(p, &i->mac, &v->links_waiting) :
	         S_ISREG(i->st.st_mode) && application(p, &i->mac);
	v->count++;
	return 0;
}
static void free_items(Item *items, int n)
{
	for (int k = 0; k < n; k++) {
		free(items[k].mac.icon);
		free(items[k].owned);
	}
	free(items);
}
#include "finder_volumes.h"
static void sort_items(View *v)
{
	order = v->mode;
	categories_first = v->volume && (order == F_ICONS || order == F_SMALL);
	if (v != views && v->count)
		qsort(v->items, v->count, sizeof(Item), compare);
}

/* Apply in-memory Finder flags before sorting, without reading resources.
 * Keep selection and placement attached to the original items. */
static void catalog_info(View *v)
{
	v->waiting = 0;
	if (!mac_volume(v->catalog_dev)) {
		v->catalog_dev = 0;
		return;
	}
	int n = 0;
	for (int k = 0; k < v->count; k++) {
		Item *i = v->items + k;
		if (i->st.st_dev == v->catalog_dev && S_ISREG(i->st.st_mode)) {
			const MacFork *f = mac_fork(i->st.st_ino);
			if (f) {
				if (!v->hidden && (be16(f->info + 8) & 0x4000)) {
					free(i->mac.icon);
					continue;
				}
				memcpy(i->mac.type, f->info, 4);
				memcpy(i->mac.creator, f->info + 4, 4);
				i->mac.size = f->size;
				i->app = application(i->name, &i->mac);
			}
		}
		if (n != k) v->items[n] = *i;
		n++;
	}
	v->count = n;
}

static void scan(View *v)
{
	v->catalog_dev = 0;
	v->next_icon = v->waiting = v->links_waiting = 0;
	v->mounts_dirty = 0;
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
	v->hover = 0;
	v->last = v->drag = -1;
	struct stat st;
	if (!fstat(dirfd(d), &st)) {
		if (!strncmp(v->path, "/Volumes/SCSI/", 14)) {
			v->waiting = mac_pending(st.st_dev);
			if (v->waiting || mac_volume(st.st_dev)) v->catalog_dev = st.st_dev;
		}
		v->modified = st.st_mtim;
	}
	if (v == views) {
		volume_item(v, everything, volume, B_COMPUTER);
		add_volumes(v);
		v->trash_index = v->count;
		add(v, "Trash", trash);
	} else if (v->volume) {
		add_volumes(v);
		volume_item(v, "Network", volume, B_NETWORK);
		add(v, "Applications", APPS);
		add(v, "Library", "/usr/share");
		add(v, "Users", "/home");
		add(v, "System", "/usr");
	}
	if (!strcmp(v->path, trash)) mounted_trash(v);
	if (!strcmp(v->path, APPS)) {
		DIR *profiles = opendir(PROFILES);
		struct dirent *entry;
		while (profiles && (entry = readdir(profiles))) {
			char path[FIND_PATH];
			if (!route_app_ok(entry->d_name) || find_join(path, PROFILES, entry->d_name)) continue;
			volume_item(v, entry->d_name, path, B_NONE);
		}
		if (profiles) closedir(profiles);
	}
	/* Avoid probing two absent sidecars for every binary in /usr/bin. */
	v->sidecars = !fstatat(dirfd(d), ".finf", &st, AT_SYMLINK_NOFOLLOW) && S_ISDIR(st.st_mode);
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
				    i->badge == old[n].badge &&
				    (i->shortcut == old[n].shortcut ||
				     (i->owned && old[n].owned && !strcmp(i->owned, old[n].owned)))) {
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
	if (v->catalog_dev && !v->waiting) catalog_info(v);
	if (v->catalog_dev || v == views || v->volume) catalog_delay = 10;
	sort_items(v);
}
static void box(Surface *s, int x, int y, int w, int h, int color)
{
	Rect r = rect_make(x, y, w, h);
	gfx_fill(s, r, color);
	gfx_frame(s, r, C_BLACK);
}
#include "finder_devices.h"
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
enum { COMPUTER_ICON, FLOPPY_ICON, TRASH_ICON, FOLDER_ICON, DOCUMENT_ICON, SYSTEM_ICON, SHARE_ICON, APPLICATION_ICON, STOCK_COUNT };
static struct MacIcon *stock[STOCK_COUNT];
static const int stock_ids[STOCK_COUNT] = {-16482, -3998, -3993, -3999, -4000, -3983, -3978, -3996};

static struct MacIcon *stock_icon(Item *i)
{
	if (i->mac.icon) return i->mac.icon;
	if (i->app) return stock[APPLICATION_ICON];
	if (i->badge == B_COMPUTER) return stock[COMPUTER_ICON];
	if (i->badge == B_FLOPPY) return stock[FLOPPY_ICON];
	if (i->badge == B_SERVER) return stock[SHARE_ICON];
	if (i->badge) return NULL;
	if (i->shortcut == trash) return stock[TRASH_ICON];
	if (i->shortcut && !strcmp(i->shortcut, "/usr")) return stock[SYSTEM_ICON];
	return stock[S_ISDIR(i->st.st_mode) ? FOLDER_ICON : DOCUMENT_ICON];
}

/* A native hand and pencil for systems built without a System suitcase. */
static void native_application(Surface *s, int x, int y, int small)
{
	int u = small ? 1 : 2, mid = 8*u;
	for (int row = 1; row < 2*mid; row++) {
		int half = mid - 1 - abs(mid - row);
		int left = x + mid - half - 1, right = x + mid + half - 1;
		gfx_hline(s, left, right+1, y+row, C_BLACK);
		if (half) gfx_hline(s, left+1, right, y+row, C_WHITE);
	}
	/* Cuff, hand and the pencil tip against the page. */
	int paper = gfx_screen_bits == 1 ? C_WHITE : C_GRAY2;
	box(s, x+9*u, y+8*u, 6*u, 5*u, paper);
	box(s, x+14*u, y+9*u, 2*u, 5*u, C_BLACK);
	box(s, x+6*u, y+9*u, 7*u, 2*u+1, gfx_screen_bits == 1 ? C_WHITE : C_FACE1);
	gfx_line(s, x+5*u, y+10*u, x+6*u, y+9*u, C_BLACK);
	gfx_line(s, x+5*u, y+10*u, x+6*u, y+11*u, C_BLACK);
	gfx_line(s, x+8*u, y+10*u, x+10*u, y+8*u, C_BLACK);
	gfx_line(s, x+9*u, y+10*u, x+11*u, y+8*u, paper);
	gfx_line(s, x+10*u, y+10*u, x+11*u, y+9*u, C_BLACK);
}

static void paint_icon(Surface *s, Item *i, int x, int y, int small)
{
	if (i->app) {
		native_application(s, x, y, small);
		if (S_ISLNK(i->st.st_mode)) alias_badge(s, x, y, small);
		return;
	}
	if (i->badge) { device_icon(s, i->badge, x, y, small); return; }
	if (S_ISDIR(i->st.st_mode) && i->shortcut != trash) {
		native_folder(s, x, y, small);
		if (i->shortcut) folder_badge(s, i->name, x, y, small, 0);
	} else if (small) {
		box(s, x+2, y+1, 11, 14, C_WHITE);
		gfx_hline(s, x+3, x+12, y+5, C_GRAY4);
	} else if (i->shortcut == trash) {
		box(s, x + 6, y + 7, 20, 23, C_GRAY2);
		for (int k = 9; k < 25; k += 4) {
			gfx_vline(s, x + k, y + 10, y + 28, C_GRAY5);
			gfx_vline(s, x + k + 1, y + 10, y + 28, C_WHITE);
		}
		box(s, x + 12, y + 1, 8, 5, C_GRAY3);
		box(s, x + 3, y + 4, 26, 5, C_GRAY1);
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
}

/* Native artwork never uses index 254. Preserve wallpaper in the
 * transparent area, including between parts of a device icon. */
static void icon(Surface *s, Item *i, int x, int y, int small, int highlighted)
{
	struct MacIcon *ic = stock_icon(i);
	if (ic) {
		const Byte *im = small ? ic->small : ic->image, *mask = small ? ic->smask : ic->mask;
		int w = small ? 16 : 32;
		for (int j = 0; j < w * w; j++)
			if (mask[j / 8] & (128 >> (j % 8))) {
				int px = x + j % w, py = y + j / w;
				if (rect_contains(s->clip, px, py))
					s->pix[py * s->stride + px] = highlighted ? shade_icon(im[j]) : im[j];
			}
		if (ic == stock[FOLDER_ICON] && i->shortcut)
			folder_badge(s, i->name, x, y, small, highlighted);
		if (S_ISLNK(i->st.st_mode)) alias_badge(s, x, y, small);
		return;
	}
	if (!highlighted) {
		paint_icon(s, i, x, y, small);
		return;
	}
	int w = small ? 16 : 32;
	uint8_t pixels[32*32];
	Surface tile;
	memset(pixels, 254, w*w);
	surface_init(&tile, pixels, w, w, w);
	paint_icon(&tile, i, 0, 0, small);
	Rect r = rect_isect(s->clip, rect_make(x, y, w, w));
	for (int py = r.y0; py < r.y1; py++)
		for (int px = r.x0; px < r.x1; px++) {
			uint8_t c = pixels[(py-y)*w+px-x];
			if (c != 254) s->pix[py*s->stride+px] = shade_icon(c);
		}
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
		/* Trash occupies the bottom corner, outside the regular grid. */
		if (n > v->trash_index) n--;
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
	/* Small icons and lists have fixed cells, even with a custom text size. */
	if (v != views && v->mode != F_ICONS) {
		int c = columns(v), width = (v->win->s.w - 16) / c;
		if (x < 0 || x >= c * width) return -1;
		int n = (v->scroll + (y - heading()) / rowheight(v)) * c + x / width;
		return n >= 0 && n < v->count ? n : -1;
	}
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
#include "finder_font.h"
static void field_text(Surface *s, int x, int y, int width, const char *value, int fg)
{
	char label[256];
	finder_fit(label, value, width);
	finder_label(s, x, y, label, fg);
}
#include "finder_open.h"
static Rect panel(Surface *s) { return rect_make((s->w - 360) / 2, (s->h - 126) / 2, 360, 126); }
static Rect draw_input(View *v)
{
	Surface *s = &v->win->s;
	Rect r = panel(s);
	Rect field = rect_make(r.x0 + 15, r.y0 + 40, 330, 24);
	box(s, field.x0, field.y0, 330, 24, v->replace ? C_BLACK : C_WHITE);
	const char *p = gfx_text_tail(v->input, 312, 0);
	int end = gfx_text(s, r.x0 + 20, r.y0 + 56, p, v->replace ? C_WHITE : C_BLACK, 0);
	if (!v->replace) gfx_vline(s, end + 1, r.y0 + 44, r.y0 + 60, C_BLACK);
	return rect_isect(field, s->clip);
}
static int boot_dialog(int cmd) { return cmd == F_BOOT || cmd == F_BOOT_SPACE; }
static int dialog_edits(int cmd)
{
	return cmd != F_INFO && cmd != F_EMPTY && cmd != F_OPTIONS && !boot_dialog(cmd);
}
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
		if (dirty.y0 < heading()-3) {
			struct statvfs fs;
			snprintf(text, sizeof text, "%d item%s", v->count, v->count == 1 ? "" : "s");
			if (v->waiting) strcpy(text, "Indexing...");
			int baseline = 16 + scaled(10) - 10;
			int space = scaled(100) + 10;
			field_text(s, 10, baseline, space - 16, text, C_BLACK);
			if (!statvfs(v->path, &fs) && fs.f_blocks) {
				snprintf(text, sizeof text, "%lluK in disk       %lluK available",
					 (unsigned long long)(fs.f_blocks - fs.f_bfree) * fs.f_frsize / 1024,
					 (unsigned long long)fs.f_bavail * fs.f_frsize / 1024);
				if (finder_width(text) > w - space - 8)
					snprintf(text, sizeof text, "%lluK available",
						 (unsigned long long)fs.f_bavail * fs.f_frsize / 1024);
				field_text(s, space, baseline, w - space - 8, text, C_BLACK);
			}
			gfx_hline(s, 0, w, heading()-4, C_BLACK);
		}
		gfx_hline(s, 0, w, heading()-2, C_GRAY4);
		if (v->scroll > limit(v))
			v->scroll = limit(v);
		if (v->scroll < 0)
			v->scroll = 0;
		box(s, w - 16, heading()-3, 16, h - heading()+3 - DESK_GROW_SIZE, C_GRAY2);
		for (int k = 0; k < 2; k++) {
			int y = k ? h - 16 - DESK_GROW_SIZE : heading()-3;
			if (gfx_scroll_arrow(s, w - 16, y, k, 0, k ? v->scroll >= limit(v) : !v->scroll))
				continue;
			box(s, w - 16, y, 16, 16, C_WHITE);
			for (int j = 0; j < 5; j++)
				gfx_hline(s, w - 8 - j, w - 7 + j, y + (k ? 10 - j : 5 + j), C_BLACK);
		}
		if (limit(v))
			box(s, w - 16, heading()+13 + (h - heading()-45 - DESK_GROW_SIZE) * v->scroll / limit(v), 16, 16, C_WHITE);
		gfx_grow_box(s);
		if (v->bar) {
			gfx_hline(s, 0, w - 16, bottom(v), C_BLACK);
			const char *path = v->volume ? everything : v->path;
			while (*path && finder_width(path) > w - scaled(24) - 28)
				path++;
			finder_label(s, 7, h - 6 - extra()/4, "<", C_BLACK);
			finder_label(s, scaled(24), h - 6 - extra()/4, path, C_BLACK);
		}
		gfx_set_clip(s, rect_isect(dirty, rect_make(0, heading(), w - 16, bottom(v) - heading())));
	}
	/* Skip off-screen rows without walking the directory. Free-position
	 * icons still need their original order for overlapping cells. */
	int first = 0, end = v->count;
	if (v != views && v->mode != F_ICONS && !rect_empty(s->clip)) {
		int c = columns(v), h = rowheight(v);
		first = (v->scroll + (s->clip.y0 - heading()) / h) * c;
		int past = (v->scroll + (s->clip.y1 - 1 - heading()) / h + 1) * c;
		if (end > past) end = past;
	}
	for (int n = first; n < end; n++) {
		Item *i = v->items + n;
		Rect r = cell(v, n);
		if (rect_empty(rect_isect(r, s->clip)))
			continue;
		int highlighted = i->selected || v->hover == n+1;
		int fg = highlighted ? C_WHITE : C_BLACK, bg = highlighted ? C_BLACK : colors[i->label];
		if (gfx_screen_bits == 1 && !highlighted) bg = C_WHITE;
		char label[256];
		const char *shown = display_name(i, label);
		int y = r.y0 + 3;
		if (v != views && v->mode >= F_NAME) {
			gfx_fill(s, r, bg);
			if (highlighted) gfx_fill(s, rect_make(0, r.y0, 24, r.y1-r.y0), C_WHITE);
			icon(s, i, 5, y - 1 + extra()/2, 1, highlighted);
			y += 11 + scaled(10) - 10;
			/* Keep names readable. Drop trailing columns as space runs out. */
			int date = w >= scaled(420), type = w >= scaled(330), size = w >= scaled(260);
			int x = w - 16 - scaled(85 * date + 89 * type + 60 * size);
			field_text(s, 26, y, x - 34, shown, fg);
			if (size) {
				snprintf(text, sizeof text, "%ld K", (long)((i->st.st_size + i->mac.size + 1023) / 1024));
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
			icon(s, i, x - (small ? 8 : 16), y, small, highlighted);
			finder_fit(name, shown, r.x1 - r.x0 - 9);
			int len = finder_width(name);
			y += small ? 18 : 34;
			gfx_fill(s, rect_make(x - len / 2 - 3, y, len + 6, 16 + extra()), bg);
			finder_label(s, x - len / 2, y + 12 + scaled(10) - 10, name, fg);
		}
		if (v->hover == n+1) {
			gfx_frame(s, rect_inset(r, 1), C_BLACK);
			gfx_frame(s, rect_inset(r, 2), C_WHITE);
			gfx_frame(s, rect_inset(r, 3), C_BLACK);
		}
	}
	gfx_set_clip(s, all);
	if (v->dialog) {
		Rect r = v->open_with ? open_panel(s) : panel(s);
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
				gfx_button(s, rect_make(x + 15 + 110 * k, y + 30, 100, 22), modes[k], on ? BUTTON_DOWN : 0);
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
		if (dialog_edits(v->dialog))
			draw_input(v);
		if (v->dialog == F_INFO && v->box_info) {
			gfx_button(s, rect_make(x + 15, y + 90, 114, 22), "MacBox...", 0);
		}
		if (v->dialog != F_INFO) {
			gfx_button(s, rect_make(x + 168, y + 90, 74, 22), "Cancel", 0);
		}
		if (v->open_with) draw_open_with(v, s, r);
		else gfx_button(s, rect_make(x + 264, y + 90, 74, 22),
		                boot_dialog(v->dialog) ? "Boot" : v->dialog == F_EMPTY ? "Empty" : "OK", BUTTON_DEFAULT);
	}
	desk_damage(v->win, dirty);
}
static void draw(View *v)
{
	draw_region(v, rect_make(0, 0, v->win->s.w, v->win->s.h));
}
/* Only process metadata while idle. Never move an item during a drag or
 * dialog. Bound cold resource reads and damage just the changed cells. */
static int catalog_idle(void)
{
	int delay = mac_progress() ? 100 : 0;
	/* Catalog completion doesn't change the mtime of an alias's parent.
	 * Retry only the views and pins that needed a pending volume. */
	if (!delay) {
		if (pins_waiting) refresh_pins();
		for (View *v = views; v < views + WINDOWS; v++)
			if (v->win && v->links_waiting) v->mounts_dirty = 1;
	}
	for (View *v = views + 1; v < views + WINDOWS; v++) {
		if (!v->win || !v->catalog_dev) continue;
		if (v->dialog || v->drag >= 0 || v->thumb) {
			if (v->waiting || v->next_icon < v->count) delay = 100;
			continue;
		}
		if (v->waiting) {
			if (mac_pending(v->catalog_dev)) continue;
			catalog_info(v);
			sort_items(v);
			v->last = -1;
			draw(v);
			return 10;
		}
		if (v->next_icon >= v->count) continue;
		Rect changed = {0};
		for (int n = 0; n < 4 && v->next_icon < v->count; n++) {
			int k = v->next_icon++;
			Item *i = v->items + k;
			char path[FIND_PATH];
			if (i->st.st_dev != v->catalog_dev || i->mac.icon || path_of(v, i, path)) continue;
			mac_info(path, &i->st, &i->mac);
			if (i->mac.icon) changed = rect_union(changed, cell(v, k));
		}
		if (!rect_empty(changed)) draw_region(v, changed);
		return 10;
	}
	return delay;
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
	free_open_with(v);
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
	const char *title = hd ? everything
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
				     DESK_WF_FINDER | DESK_WF_ZOOM | DESK_WF_GROW);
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
	if (!S_ISREG(i->st.st_mode) && !(S_ISLNK(i->st.st_mode) && resolve_app(path, &i->mac, NULL)))
		return 0;
	if (below(path, PROFILES))
		return 1;
	const char *ext = strrchr(path, '.');
	if (ext && !strcasecmp(ext, ".macapp"))
		return 1;
	if (memcmp(i->mac.type, "APPL", 4))
		return 0;
	if (!below(path, MAC_VOLUME)) return 1;
	if (!memcmp(i->mac.creator, "8BIM", 4))
		strcpy(path, PROFILES "/Photoshop");
	else if (!memcmp(i->mac.creator, "ttxt", 4))
		strcpy(path, PROFILES "/SimpleText");
	return 1;
}

static void info(View *v, Item *i)
{
	char stamp[64], path[FIND_PATH];
	if (S_ISREG(i->st.st_mode) && (v->waiting || mac_pending(i->st.st_dev))) {
		message(v, "Reading the disk catalog. Try again shortly.");
		return;
	}
	/* Get Info may precede the idle pass that loads this item's resources. */
	if (v->catalog_dev && i->st.st_dev == v->catalog_dev && S_ISREG(i->st.st_mode) &&
	    !i->mac.resources && !i->mac.icon && !path_of(v, i, path))
		mac_info(path, &i->st, &i->mac);
	free_open_with(v);
	v->box_info = box_path(v, i, path);
	if (!v->box_info && !path_of(v, i, path)) prepare_open_with(v, path, i);
	strftime(stamp, sizeof stamp, "%d %b %Y, %H:%M", localtime(&i->st.st_mtime));
	v->dialog = F_INFO;
	if (i->badge && S_ISBLK(i->st.st_mode)) {
		snprintf(v->prompt, sizeof v->prompt, "%s\n%s, unmounted\n%.126s", i->name, kind(i), i->shortcut);
		return;
	}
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
static void import_with(View *v, const char *action, const char *path, const char *handler)
{
	pid_t child = fork();
	if (child < 0)
		failure(v);
	if (!child) {
		close(conn.fd);
		signal(SIGCHLD, SIG_DFL);
		execlp("desk-import", "desk-import", action, path, handler, (char *)NULL);
		_exit(127);
	}
}

static void import_item(View *v, const char *action, const char *path)
{
	import_with(v, action, path, NULL);
}

/* 0 keeps Finder's built-in fallback, 1 handled, 2 explicit text viewer. */
static int open_document(View *v, const Item *i, const char *p)
{
	FindType type;
	if (!document_type(p, i, &type)) return 0;
	char id[264];
	if (find_handler_read(home, &type, id)) {
		message(v, "Open with settings could not be read.\nChoose an application in Get Info.");
		return 1;
	}
	if (!strcmp(id, "viewer")) return 2;
	if (!*id && type.kind == FIND_MOVIE) {
		if (catalog_handlers(NULL, "", id)) { failure(v); return 1; }
		if (!*id) {
			message(v, "No QuickTime player in Applications.\nAdd MoviePlayer or QuickTime Player,\nor choose Open with in Get Info.");
			return 1;
		}
	}
	if (!*id && simple_text(&type, p)) strcpy(id, "profile/SimpleText");
	if (!*id) return 0;
	char target[FIND_PATH];
	MacInfo m = {0};
	int ok = handler_path(id, target, &m);
	free(m.icon);
	if (!ok) {
		message(v, "The selected application is unavailable.\nReconnect its disk or change Open with\nin Get Info.");
		return 1;
	}
	if (below(target, PROFILES) && below(p, share)) {
		struct desk_open req = {.h = {DESK_OPEN, sizeof req, 0}};
		if (strlen(p) >= sizeof req.path) {
			message(v, "This document path is too long.");
			return 1;
		}
		strcpy(req.app, base(target));
		strcpy(req.path, p);
		if (send(conn.fd, &req, sizeof req, MSG_NOSIGNAL) < 0) failure(v);
	} else import_with(v, "document", p, target);
	return 1;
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
		if (i->badge == B_NETWORK) { network_show(F_NETWORK); return; }
		if (location(p, 0, i->badge == B_COMPUTER))
			failure(v);
		return;
	}
	if (mac_pending(st.st_dev) || v->waiting) {
		message(v, "Reading the disk catalog. Try again shortly.");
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
		i->app = resolve_app(p, &i->mac, NULL);
	}
	/* ExtFS can finish writing sidecars after the data file appears. */
	if (!mac_volume(st.st_dev) && !below(p, PROFILES) && !S_ISLNK(i->st.st_mode)) {
		free(i->mac.icon);
		i->mac = (MacInfo){0};
		mac_info(p, &st, &i->mac);
		i->app = application(p, &i->mac);
	}
	const char *ext = strrchr(p, '.');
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
	const char *app = below(p, PROFILES) ? base(p) : NULL;
	if (!app && (!memcmp(i->mac.type, "APPL", 4) || !memcmp(i->mac.type, "adrp", 4) ||
	             (ext && !strcasecmp(ext, ".sea")))) {
		/* Only the built-in Classic Mac HD mirrors our prepared profiles.
		 * External disks may carry a different version with its own data. */
		if (below(p, MAC_VOLUME) && !memcmp(i->mac.creator, "8BIM", 4)) app = "Photoshop";
		else if (below(p, MAC_VOLUME) && !memcmp(i->mac.creator, "ttxt", 4)) app = "SimpleText";
		if (!app) {
			if (mac_volume(st.st_dev) && !memcmp(i->mac.type, "APPL", 4) && find_app_alias(APPS, p))
				fprintf(stderr, "Finder: could not add application alias: %s\n", strerror(errno));
			import_item(v, "app", p);
			return;
		}
		char profile[FIND_PATH];
		if (find_join(profile, PROFILES, app) || access(profile, R_OK)) {
			message(v, "The Mac application profile is not installed.");
			return;
		}
	}
	if (!app) {
		int result = open_document(v, i, p);
		if (result == 1) return;
		if (!result && ((!st.st_size && (i->mac.size || below(p, share))) || st.st_size > 1024*1024)) {
			info(v, i);
			return;
		}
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
	                  !is_bin(v->path) && !below(v->path, trash);
	if ((cmd == F_PASTE || cmd == F_OPEN) && !strcmp(dir, APPS) && !is_bin(v->path) &&
	    strcmp(v->path, APPS) && S_ISREG(i->st.st_mode) && application(p, &i->mac))
		return find_app_alias(APPS, p);
	if (desktop_app) cmd = F_ALIAS;
	if ((i->shortcut && !desktop_app) || reserved(p) || is_bin(p)) {
		errno = EPERM;
		return -1;
	}
	if (cmd == F_PUTBACK) {
		if (!is_bin(v->path)) { errno = EINVAL; return -1; }
		return find_restore(p, v->path);
	}

	if (is_bin(v->path) && cmd == F_OPEN) {
		if (find_join(to, dir, i->name))
			return -1;
		return find_recover(p, v->path, to);
	}
	if (is_bin(v->path) || below(v->path, trash)) {
		errno = EPERM;
		return -1;
	}
	if (cmd == F_TRASH) {
		if (mac_volume(i->st.st_dev)) { errno = EROFS; return -1; }
		if (trash_for(p, to)) return -1;
		return find_trash(p, to);
	}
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
	int result = find_transfer(p, to, cmd == F_PASTE);
	if (!result && created && !*created) strcpy(created, i->name);
	return result;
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
				if (errno == EROFS) message(v, "This volume is read-only. Copy the item to a writable folder.");
				else failure(v);
				break;
			}
			if (cmd == F_RENAME)
				break;
		}
	refresh();
	if (!*created) return;
	/* Place the first dropped item under the pointer. Other selected items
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
	if (boot_dialog(cmd)) {
		import_item(v, cmd == F_BOOT_SPACE ? "boot-space" : "boot", v->input);
		return;
	}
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
		if (find_empty(is_bin(v->path) ? v->path : trash))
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
static const char *destinations[] = {everything, "Applications",   "Home",	    "Desktop",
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
static void draw_command(int initial)
{
	View *v = &command;
	Surface *s = &v->win->s;
	Rect all = rect_make(0, 0, s->w, s->h);
	Rect dirty = initial ? all : rect_make(0,0,s->w,65);
	gfx_fill(s, dirty, C_WHITE);
	box(s, 12, 12, 376, 25, C_WHITE);
	const char *p = gfx_text_tail(v->input, 360, 0);
	int end = gfx_text(s, 18, 29, p, C_BLACK, 0);
	gfx_vline(s, end + 1, 16, 33, C_BLACK);
	int search = v->dialog == F_SEARCH;
	char name[256];
	fit(name,
	    *v->prompt ? v->prompt
	    : search   ? (match < 0 ? "No match" : candidate(match))
		       : "Enter a folder path, such as / or ~/Documents",
	    365);
	gfx_text(s, 15, 57, name, C_BLACK, 1);
	if (initial) {
		gfx_text(s, 15, 87, search ? "Up / Down to browse matches" : "Relative paths start in this folder",
			 C_GRAY5, 0);
		gfx_button(s, rect_make(252, 69, 67, 24), "Cancel", 0);
		gfx_button(s, rect_make(326, 69, 62, 24), search ? "Open" : "Go", BUTTON_DEFAULT);
	}
	desk_damage(v->win, dirty);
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
	draw_command(1);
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
	draw_command(0);
}

#include "finder_network.h"
#include "finder_sharing.h"
static void pin_selection(View *v);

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
	if ((cmd == F_NEW || cmd == F_PASTE) && (is_bin(v->path) || below(v->path, trash))) {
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
			   : is_bin(v->path) && strcmp(v->path, trash)
			       ? "Empty Trash on this volume?\nYou cannot undo this action."
			       : "Empty local Trash?\nYou cannot undo this action.");
		strcpy(v->input, cmd == F_NEW ? "untitled folder" : cmd == F_RENAME ? i->name : "");
		v->replace = 1;
		break;
	case F_BOOT:
	case F_BOOT_SPACE:
		if (!i || path_of(v, i, v->input)) break;
		v->dialog = cmd;
		snprintf(v->prompt, sizeof v->prompt,
		         "Boot in %s?\n%s\nThe original stays unchanged. Changes to\nthe startup disk are lost on shutdown.",
		         cmd == F_BOOT_SPACE ? "a new Space" : "a MacBox window", i->name);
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
			message(v, "Select a Mac application.");
		break;
	case F_INFO:
		if (i)
			info(v, i);
		else {
			struct stat st;
			if (stat(v->path, &st)) {
				failure(v);
				break;
			}
			char stamp[64];
			strftime(stamp, sizeof stamp, "%d %b %Y, %H:%M", localtime(&st.st_mtime));
			v->box_info = 0;
			v->dialog = F_INFO;
			snprintf(v->prompt, sizeof v->prompt,
				 "%.126s\nFolder, %d visible items\nMode %04o    Owner %u\nModified %s",
				 v->path, v->count, st.st_mode & 07777, (unsigned)st.st_uid, stamp);
		}
		break;
	case F_SHARING:
		sharing_show(v);
		break;
	case F_PIN:
		pin_selection(v);
		break;
	case F_COPY:
	case F_CUT:
		remember_files(v, &file_clip, cmd == F_CUT);
		break;
	case F_DUP:
	case F_ALIAS:
	case F_PUTBACK:
	case F_TRASH:
		apply(v, cmd, cmd == F_TRASH ? trash : v->path);
		break;
	case F_PASTE_INTO:
	case F_PASTE:
		if (!file_clip.count) {
			message(v, "Cut or copy a file or folder first.");
			break;
		}
		if (cmd == F_PASTE_INTO && (!i || !S_ISDIR(i->st.st_mode) || path_of(v, i, p))) break;
		if (transfer_files(&file_clip, cmd == F_PASTE_INTO ? p : v->path)) {
			if (errno == EXDEV) message(v, "Use Copy and Paste between different volumes.");
			else failure(v);
		}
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
static void key(View *v, struct desk_event e, Rect *dirty)
{
	if (v->dialog) {
		if (e.code == KEY_ESC)
			v->dialog = 0;
		else if (e.code == KEY_ENTER)
			confirm_dialog(v);
		else if (dialog_edits(v->dialog) &&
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
			/* The opaque field covers the previous text and caret. */
			desk_damage(v->win, draw_input(v));
			*dirty = (Rect){0};
		} else *dirty = (Rect){0};
		return;
	}
	if (size_key(e)) { *dirty = (Rect){0}; return; }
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
		    [KEY_O] = F_OPEN,	 [KEY_I] = F_INFO, [KEY_D] = F_DUP,	      [KEY_L] = F_ALIAS, [KEY_DELETE] = F_TRASH,
		    [KEY_Y] = F_PUTBACK, [KEY_F] = F_FIND, [KEY_BACKSPACE] = F_TRASH, [KEY_C] = F_COPY,
		    [KEY_X] = F_CUT, [KEY_V] = F_PASTE,	 [KEY_A] = F_ALL,  [KEY_UP] = F_PARENT,	      [KEY_DOWN] = F_OPEN,
		    [KEY_R] = F_REFRESH};
		if (e.code == KEY_W)
			close_view(v);
		else if (e.code <= KEY_MAX && cmds[e.code] && e.value == 1)
			action(v, cmds[e.code]);
		else *dirty = (Rect){0};
		return;
	}
	if (e.code == KEY_ENTER)
		action(v, F_RENAME);
	else if (e.code == KEY_PAGEUP || e.code == KEY_PAGEDOWN) {
		if (v == views) { *dirty = (Rect){0}; return; }
		int pos = v->scroll + (e.code == KEY_PAGEUP ? -page(v) : page(v));
		if (pos < 0) pos = 0;
		if (pos > limit(v)) pos = limit(v);
		if (pos == v->scroll) *dirty = (Rect){0};
		v->scroll = pos;
	} else if (e.code == KEY_ESC) {
		*dirty = (Rect){0};
		for (int n = 0; n < v->count; n++)
			if (v->items[n].selected) {
				*dirty = rect_union(*dirty, cell(v,n));
				v->items[n].selected = 0;
			}
	} else if (e.code == KEY_UP || e.code == KEY_DOWN || e.code == KEY_LEFT || e.code == KEY_RIGHT) {
		Item *i = selected(v);
		int c = v == views ? 1 : columns(v);
		int n = i ? (int)(i - v->items) + (e.code == KEY_UP	? -c
						   : e.code == KEY_DOWN ? c
						   : e.code == KEY_LEFT ? -1
									: 1)
			  : 0;
		*dirty = (Rect){0};
		if (n < 0 || n >= v->count) return;
		int old = v->scroll;
		if (v != views) {
			if (n / c < v->scroll) v->scroll = n / c;
			else if (n / c >= v->scroll + page(v)) v->scroll = n / c - page(v) + 1;
		}
		for (int j = 0; j < v->count; j++) {
			if (v->items[j].selected != (j == n)) {
				v->items[j].selected = j == n;
				*dirty = rect_union(*dirty, cell(v, j));
			}
		}
		if (old != v->scroll) *dirty = (Rect){0, heading()-3, v->win->s.w, v->win->s.h};
	} else *dirty = (Rect){0};
}
#include "finder_dock.h"
/* Only Finder knows whether the pointer is over a folder. The compositor
 * supplies dwell events so that slow guests do not flood the socket. */
static View *sprung;

static void spring_mark(View *to, int index)
{
	for (View *a = views; a < views + WINDOWS; a++) {
		int mark = a == to ? index+1 : 0;
		if (!a->win || a->hover == mark) continue;
		int old = a->hover - 1;
		a->hover = mark;
		if (old >= 0 && old < a->count) draw_region(a, cell(a, old));
		if (mark) draw_region(a, cell(a, index));
	}
}

static void spring_move(View *from, struct desk_event e)
{
	if (from->drag < 0 || from->dialog) return;
	sprung = NULL;
	View *to = lookup(e.value);
	int dock_bin = e.value == DESK_DROP_TRASH;
	int n = -1, hd = 0;
	char path[FIND_PATH];
	if (e.code == DESK_DRAG_LEAVE) {
		spring_mark(NULL, -1);
		return;
	}
	if (dock_bin) {
		/* The server animates the Dock tile. Finder owns both Trash paths. */
		strcpy(path, trash);
	} else {
		if (!to || to->dialog || (to != views && (e.x >= to->win->s.w-16 || e.y >= bottom(to)))) {
			spring_mark(NULL, -1);
			return;
		}
		if (e.code == DESK_DRAG_RAISE && to != views) request(to, DESK_SELECT);
		n = hit(to, e.x, e.y);
		if (n < 0 || !S_ISDIR(to->items[n].st.st_mode) || (from == to && to->items[n].selected) ||
		    to->items[n].badge == B_NETWORK || path_of(to, to->items+n, path)) {
			spring_mark(NULL, -1);
			return;
		}
		hd = to->items[n].badge == B_COMPUTER;
	}
	if (!strcmp(path, from->path) || (is_bin(path) && is_bin(from->path))) {
		spring_mark(NULL, -1);
		return;
	}
	if (e.code != DESK_DRAG_OPEN) {
		spring_mark(to, e.code == DESK_DRAG_BLINK ? -1 : n);
		return;
	}
	spring_mark(NULL, -1);
	int existing[WINDOWS];
	for (int k = 0; k < WINDOWS; k++) existing[k] = !!views[k].win;
	if (!locate_view(path, 0, hd, &sprung) && !existing[sprung-views])
		sprung->temporary = 1;
}

static void spring_finish(View *destination)
{
	spring_mark(NULL, -1);
	for (View *a = views+1; a < views+WINDOWS; a++) {
		if (!a->temporary) continue;
		a->temporary = 0;
		if (a != destination) close_view(a);
	}
	sprung = NULL;
}

/* Describe what dragging from this press would carry, so the desktop can
 * draw System 7 outlines of the icons and names. Empty when nothing is. */
static void drag_image(View *v, int pressed)
{
	struct desk_drag_image m = {.h = {DESK_DRAG_IMAGE, sizeof m, v->win->id}};
	int selected = 0;
	for (int k = 0; pressed >= 0 && k < v->count; k++) selected += v->items[k].selected;
	int names = selected <= DESK_DRAG_RECTS / 2;
	for (int k = 0; pressed >= 0 && k < v->count && m.count < DESK_DRAG_RECTS; k++) {
		Item *i = v->items + k;
		if (!i->selected) continue;
		Rect r = cell(v, k), parts[2];
		int np = 1;
		if (r.y1 <= heading() && v != views) continue;
		if (r.y0 >= v->win->s.h) continue;
		char label[256], name[256];
		finder_fit(name, display_name(i, label), r.x1 - r.x0 - 9);
		int len = finder_width(name);
		if (v != views && v->mode >= F_NAME) {
			parts[0] = rect_make(5, r.y0 + 2 + extra()/2, 16, 16);
			parts[1] = rect_make(24, r.y0, len + 6, r.y1 - r.y0);
		} else {
			int x = (r.x0 + r.x1) / 2, small = v != views && v->mode == F_SMALL, size = small ? 16 : 32;
			parts[0] = rect_make(x - size / 2, r.y0 + 3, size, size);
			parts[1] = rect_make(x - len / 2 - 3, r.y0 + 3 + (small ? 18 : 34), len + 6, 16 + extra());
		}
		if (names) np = 2;
		for (int p = 0; p < np && m.count < DESK_DRAG_RECTS; p++) {
			m.r[m.count][0] = parts[p].x0;
			m.r[m.count][1] = parts[p].y0;
			m.r[m.count][2] = parts[p].x1;
			m.r[m.count][3] = parts[p].y1;
			m.count++;
		}
	}
	if (selected * (names ? 2 : 1) > m.count) m.flags |= DESK_DRAGF_MORE;
	send(conn.fd, &m, sizeof m, MSG_NOSIGNAL);
}
static void mouse(View *v, struct desk_event e, Rect *dirty)
{
	int x = e.x, y = e.y;
	Surface *s = &v->win->s;
	if (e.kind == DESK_EV_MOUSE_UP) {
		*dirty = (Rect){0};
		v->thumb = 0;
		View *to = lookup(e.value);
		if (e.value == DESK_DROP_TRASH && sprung && is_bin(sprung->path)) to = sprung;
		int into_opened = to && to == sprung;
		spring_finish(to);
		if (e.value == DESK_DROP_CONTEXT) {
			v->last = v->drag = -1;
			return;
		}
		if (v->drag < 0)
			return;
		int snapshot = v->drag < v->count && mac_volume(v->items[v->drag].st.st_dev);
		if (e.value == DESK_DROP_DOCK || e.value == DESK_DROP_TRASH) {
			v->drag = -1;
			*dirty = rect_make(0, 0, s->w, s->h);
			if (e.value == DESK_DROP_DOCK) pin_selection(v);
			else action(v, F_TRASH);
			return;
		}
		v->drag = -1;
		if (!to || (to == v && abs(x - v->x) + abs(y - v->y) < 6))
			return;
		if (to->dialog || (!into_opened && to != views && (y < heading() || x >= to->win->s.w - 16)))
			return;
		*dirty = rect_make(0, 0, s->w, s->h);
		v->last = -1;
		int n = into_opened ? -1 : hit(to, x, y);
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
		if (is_bin(path))
			action(v, F_TRASH);
		else if (below(path, trash))
			message(v, "Drop items on the Trash icon.");
		else {
			struct stat dest;
			int across = selected(v) && !stat(path, &dest) && selected(v)->st.st_dev != dest.st_dev;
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
		else if (y >= s->h - 16 - DESK_GROW_SIZE)
			v->scroll++;
		else {
			int travel = s->h - heading()-45 - DESK_GROW_SIZE, max = limit(v);
			if (travel > 0 && max) {
				int thumb = heading()+13 + travel*v->scroll/max;
				if (y >= thumb && y < thumb+16) v->thumb = y-thumb+1;
				else v->scroll += y < thumb ? -page(v) : page(v);
			}
		}
		return;
	}
	if (v != views && y < heading()) return;
	int n = hit(v, x, y);
	int popup = e.code == 1 || (e.mods & DESK_MOD_CTRL);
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
		drag_image(v, -1);
		finder_context(v, e, n);
		return;
	}
	if (!popup && (e.mods & DESK_MOD_SHIFT))
		v->items[n].selected ^= 1;
	else if (!popup && v->last == n && e.time_ms - v->when < wm_click_ms(500)) {
		v->last = -1;
		int folder = S_ISDIR(v->items[n].st.st_mode);
		open_item(v, v->items + n);
		if (folder && !v->dialog) *dirty = (Rect){0};
		return;
	} else if (!v->items[n].selected)
		select_one(v, n);
	*dirty = rect_union(changed, cell(v, n));
	if (v->items[n].selected) finder_context(v, e, n);
	v->last = popup ? -1 : n;
	v->when = e.time_ms;
	v->drag = popup ? -1 : n;
	drag_image(v, popup ? -1 : n);
	v->x = x;
	v->y = y;
}
static void panel_items(void)
{
	View menu = {.mode = F_NAME};
	strcpy(menu.path, MAC_PANELS);
	scan(&menu);
	for (int k = 0; k < menu.count && k < 32; k++) {
		struct desk_apple_item m = {.h = {DESK_PANEL_ITEM, sizeof m, views->win->id}};
		if (strlen(menu.items[k].name) > 31) continue;
		strcpy(m.name, menu.items[k].name);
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
	mac_system_icons(stock_ids, stock, STOCK_COUNT);
	if (!stock[APPLICATION_ICON])
		stock[APPLICATION_ICON] = mac_stock_icon("/usr/share/desktop/application.rsrc",
		                                         stock_ids[APPLICATION_ICON]);
	if (stock[COMPUTER_ICON]) fprintf(stderr, "Finder: using System suitcase icons\n");
	load_text_size();
	if (open_folder(desktop, 1))
		return 1;
	if (!stat(MAC_VOLUME, &st) && mac_volume(st.st_dev)) {
		panel_items();
	}
	load_pins();
	refresh_pins();
	struct desk_event e;
	catalog_delay = mac_progress() ? 100 : 0;
	int idle_ms = 0;
	for (;;) {
		int timeout = catalog_delay ? catalog_delay : network.fd >= 0 ? 100 : 1500;
		int rc = desk_next_event(&conn, &e, timeout);
		if (network.fd >= 0) network_poll();
		if (rc < 0)
			break;
		if (!rc) {
			catalog_delay = catalog_idle();
			/* Short icon timers must not starve or accelerate the usual
			 * directory and mount checks during a long catalog scan. */
			if (network.fd >= 0) continue;
			idle_ms += timeout;
			if (idle_ms < 1500) continue;
			idle_ms = 0;
			reveal_installed();
			if (volumes_changed())
				for (View *v = views; v < views + WINDOWS; v++)
					if (v->win && (v == views || v->volume)) v->mounts_dirty = 1;
			if (!stat(APPS, &st) && (st.st_mtim.tv_sec != pins_time.tv_sec ||
						 st.st_mtim.tv_nsec != pins_time.tv_nsec))
				refresh_pins();
			for (View *v = views; v < views + WINDOWS; v++)
				if (v->win && !v->dialog && v->drag < 0) {
					struct stat st;
					if (v->mounts_dirty ||
					    (!stat(v->path, &st) && (st.st_mtim.tv_sec != v->modified.tv_sec ||
					     st.st_mtim.tv_nsec != v->modified.tv_nsec))) {
						scan(v);
						draw(v);
					}
				}
			continue;
		}

		/* Treat keypad Enter as Return throughout Finder, including its
		 * dialogs and panels. MacBox gets the distinct physical key. */
		if (e.kind == DESK_EV_KEY && e.code == KEY_KPENTER) e.code = KEY_ENTER;
		if (sharing.view.win && e.h.win == sharing.view.win->id) {
			sharing_event(e);
			continue;
		}
		if (network.view.win && e.h.win == network.view.win->id) {
			network_event(e);
			continue;
		}
		if (accessibility_event(e)) continue;
		int pattern = patterns_event(&e);
		if (pattern) {
			if (pattern == PATTERNS_CHANGED) draw(views);
			continue;
		}
		if (command.win && e.h.win == command.win->id) {
			command_event(e);
			continue;
		}
		View *v = lookup(e.h.win);
		if (!v)
			continue;
		if (v->open_with && e.kind != DESK_EV_CLOSE && e.kind != DESK_EV_RESIZE) {
			if (e.kind == DESK_EV_MOUSE_MOVE && !v->open_with->ui.pressed) continue;
			open_event(v, &e);
			draw(v);
			continue;
		}
		switch (e.kind) {
		case DESK_EV_RESIZE:
			surface_init(&v->win->s, v->win->s.pix, e.x, e.y, v->win->s.stride);
			v->scroll = 0;
			break;
		case DESK_EV_DOCK:
			dock_event(v, e);
			break;
		case DESK_EV_MENU:
			action(v, e.code);
			break;
		case DESK_EV_KEY: {
			if (!e.value) continue;
			Rect dirty = rect_make(0, 0, v->win->s.w, v->win->s.h);
			key(v, e, &dirty);
			if (v->win && !rect_empty(dirty)) draw_region(v, dirty);
			continue;
		}
		case DESK_EV_MOUSE_MOVE:
			if (v->thumb) {
				int travel = v->win->s.h - heading()-45 - DESK_GROW_SIZE;
				int delta = e.y - heading()-13 - (v->thumb-1);
				if (delta < 0) delta = 0;
				if (delta > travel) delta = travel;
				if (travel > 0) {
					int next = (delta*limit(v) + travel/2)/travel;
					if (v->scroll != next) {
						v->scroll = next;
						draw_region(v, (Rect){0, heading()-3, v->win->s.w, v->win->s.h});
					}
				}
			} else spring_move(v, e);
			continue;
		case DESK_EV_MOUSE_DOWN:
		case DESK_EV_MOUSE_UP: {
			Rect dirty = rect_make(0, 0, v->win->s.w, v->win->s.h);
			mouse(v, e, &dirty);
			if (v->win && !rect_empty(dirty)) draw_region(v, dirty);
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
