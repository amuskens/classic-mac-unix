/*
 * mactool - Remote Toolbox command-line tools (docs/remote-toolbox.md).
 * One binary, called by the name of a link:
 *
 *   macalert [-i INFO] [-b BUTTON]... [--default B] [--cancel B]
 *            [--icon note|caution|stop|none] [-t SECS] [-p] MESSAGE
 *   macask   [-d DEFAULT] [-b BUTTON]... [-t SECS] PROMPT
 *   macdialog [--title T] [--text TEXT] [--field NAME=LABEL[=DEFAULT]]
 *            [--check NAME=LABEL[=1]] [-b BUTTON]... [-t SECS] [--shell]
 *   macfile open [--type TYPE]... [--dir DIR] [--mac]
 *   macfile save [--name NAME] [--prompt TEXT] [--dir DIR] [--mac]
 *   maccopy [--desk|--mac] [TEXT...]   (no TEXT: standard input)
 *   macpaste [--desk|--mac]
 *   mactool ping | mactool COMMAND ARGS...
 *
 * They talk to one of the calling user's Macs through its Unix socket:
 * $MACBOX_TOOLBOX if set ("off": none), else
 * /run/macbox/<uid>/$MACBOX_INSTANCE/toolbox, else the only Mac of the user
 * that runs (with several, the console Mac "main"). In a Mac's Linux
 * Terminal both are set to that Mac.
 * maccopy and macpaste use the native desktop's session clipboard instead
 * (/run/desk/socket, or $DESK_SOCKET; docs/desktop.md "Clipboard") when the
 * desktop runs and neither variable is set, or with --desk; --mac forces
 * the Mac's own. Exit status of the
 * dialogs: the 0-based index of the button that was clicked (the first
 * button, the default, is 0); errors use the codes in usage() below.
 *
 * (C) 2026 apple-linux project, GPL v2.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <dirent.h>
#include <poll.h>
#include <time.h>

#include "rtb_proto.h"
#include "rtb_charset.h"
#include "../desktop/src/deskproto.h"

/* exit codes (sysexits.h values) */
#define X_USAGE		64
#define X_DATAERR	65
#define X_UNAVAIL	69
#define X_SOFTWARE	70
#define X_OSERR		71
#define X_TEMPFAIL	75
#define X_NOPERM	77
#define X_TIMEOUT	124
#define X_CANCELLED	125

static const char *prog = "mactool";

static void usage(void) __attribute__((noreturn));
static void usage(void)
{
	fprintf(stderr,
	    "usage:\n"
	    "  macalert [-i INFO] [-b BUTTON]... [--default B] [--cancel B]\n"
	    "           [--icon note|caution|stop|none] [-t SECS] [-p] MESSAGE\n"
	    "  macask [-d DEFAULT] [-b BUTTON]... [-t SECS] [-p] PROMPT\n"
	    "  macdialog [--title T] [--text TEXT] [--field NAME=LABEL[=DEFAULT]]\n"
	    "            [--check NAME=LABEL[=1]] [-b BUTTON]... [-t SECS] [--shell]\n"
	    "  macfile open [--type TYPE]... [--dir DIR] [--mac]\n"
	    "  macfile save [--name NAME] [--prompt TEXT] [--dir DIR] [--mac]\n"
	    "  maccopy [--desk|--mac] [TEXT...]  (no TEXT: copies standard input)\n"
	    "  macpaste [--desk|--mac]\n"
	    "  mactool ping | mactool catalog | mactool apple NAME | mactool panel NAME | mactool launch Volume:Folder:File\n"
	    "Buttons are laid out from the right in the order given; the first is the\n"
	    "default (Return). Exit status: index of the clicked button (0 = first);\n"
	    "1 = no text (macpaste) or Cancel; 2 = file not in the shared folder;\n"
	    "64 usage, 65 too large, 69 macbox or its Mac agent not running,\n"
	    "70 protocol error, 71 Mac error, 75 busy, 77 not allowed, 124 timed out,\n"
	    "125 cancelled.\n");
	exit(X_USAGE);
}

static void die(int code, const char *fmt, const char *arg) __attribute__((noreturn));
static void die(int code, const char *fmt, const char *arg)
{
	fprintf(stderr, "%s: ", prog);
	fprintf(stderr, fmt, arg);
	fputc('\n', stderr);
	exit(code);
}

/* ------------------------------------------------------------ frames */

typedef struct { unsigned char *p; size_t n, cap; } Buf;

