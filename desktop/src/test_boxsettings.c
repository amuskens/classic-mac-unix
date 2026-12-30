/*
 * test_boxsettings.c - host test of MacBox Settings' startup extensions
 * (docs/control-panels.md, "Startup extensions"). Drives the panel of
 * boxsettings.c with clicks and keys; a shell script stands in for
 * macbox-extensions (macbox/extensions/test.sh tests the real one) and
 * keeps its list in a folder. Writes PPM screenshots.
 *
 *   make -C desktop test
 */
static char scanner_root[256];
#define SCANNER_ROOT scanner_root
static char macbox_env[300] = "/nonexistent/macbox.env";	/* S05machine's, made up below */
#define MACBOX_ENV macbox_env
/* The settings folder, in the work folder (made below) instead of
 * /var/lib, owned by this user instead of root */
static char settings_parent[300] = "/nonexistent", settings_dir[320] = "/nonexistent/settings";
#define DIRNAME_PARENT settings_parent
#define DIRNAME settings_dir
#define DIRNAME_OWNER getuid()
#include "boxsettings.c"
#include <sys/stat.h>

/* What boxsettings.c needs from the rest of the desktop */
static Surface screen = {.w = 640, .h = 480};
Surface *wm_screen = &screen;
static Win window;
static int damaged, freed;
Win *wm_create(int w, int h, int x, int y, const char *title, int flags, uint8_t *buf, int stride,
               struct Client *cl, int kind)
{
	(void)w; (void)h; (void)x; (void)y; (void)flags; (void)stride; (void)cl;
	memset(&window, 0, sizeof window);
	snprintf(window.title, sizeof window.title, "%s", title);
	window.kind = kind;
	window.buf = buf;
	return &window;
}
void wm_damage(Win *w, Rect r) { (void)w; (void)r; damaged++; }
void wm_select(Win *w) { (void)w; }
void wm_free_server_window(Win *w) { (void)w; freed++; }
int desk_connect(DeskConn *c, const char *name) { (void)c; (void)name; return -1; }
int plat_copy_text(const char *t, size_t n) { (void)t; (void)n; return 0; }
const uint8_t *plat_paste_text(size_t *n) { *n = 0; return NULL; }
int plat_file_user(void) { return 0; }
void box_publish_depth(unsigned depth) { (void)depth; }
void box_priority_changed(void) {}

static const char *state;
static int fails;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL: " __VA_ARGS__); printf("\n"); fails++; } } while (0)

/* The stand-in: "list" prints STATE/list, "apply KEY OP" changes it as
 * the real helper would and records each call in STATE/calls */
static const char fake[] =
	"#!/bin/sh\n"
	"s=$EXT_FAKE_STATE\n"
	"echo \"$*\" >> $s/calls\n"
	"[ -e $s/running ] && { echo 'macbox-extensions: The MacBox is running.' >&2; exit 2; }\n"
	"[ \"$1\" = list ] && { cat $s/list; exit 0; }\n"
	"op=$(printf %s \"$3\" | cut -c1) hex=$(printf %s \"$3\" | cut -c2-)\n"
	"[ -e $s/refuse ] && { echo 'macbox-extensions: An extension of that name is already in the other folder.' >&2; exit 4; }\n"
	"case $op in\n"
	"-) sed -i.bak \"s/^on $hex /off $hex /\" $s/list;;\n"
	"+) sed -i.bak \"s/^off $hex /on $hex /\" $s/list;;\n"
	"=) awk -v h=$hex '$1 == \"new\" && $2 == h { print \"on \" $5 \" \" $3 \" \" $4; next } { print }' $s/list > $s/l2 && mv $s/l2 $s/list;;\n"
	"esac\n";

