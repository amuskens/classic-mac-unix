/*
 * deskc.c - client side of the desktop protocol.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include "deskc.h"
#include "clip.h"
#include "prefs.h"
#include "../../tools/terminal/vt.h"

/* events that arrive while waiting for a reply */
#define QMAX 16
static struct desk_event queue[QMAX];
static int qhead, qlen;

static int recv_msg(int fd, void *buf, int len, int *passed_fd)
{
	struct iovec iov = { buf, len };
	char cbuf[CMSG_SPACE(sizeof(int))];
	struct msghdr mh = { 0 };
	mh.msg_iov = &iov;
	mh.msg_iovlen = 1;
	mh.msg_control = cbuf;
	mh.msg_controllen = sizeof cbuf;
	ssize_t n = recvmsg(fd, &mh, MSG_CMSG_CLOEXEC);
	if (passed_fd) {
		*passed_fd = -1;
		for (struct cmsghdr *cm = CMSG_FIRSTHDR(&mh); cm; cm = CMSG_NXTHDR(&mh, cm))
			if (cm->cmsg_level == SOL_SOCKET && cm->cmsg_type == SCM_RIGHTS)
				memcpy(passed_fd, CMSG_DATA(cm), sizeof(int));
	}
	return (int)n;
}

int desk_appearance_events;

/* DESK_PREFS: keep the session copy, recolour, and tell an opted-in client. */
static int take_prefs(const void *m, int n, struct desk_event *ev)
{
	if (n < (int)sizeof(struct desk_prefs)) return 0;
	unsigned changed = ((const struct desk_prefs *)m)->changed;
	memcpy(&desk_prefs, m, sizeof desk_prefs);
	desk_prefs.h.type = DESK_PREFS;
	prefs_apply_gfx();
	if (!desk_appearance_events) return 0;
	memset(ev, 0, sizeof *ev);
	ev->h.type = DESK_EVENT;
	ev->h.len = sizeof *ev;
	ev->kind = DESK_EV_APPEARANCE;
	ev->code = changed;
	return 1;
}

/* Read messages until one of type want arrives; queue events meanwhile. */
static int wait_reply(DeskConn *c, int want, void *buf, int len, int *passed_fd)
{
	char m[DESK_CLIP_MSG_MAX];
	for (;;) {
		int fd = -1;
		int n = recv_msg(c->fd, m, sizeof m, &fd);
		if (n <= 0)
			return -1;
		struct desk_hdr *h = (struct desk_hdr *)m;
		if (h->type == DESK_EVENT && n >= (int)sizeof(struct desk_event)) {
			if (qlen < QMAX)
				memcpy(&queue[(qhead + qlen++) % QMAX], m, sizeof(struct desk_event));
			continue;
		}
		if (h->type == DESK_PREFS) {
			struct desk_event ev;
			if (take_prefs(m, n, &ev) && qlen < QMAX) queue[(qhead + qlen++) % QMAX] = ev;
			if (fd >= 0) close(fd);
			continue;
		}
		if (h->type == want || h->type == DESK_ERROR) {
			memcpy(buf, m, n < len ? n : len);
			if (passed_fd)
				*passed_fd = fd;
			else if (fd >= 0)
				close(fd);
			return h->type == want ? n : -1;
		}
		if (fd >= 0)
			close(fd);
	}
}

int desk_get_clip(DeskConn *c, void *buf, int size)
{
	struct desk_hdr get = { DESK_CLIP_GET, sizeof get, 0 };
	if (send(c->fd, &get, sizeof get, MSG_NOSIGNAL) < 0)
		return -1;
	return wait_reply(c, DESK_CLIP, buf, size, NULL);
}