static void need(Buf *b, size_t more)
{
	if (b->n + more > b->cap) {
		size_t cap = b->cap ? b->cap * 2 : 256;
		while (cap < b->n + more) cap *= 2;
		b->p = realloc(b->p, cap);
		if (!b->p) die(X_OSERR, "out of memory%s", "");
		b->cap = cap;
	}
}
static void put8(Buf *b, unsigned v) { need(b, 1); b->p[b->n++] = (unsigned char)v; }
static void put16(Buf *b, unsigned v) { put8(b, v >> 8); put8(b, v); }
static void put32(Buf *b, uint32_t v) { put16(b, v >> 16); put16(b, v & 0xFFFF); }
static void putbytes(Buf *b, const void *d, size_t n) { need(b, n); if (n) memcpy(b->p + b->n, d, n); b->n += n; }
static uint16_t get16(const unsigned char *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t get32(const unsigned char *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | p[2] << 8 | p[3]; }

static void field(Buf *b, unsigned tag, const void *d, size_t n)
{
	if (n > 0xFFFF) die(X_DATAERR, "text too long%s", "");
	put16(b, tag); put16(b, (unsigned)n); putbytes(b, d, n);
}
static void fstr(Buf *b, unsigned tag, const char *s) { field(b, tag, s, strlen(s)); }
static void fu16(Buf *b, unsigned tag, unsigned v) { put16(b, tag); put16(b, 2); put16(b, v); }
static void fu32(Buf *b, unsigned tag, uint32_t v) { put16(b, tag); put16(b, 4); put32(b, v); }

static void begin(Buf *b, unsigned type)
{
	b->n = 0;
	put32(b, RTB_MAGIC); put16(b, RTB_VERSION); put16(b, type);
	put32(b, (uint32_t)getpid()); put32(b, 0); put32(b, 0);
}
static void end(Buf *b)
{
	uint32_t n = (uint32_t)(b->n - RTB_HDR);
	b->p[16] = n >> 24; b->p[17] = n >> 16; b->p[18] = n >> 8; b->p[19] = n;
}

/* A parsed reply */
typedef struct { int32_t status; unsigned char *payload; uint32_t len; } Reply;

static int next_field(const Reply *r, uint32_t *pos, unsigned *tag, const unsigned char **d, unsigned *n)
{
	if (*pos + 4 > r->len) return 0;
	*tag = get16(r->payload + *pos);
	*n = get16(r->payload + *pos + 2);
	if (*pos + 4 + *n > r->len) return 0;
	*d = r->payload + *pos + 4;
	*pos += 4 + *n;
	return 1;
}

static int find_u16(const Reply *r, unsigned want, unsigned *out)
{
	uint32_t pos = 0; unsigned tag, n; const unsigned char *d;
	while (next_field(r, &pos, &tag, &d, &n))
		if (tag == want && n == 2) { *out = get16(d); return 1; }
	return 0;
}

static const char *sock_path(void)
{
	static char path[108];
	const char *e = getenv("MACBOX_TOOLBOX");
	if (e && *e) {
		if (strcmp(e, "off") == 0)
			die(X_UNAVAIL, "no Remote Toolbox here (MACBOX_TOOLBOX=off)%s", "");
		return e;
	}
	const char *inst = getenv("MACBOX_INSTANCE");
	if (inst && *inst) {
		if (strchr(inst, '/') || strcmp(inst, ".") == 0 || strcmp(inst, "..") == 0)
			die(X_USAGE, "bad MACBOX_INSTANCE %s", inst);
		snprintf(path, sizeof path, "/run/macbox/%d/%s/toolbox", (int)getuid(), inst);
		return path;
	}
	/* the user's Macs that run: one socket each */
	char dir[48], found[64] = "", p[108];
	int n = 0, have_main = 0;
	snprintf(dir, sizeof dir, "/run/macbox/%d", (int)getuid());
	DIR *d = opendir(dir);
	struct dirent *de;
	struct stat st;
	while (d && (de = readdir(d)) != NULL) {
		if (de->d_name[0] == '.' || strlen(de->d_name) > 40) continue;
		snprintf(p, sizeof p, "%s/%s/toolbox", dir, de->d_name);
		if (lstat(p, &st) != 0 || !S_ISSOCK(st.st_mode)) continue;
		if (strcmp(de->d_name, "main") == 0) have_main = 1;
		if (!n++) snprintf(found, sizeof found, "%s", de->d_name);
	}
	if (d) closedir(d);
	if (n > 1 && !have_main)
		die(X_USAGE, "several of your Macs run; say which with MACBOX_INSTANCE=NAME%s", "");
	snprintf(path, sizeof path, "%s/%s/toolbox", dir, n == 1 ? found : "main");
	return path;
}

static int exit_for(int32_t st)
{
	switch (st) {
	case RTB_OK: return 0;
	case RTB_E_NOAGENT:
		die(X_UNAVAIL, "the Mac agent (Linux Toolbox) is not running in macbox%s", "");
	case RTB_E_BUSY: die(X_TEMPFAIL, "macbox is busy with other requests%s", "");
	case RTB_E_TIMEOUT: return X_TIMEOUT;
	case RTB_E_CANCELLED: return X_CANCELLED;
	case RTB_E_TOOBIG: die(X_DATAERR, "request too large%s", "");
	case RTB_E_EMPTY: return 1;
	case RTB_E_NOTSHARED: return 2;
	case RTB_E_PERM: die(X_NOPERM, "not allowed%s", "");
	case RTB_E_MAC: die(X_OSERR, "a Mac Toolbox call failed%s", "");
	case RTB_E_VERSION: die(X_SOFTWARE, "macbox speaks another protocol version%s", "");
	default: {
		char s[16];
		snprintf(s, sizeof s, "%d", (int)st);
		die(X_SOFTWARE, "protocol error (status %s)", s);
	}
	}
	return X_SOFTWARE;
}

/* Send one request and wait for its reply. timeout_s 0 = wait forever. */
static Reply transact(Buf *req, int timeout_s)
{
	struct sockaddr_un sa;
	const char *path = sock_path();
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	Reply r;
	unsigned char hdr[RTB_HDR];
	size_t got = 0, off = 0;
	time_t deadline = timeout_s ? time(NULL) + timeout_s : 0;

	if (fd < 0) die(X_OSERR, "socket: %s", strerror(errno));
	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	if (strlen(path) >= sizeof sa.sun_path) die(X_USAGE, "socket path too long: %s", path);
	strcpy(sa.sun_path, path);
	if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0) {
		if (errno == EACCES || errno == EPERM)
			die(X_NOPERM, "no permission to use %s (another user's macbox?)", path);
		die(X_UNAVAIL, "macbox is not running (no Remote Toolbox at %s)", path);
	}
	end(req);
	while (off < req->n) {
		ssize_t w = send(fd, req->p + off, req->n - off, MSG_NOSIGNAL);
		if (w < 0) { if (errno == EINTR) continue; die(X_UNAVAIL, "send: %s", strerror(errno)); }
		off += (size_t)w;
	}
	r.payload = NULL;
	r.len = 0;
	for (;;) {
		struct pollfd p;
		int ms = -1;
		ssize_t n;
		if (deadline) {
			time_t left = deadline - time(NULL);
			if (left <= 0) die(X_TIMEOUT, "no answer from macbox%s", "");
			ms = (int)left * 1000;
		}
		p.fd = fd; p.events = POLLIN;
		if (poll(&p, 1, ms) < 0) { if (errno == EINTR) continue; die(X_OSERR, "poll: %s", strerror(errno)); }
		if (!p.revents) continue;
		if (got < RTB_HDR) {
			n = recv(fd, hdr + got, RTB_HDR - got, 0);
		} else {
			n = recv(fd, r.payload + (got - RTB_HDR), r.len - (got - RTB_HDR), 0);
		}
		if (n < 0) { if (errno == EINTR) continue; die(X_UNAVAIL, "recv: %s", strerror(errno)); }
		if (n == 0) die(X_UNAVAIL, "macbox closed the connection%s", "");
		got += (size_t)n;
		if (got == RTB_HDR) {
			if (get32(hdr) != RTB_MAGIC || get16(hdr + 6) != RTB_T_REPLY)
				die(X_SOFTWARE, "bad reply from macbox%s", "");
			r.status = (int32_t)get32(hdr + 12);
			r.len = get32(hdr + 16);
			if (r.len > 4 * RTB_MAX_PAYLOAD) die(X_SOFTWARE, "reply too large%s", "");
			r.payload = malloc(r.len + 1);
			if (!r.payload) die(X_OSERR, "out of memory%s", "");
		}
		if (got >= RTB_HDR && got == RTB_HDR + r.len) break;
	}
	close(fd);
	return r;
}

