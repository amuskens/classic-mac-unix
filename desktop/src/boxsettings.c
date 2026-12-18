/* The desktop owns all writes. Launchers resolve the same validated
 * numeric values before choosing a snapshot or opening an overlay. */
#define _GNU_SOURCE
#include "boxsettings.h"
#include "deskc.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define DIRNAME "/var/lib/macbox-settings"
typedef struct {
	int ram, depth, shared;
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
static int directory(void)
{
	if (mkdir("/var/lib", 0755) && errno != EEXIST)
		return -1;
	if (mkdir(DIRNAME, 0700) && errno != EEXIST)
		return -1;
	int fd = open(DIRNAME, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	struct stat st;
	if (fd >= 0 && (fstat(fd, &st) || st.st_uid || (st.st_mode & 022))) {
		close(fd);
		return -1;
	}
	return fd;
}
static Options load(const char *name, int legacy)
{
	Options o = {.ram = legacy >= 4 && valid_ram(legacy) ? legacy : 0}, tmp;
	int dir = directory();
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
	if (fscanf(f, "%d %d %d", &tmp.ram, &tmp.depth, &tmp.shared) == 3 &&
	    (!tmp.ram || valid_ram(tmp.ram)) && (!tmp.depth || valid_depth(tmp.depth)) &&
	    (tmp.shared == 0 || tmp.shared == 1))
		o = tmp;
	fclose(f);
	return o;
}
static int save(const char *name, Options o)
{
	int dir = directory();
	if (dir < 0)
		return -1;
	int fd = openat(dir, "new", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
	int ok = fd >= 0 && dprintf(fd, "%d %d %d\n", o.ram, o.depth, o.shared) > 0 && !fsync(fd);
	if (fd >= 0 && close(fd))
		ok = 0;
	if (ok)
		ok = !renameat(dir, "new", dir, name);
	if (!ok)
		unlinkat(dir, "new", 0);
	close(dir);
	return ok ? 0 : -1;
}
static int host_mb(void)
{
	long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGESIZE);
	return pages > 0 && size > 0 ? (long long)pages * size / 1048576 : 0;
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
int box_depth(int fallback)
{
	int d = load("defaults", 0).depth;
	return d ? d : fallback;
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
int box_shared(unsigned uid, const char *key)
{
	char file[48];
	if (!valid_key(key))
		return 0;
	snprintf(file, sizeof file, "%u-%s", uid, key);
	return load(file, 0).shared;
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
	Options o = resolve(app, load("defaults", 0), mb, min_mb, p);
	if (!o.ram) {
		fprintf(stderr, "MacBox needs at least %d MB including System 7. Check MacBox Settings.\n",
			p.minimum + (min_mb == 2 ? 1 : 4));
		return 1;
	}
	printf("%d %d\n", o.ram, o.depth);
	return 0;
}
int box_request(int argc, char **argv)
{
	int route = !strcmp(argv[0], "box-route");
	if ((route ? argc != 2 : argc != 5 && argc != 6) || !valid_key(argv[1]))
		return 1;
	DeskConn c;
	if (desk_connect(&c, "MacBox Settings"))
		return 1;
	struct desk_box_settings req = {.h = {route ? DESK_BOX_ROUTE : DESK_BOX_SETTINGS, sizeof req, 0}};
	strcpy(req.key, argv[1]);
	if (!route) {
		snprintf(req.name, sizeof req.name, "%s", argv[2]);
		Partition p = parse_size(argc == 6 ? argv[5] : NULL);
		req.preferred_mb = p.preferred;
		req.minimum_mb = p.minimum;
		req.legacy_ram = atoi(argv[3]);
		req.shareable = !strcmp(argv[4], "yes");
	}
	if (send(c.fd, &req, sizeof req, MSG_NOSIGNAL) != sizeof req)
		return 1;
	if (!route)
		return 0;
	struct desk_hdr reply;
	if (recv(c.fd, &reply, sizeof reply, 0) != sizeof reply || reply.type != DESK_BOX_ROUTE)
		return 1;
	puts(reply.win ? "main" : "private");
	return 0;
}

enum { W = 394, H = 262 };
static Win *panel;
static int auto_depth;
static Options edit;
static Partition partition;
static int personal, editable, can_share, typing, base, minimum;
static char file[48], label[DESK_TITLE_LEN], digits[4];
static const char *error;
static void button(Surface *s, int x, int w, const char *name)
{
	gfx_frame(s, rect_make(x, 223, w, 24), C_BLACK);
	gfx_text(s, x + (w - gfx_text_width(name, 1)) / 2, 239, name, C_BLACK, 1);
}
static void radio(Surface *s, int x, int y, int on, const char *name, int ink)
{
	gfx_circle(s, x, y, 6, ink);
	if (on)
		gfx_disc(s, x, y, 3, ink);
	gfx_text(s, x + 12, y + 4, name, ink, 0);
}
static void draw(void)
{
	Surface s;
	surface_init(&s, panel->buf, W, H, W);
	gfx_fill(&s, rect_make(0, 0, W, H), C_WHITE);
	char line[100];
	gfx_set_clip(&s, rect_make(16, 0, W - 32, 26));
	gfx_text(&s, 16, 19, personal ? label : "Defaults for new application MacBoxes", C_BLACK, 1);
	gfx_set_clip(&s, rect_make(0, 0, W, H));
	if (personal) {
		radio(&s, 24, 40, !edit.shared, "Private MacBox", C_BLACK);
		radio(&s, 190, 40, edit.shared, "Use main Mac", can_share ? C_BLACK : C_GRAY4);
	} else {
		snprintf(line, sizeof line, "Linux sees %d MB of physical memory.", host_mb());
		gfx_text(&s, 16, 43, line, C_GRAY5, 0);
	}
	gfx_hline(&s, 16, W - 16, 56, C_GRAY3);
	int ink = edit.shared ? C_GRAY4 : C_BLACK;
	gfx_text(&s, 16, 78, "Memory", ink, 1);
	radio(&s, 110, 74, !edit.ram && !typing, personal ? "Inherit" : "Automatic", ink);
	radio(&s, 226, 74, edit.ram || typing, "", ink);
	Rect r = rect_make(240, 63, 49, 22);
	gfx_frame(&s, r, typing ? C_BLUE : ink);
	if (typing)
		gfx_frame(&s, rect_inset(r, 1), C_BLUE);
	if (!typing)
		snprintf(digits, sizeof digits, "%d", edit.ram);
	if (edit.ram || typing)
		gfx_text(&s, 248, 78, digits, ink, 1);
	gfx_text(&s, 296, 78, "MB", ink, 0);
	gfx_text(&s, 16, 110, "Color depth", ink, 1);
	radio(&s, 110, 106, !edit.depth, personal ? "Inherit" : "Auto", ink);
	for (int i = 0; i < 3; i++)
		radio(&s, 196 + i * 66, 106, edit.depth == (8 << i),
		      i == 0   ? "8 bit"
		      : i == 1 ? "16 bit"
			       : "32 bit",
		      ink);
	gfx_hline(&s, 16, W - 16, 128, C_GRAY3);
	Options d = personal ? load("defaults", 0) : (Options){0};
	Options eff = resolve(edit, d, base, minimum, partition);
	if (!personal && !edit.depth)
		eff.depth = auto_depth;
	if (edit.shared) {
		gfx_text(&s, 16, 150, "Shares the main Mac's RAM, screen and files.", C_BLACK, 1);
		gfx_text(&s, 16, 170, "Apps in this Mac can affect each other.", C_BLACK, 0);
	} else {
		if (!eff.ram)
			snprintf(line, sizeof line, "Minimum exceeds automatic memory budget.");
		else if (!personal && !edit.ram)
			snprintf(line, sizeof line, "Automatic by application, %d-bit color",
				 eff.depth);
		else
			snprintf(line, sizeof line, "Next launch   %d MB, %d-bit color", eff.ram, eff.depth);
		gfx_text(&s, 16, 150, line, C_BLACK, 1);
		snprintf(line, sizeof line, "App partition: %d MB preferred, %d MB minimum",
			 partition.preferred, partition.minimum);
		gfx_text(&s, 16, 170,
			 partition.minimum ? line :
			 personal && !can_share ? "Installed shortcuts need their private disk."
			 : minimum == 2		? "Experimental minimum of 2 MB for this system."
						: "Enter 4 to 128 MB. Quit the app before relaunching.",
			 C_BLACK, 0);
	}
	const char *note = error		     ? error
			   : !editable		     ? "Administrator access required."
			   : edit.shared	     ? "Opens inside the Mac OS window."
			   : eff.ram > host_mb() / 2 ? "Warning: this uses over half of Linux memory."
						     : "Running Macs keep their current settings.";
	gfx_text(&s, 16, 201, note, error ? C_RED : C_GRAY5, 0);
	button(&s, 16, 114, personal ? "Use Defaults" : "Reset");
	button(&s, 198, 78, "Cancel");
	if (editable) {
		button(&s, 292, 84, "Save");
		gfx_frame(&s, rect_make(289, 220, 90, 30), C_BLACK);
	}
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
	uint8_t *buf = calloc(W, H);
	if (!buf)
		return;
	panel = wm_create(W, H, (wm_screen->w - W) / 2, 66, req ? "MacBox Settings" : "MacBox", 0, buf, W,
			  NULL, WK_BOX);
	if (!panel) {
		free(buf);
		return;
	}
	partition = req ? (Partition){req->preferred_mb, req->minimum_mb} : (Partition){0};
	personal = req != NULL;
	editable = personal || admin;
	typing = 0;
	error = NULL;
	auto_depth = wm_rgb && host_mb() > 24 ? 32 : 8;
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
	edit = load(file, req ? req->legacy_ram : 0);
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
	if (e->kind == DESK_EV_CLOSE) {
		panel = NULL;
		return;
	}
	int apply = 0;
	if (e->kind == DESK_EV_KEY && e->value) {
		if (e->ch == 27) {
			dismiss();
			return;
		}
		if (!editable)
			return;
		if (e->ch == '\n')
			apply = 1;
		else if (typing) {
			int n = strlen(digits);
			if (e->ch == 8 && n)
				digits[n - 1] = 0;
			else if (e->ch >= '0' && e->ch <= '9' && n < 3) {
				digits[n] = e->ch;
				digits[n + 1] = 0;
			} else
				return;
			edit.ram = atoi(digits);
			error = NULL;
		}
	} else if (e->kind == DESK_EV_MOUSE_UP) {
		int x = e->x, y = e->y;
		if (y >= 223 && y < 247 && x >= 198 && x < 276) {
			dismiss();
			return;
		}
		if (!editable)
			return;
		error = NULL;
		if (y >= 223 && y < 247) {
			if (x >= 292 && x < 376)
				apply = 1;
			if (x >= 16 && x < 130) {
				edit = (Options){0};
				typing = 0;
			}
		} else if (personal && y >= 28 && y < 53) {
			if (x >= 14 && x < 160)
				edit.shared = 0;
			if (x >= 178 && x < 330 && can_share) {
				edit.shared = 1;
				typing = 0;
				if (!valid_ram(edit.ram))
					edit.ram = 0;
			}
		} else if (!edit.shared && y >= 62 && y < 87) {
			if (x >= 100 && x < 212) {
				edit.ram = 0;
				typing = 0;
			}
			if (x >= 215 && x < 315) {
				typing = 1;
				digits[0] = 0;
				edit.ram = 0;
			}
		} else if (!edit.shared && y >= 94 && y < 119) {
			if (x >= 100 && x < 180)
				edit.depth = 0;
			if (x >= 185 && x < 383)
				edit.depth = 8 << ((x - 185) / 66);
		}
	} else
		return;
	if (apply) {
		if (typing && (edit.ram < minimum || !valid_ram(edit.ram)))
			error = minimum == 2 ? "Choose 2 to 128 MB or the default."
					     : "Choose 4 to 128 MB or the default.";
		else if (save(file, edit))
			error = "Cannot save settings. Check the system disk.";
		else {
			if (!personal)
				box_publish_depth(edit.depth ? edit.depth : auto_depth);
			dismiss();
			return;
		}
	}
	draw();
}
