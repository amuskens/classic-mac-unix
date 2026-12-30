/* System 7-style spatial Finder. The desktop and each open directory
 * have independent selection, scroll position and presentation. */
#define _GNU_SOURCE
#include "finder.h"
#include "finder_types.h"
#include "appreg.h"
#include "findindex.h"
#include "controls.h"
#include "route.h"
#include "patterns.h"
#include "../../tools/terminal/vt.h"
#include "clip.h"
#include "deskc.h"
#include "prefs.h"
#include "wm.h"
#include "finder_mac.h"
#include "netshare.h"
#include "preview.h"
#include "bluebox_pref.h"
#include <ctype.h>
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
/* Finder-only dialogs, never sent on the wire. */
enum { D_CONFLICT = 1000, D_INSTALL };	/* D_INSTALL: where an installer installs */
/* The installer dialog's default (Return): 1 the Bluebox where this Mac
 * prefers it (bluebox_pref.h: a 68030 with over 24 MB), else 2 its own
 * MacBox. The default button is the rightmost. */
static int install_default = 2;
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
	int was;	/* selection when a selection rectangle started */
	int depth;	/* list view: levels below the window's folder */
	char *rel;	/* path below the window's folder for nested rows, or NULL */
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
	/* Ignore the icon positions an HFS volume's Finder stored. */
	int free_layout, new_free_layout;
	/* The widest Mac position here: narrower windows squeeze the layout. */
	int spread, mac_layout;
	char prompt[512], input[FIND_PATH];
	int last, drag, x, y, hover, temporary, thumb;
	unsigned when;
	dev_t catalog_dev;
	int waiting, next_icon, links_waiting;
	struct timespec modified;
	/* Modern Finder state (docs/finder-spec.md section 3). */
	FindHistory hist;
	int toolbar, status, sidebar, reverse, anchor;
	int marquee, mx, my;	/* selection rectangle from mx, my to x, y */
	char typed[32];
	unsigned typed_ms;
	char **opened;		/* expanded list rows, relative paths */
	int nopened;
	int col_scroll;		/* column view: first visible column */
} View;
static void free_open_with(View *v);
static View views[WINDOWS];
static int listing(View *v);
static int expandable(View *v, const Item *i);
static int opened_index(View *v, const char *rel);
static const char *row_rel(const Item *i);
static void search_open(View *from);
static int search_look_step(View *v, int code);
static void recent_add(const char *target, int app);
static void recent_update(void);
static void recent_open(View *v, int32_t value);
static void open_item(View *v, Item *i);
/* Finder Preferences (Command-comma), saved per user. The sidebar is
 * optional and starts off on 68k Macs, where width is scarce. */
static struct { int toolbar, status, sidebar, spatial, folders_first; } prefs;

static int catalog_delay, pins_waiting;
static void refresh_pins(void);
static DeskConn conn;
static char home[FIND_PATH], trash[FIND_PATH], share[FIND_PATH], desktop[FIND_PATH];
static char recents[FIND_PATH], searches[FIND_PATH];	/* ~/.recent, ~/.search */
/* Label backgrounds: the Labels panel's colours, halfway to white so
 * black names stay readable. Entry 0 is unlabelled. */
