/* The desktop owns all writes. Launchers resolve the same validated
 * numeric values before choosing a snapshot or opening an overlay. */
#define _GNU_SOURCE
#include "boxsettings.h"
#include "bluebox_pref.h"
#include "settings.h"
#include "controls.h"
#include "deskc.h"
#include "finder.h"
#include "filedialog.h"
#include "scanners.h"
#ifndef SCANNER_ROOT		/* (test_boxsettings.c names a made-up /sys) */
#define SCANNER_ROOT ""
#endif
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <sys/wait.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

/* A host test (test_boxsettings.c) puts the folder in its work folder */
#ifndef DIRNAME
#define DIRNAME_PARENT "/var/lib"
#define DIRNAME DIRNAME_PARENT "/macbox-settings"
#define DIRNAME_OWNER 0
#endif
typedef struct {
	int ram, depth, shared, priority;
	int finder;	/* a private MacBox boots the Finder (docs/app-macs.md) */
} Options;
static int valid_key(const char *s)
{
	if (!strncmp(s, "i-", 2))
		return strlen(s + 2) == 16 && strspn(s + 2, "0123456789abcdef") == 16;
	return !strncmp(s, "p-", 2) && s[2] && s[2] != '-' && strlen(s + 2) <= 15 &&
	       strspn(s + 2, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_-") ==
		   strlen(s + 2);
}
static int valid_ram(int n) { return n >= 2 && n <= 128; }
static int valid_depth(int n) { return n == 8 || n == 16 || n == 32; }
int settings_directory(void)
{
	if (mkdir(DIRNAME_PARENT, 0755) && errno != EEXIST)
		return -1;
	if (mkdir(DIRNAME, 0700) && errno != EEXIST)
		return -1;
	int fd = open(DIRNAME, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	struct stat st;
	if (fd >= 0 && (fstat(fd, &st) || st.st_uid != (uid_t)(DIRNAME_OWNER) || (st.st_mode & 022))) {
		close(fd);
		return -1;
	}
	return fd;
}
static Options load(const char *name, int legacy)
{
	Options o = {.ram = legacy >= 4 && valid_ram(legacy) ? legacy : 0}, tmp = {0};
	int dir = settings_directory();
	if (dir < 0)
		return o;
	int fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	close(dir);
	if (fd < 0)
		return o;
	FILE *f = fdopen(fd, "r");
	if (!f) {
		close(fd);
		return o;
	}
	/* The original three numbers imply automatic or inherited priority. */
	if (fscanf(f, "%d %d %d %d %d", &tmp.ram, &tmp.depth, &tmp.shared, &tmp.priority, &tmp.finder) >= 3 &&
	    (!tmp.ram || valid_ram(tmp.ram)) && (!tmp.depth || valid_depth(tmp.depth)) &&
	    (tmp.shared == 0 || tmp.shared == 1)) {
		if (tmp.priority < BOX_AUTO || tmp.priority > BOX_FOREGROUND) tmp.priority = BOX_AUTO;
		if (tmp.finder != 1) tmp.finder = 0;
		o = tmp;
	}
	fclose(f);
	return o;
}
static int saved(const char *name)
{
	int dir = settings_directory();
	if (dir < 0)
		return 0;
	int ok = !faccessat(dir, name, F_OK, AT_SYMLINK_NOFOLLOW);
	close(dir);
	return ok;
}
/* Whether KEY runs in the Bluebox when nothing is saved for it: an
 * application in the Mac folder (an i- key, not the installer's) on a Mac
 * that prefers the Bluebox (bluebox_pref.h: a 68030 with room for both).
 * Profiles keep their own MacBox: the Bluebox may have no copy of their
 * application, and a snapshot starts them quickly. */
static int bluebox_default(const char *key)
{
	return !strncmp(key, "i-", 2) && strcmp(key, "i-0000000000000000") &&
	       bluebox_pref() == BLUEBOX_PREFERRED;
}
/* An application's settings, with that default when none are saved */
static Options load_app(unsigned uid, const char *key, int legacy)
{
	char file[48];
	snprintf(file, sizeof file, "%u-%s", uid, key);
	Options o = load(file, legacy);
	if (!saved(file) && bluebox_default(key))
		o.shared = 1;
	return o;
}
static int save(const char *name, Options o)
{
	char text[64];
	/* Older launchers read three or four numbers: add fields only when set */
	if (o.finder)
		snprintf(text, sizeof text, "%d %d %d %d 1\n", o.ram, o.depth, o.shared, o.priority);
	else
		snprintf(text, sizeof text, o.priority ? "%d %d %d %d\n" : "%d %d %d\n",
		         o.ram, o.depth, o.shared, o.priority);
	return settings_save(name, text);
}
static int host_mb(void)
{
	static int mb;
	if (!mb) {
		long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGESIZE);
		if (pages > 0 && size > 0) mb = (long long)pages * size / 1048576;
	}
	return mb;
}
static int automatic_priority(void)
{
	int mb = host_mb();
	return mb > 0 && mb <= 64 ? BOX_FOREGROUND : BOX_BALANCED;
}

/* A null instance resolves the system default. For a private MacBox,
 * return only an explicit override for this user's exact launch key. */
int box_priority(unsigned uid, const char *instance)
{
	if (!instance) {
		int value = load("defaults", 0).priority;
		return value ? value : automatic_priority();
	}
	char prefix[24], key[20], name[48];
	int n = snprintf(prefix, sizeof prefix, "app%u-", uid);
	if (!strncmp(instance, prefix, n)) {
		const char *app = instance + n, *end = strrchr(app, '-');
		if (!end || end - app > 15 || end[1] < '1' || end[1] > '9' || end[2])
			return BOX_AUTO;
		snprintf(key, sizeof key, "p-%.*s", (int)(end - app), app);
	} else {
		n = snprintf(prefix, sizeof prefix, "box%u-", uid);
		if (strncmp(instance, prefix, n) || strlen(instance+n) != 16) return BOX_AUTO;
		snprintf(key, sizeof key, "i-%.16s", instance+n);
	}
	if (!valid_key(key)) return BOX_AUTO;
	snprintf(name, sizeof name, "%u-%s", uid, key);
	return load(name, 0).priority;
}

static int automatic(int mb, int profile)
{
	if (mb <= 24)
		return profile < 4 ? profile : 4;
	if (mb <= 40)
		return profile < 6 ? profile : 6;
	if (mb <= 64)
		return profile < 8 ? profile : 8;
	if (mb <= 128)
		return profile < 16 ? profile : 16;
	return profile;
}
static int profile_mb(const char *key, int *minimum)
{
	*minimum = 4;
	if (!key || key[0] != 'p')
		return 48;
	char path[80], line[128];
	snprintf(path, sizeof path, "/etc/macbox/apps/%s", key + 2);
	int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
	struct stat st;
	if (fd < 0)
		return 8;
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_uid || (st.st_mode & 022)) {
		close(fd);
		return 8;
	}
	FILE *f = fdopen(fd, "r");
	if (!f) {
		close(fd);
		return 8;
	}
	int mb = 8;
	while (fgets(line, sizeof line, f)) {
		char set[32];
		if (sscanf(line, "#@set %31s", set) == 1 && !strcmp(set, "minimal"))
			*minimum = 2;
		sscanf(line, " ramsize %d", &mb);
	}
	fclose(f);
	if (mb > 1000)
		mb /= 1048576;
	return valid_ram(mb) && mb >= *minimum ? mb : 8;
}
static int current_depth(void)
{
	int n = 8;
	FILE *f = fopen("/run/desk/depth", "r");
	if (f) {
		if (fscanf(f, "%d", &n) != 1)
			n = 8;
		fclose(f);
	}
	return valid_depth(n) ? n : 8;
}
/* MacBox exposes indexed, RGB555 and xRGB screens. Packed desktop modes
 * use the indexed guest and DAFB's 24-bit mode uses a 32-bit pixel. */
