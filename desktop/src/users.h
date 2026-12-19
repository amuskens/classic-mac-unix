/* Included by server.c. Password fields, input and rendering stay in
 * the server. No desktop protocol message can request an account change. */
#include <pwd.h>
#include <shadow.h>
#include "netshare.h"

enum { U_LIST = 1, U_ADD, U_PASSWORD, U_TOGGLE, U_LOCK, U_SWITCH, U_OUT, U_LOGIN, U_WAIT };
enum { UW = 412, UH = 254, VISIBLE_USERS = 7 };
typedef struct {
	char name[32];
	int admin, locked, blank;
} Person;
static struct {
	int page, field, count, index, first, admin, setup;
	Person people[64];
	char name[32], current[96], pass[96], again[96];
	char status[96];
	uint32_t retry, deadline;
	int failures, next;
} users;

static int person(const struct passwd *p)
{
	return p && p->pw_uid >= 501 && p->pw_uid < 60000 && p->pw_gid == 20 &&
	       *p->pw_name && strlen(p->pw_name) < sizeof users.name && *p->pw_name != '-' &&
	       strspn(p->pw_name, "abcdefghijklmnopqrstuvwxyz0123456789_-") == strlen(p->pw_name);
}

static void users_list(void)
{
	users.count = users.index = users.first = 0;
	setpwent();
	struct passwd *p;
	while (users.count < 64 && (p = getpwent())) {
		if (!person(p)) continue;
		Person *a = &users.people[users.count];
		*a = (Person){0};
		strcpy(a->name, p->pw_name);
		if (!strcmp(a->name, sess_name)) users.index = users.count;
		users.count++;
	}
	endpwent();
	struct group *g = getgrgid(80);
	for (int i = 0; i < users.count; i++) {
		Person *a = &users.people[i];
		if (g) for (char **m = g->gr_mem; *m; m++)
			if (!strcmp(*m, a->name)) a->admin = 1;
		struct spwd *s = getspnam(a->name);
		a->blank = s && !*s->sp_pwdp;
		a->locked = !s || *s->sp_pwdp == '!' || *s->sp_pwdp == '*';
	}
	if (users.index >= VISIBLE_USERS) users.first = users.index - VISIBLE_USERS + 1;
}

static int default_account(const char *name)
{
	FILE *f = fopen("/etc/autologin", "re");
	char text[64];
	int match = 0;
	if (f && fgets(text, sizeof text, f)) {
		text[strcspn(text, "\r\n")] = 0;
		match = !strcmp(text, name);
	}
	if (f) fclose(f);
	return match;
}