static int colors[8];
static void label_colors(void)
{
	colors[0] = palette_nearest(255, 255, 255);
	for (int n = 1; n < 8; n++) {
		uint8_t rgb[3];
		prefs_label_rgb(n, rgb);
		colors[n] = palette_nearest((rgb[0] + 255) / 2, (rgb[1] + 255) / 2, (rgb[2] + 255) / 2);
	}
}
static const char *label_text(int n) { return n ? prefs_label_name(n) : "None"; }
static const char *base(const char *p) { return strrchr(p, '/') + 1; }
static int below(const char *p, const char *dir)
{
	return !strncmp(p, dir, strlen(dir)) && p[strlen(dir)] == '/';
}
static int path_of(View *v, Item *i, char *p)
{
	if (i->rel) return find_join(p, v->path, i->rel);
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
	return below(p, PROFILES) || below(p, appreg_dir) || (ext && !strcasecmp(ext, ".macapp")) ||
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
		ok = below(target, home) || below(target, NETWORK_DIR) || below(target, PROFILES) ||
		     below(target, appreg_dir) || mac_volume(st.st_dev);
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
	if (!S_ISREG(i->st.st_mode))
		return "Unix object";
	FindType type;
	if (find_type(&type, i->name, i->mac.type) && type.kind == FIND_MOVIE)
		return "QuickTime movie";
	if (type.kind == FIND_HTML)
		return "HTML document";
	return "Document";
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
static int order, categories_first, reverse_order, dirs_first;
static int compare_items(const Item *a, const Item *b)
{
	if (order == F_SIZE && a->st.st_size + a->mac.size != b->st.st_size + b->mac.size)
		return a->st.st_size + a->mac.size > b->st.st_size + b->mac.size ? -1 : 1;
	if (order == F_DATE && a->st.st_mtime != b->st.st_mtime)
		return a->st.st_mtime > b->st.st_mtime ? -1 : 1;
	if (order == F_KIND && strcmp(kind(a), kind(b)))
		return strcmp(kind(a), kind(b));
	if (order == F_LABEL && a->label != b->label)
		return a->label - b->label;
	return find_name_cmp(a->name, b->name);
}
static int compare(const void *l, const void *r)
{
	const Item *a = l, *b = r;
	if (categories_first && (a->badge >= B_DISK) != (b->badge >= B_DISK))
		return (a->badge >= B_DISK) ? 1 : -1;
	if (dirs_first && !!S_ISDIR(a->st.st_mode) != !!S_ISDIR(b->st.st_mode))
		return S_ISDIR(a->st.st_mode) ? -1 : 1;
	int c = compare_items(a, b);
	return reverse_order ? -c : c;
}
static const char *add_prefix;	/* parent of nested list rows being added */
static int add_depth;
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
	*i = (Item){.shortcut = target, .depth = add_depth};
	snprintf(i->name, sizeof i->name, "%s", name);
	if (add_prefix) {
		char rel[FIND_PATH];
		if (find_join(rel, add_prefix, name) || !(i->rel = strdup(rel)))
			return 0;
	}
	char p[FIND_PATH];
	if (path_of(v, i, p) || lstat(p, &i->st)) {
		free(i->rel);
		return 0;
	}
	/* External HFS views fetch metadata after the names are visible. */
	if (!v->catalog_dev &&
	    (mac_volume(i->st.st_dev) || below(p, PROFILES) || below(p, appreg_dir) || below(p, share) || below(p, APPS) ||
	     below(p, home) || (v->sidecars && S_ISREG(i->st.st_mode)))) {
		mac_info(p, &i->st, &i->mac);
		if (i->mac.invisible && !v->hidden) {
			free(i->mac.icon);
			free(i->rel);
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
		free(items[k].rel);
	}
	free(items);
}
#include "finder_volumes.h"
static void sort_range(View *v, int from, int to)
{
	order = v->mode;
	categories_first = v->volume && (order == F_ICONS || order == F_SMALL);
	reverse_order = v->reverse && v != views;
	dirs_first = prefs.folders_first && v != views;
	if (v != views && to - from > 1)
		qsort(v->items + from, to - from, sizeof(Item), compare);
}
/* Nested list rows stay under their folder: sort the top level as
 * groups, keeping each group's rows (already sorted) together. */
static void sort_items(View *v)
{
	int nested = 0;
	for (int k = 0; k < v->count && !nested; k++) nested = v->items[k].depth > 0;
	if (!nested) {
		sort_range(v, 0, v->count);
		return;
	}
	int *start = malloc((v->count + 1) * sizeof *start), groups = 0;
	Item *out = malloc(v->count * sizeof(Item));
	if (!start || !out) { free(start); free(out); return; }
	for (int k = 0; k < v->count; k++)
		if (!v->items[k].depth) start[groups++] = k;
	start[groups] = v->count;
	/* Insertion sort of group heads: the top level is usually short. */
	int *ord = malloc(groups * sizeof *ord);
	if (!ord) { free(start); free(out); return; }
	sort_range(v, 0, 0);
	for (int g = 0; g < groups; g++) {
		int j = g;
		while (j && compare(v->items + start[ord[j - 1]], v->items + start[g]) > 0) {
			ord[j] = ord[j - 1];
			j--;
		}
		ord[j] = g;
	}
	int n = 0;
	for (int g = 0; g < groups; g++)
		for (int k = start[ord[g]]; k < start[ord[g] + 1]; k++) out[n++] = v->items[k];
	memcpy(v->items, out, n * sizeof(Item));
	free(ord);
	free(start);
	free(out);
}
/* List view disclosure: insert the rows of each open folder after it,
 * sorted among themselves. Depth is limited to 8 levels. */
static void expand_rows(View *v)
{
	if (!listing(v) || !v->nopened) return;
	for (int k = 0; k < v->count; k++) {
		Item *i = v->items + k;
		if (!expandable(v, i) || opened_index(v, row_rel(i)) < 0) continue;
		char rel[FIND_PATH], path[FIND_PATH];
		snprintf(rel, sizeof rel, "%s", row_rel(i));
		if (find_join(path, v->path, rel)) continue;
		DIR *d = opendir(path);
		if (!d) continue;
		int before = v->count, depth = i->depth + 1;
		add_prefix = rel;
		add_depth = depth;
		struct dirent *e;
		while ((e = readdir(d))) {
			const char *name = e->d_name;
			if ((!v->hidden && *name == '.') || !find_name_ok(name) || !strcmp(name, ".Trash")) continue;
			if (add(v, name, NULL)) break;
		}
		add_prefix = NULL;
		add_depth = 0;
		closedir(d);
		int added = v->count - before;
		if (added <= 0) continue;
		sort_range(v, before, v->count);
		/* Rotate the new rows to just after their folder. */
		Item *tmp = malloc(added * sizeof(Item));
		if (!tmp) { v->count = before; continue; }
		memcpy(tmp, v->items + before, added * sizeof(Item));
		memmove(v->items + k + 1 + added, v->items + k + 1, (before - k - 1) * sizeof(Item));
		memcpy(v->items + k + 1, tmp, added * sizeof(Item));
		free(tmp);
	}
}
/* Show icons where the Mac Finder left them, unless View Options turn
 * this off or the icon was moved here. The stored point is the top left
 * of the 32-pixel icon in the window's contents; 0,0 means unplaced. */
static int text_size;
static int heading(View *v);
static int scaled(int n);
static int left(View *v);
static int extra(void);
static int mac_place(View *v, Item *i)
{
	int h, y;
	if (v->free_layout || i->placed == text_size || i->st.st_dev != v->catalog_dev ||
	    !mac_location(i->st.st_ino, &h, &y))
		return 0;
	if (h < 0) h = 0;
	if (y < 0) y = 0;
	if (h > 4000) h = 4000;
	if (y > 4000) y = 4000;
	/* The Mac grid is 64 by 52 pixels for Geneva 9 names; ours is 100
	 * by 66. Spread the arrangement so that names keep clear. */
	i->placed = text_size;
	i->x = scaled(h * 3 / 2);
	i->y = heading(v) + scaled(y * 5 / 4);
	return 1;
}
static int icon_cell_h(void);
static int icon_grow(int small);
/* Put icons without a Mac position in the first free grid cells, as the
 * Mac Finder does, so that they never cover placed ones. */
static void mac_fill(View *v)
{
	int cw = scaled(96), ch = icon_cell_h(), pitch = scaled(100), rh = 66 + extra() + icon_grow(0);
	int cols = (v->win->s.w - 16 - left(v)) / pitch;
	if (cols * pitch <= v->spread) cols = v->spread / pitch + 1;
	if (cols < 1) cols = 1;
	int slot = 0;
	for (int k = 0; k < v->count; k++) {
		Item *i = v->items + k;
		if (i->placed == text_size) continue;
		for (;; slot++) {
			Rect r = rect_make(slot % cols * pitch, heading(v) + slot / cols * rh, cw, ch);
			int clear = 1;
			for (int j = 0; j < v->count && clear; j++) {
				Item *o = v->items + j;
				if (o->placed == text_size && !rect_empty(rect_isect(r, rect_make(o->x, o->y, cw, ch))))
					clear = 0;
			}
			if (clear) break;
		}
		i->placed = text_size;
		i->x = slot % cols * pitch;
		i->y = heading(v) + slot / cols * rh;
		slot++;
	}
}
/* The window width that shows every stored position of an HFS folder. */
static int mac_width(const char *path)
{
	struct stat st;
	if (strncmp(path, "/Volumes/", 9) || stat(path, &st) || !mac_volume(st.st_dev) || mac_pending(st.st_dev))
		return 0;
	DIR *d = opendir(path);
	if (!d) return 0;
	int far = -1, h, y;
	struct dirent *e;
	while ((e = readdir(d))) {
		struct stat it;
		if (*e->d_name == '.' || fstatat(dirfd(d), e->d_name, &it, AT_SYMLINK_NOFOLLOW) || it.st_dev != st.st_dev)
			continue;
		if (mac_location(it.st_ino, &h, &y) && h > far) far = h > 4000 ? 4000 : h;
	}
	closedir(d);
	return far < 0 ? 0 : scaled(far * 3 / 2) + scaled(96) + 16 + 8;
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
	int n = 0, located = 0;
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
		located |= mac_place(v, i);
		if (n != k) v->items[n] = *i;
		n++;
	}
	v->count = n;
	/* Positions survive a rescan; so does the room they need. */
	if (located) v->mac_layout = 1;
	v->spread = 0;
	if (!v->mac_layout || v->free_layout) return;
	for (int k = 0; k < v->count; k++)
		if (v->items[k].placed == text_size && v->items[k].x > v->spread) v->spread = v->items[k].x;
	if (v->win) mac_fill(v);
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
		if (!strncmp(v->path, "/Volumes/SCSI/", 14) || !strcmp(v->path, MAC_VOLUME) || below(v->path, MAC_VOLUME)) {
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
		/* Native applications (appreg.h) beside the MacBox profiles. */
		char apps[APPREG_MAX][APPREG_NAME];
		int napps = appreg_list(apps, APPREG_MAX, 0);
		for (int k = 0; k < napps; k++) {
			char path[FIND_PATH];
			if (!find_join(path, appreg_dir, apps[k])) volume_item(v, apps[k], path, B_NONE);
		}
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
	sort_items(v);
	expand_rows(v);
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
	if (v->catalog_dev) sort_items(v);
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

static int monochrome(const struct MacIcon *ic)
{
	for (int k = 0; k < 1024; k++)
		if (ic->image[k] != 0 && ic->image[k] != 255) return 0;
	return 1;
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
static void icon_at(Surface *s, Item *i, int x, int y, int small, int highlighted)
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
/* Icon views grow their icons with the Accessibility text size: 150%
 * and 200% repeat source pixels, so the scaling costs no arithmetic
 * beyond one division per row and column. */
static int icon_px(int small) { return scaled(small ? 16 : 32); }
static int icon_grow(int small) { return icon_px(small) - (small ? 16 : 32); }
static void icon(Surface *s, Item *i, int x, int y, int small, int highlighted)
{
	int w = small ? 16 : 32, size = icon_px(small);
	if (size == w) {
		icon_at(s, i, x, y, small, highlighted);
		return;
	}
	uint8_t pixels[32*32];
	Surface tile;
	memset(pixels, 254, w*w);
	surface_init(&tile, pixels, w, w, w);
	icon_at(&tile, i, 0, 0, small, highlighted);
	Rect r = rect_isect(s->clip, rect_make(x, y, size, size));
	for (int py = r.y0; py < r.y1; py++) {
		const uint8_t *row = pixels + (py - y) * w / size * w;
		uint8_t *out = s->pix + py * s->stride;
		for (int px = r.x0; px < r.x1; px++) {
			uint8_t c = row[(px - x) * w / size];
			if (c != 254) out[px] = c;
		}
	}
}
/* Icon cells: the icon 3 pixels below the top, its name 2 below that. */
static int icon_cell_h(void) { return 60 + extra() + icon_grow(0); }
static int label_dy(int small) { return icon_px(small) + 2; }
/* Window furniture, top to bottom: toolbar, System 7 information line,
 * list column titles, contents, path bar, status bar. The optional
 * sidebar sits left of everything below the toolbar. */
static int listing(View *v) { return v != views && v->mode >= F_NAME && v->mode <= F_LABEL; }
static int toolbar_h(View *v) { return v && v != views && v->toolbar ? 28 : 0; }
static int info_bottom(View *v) { return toolbar_h(v) + 26 + extra(); }
static int colhead_h(View *v) { return listing(v) ? 16 + extra() / 2 : 0; }
static int heading(View *v) { return info_bottom(v) + colhead_h(v); }
static int status_h(View *v) { return v != views && v->status ? 18 + extra() / 2 : 0; }
#define SIDEBAR_W 118
static int left(View *v) { return v != views && v->sidebar && v->win && v->win->s.w >= 300 ? scaled(SIDEBAR_W) : 0; }
static int columns(View *v)
{
	int n = (v->win->s.w - 16 - left(v)) / scaled(100);
	return listing(v) || !n ? 1 : n;
}
static int rowheight(View *v)
{
	if (v->mode == F_ICONS) return 66 + extra() + icon_grow(0);
	return (v->mode == F_SMALL ? 46 + icon_grow(1) : 20) + extra();
}
static int bottom(View *v) { return v->win->s.h - status_h(v) - (v->bar ? 20 + extra() : 0); }
static int page(View *v)
{
	int n = (bottom(v) - heading(v)) / rowheight(v);
	return n > 0 ? n : 1;
}
static int limit(View *v)
{
	int c = columns(v), m = (v->count + c - 1) / c - page(v);
	/* Placed icons can sit below the last grid row. */
	if (v != views && v->mode == F_ICONS) {
		int h = rowheight(v), end = 0;
		for (int k = 0; k < v->count; k++)
			if (v->items[k].placed == text_size && v->items[k].y + icon_cell_h() > end)
				end = v->items[k].y + icon_cell_h();
		int rows = (end - bottom(v) + h - 1) / h;
		if (rows > m) m = rows;
	}
	return m > 0 ? m : 0;
}
static Rect cell(View *v, int n)
{
	Surface *s = &v->win->s;
	Item *i = v->items + n;
	int cw = scaled(96), ch = icon_cell_h();
	if (i->placed == text_size && v->mode == F_ICONS) {
		int x = i->x, room = s->w - 16 - left(v) - cw;
		/* A window narrower than the Mac's squeezes the arrangement. */
		if (v != views && v->spread > room) x = room > 0 ? x * room / v->spread : 0;
		return rect_make(left(v) + x, i->y - (v == views ? 0 : v->scroll * rowheight(v)), cw, ch);
	}
	if (v == views) {
		if (v->items[n].shortcut == trash)
			return rect_make(s->w - cw - 2, s->h - ch - 8, cw, ch);
		/* Trash occupies the bottom corner, outside the regular grid. */
		if (n > v->trash_index) n--;
		int rows = (s->h - ch - 10) / (ch + 4);
		if (rows < 1) rows = 1;
		return rect_make(s->w - (cw + 2) * (1 + n / rows), 10 + (ch + 4) * (n % rows), cw, ch);
	}
	int c = columns(v), w = (s->w - 16 - left(v)) / c, h = rowheight(v);
	return rect_make(left(v) + n % c * w, heading(v) + (n / c - v->scroll) * h, w, h);
}
static int item_parts(View *v, int n, Rect parts[2]);
static int hit(View *v, int x, int y)
{
	if (v != views && (y < heading(v) || y >= bottom(v) || x < left(v)))
		return -1;
	/* Small icons and lists have fixed cells, even with a custom text size. */
	if (v != views && v->mode != F_ICONS) {
		int c = columns(v), width = (v->win->s.w - 16 - left(v)) / c;
		x -= left(v);
		if (x < 0 || x >= c * width) return -1;
		int n = (v->scroll + (y - heading(v)) / rowheight(v)) * c + x / width;
		return n >= 0 && n < v->count ? n : -1;
	}
	/* Icons: only the picture and the name count, as in System 7. A
	 * click elsewhere in the grid clears or starts a selection rectangle. */
	for (int k = v->count - 1; k >= 0; k--) {
		Rect parts[2];
		int np = item_parts(v, k, parts);
		for (int p = 0; p < np; p++)
			if (rect_contains(parts[p], x, y)) return k;
	}
	return -1;
}
/* List columns: name, then size, kind and date as the width allows. */
typedef struct { int name, size, kind, date, end; } Cols;
static Cols list_cols(View *v)
{
	int w = v->win->s.w, room = w - left(v);
	int date = room >= scaled(420), type = room >= scaled(330), size = room >= scaled(260);
	Cols c = {.name = left(v) + 34, .end = w - 16};
	int x = w - 16 - scaled(85 * date + 89 * type + 60 * size);
	c.size = size ? x : -1;
	x += size ? scaled(60) : 0;
	c.kind = type ? x : -1;
	x += type ? scaled(89) : 0;
	c.date = date ? x : -1;
	return c;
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
/* What of item n can be clicked, selected by a rectangle or dragged: the
 * icon and its name label in icon views, the whole row in a list. */
static int item_parts(View *v, int n, Rect parts[2])
{
	Rect r = cell(v, n);
	if (v != views && v->mode >= F_NAME) {
		parts[0] = r;
		return 1;
	}
	char label[256], name[256];
	finder_fit(name, display_name(v->items + n, label), r.x1 - r.x0 - 9);
	int len = finder_width(name);
	int x = (r.x0 + r.x1) / 2, small = v != views && v->mode == F_SMALL, size = icon_px(small);
	parts[0] = rect_make(x - size / 2, r.y0 + 3, size, size);
	parts[1] = rect_make(x - len / 2 - 3, r.y0 + 3 + label_dy(small), len + 6, 16 + extra());
	return 2;
}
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
	return cmd != F_INFO && cmd != F_EMPTY && cmd != F_OPTIONS && cmd != D_CONFLICT && cmd != D_INSTALL &&
	       !boot_dialog(cmd);
}
static void draw_conflict(View *v, Surface *s, Rect r);
static const char *row_rel(const Item *i) { return i->rel ? i->rel : i->name; }
static int opened_index(View *v, const char *rel)
{
	for (int k = 0; k < v->nopened; k++)
		if (!strcmp(v->opened[k], rel)) return k;
	return -1;
}
static int expandable(View *v, const Item *i)
{
	return listing(v) && S_ISDIR(i->st.st_mode) && !i->shortcut && !i->badge && i->depth < 8 && !v->volume;
}
/* Integer human sizes: 999 bytes, 12 KB, 1.4 MB, 2.0 GB, with the
 * decimal separator chosen in Region. */
static void human(char *out, size_t n, unsigned long long bytes)
{
	static const char *unit[] = {"KB", "MB", "GB", "TB"};
	if (bytes < 1000) { snprintf(out, n, "%llu bytes", bytes); return; }
	int u = 0;
	unsigned long long tenths = bytes * 10 / 1024;
	while (tenths >= 10240 && u < 3) { tenths /= 1024; u++; }
	if (tenths >= 1000) snprintf(out, n, "%llu %s", tenths / 10, unit[u]);
	else snprintf(out, n, "%llu%c%llu %s", tenths / 10, prefs_decimal(), tenths % 10, unit[u]);
}
/* Region's date, and its time for Get Info. */
static void stamp_text(char *out, int size, time_t when, int with_time)
{
	struct tm tm;
	if (!localtime_r(&when, &tm)) { snprintf(out, size, "?"); return; }
	prefs_format_date(&tm, out, size);
	if (!with_time) return;
	int n = strlen(out);
	if (n + 3 < size) {
		strcpy(out + n, ", ");
		prefs_format_time(&tm, 0, out + n + 2, size - n - 2);
	}
}
static void dotted(Surface *s, Rect r)
{
	for (int x = r.x0; x < r.x1; x++) {
		int c = (x & 1) ? C_WHITE : C_BLACK;
		gfx_hline(s, x, x + 1, r.y0, c);
		gfx_hline(s, x, x + 1, r.y1 - 1, c);
	}
	for (int y = r.y0; y < r.y1; y++) {
		int c = (y & 1) ? C_WHITE : C_BLACK;
		gfx_hline(s, r.x0, r.x0 + 1, y, c);
		gfx_hline(s, r.x1 - 1, r.x1, y, c);
	}
}
static Rect marquee_rect(View *v)
{
	return (Rect){v->mx < v->x ? v->mx : v->x, v->my < v->y ? v->my : v->y,
	              (v->mx > v->x ? v->mx : v->x) + 1, (v->my > v->y ? v->my : v->y) + 1};
}
static void triangle(Surface *s, int x, int y, int down, int c)
{
	for (int k = 0; k < 4; k++) {
		if (down) gfx_hline(s, x + k, x + 7 - k, y + 2 + k, c);
		else gfx_vline(s, x + 2 + k, y + k, y + 7 - k, c);
	}
}

/* Toolbar: Back, Forward, three view buttons, Action, and a search field. */
enum { TB_NONE, TB_BACK, TB_FORWARD, TB_ICONS, TB_LIST, TB_COLUMNS, TB_ACTION, TB_SEARCH };
static Rect tb_button(View *v, int part)
{
	/* Column view is not built yet: no button for it. */
	static const int x[] = {0, 8, 31, 62, 85, -1, 116};
	if (part == TB_COLUMNS) return (Rect){0};
	if (part == TB_SEARCH) {
		int w = v->win->s.w;
		return w >= 330 ? rect_make(w - 150, 5, 140, 18) : (Rect){0};
	}
	return rect_make(x[part], 4, 22, 20);
}
static int tb_hit(View *v, int x, int y)
{
	if (y >= toolbar_h(v)) return TB_NONE;
	for (int part = TB_BACK; part <= TB_SEARCH; part++)
		if (rect_contains(tb_button(v, part), x, y)) return part;
	return TB_NONE;
}
static void draw_toolbar(View *v, Surface *s)
{
	int w = s->w, tb = toolbar_h(v);
	gfx_fill(s, rect_make(0, 0, w, tb), C_GRAY1);
	gfx_hline(s, 0, w, 0, C_WHITE);
	gfx_hline(s, 0, w, tb - 1, C_BLACK);
	int mode = v->mode == F_COLUMNS ? TB_COLUMNS : listing(v) ? TB_LIST : TB_ICONS;
	for (int part = TB_BACK; part <= TB_ACTION; part++) {
		Rect r = tb_button(v, part);
		if (rect_empty(r)) continue;
		int on = part == mode;
		gfx_bevel(s, r, on);
		int ink = (part == TB_BACK && !v->hist.nback) || (part == TB_FORWARD && !v->hist.nfwd) ? C_GRAY4 : C_BLACK;
		int cx = (r.x0 + r.x1) / 2, cy = (r.y0 + r.y1) / 2;
		switch (part) {
		case TB_BACK:
		case TB_FORWARD:
			for (int k = 0; k < 5; k++) {
				int col = part == TB_BACK ? cx - 2 + k : cx + 2 - k;
				gfx_vline(s, col, cy - k, cy + k + 1, ink);
			}
			break;
		case TB_ICONS:
			for (int k = 0; k < 4; k++) box(s, cx - 6 + (k & 1) * 7, cy - 6 + (k >> 1) * 7, 5, 5, C_WHITE);
			break;
		case TB_LIST:
			for (int k = 0; k < 4; k++) {
				gfx_hline(s, cx - 7, cx - 5, cy - 6 + 4 * k, C_BLACK);
				gfx_hline(s, cx - 3, cx + 7, cy - 6 + 4 * k, C_BLACK);
			}
			break;
		case TB_COLUMNS:
			box(s, cx - 8, cy - 6, 16, 12, C_WHITE);
			gfx_vline(s, cx - 3, cy - 6, cy + 6, C_BLACK);
			gfx_vline(s, cx + 2, cy - 6, cy + 6, C_BLACK);
			break;
		case TB_ACTION:
			gfx_circle(s, cx - 2, cy, 5, C_BLACK);
			gfx_disc(s, cx - 2, cy, 2, C_BLACK);
			for (int k = 0; k < 3; k++) gfx_hline(s, cx + 5 + k, cx + 10 - k, cy - 1 + k, C_BLACK);
			break;
		}
	}
	Rect f = tb_button(v, TB_SEARCH);
	if (!rect_empty(f)) {
		box(s, f.x0, f.y0, f.x1 - f.x0, f.y1 - f.y0, C_WHITE);
		gfx_circle(s, f.x0 + 9, f.y0 + 8, 4, C_GRAY5);
		gfx_line(s, f.x0 + 12, f.y0 + 11, f.x0 + 15, f.y0 + 14, C_GRAY5);
		gfx_text(s, f.x0 + 21, f.y0 + 13, "Search", C_GRAY4, 0);
	}
}

/* Favorites and Locations. Row 0 of each group is its title. */
static const struct { const char *name; int cmd; } side_rows[] = {
	{"Favorites", 0},  {"Applications", F_APPS}, {"Desktop", F_DESKTOP}, {"Documents", F_DOCS},
	{"Downloads", F_DOWNLOADS}, {"Home", F_HOME}, {"Mac Share", F_SHARE},
	{"Locations", 0},  {"Everything", F_HD}, {"Classic Mac HD", F_CLASSIC},
	{"Network", F_NETWORK}, {"Trash", F_EMPTY},
};
#define SIDE_ROWS (int)(sizeof side_rows / sizeof side_rows[0])
static const char *side_path(int cmd);
static int side_row_h(void) { return 16 + extra() / 2; }
static int side_hit(View *v, int x, int y)
{
	if (!left(v) || x >= left(v) || y < toolbar_h(v) + 4 || y >= bottom(v)) return -1;
	int row = (y - toolbar_h(v) - 4) / side_row_h();
	return row < SIDE_ROWS && side_rows[row].cmd ? row : -1;
}
static void draw_sidebar(View *v, Surface *s)
{
	int L = left(v), top = toolbar_h(v);
	gfx_fill(s, rect_make(0, top, L, bottom(v) - top), gfx_screen_bits == 1 ? C_WHITE : C_GRAY1);
	gfx_vline(s, L - 1, top, bottom(v), C_BLACK);
	for (int k = 0; k < SIDE_ROWS; k++) {
		int y = top + 4 + k * side_row_h();
		if (y + side_row_h() > bottom(v)) break;
		if (!side_rows[k].cmd) {
			finder_label(s, 6, y + 12, side_rows[k].name, C_GRAY5);
			continue;
		}
		const char *p = side_path(side_rows[k].cmd);
		int here = p && !strcmp(p, v->path) && !(side_rows[k].cmd == F_HD) == !v->volume;
		if (here) gfx_fill(s, rect_make(1, y, L - 3, side_row_h()), C_SELECT);
		char name[256];
		finder_fit(name, side_rows[k].name, L - 20);
		finder_label(s, 14, y + 12, name, here ? gfx_select_ink() : C_BLACK);
	}
}

/* Search results and Recents are aliases: show where each original is. */
static int results_view(View *v)
{
	return (*recents && !strcmp(v->path, recents)) || (*searches && below(v->path, searches));
}
static int link_folder(View *v, Item *i, char *out)
{
	char p[FIND_PATH], to[FIND_PATH];
	if (path_of(v, i, p)) return 0;
	ssize_t n = readlink(p, to, sizeof to - 1);
	if (n <= 0) return 0;
	to[n] = 0;
	char *slash = strrchr(to, '/');
	if (!slash) return 0;
	*slash = 0;
	snprintf(out, FIND_PATH, "%s", !*to ? "/" : !strcmp(to, home) ? "Home" : base(to));
	return 1;
}
static void draw_header(View *v, Surface *s, Rect dirty)
{
	int w = s->w, L = left(v), ib = info_bottom(v);
	char text[512];
	if (toolbar_h(v) && dirty.y0 < toolbar_h(v)) draw_toolbar(v, s);
	if (dirty.y0 < ib - 3) {
		struct statvfs fs;
		snprintf(text, sizeof text, "%d item%s", v->count, v->count == 1 ? "" : "s");
		if (v->waiting) strcpy(text, "Indexing...");
		int baseline = toolbar_h(v) + 16 + scaled(10) - 10;
		int space = scaled(100) + 10;
		field_text(s, L + 10, baseline, space - 16, text, C_BLACK);
		if (!statvfs(v->path, &fs) && fs.f_blocks) {
			snprintf(text, sizeof text, "%lluK in disk       %lluK available",
				 (unsigned long long)(fs.f_blocks - fs.f_bfree) * fs.f_frsize / 1024,
				 (unsigned long long)fs.f_bavail * fs.f_frsize / 1024);
			if (finder_width(text) > w - L - space - 8)
				snprintf(text, sizeof text, "%lluK available",
					 (unsigned long long)fs.f_bavail * fs.f_frsize / 1024);
			field_text(s, L + space, baseline, w - L - space - 8, text, C_BLACK);
		}
		gfx_hline(s, L, w, ib - 4, C_BLACK);
	}
	gfx_hline(s, L, w, ib - 2, C_GRAY4);
	if (listing(v)) {
		/* System 7 column titles: click to sort, again to reverse. */
		Cols c = list_cols(v);
		int y = ib + 11 + extra() / 2;
		static const char *titles[] = {"Name", "Size", "Kind", "Date Modified"};
		int xs[] = {c.name, c.size, c.kind, c.date};
		int sorts[] = {F_NAME, F_SIZE, v->mode == F_LABEL ? F_LABEL : F_KIND, F_DATE};
		for (int k = 0; k < 4; k++) {
			if (xs[k] < 0) continue;
			const char *t = k == 2 && v->mode == F_LABEL ? "Label" : k == 2 && results_view(v) ? "Where" : titles[k];
			int on = v->mode == sorts[k];
			int end = gfx_text(s, xs[k], y, t, on ? C_BLACK : C_GRAY5, on);
			if (on) {
				for (int j = 0; j < 3; j++)
					gfx_hline(s, end + 4 + j, end + 9 - j, y - (v->reverse ? 2 + j : 6 - j), C_BLACK);
			}
		}
		gfx_hline(s, L, w - 16, heading(v) - 1, C_GRAY4);
	}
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
		draw_header(v, s, dirty);
		if (v->scroll > limit(v))
			v->scroll = limit(v);
		if (v->scroll < 0)
			v->scroll = 0;
		/* The scroll bar (gfx.h): System 7 dims its arrows only when
		 * there is nothing to scroll, Platinum also at either end. */
		int max = limit(v), top = heading(v)-3, plat = gfx_platinum && gfx_screen_bits > 1;
		gfx_sb_track(s, rect_make(w - 16, top, 16, h - top - DESK_GROW_SIZE), max > 0, 0);
		for (int k = 0; k < 2; k++)
			gfx_sb_arrow(s, w - 16, k ? h - 16 - DESK_GROW_SIZE : top, k, 0,
			             !max || (plat && (k ? v->scroll >= max : !v->scroll)));
		if (max)
			gfx_sb_thumb(s, w - 16, heading(v)+13 + (h - heading(v)-45 - DESK_GROW_SIZE) * v->scroll / max, 16, 0);
		gfx_grow_box(s);
		if (v->bar) {
			int base = h - status_h(v);
			gfx_hline(s, 0, w - 16, bottom(v), C_BLACK);
			const char *path = v->volume ? everything : v->path;
			while (*path && finder_width(path) > w - scaled(24) - 28)
				path++;
			finder_label(s, 7, base - 6 - extra()/4, "<", C_BLACK);
			finder_label(s, scaled(24), base - 6 - extra()/4, path, C_BLACK);
		}
		if (status_h(v)) {
			int y = h - status_h(v), n = 0;
			for (int k = 0; k < v->count; k++) n += v->items[k].selected;
			struct statvfs fs;
			char free_text[32] = "";
			if (!statvfs(v->path, &fs) && fs.f_blocks)
				human(free_text, sizeof free_text, (unsigned long long)fs.f_bavail * fs.f_frsize);
			if (n) snprintf(text, sizeof text, "%d of %d selected", n, v->count);
			else snprintf(text, sizeof text, "%d item%s", v->count, v->count == 1 ? "" : "s");
			if (*free_text) snprintf(text + strlen(text), sizeof text - strlen(text), ", %s available", free_text);
			gfx_fill(s, rect_make(0, y, w - 16, status_h(v)), C_GRAY1);
			gfx_hline(s, 0, w - 16, y, C_BLACK);
			finder_fit(name, text, w - 40);
			int len = finder_width(name);
			finder_label(s, (w - 16 - len) / 2, y + 13 + extra() / 4, name, C_BLACK);
		}
		if (left(v)) draw_sidebar(v, s);
		gfx_set_clip(s, rect_isect(dirty, rect_make(left(v), heading(v), w - 16 - left(v), bottom(v) - heading(v))));
	}
	/* Skip off-screen rows without walking the directory. Free-position
	 * icons still need their original order for overlapping cells. */
	int first = 0, end = v->count;
	if (v != views && v->mode != F_ICONS && !rect_empty(s->clip)) {
		int c = columns(v), h = rowheight(v);
		first = (v->scroll + (s->clip.y0 - heading(v)) / h) * c;
		int past = (v->scroll + (s->clip.y1 - 1 - heading(v)) / h + 1) * c;
		if (first < 0) first = 0;
		if (end > past) end = past;
	}
	Cols cols = {0};
	if (listing(v)) cols = list_cols(v);
	for (int n = first; n < end; n++) {
		Item *i = v->items + n;
		Rect r = cell(v, n);
		if (rect_empty(rect_isect(r, s->clip)))
			continue;
		int highlighted = i->selected || v->hover == n+1;
		/* Selections use the Appearance panel's highlight colour. */
		int fg = highlighted ? gfx_select_ink() : C_BLACK, bg = highlighted ? C_SELECT : colors[i->label];
		if (gfx_screen_bits == 1 && !highlighted) bg = C_WHITE;
		char label[256];
		const char *shown = display_name(i, label);
		int y = r.y0 + 3;
		if (listing(v)) {
			int indent = i->depth * 12;
			gfx_fill(s, r, bg);
			if (highlighted) gfx_fill(s, rect_make(r.x0, r.y0, 34 + indent, r.y1-r.y0), C_WHITE);
			if (expandable(v, i))
				triangle(s, r.x0 + 2 + indent, r.y0 + 6 + extra()/2, opened_index(v, row_rel(i)) >= 0, C_BLACK);
			icon_at(s, i, r.x0 + 14 + indent, y - 1 + extra()/2, 1, highlighted);
			y += 11 + scaled(10) - 10;
			int next = cols.size >= 0 ? cols.size : cols.kind >= 0 ? cols.kind : cols.date >= 0 ? cols.date : cols.end;
			field_text(s, cols.name + indent, y, next - cols.name - indent - 8, shown, fg);
			if (cols.size >= 0) {
				if (S_ISDIR(i->st.st_mode)) strcpy(text, "--");
				else human(text, sizeof text, (unsigned long long)i->st.st_size + i->mac.size);
				field_text(s, cols.size, y, scaled(56), text, fg);
			}
			if (cols.kind >= 0) {
				const char *k = v->mode == F_LABEL ? label_text(i->label) : kind(i);
				char where[FIND_PATH];
				if (results_view(v) && S_ISLNK(i->st.st_mode) && link_folder(v, i, where)) k = where;
				field_text(s, cols.kind, y, scaled(85), k, fg);
			}
			if (cols.date >= 0) {
				stamp_text(text, sizeof text, i->st.st_mtime, 0);
				field_text(s, cols.date, y, scaled(81), text, fg);
			}
		} else {
			int x = (r.x0 + r.x1) / 2, small = v != views && v->mode == F_SMALL;
			icon(s, i, x - icon_px(small) / 2, y, small, highlighted);
			finder_fit(name, shown, r.x1 - r.x0 - 9);
			int len = finder_width(name);
			y += label_dy(small);
			gfx_fill(s, rect_make(x - len / 2 - 3, y, len + 6, 16 + extra()), bg);
			finder_label(s, x - len / 2, y + 12 + scaled(10) - 10, name, fg);
		}
		if (v->hover == n+1) {
			gfx_frame(s, rect_inset(r, 1), C_BLACK);
			gfx_frame(s, rect_inset(r, 2), C_WHITE);
			gfx_frame(s, rect_inset(r, 3), C_BLACK);
		}
	}
	if (v->marquee) dotted(s, marquee_rect(v));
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
			gfx_text(s, x + 220, y + 21, "This folder only", C_GRAY5, 0);
			if (v->catalog_dev)
				gfx_text(s, x + 15, y + 105,
				         v->new_free_layout ? "[ ] Mac icon positions" : "[x] Mac icon positions", C_BLACK, 0);
		}
		snprintf(text, sizeof text, "%s", v->dialog == F_OPTIONS ? "" : v->prompt);
		int yy = y + 23;
		for (char *p = strtok(text, "\n"); p; p = strtok(NULL, "\n")) {
			fit(name, p, 323);
			gfx_text(s, x + 15, yy, name, C_BLACK, 0);
			yy += 18;
		}
		if (v->dialog == D_CONFLICT) {
			draw_conflict(v, s, r);
		} else if (v->dialog == D_INSTALL) {
			static const char *const where[] = {"", "Bluebox", "Own MacBox"};
			gfx_button(s, rect_make(x + 15, y + 90, 74, 22), "Cancel", 0);
			gfx_button(s, rect_make(x + 144, y + 90, 92, 22), where[3 - install_default], 0);
			gfx_button(s, rect_make(x + 246, y + 90, 92, 22), where[install_default], BUTTON_DEFAULT);
		} else {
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
	}
	gfx_set_clip(s, all);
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
	find_history_clear(&v->hist);
	for (int k = 0; k < v->nopened; k++) free(v->opened[k]);
	free(v->opened);
	*v = (View){0};
}
#include "finder_access.h"
static void title_of(View *v, char *title)
{
	const char *t = v->volume ? everything
			: !strcmp(v->path, "/")	     ? "/"
			: !strcmp(v->path, MAC_VOLUME)   ? "Classic Mac HD"
			: !strcmp(v->path, "/home")	     ? "Users"
			: !strcmp(v->path, "/usr")	     ? "System"
			: !strcmp(v->path, "/usr/share") ? "Library"
			: !strcmp(v->path, home)	     ? "Home"
			: !strcmp(v->path, trash)	     ? "Trash"
			: !strcmp(v->path, APPS)	     ? "Applications"
			: !strcmp(v->path, recents)	     ? "Recents"
							     : base(v->path);
	if (*searches && below(v->path, searches)) {
		snprintf(title, 256, "Search: %s", base(v->path));
		return;
	}
	snprintf(title, 256, "%s", t);
}
static int new_window;	/* the next location() opens a window even if one shows the folder */
static void view_load(View *v);
static void view_save(View *v);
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
		if (!new_window && a->win && a->volume == hd && (a == views) == background && !strcmp(a->path, p)) {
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
	char title[256];
	title_of(v, title);
	v->mode = F_ICONS;
	if (!background) {
		v->toolbar = prefs.toolbar;
		v->status = prefs.status;
		v->sidebar = prefs.sidebar;
		view_load(v);
		/* Open wide enough for the icon positions a Mac Finder stored. */
		int wide = v->free_layout ? 0 : mac_width(v->path);
		if (wide > width) width = wide < conn.screen_w - 32 - 32 * (n - 1) ? wide : conn.screen_w - 32 - 32 * (n - 1);
		if (v->sidebar && width + scaled(SIDEBAR_W) <= conn.screen_w - 32) width += scaled(SIDEBAR_W);
	}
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
#include "finder_nav.h"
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
	if (below(path, appreg_dir))
		return 0;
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

/* A Mac application that may run in the Bluebox: a profile or a Mac
 * program. An installed shortcut (.macapp) lives on its own private disk,
 * which the Bluebox cannot see. */
static int routable(View *v, Item *i, char *path)
{
	if (!box_path(v, i, path)) return 0;
	const char *ext = strrchr(path, '.');
	return !ext || strcasecmp(ext, ".macapp");
}

/* A launcher (.macapp) of an application that an installer put in the
 * Bluebox: its first line is "main", not a private disk's key. */
static int bluebox_shortcut(const char *path)
{
	const char *ext = strrchr(path, '.');
	if (!ext || strcasecmp(ext, ".macapp")) return 0;
	char line[8] = {0};
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0) return 0;
	ssize_t n = read(fd, line, sizeof line - 1);
	close(fd);
	return n >= 5 && !memcmp(line, "main\n", 5);
}

/* desk-import's rule for an installer: Install or Setup in the name, or .sea */
static int installer_name(const char *name)
{
	size_t n = strlen(name);
	if (n >= 4 && !strcasecmp(name + n - 4, ".sea")) return 1;
	char lower[256];
	size_t k = 0;
	for (; name[k] && k < sizeof lower - 1; k++) lower[k] = (char)tolower((unsigned char)name[k]);
	lower[k] = 0;
	return strstr(lower, "install") || strstr(lower, "setup");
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
	stamp_text(stamp, sizeof stamp, i->st.st_mtime, 1);
	v->dialog = F_INFO;
	if (i->badge && S_ISBLK(i->st.st_mode)) {
		snprintf(v->prompt, sizeof v->prompt, "%s\n%s, unmounted\n%.126s", i->name, kind(i), i->shortcut);
		return;
	}
	AppEntry a;
	if (!path_of(v, i, path) && below(path, appreg_dir)) {
		char opens[APPREG_OPENS * APPREG_TOKEN] = "";
		int bad = appreg_get(base(path), &a);
		for (int k = 0; !bad && k < a.nopen; k++)
			snprintf(opens + strlen(opens), sizeof opens - strlen(opens), "%s%s", k ? " " : "", a.open[k]);
		snprintf(v->prompt, sizeof v->prompt, "%.200s\nNative application\n%s%.120s\nOpens %.120s", i->name,
		         bad ? "Not installed correctly: " : "Program ", bad ? strerror(errno) : a.exec,
		         *opens ? opens : "no documents");
		return;
	}
	if (i->mac.type[0] || i->mac.size) {
		/* A profile's data is its text settings, not the application's. */
		char where[FIND_PATH];
		int profile = !path_of(v, i, where) && below(where, PROFILES);
		snprintf(
		    v->prompt, sizeof v->prompt,
		    "%s\n%.4s / %.4s    %s %s\n%s %lld bytes    Resources %u bytes\n%d resources    %s",
		    i->name, i->mac.type, i->mac.creator, kind(i), i->mac.version,
		    profile ? "Profile" : "Data", (long long)i->st.st_size,
		    (unsigned)i->mac.size, i->mac.resources, stamp);
		return;
	}
	snprintf(v->prompt, sizeof v->prompt,
		 "%s\n%s, %lld bytes    Mode %04o    Owner %u\nModified %s\n%.126s", i->name, kind(i),
		 (long long)i->st.st_size, i->st.st_mode & 07777, (unsigned)i->st.st_uid, stamp, v->path);
}
/* Start a registered application (appreg.h) as this user, with one
 * document or none. The entry is read again here: it names the program,
 * and Finder runs nothing a document or a preference names. */
static void native_launch(View *v, const char *name, const char *document)
{
	AppEntry a;
	if (appreg_get(name, &a)) {
		message(v, "This application is no longer installed.");
		return;
	}
	if (document && !a.nopen) {
		message(v, "This application does not open documents.");
		return;
	}
	pid_t child = fork();
	if (child < 0)
		failure(v);
	if (!child) {
		close(conn.fd);
		signal(SIGCHLD, SIG_DFL);
		execl(a.exec, a.exec, document, (char *)NULL);
		_exit(127);
	}
}

/* The Opening dialog (launch_progress.h). open_item names the
 * application it is about to start (launching); the fork below gives the
 * launcher DESK_LAUNCH=TOKEN for its reports, and this process announces
 * it with the icon the moment the launcher exists. */
static Item *launching;
static char launching_title[DESK_TITLE_LEN];
static uint32_t launch_token;
/* Open in Bluebox / Open in Own MacBox (and Option-double-click): where
 * the next launch runs, this time only, instead of the application's saved
 * MacBox Settings. 0: as saved, 1: the Bluebox, 2: its own MacBox. The
 * launchers (desk-app, desk-local) pass DESK_ROUTE on to `desk box-route`. */
static int route_once;
static void launch_child(void)
{
	char t[16];
	if (route_once) setenv("DESK_ROUTE", route_once == 1 ? "bluebox" : "private", 1);
	else unsetenv("DESK_ROUTE");
	if (!launch_token) return;
	snprintf(t, sizeof t, "%u", (unsigned)launch_token);
	setenv("DESK_LAUNCH", t, 1);
}
static void launch_announce(pid_t pid)
{
	if (!launch_token) return;
	struct desk_launch m;
	memset(&m, 0, sizeof m);
	m.h = (struct desk_hdr){DESK_LAUNCH, sizeof m, views->win->id};
	m.token = launch_token;
	m.pid = pid > 0 ? (uint32_t)pid : 0;
	m.stage = DESK_LS_BEGIN;
	snprintf(m.title, sizeof m.title, "%s", launching_title);
	/* It is an application, whatever was looked up for it so far (a Dock
	 * pin's item has no application flag): its icon, else the stock one */
	Item app;
	if (launching) {
		app = *launching;
		if (!app.mac.icon && !app.app) app.app = 1;
	}
	struct MacIcon *ic = launching ? stock_icon(&app) : NULL;
	if (ic) {
		memcpy(m.pixels, ic->image, sizeof m.pixels);
		memcpy(m.mask, ic->mask, sizeof m.mask);
		m.flags = DESK_LF_ICON;
	} else if (launching) {
		Surface s;
		surface_init(&s, m.pixels, 32, 32, 32);
		memset(m.pixels, 254, sizeof m.pixels);
		paint_icon(&s, &app, 0, 0, 0);
		for (int k = 0; k < 32*32; k++)
			if (m.pixels[k] != 254) m.mask[k/8] |= 128 >> (k%8);
		m.flags = DESK_LF_ICON;
	}
	if (pid > 0) send(conn.fd, &m, sizeof m, MSG_NOSIGNAL);
	launch_token = 0;
	launching = NULL;
}
/* Before the fork: a new token for an application launch, or none. */
static void launch_begin(Item *i, const char *title)
{
	static uint32_t count;
	launching = i;
	snprintf(launching_title, sizeof launching_title, "%s", title);
	char *suffix = strrchr(launching_title, '.');
	if (suffix && suffix != launching_title && !strcasecmp(suffix, ".macapp")) *suffix = 0;
	launch_token = ((uint32_t)getpid() << 10) ^ (uint32_t)time(NULL) * 2654435761u ^ ++count;
	if (!launch_token) launch_token = 1;
}

static void import_with(View *v, const char *action, const char *path, const char *handler)
{
	pid_t child = fork();
	if (child < 0)
		failure(v);
	if (!child) {
		close(conn.fd);
		signal(SIGCHLD, SIG_DFL);
		launch_child();
		execlp("desk-import", "desk-import", action, path, handler, (char *)NULL);
		_exit(127);
	}
	launch_announce(child);
}

static void import_item(View *v, const char *action, const char *path)
{
	import_with(v, action, path, NULL);
}

/* Open the document at p with target: a MacBox profile, an installed
 * launcher or a Mac program (as handler_path resolves them). */
static void open_with_app(View *v, const char *p, const char *target)
{
	if (below(target, appreg_dir)) {
		native_launch(v, base(target), p);
		return;
	}
	if (below(target, PROFILES) && below(p, share)) {
		struct desk_open req = {.h = {DESK_OPEN, sizeof req, 0}};
		if (strlen(p) >= sizeof req.path) {
			message(v, "This document path is too long.");
			return;
		}
		strcpy(req.app, base(target));
		strcpy(req.path, p);
		if (send(conn.fd, &req, sizeof req, MSG_NOSIGNAL) < 0) failure(v);
	} else import_with(v, "document", p, target);
}

/* Whether path (aliases already followed) is an application that can
 * open documents: a startup profile, a launcher or a Mac program. */
static int app_path_ok(const char *path)
{
	struct stat st;
	MacInfo m = {0};
	if (lstat(path, &st)) return 0;
	if (below(path, appreg_dir)) {
		AppEntry a;
		return !appreg_get(base(path), &a) && a.nopen;
	}
	if (S_ISREG(st.st_mode) && !below(path, PROFILES)) mac_info(path, &st, &m);
	int ok = below(path, PROFILES) ? document_profile(path, &st, m.creator)
	                               : S_ISREG(st.st_mode) && (launcher(base(path)) || !memcmp(m.type, "APPL", 4));
	free(m.icon);
	return ok;
}

/* An application icon that can take dropped documents: its launchable
 * path in target (aliases followed), or 0. */
static int drop_app(View *to, Item *i, char *target)
{
	MacInfo m = {0};
	if (!i->app || S_ISDIR(i->st.st_mode) || path_of(to, i, target)) return 0;
	int ok = !S_ISLNK(i->st.st_mode) || resolve_app(target, &m, NULL);
	free(m.icon);
	return ok && app_path_ok(target);
}

static int selection_has_documents(View *v)
{
	for (int k = 0; k < v->count; k++) {
		Item *i = v->items + k;
		char p[FIND_PATH];
		FindType type;
		if (i->selected && !path_of(v, i, p) && S_ISREG(i->st.st_mode) && !application(p, &i->mac) &&
		    document_type(p, i, &type)) return 1;
	}
	return 0;
}

/* Documents dropped on an application open with it; folders and other
 * applications in the selection are left alone. */
static void drop_on_app(View *v, const char *app)
{
	int opened = 0, skipped = 0;
	for (int k = 0; k < v->count; k++) {
		Item *i = v->items + k;
		char p[FIND_PATH];
		FindType type;
		if (!i->selected) continue;
		if (path_of(v, i, p) || !S_ISREG(i->st.st_mode) || application(p, &i->mac) || !document_type(p, i, &type)) {
			skipped++;
			continue;
		}
		open_with_app(v, p, app);
		opened++;
	}
	if (!opened && skipped) message(v, "Only documents can be opened with an application.");
}

/* 0 keeps Finder's built-in fallback, 1 handled, 2 explicit text viewer,
 * 3 explicit Preview, 4 Expedition (chosen, or a web page by default). */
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
	if (!strcmp(id, "preview")) return 3;
	if (!strcmp(id, "web") || (!*id && type.kind == FIND_HTML)) return 4;
	if (!*id && type.kind == FIND_MOVIE) {
		if (catalog_handlers(NULL, "", id)) { failure(v); return 1; }
		if (!*id) {
			message(v, "No QuickTime player in Applications.\nAdd MoviePlayer or QuickTime Player,\nor choose Open with in Get Info.");
			return 1;
		}
	}
	if (!*id && simple_text(&type, p)) strcpy(id, "profile/SimpleText");
	/* Then an installed application that declares it, before Finder's
	 * Text Viewer and Get Info. */
	if (!*id && !preview_file_kind(p, i->mac.type)) native_default(base(p), i->mac.type, id);
	if (!*id) return 0;
	char target[FIND_PATH];
	MacInfo m = {0};
	int ok = handler_path(id, target, &m);
	free(m.icon);
	if (!ok) {
		message(v, "The selected application is unavailable.\nReconnect its disk or change Open with\nin Get Info.");
		return 1;
	}
	open_with_app(v, p, target);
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
		if (go_to(v, p, i->badge == B_COMPUTER))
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
	{
		/* Remember the original, not an alias or a search result. */
		char *real = realpath(p, NULL);
		if (real) {
			if (strlen(real) < FIND_PATH) recent_add(real, i->app != 0);
			free(real);
		}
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
		char label[256];
		launch_begin(i, display_name(i, label));
		import_item(v, "shortcut", p);
		return;
	}
	if (below(p, appreg_dir)) {
		native_launch(v, base(p), NULL);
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
			int pref = route_once || !installer_name(i->name) ? BLUEBOX_NONE : bluebox_pref();
			if (pref != BLUEBOX_NONE) {
				/* Ask where it installs: its own MacBox or the Bluebox.
				 * A Mac with no Bluebox (12 MB or less) is not asked. */
				v->dialog = D_INSTALL;
				install_default = pref == BLUEBOX_PREFERRED ? 1 : 2;
				snprintf(v->input, sizeof v->input, "%s", p);
				char label[256];
				snprintf(v->prompt, sizeof v->prompt, install_default == 1 ?
				         "Install \"%.60s\" in:\n"
				         "Bluebox, faster on this Mac: onto its disk. Its\n"
				         "extensions load for every app; it may restart.\n"
				         "Its own MacBox: a private copy of System 7." :
				         "Install \"%.60s\" in:\n"
				         "Its own MacBox: a private copy of System 7.\n"
				         "Bluebox: onto its disk. Its extensions load for\n"
				         "every app in it, and it may need to restart.",
				         display_name(i, label));
				draw(v);
				return;
			}
			if (mac_volume(st.st_dev) && !memcmp(i->mac.type, "APPL", 4) && find_app_alias(APPS, p))
				fprintf(stderr, "Finder: could not add application alias: %s\n", strerror(errno));
			char label[256];
			launch_begin(i, display_name(i, label));
			import_item(v, "app", p);
			return;
		}
		char profile[FIND_PATH];
		if (find_join(profile, PROFILES, app) || access(profile, R_OK)) {
			message(v, "The Mac application profile is not installed.");
			return;
		}
	}
	int preview = 0, web = 0;
	if (!app) {
		int result = open_document(v, i, p);
		if (result == 1) return;
		web = result == 4;
		/* With no application chosen, Preview shows what it can read. */
		preview = result == 3 || (!result && preview_file_kind(p, i->mac.type));
		if (!result && !preview && ((!st.st_size && (i->mac.size || below(p, share))) || st.st_size > 1024*1024)) {
			info(v, i);
			return;
		}
	}
	if (app) launch_begin(i, app);
	pid_t pid = fork();
	if (pid < 0)
		failure(v);
	else if (!pid) {
		close(conn.fd);
		launch_child();
		if (app)
			execlp("desk-app", "desk-app", app, (char *)NULL);
		else if (web)
			execlp("deskweb", "deskweb", p, (char *)NULL);
		else if (preview) {
			char type[5] = { 0 };
			memcpy(type, i->mac.type, 4);
			if (strlen(type) == 4) execlp("deskpreview", "deskpreview", "-T", type, p, (char *)NULL);
			else execlp("deskpreview", "deskpreview", p, (char *)NULL);
		} else
			execlp("desktext", "desktext", "-t", i->name, p, (char *)NULL);
		_exit(127);
	}
	launch_announce(pid);
}
#include "finder_undo.h"
static const char *dest_leaf;	/* Keep Both: the free name for this item */
static int change(View *v, Item *i, int cmd, const char *dir, char *created)
{
	char p[FIND_PATH], to[FIND_PATH], leaf[256];
	if (path_of(v, i, p))
		return -1;
	/* Nested list rows rename and duplicate beside themselves. */
	char parent[FIND_PATH];
	if (i->rel && (cmd == F_RENAME || cmd == F_DUP || cmd == F_ALIAS)) {
		strcpy(parent, p);
		*strrchr(parent, '/') = 0;
		dir = parent;
	}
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
		if (find_join(to, dir, dest_leaf ? dest_leaf : i->name))
			return -1;
		int rc = find_recover(p, v->path, to);
		if (!rc) record(FIND_UNDO_CREATE, NULL, to);
		return rc;
	}
	if (is_bin(v->path) || below(v->path, trash)) {
		errno = EPERM;
		return -1;
	}
	if (cmd == F_TRASH) {
		if (mac_volume(i->st.st_dev)) { errno = EROFS; return -1; }
		if (trash_for(p, to)) return -1;
		int rc = find_trash(p, to);
		if (!rc) record(FIND_UNDO_TRASH, p, find_trashed);
		return rc;
	}
	if (cmd == F_DUP || cmd == F_ALIAS) {
		/* Name an alias the way its original is shown: "Beta alias", not
		 * "Beta.macapp alias". The link still resolves to the launcher. */
		int stem = (int)strlen(i->name);
		if (cmd == F_ALIAS && launcher(i->name)) stem -= 7;
		if (stem > 240) stem = 240;
		for (int n = 1; n < 100; n++) {
			snprintf(leaf, sizeof leaf, "%.*s %s", stem, i->name, cmd == F_DUP ? "copy" : "alias");
			if (n > 1)
				snprintf(leaf + strlen(leaf), 6, " %d", n);
			if (find_join(to, dir, leaf))
				return -1;
			int rc = cmd == F_DUP ? find_transfer(p, to, 1) : symlink(p, to);
			if (!rc) record(FIND_UNDO_CREATE, NULL, to);
			if (!rc && desktop_app && !*created) strcpy(created, leaf);
			if (!rc || errno != EEXIST)
				return rc;
		}
		errno = EEXIST;
		return -1;
	}
	const char *name = cmd == F_RENAME ? v->input : dest_leaf ? dest_leaf : i->name;
	if (find_join(to, dir, name))
		return -1;
	if (!strcmp(p, to))
		return 0;
	int result = find_transfer(p, to, cmd == F_PASTE);
	if (!result) record(cmd == F_PASTE ? FIND_UNDO_CREATE : FIND_UNDO_MOVE, p, to);
	if (!result && created && !*created) snprintf(created, 256, "%.255s", name);
	return result;
}
/* Place the first dropped item under the pointer. Other selected items
 * keep their automatic grid positions. */