/* --------------------------------------------------------- arguments */

static int parse_secs(const char *s)
{
	char *e;
	long v = strtol(s, &e, 10);
	if (*e || v < 0 || v > 86400) die(X_USAGE, "bad number of seconds: %s", s);
	return (int)v;
}

static const char *arg_of(int argc, char **argv, int *i)
{
	if (*i + 1 >= argc) { fprintf(stderr, "%s: %s needs an argument\n", prog, argv[*i]); usage(); }
	return argv[++*i];
}

static int is(const char *a, const char *s, const char *l) { return (s && !strcmp(a, s)) || (l && !strcmp(a, l)); }

#define MAXB RTB_MAX_BUTTONS

typedef struct {
	const char *buttons[MAXB];
	int nbuttons;
	const char *def, *cancel;
	int timeout;
	int print;
} Common;

/* Common dialog options; returns 1 if argv[*i] was one */
static int common_opt(Common *c, int argc, char **argv, int *i)
{
	const char *a = argv[*i];
	if (is(a, "-b", "--button")) {
		if (c->nbuttons >= MAXB) die(X_USAGE, "at most %s buttons", "4");
		c->buttons[c->nbuttons++] = arg_of(argc, argv, i);
	} else if (is(a, NULL, "--default")) {
		c->def = arg_of(argc, argv, i);
	} else if (is(a, NULL, "--cancel")) {
		c->cancel = arg_of(argc, argv, i);
	} else if (is(a, "-t", "--timeout")) {
		c->timeout = parse_secs(arg_of(argc, argv, i));
	} else if (is(a, "-p", "--print")) {
		c->print = 1;
	} else if (is(a, "-h", "--help")) {
		usage();
	} else
		return 0;
	return 1;
}

static int button_index(const Common *c, const char *label)
{
	int k;
	char *e;
	long v;
	for (k = 0; k < c->nbuttons; k++)
		if (!strcmp(c->buttons[k], label)) return k;
	v = strtol(label, &e, 10);
	if (!*e && v >= 1 && v <= c->nbuttons) return (int)v - 1;
	die(X_USAGE, "no button called %s", label);
	return 0;
}

/* Buttons + default/cancel/timeout fields. deflabels used if none given. */
static void add_common(Buf *b, Common *c, const char *d1, const char *d2)
{
	int k;
	if (c->nbuttons == 0) {
		c->buttons[c->nbuttons++] = d1;
		if (d2) c->buttons[c->nbuttons++] = d2;
		if (d2 && !c->cancel) c->cancel = d2;
	}
	for (k = 0; k < c->nbuttons; k++) {
		if (!*c->buttons[k]) die(X_USAGE, "empty button title%s", "");
		if (strlen(c->buttons[k]) > 63) die(X_USAGE, "button title too long: %s", c->buttons[k]);
		fstr(b, RTB_F_BUTTON, c->buttons[k]);
	}
	/* Mac convention: Esc / Command-period mean the button called Cancel */
	if (!c->cancel)
		for (k = 0; k < c->nbuttons; k++)
			if (!strcasecmp(c->buttons[k], "Cancel")) c->cancel = c->buttons[k];
	fu16(b, RTB_F_DEFAULT, c->def ? (unsigned)button_index(c, c->def) : 0);
	if (c->cancel) fu16(b, RTB_F_CANCELIDX, (unsigned)button_index(c, c->cancel));
	if (c->timeout) fu32(b, RTB_F_TIMEOUT, (uint32_t)c->timeout);
}

static int wait_secs(const Common *c) { return c->timeout ? c->timeout + 120 : 0; }

static int clicked(const Common *c, const Reply *r)
{
	unsigned idx = 0;
	int code = exit_for(r->status);
	if (r->status != RTB_OK) return code;
	if (!find_u16(r, RTB_F_BUTTONIDX, &idx) || (int)idx >= c->nbuttons)
		die(X_SOFTWARE, "reply without a button%s", "");
	if (c->print) printf("%s\n", c->buttons[idx]);
	return (int)idx;
}

/* ---------------------------------------------------------- commands */

static int cmd_alert(int argc, char **argv)
{
	Common c;
	Buf b = {0};
	const char *msg = NULL, *info = NULL;
	unsigned icon = RTB_ICON_NOTE;
	int i;
	Reply r;
	memset(&c, 0, sizeof c);
	for (i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (common_opt(&c, argc, argv, &i)) continue;
		if (is(a, "-i", "--info")) info = arg_of(argc, argv, &i);
		else if (is(a, NULL, "--icon")) {
			const char *v = arg_of(argc, argv, &i);
			if (!strcmp(v, "note")) icon = RTB_ICON_NOTE;
			else if (!strcmp(v, "caution")) icon = RTB_ICON_CAUTION;
			else if (!strcmp(v, "stop")) icon = RTB_ICON_STOP;
			else if (!strcmp(v, "none")) icon = RTB_ICON_NONE;
			else die(X_USAGE, "unknown icon %s", v);
		} else if (a[0] == '-' && a[1]) { fprintf(stderr, "%s: unknown option %s\n", prog, a); usage(); }
		else if (!msg) msg = a;
		else die(X_USAGE, "more than one message: %s", a);
	}
	if (!msg) usage();
	begin(&b, RTB_T_ALERT);
	fstr(&b, RTB_F_TEXT, msg);
	if (info) fstr(&b, RTB_F_INFO, info);
	fu16(&b, RTB_F_ICON, icon);
	add_common(&b, &c, "OK", NULL);
	r = transact(&b, wait_secs(&c));
	return clicked(&c, &r);
}