static void put(const char *name, const char *text)
{
	char path[512];
	snprintf(path, sizeof path, "%s/%s", state, name);
	FILE *f = fopen(path, "w");
	fputs(text, f);
	fclose(f);
}
static int called(const char *text)
{
	char path[512], line[256];
	snprintf(path, sizeof path, "%s/calls", state);
	FILE *f = fopen(path, "r");
	int found = 0;
	while (f && fgets(line, sizeof line, f)) found |= !strncmp(line, text, strlen(text));
	if (f) fclose(f);
	return found;
}
static void shot(const char *dir, const char *name)
{
	char path[512];
	snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
	FILE *f = fopen(path, "wb");
	fprintf(f, "P6\n%d %d\n255\n", W, H);
	for (int i = 0; i < W * H; i++) fwrite(desk_palette[window.buf[i]], 3, 1, f);
	fclose(f);
	printf("wrote %s\n", path);
}
static void event(int kind, int x, int y, int ch)
{
	struct desk_event e = {.kind = kind, .x = x, .y = y, .value = 1, .ch = ch};
	box_event(&window, &e);
}
static void key(int code)
{
	struct desk_event e = {.kind = DESK_EV_KEY, .code = code, .value = 1};
	box_event(&window, &e);
}
static void click(int x, int y)
{
	event(DESK_EV_MOUSE_DOWN, x, y, 0);
	event(DESK_EV_MOUSE_UP, x, y, 0);
}
static int named(const ExtItem *a, int n, const char *name)
{
	for (int i = 0; i < n; i++)
		if (!strcmp(a[i].name, name)) return i;
	return -1;
}