static void place_dropped(int x, int y, const char *created)
{
	Surface *s = &views->win->s;
	for (int n = 0; n < views->count; n++) {
		Item *i = views->items + n;
		if (i->shortcut || strcmp(i->name, created)) continue;
		int w = scaled(96), h = icon_cell_h();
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
#include "finder_jobs.h"
static const char *undo_label(int cmd)
{
	return cmd == F_OPEN ? "Move" : cmd == F_PASTE ? "Copy" : cmd == F_TRASH ? "Move to Trash" :
	       cmd == F_DUP ? "Duplicate" : cmd == F_ALIAS ? "Make Alias" : cmd == F_RENAME ? "Rename" :
	       "Put Away";
}
/* Do the per-item work. how (from the conflict dialog) may skip an item,
 * trash what it would replace, or give it a free name. Returns 0, or -1
 * with errno for the first failure. Also runs in a copy job's child. */
static int run_selection(View *v, int cmd, const char *dir, char *created, const signed char *how)
{
	for (int n = 0; n < v->count; n++) {
		if (!v->items[n].selected) continue;
		char leaf[300];
		dest_leaf = NULL;
		if (how && how[n] == HOW_SKIP) continue;
		if (how && how[n] == HOW_REPLACE && replace_existing(v, v->items + n, dir)) return -1;
		if (how && how[n] == HOW_KEEP) {
			if (find_free_name(dir, v->items[n].name, "copy", leaf)) return -1;
			dest_leaf = leaf;
		}
		int rc = change(v, v->items + n, cmd, dir, created);
		dest_leaf = NULL;
		if (rc) return -1;
		if (cmd == F_RENAME) break;
	}
	return 0;
}
static void apply_at(View *v, int cmd, const char *dir, int x, int y)
{
	char created[256] = {0};
	if (!selected(v)) {
		message(v, "Select an item first.");
		return;
	}
	int moving = (cmd == F_OPEN || cmd == F_PASTE) && strcmp(dir, trash) && !below(dir, trash);
	signed char *how = NULL;
	if (moving) {
		if (pend.ready) {
			how = pend.how;
			pend.how = NULL;
			pend.ready = pend.active = 0;
		} else {
			if (pend.active || job.pid) {
				message(v, "Wait for the current copy to finish.");
				return;
			}
			if (conflicts_begin(v, cmd, dir, x, y)) return;
		}
		/* Every copy runs in the background, with a progress window if it
		 * takes more than a moment: 1 MB from a floppy takes half a minute. */
		if (cmd == F_PASTE) {
			start_job(v, cmd, dir, how, NULL, big_selection(v, how), x, y);
			free(how);
			return;
		}
	} else if (cmd == F_DUP) {
		if (pend.active || job.pid) {
			message(v, "Wait for the current copy to finish.");
			return;
		}
		start_job(v, cmd, dir, NULL, NULL, big_selection(v, NULL), -1, -1);
		return;
	}
	undo_start(undo_label(cmd));
	if (run_selection(v, cmd, dir, x >= 0 ? created : NULL, how)) {
		if (errno == EROFS) message(v, "This volume is read-only. Copy the item to a writable folder.");
		else failure(v);
	}
	undo_stop();
	free(how);
	refresh();
	if (*created) place_dropped(x, y, created);
}
static void apply(View *v, int cmd, const char *dir) { apply_at(v, cmd, dir, -1, -1); }
/* The installer dialog's answer: 1 the Bluebox, 2 its own MacBox. */
static void install_in(View *v, int where)
{
	v->dialog = 0;
	char path[FIND_PATH];
	snprintf(path, sizeof path, "%s", v->input);
	Item *i = NULL;
	for (int n = 0; n < v->count && !i; n++) {
		char candidate[FIND_PATH];
		if (!path_of(v, v->items + n, candidate) && !strcmp(candidate, path)) i = v->items + n;
	}
	if (!i) { message(v, "The installer is no longer there."); return; }
	route_once = where;
	open_item(v, i);
	route_once = 0;
}
static void confirm_dialog(View *v)
{
	int cmd = v->dialog;
	if (cmd == D_INSTALL) {
		install_in(v, install_default);
		return;
	}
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
		if (v->free_layout != v->new_free_layout) {
			v->free_layout = v->new_free_layout;
			for (int k = 0; k < v->count; k++) v->items[k].placed = 0;
			v->mac_layout = v->spread = 0;
		}
		v->scroll = 0;
		view_save(v);
		scan(v);
		return;
	}
	if (cmd == F_EMPTY) {
		if (find_empty(is_bin(v->path) ? v->path : trash))
			failure(v);
		refresh();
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
	undo_start("New Folder");
	record(FIND_UNDO_CREATE, NULL, p);
	if (cmd == F_NEW_WITH) {
		/* Move the selection in. Undo moves it back and trashes the folder. */
		for (int n = 0; n < v->count; n++) v->items[n].selected &= !v->items[n].shortcut;
		if (run_selection(v, F_OPEN, p, NULL, NULL)) failure(v);
	}
	undo_stop();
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
static View *go_from;	/* the window a Go command came from */
/* Quick Search's top hits from the index (finder_search.h). */
static FidxQuery quick_query;
static int quick_count(void);
static void quick_update(const char *text, const char *skip_dir);
static void quick_name(int k, char *out);
static void quick_hint(int k, char *out);
static int quick_open(int k, char *why, size_t n);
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
	return go_to(go_from, paths[index], index == 0);
}
static const char *side_path(int cmd)
{
	if (cmd == F_EMPTY) return trash;
	return cmd >= F_HD && cmd <= F_CLASSIC ? paths[cmd - F_HD] : NULL;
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
/* Destinations, then Applications, then the index's top hits. Names
 * match on word prefixes as in the search window ("pho" finds Photoshop). */
static const char *candidate(int k)
{
	static char hit[256];
	if (k < DESTS) return destinations[k];
	if (k < DESTS + command.count) return command.items[k - DESTS].name;
	quick_name(k - DESTS - command.count, hit);
	return hit;
}
static int next_match(int start, int step)
{
	int total = DESTS + command.count + quick_count();
	if (fidx_parse(&quick_query, command.input)) return total ? (start + total + step) % total : -1;
	for (int n = 0; n < total; n++) {
		start = (start + total + step) % total;
		if (start >= DESTS + command.count) return start;
		const char *name = candidate(start);
		if (fidx_match(&quick_query, name, strlen(name)))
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
	if (search || initial) {
		char hint[300];
		gfx_fill(s, rect_make(0, 72, 248, 22), C_WHITE);
		if (search && match >= DESTS + command.count) quick_hint(match - DESTS - command.count, hint);
		else snprintf(hint, sizeof hint, "%s", search ? "Up / Down to browse matches" : "Relative paths start in this folder");
		fit(name, hint, 230);
		gfx_text(s, 15, 87, name, C_GRAY5, 0);
		dirty = initial ? all : rect_make(0, 0, s->w, 95);
	}
	if (initial) {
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
			else if (match >= DESTS + command.count) {
				char why[160];
				ok = quick_open(match - DESTS - command.count, why, sizeof why);
				if (ok) snprintf(v->prompt, sizeof v->prompt, "%s", why);
			} else {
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
		if (search) {
			quick_update(v->input, APPS);
			match = next_match(-1, 1);
		}
	}
	draw_command(0);
}

static unsigned context_extra;	/* FC_MARQUEE for a press on empty space */
#include "finder_network.h"
#include "finder_sharing.h"
static void pin_selection(View *v);

static int sort_pick;	/* a column title was clicked: same column reverses */
static void select_named(View *v, const char *name);
static int modern_action(View *v, int cmd);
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
	if (cmd == F_FIND) {
		search_open(v);
		return;
	}
	if (v->dialog)
		return;
	if (cmd >= F_HD && cmd <= F_CLASSIC) {
		go_from = v;
		if (go(cmd - F_HD, home))
			failure(v);
		go_from = NULL;
		return;
	}
	if (modern_action(v, cmd)) return;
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
	if (v->volume && (cmd == F_NEW || cmd == F_NEW_WITH || cmd == F_PASTE || cmd == F_MOVE_HERE)) {
		message(v, "Choose a folder first.");
		return;
	}
	if ((cmd == F_NEW || cmd == F_NEW_WITH || cmd == F_PASTE || cmd == F_MOVE_HERE) &&
	    (is_bin(v->path) || below(v->path, trash))) {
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
			/* Clicking the sorted column again reverses it. */
			if (cmd == v->mode) v->reverse = sort_pick ? !v->reverse : v->reverse;
			else v->reverse = 0;
			v->mode = cmd;
			v->scroll = 0;
			scan(v);
			view_save(v);
		}
		return;
	}
	switch (cmd) {
	case F_NEW:
	case F_NEW_WITH:
	case F_RENAME:
	case F_EMPTY:
		if ((cmd == F_RENAME || cmd == F_NEW_WITH) && !i)
			return;
		v->dialog = cmd;
		strcpy(v->prompt,
		       cmd == F_NEW || cmd == F_NEW_WITH ? "Name of new folder:"
		       : cmd == F_RENAME ? "Rename to:"
		       : is_bin(v->path) && strcmp(v->path, trash)
			       ? "Empty Trash on this volume?\nYou cannot undo this action."
			       : "Empty local Trash?\nYou cannot undo this action.");
		strcpy(v->input, cmd == F_NEW ? "untitled folder" : cmd == F_NEW_WITH ? "New Folder With Items"
		                 : cmd == F_RENAME ? i->name : "");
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
			if (go_to(v, "/", 1))
				failure(v);
			break;
		}
		strcpy(p, v->path);
		*strrchr(p, '/') = 0;
		if (!strcmp(p, NETWORK_DIR)) { network_show(F_NETWORK); break; }
		{
			/* Select the folder just left, as macOS does. */
			char child[256];
			snprintf(child, sizeof child, "%s", base(v->path));
			View *to = NULL;
			if (browsing(v)) {
				if (navigate(v, *p ? p : "/", 0, 1)) { failure(v); break; }
				to = v;
			} else if (locate_view(*p ? p : "/", 0, 0, &to)) {
				failure(v);
				break;
			}
			select_named(to, child);
		}
		break;

	case F_OPEN_BLUEBOX:
	case F_OPEN_PRIVATE:
		if (!i) break;
		if (box_path(v, i, p) && bluebox_shortcut(p)) {
			if (cmd == F_OPEN_PRIVATE) message(v, "This application is installed in the Bluebox and runs there.");
			else open_item(v, i);
			break;
		}
		if (!routable(v, i, p)) {
			/* Option-Command-O on anything but a Mac application is a plain Open. */
			if (cmd == F_OPEN_BLUEBOX && box_path(v, i, p))
				message(v, "This application is installed on its own disk. Copy its folder to Mac to run it in the Bluebox.");
			else
				open_item(v, i);
			break;
		}
		route_once = cmd == F_OPEN_BLUEBOX ? 1 : 2;
		open_item(v, i);
		route_once = 0;
		break;
	case F_MEMORY:
		if (box_path(v, i, p) && bluebox_shortcut(p))
			message(v, "This application is installed in the Bluebox and runs there.");
		else if (box_path(v, i, p))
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
			stamp_text(stamp, sizeof stamp, st.st_mtime, 1);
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
	case F_MOVE_HERE:
		if (cmd == F_PASTE_INTO && (!i || !S_ISDIR(i->st.st_mode) || path_of(v, i, p))) break;
		paste_clip(v, cmd == F_PASTE_INTO ? p : v->path, cmd == F_MOVE_HERE);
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
		v->new_free_layout = v->free_layout;
		v->dialog = F_OPTIONS;
		break;
	case F_BAR:
		if (v != views) {
			v->bar = !v->bar;
			view_save(v);
		}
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
static void reveal(View *v, int n);
static void choose(View *v, int n, Rect *dirty);
#include "finder_modern.h"
#include "finder_search.h"
/* Scroll so row or cell n is visible. */
static void reveal(View *v, int n)
{
	if (v == views || n < 0) return;
	int c = columns(v);
	if (v->mode == F_ICONS && v->items[n].placed == text_size) {
		Rect r = cell(v, n);
		int h = rowheight(v);
		if (r.y0 < heading(v)) v->scroll += (r.y0 - heading(v) - h + 1) / h;
		else if (r.y1 > bottom(v)) v->scroll += (r.y1 - bottom(v) + h - 1) / h;
	} else if (n / c < v->scroll) v->scroll = n / c;
	else if (n / c >= v->scroll + page(v)) v->scroll = n / c - page(v) + 1;
	if (v->scroll > limit(v)) v->scroll = limit(v);
	if (v->scroll < 0) v->scroll = 0;
}
static void choose(View *v, int n, Rect *dirty)
{
	if (n < 0 || n >= v->count) { *dirty = (Rect){0}; return; }
	int old = v->scroll;
	reveal(v, n);
	*dirty = (Rect){0};
	for (int j = 0; j < v->count; j++)
		if (v->items[j].selected != (j == n)) {
			v->items[j].selected = j == n;
			*dirty = rect_union(*dirty, cell(v, j));
		}
	v->anchor = n;
	if (old != v->scroll) *dirty = rect_make(0, 0, v->win->s.w, v->win->s.h);
	look_follow(v);
}
static const char **item_names(View *v)
{
	const char **names = malloc((v->count + 1) * sizeof *names);
	if (names)
		for (int k = 0; k < v->count; k++) names[k] = v->items[k].name;
	return names;
}
/* Typing selects the first name that starts with the typed letters.
 * A pause of a second starts a new name, as in System 7 and macOS. */
static void type_select(View *v, struct desk_event e, Rect *dirty)
{
	size_t n = strlen(v->typed);
	if (e.time_ms - v->typed_ms > 1000) n = 0;
	v->typed_ms = e.time_ms;
	if (n + 1 >= sizeof v->typed) { *dirty = (Rect){0}; return; }
	v->typed[n] = e.ch;
	v->typed[n + 1] = 0;
	const char **names = item_names(v);
	if (!names) { *dirty = (Rect){0}; return; }
	int pick = find_type_select(names, v->count, v->typed);
	free(names);
	choose(v, pick, dirty);
}
static void tab_select(View *v, int step, Rect *dirty)
{
	Item *i = selected(v);
	const char **names = item_names(v);
	if (!names) { *dirty = (Rect){0}; return; }
	int pick = find_next_name(names, v->count, i ? (int)(i - v->items) : -1, step);
	free(names);
	choose(v, pick, dirty);
}
static void toggle_row(View *v, int n, int all);

static int command_key(View *v, struct desk_event e)
{
	int shift = e.mods & DESK_MOD_SHIFT, alt = e.mods & DESK_MOD_ALT, c = e.code;
	int bin = is_bin(v->path) || below(v->path, trash);
	if (shift && alt && (c == KEY_BACKSPACE || c == KEY_DELETE)) return F_EMPTY_NOW;
	if (shift) {
		switch (c) {
		case KEY_DOT: return F_UNIX;
		case KEY_K: return F_NETWORK;
		case KEY_G: return F_GO;
		case KEY_H: return F_HOME;
		case KEY_A: return F_APPS;
		case KEY_D: return F_DESKTOP;
		case KEY_O: return F_DOCS;
		case KEY_T: return F_TERM;
		case KEY_C: return F_HD;
		case KEY_N: return F_NEW;
		case KEY_F: return F_RECENTS;
		case KEY_SLASH: return F_HELP;
		case KEY_BACKSPACE:
		case KEY_DELETE: return F_EMPTY;
		}
		return 0;
	}
	if (alt) {
		switch (c) {
		case KEY_P: return F_BAR;
		case KEY_C: return F_PATH;
		case KEY_L: return F_DOWNLOADS;
		case KEY_N: return F_NEW_WITH;
		case KEY_V: return F_MOVE_HERE;
		case KEY_T: return F_TOOLBAR;
		case KEY_S: return F_SIDEBAR;
		case KEY_R: return F_REFRESH;
		case KEY_Y: return F_LOOK;
		}
		return 0;
	}
	switch (c) {
	case KEY_N: return F_NEW_WINDOW;
	case KEY_O: case KEY_DOWN: return F_OPEN;
	case KEY_UP: return F_PARENT;
	case KEY_I: return F_INFO;
	case KEY_D: return F_DUP;
	case KEY_L: return F_ALIAS;
	case KEY_R: return F_ORIGINAL;
	case KEY_Y: return F_LOOK;
	case KEY_F: return F_FIND;
	case KEY_E: return F_EJECT;
	case KEY_C: return F_COPY;
	case KEY_X: return F_CUT;
	case KEY_V: return F_PASTE;
	case KEY_A: return F_ALL;
	case KEY_Z: return F_UNDO;
	case KEY_J: return F_OPTIONS;
	case KEY_K: return F_CONNECT;
	case KEY_1: return F_ICONS;
	case KEY_2: return F_NAME;
	case KEY_LEFTBRACE: return F_BACK;
	case KEY_RIGHTBRACE: return F_FORWARD;
	case KEY_SLASH: return F_STATUS;
	case KEY_COMMA: return F_PREFS;
	case KEY_BACKSPACE:
	case KEY_DELETE: return bin ? F_PUTBACK : F_TRASH;
	}
	return 0;
}

static void key(View *v, struct desk_event e, Rect *dirty)
{
	if (v->dialog) {
		if (v->dialog == D_CONFLICT) {
			*dirty = (Rect){0};
			conflict_key(v, e);
			return;
		}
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
	/* Any other key ends a typed name. */
	if (!(e.ch > 32 && e.ch < 127) || (e.mods & (DESK_MOD_CTRL | DESK_MOD_ALT | DESK_MOD_META))) v->typed[0] = 0;
	if (e.mods & DESK_MOD_META) {
		*dirty = (Rect){0};
		if (e.value != 1) return;
		if (e.code == KEY_W) {
			if (e.mods & DESK_MOD_ALT) {
				for (View *a = views + 1; a < views + WINDOWS; a++)
					if (a->win) close_view(a);
			} else close_view(v);
			return;
		}
		/* Command-Right and Command-Left open and close list folders. */
		if (listing(v) && (e.code == KEY_RIGHT || e.code == KEY_LEFT)) {
			Item *i = selected(v);
			if (i) {
				int n = i - v->items, open = opened_index(v, row_rel(i)) >= 0;
				if ((e.code == KEY_RIGHT) != open) toggle_row(v, n, e.mods & DESK_MOD_ALT);
			}
			return;
		}
		int cmd = command_key(v, e);
		if (cmd) {
			if (cmd == F_OPEN && e.code == KEY_DOWN && (e.mods & DESK_MOD_ALT)) new_window = 1;
			action(v, cmd);
			new_window = 0;
			*dirty = rect_make(0, 0, v->win ? v->win->s.w : 0, v->win ? v->win->s.h : 0);
		}
		return;
	}
	if (e.code == KEY_ENTER)
		action(v, F_RENAME);
	else if (e.code == KEY_SPACE && !(e.mods & ~DESK_MOD_SHIFT)) {
		*dirty = (Rect){0};
		action(v, F_LOOK);
	} else if (e.code == KEY_TAB) {
		tab_select(v, e.mods & DESK_MOD_SHIFT ? -1 : 1, dirty);
	} else if (e.code == KEY_PAGEUP || e.code == KEY_PAGEDOWN) {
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
	} else if (listing(v) && (e.code == KEY_RIGHT || e.code == KEY_LEFT)) {
		/* List view: Right opens a folder row, Left closes it or moves
		 * to the enclosing row. Option applies to every level below. */
		*dirty = (Rect){0};
		Item *i = selected(v);
		if (!i) return;
		int n = i - v->items, open = opened_index(v, row_rel(i)) >= 0;
		if (e.code == KEY_RIGHT && expandable(v, i) && !open) toggle_row(v, n, e.mods & DESK_MOD_ALT);
		else if (e.code == KEY_LEFT && open) toggle_row(v, n, 0);
		else if (e.code == KEY_LEFT && i->depth) {
			int k = n;
			while (k > 0 && v->items[k].depth >= i->depth) k--;
			choose(v, k, dirty);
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
		choose(v, n, dirty);
	} else if (e.ch > 32 && e.ch < 127 && !(e.mods & (DESK_MOD_CTRL | DESK_MOD_ALT))) {
		type_select(v, e, dirty);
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

/* Holding a drag in the 16 pixels at the top or bottom of a folder's
 * items scrolls it a row at a time (DESK_DRAG_SCROLL every 100 ms). */
static void drag_scroll(View *to, int y)
{
	if (!to || to == views || to->dialog) return;
	int top = heading(to), end = bottom(to), was = to->scroll;
	if (y >= top && y < top + 16 && to->scroll > 0) to->scroll--;
	else if (y >= end - 16 && y < end && to->scroll < limit(to)) to->scroll++;
	if (to->scroll != was) draw_region(to, (Rect){0, top - 3, to->win->s.w, to->win->s.h});
}

static void spring_move(View *from, struct desk_event e)
{
	if (from->drag < 0 || from->dialog) return;
	if (e.code == DESK_DRAG_SCROLL) {
		drag_scroll(lookup(e.value), e.y);
		return;
	}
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
		if (n >= 0 && !(from == to && to->items[n].selected) && to->items[n].app &&
		    !S_ISDIR(to->items[n].st.st_mode)) {
			/* An application takes documents: highlight, never spring open. */
			spring_mark(to, e.code == DESK_DRAG_LEAVE ? -1 : n);
			return;
		}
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
		if (v != views && r.y1 <= heading(v)) continue;
		if (r.y0 >= v->win->s.h) continue;
		int np = item_parts(v, k, parts);
		if (np == 1) {
			/* A list row drags as its icon and name. */
			char label[256], name[256];
			finder_fit(name, display_name(i, label), r.x1 - r.x0 - 9);
			int indent = i->depth * 12;
			parts[0] = rect_make(r.x0 + 14 + indent, r.y0 + 2 + extra()/2, 16, 16);
			parts[1] = rect_make(r.x0 + 32 + indent, r.y0, finder_width(name) + 6, r.y1 - r.y0);
			np = 2;
		}
		if (!names) np = 1;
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
	if (e.kind == DESK_EV_MOUSE_UP && v->marquee) {
		*dirty = (Rect){0};
		marquee_end(v);
		v->last = v->drag = -1;
		return;
	}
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
			if (e.value == DESK_DROP_DOCK && selection_has_documents(v)) {
				/* Documents on a pinned application open with it. */
				if (e.ch && e.ch <= npins && app_path_ok(pins[e.ch - 1])) drop_on_app(v, pins[e.ch - 1]);
				else message(v, "Drop documents on an application in the Dock.");
			} else if (e.value == DESK_DROP_DOCK) pin_selection(v);
			else action(v, F_TRASH);
			return;
		}
		v->drag = -1;
		if (!to || (to == v && abs(x - v->x) + abs(y - v->y) < 6))
			return;
		if (to->dialog || (!into_opened && to != views && (y < heading(v) || x >= to->win->s.w - 16)))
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
				if (r.x0 < 0 || r.y0 < (v == views ? 0 : heading(v)) ||
				    r.x0 + scaled(96) > s->w - (v == views ? 0 : 16) || r.y0 + icon_cell_h() > bottom(v))
					continue;
				item->placed = text_size;
				item->x = r.x0 - left(v);
				int room = s->w - 16 - left(v) - scaled(96);
				if (v != views && v->spread > room && room > 0) item->x = item->x * v->spread / room;
				item->y = r.y0 + (v == views ? 0 : v->scroll * rowheight(v));
			}
			v->last = -1;
			return;
		}
		char path[FIND_PATH];
		if (n >= 0 && !(v == to && to->items[n].selected) && drop_app(to, to->items + n, path)) {
			drop_on_app(v, path);
			return;
		}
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
	/* Presses on dialogs, the toolbar, column titles or scroll bars carry
	 * nothing. A press on an item replaces this with its outlines. */
	if (e.kind == DESK_EV_MOUSE_DOWN) drag_image(v, -1);
	if (v->dialog) {
		Rect r = panel(s);
		x -= r.x0;
		y -= r.y0;
		if (v->dialog == D_CONFLICT) {
			*dirty = (Rect){0};
			conflict_click(v, x, y);
			return;
		}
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
		if (y >= 90 && y < 112 && v->dialog == D_INSTALL) {
			if (x >= 15 && x < 89) v->dialog = 0;
			else if (x >= 144 && x < 236) install_in(v, 3 - install_default);
			else if (x >= 246 && x < 338) install_in(v, install_default);
			return;
		}
		if (y >= 90 && y < 112) {
			if (v->dialog == F_OPTIONS && v->catalog_dev && x >= 15 && x < 160)
				v->new_free_layout = !v->new_free_layout;
			else if (v->dialog == F_INFO && v->box_info && x >= 15 && x < 129) {
				v->dialog = 0;
				action(v, F_MEMORY);
			} else if (x >= 264 && x < 338)
				confirm_dialog(v);
			else if (x >= 168 && x < 242)
				v->dialog = 0;
		}
		return;
	}
	if (v != views && furniture_click(v, e, x, y, dirty)) return;
	if (v->bar && y >= bottom(v) && y < s->h - status_h(v) && x < s->w - 16) {
		if (x < scaled(23))
			action(v, F_PARENT);
		else
			action(v, F_GO);
		return;
	}
	if (v != views && x >= s->w - 16) {
		if (y < heading(v)+13)
			v->scroll--;
		else if (y >= s->h - 16 - DESK_GROW_SIZE)
			v->scroll++;
		else {
			int travel = s->h - heading(v)-45 - DESK_GROW_SIZE, max = limit(v);
			if (travel > 0 && max) {
				int thumb = heading(v)+13 + travel*v->scroll/max;
				if (y >= thumb && y < thumb+16) v->thumb = y-thumb+1;
				else v->scroll += y < thumb ? -page(v) : page(v);
			}
		}
		return;
	}
	if (v != views && y < heading(v)) return;
	int n = hit(v, x, y);
	int popup = e.code == 1 || (e.mods & DESK_MOD_CTRL);
	/* A selection changes only the new and previously selected cells.
	 * Repaint all intersecting icons in z order for free placement. */
	Rect changed = {0};
	if (n < 0 || (!(e.mods & DESK_MOD_SHIFT) && !v->items[n].selected))
		for (int k = 0; k < v->count; k++)
			if (v->items[k].selected) changed = rect_union(changed, cell(v, k));
	if (n < 0) {
		/* Empty space starts a selection rectangle; Shift and Command
		 * add to the selection. The server forwards plain moves. */
		if (!popup) {
			Rect cleared;
			marquee_start(v, e, x, y, &cleared);
			*dirty = rect_union(changed, cleared);
			context_extra = FC_MARQUEE;
		} else {
			*dirty = changed;
			select_one(v, -1);
		}
		v->last = -1;
		drag_image(v, -1);
		finder_context(v, e, n);
		context_extra = 0;
		return;
	}
	/* The disclosure triangle opens a list folder; Option opens all levels. */
	if (!popup && listing(v) && expandable(v, v->items + n)) {
		int tx = x - cell(v, n).x0 - v->items[n].depth * 12;
		if (tx >= 0 && tx < 13) {
			*dirty = (Rect){0};
			toggle_row(v, n, e.mods & DESK_MOD_ALT);
			return;
		}
	}
	if (!popup && v->last == n && e.time_ms - v->when < wm_click_ms(500)) {
		v->last = -1;
		int folder = S_ISDIR(v->items[n].st.st_mode);
		/* Command-double-click opens a folder in a new window. */
		if (e.mods & DESK_MOD_META) {
			new_window = 1;
			v->items[n].selected = 1;
		}
		/* Option-double-click opens a Mac application in the Bluebox. */
		char where[FIND_PATH];
		if ((e.mods & DESK_MOD_ALT) && routable(v, v->items + n, where)) route_once = 1;
		open_item(v, v->items + n);
		new_window = 0;
		route_once = 0;
		if (folder && !v->dialog) *dirty = (Rect){0};
		return;
	} else if (!popup && (e.mods & DESK_MOD_META)) {
		v->items[n].selected ^= 1;	/* Command-click toggles one item */
		v->anchor = n;
	} else if (!popup && (e.mods & DESK_MOD_SHIFT) && listing(v) && v->anchor >= 0 && v->anchor < v->count) {
		/* Shift-click selects the rows from the last click. */
		int a = v->anchor < n ? v->anchor : n, b = v->anchor < n ? n : v->anchor;
		for (int k = a; k <= b; k++)
			if (!v->items[k].selected) {
				v->items[k].selected = 1;
				changed = rect_union(changed, cell(v, k));
			}
	} else if (!popup && (e.mods & DESK_MOD_SHIFT))
		v->items[n].selected ^= 1;
	else if (!v->items[n].selected) {
		select_one(v, n);
		v->anchor = n;
	} else v->anchor = n;
	look_follow(v);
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
/* What the Finder looks at when nothing happens: an application just
 * installed, volumes mounted or media inserted, and changes to the
 * Applications folder and the open folders. */
static void idle_checks(void)
{
	struct stat st;
	reveal_installed();
	if (volumes_changed())
		for (View *v = views; v < views + WINDOWS; v++)
			if (v->win && (v == views || v->volume)) v->mounts_dirty = 1;
	if (!stat(APPS, &st) && (st.st_mtim.tv_sec != pins_time.tv_sec ||
				 st.st_mtim.tv_nsec != pins_time.tv_nsec))
		refresh_pins();
	for (View *v = views; v < views + WINDOWS; v++)
		if (v->win && !v->dialog && v->drag < 0) {
			if (v->mounts_dirty ||
			    (!stat(v->path, &st) && (st.st_mtim.tv_sec != v->modified.tv_sec ||
			     st.st_mtim.tv_nsec != v->modified.tv_nsec))) {
				scan(v);
				draw(v);
			}
		}
}

/* desk's quiet hint (server.c, update_quiet_hint): while a Mac is the
 * active window, the idle checks run every FINDER_QUIET_MS instead of
 * every 1.5 s. Each costs about 11 ms on a 16 MHz 68030, where a Mac
 * computing in front gained about 8% without them. The first event that
 * arrives once the hint has gone runs them at once, and so does the hint's
 * removal itself, which inotify reports (quiet_watch): then nothing waits
 * for the interval, which is 30 s (6 s without the watch; each wake of the
 * Finder took about 0.3% of a busy Mac's time, docs/background-wakes.md).
 * DESK_FINDER_QUIET_MS (1500 to 60000) sets the interval; 1500 ignores the
 * hint; /etc/desk/no-quiet-wakes keeps 6 s. */
#define FINDER_IDLE_MS 1500
static int finder_quiet_ms(void)
{
	static int ms = -1;
	if (ms < 0) {
		int dflt = quiet_wd >= 0 && access("/etc/desk/no-quiet-wakes", F_OK) ? 30000 : 6000;
		const char *s = getenv("DESK_FINDER_QUIET_MS");
		long n = s ? strtol(s, NULL, 10) : dflt;
		ms = n >= FINDER_IDLE_MS && n <= 60000 ? (int)n : dflt;
	}
	return ms;
}
/* Learn of the quiet hint's removal (index_event reads the events). */
static void quiet_watch(void)
{
#ifdef __linux__
	if (ix_watch >= 0)
		quiet_wd = inotify_add_watch(ix_watch, "/run/desk", IN_DELETE | IN_MOVED_FROM);
#endif
}
static int finder_quiet(void)
{
	return finder_quiet_ms() > FINDER_IDLE_MS && access("/run/desk/quiet", F_OK) == 0;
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
	label_colors();
	desk_appearance_events = 1;
	if (desk_connect(&conn, "Finder"))
		return 1;
	prefs_load();
	if (find_join(recents, home, ".recent") || find_join(searches, home, ".search"))
		return 1;
	patterns_init(&conn, home);
	mac_system_icons(stock_ids, stock, STOCK_COUNT);
	/* System 7.5 keeps only black-and-white generic folders; on colour
	 * screens draw our periwinkle System 7 folder instead. */
	if (stock[FOLDER_ICON] && gfx_screen_bits > 1 && monochrome(stock[FOLDER_ICON])) {
		free(stock[FOLDER_ICON]);
		stock[FOLDER_ICON] = NULL;
	}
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
	recent_update();
	index_init();
	quiet_watch();
	struct desk_event e;
	catalog_delay = mac_progress() ? 100 : 0;
	int idle_ms = 0, quiet = 0;
	for (;;) {
		int idle = quiet ? finder_quiet_ms() : FINDER_IDLE_MS;
		int timeout = catalog_delay ? catalog_delay : network.fd >= 0 ? 100 : idle;
		if (job.fd >= 0 && timeout > 100) timeout = 100;
		timeout = search_timeout(timeout);
		int rc = desk_next_event(&conn, &e, timeout);
		if (network.fd >= 0) network_poll();
		if (job.fd >= 0) {
			struct timespec ts;
			clock_gettime(CLOCK_MONOTONIC, &ts);
			job_poll(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
		}
		search_work();
		look_work();
		if (rc < 0)
			break;
		/* Back from a Mac: catch up on what the quiet interval let wait. */
		if ((rc > 0 || quiet_gone) && quiet && !finder_quiet()) {
			quiet = 0;
			idle_ms = 0;
			idle_checks();
		}
		quiet_gone = 0;
		if (rc == 2 || (!rc && timeout < 100 && !catalog_delay && network.fd < 0 && job.fd < 0))
			continue;	/* search work only */
		if (!rc) {
			catalog_delay = catalog_idle();
			/* Short icon timers must not starve or accelerate the usual
			 * directory and mount checks during a long catalog scan. */
			if (network.fd >= 0) continue;
			idle_ms += timeout;
			if (idle_ms < idle) continue;
			idle_ms = 0;
			idle_checks();
			quiet = finder_quiet();
			continue;
		}

		/* Treat keypad Enter as Return throughout Finder, including its
		 * dialogs and panels. MacBox gets the distinct physical key. */
		if (e.kind == DESK_EV_KEY && e.code == KEY_KPENTER) e.code = KEY_ENTER;
		if (e.kind == DESK_EV_APPEARANCE) {
			if (e.code & DESK_PREFS_APPLE_MENU) recent_update();
			/* Highlight or label colours changed: repaint every window. */
			label_colors();
			for (View *a = views; a < views + WINDOWS; a++)
				if (a->win) draw(a);
			continue;
		}
		if (job_event(e) || look_event(e) || prefs_event(e) || help_event(e)) continue;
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
		if (search_event(e)) continue;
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
			if (e.code == F_OPEN_RECENT) recent_open(v, e.value);
			else action(v, e.code);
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
				int travel = v->win->s.h - heading(v)-45 - DESK_GROW_SIZE;
				int delta = e.y - heading(v)-13 - (v->thumb-1);
				if (delta < 0) delta = 0;
				if (delta > travel) delta = travel;
				if (travel > 0) {
					int next = (delta*limit(v) + travel/2)/travel;
					if (v->scroll != next) {
						v->scroll = next;
						draw_region(v, (Rect){0, heading(v)-3, v->win->s.w, v->win->s.h});
					}
				}
			} else if (v->marquee) marquee_move(v, e);
			else spring_move(v, e);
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
