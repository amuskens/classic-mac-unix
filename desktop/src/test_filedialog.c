/* Host test of the native Open and Save dialogs (filedialog.c): what they
 * list, what they refuse, what they answer. Runs on macOS or Linux without
 * a server; the dialogs read a scratch folder. With a directory argument,
 * it also writes screenshots of both dialogs there (PPM). */
#include "filedialog.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

static Surface scr;
void plat_event(Win *w, struct desk_event *ev) { (void)w; (void)ev; }
void plat_command(int cmd) { (void)cmd; }
int plat_app_pid(const Win *w) { (void)w; return 0; }
int plat_force_quit(const Win *w) { (void)w; return -1; }
const uint8_t *plat_paste_text(size_t *n) { *n = 0; return NULL; }
void plat_panel_open(const char *name) { (void)name; }
int settings_directory(void) { return -1; }
int plat_startup_palette(const uint8_t (*rgb)[3]) { (void)rgb; return 0; }
void plat_energy(int level) { (void)level; }
void plat_present(Rect r) { (void)r; }
int plat_direct_capable(const Win *w) { (void)w; return 0; }
int plat_direct_offer(Win *w) { (void)w; return -1; }
void plat_direct_revoke(Win *w) { (void)w; }
int plat_mouse_pending(void) { return 0; }
uint32_t plat_now_us(void) { struct timeval tv; gettimeofday(&tv, NULL); return tv.tv_sec * 1000000u + tv.tv_usec; }
uint32_t plat_now_ms(void) { return plat_now_us() / 1000; }

static struct {
	int n, status, replacing;
	uint32_t id, type;
	char rel[DESK_FILE_REL];
	void *cookie;
} got;
void plat_file_answer(void *cookie, uint32_t id, int status, int replacing, uint32_t type, const char *rel)
{
	got.n++;
	got.cookie = cookie;
	got.id = id;
	got.status = status;
	got.replacing = replacing;
	got.type = type;
	snprintf(got.rel, sizeof got.rel, "%s", rel);
}
/* The listing child calls this first; refusing must show nothing */
static int deny_user;
int plat_file_user(void) { return deny_user; }

static char root[256];
static Win *mac;
static int cookie;
static uint32_t clock_ms = 100000;

static void put(const char *rel, const char *text)
{
	char p[512];
	snprintf(p, sizeof p, "%s/%s", root, rel);
	int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	assert(fd >= 0);
	assert(write(fd, text, strlen(text)) == (ssize_t)strlen(text));
	close(fd);
}
static void folder(const char *rel)
{
	char p[512];
	snprintf(p, sizeof p, "%s/%s", root, rel);
	assert(!mkdir(p, 0755));
}

static Win *dlg(void) { return fdlg_for_owner(mac); }
static void ev(struct desk_event e)
{
	e.time_ms = clock_ms += 1000;	/* far apart: never a double click */
	fdlg_event(dlg(), &e);
}
static void key(int ch, int code)
{
	ev((struct desk_event){ .kind = DESK_EV_KEY, .value = 1, .ch = ch, .code = code });
}
static void enter(void) { key(13, 28); }
static void typing(const char *s)
{
	while (*s) key(*s++, 30);
}
static void dbl(int x, int y)
{
	struct desk_event e = { .kind = DESK_EV_MOUSE_DOWN, .x = x, .y = y };
	e.time_ms = clock_ms += 10; fdlg_event(dlg(), &e);
	e.kind = DESK_EV_MOUSE_UP; e.time_ms = clock_ms += 10; fdlg_event(dlg(), &e);
	e.kind = DESK_EV_MOUSE_DOWN; e.time_ms = clock_ms += 80; fdlg_event(dlg(), &e);
	e.kind = DESK_EV_MOUSE_UP; e.time_ms = clock_ms += 10; fdlg_event(dlg(), &e);
}

static struct desk_file_ask ask(int kind, const char *dir)
{
	struct desk_file_ask a;
	memset(&a, 0, sizeof a);
	a.h.type = DESK_FILE_ASK;
	a.h.len = sizeof a;
	a.id = 77;
	a.kind = kind;
	snprintf(a.app, sizeof a.app, "SimpleText");
	snprintf(a.dir, sizeof a.dir, "%s", dir);
	return a;
}

static int listing(const char *want)
{
	const char *names[64];
	int usable[64];
	int n = fdlg_entries(mac, names, usable, 64);
	char line[1024] = "";
	for (int i = 0; i < n; i++) {
		strcat(line, i ? "," : "");
		strcat(line, usable[i] ? "" : "-");
		strcat(line, names[i]);
	}
	if (strcmp(line, want)) {
		fprintf(stderr, "listing: got  %s\n         want %s\n", line, want);
		return 0;
	}
	return 1;
}

