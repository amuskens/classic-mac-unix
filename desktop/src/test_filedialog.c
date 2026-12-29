/* Host test of the native Open and Save dialogs (filedialog.c): what they
 * list, what they refuse, what they answer. Runs on macOS or Linux without
 * a server; the dialogs read a scratch folder. With a directory argument,
 * it also writes screenshots of both dialogs there (PPM). */
#include "filedialog.h"
#include "prefs.h"
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

static Surface scr;
/* As server.c has it for these two kinds of window: a dialog takes its
 * events, and a Mac that waits in one gets no input; its dialog comes to
 * the front instead. */
static int to_mac;		/* presses and keys that reached the Mac */
void plat_event(Win *w, struct desk_event *ev)
{
	if (w->kind == WK_FILE) {
		fdlg_event(w, ev);
		return;
	}
	Win *file_dialog = fdlg_for_owner(w);
	if (file_dialog && (ev->kind == DESK_EV_MOUSE_DOWN || ev->kind == DESK_EV_MOUSE_UP ||
			    ev->kind == DESK_EV_MOUSE_MOVE || ev->kind == DESK_EV_KEY ||
			    ev->kind == DESK_EV_SCROLL || ev->kind == DESK_EV_MENU)) {
		if (ev->kind == DESK_EV_MOUSE_DOWN || (ev->kind == DESK_EV_KEY && ev->value == 1))
			wm_select(file_dialog);
		return;
	}
	if (ev->kind == DESK_EV_MOUSE_DOWN || ev->kind == DESK_EV_KEY)
		to_mac++;
}
void plat_command(int cmd) { (void)cmd; }
int plat_apps(char names[][32], int max) { (void)names; (void)max; return 0; }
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
/* The dialog's clock is the test's: the question that grants a place
 * counts the time from when it came to each event */
static uint32_t clock_ms = 100000;
uint32_t plat_now_ms(void) { return clock_ms; }
int plat_pid_alive(uint32_t pid) { return 1; }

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

/* The history file in the user's home */
static char saved[4097];
static int saved_len = -1, saves;
int plat_file_history(char *text, int size, int write)
{
	if (!write) {
		if (saved_len < 0 || saved_len > size) return -1;
		memcpy(text, saved, saved_len);
		return saved_len;
	}
	assert(size >= 0 && size <= 4096);
	memcpy(saved, text, size);
	saved[saved_len = size] = 0;
	saves++;
	return 0;
}
static void history(const char *text)
{
	saved_len = snprintf(saved, sizeof saved, "%s", text);
	fdlg_history_forget();
}

/* The application's own items: what the dialog told the Mac */
static struct { int n, number, value; char name[DESK_FILE_REL]; } hit;
void plat_file_hit(void *cookie, uint32_t id, int number, int value, const char *name)
{
	(void)cookie; (void)id;
	hit.n++;
	hit.number = number;
	hit.value = value;
	snprintf(hit.name, sizeof hit.name, "%s", name);
}

/* Granting a place: what the dialog asked for, and whether it works */
static char granted[64];
static int grants, grant_fails;
int plat_file_grant(void *cookie, const char *name)
{
	(void)cookie;
	grants++;
	snprintf(granted, sizeof granted, "%s", name);
	return grant_fails ? -1 : 0;
}

/* The user's no to a place the Mac looked into by itself */
static char denied[64];
static int denies;
void plat_file_deny(void *cookie, const char *name)
{
	(void)cookie;
	denies++;
	snprintf(denied, sizeof denied, "%s", name);
}

static void panel(Surface *s) { gfx_fill(s, rect_make(0, 0, s->w, s->h), C_WHITE); }

static char root[256];
static Win *mac;
static int cookie;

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
/* DT ms pass, the window manager ticking as in the server's loop: a new
 * window is on the screen when its outline has zoomed open */
static void run(uint32_t dt)
{
	while (dt) {
		uint32_t step = dt < 21 ? dt : 21;
		wm_tick(clock_ms += step);
		dt -= step;
	}
}
/* The question that grants a place has come: the user looks at it. It
 * takes no answer until it has been on the screen for FDLG_ARM_MS. */