static void print_value(const unsigned char *d, unsigned n)
{
	fwrite(d, 1, n, stdout);
	fputc('\n', stdout);
}

static int cmd_ask(int argc, char **argv)
{
	Common c;
	Buf b = {0};
	const char *prompt = NULL, *def = NULL;
	int i, code;
	Reply r;
	uint32_t pos = 0; unsigned tag, n; const unsigned char *d;
	memset(&c, 0, sizeof c);
	for (i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (common_opt(&c, argc, argv, &i)) continue;
		if (is(a, "-d", "--default-text")) def = arg_of(argc, argv, &i);
		else if (a[0] == '-' && a[1]) { fprintf(stderr, "%s: unknown option %s\n", prog, a); usage(); }
		else if (!prompt) prompt = a;
		else die(X_USAGE, "more than one prompt: %s", a);
	}
	if (!prompt) usage();
	if (def && strlen(def) > 255) die(X_USAGE, "default text longer than 255 bytes%s", "");
	begin(&b, RTB_T_ASK);
	fstr(&b, RTB_F_TEXT, prompt);
	if (def) fstr(&b, RTB_F_DEFTEXT, def);
	add_common(&b, &c, "OK", "Cancel");
	{
		int p = c.print;
		c.print = 0;
		r = transact(&b, wait_secs(&c));
		code = clicked(&c, &r);
		if (p && r.status == RTB_OK && code >= 0 && code < c.nbuttons)
			fprintf(stderr, "%s\n", c.buttons[code]);
	}
	while (next_field(&r, &pos, &tag, &d, &n))
		if (tag == RTB_F_VALUE) { print_value(d, n); break; }
	return code;
}

typedef struct { const char *name; int is_check; } Item;

static void shell_quote(const unsigned char *d, unsigned n)
{
	unsigned k;
	fputc('\'', stdout);
	for (k = 0; k < n; k++) {
		if (d[k] == '\'') fputs("'\\''", stdout);
		else fputc(d[k], stdout);
	}
	fputc('\'', stdout);
}

