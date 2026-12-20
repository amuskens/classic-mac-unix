/* Native Terminal. One unprivileged shell and controlling PTY per window. */
#define _GNU_SOURCE
#include "../../tools/terminal/vt.h"
#include "clip.h"
#include "deskc.h"
#include "finder.h"
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <pty.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

enum { CW = 8, CH = 14, PAD = 5, HISTORY = 256 };
static VT vt;
static DeskWin *win;
static int master, first = -1, last = -1, active, offset, head, lines;
/* Four bytes per visible cell. The key includes the resolved cursor,
 * selection and reverse-video colors, so plain typing changes two cells. */
static uint32_t *painted;
static int reset_surface = 1;
static VTCell (*history)[VT_MAX_COLS];
static unsigned char colors[16];
static unsigned char *input;
static size_t pending;
#define INPUT_SIZE (4 * DESK_CLIP_MSG_MAX)

static void queue(void *ctx, const char *s, int n)
{
	if (n < 0 || n > INPUT_SIZE - pending)
		return;
	memcpy(input + pending, s, n);
	pending += n;
}
static void save_row(void *ctx, const VTCell *row, int cols)
{
	memcpy(history[head], row, cols * sizeof *row);
	for (int i = cols; i < VT_MAX_COLS; i++)
		history[head][i] = (VTCell){' ', 0, 255, 255};
	head = (head + 1) % HISTORY;
	if (lines < HISTORY)
		lines++;
	if (offset && offset < lines)
		offset++;
}
static VTCell cell(int x, int y)
{
	y -= offset;
	return y < 0 ? history[(head + y + HISTORY) % HISTORY][x] : VT_CELL(&vt, x, y);
}
static void draw(void)
{
	Surface *s = &win->s;
	int lo = first < last ? first : last, hi = first > last ? first : last;
	desk_edit(win, DESK_EDIT_ALL | DESK_EDIT_PASTE | (lo >= 0 ? DESK_EDIT_COPY : 0));
	static int old;
	int full = reset_surface || vt.full_redraw || vt.scroll_n || offset;
	Rect changed = {0};
	if (reset_surface) {
		free(painted);
		painted = malloc((size_t)vt.cols * vt.rows * sizeof *painted);
		changed = rect_make(0, 0, s->w, s->h);
		gfx_fill(s, changed, C_WHITE);
	}
	for (int y = 0; y < vt.rows; y++) {
		if (!full && !vt.dirty[y] && y != old && y != vt.cy)
			continue;
		for (int x = 0; x < vt.cols; x++) {
			VTCell c = cell(x, y);
			int i = y * vt.cols + x;
			int a = PAD + x * CW, b = PAD + y * CH;
			int fg = c.fg < 16 ? colors[c.fg] : C_BLACK, bg = c.bg < 16 ? colors[c.bg] : C_WHITE;
			if (gfx_screen_bits == 1) {
				bg = bg == C_BLACK ? C_BLACK : C_WHITE;
				fg = bg == C_WHITE ? C_BLACK : C_WHITE;
			}
			if (!!(c.attr & VT_REVERSE) ^ !!vt.reverse_video ^
			    (active && !offset && vt.cursor_visible && x == vt.cx && y == vt.cy)) {
				int tmp = fg;
				fg = bg;
				bg = tmp;
			}
			if (i >= lo && i <= hi) {
				bg = gfx_screen_bits == 1 ? C_BLACK : C_BLUE;
				fg = C_WHITE;
			}
			if (painted) {
				uint32_t key = (uint32_t)c.ch << 24 | c.attr << 16 | fg << 8 | bg;
				if (!reset_surface && painted[i] == key) continue;
				painted[i] = key;
			}
			Rect box = rect_make(a, b, CW, CH);
			if (!reset_surface) changed = rect_union(changed, box);
			if (!reset_surface || bg != C_WHITE) gfx_fill(s, box, bg);
			if (c.ch != ' ') {
				char ch[2] = {c.ch, 0};
				int bold = !!(c.attr & VT_BOLD);
				int width = gfx_text_width(ch, bold) - 1;
				gfx_text(s, a + (CW - width) / 2, b + 11, ch, fg, bold);
			}
			if (c.attr & VT_UNDERLINE)
				gfx_hline(s, a, a + CW, b + 12, fg);
		}
	}
	if (reset_surface) gfx_grow_box(s);
	old = vt.cy;
	vt_clear_damage(&vt);
	reset_surface = 0;
	if (!rect_empty(changed)) desk_damage(win, changed);
}
static void copy(void)
{
	int lo = first < last ? first : last, hi = first > last ? first : last, n = 0;
	if (lo < 0)
		return;
	/* Cells already contain Mac Roman. Allow one CR per row boundary. */
	char *text = malloc(hi - lo + 1 + hi / vt.cols - lo / vt.cols);
	if (!text)
		return;
	for (int i = lo; i <= hi; i++) {
		text[n++] = cell(i % vt.cols, i / vt.cols).ch;
		if (i == hi || i % vt.cols == vt.cols - 1) {
			while (n && text[n - 1] == ' ')
				n--;
			if (i != hi)
				text[n++] = '\r';
		}
	}
	desk_copy_mac(win, text, n);
	free(text);
}
static void paste(void)
{
	unsigned char *buf = malloc(DESK_CLIP_MSG_MAX);
	if (!buf)
		return;
	int n = desk_get_clip(win->conn, buf, DESK_CLIP_MSG_MAX);
	if (n > 0 && !clip_check(buf, n)) {
		struct desk_clip *m = (void *)buf;
		unsigned char *p = (void *)(m + 1);
		for (int j = 0; j < m->count; j++) {
			struct desk_flavor f;
			memcpy(&f, p, sizeof f);
			p += sizeof f;
			if (f.type == DESK_CLIP_TEXT && f.len * 3 <= INPUT_SIZE - pending) {
				/* Paste as editable input. Never submit pasted commands. */
				for (unsigned i = 0; i < f.len; i++) {
					char ch[4];
					int len = vt_utf8_encode(
					    p[i] < 32 || p[i] == 127 ? ' ' : vt_macroman_to_unicode(p[i]),
					    ch);
					queue(NULL, ch, len);
				}
			}
			p += (f.len + 3) & ~3;
		}
	}
	free(buf);
}
static int key(struct desk_event e)
{
	int ch = e.ch;
	if (e.mods & DESK_MOD_META) {
		/* The desktop routes standard File and Edit shortcuts as commands. */
		if (e.code == KEY_DOT)
			queue(NULL, "\003", 1);
		return 1;
	}
	if ((e.mods & DESK_MOD_SHIFT) && !vt.alt_active && (e.code == KEY_PAGEUP || e.code == KEY_PAGEDOWN)) {
		offset += (e.code == KEY_PAGEUP ? 1 : -1) * (vt.rows - 1);
		if (offset > lines)
			offset = lines;
		if (offset < 0)
			offset = 0;
		first = last = -1;
		vt_mark_all(&vt);
		return 1;
	}
	const char *seq = NULL;
	char arrow[] = "\033[A";
	switch (e.code) {
	case KEY_UP:
	case KEY_DOWN:
	case KEY_RIGHT:
	case KEY_LEFT:
		arrow[1] = vt.appcursor ? 'O' : '[';
		arrow[2] = e.code == KEY_UP	 ? 'A'
			   : e.code == KEY_DOWN	 ? 'B'
			   : e.code == KEY_RIGHT ? 'C'
						 : 'D';
		seq = arrow;
		break;
	case KEY_HOME:
		seq = "\033[H";
		break;
	case KEY_END:
		seq = "\033[F";
		break;
	case KEY_PAGEUP:
		seq = "\033[5~";
		break;
	case KEY_PAGEDOWN:
		seq = "\033[6~";
		break;
	case KEY_INSERT:
		seq = "\033[2~";
		break;
	case KEY_DELETE:
		seq = "\033[3~";
		break;
	case KEY_BACKSPACE:
		ch = 127;
		break;
	case KEY_ENTER:
	case KEY_KPENTER:
		ch = '\r';
		break;
	case KEY_NUMLOCK: /* Apple keypad Clear requests a shell redraw. */
		ch = '\f';
		break;
	default:
		if (!ch)
			return 1;
	}
	if (offset || first >= 0) {
		offset = 0;
		first = last = -1;
		vt_mark_all(&vt);
	}
	if (seq)
		queue(NULL, seq, strlen(seq));
	else {
		if (e.mods & DESK_MOD_CTRL)
			ch &= 31;
		if (e.mods & DESK_MOD_ALT)
			queue(NULL, "\033", 1);
		char c = ch;
		queue(NULL, &c, 1);
	}
	return 1;
}
static struct winsize size(void) { return (struct winsize){.ws_row = vt.rows, .ws_col = vt.cols}; }
static int event(struct desk_event e)
{
	switch (e.kind) {
	case DESK_EV_MENU:
		if (e.code == F_ALL) {
			/* Select the current viewport, including when scrolled back. */
			first = 0;
			last = vt.rows * vt.cols - 1;
			vt_mark_all(&vt);
		} else if (e.code == F_COPY)
			copy();
		else if (e.code == F_PASTE)
			paste();
		break;
	case DESK_EV_CLOSE:
		return 0;
	case DESK_EV_ACTIVATE:
	case DESK_EV_DEACTIVATE:
		active = e.kind == DESK_EV_ACTIVATE;
		break;
	case DESK_EV_KEY:
		if (e.value)
			return key(e);
		break;
	case DESK_EV_MOUSE_DOWN:
	case DESK_EV_MOUSE_MOVE:
	case DESK_EV_MOUSE_UP: {
		int x = (e.x - PAD) / CW, y = (e.y - PAD) / CH;
		if (x < 0)
			x = 0;
		if (x >= vt.cols)
			x = vt.cols - 1;
		if (y < 0)
			y = 0;
		if (y >= vt.rows)
			y = vt.rows - 1;
		last = y * vt.cols + x;
		if (e.kind == DESK_EV_MOUSE_DOWN)
			first = last;
		if (e.kind == DESK_EV_MOUSE_UP && first == last)
			first = last = -1;
		vt_mark_all(&vt);
		break;
	}
	case DESK_EV_RESIZE: {
		if (vt_resize(&vt, (e.x - 2 * PAD - DESK_GROW_SIZE) / CW, (e.y - 2 * PAD) / CH))
			return 0;
		surface_init(&win->s, win->s.pix, e.x, e.y, win->s.stride);
		reset_surface = 1;
		struct winsize ws = size();
		ioctl(master, TIOCSWINSZ, &ws);
		first = last = -1;
		offset = 0;
		vt_mark_all(&vt);
		break;
	}
	}
	return 1;
}
int desk_term_main(void)
{
	DeskConn conn;
	if (!getuid() || desk_connect(&conn, "Terminal"))
		return 1;
	int cols = (conn.screen_w - 32) / CW, rows = (conn.screen_h - 100) / CH;
	if (cols > 80)
		cols = 80;
	if (rows > 24)
		rows = 24;
	input = malloc(INPUT_SIZE);
	history = calloc(HISTORY, sizeof *history);
	if (!input || !history || vt_init(&vt, cols, rows))
		return 1;
	vt.reply = queue;
	vt.history = save_row;
	palette_init();
	gfx_fixed_cells();
	static const int ansi[] = {0,	     0xb00000, 0x007000, 0x996600, 0x0033bb, 0x990099,
				   0x007777, 0xcccccc, 0x666666, 0xff3333, 0x009933, 0xcc9900,
				   0x3366ff, 0xcc33cc, 0x009999, 0xffffff};
	for (int i = 0; i < 16; i++)
		colors[i] = palette_nearest(ansi[i] >> 16, (ansi[i] >> 8) & 255, ansi[i] & 255);
	win = desk_window(&conn, cols * CW + 2 * PAD + DESK_GROW_SIZE, rows * CH + 2 * PAD, -1, -1, "Terminal",
			  DESK_WF_ZOOM | DESK_WF_TERMINAL | DESK_WF_GROW);
	if (!win)
		return 1;
	struct winsize ws = size();
	pid_t child = forkpty(&master, NULL, NULL, &ws);
	if (child < 0) {
		perror("forkpty");
		return 1;
	}
	if (!child) {
		signal(SIGPIPE, SIG_DFL);
		setenv("TERM", "xterm-color", 1);
		const char *home = getenv("HOME");
		char path[512];
		if (home && snprintf(path, sizeof path, "/usr/sbin:/usr/bin:/sbin:/bin:%s/.local/bin", home) < (int)sizeof path)
			setenv("PATH", path, 1);
		setenv("PS1", "\\u@\\h:\\w\\$ ", 1);
		execl("/bin/sh", "sh", "-i", (char *)NULL);
		_exit(127);
	}
	fcntl(master, F_SETFL, O_NONBLOCK);
	vt_mark_all(&vt);
	draw();
	for (;;) {
		struct desk_event e;
		int r;
		while ((r = desk_next_event(&conn, &e, 0)) > 0) {
			if (!event(e))
				goto done;
			if (e.kind != DESK_EV_KEY || vt.full_redraw)
				draw();
		}
		if (r < 0)
			break;
		struct pollfd fds[] = {{conn.fd, POLLIN, 0}, {master, POLLIN | (pending ? POLLOUT : 0), 0}};
		if (poll(fds, 2, -1) < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (fds[1].revents & POLLOUT) {
			ssize_t n = write(master, input, pending);
			if (n > 0) {
				pending -= n;
				memmove(input, input + n, pending);
			}
		}
		if (fds[1].revents & (POLLIN | POLLERR | POLLHUP)) {
			unsigned char buf[4096];
			ssize_t n = read(master, buf, sizeof buf);
			if (n < 0 && (errno == EAGAIN || errno == EINTR))
				continue;
			if (n <= 0)
				break;
			vt_feed(&vt, buf, n);
			if (vt.alt_active)
				offset = 0;
			draw();
		}
	}
done:
	close(master);
	waitpid(child, NULL, WNOHANG);
	vt_free(&vt);
	free(input);
	free(history);
	free(painted);
	return 0;
}