static void look(void) { run(500); }
/* an event DT ms after the last one */
static void ev_after(uint32_t dt, struct desk_event e)
{
	run(dt);
	e.time_ms = clock_ms;
	fdlg_event(dlg(), &e);
}
static void ev(struct desk_event e)
{
	ev_after(1000, e);	/* far apart: never a double click */
}
/* the button under X,Y pressed and let go */
static void click(int x, int y)
{
	ev((struct desk_event){ .kind = DESK_EV_MOUSE_DOWN, .x = x, .y = y });
	ev((struct desk_event){ .kind = DESK_EV_MOUSE_UP, .x = x, .y = y });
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
/* The mouse itself, through the window manager: the button pressed at
 * X,Y on the screen and let go 60 ms later */
static void click_here(void)
{
	wm_button(0, 1, clock_ms);
	run(60);
	wm_button(0, 0, clock_ms);
}
static void press_at(int x, int y)
{
	wm_mouse_abs(x, y, clock_ms);
	click_here();
}
/* The screen goes dark: Energy Saver's time has passed, and one tick
 * finds that out (desk_prefs: off after prefs_blank_minutes[1]) */
static void dark(void)
{
	wm_tick(clock_ms += (prefs_blank_minutes[1] + 1) * 60000u);
	assert(wm_energy_level() == 2);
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
	mac = wm_create(512, 384, 100, 60, "Bluebox", DESK_WF_POLL | DESK_WF_RAW | DESK_WF_NOCLOSE, buf, 512, NULL, WK_CLIENT);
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
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0 && dlg());
	assert(listing("-A file name longer than thirty-one bytes.txt,A folder name longer than thirty-one bytes,"
		       "-colon:name.txt,Docs,Letter.txt,notes,photo.jpg"));
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == EBUSY);	/* one per Mac */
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
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0);
	assert(listing("-A file name longer than thirty-one bytes.txt,A folder name longer than thirty-one bytes,"
		       "-colon:name.txt,Docs,Letter.txt,notes"));
	/* a dimmed name cannot be chosen */
	typing("c");
	enter();
	assert(got.n == 1);
	/* into Docs by double click (row 4), then the file in it */
	dbl(60, 37 + 3 * 16 + 8);
	assert(listing("Inside.txt"));
	dbl(60, 37 + 8);
	assert(got.n == 2 && !strcmp(got.rel, "Docs/Inside.txt"));

	/* the start folder: a real folder, then a link to it (refused: the root) */
	a = ask(DESK_FILE_OPEN, "Docs");
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0 && listing("Inside.txt"));
	key(27, 1);
	assert(got.n == 3 && got.status == DESK_FILE_CANCELLED && !dlg());
	history("");			/* (no earlier choice to fall back on) */
	a = ask(DESK_FILE_OPEN, "linkdir");
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0 && listing("-A file name longer than thirty-one bytes.txt,"
		"A folder name longer than thirty-one bytes,-colon:name.txt,Docs,Letter.txt,notes,photo.jpg"));
	fdlg_cancel(&cookie, 77);
	assert(got.n == 3 && !dlg());	/* macbox gave up: no answer */
	a = ask(DESK_FILE_OPEN, "../..");
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0 && listing("-A file name longer than thirty-one bytes.txt,"
		"A folder name longer than thirty-one bytes,-colon:name.txt,Docs,Letter.txt,notes,photo.jpg"));
	fdlg_owner_gone(&cookie, NULL);
	assert(!dlg());

	/* malformed requests */
	a = ask(7, "");
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == EINVAL);
	a = ask(DESK_FILE_OPEN, "");
	a.ntypes = 5;
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == EINVAL);
	a = ask(DESK_FILE_OPEN, "");
	memset(a.app, 'x', sizeof a.app);
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == EINVAL);
	a = ask(DESK_FILE_OPEN, "");
	assert(fdlg_open(&a, "relative", mac, &cookie, NULL, 0, NULL) == EINVAL);
	snprintf(p, sizeof p, "%s/nowhere", root);
	assert(fdlg_open(&a, p, mac, &cookie, NULL, 0, NULL) == ENOENT);
	deny_user = 1;			/* the child could not become the user */
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == ENOENT && !dlg());
	deny_user = 0;

	/* Save: the default name is replaced by typing; files are dimmed */
	a = ask(DESK_FILE_SAVE, "");
	snprintf(a.prompt, sizeof a.prompt, "Save this document as:");
	snprintf(a.name, sizeof a.name, "Untitled 1");
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0);
	assert(listing("-A file name longer than thirty-one bytes.txt,A folder name longer than thirty-one bytes,"
		       "-colon:name.txt,Docs,-Letter.txt,-notes,-photo.jpg"));
	if (argc > 1) shot(argv[1], "filedialog-save");
	typing("Re:port/");	/* ':' and '/' are not typed */
	enter();
	assert(got.n == 4 && got.status == DESK_FILE_OK && !strcmp(got.rel, "Report") && !got.replacing);

	/* Save over an existing file: asked first */
	a = ask(DESK_FILE_SAVE, "");
	snprintf(a.name, sizeof a.name, "letter.TXT");
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0);
	enter();
	assert(got.n == 4 && dlg());
	if (argc > 1) shot(argv[1], "filedialog-replace");
	key(27, 1);			/* Esc: back to the name */
	assert(got.n == 4 && dlg());
	typing("Docs");
	enter();			/* a folder has that name: an alert, and OK */
	assert(got.n == 4 && dlg());
	enter();
	key(8, 14); key(8, 14); key(8, 14); key(8, 14);
	typing("LETTER.txt");		/* the answer has the file's own spelling */
	enter();
	enter();			/* Cancel is the default, as on the Mac */
	assert(got.n == 4 && dlg());
	enter();
	/* Replace: 300 x 98 in the middle of 358 x 202, the button 86 from its right */
	ev((struct desk_event){ .kind = DESK_EV_MOUSE_DOWN, .x = 329 - 86 + 20, .y = 150 - 32 + 10 });
	ev((struct desk_event){ .kind = DESK_EV_MOUSE_UP, .x = 329 - 86 + 20, .y = 150 - 32 + 10 });
	assert(got.n == 5 && got.replacing && !strcmp(got.rel, "Letter.txt"));

	/* New Folder (Command-N): named, made, and the dialog is in it */
	a = ask(DESK_FILE_SAVE, "");
	snprintf(a.name, sizeof a.name, "Inside");
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0);
	ev((struct desk_event){ .kind = DESK_EV_KEY, .value = 1, .ch = 'n', .code = 49, .mods = DESK_MOD_META });
	if (argc > 1) shot(argv[1], "filedialog-newfolder");
	typing("Fresh");
	enter();
	assert(listing("") && dlg());
	snprintf(p, sizeof p, "%s/Fresh", root);
	struct stat fst;
	assert(stat(p, &fst) == 0 && S_ISDIR(fst.st_mode));
	/* the same name again: an alert, and nothing changes */
	ev((struct desk_event){ .kind = DESK_EV_KEY, .value = 1, .ch = 'n', .code = 49, .mods = DESK_MOD_META });
	typing("Sub/");
	enter();
	ev((struct desk_event){ .kind = DESK_EV_KEY, .value = 1, .code = 103, .mods = DESK_MOD_META });
	assert(listing("Sub"));
	ev((struct desk_event){ .kind = DESK_EV_KEY, .value = 1, .ch = 'n', .code = 49, .mods = DESK_MOD_META });
	typing("Sub");
	enter();
	assert(listing("Sub") && dlg());
	enter();			/* (the alert) */
	enter();
	assert(got.n == 6 && !strcmp(got.rel, "Fresh/Inside"));
	char sub[400];
	snprintf(sub, sizeof sub, "%s/Sub", p);
	assert(rmdir(sub) == 0 && rmdir(p) == 0);
	got.n = 5;			/* (the cases below count on from the Replace) */
	history("");

	/* Save into a folder: start there */
	a = ask(DESK_FILE_SAVE, "Docs");
	snprintf(a.name, sizeof a.name, "New.txt");
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0);
	enter();
	assert(got.n == 6 && !strcmp(got.rel, "Docs/New.txt"));

	/* a default name the Mac could not use starts empty: Save is dimmed */
	a = ask(DESK_FILE_SAVE, "");
	snprintf(a.name, sizeof a.name, "bad:name");
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0);
	enter();
	assert(got.n == 6 && dlg());
	/* the close box cancels */
	struct desk_event close = { .kind = DESK_EV_CLOSE };
	Win *w = dlg();
	fdlg_event(w, &close);
	assert(got.n == 7 && got.status == DESK_FILE_CANCELLED && !dlg());
	wm_free_server_window(w);	/* as the server does after DESK_EV_CLOSE */

	/* History. The choices above were recorded: SimpleText's last was
	 * Docs/New.txt, so its next dialog starts in Docs with that file
	 * selected, and Return opens it. */
	snprintf(p, sizeof p, "%s\tSimpleText\tDocs\tNew.txt\n", root);
	assert(!strcmp(saved, p));
	put("Docs/New.txt", "saved");
	a = ask(DESK_FILE_OPEN, "");
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0 && listing("Inside.txt,New.txt"));
	if (argc > 1) shot(argv[1], "filedialog-history");
	enter();
	assert(got.n == 8 && !strcmp(got.rel, "Docs/New.txt"));
	int before = saves;
	/* another application has no history: the top of the shared folder */
	a = ask(DESK_FILE_OPEN, "");
	snprintf(a.app, sizeof a.app, "TeachText");
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0 && listing("-A file name longer than thirty-one bytes.txt,"
		"A folder name longer than thirty-one bytes,-colon:name.txt,Docs,Letter.txt,notes,photo.jpg"));
	typing("p");
	enter();
	assert(got.n == 9 && !strcmp(got.rel, "photo.jpg"));
	/* the same choice again writes nothing; a new one is the first line */
	assert(saves == before + 1);
	snprintf(q, sizeof q, "%s\tTeachText\t\tphoto.jpg\n%s", root, p);
	assert(!strcmp(saved, q));
	/* a choice at the top is remembered too: photo.jpg is selected there */
	a = ask(DESK_FILE_OPEN, "");
	snprintf(a.app, sizeof a.app, "TeachText");
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0);
	enter();
	assert(got.n == 10 && !strcmp(got.rel, "photo.jpg") && saves == before + 1);
	/* the Mac's own start folder comes before the history */
	a = ask(DESK_FILE_OPEN, "A folder name longer than thirty-one bytes");
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0 && listing(""));
	key(27, 1);
	/* Save starts in the remembered folder and keeps the application's name */
	a = ask(DESK_FILE_SAVE, "");
	snprintf(a.name, sizeof a.name, "Copy.txt");
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0 && listing("-Inside.txt,-New.txt"));
	enter();
	assert(got.n == 12 && !strcmp(got.rel, "Docs/Copy.txt"));
	/* a cancelled dialog records nothing */
	before = saves;
	a = ask(DESK_FILE_OPEN, "");
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0);
	key(27, 1);
	assert(saves == before);
	/* another Mac (another shared folder) does not see this one's history */
	snprintf(p, sizeof p, "%s/Docs", root);
	a = ask(DESK_FILE_OPEN, "");
	assert(fdlg_open(&a, p, mac, &cookie, NULL, 0, NULL) == 0 && listing("Inside.txt,New.txt"));
	key(27, 1);
	/* The file is the user's: a folder that is gone, a path out of the
	 * shared folder, a link, a file that is gone and lines that are not
	 * ours all start at the top or select nothing */
	const char *bad[] = { "Gone\tx", "../..\tpasswd", "linkdir\tInside.txt", "Docs/Inside.txt\tx", "/etc\tpasswd" };
	for (int i = 0; i < 5; i++) {
		snprintf(q, sizeof q, "junk\n\t\t\n%s\tSimpleText\t%s\n", root, bad[i]);
		history(q);
		a = ask(DESK_FILE_OPEN, "");
		assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0 && listing("-A file name longer than thirty-one bytes.txt,"
			"A folder name longer than thirty-one bytes,-colon:name.txt,Docs,Letter.txt,notes,photo.jpg"));
		key(27, 1);
	}
	snprintf(q, sizeof q, "%s\tSimpleText\tDocs\tGone.txt\n%s\tSimpleText\tDocs", root, root);
	history(q);			/* the last line is cut short: ignored */
	a = ask(DESK_FILE_OPEN, "");
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0 && listing("Inside.txt,New.txt"));
	enter();			/* the first file, as without a history */
	assert(!strcmp(got.rel, "Docs/Inside.txt"));
	/* a folder whose name does not fit on a line is not recorded */
	folder("Docs/tab\tdir");
	put("Docs/tab\tdir/In.txt", "x");
	before = saves;
	a = ask(DESK_FILE_OPEN, "");
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0);
	typing("t");
	enter();
	enter();
	assert(!strcmp(got.rel, "Docs/tab\tdir/In.txt") && saves == before);
	/* only the newest 16 applications are kept, and never over 4096 bytes */
	for (int i = 0; i < 20; i++) {
		a = ask(DESK_FILE_OPEN, "");
		snprintf(a.app, sizeof a.app, "App %d", i);
		assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0);
		typing("l");
		enter();
	}
	int lines = 0;
	for (const char *c = saved; *c; c++) lines += *c == '\n';
	assert(lines == 16 && strstr(saved, "\tApp 19\t\tLetter.txt\n") && strstr(saved, "\tApp 4\t") &&
	       !strstr(saved, "\tApp 3\t") && !strstr(saved, "SimpleText"));
	/* no file at all, and one that cannot be written: the dialog works */
	saved_len = -1;
	fdlg_history_forget();
	a = ask(DESK_FILE_OPEN, "");
	assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0);
	key(27, 1);

	/* ---- Other places (docs/volume-grants.md): the home's folders and a
	 * read-only disk. The Mac sees a granted place as Volumes/NAME. */
	history("");
	char home[300], cd[300];
	snprintf(home, sizeof home, "%s/home", root);
	snprintf(cd, sizeof cd, "%s/cd", root);
	folder("home"); folder("home/Documents"); folder("home/Pictures"); folder("home/.ssh"); folder("home/Mac");
	folder("home/A folder name longer than thirty-one bytes");
	put("home/Documents/Paper.txt", "paper");
	put("home/.ssh/id", "secret");
	put("home/loose.txt", "loose");
	put("home/Mac/Shared.txt", "shared");
	folder("cd"); put("cd/Track.txt", "track");
	folder("Volumes");		/* where macbox mounts them: empty out here */
	char share[300];
	snprintf(share, sizeof share, "%s/home/Mac", root);
	FilePlace pl[2];
	memset(pl, 0, sizeof pl);
	snprintf(pl[0].name, sizeof pl[0].name, "Home");
	snprintf(pl[0].path, sizeof pl[0].path, "%s", home);
	pl[0].home = 1;
	snprintf(pl[1].name, sizeof pl[1].name, "CD");
	snprintf(pl[1].path, sizeof pl[1].path, "%s", cd);
	pl[1].readonly = pl[1].granted = 1;