static int cmd_dialog(int argc, char **argv)
{
	Common c;
	Buf b = {0};
	Item items[RTB_MAX_ITEMS];
	int nitems = 0, nall = 0, shell = 0, i, code, k = 0;
	Reply r;
	uint32_t pos = 0; unsigned tag, n; const unsigned char *d;
	memset(&c, 0, sizeof c);
	begin(&b, RTB_T_DIALOG);
	for (i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (common_opt(&c, argc, argv, &i)) continue;
		if (is(a, NULL, "--title")) fstr(&b, RTB_F_TITLE, arg_of(argc, argv, &i));
		else if (is(a, NULL, "--shell")) shell = 1;
		else if (is(a, NULL, "--text")) {
			if (++nall > RTB_MAX_ITEMS) die(X_USAGE, "at most %s items", "12");
			fstr(&b, RTB_F_LABEL, arg_of(argc, argv, &i));
		} else if (is(a, NULL, "--field") || is(a, NULL, "--check")) {
			int check = !strcmp(a, "--check");
			char *spec = strdup(arg_of(argc, argv, &i));
			char *label = strchr(spec, '='), *def;
			if (!label || label == spec) die(X_USAGE, "expected NAME=LABEL: %s", argv[i]);
			*label++ = 0;
			/* NAME becomes a shell variable with --shell (eval): only [A-Za-z_][A-Za-z0-9_]* */
			if (!((spec[0] >= 'A' && spec[0] <= 'Z') || (spec[0] >= 'a' && spec[0] <= 'z') || spec[0] == '_') ||
			    spec[strspn(spec, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_")] != 0)
				die(X_USAGE, "NAME must be a shell variable name: %s", argv[i]);
			def = strchr(label, '=');
			if (def) *def++ = 0;
			if (strlen(label) > 255 || (def && strlen(def) > 255)) die(X_USAGE, "label or value too long: %s", argv[i]);
			if (++nall > RTB_MAX_ITEMS) die(X_USAGE, "at most %s items", "12");
			items[nitems].name = spec;
			items[nitems].is_check = check;
			nitems++;
			if (check) {
				fstr(&b, RTB_F_CHECK, label);
				fu16(&b, RTB_F_CHECKED, def && strcmp(def, "0") && *def ? 1 : 0);
			} else {
				Buf f = {0};
				putbytes(&f, label, strlen(label));
				put8(&f, 0);
				if (def) putbytes(&f, def, strlen(def));
				field(&b, RTB_F_FIELD, f.p, f.n);
				free(f.p);
			}
		} else { fprintf(stderr, "%s: unknown argument %s\n", prog, a); usage(); }
	}
	add_common(&b, &c, "OK", "Cancel");
	{
		int p = c.print;
		c.print = 0;
		r = transact(&b, wait_secs(&c));
		code = clicked(&c, &r);
		if (p && r.status == RTB_OK && code >= 0 && code < c.nbuttons)
			fprintf(stderr, "%s\n", c.buttons[code]);
	}
	while (next_field(&r, &pos, &tag, &d, &n) && k < nitems) {
		if (tag != RTB_F_VALUE) continue;
		printf("%s=", items[k].name);
		if (shell) { shell_quote(d, n); fputc('\n', stdout); }
		else print_value(d, n);
		k++;
	}
	return code;
}

static uint32_t ostype(const char *s)
{
	char t[4] = { ' ', ' ', ' ', ' ' };
	size_t n = strlen(s);
	if (n < 1 || n > 4) die(X_USAGE, "a file type has 1-4 characters: %s", s);
	memcpy(t, s, n);
	return (uint32_t)(unsigned char)t[0] << 24 | (uint32_t)(unsigned char)t[1] << 16 |
	       (uint32_t)(unsigned char)t[2] << 8 | (unsigned char)t[3];
}

/*
 * A Linux path from the Mac (macfile) is checked here, outside the box,
 * before it is printed. macbox builds it from the shared folder and checks
 * it, but that code runs in the Mac's address space: Mac code can skip it
 * and send any path, for instance the user's ~/.profile, which a script
 * would then write as the user, outside every sandbox (sandbox review 3).
 * The shared folder comes from SOCKET.share, which macbox writes before the
 * Mac runs, in a folder the confined macbox cannot write (rtb_macbox.cpp).
 * The path must be that folder, '/', then names that are not empty, "." or
 * ".."; every folder on the way is opened without following links, and the
 * last name must not be a link (it may not exist yet: a Save dialog).
 * Returns NULL if the path is fine, else why not.
 */
static const char *check_mac_path(const unsigned char *p, unsigned n)
{
	static char root[1024];
	char rec[128];
	struct stat st;
	const char *sp = sock_path();
	if (strlen(sp) + 7 > sizeof rec) return "socket path too long";
	snprintf(rec, sizeof rec, "%s.share", sp);
	int fd = open(rec, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) return "no record of the shared folder (macbox too old, or no shared folder)";
	ssize_t got = -1;
	if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && (st.st_uid == 0 || st.st_uid == getuid()) && !(st.st_mode & 022))
		got = read(fd, root, sizeof root - 1);
	close(fd);
	if (got < 3 || root[got - 1] != '\n') return "the record of the shared folder is not macbox's";
	root[got - 1] = 0;
	if (root[0] != '/' || memchr(root, 0, got - 1)) return "the record of the shared folder is not macbox's";
	size_t rl = strlen(root);

	if (n <= rl + 1 || memcmp(p, root, rl) != 0 || p[rl] != '/') return "not in the shared folder";
	if (memchr(p, 0, n) || memchr(p, '\n', n)) return "a NUL or newline in the path";
	int dir = open(root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (dir < 0) return "cannot open the shared folder";
	unsigned i = rl + 1;
	while (i < n) {
		unsigned j = i;
		while (j < n && p[j] != '/') j++;
		char name[256];
		if (j == i || j - i >= sizeof name) { close(dir); return "an empty or too long name"; }
		memcpy(name, p + i, j - i);
		name[j - i] = 0;
		if (!strcmp(name, ".") || !strcmp(name, "..")) { close(dir); return "a . or .. name"; }
		int last = j == n;
		if (last) {
			int r = fstatat(dir, name, &st, AT_SYMLINK_NOFOLLOW);
			int e = errno;
			close(dir);
			if (r < 0) return e == ENOENT ? NULL : "cannot check the file";
			if (S_ISLNK(st.st_mode)) return "a symbolic link";
			return S_ISDIR(st.st_mode) || S_ISREG(st.st_mode) ? NULL : "not a file or folder";
		}
		int sub = openat(dir, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
		close(dir);
		if (sub < 0) return errno == ELOOP || errno == ENOTDIR ? "a symbolic link or file on the way" : "a folder on the way cannot be opened";
		dir = sub;
		i = j + 1;
	}
	close(dir);
	return "a path that ends in /";
}

static int cmd_file(int argc, char **argv)
{
	Buf b = {0};
	int i, save, mac = 0, ntypes = 0;
	unsigned button = 0;
	Reply r;
	uint32_t pos = 0; unsigned tag, n; const unsigned char *d;
	const unsigned char *path = NULL, *macpath = NULL;
	unsigned pathn = 0, macn = 0;
	char cwd[1024];

	if (argc < 2) usage();
	if (!strcmp(argv[1], "open")) save = 0;
	else if (!strcmp(argv[1], "save")) save = 1;
	else usage();
	begin(&b, save ? RTB_T_FILE_SAVE : RTB_T_FILE_OPEN);
	for (i = 2; i < argc; i++) {
		const char *a = argv[i];
		if (is(a, NULL, "--mac")) mac = 1;
		else if (is(a, "-h", "--help")) usage();
		else if (!save && is(a, NULL, "--type")) {
			if (++ntypes > 4) die(X_USAGE, "at most %s types", "4");
			fu32(&b, RTB_F_FILETYPE, ostype(arg_of(argc, argv, &i)));
		} else if (save && is(a, NULL, "--name")) {
			const char *v = arg_of(argc, argv, &i);
			if (strlen(v) > 31) die(X_USAGE, "Mac file names have at most 31 characters: %s", v);
			fstr(&b, RTB_F_NAME, v);
		} else if (save && is(a, NULL, "--prompt")) fstr(&b, RTB_F_TEXT, arg_of(argc, argv, &i));
		else if (is(a, NULL, "--dir")) {
			const char *v = arg_of(argc, argv, &i);
			if (v[0] != '/') {
				if (!getcwd(cwd, sizeof cwd - 256) || strlen(v) > 250) die(X_USAGE, "bad directory %s", v);
				strcat(cwd, "/");
				strcat(cwd, v);
				v = cwd;
			}
			fstr(&b, RTB_F_DIR, v);
		} else { fprintf(stderr, "%s: unknown argument %s\n", prog, a); usage(); }
	}
	r = transact(&b, 0);
	if (r.status == RTB_E_NOTSHARED && !find_u16(&r, RTB_F_BUTTONIDX, &button))
		die(X_USAGE, "--dir must be inside the folder shared with the Mac%s", "");
	if (r.status != RTB_OK && r.status != RTB_E_NOTSHARED)
		return exit_for(r.status);
	if (!find_u16(&r, RTB_F_BUTTONIDX, &button))
		die(X_SOFTWARE, "reply without a button%s", "");
	if (button != 0)
		return 1;		/* Cancel */
	while (next_field(&r, &pos, &tag, &d, &n)) {
		if (tag == RTB_F_PATH) { path = d; pathn = n; }
		if (tag == RTB_F_MACPATH) { macpath = d; macn = n; }
	}
	if (mac && macpath) { print_value(macpath, macn); return 0; }
	if (path) {
		const char *bad = check_mac_path(path, pathn);
		if (!bad) { print_value(path, pathn); return 0; }
		fprintf(stderr, "%s: refusing the path the Mac returned (%s): ", prog, bad);
		for (unsigned k = 0; k < pathn && k < 300; k++)	// (no control characters to the terminal)
			fputc(path[k] < 0x20 || path[k] == 0x7f ? '?' : path[k], stderr);
		fputc('\n', stderr);
		return 2;
	}
	fprintf(stderr, "%s: not in the folder shared with Linux: ", prog);
	if (macpath) fwrite(macpath, 1, macn, stderr);
	fputc('\n', stderr);
	return 2;
}

/* The desktop's session clipboard (docs/desktop.md, "Clipboard") */
static const char *desk_path(void)
{
	const char *e = getenv("DESK_SOCKET");
	return e && *e ? e : DESK_SOCKET_DEFAULT;
}

static int desk_connect(void)
{
	struct sockaddr_un sa;
	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	if (strlen(desk_path()) >= sizeof sa.sun_path) return -1;
	strcpy(sa.sun_path, desk_path());
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0) return -1;
	if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0) { close(fd); return -1; }
	struct desk_hello h;
	memset(&h, 0, sizeof h);
	h.h.type = DESK_HELLO;
	h.h.len = sizeof h;
	h.version = DESK_PROTO_VERSION;
	snprintf(h.name, sizeof h.name, "%s", prog);
	if (send(fd, &h, sizeof h, MSG_NOSIGNAL) != sizeof h) { close(fd); return -1; }
	return fd;
}

/* Which clipboard: 1 the desktop's, 0 the Mac's. Options --desk / --mac
   are taken out of argv. */
static int use_desk(int *argc, char **argv)
{
	int want = -1, i, k;
	for (i = 1; i < *argc; i++) {
		if (!strcmp(argv[i], "--desk") || !strcmp(argv[i], "-D")) want = 1;
		else if (!strcmp(argv[i], "--mac") || !strcmp(argv[i], "-M")) want = 0;
		else if (!strcmp(argv[i], "--")) break;
		else continue;
		for (k = i; k < *argc; k++) argv[k] = argv[k + 1];
		(*argc)--; i--;
	}
	if (want >= 0) return want;
	const char *t = getenv("MACBOX_TOOLBOX"), *in = getenv("MACBOX_INSTANCE");
	if ((t && *t) || (in && *in)) return 0;
	int fd = desk_connect();
	if (fd < 0) return 0;
	close(fd);
	return 1;
}

/* Wait for DESK_CLIP (returned in *buf, malloc'd) or DESK_ERROR (exits) */
static size_t desk_wait_clip(int fd, unsigned char **buf)
{
	unsigned char *m = malloc(DESK_CLIP_MSG_MAX + 4);
	time_t end = time(NULL) + 10;
	if (!m) die(X_OSERR, "out of memory%s", "");
	for (;;) {
		struct pollfd pf = { fd, POLLIN, 0 };
		if (time(NULL) > end) die(X_UNAVAIL, "no answer from the desktop%s", "");
		if (poll(&pf, 1, 1000) <= 0) continue;
		ssize_t n = recv(fd, m, DESK_CLIP_MSG_MAX + 4, 0);
		if (n <= 0) die(X_UNAVAIL, "the desktop closed the connection%s", "");
		if (n < (ssize_t)sizeof(struct desk_hdr)) continue;
		struct desk_hdr h;
		memcpy(&h, m, sizeof h);
		if (h.type == DESK_ERROR && n >= (ssize_t)sizeof(struct desk_error)) {
			struct desk_error e;
			memcpy(&e, m, sizeof e);
			e.msg[sizeof e.msg - 1] = 0;
			switch (e.code) {
			case EPERM: die(X_NOPERM, "the desktop refused: %s", e.msg);
			case EMSGSIZE: die(X_DATAERR, "the desktop refused: %s (too large)", e.msg);
			case EBUSY: die(X_TEMPFAIL, "the desktop refused: %s (too often)", e.msg);
			default: die(X_SOFTWARE, "the desktop refused: %s", e.msg);
			}
		}
		if (h.type == DESK_CLIP && n >= (ssize_t)sizeof(struct desk_clip) && h.len == n) {
			*buf = m;
			return (size_t)n;
		}
	}
}

static int desk_copy(Buf *text)
{
	unsigned char *mac = malloc(text->n + 1), *reply;
	struct desk_clip c;
	struct desk_flavor f;
	struct desk_hdr get = { DESK_CLIP_GET, sizeof get, 0 };
	Buf m = {0};
	if (!mac) die(X_OSERR, "out of memory%s", "");
	size_t n = rtb_utf8_to_mac(text->n ? text->p : NULL, text->n, mac);
	memset(&c, 0, sizeof c);
	c.h.type = DESK_CLIP_SET;
	c.count = 1;
	f.type = DESK_CLIP_TEXT;
	f.len = n;
	putbytes(&m, &c, sizeof c);
	putbytes(&m, &f, sizeof f);
	putbytes(&m, mac, n);
	while (m.n & 3) put8(&m, 0);
	if (m.n > DESK_CLIP_MSG_MAX)
		die(X_DATAERR, "the desktop's clipboard holds at most %s KB", "63");
	c.h.len = m.n;
	memcpy(m.p, &c, sizeof c);
	int fd = desk_connect();
	if (fd < 0) die(X_UNAVAIL, "the desktop is not running (%s)", desk_path());
	/* the answer to the GET after it says whether the SET was taken */
	if (send(fd, m.p, m.n, MSG_NOSIGNAL) != (ssize_t)m.n || send(fd, &get, sizeof get, MSG_NOSIGNAL) < 0)
		die(X_UNAVAIL, "cannot send to the desktop: %s", strerror(errno));
	desk_wait_clip(fd, &reply);
	return 0;
}

static int desk_paste(void)
{
	struct desk_hdr get = { DESK_CLIP_GET, sizeof get, 0 };
	unsigned char *m;
	int fd = desk_connect();
	if (fd < 0) die(X_UNAVAIL, "the desktop is not running (%s)", desk_path());
	if (send(fd, &get, sizeof get, MSG_NOSIGNAL) < 0)
		die(X_UNAVAIL, "cannot send to the desktop: %s", strerror(errno));
	size_t n = desk_wait_clip(fd, &m), off;
	struct desk_clip c;
	memcpy(&c, m, sizeof c);
	off = sizeof c;
	for (int i = 0; i < c.count && i < DESK_CLIP_FLAVORS; i++) {
		struct desk_flavor f;
		if (n - off < sizeof f) break;
		memcpy(&f, m + off, sizeof f);
		off += sizeof f;
		if (f.len > n - off) break;
		if (f.type == DESK_CLIP_TEXT) {
			unsigned char *u = malloc((size_t)f.len * 3 + 1);
			if (!u) die(X_OSERR, "out of memory%s", "");
			fwrite(u, 1, rtb_mac_to_utf8(m + off, f.len, u), stdout);
			return 0;
		}
		off += (f.len + 3) & ~3u;
	}
	fprintf(stderr, "%s: the clipboard holds no text\n", prog);
	return 1;
}

static int cmd_copy(int argc, char **argv)
{
	Buf text = {0}, b = {0};
	Reply r;
	size_t off;
	int i, desk;
	if (argc > 1 && (!strcmp(argv[1], "-h") || !strcmp(argv[1], "--help"))) usage();
	desk = use_desk(&argc, argv);
	if (argc > 1 && !strcmp(argv[1], "--")) { argv++; argc--; }
	if (argc > 1) {
		for (i = 1; i < argc; i++) {
			if (i > 1) put8(&text, ' ');
			putbytes(&text, argv[i], strlen(argv[i]));
		}
	} else {
		for (;;) {
			ssize_t n;
			need(&text, 65536);
			n = read(0, text.p + text.n, 65536);
			if (n < 0) { if (errno == EINTR) continue; die(X_OSERR, "read: %s", strerror(errno)); }
			if (n == 0) break;
			text.n += (size_t)n;
			if (text.n > RTB_MAX_PAYLOAD - 4096) die(X_DATAERR, "more than %s KB of text", "250");
		}
	}
	if (desk) return desk_copy(&text);
	begin(&b, RTB_T_CLIP_SET);
	fu32(&b, RTB_F_CLIPTYPE, 0x54455854UL);	/* 'TEXT' */
	for (off = 0; off < text.n || off == 0; off += 0xFFFF)
		field(&b, RTB_F_CLIPTEXT, text.p + off, text.n - off > 0xFFFF ? 0xFFFF : text.n - off);
	r = transact(&b, 60);
	return exit_for(r.status);
}

static int cmd_paste(int argc, char **argv)
{
	Buf b = {0};
	Reply r;
	uint32_t pos = 0; unsigned tag, n; const unsigned char *d;
	if (use_desk(&argc, argv)) {
		if (argc > 1) usage();
		return desk_paste();
	}
	if (argc > 1) usage();
	begin(&b, RTB_T_CLIP_GET);
	r = transact(&b, 60);
	if (r.status != RTB_OK) {
		int code = exit_for(r.status);
		if (r.status == RTB_E_EMPTY) fprintf(stderr, "%s: the Mac clipboard holds no text\n", prog);
		return code;
	}
	while (next_field(&r, &pos, &tag, &d, &n))
		if (tag == RTB_F_CLIPTEXT) fwrite(d, 1, n, stdout);
	return 0;
}

/* "mactool selftest": malformed frames must get an error (or a closed
   connection), never crash macbox; then macbox must still answer PING. */
static int raw_exchange(const unsigned char *d, size_t n, int32_t *status)
{
	struct sockaddr_un sa;
	unsigned char hdr[RTB_HDR];
	size_t got = 0, off = 0;
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);
	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	strcpy(sa.sun_path, sock_path());
	if (connect(fd, (struct sockaddr *)&sa, sizeof sa) < 0) die(X_UNAVAIL, "connect: %s", strerror(errno));
	while (off < n) {		/* dribble it in small pieces */
		size_t k = n - off > 7 ? 7 : n - off;
		ssize_t w = send(fd, d + off, k, MSG_NOSIGNAL);
		if (w <= 0) break;
		off += (size_t)w;
	}
	shutdown(fd, SHUT_WR);
	while (got < RTB_HDR) {
		struct pollfd p;
		ssize_t r;
		p.fd = fd; p.events = POLLIN;
		if (poll(&p, 1, 5000) <= 0) { close(fd); return 0; }
		r = recv(fd, hdr + got, RTB_HDR - got, 0);
		if (r <= 0) { close(fd); return 0; }
		got += (size_t)r;
	}
	close(fd);
	*status = (int32_t)get32(hdr + 12);
	return 1;
}

static int cmd_selftest(void)
{
	Buf b = {0};
	int32_t st;
	int bad = 0, k;
	unsigned char junk[64];
	struct { const char *what; int32_t want; } t[12];
	int nt = 0;
#define EXPECT(w, s) do { int ok = raw_exchange(b.p, b.n, &st); \
	printf("selftest: %-34s %s\n", w, !ok ? "closed" : st == (s) ? "ok" : "WRONG STATUS"); \
	if (!ok || st != (s)) bad++; } while (0)
	(void)t; (void)nt;
	/* 1 bad magic */
	begin(&b, RTB_T_PING); end(&b); b.p[0] = 'X'; EXPECT("bad magic", RTB_E_PROTO);
	/* 2 bad version */
	begin(&b, RTB_T_PING); end(&b); b.p[5] = 99; EXPECT("bad version", RTB_E_VERSION);
	/* 3 length over the limit */
	begin(&b, RTB_T_PING); end(&b); b.p[16] = 0x7f; EXPECT("huge length", RTB_E_TOOBIG);
	/* 4 field running past the end */
	begin(&b, RTB_T_ALERT); put16(&b, RTB_F_TEXT); put16(&b, 500); putbytes(&b, "abc", 3); end(&b);
	EXPECT("field past the end", RTB_E_PROTO);
	/* 5 unknown type */
	begin(&b, 13); end(&b); EXPECT("unknown type", RTB_E_TYPE);
	/* 6 too many buttons */
	begin(&b, RTB_T_ALERT); fstr(&b, RTB_F_TEXT, "x");
	for (k = 0; k < 6; k++) fstr(&b, RTB_F_BUTTON, "b");
	end(&b); EXPECT("too many buttons", RTB_E_TOOBIG);
	/* 7 field not allowed for the type */
	begin(&b, RTB_T_ALERT); fstr(&b, RTB_F_NAME, "x"); end(&b); EXPECT("field not allowed", RTB_E_PROTO);
	/* 8 integer field of the wrong size */
	begin(&b, RTB_T_ALERT); put16(&b, RTB_F_ICON); put16(&b, 3); putbytes(&b, "abc", 3); end(&b);
	EXPECT("integer of the wrong size", RTB_E_PROTO);
	/* 9 string over its limit */
	begin(&b, RTB_T_ALERT);
	{ static char big[4000]; memset(big, 'x', sizeof big - 1); fstr(&b, RTB_F_TEXT, big); }
	end(&b); EXPECT("message over 2048 bytes", RTB_E_TOOBIG);
	/* 10 --dir outside the shared folder */
	begin(&b, RTB_T_FILE_OPEN); fstr(&b, RTB_F_DIR, "/etc"); end(&b); EXPECT("dir outside the share", RTB_E_NOTSHARED);
	/* 11 clipboard type other than TEXT */
	begin(&b, RTB_T_CLIP_SET); fu32(&b, RTB_F_CLIPTYPE, 0x50494354UL); fstr(&b, RTB_F_CLIPTEXT, "x"); end(&b);
	EXPECT("clipboard PICT", RTB_E_TYPE);
	/* 12 random junk */
	for (k = 0; k < (int)sizeof junk; k++) junk[k] = (unsigned char)(k * 37 + 11);
	b.n = 0; putbytes(&b, junk, sizeof junk); EXPECT("random bytes", RTB_E_PROTO);
	/* 13 a header and nothing else (macbox drops it after 30 s; we just close) */
	begin(&b, RTB_T_PING); b.p[19] = 10; b.n = RTB_HDR;
	raw_exchange(b.p, b.n, &st);
	printf("selftest: %-34s ok\n", "truncated payload");
	/* still alive? */
	begin(&b, RTB_T_PING);
	{
		Reply r = transact(&b, 10);
		printf("selftest: %-34s %s\n", "macbox still answers", r.status == RTB_OK ? "ok" : "WRONG");
		if (r.status != RTB_OK) bad++;
	}
	printf("selftest: %s\n", bad ? "FAILED" : "passed");
	return bad ? 1 : 0;
}