int box_screen_depth(void)
{
	return gfx_screen_bits >= 24 ? 32 : gfx_screen_bits == 16 ? 16 : 8;
}
int box_depth(void)
{
	return load("defaults", 0).depth;
}
int box_set_depth(int depth)
{
	Options o = load("defaults", 0);
	o.depth = depth;
	return save("defaults", o);
}
/* SIZE describes the application's partition only. Budget separately for
 * the System heap, Toolbox and extensions. An explicit RAM choice wins. */
typedef struct { int preferred, minimum; } Partition;

static Partition parse_size(const char *text)
{
	Partition p = {0};
	char extra;
	if (text && strlen(text) <= 9 && sscanf(text, "%4d:%4d%c", &p.preferred, &p.minimum, &extra) == 2 &&
	    p.minimum > 0 && p.preferred >= p.minimum && p.preferred <= 2048)
		return p;
	return (Partition){0};
}

static Options resolve(Options o, Options defaults, int base, int floor, Partition p)
{
	if (!o.ram) o.ram = defaults.ram;
	if (!o.ram) {
		int host = host_mb();
		o.ram = automatic(host, base);
		if (p.minimum > 0 && p.preferred >= p.minimum) {
			int system = floor == 2 ? 1 : 4;
			int limit = host > 256 ? 128 : host / 2;
			int target = p.preferred + system;
			if (target < floor) target = floor;
			if (target > limit) target = limit;
			o.ram = target >= floor && target >= p.minimum + system ? target : 0;
		}
	}
	if (!o.depth)
		o.depth = defaults.depth ? defaults.depth : current_depth();
	return o;
}
/* The MacBox TT window (patch 0102, docs/quadra-mmu.md): when the kernel
 * reserved one at boot and no Mac holds it, the RAM size in MB that fills
 * it, else 0. Mac RAM starts at 0 and the window is logical = physical
 * at base..base+16 MB, so only a Mac larger than base reaches it; at
 * base + 14 MB the ROM (1 MB) and the PVSR area (64 KB) still fit. Below
 * base the Mac has ordinary pages, which it touches only where it writes.
 * With the window at 0 (macbox_tt=16M@0, patches 0185/0186) that is
 * 14 MB, all of it in the window. The kernel shows macbox_tt_size,
 * because base 0 is a real window; a kernel without that line has a
 * window only at a nonzero base.
 * MACBOX_TT=0 (exported by macbox-app and macbox-local from the kernel
 * command line or /run/macbox-switches) means macbox will not use the
 * window, so the Mac must get its ordinary size: with the window's 16 MB
 * reserved, a window-sized Mac in ordinary pages cannot be mapped. The
 * window at 0 is the exception: its 14 MB Mac fits in ordinary pages (the
 * block is not Linux memory, so nothing of Linux's was taken), and the
 * test plan compares the same 14 MB with and without the window. */
static int tt_window_mb(void)
{
	const char *sw = getenv("MACBOX_TT");
	int off = sw && !strcmp(sw, "0");
	FILE *f = fopen("/proc/m68k_atc", "r");
	if (!f)
		return 0;
	unsigned long base = 0, size = ~0ul;
	int owned = 1;
	char line[96];
	while (fgets(line, sizeof line, f)) {
		sscanf(line, "macbox_tt_base %lx", &base);
		sscanf(line, "macbox_tt_size %lu", &size);
		sscanf(line, "macbox_tt_owned %d", &owned);
	}
	fclose(f);
	if (size == ~0ul)
		size = base ? 16ul << 20 : 0;
	if (size != 16ul << 20 || owned || base & 0xffffff || base > (100ul << 20) ||
	    (off && base))
		return 0;
	return (int)(base >> 20) + 14;
}
int box_shared(unsigned uid, const char *key, int saved_only)
{
	if (!valid_key(key))
		return 0;
	if (saved_only) {
		char file[48];
		snprintf(file, sizeof file, "%u-%s", uid, key);
		return load(file, 0).shared;
	}
	return load_app(uid, key, 0).shared;
}
int box_resolve(int argc, char **argv)
{
	if ((argc != 4 && argc != 5) || getuid() || !valid_key(argv[2]))
		return 1;
	char file[48];
	snprintf(file, sizeof file, "%u-%s", (unsigned)strtoul(argv[1], NULL, 10), argv[2]);
	int min_mb;
	int mb = profile_mb(argv[2], &min_mb);
	Options app = load(file, atoi(argv[3]));
	if (app.ram < min_mb)
		app.ram = 0;
	Partition p = parse_size(argc == 5 ? argv[4] : NULL);
	Options defaults = load("defaults", 0);
	Options o = resolve(app, defaults, mb, min_mb, p);
	/* An application Mac on automatic size takes the free TT window, so
	 * its partition (at the top of RAM) runs without ATC misses. Not the
	 * installer's warm Mac (key 0), not a Mac given a size by hand. The
	 * third word "tt" says the size was set for the window: macbox-app
	 * and macbox-local then export MACBOX_TT_LOW=1, without which macbox
	 * leaves the window at 0 alone (any Mac of up to 14 MB would fit it,
	 * and the first one started would take it). */
	int tt = tt_window_mb(), for_tt = 0;
	if (o.ram && tt && !app.ram && !defaults.ram && p.minimum > 0 && o.ram <= tt &&
	    strcmp(argv[2], "i-0000000000000000")) {
		o.ram = tt;
		for_tt = 1;
	}
	if (!o.ram) {
		fprintf(stderr, "MacBox needs at least %d MB including System 7. Check MacBox Settings.\n",
			p.minimum + (min_mb == 2 ? 1 : 4));
		return 1;
	}
	printf(for_tt ? "%d %d tt\n" : "%d %d\n", o.ram, o.depth);
	return 0;
}
/* desk box-finder UID KEY (root, macbox-local): "finder" when this
 * private MacBox should boot the Finder, else "shell" */