static void shot(const char *dir, const char *name)
{
	Win *w = dlg();
	char path[512];
	snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
	FILE *f = fopen(path, "wb");
	assert(f);
	fprintf(f, "P6\n%d %d\n255\n", w->bw, w->bh);
	for (int y = 0; y < w->bh; y++)
		for (int x = 0; x < w->bw; x++)
			fwrite(desk_palette[w->buf[y * w->stride + x]], 1, 3, f);
	fclose(f);
}

int main(int argc, char **argv)
{
	snprintf(root, sizeof root, "%s/fdlg.XXXXXX", getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp");
	assert(mkdtemp(root));
	/* the shared folder */
	put("Letter.txt", "Dear Mac,\n");
	put("photo.jpg", "jpeg");
	put("notes", "no extension: typed by .finf");
	put(".hidden", "dotfiles are not shown");
	put("A file name longer than thirty-one bytes.txt", "unusable");
	put("colon:name.txt", "unusable");
	folder("Docs");
	put("Docs/Inside.txt", "inside");
	folder("A folder name longer than thirty-one bytes");
	folder(".finf");
	/* FInfo: fdType 'TEXT', fdCreator 'ttxt' */
	put(".finf/notes", "TEXTttxt\0\0\0\0\0\0\0\0");
	char p[512], q[512];
	snprintf(p, sizeof p, "%s/link.txt", root);
	assert(!symlink("/etc/passwd", p));
	snprintf(p, sizeof p, "%s/linkdir", root);
	snprintf(q, sizeof q, "%s/Docs", root);
	assert(!symlink(q, p));
	snprintf(p, sizeof p, "mkfifo %s/pipe.txt", root);
	assert(!system(p));

	/* the window manager and a Mac window */
	int W = 800, H = 600;
	surface_init(&scr, calloc(W, H), W, H, W);
	palette_init();
	wm_init(&scr);
	uint8_t *buf = calloc(512, 384);
	mac = wm_create(512, 384, 100, 60, "Mac OS", DESK_WF_POLL | DESK_WF_RAW | DESK_WF_NOCLOSE, buf, 512, NULL, WK_CLIENT);
	assert(mac);

	/* names and paths */
	assert(fdlg_mac_name_ok("Untitled") && fdlg_mac_name_ok("1234567890123456789012345678901"));
	assert(!fdlg_mac_name_ok("") && !fdlg_mac_name_ok("12345678901234567890123456789012"));
	assert(!fdlg_mac_name_ok("a:b") && !fdlg_mac_name_ok("a/b") && !fdlg_mac_name_ok(".x") && !fdlg_mac_name_ok("a\rb"));
	assert(fdlg_rel_ok("") && fdlg_rel_ok("a") && fdlg_rel_ok("a/b c/d"));
	assert(!fdlg_rel_ok("/a") && !fdlg_rel_ok("a/") && !fdlg_rel_ok("a//b") && !fdlg_rel_ok("..") &&
	       !fdlg_rel_ok("a/../b") && !fdlg_rel_ok("./a"));

	/* Open, every file: folders and plain files, nothing hidden, no links
	 * or pipes, long or colon names shown but not choosable */
	struct desk_file_ask a = ask(DESK_FILE_OPEN, "");
	assert(fdlg_open(&a, root, mac, &cookie) == 0 && dlg());
	assert(listing("-A file name longer than thirty-one bytes.txt,A folder name longer than thirty-one bytes,"
		       "-colon:name.txt,Docs,Letter.txt,notes,photo.jpg"));
	assert(fdlg_open(&a, root, mac, &cookie) == EBUSY);	/* one per Mac */
	if (argc > 1) shot(argv[1], "filedialog-open");
	/* a first letter selects (the list's own keys), Return opens */
	typing("l");
	enter();
	assert(got.n == 1 && got.status == DESK_FILE_OK && !strcmp(got.rel, "Letter.txt") && got.id == 77);
	assert(got.type == 0x54455854 && got.cookie == &cookie && !dlg());

	/* Open, TEXT only: the .finf type counts, the extension table too */
	a = ask(DESK_FILE_OPEN, "");
	a.ntypes = 1;
	a.types[0] = 0x54455854;	/* 'TEXT' */
	assert(fdlg_open(&a, root, mac, &cookie) == 0);
	assert(listing("-A file name longer than thirty-one bytes.txt,A folder name longer than thirty-one bytes,"
		       "-colon:name.txt,Docs,Letter.txt,notes"));
	/* a dimmed name cannot be chosen */
	typing("c");
	enter();
	assert(got.n == 1);
	/* into Docs by double click (row 4), then the file in it */
	dbl(60, 41 + 3 * 20 + 8);
	assert(listing("Inside.txt"));
	dbl(60, 41 + 8);
	assert(got.n == 2 && !strcmp(got.rel, "Docs/Inside.txt"));

	/* the start folder: a real folder, then a link to it (refused: the root) */
	a = ask(DESK_FILE_OPEN, "Docs");
	assert(fdlg_open(&a, root, mac, &cookie) == 0 && listing("Inside.txt"));
	key(27, 1);
	assert(got.n == 3 && got.status == DESK_FILE_CANCELLED && !dlg());
	a = ask(DESK_FILE_OPEN, "linkdir");
	assert(fdlg_open(&a, root, mac, &cookie) == 0 && listing("-A file name longer than thirty-one bytes.txt,"
		"A folder name longer than thirty-one bytes,-colon:name.txt,Docs,Letter.txt,notes,photo.jpg"));
	fdlg_cancel(&cookie, 77);
	assert(got.n == 3 && !dlg());	/* macbox gave up: no answer */
	a = ask(DESK_FILE_OPEN, "../..");
	assert(fdlg_open(&a, root, mac, &cookie) == 0 && listing("-A file name longer than thirty-one bytes.txt,"
		"A folder name longer than thirty-one bytes,-colon:name.txt,Docs,Letter.txt,notes,photo.jpg"));
	fdlg_owner_gone(&cookie, NULL);
	assert(!dlg());

	/* malformed requests */
	a = ask(7, "");
	assert(fdlg_open(&a, root, mac, &cookie) == EINVAL);
	a = ask(DESK_FILE_OPEN, "");
	a.ntypes = 5;
	assert(fdlg_open(&a, root, mac, &cookie) == EINVAL);
	a = ask(DESK_FILE_OPEN, "");
	memset(a.app, 'x', sizeof a.app);
	assert(fdlg_open(&a, root, mac, &cookie) == EINVAL);
	a = ask(DESK_FILE_OPEN, "");
	assert(fdlg_open(&a, "relative", mac, &cookie) == EINVAL);
	snprintf(p, sizeof p, "%s/nowhere", root);
	assert(fdlg_open(&a, p, mac, &cookie) == ENOENT);
	deny_user = 1;			/* the child could not become the user */
	assert(fdlg_open(&a, root, mac, &cookie) == ENOENT && !dlg());
	deny_user = 0;

	/* Save: the default name is replaced by typing; files are dimmed */
	a = ask(DESK_FILE_SAVE, "");
	snprintf(a.prompt, sizeof a.prompt, "Save this document as:");
	snprintf(a.name, sizeof a.name, "Untitled 1");
	assert(fdlg_open(&a, root, mac, &cookie) == 0);
	assert(listing("-A file name longer than thirty-one bytes.txt,A folder name longer than thirty-one bytes,"
		       "-colon:name.txt,Docs,-Letter.txt,-notes,-photo.jpg"));
	if (argc > 1) shot(argv[1], "filedialog-save");
	typing("Re:port/");	/* ':' and '/' are not typed */
	enter();
	assert(got.n == 4 && got.status == DESK_FILE_OK && !strcmp(got.rel, "Report") && !got.replacing);

	/* Save over an existing file: asked first */
	a = ask(DESK_FILE_SAVE, "");
	snprintf(a.name, sizeof a.name, "letter.TXT");
	assert(fdlg_open(&a, root, mac, &cookie) == 0);
	enter();
	assert(got.n == 4 && dlg());
	if (argc > 1) shot(argv[1], "filedialog-replace");
	key(27, 1);			/* Esc: back to the name */
	assert(got.n == 4 && dlg());
	typing("Docs");
	enter();			/* a folder has that name */
	assert(got.n == 4 && dlg());
	key(8, 14); key(8, 14); key(8, 14); key(8, 14);
	typing("Letter.txt");
	enter();
	enter();			/* Replace is the default */
	assert(got.n == 5 && got.replacing && !strcmp(got.rel, "Letter.txt"));

	/* Save into a folder: start there */
	a = ask(DESK_FILE_SAVE, "Docs");
	snprintf(a.name, sizeof a.name, "New.txt");
	assert(fdlg_open(&a, root, mac, &cookie) == 0);
	enter();
	assert(got.n == 6 && !strcmp(got.rel, "Docs/New.txt"));

	/* a default name the Mac could not use starts empty: Save is dimmed */
	a = ask(DESK_FILE_SAVE, "");
	snprintf(a.name, sizeof a.name, "bad:name");
	assert(fdlg_open(&a, root, mac, &cookie) == 0);
	enter();
	assert(got.n == 6 && dlg());
	/* the close box cancels */
	struct desk_event close = { .kind = DESK_EV_CLOSE };
	Win *w = dlg();
	fdlg_event(w, &close);
	assert(got.n == 7 && got.status == DESK_FILE_CANCELLED && !dlg());
	wm_free_server_window(w);	/* as the server does after DESK_EV_CLOSE */

	snprintf(p, sizeof p, "rm -rf %s", root);
	system(p);
	printf("test_filedialog: native Open and Save dialogs: ok\n");
	return 0;
}