/* Fixed executable and arguments, never shell commands or passwords in argv. */
static int account_run(const char *input, char *const argv[])
{
	int fd[2];
	if (pipe2(fd, O_CLOEXEC)) return -1;
	pid_t child = fork();
	if (!child) {
		if (dup2(fd[0], 0) < 0) _exit(127);
		int nullfd = open("/dev/null", O_WRONLY);
		if (nullfd < 0 || dup2(nullfd, 1) < 0 || dup2(nullfd, 2) < 0) _exit(127);
		char *env[] = {"PATH=/usr/sbin:/usr/bin:/sbin:/bin", "HOME=/root", NULL};
		execve(argv[0], argv, env);
		_exit(127);
	}
	close(fd[0]);
	size_t len = strlen(input);
	int sent = child > 0 && write(fd[1], input, len) == (ssize_t)len;
	close(fd[1]);
	if (child < 0) return -1;
	int status;
	pid_t done;
	do done = waitpid(child, &status, 0); while (done < 0 && errno == EINTR);
	return sent && done == child && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static int verify_user(char *name, const char *pass)
{
	return account_run(pass, (char *[]){"/usr/bin/desk-auth", name, NULL});
}

static void clear_fields(void)
{
	explicit_bzero(users.current, sizeof users.current);
	explicit_bzero(users.pass, sizeof users.pass);
	explicit_bzero(users.again, sizeof users.again);
	users.name[0] = users.status[0] = 0;
	users.field = users.admin = 0;
}

static Rect user_bounds(void)
{
	return rect_make((screen.w-UW)/2, (screen.h-UH)/2, UW, UH);
}

static void user_button(Surface *s, int x, int w, const char *label, int active, int primary)
{
	Rect r = rect_make(x, 216, w, 24);
	gfx_frame(s, r, C_BLACK);
	if (primary) gfx_frame(s, rect_inset(r, -2), C_BLACK);
	gfx_text(s, x + (w-gfx_text_width(label, primary))/2, 232, label, active ? C_BLACK : C_GRAY4, primary);
}

static char *user_field(int i, const char **label)
{
	int page = users.page;
	if (page == U_OUT || page == U_WAIT || page == U_LIST) return NULL;
	if (page == U_LOGIN || page == U_SWITCH || page == U_ADD) {
		if (!i--) { *label = "Account name"; return users.name; }
	}
	if (page == U_LOGIN || page == U_SWITCH || page == U_LOCK) {
		if (!i) { *label = "Password"; return users.current; }
	} else {
		if (!users.setup && !i--) { *label = "Your password"; return users.current; }
		if (page == U_TOGGLE) return NULL;
		if (i == 0) { *label = "New password"; return users.pass; }
		if (i == 1) { *label = "Verify password"; return users.again; }
	}
	return NULL;
}

static void user_draw(Surface *s)
{
	static const char *titles[] = {"", "Users", "New User", "Change Password", "Account Access",
		"Screen Locked", "Switch User", "Log Out", "Log In", "Closing Mac OS"};
	static const char *actions[] = {"", "Done", "Create", "Save", "Apply", "Unlock", "Switch", "Log Out", "Log In", ""};
	int page = users.page;
	Person *a = &users.people[users.index];
	gfx_fill(s, s->clip, C_WHITE);
	gfx_frame(s, s->clip, C_BLACK);
	gfx_frame(s, rect_inset(s->clip, 3), C_BLACK);
	for (int i = 9; i < 21; i += 2) gfx_hline(s, 9, UW-9, i, C_BLACK);
	int width = gfx_text_width(titles[page], 1);
	gfx_fill(s, rect_make((UW-width)/2-7, 6, width+14, 18), C_WHITE);
	gfx_text(s, (UW-width)/2, 19, titles[page], C_BLACK, 1);
	char line[96];
	snprintf(line, sizeof line, "Logged in as %s", sess_name);
	if (page == U_LIST) {
		gfx_text(s, 16, 43, line, C_BLACK, 1);
		gfx_frame(s, rect_make(16, 51, UW-32, 130), C_BLACK);
		for (int i = users.first; i < users.count && i < users.first+VISIBLE_USERS; i++) {
			Person *p = users.people+i;
			int y = 53+18*(i-users.first);
			int ink = i == users.index ? C_WHITE : C_BLACK;
			if (i == users.index) gfx_fill(s, rect_make(18, y, UW-36, 18), C_BLACK);
			char short_name[32];
			strcpy(short_name, p->name);
			while (gfx_text_width(short_name, 0) > 160) short_name[strlen(short_name)-1] = 0;
			gfx_text(s, 23, y+13, short_name, ink, 0);
			gfx_text(s, 192, y+13, p->admin ? "Administrator" : "Standard", ink, 0);
			gfx_text(s, 295, y+13, p->locked ? "Disabled" : p->blank ? "No password" : "Enabled", ink, 0);
		}
		int admin = session_admin(), self = !strcmp(a->name, sess_name);
		user_button(s, 16, 72, "New...", admin, 0);
		user_button(s, 96, 110, "Password...", admin || self, 0);
		user_button(s, 214, 96, a->locked ? "Enable..." : "Disable...", admin && !self, 0);
	} else {
		if (page == U_LOCK) snprintf(line, sizeof line, "Unlock the desktop for %s", sess_name);
		if (page == U_LOGIN) strcpy(line, "Enter your Copland account name and password.");
		if (page == U_SWITCH) strcpy(line, "Switching ends this desktop and closes its applications.");
		if (page == U_PASSWORD) snprintf(line, sizeof line, "Set a password for %s", a->name);
		if (page == U_TOGGLE) snprintf(line, sizeof line, "%s login for %s?", a->locked ? "Enable" : "Disable", a->name);
		if (page == U_ADD) strcpy(line, "Account name: lower-case letters, numbers, - or _");
		if (page == U_WAIT) strcpy(line, "Waiting for Mac OS to shut down safely...");
		gfx_text(s, 16, 44, line, C_BLACK, 1);
		if (page == U_OUT) {
			gfx_text(s, 16, 87, "Log out and close your desktop applications?", C_BLACK, 1);
			gfx_text(s, 16, 113, "Save your documents and finish Terminal work first.", C_BLACK, 0);
		}
		const char *label;
		for (int i = 0; i < 4; i++) {
			char *p = user_field(i, &label);
			if (!p) break;
			int y = 55+i*29;
			gfx_text(s, 16, y+15, label, C_BLACK, 1);
			Rect r = rect_make(144, y, 250, 22);
			gfx_frame(s, r, C_BLACK);
			char mask[96];
			if (p != users.name) {
				memset(mask, '*', strlen(p));
				mask[strlen(p)] = 0;
				p = mask;
			}
			while (gfx_text_width(p, 0) > 235) p++;
			gfx_text(s, 150, y+15, p, C_BLACK, 0);
			if (i == users.field) {
				gfx_frame(s, rect_inset(r, -2), C_BLACK);
				gfx_vline(s, 151+gfx_text_width(p, 0), y+4, y+18, C_BLACK);
			}
		}
		if (page == U_LOCK || page == U_LOGIN || page == U_SWITCH) {
			about_emblem(s, 20, 119);
			gfx_text(s, 101, 144, "Copland OS", C_BLACK, 1);
			gfx_text(s, 101, 163, page == U_LOCK ? "Your applications are still running." :
			         page == U_SWITCH ? "Save your work before switching users." :
			         "Sign in to open your desktop.", C_BLACK, 0);
		}
		if (page == U_ADD) {
			gfx_frame(s, rect_make(145, 172, 12, 12), C_BLACK);
			if (users.admin) gfx_fill(s, rect_make(148, 175, 6, 6), C_BLACK);
			gfx_text(s, 164, 183, "Administrator", C_BLACK, 0);
		}
		if (page != U_LOCK && page != U_LOGIN) user_button(s, 221, 80, "Cancel", 1, 0);
	}
	gfx_text(s, 16, 202, users.status, C_BLACK, 0);
	if (page != U_WAIT) user_button(s, 319, 76, actions[page], 1, 1);
}

static void user_paint(void) { wm_private_panel(user_draw, user_bounds()); }

static void user_page(int page)
{
	clear_fields();
	users.page = page;
	users.setup = 0;
	if (!page) {
		wm_private_panel(NULL, (Rect){0});
		return;
	}
	if (page == U_LIST) users_list();
	if (page == U_PASSWORD && !strcmp(users.people[users.index].name, sess_name))
		users.setup = verify_user(sess_name, "") == 2;
	if (page == U_ADD || page == U_PASSWORD)
		strcpy(users.status, "Use at least 8 characters. Passwords are case-sensitive.");
	if (page == U_PASSWORD && !users.setup && users.people[users.index].locked)
		strcpy(users.status, "Setting a password also enables this account.");
	user_paint();
}

static void users_open(int cmd)
{
	if (input_shared) {
		wm_note("Users", "Cannot take exclusive control of input devices.", 300, 58, -1, -1);
		return;
	}
	if (!sess_uid || strcmp(sock_path, DESK_SOCKET_DEFAULT) || screen.w < UW || screen.h < UH) {
		wm_note("Users", "A standard desktop session is required.", 300, 58, -1, -1);
		return;
	}
	users_list();
	users.next = 0;
	int page = cmd == CMD_LOCK ? U_LOCK : cmd == CMD_SWITCH_USER ? U_SWITCH :
	           cmd == CMD_LOGOUT ? U_OUT : U_LIST;
	int auth = verify_user(sess_name, "");
	if (page != U_LIST && ((auth != 2 && auth != 3) || users.people[users.index].locked ||
	                       strcmp(users.people[users.index].name, sess_name))) {
		wm_note("Users", "No usable login for this desktop. Check Users first.", 300, 58, -1, -1);
		return;
	}
	if (page != U_LIST && auth == 2) {
		users.next = page;
		user_page(U_PASSWORD);
		strcpy(users.status, "First choose a password so you can sign back in.");
		user_paint();
		return;
	}
	if (page == U_LOCK) {
		sound.input = INPUT_OFF;
		sound.permission = sound.owner = sound.count = 0;
	}
	user_page(page);
}

static void user_error(const char *msg)
{
	explicit_bzero(users.current, sizeof users.current);
	explicit_bzero(users.pass, sizeof users.pass);
	explicit_bzero(users.again, sizeof users.again);
	users.field = users.page == U_SWITCH || users.page == U_LOGIN || users.page == U_ADD;
	snprintf(users.status, sizeof users.status, "%s", msg);
	user_paint();
}

static int user_check(char *name)
{
	if (users.failures && (int)(now_ms() - users.retry) < 0) {
		user_error("Please wait a moment before trying again.");
		return 0;
	}
	if (!verify_user(name, users.current)) {
		users.failures = 0;
		return 1;
	}
	if (users.failures < 5) users.failures++;
	users.retry = now_ms() + users.failures * 1000;
	user_error("Check the account and password, then try again.");
	return 0;
}

static int volumes_connected(void)
{
	DIR *dir = opendir(NETWORK_DIR);
	if (!dir) return errno != ENOENT;
	struct dirent *entry;
	while ((entry = readdir(dir))) if (*entry->d_name != '.') break;
	closedir(dir);
	return entry != NULL;
}

/* Re-exec to discard all client mappings, clipboard data, pending
 * events, window state, audio permissions and session credentials. */
static void enter_session(const char *target)
{
	char name[32];
	snprintf(name, sizeof name, "%.31s", target);
	clear_fields();
	if (sess_uid) {
		if (volumes_connected()) {
			users.page = U_LIST;
			users_list();
			user_error("Disconnect shared volumes in Go > Network first.");
			return;
		}
		for (int i = 0; i < MAX_CLIENTS; i++)
			if (clients[i]) shutdown(clients[i]->fd, SHUT_RDWR);
		unlink(sock_path);
	}
	if (*name)
		execl("/usr/bin/desk", "desk", "-v", "-u", name, "-s", "/etc/desk/session", (char *)NULL);
	else
		execl("/usr/bin/desk", "desk", "-v", "-L", (char *)NULL);
	/* Never expose a previous desktop if exec fails. */
	users.page = U_LOGIN;
	user_error("Could not start the desktop. Please try again.");
}

static void end_session(void)
{
	if (volumes_connected()) {
		user_error("Disconnect shared volumes in Go > Network first.");
		return;
	}
	Win *console = NULL;
	for (int i = 0; i < wm_nwins; i++) {
		Win *w = wm_wins[i];
		if (!w->cl || !(w->flags & DESK_WF_RAW) || w->phase == WM_PRELOADING) continue;
		if (w->phase != WM_HIDDEN || !(w->flags & WM_BOOT_MAC) || console) {
			user_error("Quit open Mac apps and shut down visible Macs first.");
			return;
		}
		console = w;
	}
	if (!console) { enter_session(users.name); return; }
	struct desk_event e = {.kind = DESK_EV_END_SESSION};
	plat_event(console, &e);
	explicit_bzero(users.current, sizeof users.current);
	users.deadline = now_ms()+20000;
	users.page = U_WAIT;
	*users.status = 0;
	user_paint();
}

static void users_tick(uint32_t now)
{
	if (users.page != U_WAIT) return;
	char names[32];
	if (!count_macs(names, sizeof names)) {
		enter_session(users.name);
		return;
	}
	if ((int)(now-users.deadline) >= 0) {
		user_page(0);
		plat_command(CMD_MACOS);
		wm_note("Log Out", "Finish shutting down Mac OS, then try again.", 300, 58, -1, -1);
	}
}

static void user_apply(void)
{
	Person *a = &users.people[users.index];
	int page = users.page;
	if (page == U_LIST) { user_page(0); return; }
	if (page == U_WAIT) return;
	if (page == U_LOCK) {
		if (user_check(sess_name)) user_page(0);
		return;
	}
	if (page == U_OUT) { end_session(); return; }
	if (page == U_LOGIN || page == U_SWITCH) {
		if (page == U_SWITCH && !strcmp(users.name, sess_name)) {
			user_error("Choose a different account.");
			return;
		}
		if (!user_check(users.name)) return;
		if (page == U_LOGIN) enter_session(users.name);
		else end_session();
		return;
	}
	int self = page == U_PASSWORD && !strcmp(a->name, sess_name);
	if (!self && !session_admin()) { user_error("Administrator access required."); return; }
	if (page == U_ADD) {
		if (!*users.name || *users.name == '-' || (*users.name >= '0' && *users.name <= '9') ||
		    strspn(users.name, "abcdefghijklmnopqrstuvwxyz0123456789_-") != strlen(users.name)) {
			user_error("Choose a short lower-case account name.");
			return;
		}
		char dir[48];
		struct stat st;
		snprintf(dir, sizeof dir, "/home/%s", users.name);
		if (getpwnam(users.name) || !lstat(dir, &st) || errno != ENOENT) {
			user_error("That account or home folder already exists.");
			return;
		}
	} else if (!person(getpwnam(a->name))) { user_error("Account unavailable."); return; }
	if (page != U_TOGGLE && (strlen(users.pass) < 8 || strcmp(users.pass, users.again))) {
		user_error("Enter matching passwords of at least 8 characters.");
		return;
	}
	if (!(self && users.setup && verify_user(sess_name, "") == 2) && !user_check(sess_name)) return;
	if (page == U_TOGGLE) {
		if (!strcmp(a->name, sess_name) || default_account(a->name) || a->blank) {
			user_error("Cannot toggle the current or automatic login account.");
			return;
		}
		if (account_run("", (char *[]){"/bin/busybox", "passwd", a->locked ? "-u" : "-l", a->name, NULL})) {
			user_error("Could not change account access.");
			return;
		}
	} else {
		if (page == U_ADD && account_run("", (char *[]){"/usr/sbin/mkuser", users.name,
		                                             users.admin ? "--admin" : NULL, NULL})) {
			user_error("Could not create the account. Check Users.");
			return;
		}
		char line[136];
		snprintf(line, sizeof line, "%s:%s\n", page == U_ADD ? users.name : a->name, users.pass);
		int failed = account_run(line, (char *[]){"/bin/busybox", "chpasswd", "-c", "sha256", NULL});
		explicit_bzero(line, sizeof line);
		if (failed) {
			users.next = 0;
			user_page(U_LIST);
			user_error("Password update failed. Check account access.");
			return;
		}
	}
	int next = users.next;
	users.next = 0;
	if (next) {
		users_open(next == U_LOCK ? CMD_LOCK : next == U_SWITCH ? CMD_SWITCH_USER : CMD_LOGOUT);
		return;
	}
	user_page(U_LIST);
	strcpy(users.status, "Account updated.");
	user_paint();
}

static void user_cancel(void)
{
	int page = users.page;
	if (page == U_LOGIN || page == U_LOCK) return;
	int list = !users.next && (page == U_ADD || page == U_PASSWORD || page == U_TOGGLE);
	users.next = 0;
	user_page(list ? U_LIST : 0);
}

static void user_input(int code, int ch)
{
	int x = wm_ptr_x-user_bounds().x0, y = wm_ptr_y-user_bounds().y0;
	int click = code == BTN_LEFT;
	int button = click && y >= 216 && y < 240;
	const char *label;
	if (code == KEY_ESC || (button && users.page != U_LIST && x >= 221 && x < 301)) {
		user_cancel();
		return;
	}
	if (code == KEY_ENTER || code == KEY_KPENTER || (button && x >= 319 && x < 395)) {
		user_apply();
		return;
	}
	if (users.page == U_LIST) {
		if (!users.count) return;
		if (code == KEY_UP && users.index) users.index--;
		if (code == KEY_DOWN && users.index+1 < users.count) users.index++;
		if (click && y >= 53 && y < 179 && x >= 18 && x < UW-18) {
			int row = users.first + (y-53)/18;
			if (row < users.count) users.index = row;
		}
		if (users.index < users.first) users.first = users.index;
		if (users.index >= users.first+VISIBLE_USERS) users.first = users.index-VISIBLE_USERS+1;
		Person *a = &users.people[users.index];
		int self = !strcmp(a->name, sess_name);
		if (button && x >= 96 && x < 206 && (self || session_admin())) user_page(U_PASSWORD);
		else if (button && session_admin() && ((x >= 16 && x < 88) || (!self && x >= 214 && x < 310))) {
			if (verify_user(sess_name, "") == 2)
				strcpy(users.status, "Use Password to set your own password first.");
			else user_page(x < 96 ? U_ADD : U_TOGGLE);
		}
	} else if (click) {
		if (users.page == U_ADD && y >= 169 && y <= 187 && x >= 140 && x < 304) users.admin ^= 1;
		if (x >= 144 && x < 394 && y >= 55 && y < 169 && user_field((y-55)/29, &label))
			users.field = (y-55)/29;
	} else if (code == KEY_TAB) {
		int n = 0;
		while (user_field(n, &label)) n++;
		if (n) users.field = (users.field+(mods & DESK_MOD_SHIFT ? n-1 : 1))%n;
	} else {
		char *p = user_field(users.field, &label);
		if (!p) return;
		size_t len = strlen(p), limit = p == users.name ? sizeof users.name : sizeof users.pass;
		if (code == KEY_BACKSPACE && len) p[len-1] = 0;
		else if (ch >= 32 && ch < 127 && len+1 < limit) { p[len] = ch; p[len+1] = 0; }
		else return;
	}
	user_paint();
}