static size_t to_macroman(const char *text, size_t n, char *mac, size_t room);
int desk_menu(DeskWin *w, int index, const char *title, const DeskMenuItem *items, int n)
{
	if (index < 0 || index >= DESK_MENUS) return 0;
	struct desk_menu m;
	memset(&m, 0, sizeof m);
	m.h = (struct desk_hdr){DESK_MENU, sizeof m, w->id};
	m.index = index;
	m.n = n < 0 ? 0 : n > DESK_MENU_ITEMS ? DESK_MENU_ITEMS : n;
	if (title) to_macroman(title, strlen(title), m.title, DESK_MENU_TITLE - 1);
	for (int i = 0; i < m.n; i++) {
		const DeskMenuItem *it = &items[i];
		to_macroman(it->label ? it->label : "-", it->label ? strlen(it->label) : 1,
		            m.items[i].label, DESK_MENU_LABEL - 1);
		m.items[i].cmd = it->cmd;
		m.items[i].key = it->key;
		m.items[i].flags = it->flags;
	}
	uint32_t hash = 2166136261u;	/* FNV-1a, never 0 for a menu in use */
	for (size_t i = 0; i < sizeof m; i++) hash = (hash ^ ((unsigned char *)&m)[i]) * 16777619u;
	hash |= 1;
	if (!m.n) hash = 0;
	if (w->menu_sent[index] == hash) return 0;
	if (send(w->conn->fd, &m, sizeof m, MSG_NOSIGNAL) != sizeof m) return -1;
	w->menu_sent[index] = hash;
	return 0;
}

void desk_edit(DeskWin *w, unsigned mask)
{
	if (w->edit_mask == mask) return;
	struct desk_edit_state msg = {{DESK_EDIT, sizeof msg, w->id}, mask};
	if (send(w->conn->fd, &msg, sizeof msg, MSG_NOSIGNAL) == sizeof msg)
		w->edit_mask = mask;
}

int desk_copy_mac(DeskWin *w, const char *text, size_t n)
{
	struct desk_clip *m = clip_text_packet(text, n);
	if (!m) return -1;
	int ok = send(w->conn->fd, m, m->h.len, MSG_NOSIGNAL) == m->h.len;
	free(m);
	return ok ? 0 : -1;
}

/* UTF-8 to MacRoman, at most n bytes in and out; LF becomes CR. A
 * character outside MacRoman becomes '?'. Returns the bytes written. */
static size_t to_macroman(const char *text, size_t n, char *mac, size_t room)
{
	size_t used = 0;
	for (size_t i = 0; i < n && used < room;) {
		unsigned char ch = text[i++];
		if (ch == '\r' && i < n && text[i] == '\n') i++;
		if (ch < 128) {
			mac[used++] = ch == '\n' ? '\r' : ch;
			continue;
		}
		size_t start = i - 1;
		while (i < n && ((unsigned char)text[i] & 0xc0) == 0x80) i++;
		int k;
		for (k = 128; k < 256; k++) {
			char bytes[4];
			size_t len = vt_utf8_encode(vt_macroman_to_unicode(k), bytes);
			if (len == i - start && !memcmp(text + start, bytes, len)) break;
		}
		mac[used++] = k == 256 ? '?' : k;
	}
	return used;
}

/* Plain native text uses UTF-8 and LF. The classic TEXT flavour uses
 * MacRoman and CR. Replace characters outside that repertoire once. */
int desk_copy_text(DeskWin *w, const char *text, size_t n)
{
	if (!n) return -1;
	char *mac = malloc(n);
	if (!mac) return -1;
	size_t used = to_macroman(text, n, mac, n);
	int ret = desk_copy_mac(w, mac, used);
	free(mac);
	return ret;
}

int desk_connect(DeskConn *c, const char *name)
{
	const char *path = getenv("DESK_SOCKET");
	if (!path || !*path)
		path = DESK_SOCKET_DEFAULT;
	struct sockaddr_un sa = { .sun_family = AF_UNIX };
	snprintf(sa.sun_path, sizeof sa.sun_path, "%s", path);
	c->fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (c->fd < 0 || connect(c->fd, (struct sockaddr *)&sa, sizeof sa) < 0) {
		fprintf(stderr, "%s: cannot connect to the desktop at %s: %s\n", name, path, strerror(errno));
		return -1;
	}
	struct desk_hello h;
	memset(&h, 0, sizeof h);
	h.h.type = DESK_HELLO;
	h.h.len = sizeof h;
	h.version = DESK_PROTO_VERSION;
	snprintf(h.name, sizeof h.name, "%s", name);
	if (send(c->fd, &h, sizeof h, MSG_NOSIGNAL) < 0)
		return -1;
	struct desk_welcome w = {0};
	if (wait_reply(c, DESK_WELCOME, &w, sizeof w, NULL) < 0)
		return -1;
	gfx_screen_bits = w.screen_bits ? w.screen_bits : 8;
	gfx_screen_gray = w.screen_gray || gfx_screen_bits < 4;
	c->screen_w = w.screen_w;
	c->screen_h = w.screen_h;
	c->menubar_h = w.menubar_h;
	return 0;
}

