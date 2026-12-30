/* Included by server.c. Password fields, input and rendering stay in
 * the server. No desktop protocol message can request an account change:
 * the pages take input only from desk's own input devices (handle_input),
 * and a remote viewer is dropped while one is open (remote.h). */
#include <pwd.h>
#include <shadow.h>
#include <sys/statvfs.h>
#include "netshare.h"
#include "first_password.h"

/* U_FIRST is the first-password step (first_password.h): before a
 * desktop for an account without a password starts, or when that
 * account's password was emptied during its session. */
enum { U_LIST = 1, U_ADD, U_PASSWORD, U_TOGGLE, U_LOCK, U_SWITCH, U_OUT, U_LOGIN, U_WAIT, U_FIRST };
enum { UW = PANEL_W, UH = PANEL_H, VISIBLE_USERS = 7 };
/* While the step runs before a session, root's marker for the console
 * login (autologin waits on tty1) and for S49desktop */
#define NAMEUSER "/usr/sbin/nameuser"
#define FIRST_MARK "/run/desk/first-password"
typedef struct {
	char name[32];
	int admin, locked, blank;
} Person;
static struct {
	int page, field, count, index, first, admin;
	Person people[64];
	char name[32], current[96], pass[96], again[96];
	char status[96];
	uint32_t retry, deadline, check;
	int failures, next;
} users;
static FirstStep first;
static char **desk_argv;	/* desk's own command line, for the session after the step */
static char **desk_user;	/* the user's name in it */
/* Work for the step, or a restart or shutdown, in a child: the event loop
 * goes on, so the pointer moves and its watch turns meanwhile. */
static struct { pid_t pid; int power; uint32_t deadline; } job;
/* The shutting-down or restarting screen (power_screen.h), up from the
 * click until init stops desk: nothing else paints meanwhile. */
static struct { int on, restart, step; uint32_t next; } power_shown;
static void power_panel(Surface *s) { power_draw(s, power_shown.restart, power_shown.step); }
static Rect power_bounds(void) { return rect_make(0, 0, wm_screen->w, wm_screen->h); }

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

/* Fixed executable and arguments, never shell commands or passwords in argv.
 * Returns the child, which the caller or the main loop reaps. */
static pid_t account_start(const char *input, char *const argv[], int *sent)
{
	int fd[2];
	*sent = 0;
	if (pipe2(fd, O_CLOEXEC)) return -1;
	pid_t child = fork();
	if (!child) {
		setpriority(PRIO_PROCESS, 0, 0);	/* below desk: input comes first */
		if (dup2(fd[0], 0) < 0) _exit(127);
		int nullfd = open("/dev/null", O_WRONLY);
		if (nullfd < 0 || dup2(nullfd, 1) < 0 || dup2(nullfd, 2) < 0) _exit(127);
		char *env[] = {"PATH=/usr/sbin:/usr/bin:/sbin:/bin", "HOME=/root", NULL};
		execve(argv[0], argv, env);
		_exit(127);
	}
	close(fd[0]);
	size_t len = strlen(input);
	*sent = child > 0 && write(fd[1], input, len) == (ssize_t)len;
	close(fd[1]);
	return child;
}

static int account_run(const char *input, char *const argv[])
{
	int sent, status;
	pid_t child = account_start(input, argv, &sent);
	if (child < 0) return -1;
	pid_t done;
	do done = waitpid(child, &status, 0); while (done < 0 && errno == EINTR);
	return sent && done == child && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static int verify_user(char *name, const char *pass)
{
	return account_run(pass, (char *[]){"/usr/bin/desk-auth", name, NULL});
}

/* The account has no password (first_password.h, shadow_no_password():
 * also when /etc/shadow cannot be read or has no entry for it). Read here
 * (desk is root) rather than through desk-auth, so that a missing helper
 * cannot let a session start. */
static int no_password(const char *name)
{
	FILE *f = fopen("/etc/shadow", "re");
	int none = shadow_no_password(f, name);
	if (f) fclose(f);
	return none;
}

/* The file system that holds /etc/shadow is mounted read-only */
static int shadow_read_only(void)
{
	struct statvfs st;
	return !statvfs("/etc/shadow", &st) && (st.f_flag & ST_RDONLY);
}

/* chpasswd, as root, for every password the pages set */
static int set_password(const char *name, const char *pass)
{
	char line[136];
	snprintf(line, sizeof line, "%s:%s\n", name, pass);
	int failed = account_run(line, (char *[]){"/bin/busybox", "chpasswd", "-c", "sha256", NULL});
	explicit_bzero(line, sizeof line);
	return failed;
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
	gfx_button(s, rect_make(x, 216, w, 24), label, (primary ? BUTTON_DEFAULT : 0) | (active ? 0 : BUTTON_DISABLED));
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
		if (!i--) { *label = "Your password"; return users.current; }
		if (page == U_TOGGLE) return NULL;
		if (i == 0) { *label = "New password"; return users.pass; }
		if (i == 1) { *label = "Verify password"; return users.again; }
	}
	return NULL;
}