int main(int argc, char **argv)
{
	const char *dir = argc > 1 ? argv[1] : ".";
	char tmp[] = "/tmp/boxsettings-XXXXXX";
	state = mkdtemp(tmp);
	setenv("EXT_FAKE_STATE", state, 1);
	FILE *f = fopen(EXT_HELPER, "w");
	if (!state || !f) { printf("FAIL: no work folder\n"); return 1; }
	fputs(fake, f);
	fclose(f);
	chmod(EXT_HELPER, 0755);
	palette_init();
	/* Alpha, Beta on; Gamma and "Café" (MacRoman 8e) off; "New Ext" in ~/Mac/Extensions */
	put("list", "on 416c706861 494e4954 74657374\n"
	            "on 42657461 73686c62 74657374\n"
	            "off 47616d6d61 494e4954 74657374\n"
	            "off 4361668e 494e4954 74657374\n"
	            "new 4e657720457874 494e4954 6e657778 4e657720457874\n"
	            "junk line\n");
	struct desk_box_settings req = {.legacy_ram = 0, .shareable = 1};
	strcpy(req.key, "i-0123456789abcdef");
	strcpy(req.name, "SimpleText");
	box_open(501, &req, 0);
	CHECK(panel && H == H0 + SCANNER_ROW + FINDER_ROW, "a private installation's panel opens with its Scanner and System rows");
	shot(dir, "box-01-settings");

	/* A shared Mac has no private System Folder */
	UiControl c[NCONTROLS];
	int n = controls(c), button = -1;
	for (int i = 0; i < n; i++) if (c[i].id == EXTENSIONS) button = i;
	CHECK(button >= 0 && !(c[button].flags & UI_DISABLED), "Extensions... is offered");
	CHECK(c[button].r.x1 == W - 16 && c[button].r.x0 > 102 + 150, "Extensions... sits right of the Finder box");
	edit.shared = 1;
	n = controls(c);
	CHECK(c[button].flags & UI_DISABLED, "Extensions... is dimmed for the main Mac");
	edit.shared = 0;
	Rect b = c[button].r;

	click((b.x0 + b.x1) / 2, (b.y0 + b.y1) / 2);
	CHECK(ext_view, "Extensions... opens the list");
	CHECK(called("list 0123456789abcdef"), "the helper lists this installation");
	CHECK(ext_non == 2 && !strcmp(ext_on[0].name, "Alpha") && !strcmp(ext_on[1].name, "Beta"), "two load: %d", ext_non);
	CHECK(ext_nadd == 3 && named(ext_add, ext_nadd, "Caf\x8e") >= 0 &&
	      !strcmp(ext_add[named(ext_add, ext_nadd, "New Ext")].show, "New Ext (Mac folder)"), "three can be added");
	CHECK(!strcmp(ext_note, "2 extensions load at startup."), "the count: %s", ext_note);
	n = controls(c);
	CHECK(c[2].id == EXT_REMOVE && c[2].flags & UI_DISABLED, "- waits for a selection");
	shot(dir, "box-02-extensions");

	/* Select Alpha, then - */
	click(60, 64 + 10);
	CHECK(ext_sel == 0, "a click selects a row");
	click(72 + 18, 196 + 11);
	CHECK(called("apply 0123456789abcdef -416c706861"), "- disables the selected one");
	CHECK(ext_non == 1 && !strcmp(ext_on[0].name, "Beta") && named(ext_add, ext_nadd, "Alpha") >= 0,
	      "Alpha moves to the + menu");
	CHECK(strstr(ext_note, "Restart SimpleText") && !ext_bad, "the note says when: %s", ext_note);

	/* + opens a menu of what can be added; choose "New Ext" */
	click(30, 207);
	CHECK(ui.popup == EXT_ADD, "+ opens its menu");
	shot(dir, "box-03-add-menu");
	for (int row = named(ext_add, ext_nadd, "New Ext"); row > 0; row--) key(108);	/* down */
	key(28);	/* Return */
	CHECK(called("apply 0123456789abcdef =4e657720457874"), "a Linux extension is copied in");
	CHECK(named(ext_on, ext_non, "New Ext") >= 0 && ext_sel == named(ext_on, ext_non, "New Ext"),
	      "it loads now, and is selected");
	CHECK(strstr(ext_note, "Added") != NULL, "added: %s", ext_note);
	shot(dir, "box-04-added");

	/* Delete removes the selection too */
	event(DESK_EV_KEY, 0, 0, 8);
	CHECK(named(ext_on, ext_non, "New Ext") < 0, "Delete disables the selected one");

	/* A refusal shows the helper's reason in red and keeps the list */
	put("refuse", "");
	ext_sel = 0;
	event(DESK_EV_KEY, 0, 0, 8);
	CHECK(ext_bad && strstr(ext_note, "already in the other folder") && ext_non == 1, "refused: %s", ext_note);
	shot(dir, "box-05-refused");
	char gone[512];
	snprintf(gone, sizeof gone, "%s/refuse", state);
	unlink(gone);

	/* Running: nothing to change until it quits */
	put("running", "");
	event(DESK_EV_ACTIVATE, 0, 0, 0);
	n = controls(c);
	CHECK(ext_failed && !ext_non && strstr(ext_note, "Quit SimpleText"), "a running Mac: %s", ext_note);
	CHECK(c[1].flags & UI_DISABLED && c[2].flags & UI_DISABLED, "+ and - are dimmed");
	shot(dir, "box-06-running");
	snprintf(gone, sizeof gone, "%s/running", state);
	unlink(gone);
	event(DESK_EV_ACTIVATE, 0, 0, 0);
	CHECK(!ext_failed && ext_non == 1, "it comes back when the Mac has quit");

	/* Escape and Done go back to the settings, not out of the window */
	event(DESK_EV_KEY, 0, 0, 27);
	CHECK(!ext_view && panel && !freed, "Escape returns to the settings");
	click((b.x0 + b.x1) / 2, (b.y0 + b.y1) / 2);
	click(292 + 42, H - 39 + 12);
	CHECK(!ext_view && panel && !freed, "Done returns to the settings");

	/* Profiles and the system defaults have no private System Folder */
	dismiss();
	strcpy(req.key, "p-SimpleText");
	box_open(501, &req, 0);
	n = controls(c);
	int any = 0;
	for (int i = 0; i < n; i++) any |= c[i].id == EXTENSIONS;
	CHECK(!any && H == H0 + SCANNER_ROW, "a profile has no extensions button");

	/* The Scanner row lists what macbox would be given (test_scanners.c
	 * checks the list itself): None, then the scanner */
	char sys[1200];
	snprintf(scanner_root, sizeof scanner_root, "%s/root", state);
	snprintf(sys, sizeof sys,
	         "set -e; d='%s/sys/class/scsi_generic'; t='%s/sys/devices/host0/target0:0:4/0:0:4:0'; "
	         "mkdir -p \"$d/sg1\" \"$t\"; ln -s ../../../devices/host0/target0:0:4/0:0:4:0 \"$d/sg1/device\"; "
	         "echo 6 > \"$t/type\"; echo 'EPSON   ' > \"$t/vendor\"; echo 'Perfection636   ' > \"$t/model\"",
	         scanner_root, scanner_root);
	CHECK(!system(sys), "a made-up /sys");
	event(DESK_EV_ACTIVATE, 0, 0, 0);
	n = controls(c);
	int row = -1;
	for (int i = 0; i < n; i++) if (c[i].id == SCANNER) row = i;
	CHECK(row >= 0 && c[row].count == 2 && c[row].value == 0, "None and one scanner");
	CHECK(row >= 0 && !strcmp(c[row].items[1], "EPSON Perfection636 (ID 4)"), "named: %s",
	      row >= 0 ? c[row].items[1] : "");
	scanner_choose(1);
	CHECK(!strcmp(scanner_addr, "0:0:4:0") && scanner_value() == 1, "choosing it keeps its SCSI address");
	draw();
	shot(dir, "box-07-scanner");
	/* Switched off: the choice stays, shown as not connected */
	snprintf(sys, sizeof sys, "rm -rf '%s/sys'", scanner_root);
	CHECK(!system(sys), "the scanner goes");
	event(DESK_EV_ACTIVATE, 0, 0, 0);
	n = controls(c);
	CHECK(c[row].count == 2 && c[row].value == 1 && !strcmp(c[row].items[1], "SCSI ID 4 (not connected)"),
	      "kept while off: %s", c[row].items[c[row].value]);
	edit.shared = 1;
	n = controls(c);
	CHECK(c[row].flags & UI_DISABLED, "the Bluebox's apps have no scanner of their own");
	edit.shared = 0;
	click(16 + 57, 223 + SCANNER_ROW + 12);	/* Use Defaults */
	CHECK(!scanner_addr[0], "Use Defaults chooses None");
	dismiss();

	/* Where an application runs with nothing saved (bluebox_pref.h): the
	 * Bluebox on a 68030 with room for the Bluebox and app Macs together,
	 * for an application in the Mac folder only, and only while nothing is
	 * saved for it. The settings folder is made in the work folder from
	 * here on, so a saved setting can be tested too. */
	static const struct { const char *env; int mac_folder, profile; const char *what; } machines[] = {
		{NULL, 0, 0, "without S05machine's file"},
		{"COPLAND_CPU=040\nCOPLAND_CONSOLE_RAM=\nCOPLAND_MEM_TIER=normal\nCOPLAND_MEM_MB=60\n", 0, 0,
		 "a 68040 with RAM to spare"},
		{"COPLAND_CPU=030\nCOPLAND_CONSOLE_RAM=\nCOPLAND_MEM_TIER=normal\nCOPLAND_MEM_MB=28\n", 1, 0, "a 68030"},
		{"COPLAND_CPU=040\nCOPLAND_CONSOLE_RAM=4\nCOPLAND_MEM_TIER=small\nCOPLAND_MEM_MB=16\n", 0, 0,
		 "a 68040 with 13 to 24 MB"},
		{"COPLAND_CPU=030\nCOPLAND_CONSOLE_RAM=4\nCOPLAND_MEM_TIER=small\nCOPLAND_MEM_MB=16\n", 0, 0,
		 "a 68030 with 13 to 24 MB (the Bluebox or app Macs, not both)"},
		{"COPLAND_CPU=030\nCOPLAND_CONSOLE_RAM=0\nCOPLAND_MEM_TIER=tiny\nCOPLAND_MEM_MB=12\n", 0, 0,
		 "a 68030 with no Bluebox"},
		{"COPLAND_CPU=030\nCOPLAND_CONSOLE_RAM=\nCOPLAND_MEM_TIER=normal\nCOPLAND_MEM_MB=\n", 0, 0,
		 "a 68030 whose memory size is unknown"},
		{"COPLAND_CPU=030\nCOPLAND_CONSOLE_RAM=\nCOPLAND_MEM_TIER=normal\n", 0, 0,
		 "a 68030 with an older boot script (no memory size)"},
	};
	snprintf(macbox_env, sizeof macbox_env, "%s/macbox.env", state);
	snprintf(settings_parent, sizeof settings_parent, "%s", state);
	snprintf(settings_dir, sizeof settings_dir, "%s/settings", state);
	char saved_file[400];
	snprintf(saved_file, sizeof saved_file, "%s/501-i-0123456789abcdef", settings_dir);
	unlink(saved_file);
	for (unsigned m = 0; m < sizeof machines / sizeof *machines; m++) {
		unlink(macbox_env);
		if (machines[m].env) {
			FILE *e = fopen(macbox_env, "w");
			if (e) { fputs(machines[m].env, e); fclose(e); }
		}
		CHECK(!box_shared(501, "i-0123456789abcdef", 1), "%s: a staged copy runs as saved", machines[m].what);
		CHECK(box_shared(501, "i-0123456789abcdef", 0) == machines[m].mac_folder,
		      "%s: an application in the Mac folder runs %s", machines[m].what,
		      machines[m].mac_folder ? "in the Bluebox" : "in its own MacBox");
		CHECK(box_shared(501, "p-SimpleText", 0) == machines[m].profile,
		      "%s: a profile runs in its own MacBox", machines[m].what);
		CHECK(!box_shared(501, "i-0000000000000000", 0), "%s: the installer's Mac is not shared",
		      machines[m].what);
		/* The panel shows the same default, and on a Mac that prefers the
		 * Bluebox says why while Its own MacBox is chosen */
		strcpy(req.key, "i-0123456789abcdef");
		req.shareable = 1;
		box_open(501, &req, 0);
		CHECK(edit.shared == machines[m].mac_folder, "%s: the panel shows the same", machines[m].what);
		CHECK(prefer_bluebox == machines[m].mac_folder, "%s: the hint %s", machines[m].what,
		      machines[m].mac_folder ? "is shown" : "is not shown");
		if (m == 2) {
			edit.shared = 0;
			draw();
			shot(dir, "box-08-030-own-macbox");
		}
		/* Use Defaults chooses this Mac's default */
		edit.shared = !machines[m].mac_folder;
		click(16 + 57, 223 + SCANNER_ROW + FINDER_ROW + 12);
		CHECK(edit.shared == machines[m].mac_folder, "%s: Use Defaults chooses %s", machines[m].what,
		      machines[m].mac_folder ? "the Bluebox" : "its own MacBox");
		dismiss();
		/* A shortcut to a private disk cannot be shared, whatever the Mac */
		req.shareable = 0;
		box_open(501, &req, 0);
		CHECK(!edit.shared && !can_share, "%s: a shortcut keeps its own MacBox", machines[m].what);
		dismiss();
		/* An application outside Mac (desk-import: "staged") runs from a
		 * staged copy as saved (desk-local): the panel shows its own
		 * MacBox and Use Defaults keeps it, though it could be shared */
		req.shareable = BOX_SHARE_STAGED;
		box_open(501, &req, 0);
		CHECK(!edit.shared && can_share && !prefer_bluebox, "%s: a staged copy's panel shows its own MacBox",
		      machines[m].what);
		edit.shared = 1;
		click(16 + 57, 223 + SCANNER_ROW + FINDER_ROW + 12);
		CHECK(!edit.shared, "%s: Use Defaults keeps a staged copy in its own MacBox", machines[m].what);
		dismiss();
		/* A saved setting keeps its choice, whatever this Mac's default */
		for (int choice = 0; choice <= 1; choice++) {
			FILE *s = fopen(saved_file, "w");
			if (s) { fprintf(s, "0 0 %d\n", choice); fclose(s); }
			const char *where = choice ? "the Bluebox" : "its own MacBox";
			CHECK(box_shared(501, "i-0123456789abcdef", 0) == choice &&
			      box_shared(501, "i-0123456789abcdef", 1) == choice,
			      "%s: saved \"0 0 %d\" runs in %s", machines[m].what, choice, where);
			req.shareable = BOX_SHARE_YES;
			box_open(501, &req, 0);
			CHECK(edit.shared == choice, "%s: saved \"0 0 %d\": the panel shows %s", machines[m].what,
			      choice, where);
			dismiss();
			req.shareable = BOX_SHARE_STAGED;
			box_open(501, &req, 0);
			CHECK(edit.shared == choice, "%s: saved \"0 0 %d\": a staged copy's panel shows %s",
			      machines[m].what, choice, where);
			dismiss();
		}
		unlink(saved_file);
	}
	rmdir(settings_dir);
	unlink(macbox_env);
	unlink(EXT_HELPER);
	char cmd[600];
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", state);
	if (system(cmd)) printf("could not remove %s\n", state);
	printf("%s: %d failures\n", __FILE__, fails);
	return fails != 0;
}