static int cmd_ping(void)
{
	Buf b = {0};
	Reply r;
	unsigned agent = 0;
	begin(&b, RTB_T_PING);
	r = transact(&b, 30);
	exit_for(r.status);
	find_u16(&r, RTB_F_AGENT, &agent);
	printf("macbox: Remote Toolbox at %s; Mac agent %s\n", sock_path(), agent ? "running" : "not running");
	return agent ? 0 : X_UNAVAIL;
}

int main(int argc, char **argv)
{
	const char *name = strrchr(argv[0], '/');
	name = name ? name + 1 : argv[0];
	if (!strcmp(name, "mactool")) {
		if (argc < 2) usage();
		argv++; argc--;
		name = argv[0];
		if (!strcmp(name, "ping")) return cmd_ping();
		if (!strcmp(name,"utf8") && argc==2) {
			unsigned char value[3*255];
			size_t n = strlen(argv[1]);
			if(n>255) usage();
			print_value(value, rtb_mac_to_utf8((const unsigned char *)argv[1], n, value));
			return 0;
		}
		if (!strcmp(name, "catalog") && argc == 1) {
			Buf b = {0};
			begin(&b, RTB_T_CATALOG);
			Reply r = transact(&b, 30);
			exit_for(r.status);
			uint32_t pos = 0;
			unsigned tag, n;
			const unsigned char *data;
			while (next_field(&r, &pos, &tag, &data, &n))
				if (tag == RTB_F_VALUE && !memchr(data, '\n', n) && !memchr(data, '\r', n))
					print_value(data, n);
			return 0;
		}
		if (!strcmp(name, "launch") && argc == 2) {
			if (!strchr(argv[1], ':') || strlen(argv[1]) > 255) usage();
			Buf b = {0};
			begin(&b, RTB_T_LAUNCH);
			fstr(&b, RTB_F_NAME, argv[1]);
			Reply r = transact(&b, 30);
			if (r.status == RTB_E_MAC) {
				uint32_t pos = 0;
				unsigned tag, n;
				const unsigned char *data;
				while (next_field(&r, &pos, &tag, &data, &n)) {
					if (tag != RTB_F_VALUE || !n || n > 255) continue;
					unsigned i = 0;
					while (i < n && data[i] >= 32 && data[i] <= 126) i++;
					if (i != n) continue;
					fprintf(stderr, "%s: %.*s\n", prog, (int)n, data);
					return X_UNAVAIL;
				}
			}
			return exit_for(r.status);
		}
		if ((!strcmp(name, "apple") || !strcmp(name, "panel")) && (argc == 2 || (argc == 3 && !strcmp(argv[1], "--mac")))) {
			Buf b = {0};
			begin(&b, !strcmp(name, "panel") ? RTB_T_PANEL : RTB_T_APPLE);
			if (argc == 3) {
				unsigned char text[96];
				if (strlen(argv[2]) > 31) usage();
				size_t n = rtb_mac_to_utf8((const unsigned char *)argv[2], strlen(argv[2]), text);
				field(&b, RTB_F_NAME, text, n);
			} else fstr(&b, RTB_F_NAME, argv[1]);
			Reply r = transact(&b, 30);
			exit_for(r.status);
			return 0;
		}
		if (!strcmp(name, "selftest")) return cmd_selftest();
		if (!strncmp(name, "mac", 3)) name += 3;
	} else if (!strncmp(name, "mac", 3))
		name += 3;
	prog = argv[0];
	if (!strcmp(name, "alert")) return cmd_alert(argc, argv);
	if (!strcmp(name, "ask")) return cmd_ask(argc, argv);
	if (!strcmp(name, "dialog")) return cmd_dialog(argc, argv);
	if (!strcmp(name, "file")) return cmd_file(argc, argv);
	if (!strcmp(name, "copy")) return cmd_copy(argc, argv);
	if (!strcmp(name, "paste")) return cmd_paste(argc, argv);
	usage();
	return X_USAGE;
}