static void user_draw(Surface *s)
{
	static const char *titles[] = {"", "Users", "New User", "Change Password", "Account Access",
		"Screen Locked", "Switch User", "Log Out", "Log In", "Closing Bluebox", "Choose a Password"};
	static const char *actions[] = {"", "Done", "Create", "Save", "Apply", "Unlock", "Switch", "Log Out", "Log In", "", "Save"};
	int page = users.page;
	Person *a = &users.people[users.index];
	if (page == U_FIRST) {
		first_draw(s, &first);
		return;
	}
	user_frame(s, titles[page]);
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
		if (page == U_WAIT) strcpy(line, "Waiting for the Bluebox to shut down safely...");
		gfx_text(s, 16, 44, line, C_BLACK, 1);
		if (page == U_OUT) {
			gfx_text(s, 16, 87, "Log out and close your desktop applications?", C_BLACK, 1);
			gfx_text(s, 16, 113, "Save your documents and finish Terminal work first.", C_BLACK, 0);
		}
		const char *label;
		for (int i = 0; i < 4; i++) {
			const char *p = user_field(i, &label);
			if (!p) break;
			user_box(s, i, label, p, p != users.name, i == users.field);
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

static void user_paint(void) { if (!power_shown.on) wm_private_panel(user_draw, user_bounds()); }
static void user_update(const Rect *part, int n)
{
	if (!power_shown.on) wm_private_update(user_draw, user_bounds(), part, n);
}

/* The step also asks for the account's name when it is the one the image
 * ships: the automatic login account, uid 501, whose home folder no
 * session has used (every session leaves dot files there). */
static int first_rename(void)
{
	if (sess_uid != 501 || !default_account(sess_name) || access(NAMEUSER, X_OK)) return 0;
	DIR *dir = opendir(sess_home);
	if (!dir) return 0;
	int fresh = 1;
	struct dirent *e;
	while (fresh && (e = readdir(dir)))
		if (*e->d_name == '.' && strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) fresh = 0;
	closedir(dir);
	return fresh;
}

/* The first-password step for the session's user. BOOT: before the
 * session's programs start (desk_server_main), with Restart and Shut Down
 * as the only other ways out; otherwise during a session whose password
 * was emptied (doas passwd -d), with Cancel. The only page that sets a
 * password without asking for the current one, and only while the
 * account has none (checked again before chpasswd). */
static void first_open(int boot, const char *status)
{
	clear_fields();
	first_clear(&first);
	first.busy = first.down = 0;
	first.rename = boot && first_rename();
	snprintf(first.user, sizeof first.user, "%.31s", sess_name);
	first.field = 0;
	first.selected = first.rename;
	snprintf(first.name, sizeof first.name, "%.31s", sess_name);
	first.admin = session_admin();
	first.boot = boot;
	snprintf(first.status, sizeof first.status, "%s", status ? status :
	         input_shared ? "Cannot take exclusive control of the keyboard." : "");
	users.page = U_FIRST;
	users.check = now_ms() + 1000;
	if (boot && !strcmp(sock_path, DESK_SOCKET_DEFAULT)) {
		int fd = open(FIRST_MARK, O_WRONLY | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0644);
		if (fd >= 0) close(fd);
	}
	user_paint();
}

/* The step is done (the account has a password): the session starts in a
 * new desk, as enter_session() does, with this desk's own command line,
 * which now passes the check in desk_server_main. It shows the welcome
 * splash: not the picture rcS painted at boot, which the step covered. */
static void first_done(void)
{
	first_clear(&first);
	if (desk_user) *desk_user = sess_name;
	unsetenv("DESK_SPLASH_PAINTED");
	setenv("DESK_WELCOME", "1", 1);
	LOG("first password: %s has a password now; starting the session", sess_name);
	execv("/usr/bin/desk", desk_argv);
	LOG("first password: cannot restart desk: %s", strerror(errno));
	first_busy(&first, 0);
	wm_wait_cursor(0);
	snprintf(first.status, sizeof first.status, "Could not start the desktop. Restart the computer.");
	user_paint();
}

static void user_page(int page)
{
	clear_fields();
	users.page = page;
	if (!page) {
		if (!power_shown.on) wm_private_panel(NULL, (Rect){0});
		return;
	}
	if (page == U_LIST) users_list();
	if (page == U_PASSWORD && !strcmp(users.people[users.index].name, sess_name) &&
	    no_password(sess_name)) {
		first_open(0, NULL);
		return;
	}
	if (page == U_ADD || page == U_PASSWORD)
		strcpy(users.status, "Use 8 to 64 characters. Passwords are case-sensitive.");
	if (page == U_PASSWORD && users.people[users.index].locked)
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
		first_open(0, "First choose a password so you can sign back in.");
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
	/* The screen shows this desk, not rcS's splash: a session that
	 * holds the startup picture for the Bluebox (server.c
	 * bluebox_at_login) paints it afresh */
	unsetenv("DESK_SPLASH_PAINTED");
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

/* While the step waits before a session: a password set some other way
 * (by root, for example from a root shell on the serial port) also ends
 * it. (passwd at tty1 cannot: its console login waits meanwhile.) */
static int users_timeout(uint32_t now, int timeout)
{
	if (!job.power && (users.page != U_FIRST || !first.boot)) return timeout;
	int t = (int)((job.power ? job.deadline : users.check) - now);
	if (power_shown.on && (int)(power_shown.next - now) < t) t = (int)(power_shown.next - now);
	if (t < 0) t = 0;
	return timeout < 0 || t < timeout ? t : timeout;
}

static void power_failed(void);
static void users_tick(uint32_t now)
{
	if (job.power && (int)(now - job.deadline) >= 0) {
		power_failed();	/* init never stopped us: let the user try again */
		return;
	}
	if (power_shown.on && (int)(now - power_shown.next) >= 0) {
		power_shown.step = power_pole_step(now);
		power_shown.next = now + POWER_POLE_MS - now % POWER_POLE_MS;
		Rect bar = power_bar(wm_screen->w, wm_screen->h);
		wm_private_update(power_panel, power_bounds(), &bar, 1);
	}
	if (job.power) return;
	if (users.page == U_FIRST && first.boot && !first.busy && (int)(now - users.check) >= 0) {
		users.check = now + 1000;
		if (!no_password(sess_name)) first_done();
		return;
	}
	if (users.page != U_WAIT) return;
	char names[32];
	if (!count_macs(names, sizeof names)) {
		enter_session(users.name);
		return;
	}
	if ((int)(now-users.deadline) >= 0) {
		user_page(0);
		plat_command(CMD_MACOS);
		wm_note("Log Out", "Finish shutting down the Bluebox, then try again.", 300, 58, -1, -1);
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
		/* An account without a password yet: its desktop starts with the
		 * first-password step (desk_server_main), as BusyBox's login lets
		 * it in without asking. */
		if (verify_user(users.name, "") != 2 && !user_check(users.name)) return;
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
	int verdict = page == U_TOGGLE ? PASS_OK : pass_check(users.pass, users.again);
	if (verdict != PASS_OK) {
		user_error(pass_message(verdict));
		return;
	}
	/* Always the current password of the session's user: only the step
	 * (U_FIRST) sets a first one without it. */
	if (!user_check(sess_name)) return;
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
		if (set_password(page == U_ADD ? users.name : a->name, users.pass)) {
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

static void first_saved(int rc);
static void first_save(void)
{
	/* Only while the account still has no password: never a way round
	 * the current password once there is one. */
	if (!no_password(sess_name)) {
		if (first.boot) { first_done(); return; }
		first_clear(&first);
		users.next = 0;
		user_page(U_LIST);
		user_error("This account has a password now.");
		return;
	}
	int rename = first.rename && strcmp(first.user, sess_name);
	if (rename) {
		char dir[48];
		struct stat st;
		snprintf(dir, sizeof dir, "/home/%s", first.user);
		if (getpwnam(first.user) || !lstat(dir, &st)) {
			first_name_error(&first, NAME_TAKEN);
			user_paint();
			return;
		}
	}
	/* chpasswd's line on standard input, for nameuser too */
	char line[136];
	int sent;
	snprintf(line, sizeof line, "%s:%s\n", rename ? first.user : sess_name, first.pass);
	job.pid = rename ? account_start(line, (char *[]){NAMEUSER, sess_name, first.user, NULL}, &sent)
	                 : account_start(line, (char *[]){"/bin/busybox", "chpasswd", "-c", "sha256", NULL}, &sent);
	explicit_bzero(line, sizeof line);
	first_clear(&first);
	first_busy(&first, FIRST_SAVE);
	wm_wait_cursor(1);
	user_paint();
	if (job.pid < 0) first_saved(-1);
}

/* The child of first_save ended with RC */
static void first_saved(int rc)
{
	job.pid = 0;
	first_busy(&first, 0);
	wm_wait_cursor(0);
	if (first.rename && strcmp(first.user, sess_name)) {
		/* nameuser: renamed, whatever became of the password? */
		char old[sizeof sess_name];
		strcpy(old, sess_name);
		if (lookup_user(first.user)) {
			LOG("first password: account %s renamed to %s", old, sess_name);
			snprintf(first.name, sizeof first.name, "%.31s", sess_name);
		} else {
			LOG("first password: could not rename %s to %s (%d)", old, first.user, rc);
			if (rc == 3) first_name_error(&first, NAME_TAKEN);
			else first_error(&first, shadow_read_only() ? first_failure(1) :
			                 "The user name could not be changed. Try again.");
			user_paint();
			return;
		}
	}
	if (rc || no_password(sess_name)) {
		int ro = shadow_read_only();
		LOG("first password: chpasswd failed for %s%s", sess_name, ro ? " (/etc is read-only)" : "");
		snprintf(first.status, sizeof first.status, "%s", first_failure(ro));
		user_paint();
		return;
	}
	LOG("first password: set for %s at the screen", sess_name);
	if (first.boot) {
		first_busy(&first, FIRST_SAVE);
		snprintf(first.status, sizeof first.status, "Opening your desktop...");
		wm_wait_cursor(1);
		user_paint();
		first_done();
		return;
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

/* Special > Restart and Shut Down, the Users pages and the step's
 * buttons. The screen says so at once, before poweroff or reboot: init
 * does the rest (/etc/init.d/shutdown, which also syncs), several seconds
 * on a 68030, and paints nothing. Until it stops desk the pointer is a
 * watch and the screen stays up. */
static void power_start(int cmd)
{
	int sent;
	if (job.pid || job.power) return;
	job.power = cmd;
	uint32_t now = now_ms();
	job.deadline = now + 90000;
	wm_wait_cursor(1);
	if (users.page == U_FIRST) {
		first_clear(&first);
		first_busy(&first, cmd == CMD_SHUTDOWN ? FIRST_SHUTDOWN : FIRST_RESTART);
	}
	power_shown.on = 1;
	power_shown.restart = cmd == CMD_RESTART;
	power_shown.step = power_pole_step(now);
	power_shown.next = now + POWER_POLE_MS - now % POWER_POLE_MS;
	wm_private_panel(power_panel, power_bounds());
	LOG("%s screen shown", cmd == CMD_SHUTDOWN ? "shutting down" : "restarting");
	job.pid = account_start("", (char *[]){cmd == CMD_SHUTDOWN ? "/sbin/poweroff" : "/sbin/reboot", NULL}, &sent);
	if (job.pid < 0) power_failed();
}

static void power_failed(void)
{
	job.pid = 0;
	job.power = 0;
	power_shown.on = 0;
	wm_wait_cursor(0);
	LOG("could not request a system shutdown");
	/* (the desktop, then the page that was open over it) */
	wm_private_panel(NULL, (Rect){0});
	if (users.page) user_paint();
	if (users.page == U_FIRST) {
		first_busy(&first, 0);
		snprintf(first.status, sizeof first.status, "The computer did not respond. Try again.");
		user_paint();
	} else
		wm_note("Copland", "Could not request a system shutdown.", 320, 96, -1, -1);
}

/* From the main loop, for each child that ended */
static void users_reaped(pid_t child, int status)
{
	if (child != job.pid || !child) return;
	int rc = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
	job.pid = 0;
	if (!job.power) first_saved(rc);
	else if (rc) power_failed();
}

static void first_key(int kind, int ch)
{
	int x = wm_ptr_x-user_bounds().x0, y = wm_ptr_y-user_bounds().y0;
	FirstStep was = first;
	int did = first_input(&first, kind, ch, x, y);
	Rect part[FIRST_PARTS];
	int n = did == FIRST_DRAW ? first_changed(&was, &first, part) : 0;
	pass_wipe(&was, sizeof was);
	switch (did) {
	case FIRST_DRAW: user_update(part, n); break;
	case FIRST_SAVE: first_save(); break;
	case FIRST_CANCEL:
		first_clear(&first);
		users.next = 0;
		user_page(0);
		break;
	case FIRST_RESTART: power(CMD_RESTART); break;
	case FIRST_SHUTDOWN: power(CMD_SHUTDOWN); break;
	}
}

static void user_cancel(void)
{
	int page = users.page;
	if (page == U_LOGIN || page == U_LOCK || page == U_FIRST) return;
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
	if (power_shown.on) return;	/* shutting down: nothing to press */
	if (code == USER_RELEASE && users.page != U_FIRST) return;
	if (users.page == U_FIRST) {
		if (code == KEY_TAB) ch = mods & DESK_MOD_SHIFT ? -1 : 0;
		first_key(click ? FIRST_CLICK : code == USER_RELEASE ? FIRST_RELEASE : code == KEY_ESC ? FIRST_ESC :
		          code == KEY_ENTER || code == KEY_KPENTER ? FIRST_ENTER :
		          code == KEY_TAB ? FIRST_TAB : code == KEY_BACKSPACE ? FIRST_BACK : FIRST_KEY, ch);
		return;
	}
	if (code == KEY_ESC || (button && users.page != U_LIST && x >= 221 && x < 301)) {
		user_cancel();
		return;
	}
	if (code == KEY_ENTER || code == KEY_KPENTER || (button && x >= 319 && x < 395)) {
		user_apply();
		return;
	}
	Rect part[3];
	int n = 0, focus = users.field;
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
		if (users.page != U_LIST) return;	/* painted already */
		part[n++] = rect_make(16, 51, UW-32, 130);
		part[n++] = user_status_part();
		part[n++] = user_buttons_part();
	} else if (click) {
		if (users.page == U_ADD && y >= 169 && y <= 187 && x >= 140 && x < 304) {
			users.admin ^= 1;
			part[n++] = rect_make(145, 172, 12, 12);
		}
		if (x >= 144 && x < 394 && y >= 55 && y < 169 && user_field((y-55)/29, &label))
			users.field = (y-55)/29;
	} else if (code == KEY_TAB) {
		int rows = 0;
		while (user_field(rows, &label)) rows++;
		if (rows) users.field = (users.field+(mods & DESK_MOD_SHIFT ? rows-1 : 1))%rows;
	} else {
		char *p = user_field(users.field, &label);
		if (!p) return;
		size_t len = strlen(p), limit = p == users.name ? sizeof users.name : sizeof users.pass;
		/* a new password: at most PASS_MAX, and say so */
		if ((p == users.pass || p == users.again) && ch >= 32 && ch < 127 && len >= PASS_MAX) {
			snprintf(users.status, sizeof users.status, "%s", pass_message(PASS_LONG));
			part[0] = user_status_part();
			user_update(part, 1);
			return;
		}
		if (code == KEY_BACKSPACE && len) p[len-1] = 0;
		else if (ch >= 32 && ch < 127 && len+1 < limit) { p[len] = ch; p[len+1] = 0; }
		else return;
		part[n++] = user_box_part(focus);
	}
	if (focus != users.field) {
		part[n++] = user_box_part(focus);
		part[n++] = user_box_part(users.field);
	}
	user_update(part, n);
}