int desk_restrict(DeskConn *c)
{
	struct desk_hdr m = { DESK_RESTRICT, sizeof m, 0 };
	return send(c->fd, &m, sizeof m, MSG_NOSIGNAL) == sizeof m ? 0 : -1;
}

DeskWin *desk_window(DeskConn *c, int w, int h, int x, int y, const char *title, int flags)
{
	struct desk_new_window m;
	memset(&m, 0, sizeof m);
	m.h.type = DESK_NEW_WINDOW;
	m.h.len = sizeof m;
	m.x = x;
	m.y = y;
	m.w = w;
	m.h_ = h;
	m.flags = flags;
	snprintf(m.title, sizeof m.title, "%s", title);
	if (send(c->fd, &m, sizeof m, MSG_NOSIGNAL) < 0)
		return NULL;
	union { struct desk_window w; struct desk_error e; } r;
	int fd;
	if (wait_reply(c, DESK_WINDOW, &r, sizeof r, &fd) < 0 || fd < 0) {
		fprintf(stderr, "desk: window refused: %s\n", r.e.h.type == DESK_ERROR ? r.e.msg : "no reply");
		return NULL;
	}
	uint8_t *buf = mmap(NULL, r.w.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	close(fd);
	if (buf == MAP_FAILED)
		return NULL;
	DeskWin *dw = calloc(1, sizeof *dw);
	dw->conn = c;
	dw->id = r.w.h.win;
	dw->size = r.w.size;
	surface_init(&dw->s, buf, r.w.w, r.w.h_, r.w.stride);
	return dw;
}

void desk_damage(DeskWin *w, Rect r)
{
	struct desk_damage m;
	m.h.type = DESK_DAMAGE;
	m.h.len = sizeof m;
	m.h.win = w->id;
	m.x = r.x0;
	m.y = r.y0;
	m.w = r.x1 - r.x0;
	m.h_ = r.y1 - r.y0;
	send(w->conn->fd, &m, sizeof m, MSG_NOSIGNAL);
}

void desk_set_title(DeskWin *w, const char *title)
{
	struct desk_title m;
	memset(&m, 0, sizeof m);
	m.h.type = DESK_TITLE;
	m.h.len = sizeof m;
	m.h.win = w->id;
	snprintf(m.title, sizeof m.title, "%s", title);
	send(w->conn->fd, &m, sizeof m, MSG_NOSIGNAL);
}

int desk_extra_fd[3] = { -1, -1, -1 };
int desk_next_event(DeskConn *c, struct desk_event *ev, int timeout_ms)
{
	if (qlen) {
		*ev = queue[qhead];
		qhead = (qhead + 1) % QMAX;
		qlen--;
		return 1;
	}
	for (;;) {
		struct pollfd pf[4] = { { c->fd, POLLIN, 0 }, { desk_extra_fd[0], POLLIN, 0 },
		                        { desk_extra_fd[1], POLLIN, 0 }, { desk_extra_fd[2], POLLIN, 0 } };
		int r = poll(pf, 4, timeout_ms);
		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return r < 0 ? -1 : 0;
		if (!pf[0].revents)
			return 2;
		char m[DESK_MAX_MSG];
		int fd = -1;
		int n = recv_msg(c->fd, m, sizeof m, &fd);
		if (fd >= 0)
			close(fd);
		if (n <= 0)
			return -1;
		if (((struct desk_hdr *)m)->type == DESK_EVENT && n >= (int)sizeof *ev) {
			memcpy(ev, m, sizeof *ev);
			return 1;
		}
		if (((struct desk_hdr *)m)->type == DESK_PREFS && take_prefs(m, n, ev))
			return 1;
	}
}