#define OPEN_PLACES(a, sh) fdlg_open(&(a), sh, mac, &cookie, pl, 2, "Photoshop")
	/* the top of the shared folder does not show Volumes */
	a = ask(DESK_FILE_OPEN, "");
	assert(OPEN_PLACES(a, root) == 0 && listing("-A file name longer than thirty-one bytes.txt,"
		"A folder name longer than thirty-one bytes,cd,-colon:name.txt,Docs,home,Letter.txt,notes,photo.jpg"));
	key(27, 1);
	/* the top of Home: its folders only. No dot folders, no loose files,
	 * no name the Mac cannot show, and not the shared folder again */
	a = ask(DESK_FILE_OPEN, "Volumes/Home");
	assert(OPEN_PLACES(a, share) == 0 && listing("Documents,Pictures"));
	/* a file there: the first time the user is asked, and Esc goes back */
	int answers = got.n;
	typing("d"); enter();
	assert(listing("Paper.txt"));
	enter();
	assert(got.n == answers && grants == 0 && dlg());
	if (argc > 1) shot(argv[1], "filedialog-allow");
	key(27, 1);
	assert(got.n == answers && grants == 0 && dlg());
	/* Don't Allow: no grant, no answer */
	enter();
	/* (the alert: 330 x 122 in the middle of 358 x 180; Don't Allow 196
	 * and Allow 86 from its right, 32 from its bottom) */
	enum { DENY_X = 344 - 196 + 20, ALLOW_X = 344 - 86 + 20, BUTTON_Y = 151 - 32 + 10 };
	click(DENY_X, BUTTON_Y);
	assert(got.n == answers && grants == 0 && dlg());
	/* No key allows. Return is Don't Allow, the default button: the
	 * next Return asks again. Tab, Space and letters do nothing, on
	 * whatever button a click left the focus. */
	enter(); enter();
	assert(got.n == answers && grants == 0 && dlg());
	enter(); key(13, 96);		/* (Enter on the keypad) */
	assert(got.n == answers && grants == 0 && dlg());
	enter();
	key(9, 15); key(9, 15); key(' ', 57);
	ev((struct desk_event){ .kind = DESK_EV_MOUSE_DOWN, .x = ALLOW_X, .y = BUTTON_Y });
	ev((struct desk_event){ .kind = DESK_EV_MOUSE_UP, .x = DENY_X, .y = 60 });	/* (let go beside it) */
	key(' ', 57); typing("a");
	ev((struct desk_event){ .kind = DESK_EV_KEY, .value = 2, .ch = 13, .code = 28 });	/* Return held down */
	assert(got.n == answers && grants == 0 && dlg() && denies == 0);
	/* Allow, but the place cannot be mounted: no answer */
	grant_fails = 1;
	click(ALLOW_X, BUTTON_Y);	/* (the question was still up) */
	assert(got.n == answers && grants == 1 && dlg());
	enter();			/* (the alert that says so) */
	grant_fails = 0;
	/* The question takes no answer in its first second (FDLG_ARM_MS):
	 * what was typed or clicked for the Mac just before it came is not
	 * one. By the event's own time, however late it is read: here five
	 * seconds late. Then Escape takes the question away, and the
	 * dialog stays. */
	enter();
	{
		uint32_t asked = clock_ms;
		struct desk_event late[] = {
			{ .kind = DESK_EV_KEY, .value = 1, .ch = 27, .code = 1, .time_ms = asked - 20 },
			{ .kind = DESK_EV_KEY, .value = 1, .ch = 27, .code = 1, .time_ms = asked + 300 },
			{ .kind = DESK_EV_MOUSE_DOWN, .x = ALLOW_X, .y = BUTTON_Y, .time_ms = asked + 600 },
			{ .kind = DESK_EV_MOUSE_UP, .x = ALLOW_X, .y = BUTTON_Y, .time_ms = asked + 700 },
			{ .kind = DESK_EV_MOUSE_DOWN, .x = ALLOW_X, .y = BUTTON_Y, .time_ms = asked + FDLG_ARM_MS - 1 },
			{ .kind = DESK_EV_MOUSE_UP, .x = ALLOW_X, .y = BUTTON_Y, .time_ms = asked + FDLG_ARM_MS + 100 },
		};
		run(5000);
		for (size_t i = 0; i < sizeof late / sizeof late[0]; i++)
			fdlg_event(dlg(), &late[i]);
		assert(got.n == answers && grants == 1 && dlg());
		key(27, 1);
		assert(got.n == answers && grants == 1 && dlg());
	}
	/* The same read in time. Not Escape, and not a click on Allow whose
	 * press came too early, though it is let go in time. */
	enter();
	ev_after(300, (struct desk_event){ .kind = DESK_EV_KEY, .value = 1, .ch = 27, .code = 1 });
	ev_after(300, (struct desk_event){ .kind = DESK_EV_MOUSE_DOWN, .x = ALLOW_X, .y = BUTTON_Y });
	ev_after(100, (struct desk_event){ .kind = DESK_EV_MOUSE_UP, .x = ALLOW_X, .y = BUTTON_Y });
	ev_after(200, (struct desk_event){ .kind = DESK_EV_MOUSE_DOWN, .x = ALLOW_X, .y = BUTTON_Y });	/* at 900 ms */
	ev_after(200, (struct desk_event){ .kind = DESK_EV_MOUSE_UP, .x = ALLOW_X, .y = BUTTON_Y });	/* at 1100 ms */
	assert(got.n == answers && grants == 1 && dlg());
	/* Allow: a click, pressed and let go on the button after that.
	 * Granted, and answered by the Mac's path. */
	ev_after(100, (struct desk_event){ .kind = DESK_EV_MOUSE_DOWN, .x = ALLOW_X, .y = BUTTON_Y });
	ev_after(100, (struct desk_event){ .kind = DESK_EV_MOUSE_UP, .x = ALLOW_X, .y = BUTTON_Y });
	assert(got.n == answers + 1 && grants == 2 && !strcmp(granted, "Home") &&
	       !strcmp(got.rel, "Volumes/Home/Documents/Paper.txt") && !dlg());
	assert(denies == 0);		/* (the user's own dialog can ask again) */
	snprintf(p, sizeof p, "%s\tSimpleText\tVolumes/Home/Documents\tPaper.txt\n", share);
	assert(!strcmp(saved, p));
	/* next time: there again from the history, the file selected, and no
	 * question (the platform is still told, to mount what is new) */
	pl[0].granted = 1;
	a = ask(DESK_FILE_OPEN, "");
	assert(OPEN_PLACES(a, share) == 0 && listing("Paper.txt"));
	enter();
	assert(got.n == answers + 2 && grants == 3 && !strcmp(got.rel, "Volumes/Home/Documents/Paper.txt"));
	/* Save: not at the top of Home, which is not a folder of the user's */
	a = ask(DESK_FILE_SAVE, "Volumes/Home");
	snprintf(a.name, sizeof a.name, "New");
	assert(OPEN_PLACES(a, share) == 0 && listing("Documents,Pictures"));
	enter();
	assert(got.n == answers + 2 && dlg());
	key(27, 1);
	a = ask(DESK_FILE_SAVE, "Volumes/Home/Pictures");
	snprintf(a.name, sizeof a.name, "New");
	assert(OPEN_PLACES(a, share) == 0);
	enter();
	assert(got.n == answers + 4 && !strcmp(got.rel, "Volumes/Home/Pictures/New") && !strcmp(granted, "Home"));
	/* a read-only disk: opened without a question (granted), never saved to */
	a = ask(DESK_FILE_OPEN, "Volumes/CD");
	assert(OPEN_PLACES(a, share) == 0 && listing("Track.txt"));
	enter();
	assert(got.n == answers + 5 && !strcmp(got.rel, "Volumes/CD/Track.txt") && !strcmp(granted, "CD"));
	a = ask(DESK_FILE_SAVE, "Volumes/CD");
	snprintf(a.name, sizeof a.name, "New");
	assert(OPEN_PLACES(a, share) == 0);
	enter();
	assert(got.n == answers + 5 && dlg());
	key(27, 1);
	/* The Mac looks into a place by itself (its own dialog, the Finder):
	 * only the question. Don't Allow, Esc and Return answer no, and the
	 * platform is told, so that this Mac does not ask again; Allow mounts
	 * first and answers yes; a place it has is mounted without asking. */
	pl[0].granted = 0;
	a = ask(DESK_FILE_PLACE, "");
	snprintf(a.name, sizeof a.name, "Home");
	int g0 = grants, n0 = got.n;
	/* (the window is the alert: 330 x 122) */
	enum { Q_DENY_X = 330 - 196 + 20, Q_ALLOW_X = 330 - 86 + 20, Q_BUTTON_Y = 122 - 32 + 10 };
	assert(OPEN_PLACES(a, share) == 0 && dlg() && fdlg_entries(mac, NULL, NULL, 0) == 0);
	if (argc > 1) shot(argv[1], "filedialog-place");
	look();
	key(27, 1);
	assert(got.n == n0 + 1 && got.status == DESK_FILE_CANCELLED && grants == g0 && !dlg());
	assert(denies == 1 && !strcmp(denied, "Home"));
	assert(OPEN_PLACES(a, share) == 0);
	look();
	click(Q_DENY_X, Q_BUTTON_Y);
	assert(got.n == n0 + 2 && got.status == DESK_FILE_CANCELLED && grants == g0 && !dlg() && denies == 2);
	/* Return is Don't Allow: a Mac brings this question when it likes,
	 * and the user may be typing in the Mac */
	assert(OPEN_PLACES(a, share) == 0);
	look();
	enter();
	assert(got.n == n0 + 3 && got.status == DESK_FILE_CANCELLED && grants == g0 && !dlg() && denies == 3);
	/* A key or a click on its way when the question comes does not
	 * answer it: not one from before, not one in the first second after
	 * the question was on the screen (CAME: when its window had zoomed
	 * open, some time after the request), not the release of an earlier
	 * press. All by the event's own time: they are read five seconds
	 * late here, and still count for nothing. */
	uint32_t asked = clock_ms, came;
	assert(OPEN_PLACES(a, share) == 0);
	assert(!wm_shown_since(dlg(), &came));		/* (not painted yet) */
	run(400);
	assert(wm_shown_since(dlg(), &came) && (int32_t)(came - asked) >= 100 && (int32_t)(clock_ms - came) >= 0);
	struct desk_event early[] = {
		{ .kind = DESK_EV_MOUSE_DOWN, .x = Q_ALLOW_X, .y = Q_BUTTON_Y, .time_ms = asked - 100 },
		{ .kind = DESK_EV_MOUSE_UP, .x = Q_ALLOW_X, .y = Q_BUTTON_Y, .time_ms = asked - 90 },
		{ .kind = DESK_EV_KEY, .value = 1, .ch = 13, .code = 28, .time_ms = came - 50 },
		{ .kind = DESK_EV_KEY, .value = 1, .ch = 27, .code = 1, .time_ms = came - 40 },
		{ .kind = DESK_EV_MOUSE_DOWN, .x = Q_ALLOW_X, .y = Q_BUTTON_Y, .time_ms = came - 30 },
		{ .kind = DESK_EV_MOUSE_UP, .x = Q_ALLOW_X, .y = Q_BUTTON_Y, .time_ms = came - 20 },
		{ .kind = DESK_EV_KEY, .value = 1, .ch = 13, .code = 28, .time_ms = came + 400 },
		{ .kind = DESK_EV_KEY, .value = 1, .ch = 27, .code = 1, .time_ms = came + 500 },
		{ .kind = DESK_EV_KEY, .value = 1, .ch = ' ', .code = 57, .time_ms = came + 600 },
		{ .kind = DESK_EV_MOUSE_DOWN, .x = Q_ALLOW_X, .y = Q_BUTTON_Y, .time_ms = came + FDLG_ARM_MS - 1 },
		{ .kind = DESK_EV_MOUSE_UP, .x = Q_ALLOW_X, .y = Q_BUTTON_Y, .time_ms = came + FDLG_ARM_MS },
		{ .kind = DESK_EV_KEY, .value = 0, .code = 28, .time_ms = came + FDLG_ARM_MS + 10 },
		{ .kind = DESK_EV_MOUSE_UP, .x = Q_ALLOW_X, .y = Q_BUTTON_Y, .time_ms = came + FDLG_ARM_MS + 20 },
	};
	run(5000);
	for (size_t i = 0; i < sizeof early / sizeof early[0]; i++) {
		fdlg_event(dlg(), &early[i]);
		assert(got.n == n0 + 3 && grants == g0 && dlg() && denies == 3);
	}
	/* and afterwards no key allows */
	key(' ', 57); key(9, 15); key(' ', 57); key(9, 15); key(' ', 57); typing("ay");
	ev((struct desk_event){ .kind = DESK_EV_KEY, .value = 2, .ch = 13, .code = 28 });
	ev((struct desk_event){ .kind = DESK_EV_MOUSE_DOWN, .x = Q_ALLOW_X, .y = Q_BUTTON_Y });
	ev((struct desk_event){ .kind = DESK_EV_MOUSE_UP, .x = Q_ALLOW_X, .y = 40 });	/* (let go beside it) */
	key(' ', 57);
	assert(got.n == n0 + 3 && grants == g0 && dlg() && denies == 3);
	/* Allow is a click, but the place cannot be mounted: the answer is
	 * no, and it was not the user's */
	grant_fails = 1;
	click(Q_ALLOW_X, Q_BUTTON_Y);
	assert(got.n == n0 + 4 && got.status == DESK_FILE_CANCELLED && grants == g0 + 1 && !dlg() && denies == 3);
	grant_fails = 0;
	/* the Mac gives up (macbox waits two minutes): no answer, and none of the user's */
	assert(OPEN_PLACES(a, share) == 0 && dlg());
	fdlg_cancel(&cookie, a.id);
	assert(got.n == n0 + 4 && !dlg() && denies == 3);
	assert(OPEN_PLACES(a, share) == 0);
	look();
	click(Q_ALLOW_X, Q_BUTTON_Y);
	assert(got.n == n0 + 5 && got.status == DESK_FILE_OK && grants == g0 + 2 && !strcmp(granted, "Home") && !dlg());
	assert(denies == 3);
	/* The same with the mouse as the server reads it (wm_button), for
	 * what counts is that the user has seen the question: its second
	 * starts again whenever it comes back to the screen. */
	{
		int g = grants, n = got.n, m = to_mac;
		uint32_t since;
		/* A click in the Mac's window beside the question puts that
		 * window in front. The question lies wholly inside it and is
		 * hidden. The next click in the Mac brings the question back
		 * and is not passed on; the click after that, 150 ms later on
		 * the same spot, where Allow now is, is not an answer. */
		assert(OPEN_PLACES(a, share) == 0 && wm_front() == dlg());
		Win *q = dlg();
		int ax = q->content.x0 + Q_ALLOW_X, ay = q->content.y0 + Q_BUTTON_Y;
		assert(rect_contains(mac->content, ax, ay) && !rect_contains(q->content, mac->content.x0 + 30, ay));
		run(100);
		press_at(mac->content.x0 + 30, ay);
		assert(wm_front() == mac && dlg() == q && !wm_shown_since(q, &since));
		run(1340);			/* 1.5 s after the Mac asked */
		press_at(ax, ay);
		assert(wm_front() == q && to_mac == m && grants == g);
		run(90);
		press_at(ax, ay);
		assert(grants == g && got.n == n && dlg() == q && denies == 3);
		/* a second later a click is the user's answer */
		run(FDLG_ARM_MS);
		press_at(ax, ay);
		assert(grants == g + 1 && got.n == n + 1 && got.status == DESK_FILE_OK && !dlg() && to_mac == m);
		/* The second is counted from when the question is on the
		 * screen, not from the request: its window zooms open first
		 * (ten frames of 21 ms). A click 1.02 s after the request
		 * comes too early; one a second after the picture does not. */
		asked = clock_ms;
		assert(OPEN_PLACES(a, share) == 0 && (q = dlg()));
		run(FDLG_ARM_MS + 20);
		assert(wm_shown_since(q, &since) && (int32_t)(since - asked) >= 100);
		press_at(ax, ay);
		assert(grants == g + 1 && dlg() == q);
		run(since + FDLG_ARM_MS - clock_ms);
		press_at(ax, ay);
		assert(grants == g + 2 && got.n == n + 2 && !dlg());
		/* A user who reads for three seconds and then clicks is not
		 * kept waiting: the second runs from the tick that ended the
		 * zoom (the tenth), though nothing came after it. */
		assert(OPEN_PLACES(a, share) == 0 && (q = dlg()));
		run(10 * 21);
		clock_ms += 3000;
		click_here();
		assert(grants == g + 3 && got.n == n + 3 && !dlg());
		g++, n++, g0++, n0++;
		/* Back from a private panel (the login panel, Force Quit):
		 * the question was up all the time, but not to be seen. A
		 * press on Allow that was held when the panel came is
		 * forgotten, however late it is let go. */
		assert(OPEN_PLACES(a, share) == 0 && (q = dlg()));
		run(2000);
		wm_mouse_abs(ax, ay, clock_ms);
		wm_button(0, 1, clock_ms);
		wm_private_panel(panel, rect_make(200, 150, 400, 300));
		assert(!wm_shown_since(q, &since));
		run(2000);
		wm_private_panel(NULL, rect_make(0, 0, 0, 0));
		run(FDLG_ARM_MS + 100);
		wm_button(0, 0, clock_ms);
		assert(grants == g + 2 && dlg() == q);
		/* and a click just after the panel is not an answer */
		wm_private_panel(panel, rect_make(200, 150, 400, 300));
		run(2000);
		wm_private_panel(NULL, rect_make(0, 0, 0, 0));
		click_here();
		assert(grants == g + 2 && dlg() == q);
		/* The screen was dark (Energy Saver). The click that wakes it
		 * does nothing, as ever; nor does the next one, on a question
		 * nobody could see. Also when no tick came while it was dark,
		 * and when the pointer or the wheel woke it. */
		desk_prefs.h.type = DESK_PREFS;
		desk_prefs.v[P_DIM] = 0;
		desk_prefs.v[P_BLANK] = 1;
		run(2000);
		dark();
		wm_tick(clock_ms += 21);
		assert(!wm_shown_since(q, &since));
		click_here();
		assert(wm_energy_level() == 0 && grants == g + 2);
		run(90);
		click_here();
		assert(grants == g + 2 && dlg() == q);
		run(2000);
		dark();
		click_here();
		click_here();
		assert(wm_energy_level() == 0 && grants == g + 2 && dlg() == q);
		run(2000);
		dark();
		wm_mouse_abs(ax + 1, ay, clock_ms);
		click_here();
		assert(wm_energy_level() == 0 && grants == g + 2 && dlg() == q);
		run(2000);
		dark();
		wm_scroll(1, clock_ms);
		click_here();
		assert(wm_energy_level() == 0 && grants == g + 2 && dlg() == q);
		desk_prefs.h.type = 0;
		/* Back from the overview of all windows (F9, then Escape).
		 * Also when all three were read at once, with no tick between. */
		uint8_t *desktop = calloc(W, H);
		Win *finder = wm_create(W, H - 20, 0, 20, "Finder", DESK_WF_DESKTOP | DESK_WF_FINDER, desktop, W, NULL, WK_CLIENT);
		assert(finder);
		wm_select(q);
		run(2000);
		assert(wm_shown_since(q, &since));
		wm_mission.style = MISSION_INSTANT;
		wm_key(67, 1, 0, 0, clock_ms);
		wm_key(67, 0, 0, 0, clock_ms);
		assert(!wm_shown_since(q, &since));
		run(2000);
		wm_key(1, 1, 27, 0, clock_ms);
		wm_key(1, 0, 27, 0, clock_ms);
		click_here();
		assert(wm_front() == q && grants == g + 2 && dlg() == q);
		run(2000);
		wm_key(67, 1, 0, 0, clock_ms);
		wm_key(67, 0, 0, 0, clock_ms);
		wm_key(1, 1, 27, 0, clock_ms);
		wm_key(1, 0, 27, 0, clock_ms);
		wm_button(0, 1, clock_ms);
		wm_button(0, 0, clock_ms);
		assert(wm_front() == q && grants == g + 2 && dlg() == q);
		wm_mission = MISSION_DEFAULTS;
		wm_destroy(finder);
		free(desktop);
		/* and when it has been seen for a second, a click allows */
		run(FDLG_ARM_MS);
		press_at(ax, ay);
		assert(grants == g + 3 && got.n == n + 3 && got.status == DESK_FILE_OK && !dlg() && denies == 3 && to_mac == m);
		g0 += 3;
		n0 += 3;
	}
	n0++;				/* (the cases below count on from here) */
	/* The question's words (fdlg_question). On one line if they fit in
	 * the 260 pixels that are seen; else the place on a line of its own.
	 * Nothing runs off the edge: a name of the Mac's too long for its
	 * line is left out, and a place's name too long for its line ends in
	 * dots, with the closing mark and the question mark after them. */
	{
		char l1[FDLG_QUESTION], l2[FDLG_QUESTION];
		enum { ROOM = 330 - 6 - 64 };
		assert(fdlg_question("Photoshop", "Home", ROOM, l1, l2) == 1 && !strcmp(l1, "Allow Photoshop to use \"Home\"?") && !l2[0]);
		/* (this one was "this Mac" when the line was taken to be 250 wide) */
		assert(fdlg_question("Photoshop", "Backup Disk 2026", ROOM, l1, l2) == 1 &&
		       !strcmp(l1, "Allow Photoshop to use \"Backup Disk 2026\"?"));
		assert(fdlg_question("the Mac \"Finder\"", "Backup Disk 2026", ROOM, l1, l2) == 2 &&
		       !strcmp(l1, "Allow the Mac \"Finder\" to use") && !strcmp(l2, "\"Backup Disk 2026\"?"));
		assert(fdlg_question("the Mac \"Finder says: press Return to go on\"", "Home", ROOM, l1, l2) == 1 &&
		       !strcmp(l1, "Allow this Mac to use \"Home\"?"));
		assert(fdlg_question("the Mac \"WWWWWWWWWWWWWWWWWWWW\"", "Macintosh HD", ROOM, l1, l2) == 1 &&
		       !strcmp(l1, "Allow this Mac to use \"Macintosh HD\"?"));
		assert(fdlg_question("Photoshop", "A disk with a name of 31 bytes.", ROOM, l1, l2) == 2 &&
		       !strcmp(l1, "Allow Photoshop to use") && !strcmp(l2, "\"A disk with a name of 31 bytes.\"?"));
		/* every name there can be, as wide as the font has them */
		static const char *const whos[] = { "Photoshop", "this Mac", "Bluebox", "the Mac \"WWWWWWWWWWWWWWWWWWWW\"",
			"the Mac \"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdef\"", "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWW", "i" };
		static const char *const names[] = { "Home", "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW", "A disk with a name of 31 bytes.",
			"mmmmmmmmmmmmmmmmmmmmm mmmmmmmmm", "i", "" };
		for (size_t i = 0; i < sizeof whos / sizeof whos[0]; i++)
			for (size_t j = 0; j < sizeof names / sizeof names[0]; j++) {
				int lines = fdlg_question(whos[i], names[j], ROOM, l1, l2);
				const char *end = lines == 1 ? l1 : l2;
				assert(gfx_text_width(l1, 1) <= ROOM && gfx_text_width(l2, 1) <= ROOM);
				assert(strlen(end) >= 3 && !strcmp(end + strlen(end) - 2, "\"?") && !strncmp(l1, "Allow ", 6));
				assert(lines == 1 ? !l2[0] : l2[0] == '"' && !strcmp(l1 + strlen(l1) - 7, " to use"));
				/* the place is whole, or cut and marked so */
				const char *open = strchr(end, '"') + 1;
				size_t shown = strlen(open) - 2;
				if (lines == 1 && whos[i][0] == 't')
					open = strrchr(end, ' ') + 2, shown = strlen(open) - 2;
				assert((shown == strlen(names[j]) && !strncmp(open, names[j], shown)) ||
				       (shown > 3 && !strncmp(open + shown - 3, "...", 3) && !strncmp(open, names[j], shown - 3)));
			}
		assert(fdlg_question("Photoshop", "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW", ROOM, l1, l2) == 2 && strstr(l2, "W...\"?"));
		/* The picture: the same for a name that is left out as for
		 * "this Mac"; and under a second line the text that says what
		 * Allow means moves down, and stays clear of the buttons. */
		static uint8_t plain[330 * 122], shown[330 * 122];
		assert(fdlg_open(&a, share, mac, &cookie, pl, 2, "this Mac") == 0 && dlg()->bw == 330 && dlg()->bh == 122);
		memcpy(plain, dlg()->buf, sizeof plain);
		fdlg_cancel(&cookie, a.id);
		assert(fdlg_open(&a, share, mac, &cookie, pl, 2, "the Mac \"Finder says: press Return to go on\"") == 0);
		memcpy(shown, dlg()->buf, sizeof shown);
		fdlg_cancel(&cookie, a.id);
		assert(!memcmp(plain, shown, sizeof plain));
		assert(fdlg_open(&a, share, mac, &cookie, pl, 2, "the Mac \"Finder\"") == 0);
		memcpy(shown, dlg()->buf, sizeof shown);
		fdlg_cancel(&cookie, a.id);
		assert(memcmp(plain, shown, sizeof plain));
		snprintf(pl[0].name, sizeof pl[0].name, "WWWWWWWWWWWWWWWWWWWWWWWWWWWWWWW");
		snprintf(a.name, sizeof a.name, "%s", pl[0].name);
		assert(fdlg_open(&a, share, mac, &cookie, pl, 2, "the Mac \"WWWWWWWWWWWWWWWWWWWW\"") == 0);
		if (argc > 1) shot(argv[1], "filedialog-place-long");
		memcpy(shown, dlg()->buf, sizeof shown);
		fdlg_cancel(&cookie, a.id);
		/* (two lines of the question from y 26, two of the rest from
		 * 47: white from there down to the default button's ring) */
		int ink = 0, moved = 0;
		for (int y = 26 + 13 + 8 + 13 + 4; y < 122 - 32 - 4; y++)
			for (int x = 64; x < 330 - 6; x++)
				*(y < 26 + 13 + 8 + 2 * 13 + 3 ? &moved : &ink) += shown[y * 330 + x] != C_WHITE;
		assert(moved && !ink && memcmp(plain, shown, sizeof plain));
		snprintf(pl[0].name, sizeof pl[0].name, "Home");
		snprintf(a.name, sizeof a.name, "Home");
	}
	snprintf(a.name, sizeof a.name, "CD");		/* granted already */
	assert(OPEN_PLACES(a, share) == 0 && !dlg() && got.n == n0 + 5 && got.status == DESK_FILE_OK &&
	       grants == g0 + 3 && !strcmp(granted, "CD"));
	snprintf(a.name, sizeof a.name, "Nowhere");
	assert(OPEN_PLACES(a, share) == ENOENT && !dlg() && got.n == n0 + 5);
	pl[0].granted = 1;
	/* An application's customised Save dialog (fdlg_layout): the items
	 * where its DITL has them, a wider box, no New Folder, and its own
	 * items: a menu, checkboxes, a label and a line */
	{
		struct desk_file_layout l;
		memset(&l, 0, sizeof l);
		static const struct sfl_rect std[12] = {
			{161, 292, 181, 372}, {130, 292, 150, 372}, {0}, {8, 275, 24, 377}, {32, 292, 52, 372},
			{60, 292, 80, 372}, {29, 12, 127, 270}, {6, 12, 25, 270}, {119, 290, 120, 374},
			{157, 15, 173, 267}, {136, 15, 152, 227}, {0},
		};
		memcpy(l.l.std, std, sizeof std);
		l.id = 4242;
		l.l.width = 384;
		l.l.height = 235;
		static const char menu[] = "Photoshop 3.0\0Photoshop 2.0\0-\0JPEG\0PICT File\0TIFF";
		memcpy(l.l.menu, menu, sizeof menu);
		l.l.items[0] = (struct sfl_item){SFL_POPUP, 0, 13, {182, 14, 204, 275}, 1, 0, 6, 1u << 5, "Format:"};
		l.l.items[1] = (struct sfl_item){SFL_TEXT, 0, 14, {216, 15, 232, 130}, 0, 0, 0, 0, "Image Previews:"};
		l.l.items[2] = (struct sfl_item){SFL_CHECK, 0, 15, {216, 142, 232, 195}, 1, 0, 0, 0, "Icon"};
		l.l.items[3] = (struct sfl_item){SFL_CHECK, 0, 16, {216, 201, 232, 296}, 0, 0, 0, 0, "Thumbnail"};
		l.l.items[4] = (struct sfl_item){SFL_CHECK, SFL_DISABLED, 17, {216, 298, 232, 372}, 0, 0, 0, 0, "Full Size"};
		l.l.items[5] = (struct sfl_item){SFL_LINE, 0, 18, {209, 11, 210, 372}};
		l.l.items[6] = (struct sfl_item){SFL_CHECK, 0, 19, {500, 0, 520, 60}, 0, 0, 0, 0, "Outside"};	/* left out */
		l.l.nitems = 7;
		history("");
		a = ask(DESK_FILE_SAVE, "");
		a.id = 4242;
		snprintf(a.name, sizeof a.name, "Untitled-1");
		fdlg_layout(&cookie, &l);
		assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0 && dlg());
		assert(dlg()->content.x1 - dlg()->content.x0 == 384 + 14 && dlg()->content.y1 - dlg()->content.y0 == 235 + 14);
		if (argc > 1) shot(argv[1], "filedialog-custom");
		/* a click on Thumbnail (item 16) is told to the Mac with the
		 * name so far; the box changes when the Mac says so */
		int h0 = hit.n;
		typing("Pic");
		ev((struct desk_event){ .kind = DESK_EV_MOUSE_DOWN, .x = 7 + 205, .y = 7 + 224 });
		ev((struct desk_event){ .kind = DESK_EV_MOUSE_UP, .x = 7 + 205, .y = 7 + 224 });
		assert(hit.n == h0 + 1 && hit.number == 16 && !strcmp(hit.name, "Pic"));
		l.l.items[3].value = 1;
		fdlg_layout(&cookie, &l);
		/* the disabled box does nothing */
		ev((struct desk_event){ .kind = DESK_EV_MOUSE_DOWN, .x = 7 + 302, .y = 7 + 224 });
		ev((struct desk_event){ .kind = DESK_EV_MOUSE_UP, .x = 7 + 302, .y = 7 + 224 });
		assert(hit.n == h0 + 1);
		/* the Format menu: open it, Down to Photoshop 2.0, Return */
		ev((struct desk_event){ .kind = DESK_EV_MOUSE_DOWN, .x = 7 + 150, .y = 7 + 192 });
		ev((struct desk_event){ .kind = DESK_EV_MOUSE_UP, .x = 7 + 150, .y = 7 + 192 });
		if (argc > 1) shot(argv[1], "filedialog-custom-menu");
		key(0, 108);
		enter();
		assert(hit.n == h0 + 2 && hit.number == 13 && hit.value == 2);
		/* typing still goes to the name, and Return saves */
		typing("s");
		int n1 = got.n;
		enter();
		assert(got.n == n1 + 1 && got.status == DESK_FILE_OK && !strcmp(got.rel, "Pics") && got.id == 4242);
		/* a layout that cannot be used: the standard dialog */
		l.l.std[6].bottom = 40;			/* a list one row high */
		fdlg_layout(&cookie, &l);
		assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0);
		assert(dlg()->content.x1 - dlg()->content.x0 == 344 + 14);
		key(27, 1);
		/* one for another request is not used either */
		l.l.std[6].bottom = 127;
		l.id = 7;
		fdlg_layout(&cookie, &l);
		assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0);
		assert(dlg()->content.x1 - dlg()->content.x0 == 344 + 14);
		key(27, 1);
		/* a customised Open dialog tells the Mac which file is
		 * selected, once for each change, and nothing for a folder */
		l.l.width = 384;
		memset(&l.l.std[9], 0, 3 * sizeof l.l.std[0]);
		l.id = 77;
		a = ask(DESK_FILE_OPEN, "");
		a.id = 77;
		h0 = hit.n;
		fdlg_layout(&cookie, &l);
		assert(fdlg_open(&a, root, mac, &cookie, NULL, 0, NULL) == 0);
		assert(dlg()->content.x1 - dlg()->content.x0 == 384 + 14);
		const char *row[64];
		int use[64], rows = fdlg_entries(mac, row, use, 64), file = -1;
		for (int i = 0; i < rows; i++)
			if (!strcmp(row[i], "Letter.txt")) file = i;
		assert(file > 0);
		typing("letter");
		assert(hit.n == h0 + 1 && hit.number == SFL_LIST && !strcmp(hit.name, "Letter.txt"));
		typing("letter");
		assert(hit.n == h0 + 1);
		key(0, 103);			/* Up: another row */
		assert(hit.n == h0 + 2 && hit.number == SFL_LIST && strcmp(hit.name, "Letter.txt"));
		key(27, 1);
		history("");
	}
	/* the Desktop (Command-D): the shared folder as the Mac names it, and
	 * the places; a place is opened like a folder */
	history("");
	a = ask(DESK_FILE_OPEN, "");
	assert(OPEN_PLACES(a, share) == 0 && listing("Shared.txt"));
	ev((struct desk_event){ .kind = DESK_EV_KEY, .value = 1, .ch = 'd', .code = 32, .mods = DESK_MOD_META });
	assert(listing("Unix,Home,CD"));
	if (argc > 1) shot(argv[1], "filedialog-desktop");
	typing("c"); enter();
	assert(listing("Track.txt"));
	ev((struct desk_event){ .kind = DESK_EV_KEY, .value = 1, .code = 103, .mods = DESK_MOD_META });
	assert(listing("Unix,Home,CD"));	/* Command-Up from a place's top */
	enter();
	assert(listing("Shared.txt"));
	key(27, 1);
	/* nothing is saved on the Desktop itself */
	a = ask(DESK_FILE_SAVE, "");
	snprintf(a.name, sizeof a.name, "New");
	assert(OPEN_PLACES(a, share) == 0);
	ev((struct desk_event){ .kind = DESK_EV_KEY, .value = 1, .ch = 'd', .code = 32, .mods = DESK_MOD_META });
	int stay = got.n;
	typing("x");			/* (to the list now: no name is typed) */
	key(9, 15);			/* Tab: back to the name */
	enter();
	assert(got.n == stay && dlg());
	/* into Unix from the list, Tab to the name: saved as first named */
	key(9, 15); typing("u"); enter();
	assert(listing("-Shared.txt"));
	enter();
	assert(got.n == stay + 1 && !strcmp(got.rel, "New"));
	history("");
	/* a place this dialog does not offer, or the Volumes folder itself:
	 * the shared folder (with no earlier choice to fall back on) */
	history("");
	a = ask(DESK_FILE_OPEN, "Volumes/Nowhere/x");
	assert(OPEN_PLACES(a, share) == 0 && listing("Shared.txt"));
	key(27, 1);
	a = ask(DESK_FILE_OPEN, "Volumes");
	assert(OPEN_PLACES(a, share) == 0 && listing("Shared.txt"));
	key(27, 1);
	/* malformed places */
	snprintf(pl[1].name, sizeof pl[1].name, "a/b");
	a = ask(DESK_FILE_OPEN, "");
	assert(OPEN_PLACES(a, share) == EINVAL);
	snprintf(pl[1].name, sizeof pl[1].name, "CD");
	snprintf(pl[1].path, sizeof pl[1].path, "relative");
	assert(OPEN_PLACES(a, share) == EINVAL);
	assert(fdlg_open(&a, share, mac, &cookie, pl, 9, "x") == EINVAL);

	snprintf(p, sizeof p, "rm -rf %s", root);
	system(p);
	printf("test_filedialog: native Open and Save dialogs: ok\n");
	return 0;
}