int box_finder(int argc, char **argv)
{
	if (argc != 3 || getuid() || strncmp(argv[2], "i-", 2) || !valid_key(argv[2]))
		return 1;
	char file[48];
	snprintf(file, sizeof file, "%u-%s", (unsigned)strtoul(argv[1], NULL, 10), argv[2]);
	puts(load(file, 0).finder ? "finder" : "shell");
	return 0;
}
/* The scanner of a private MacBox (docs/scsi-passthrough.md): its SCSI
 * address in "UID-KEY-scanner", or "" for none. Not part of the numbers
 * in "UID-KEY", which older launchers read. */
static void scanner_load(const char *file, char *addr, size_t max)
{
	char name[64], text[32] = "";
	addr[0] = 0;
	snprintf(name, sizeof name, "%s-scanner", file);
	int dir = settings_directory();
	if (dir < 0)
		return;
	int fd = openat(dir, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	close(dir);
	if (fd < 0)
		return;
	ssize_t n = read(fd, text, sizeof text - 1);
	close(fd);
	text[n > 0 ? n : 0] = 0;
	text[strcspn(text, "\n")] = 0;
	if (scanner_addr_ok(text))
		snprintf(addr, max, "%.23s", text);
}
static int scanner_store(const char *file, const char *addr)
{
	char name[64], text[32];
	snprintf(name, sizeof name, "%s-scanner", file);
	snprintf(text, sizeof text, "%s\n", addr[0] ? addr : "none");
	return settings_save(name, text);
}
/* desk box-scanner UID KEY (root, macbox-local and macbox-app): the
 * macbox options that give this private MacBox its scanner, if one is
 * chosen and connected now ("--scsi4 /dev/sg1"), else nothing */
int box_scanner(int argc, char **argv)
{
	if (argc != 3 || getuid() || !valid_key(argv[2]))
		return 1;
	char file[48], addr[24];
	snprintf(file, sizeof file, "%u-%s", (unsigned)strtoul(argv[1], NULL, 10), argv[2]);
	if (load(file, 0).shared)
		return 0;
	scanner_load(file, addr, sizeof addr);
	if (!addr[0])
		return 0;
	Scanner list[SCANNERS_MAX];
	int n = scanner_list("", list, SCANNERS_MAX);
	for (int i = 0; i < n; i++)
		if (!strcmp(list[i].addr, addr)) {
			printf("--scsi%d /dev/sg%d\n", scanner_mac_id(list[i].target), list[i].sg);
			return 0;
		}
	fprintf(stderr, "MacBox: the scanner chosen in MacBox Settings (SCSI %s) is not connected\n", addr);
	return 0;
}
int box_request(int argc, char **argv)
{
	int route = !strcmp(argv[0], "box-route");
	/* box-route KEY [bluebox|private|saved]: where KEY's next launch
	 * runs. The word overrides its saved setting for this launch only
	 * (Open in Bluebox, Open in Own MacBox); "saved" ignores this Mac's
	 * default for an application with nothing saved (a staged copy);
	 * empty means as saved, else as this Mac prefers. */
	int once = route && argc == 3 ? !strcmp(argv[2], "bluebox") ? BOX_ROUTE_BLUEBOX
	                              : !strcmp(argv[2], "private") ? BOX_ROUTE_PRIVATE
	                              : !strcmp(argv[2], "saved") ? BOX_ROUTE_SAVED_ONLY : *argv[2] ? -1 : 0 : 0;
	if ((route ? argc != 2 && argc != 3 : argc != 5 && argc != 6) || !valid_key(argv[1]) || once < 0)
		return 1;
	DeskConn c;
	if (desk_connect(&c, "MacBox Settings"))
		return 1;
	struct desk_box_settings req = {.h = {route ? DESK_BOX_ROUTE : DESK_BOX_SETTINGS, sizeof req, 0}};
	strcpy(req.key, argv[1]);
	if (route) req.shareable = once;
	if (!route) {
		snprintf(req.name, sizeof req.name, "%s", argv[2]);
		Partition p = parse_size(argc == 6 ? argv[5] : NULL);
		req.preferred_mb = p.preferred;
		req.minimum_mb = p.minimum;
		req.legacy_ram = atoi(argv[3]);
		req.shareable = !strcmp(argv[4], "yes")      ? BOX_SHARE_YES
		              : !strcmp(argv[4], "staged") ? BOX_SHARE_STAGED : BOX_SHARE_NO;
	}
	if (send(c.fd, &req, sizeof req, MSG_NOSIGNAL) != sizeof req)
		return 1;
	if (!route)
		return 0;
	/* The desktop sends its preferences (DESK_PREFS) right after the
	 * welcome, and may send other messages before the answer. A recv
	 * into a header-sized buffer takes the start of a longer message,
	 * which is enough to skip it. */
	/* An older running desk drops a request it does not know without an
	 * answer; never block desk-local's launch for good on that. */
	struct timeval limit = {5, 0};
	setsockopt(c.fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
	struct desk_hdr reply;
	int skipped = 0;
	do {
		if (++skipped > 64)
			return 1;
		if (recv(c.fd, &reply, sizeof reply, 0) != sizeof reply)
			return 1;
	} while (reply.type != DESK_BOX_ROUTE && reply.type != DESK_ERROR);
	if (reply.type != DESK_BOX_ROUTE)
		return 1;
	puts(reply.win ? "main" : "private");
	return 0;
}

enum { W = 394, H0 = 262, FINDER_ROW = 28, SCANNER_ROW = 30 };
static int H = H0;	/* + SCANNER_ROW for an application, + FINDER_ROW for a private installation */
static Win *panel;
static Options edit;
static Partition partition;
static int prefer_bluebox;	/* set when the panel opens (box_open) */
static int personal, editable, can_share, typing, base, minimum, finder_row, scanner_row;
static char file[48], label[DESK_TITLE_LEN], digits[4];
static char previous[sizeof digits];
static int selected, undo, previous_typing;
static const char *error;
enum { PRIVATE = 1, SHARED, AUTOMATIC, CUSTOM, MEMORY, DEPTH, PRIORITY, SCANNER, FINDER, EXTENSIONS, RESET, CANCEL, SAVE,
       EXT_LIST, EXT_ADD, EXT_REMOVE, EXT_DONE, NCONTROLS };
static UiState ui;

/* Startup extensions of a private installation (docs/control-panels.md,
 * "Startup extensions"). The panel shows them in a second view of the
 * same window. /usr/bin/macbox-extensions reads and changes the System
 * Folder as the session's user: desk never parses HFS itself. */
#ifndef EXT_HELPER		/* (test_boxsettings.c names a stand-in) */
#define EXT_HELPER "/usr/bin/macbox-extensions"
#endif
enum { EXT_MAX = 64, EXT_ROWS = 6 };
typedef struct {
	char name[32];		/* the guest's name, MacRoman, as gfx_text draws it */
	char show[48];		/* in the + menu */
	char op;		/* '+' from the disabled folder, '=' from ~/Mac/Extensions */
	char hex[192];		/* the helper's name for it */
} ExtItem;
static ExtItem ext_on[EXT_MAX], ext_add[EXT_MAX];
static const char *ext_on_items[EXT_MAX], *ext_add_items[EXT_MAX];
static int ext_view, ext_non, ext_nadd, ext_sel = -1, ext_first, ext_failed, ext_bad;
static char ext_key[20], ext_note[120];
static Options defaults;

/* The Scanner row: None, each device that may be given, and the saved
 * one if it is not connected now (kept until another choice is saved) */
static Scanner scanners[SCANNERS_MAX];
static int nscanners, scanner_missing;
static char scanner_addr[24], scanner_saved[24];
static char scanner_text[SCANNERS_MAX + 2][64];
static const char *scanner_items[SCANNERS_MAX + 2];
static int scanner_count(void) { return 1 + nscanners + scanner_missing; }
static void scanners_refresh(void)
{
	nscanners = scanner_list(SCANNER_ROOT, scanners, SCANNERS_MAX);
	snprintf(scanner_text[0], sizeof scanner_text[0], "None");
	for (int i = 0; i < nscanners; i++)
		snprintf(scanner_text[1 + i], sizeof scanner_text[0], "%.40s (ID %d)",
		         scanners[i].name, scanners[i].target);
	scanner_missing = 0;
	if (scanner_addr[0]) {
		scanner_missing = 1;
		for (int i = 0; i < nscanners; i++)
			if (!strcmp(scanners[i].addr, scanner_addr)) scanner_missing = 0;
		unsigned h, c, t, l;
		if (scanner_missing && sscanf(scanner_addr, "%u:%u:%u:%u", &h, &c, &t, &l) == 4)
			snprintf(scanner_text[1 + nscanners], sizeof scanner_text[0],
			         "SCSI ID %u (not connected)", t);
	}
	for (int i = 0; i < scanner_count(); i++) scanner_items[i] = scanner_text[i];
}
static int scanner_value(void)
{
	if (!scanner_addr[0]) return 0;
	for (int i = 0; i < nscanners; i++)
		if (!strcmp(scanners[i].addr, scanner_addr)) return 1 + i;
	return 1 + nscanners;
}
static void scanner_choose(int value)
{
	if (value >= 1 && value <= nscanners)
		snprintf(scanner_addr, sizeof scanner_addr, "%s", scanners[value - 1].addr);
	else if (value == 0)
		scanner_addr[0] = 0;
	/* (the not-connected item keeps the saved address) */
	scanners_refresh();
}
static void panel_defaults(void)
{
	/* A redraw, including every motion in the depth menu, should never
	 * reopen the settings files. The panel refreshes on activation. */
	defaults = personal ? load("defaults", 0) : (Options){0};
	if (!defaults.depth) defaults.depth = box_screen_depth();
	if (!defaults.priority) defaults.priority = automatic_priority();
}
static const Rect memory_field = {240, 63, 289, 85};
static int memory_active(void)
{
	return editable && !edit.shared && ui.focus == MEMORY && !ui.popup && !ui.pressed;
}

/* The three-digit field has an end caret or a whole-value selection.
 * Stage an edit before changing the value, including any pasted suffix. */
static int memory_edit(const struct desk_event *e)
{
	if (!memory_active()) return 0;
	char next[sizeof digits];
	size_t len = selected ? 0 : strlen(digits);
	memcpy(next, digits, len);
	next[len] = 0;
	if (e->kind == DESK_EV_MENU) {
		switch (e->code) {
		case F_ALL:
			selected = !!digits[0];
			return 1;
		case F_UNDO:
			if (!undo) return 0;
			strcpy(digits, previous);
			typing = previous_typing;
			edit.ram = atoi(digits);
			undo = selected = 0;
			error = NULL;
			return 1;
		case F_CUT:
		case F_COPY:
		case F_CLEAR:
			if (!selected) return 0;
			if (e->code != F_CLEAR && plat_copy_text(digits, strlen(digits))) {
				error = "Could not copy the memory value.";
				return 1;
			}
			if (e->code == F_COPY) return 0;
			break;
		case F_PASTE: {
			size_t n;
			const uint8_t *text = plat_paste_text(&n);
			if (!text || !n) return 0;
			if (n < sizeof next - len) {
				memcpy(next + len, text, n);
				next[len + n] = 0;
				if (strspn(next, "0123456789") == len + n &&
				    valid_ram(atoi(next)) && atoi(next) >= minimum) break;
			}
			error = minimum == 2 ? "Paste a number from 2 to 128."
					     : "Paste a number from 4 to 128.";
			return 1;
		}
		default: return 0;
		}
	} else if (e->kind == DESK_EV_KEY && e->value &&
		   !(e->mods & (DESK_MOD_CTRL | DESK_MOD_ALT | DESK_MOD_META))) {
		if (e->ch == 8 && digits[0]) {
			if (len) next[len-1] = 0;
		} else if (e->ch >= '0' && e->ch <= '9' && len < sizeof next - 1) {
			next[len] = e->ch;
			next[len+1] = 0;
		} else return 0;
	} else return 0;
	strcpy(previous, digits);
	previous_typing = typing;
	undo = typing = 1;
	selected = 0;
	strcpy(digits, next);
	edit.ram = atoi(digits);
	error = NULL;
	return 1;
}

static int controls(UiControl *c)
{
	static const char *const labels[][4] = {
		{"Match desktop", "256 colors (8 bit)", "Thousands (16 bit)", "Millions (32 bit)"},
		{"Inherit", "256 colors (8 bit)", "Thousands (16 bit)", "Millions (32 bit)"}
	};
	static const char *const priorities[][3] = {
		{"Automatic", "Balanced", "Favor foreground"},
		{"Inherit", "Balanced", "Favor foreground"}
	};
	int n = 0, dim = editable ? 0 : UI_DISABLED;
	if (ext_view) {
		c[n++] = (UiControl){EXT_LIST, UI_LIST, rect_make(16, 64, W-32, EXT_ROWS*20+2), .value=ext_sel,
		                     .items=ext_on_items, .count=ext_non, .first=&ext_first};
		c[n++] = (UiControl){EXT_ADD, UI_POPUP, rect_make(16, 196, 48, 22), "+", -1,
		                     ext_failed ? UI_DISABLED : 0, .items=ext_add_items, .count=ext_nadd};
		c[n++] = (UiControl){EXT_REMOVE, UI_BUTTON, rect_make(72, 196, 36, 22), "-",
		                     .flags=ext_failed || ext_sel < 0 || ext_sel >= ext_non ? UI_DISABLED : 0};
		c[n++] = (UiControl){EXT_DONE, UI_BUTTON, rect_make(292, H-39, 84, 24), "Done", .flags=UI_DEFAULT};
		return n;
	}
	if (personal) {
		/* Run in: where the application starts when it is opened */
		c[n++] = (UiControl){PRIVATE, UI_RADIO, rect_make(102,30,128,20), "Its own MacBox",
		                     !edit.shared, .group=1};
		c[n++] = (UiControl){SHARED, UI_RADIO, rect_make(238,30,100,20), "Bluebox",
		                     edit.shared, can_share ? 0 : UI_DISABLED, .group=1};
	}
	int off = edit.shared ? UI_DISABLED : dim;
	c[n++] = (UiControl){AUTOMATIC, UI_RADIO, rect_make(102,64,108,20),
	                     personal ? "Inherit" : "Automatic", !edit.ram && !typing, off, .group=2};
	c[n++] = (UiControl){CUSTOM, UI_RADIO, rect_make(218,64,20,20), "", edit.ram || typing, off, .group=2};
	c[n++] = (UiControl){MEMORY, UI_FIELD, memory_field, .flags=off};
	c[n++] = (UiControl){DEPTH, UI_POPUP, rect_make(102,94,224,24),
	                     .value=edit.depth == 32 ? 3 : edit.depth == 16 ? 2 : !!edit.depth,
	                     .flags=off, .items=labels[personal], .count=4};
	c[n++] = (UiControl){PRIORITY, UI_POPUP, rect_make(102,124,224,24),
	                     .value=edit.priority, .flags=off, .items=priorities[personal], .count=3};
	int sy = scanner_row ? SCANNER_ROW : 0, dy = sy + (finder_row ? FINDER_ROW : 0);
	if (scanner_row)
		c[n++] = (UiControl){SCANNER, UI_POPUP, rect_make(102,154,224,24), .value=scanner_value(),
		                     .flags=off, .items=scanner_items, .count=scanner_count()};
	if (finder_row) {
		/* The extensions belong to the private disk: none with the main Mac */
		int bw = gfx_text_width("Extensions...", 1) + 24, bx = W - 16 - bw;
		c[n++] = (UiControl){FINDER, UI_CHECK, rect_make(102,154+sy,bx-8-102,20), "Start with the Finder",
		                     edit.finder, off};
		c[n++] = (UiControl){EXTENSIONS, UI_BUTTON, rect_make(bx,153+sy,bw,22), "Extensions...",
		                     .flags=edit.shared ? UI_DISABLED : 0};
	}
	c[n++] = (UiControl){RESET, UI_BUTTON, rect_make(16,223+dy,114,24),
	                     personal ? "Use Defaults" : "Reset", .flags=dim};
	c[n++] = (UiControl){CANCEL, UI_BUTTON, rect_make(198,223+dy,78,24), "Cancel"};
	c[n++] = (UiControl){SAVE, UI_BUTTON, rect_make(292,223+dy,84,24), "Save", .flags=dim | UI_DEFAULT};
	return n;
}
/* The disk macbox-local boots a private installation from: the fixed
 * base, or the second SCSI disk with finder-hfs on the command line */
static const char *ext_base(void)
{
#ifdef EXT_BASE
	return EXT_BASE;
#endif
	char cmd[1024] = "";
	FILE *f = fopen("/proc/cmdline", "re");
	if (f) {
		if (!fgets(cmd, sizeof cmd, f)) cmd[0] = 0;
		fclose(f);
	}
	for (char *p = cmd, *w; (w = strsep(&p, " \n"));)
		if (!strcmp(w, "finder-hfs")) return "/dev/sdb";
	return "/var/lib/macbox/appbase.dsk";
}

/* Run the helper with OP (apply) or without (list) and keep its output
 * in OUT. desk runs as root: the child opens the base read-only, as
 * macbox-local does, then becomes the session's user. Returns the
 * helper's exit status (docs: 2 running, 3 no disk, 4 refused), -1. */
static int ext_run(const char *op, char *out, size_t max)
{
	int p[2];
	out[0] = 0;
	if (pipe(p)) return -1;
	fcntl(p[0], F_SETFD, FD_CLOEXEC);
	fcntl(p[1], F_SETFD, FD_CLOEXEC);
	pid_t pid = fork();
	if (!pid) {
		int fd = open(ext_base(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
		if (fd < 0 || dup2(fd, 0) < 0 || dup2(p[1], 1) < 0 || dup2(p[1], 2) < 0 || plat_file_user())
			_exit(3);
		/* The helper runs as the user, who may trace it: it gets none
		 * of the desktop's descriptors, close-on-exec or not */
		for (int i = 3; i < 1024; i++) close(i);
		execl(EXT_HELPER, "macbox-extensions", op ? "apply" : "list", ext_key + 2, op, (char *)NULL);
		_exit(127);
	}
	close(p[1]);
	if (pid < 0) {
		close(p[0]);
		return -1;
	}
	/* A short wait: the helper reads a few catalog nodes. Never hold
	 * the desktop for good on a stuck disk. */
	size_t n = 0;
	for (;;) {
		struct pollfd pf = {p[0], POLLIN, 0};
		if (poll(&pf, 1, 30000) <= 0) {
			kill(pid, SIGKILL);
			break;
		}
		ssize_t got = read(p[0], out + n, max - 1 - n);
		if (got < 0 && errno == EINTR) continue;
		if (got <= 0) break;
		n += got;
		if (n == max - 1) break;
	}
	out[n] = 0;
	close(p[0]);
	int status;
	pid_t r;
	do r = waitpid(pid, &status, 0); while (r < 0 && errno == EINTR);
	return r == pid && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static int ext_unhex(const char *hex, char *out, size_t max)
{
	size_t n = strlen(hex);
	if (!n || n % 2 || n / 2 >= max) return -1;
	for (size_t i = 0; i < n; i += 2) {
		unsigned v;
		if (sscanf(hex + i, "%2x", &v) != 1 || !v) return -1;
		out[i / 2] = (char)v;
	}
	out[n / 2] = 0;
	return 0;
}

/* The helper's message for STATUS, or ours when it gave none */
static void ext_message(int status, const char *out)
{
	const char *m = strstr(out, "macbox-extensions: ");
	ext_bad = 1;
	if (status == 2)
		snprintf(ext_note, sizeof ext_note, "Quit %s to change its extensions.", label);
	else if (m) {
		snprintf(ext_note, sizeof ext_note, "%s", m + 19);
		ext_note[strcspn(ext_note, "\n")] = 0;
	} else
		snprintf(ext_note, sizeof ext_note, "Cannot read the extensions of this MacBox.");
}

static void ext_load(void)
{
	static char out[24576];
	ext_non = ext_nadd = 0;
	ext_failed = 1;
	int status = ext_run(NULL, out, sizeof out);
	if (status) {
		ext_message(status, out);
		ext_sel = -1;
		return;
	}
	ext_failed = 0;
	for (char *p = out, *line; (line = strsep(&p, "\n"));) {
		char kind[4], hex[sizeof ext_on[0].hex], type[9], creator[9], mac[65] = "", name[sizeof ext_on[0].name];
		int fields = sscanf(line, "%3s %191s %8s %8s %64s", kind, hex, type, creator, mac);
		int on = !strcmp(kind, "on"), off = !strcmp(kind, "off"), add = !strcmp(kind, "new");
		/* A file in ~/Mac/Extensions comes with the MacRoman name it gets */
		if (fields != (add ? 5 : 4) || !(on || off || add) ||
		    ext_unhex(add ? mac : hex, name, sizeof name)) continue;
		ExtItem *it = on ? (ext_non < EXT_MAX ? &ext_on[ext_non++] : NULL)
		                 : (ext_nadd < EXT_MAX ? &ext_add[ext_nadd++] : NULL);
		if (!it) continue;
		strcpy(it->hex, hex);
		it->op = on ? '-' : off ? '+' : '=';
		strcpy(it->name, name);
		snprintf(it->show, sizeof it->show, add ? "%s (Mac folder)" : "%s", name);
	}
	for (int i = 0; i < ext_non; i++) ext_on_items[i] = ext_on[i].name;
	for (int i = 0; i < ext_nadd; i++) ext_add_items[i] = ext_add[i].show;
	if (ext_sel >= ext_non) ext_sel = ext_non - 1;
	if (!ext_note[0]) {
		ext_bad = 0;
		snprintf(ext_note, sizeof ext_note, ext_non == 1 ? "1 extension loads at startup."
		                                                  : "%d extensions load at startup.", ext_non);
	}
}

static void ext_change(const ExtItem *it)
{
	static char out[2048];
	char op[sizeof it->hex + 1], name[sizeof it->name];
	snprintf(op, sizeof op, "%c%s", it->op, it->hex);
	strcpy(name, it->name);		/* (the list is read again below) */
	int added = it->op != '-';
	int status = ext_run(op, out, sizeof out);
	ext_bad = 0;
	if (status)
		ext_message(status, out);
	else
		snprintf(ext_note, sizeof ext_note, added ? "Added. It loads when %s next starts."
		                                          : "Removed. Restart %s to unload it.", label);
	ext_load();
	for (int i = 0; added && !status && i < ext_non; i++)
		if (!strcmp(ext_on[i].name, name)) ext_sel = i;
}

static void draw_ext(Surface *s)
{
	gfx_set_clip(s, rect_make(16, 0, W - 32, 26));
	gfx_text(s, 16, 19, label, C_BLACK, 1);
	gfx_set_clip(s, rect_make(0, 0, W, H));
	gfx_text(s, 16, 43, "Extensions this MacBox loads when it starts:", C_GRAY5, 0);
	gfx_hline(s, 16, W - 16, 56, C_GRAY3);
	gfx_set_clip(s, rect_make(116, 196, W - 132, 22));
	gfx_text(s, 116, 211, "Add from the System Folder or Mac/Extensions", C_GRAY5, 0);
	gfx_set_clip(s, rect_make(16, 226, W - 32, 22));
	gfx_text(s, 16, 240, ext_note, ext_bad ? C_RED : C_BLACK, 0);
	gfx_set_clip(s, rect_make(0, 0, W, H));
	UiControl c[NCONTROLS];
	int n = controls(c);
	ui_draw(s, &ui, c, n);
	wm_damage(panel, rect_make(0, 0, W, H));
}

static void ext_open(int on)
{
	ext_view = on;
	ui = (UiState){0};
	ext_note[0] = 0;
	ext_sel = -1;
	ext_first = 0;
	if (on) {
		ext_load();
		ui.focus = EXT_LIST;
	}
}

static void draw(void)
{
	Surface s;
	surface_init(&s, panel->buf, W, H, W);
	gfx_fill(&s, rect_make(0, 0, W, H), C_WHITE);
	if (ext_view) {
		draw_ext(&s);
		return;
	}
	char line[100];
	gfx_set_clip(&s, rect_make(16, 0, W - 32, 26));
	gfx_text(&s, 16, 19, personal ? label : "MacBox defaults", C_BLACK, 1);
	gfx_set_clip(&s, rect_make(0, 0, W, H));
	if (!personal) {
		snprintf(line, sizeof line, "Linux sees %d MB of physical memory.", host_mb());
		gfx_text(&s, 16, 43, line, C_GRAY5, 0);
	} else
		gfx_text(&s, 16, 44, "Run in", C_BLACK, 1);
	gfx_hline(&s, 16, W - 16, 56, C_GRAY3);
	int ink = edit.shared || !editable ? C_GRAY4 : C_BLACK;
	gfx_text(&s, 16, 78, "Memory", ink, 1);
	UiControl c[NCONTROLS];
	int n = controls(c);
	Rect r = memory_field;
	int active = memory_active();
	if (!active) selected = 0;
	gfx_frame(&s, r, active ? C_BLUE : ink);
	if (active) gfx_frame(&s, rect_inset(r, 1), C_BLUE);
	if (!typing) {
		if (edit.ram) snprintf(digits, sizeof digits, "%d", edit.ram);
		else digits[0] = 0;
	}
	panel->edit_mask = active ? DESK_EDIT_PASTE | (undo ? DESK_EDIT_UNDO : 0) |
		(digits[0] ? DESK_EDIT_ALL : 0) |
		(selected ? DESK_EDIT_CUT | DESK_EDIT_COPY | DESK_EDIT_CLEAR : 0) : 0;
	int end = gfx_text(&s, 248, 78, digits, ink, 1);
	if (selected) gfx_invert(&s, (Rect){248, 66, end, 82});
	else if (active) gfx_vline(&s, end, 67, 81, C_BLACK);
	gfx_text(&s, 296, 78, "MB", ink, 0);
	gfx_text(&s, 16, 110, "Color depth", ink, 1);
	gfx_text(&s, 16, 140, "CPU priority", ink, 1);
	int sy = scanner_row ? SCANNER_ROW : 0, dy = sy + (finder_row ? FINDER_ROW : 0);
	if (scanner_row)
		gfx_text(&s, 16, 170, "SCSI device", ink, 1);
	if (finder_row)
		gfx_text(&s, 16, 168 + sy, "System", ink, 1);
	gfx_hline(&s, 16, W - 16, 154 + dy, C_GRAY3);
	Options eff = resolve(edit, defaults, base, minimum, partition);
	if (edit.shared) {
		gfx_text(&s, 16, 172 + dy, "Starts at once, with the Bluebox's RAM and files.", C_BLACK, 1);
		gfx_text(&s, 16, 189 + dy, "A crash in it can quit the other apps in the Bluebox.", C_BLACK, 0);
	} else {
		if (!eff.ram)
			snprintf(line, sizeof line, "Minimum exceeds automatic memory budget.");
		else if (!personal && !edit.ram)
			snprintf(line, sizeof line, "Automatic by application, %d-bit color",
				 eff.depth);
		else
			snprintf(line, sizeof line, "Next launch   %d MB, %d-bit color", eff.ram, eff.depth);
		gfx_text(&s, 16, 172 + dy, line, C_BLACK, 1);
		snprintf(line, sizeof line, "App partition: %d MB preferred, %d MB minimum",
			 partition.preferred, partition.minimum);
		gfx_text(&s, 16, 189 + dy,
			 partition.minimum ? line :
			 personal && !can_share ? "Installed on its own disk: copy it to Mac for the Bluebox."
			 : minimum == 2		? "Experimental minimum of 2 MB for this system."
						: "Enter 4 to 128 MB. Quit the app before relaunching.",
			 C_BLACK, 0);
	}
	int priority = edit.priority ? edit.priority : defaults.priority;
	const char *note = error		     ? error
			   : !editable		     ? "Administrator access required."
			   : edit.shared	     ? "Opens inside the Bluebox window."
			   : scanner_row && scanner_missing && scanner_value() == 1 + nscanners
						     ? "Switch the SCSI device on before Linux starts."
			   : edit.finder	     ? "The Finder starts first: slower, uses more memory."
			   : eff.ram > host_mb() / 2 ? "Warning: this uses over half of Linux memory."
			   : personal && can_share && prefer_bluebox
						     ? "On this Mac, apps start faster in the Bluebox."
			   : priority == BOX_FOREGROUND ? "Save to favor the front MacBox immediately."
						     : "Save to apply balanced priority immediately.";
	gfx_text(&s, 16, 210 + dy, note, error ? C_RED : C_GRAY5, 0);
	ui_draw(&s, &ui, c, n);
	wm_damage(panel, rect_make(0, 0, W, H));
}
void box_open(unsigned uid, const struct desk_box_settings *req, int admin)
{
	if (req && !valid_key(req->key))
		return;
	if (panel) {
		wm_select(panel);
		return;
	}
	/* Installed applications and local copies (i- keys) run in a private
	 * Mac that can start without the Finder; let the user keep it */
	finder_row = req && req->key[0] == 'i';
	/* A private MacBox can be given a scanner; the Bluebox's is set in
	 * /etc/macbox/prefs (docs/scsi-passthrough.md) */
	scanner_row = req != NULL;
	ext_view = 0;
	snprintf(ext_key, sizeof ext_key, "%s", finder_row ? req->key : "");
	H = H0 + (scanner_row ? SCANNER_ROW : 0) + (finder_row ? FINDER_ROW : 0);
	uint8_t *buf = calloc(W, H);
	if (!buf)
		return;
	panel = wm_create(W, H, (wm_screen->w - W) / 2, wm_screen->h < 380 ? 40 : 66, req ? "MacBox Settings" : "MacBox", 0, buf, W,
			  NULL, WK_BOX);
	if (!panel) {
		free(buf);
		return;
	}
	partition = req ? (Partition){req->preferred_mb, req->minimum_mb} : (Partition){0};
	personal = req != NULL;
	ui = (UiState){0};
	editable = personal || admin;
	typing = undo = selected = 0;
	error = NULL;
	panel_defaults();
	/* Where the default is the Bluebox (load_app): the hint, Use Defaults.
	 * Not for a staged copy, whose launch runs as saved (desk-local). */
	prefer_bluebox = req && req->shareable != BOX_SHARE_STAGED && bluebox_default(req->key);
	if (req) {
		snprintf(file, sizeof file, "%u-%s", uid, req->key);
		snprintf(label, sizeof label, "%s", req->name);
		can_share = req->key[0] == 'p' || req->shareable;
		base = profile_mb(req->key, &minimum);
	} else {
		strcpy(file, "defaults");
		base = 48;
		minimum = 4;
	}
	edit = !req ? load(file, 0)
	     : prefer_bluebox ? load_app(uid, req->key, req->legacy_ram) : load(file, req->legacy_ram);
	if (req)
		scanner_load(file, scanner_saved, sizeof scanner_saved);
	else
		scanner_saved[0] = 0;
	snprintf(scanner_addr, sizeof scanner_addr, "%s", scanner_saved);
	scanners_refresh();
	if (edit.ram < minimum)
		edit.ram = 0;
	if (!can_share)
		edit.shared = 0;
	draw();
}
static void dismiss(void)
{
	Win *w = panel;
	panel = NULL;
	wm_free_server_window(w);
}
void box_event(Win *w, struct desk_event *e)
{
	if (!panel || panel != w)
		return;
	if (e->kind == DESK_EV_ACTIVATE && personal) {
		panel_defaults();
		scanners_refresh();	/* a scanner switched on or off meanwhile */
		/* The Mac may have quit while another window was in front */
		if (ext_view) {
			ext_note[0] = 0;
			ext_load();
		}
		draw();
		return;
	}
	if (e->kind == DESK_EV_CLOSE) {
		panel = NULL;
		return;
	}
	UiControl c[NCONTROLS];
	int n = controls(c);
	UiState before = ui;
	int hit = ui_event(&ui, c, n, rect_make(0,0,W,H), e);
	if (hit < 0 && ui.popup && ui.popup == before.popup) {
		Surface s;
		surface_init(&s, panel->buf, W, H, W);
		Rect dirty = ui_update_popup(&s, &before, &ui, c, n);
		if (!rect_empty(dirty)) wm_damage(panel, dirty);
		return;
	}
	if (ext_view) {
		int key = !hit && e->kind == DESK_EV_KEY && e->value == 1 ? e->ch : 0;
		if (hit == EXT_DONE || key == 27)
			ext_open(0);
		else if (hit == EXT_LIST)
			ext_sel = ui.value;
		else if (hit == EXT_ADD && ui.value >= 0 && ui.value < ext_nadd)
			ext_change(&ext_add[ui.value]);
		else if ((hit == EXT_REMOVE || key == 8 || key == 127) &&
		         !ext_failed && ext_sel >= 0 && ext_sel < ext_non)
			ext_change(&ext_on[ext_sel]);
		else if (!hit)
			return;
		draw();
		return;
	}
	if (hit == CANCEL || (!hit && e->kind == DESK_EV_KEY && e->value == 1 && e->ch == 27)) {
		dismiss();
		return;
	}
	if (!hit && !memory_edit(e)) return;
	if (e->kind == DESK_EV_MOUSE_DOWN) selected = 0;
	if (hit == SHARED || hit == AUTOMATIC || hit == RESET) undo = 0;
	if (hit > 0) error = NULL;
	switch (hit) {
	case PRIVATE: edit.shared = 0; break;
	case SHARED:
		edit.shared = 1;
		typing = 0;
		if (!valid_ram(edit.ram) || edit.ram < minimum) edit.ram = 0;
		break;
	case AUTOMATIC:
		edit.ram = typing = 0;
		break;
	case CUSTOM:
		ui.focus = MEMORY;
		if (!edit.ram) { typing = 1; digits[0] = 0; }
		break;
	case DEPTH: edit.depth = ui.value ? 8 << (ui.value-1) : 0; break;
	case PRIORITY: edit.priority = ui.value; break;
	case SCANNER: scanner_choose(ui.value); break;
	case FINDER: edit.finder = ui.value; break;
	case EXTENSIONS:
		ext_open(1);
		break;
	case RESET:
		edit = (Options){.shared = prefer_bluebox && can_share};
		typing = 0;
		scanner_choose(0);
		break;
	case SAVE:
		if (typing && (edit.ram < minimum || !valid_ram(edit.ram)))
			error = minimum == 2 ? "Choose 2 to 128 MB or the default."
					     : "Choose 4 to 128 MB or the default.";
		else if (save(file, edit) ||
		         (scanner_row && strcmp(scanner_addr, scanner_saved) && scanner_store(file, scanner_addr)))
			error = "Cannot save settings. Check the system disk.";
		else {
			if (!personal)
				box_publish_depth(edit.depth);
			box_priority_changed();
			dismiss();
			return;
		}
	}
	draw();
}
