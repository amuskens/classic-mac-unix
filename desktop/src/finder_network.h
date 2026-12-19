/* Included by finder.c. The desktop user owns this window. A one-shot
 * helper handles the mount without blocking the Finder event loop. */
#include "netshare.h"
#include <fcntl.h>

enum { NW = 430, NH = 236, NET_ROWS = 7 };
static struct {
	View view;
	struct net_request request;
	int fd, field, count, selected, first;
	char names[32][SHARE_MAX+1];
	char status[128];
	char addresses[32][256]; /* successful addresses only, no credentials */
	int recent;
	unsigned last_click;
} network = {.fd = -1};

static void network_list(void)
{
	network.count = network.first = network.selected = 0;
	DIR *dir = opendir(NETWORK_DIR);
	if (!dir) return;
	struct dirent *entry;
	while (network.count < 32 && (entry = readdir(dir)))
		if (*entry->d_name != '.' && strlen(entry->d_name) <= SHARE_MAX)
			strcpy(network.names[network.count++], entry->d_name);
	closedir(dir);
}

static void net_button(Surface *s, int x, int w, const char *label, int enabled, int primary)
{
	box(s, x, 198, w, 24, C_WHITE);
	if (primary) gfx_frame(s, rect_make(x-2, 196, w+4, 28), C_BLACK);
	gfx_text(s, x + (w - gfx_text_width(label, primary))/2, 214, label, enabled ? C_BLACK : C_GRAY4, primary);
}

static char *net_field(int i)
{
	return i == 0 ? network.request.url : i == 1 ? network.request.user : network.request.password;
}

static const char *network_address(const char *name)
{
	for (int i = 0; i < network.recent; i++)
		if (!strcmp(base(network.addresses[i]), name)) return network.addresses[i];
	return "";
}

static void network_draw(void)
{
	View *v = &network.view;
	Surface *s = &v->win->s;
	int idle = network.fd < 0;
	Rect all = rect_make(0, 0, NW, NH);
	gfx_fill(s, all, C_WHITE);
	if (v->dialog == F_CONNECT) {
		const char *labels[] = {"Server", "User", "Password"};
		for (int i = 0; i < 3; i++) {
			int y = 12 + i*31;
			gfx_text(s, 13, y+16, labels[i], C_BLACK, 1);
			box(s, 98, y, 317, 23, C_WHITE);
			char mask[sizeof network.request.password];
			const char *p = net_field(i);
			if (i == 2) {
				memset(mask, '*', strlen(p));
				mask[strlen(p)] = 0;
				p = mask;
			}
			while (gfx_text_width(p, 0) > 302) p++;
			gfx_text(s, 104, y+16, p, C_BLACK, 0);
			if (idle && network.field == i) {
				int x = 105 + gfx_text_width(p, 0);
				gfx_vline(s, x, y+4, y+19, C_BLACK);
				gfx_frame(s, rect_make(96, y-2, 321, 27), C_BLACK);
			}
		}
		gfx_text(s, 14, 116, "SMB: smb://server/share   (blank user for guest)", C_BLACK, 0);
		gfx_text(s, 14, 133, "AppleShare: afp://server/volume or atalk://42.7:4/volume", C_BLACK, 0);
		gfx_text(s, 14, 150, "AppleShare is read-only and uses guest access.", C_BLACK, 0);
		net_button(s, 14, 100, "Network", idle, 0);
		if (network.recent) net_button(s, 122, 102, "Last Server", idle, 0);
		net_button(s, 240, 76, "Cancel", idle, 0);
		net_button(s, 327, 87, "Connect", idle, 1);
	} else {
		gfx_text(s, 14, 21, "Connected volumes", C_BLACK, 1);
		if (network.count) gfx_text(s, 187, 21, "Server address", C_BLACK, 1);
		box(s, 14, 30, NW-28, 130, C_WHITE);
		if (!network.count) gfx_text(s, 28, 55, "Use Connect to Server to open a shared volume.", C_BLACK, 0);
		for (int i = network.first; i < network.count && i < network.first + NET_ROWS; i++) {
			int y = 32 + 18*(i-network.first);
			int active = network.selected == i;
			if (active) gfx_fill(s, rect_make(16, y, NW-32, 18), C_BLACK);
			char label[256];
			fit(label, network.names[i], 144);
			gfx_text(s, 25, y+13, label, active ? C_WHITE : C_BLACK, 1);
			fit(label, network_address(network.names[i]), 213);
			gfx_text(s, 187, y+13, label, active ? C_WHITE : C_BLACK, 0);
		}
		net_button(s, 14, 155, "Connect to Server...", idle, 1);
		net_button(s, 225, 100, "Disconnect", idle && network.count, 0);
		net_button(s, 335, 80, "Open", idle && network.count, 0);
	}
	gfx_text(s, 14, 181, network.status, C_BLACK, 1);
	desk_damage(v->win, all);
}

static void network_show(int cmd)
{
	View *v = &network.view;
	if (network.fd >= 0) { request(v, DESK_SELECT); return; }
	if (v->win) close_view(v);
	explicit_bzero(&network.request, sizeof network.request);
	v->win = desk_window(&conn, NW, NH, -1, -1, cmd == F_CONNECT ? "Connect to Server" : "Network",
	                     DESK_WF_FINDER);
	if (!v->win) return;
	v->dialog = cmd;
	network.field = 0;
	network.last_click = 0;
	*network.status = 0;
	if (cmd == F_NETWORK) network_list();
	network_draw();
}

static int network_open(const char *name)
{
	char path[FIND_PATH];
	return find_join(path, NETWORK_DIR, name) || open_folder(path, 0);
}

static void network_start(int disconnect)
{
	struct net_request *r = &network.request;
	r->disconnect = disconnect;
	if (!disconnect) {
		network_list();
		if (network.count >= 32) { strcpy(network.status, "Disconnect a volume first."); return; }
	}
	if (disconnect) strcpy(r->url, network.names[network.selected]);
	if (!disconnect && !*r->url) { strcpy(network.status, "Enter a server and volume."); return; }
	int pair[2];
	if (socketpair(AF_UNIX, SOCK_STREAM|SOCK_CLOEXEC, 0, pair)) goto failed;
	pid_t child = fork();
	if (!child) {
		if (dup2(pair[1], 0) < 0 || dup2(pair[1], 1) < 0) _exit(1);
		execl("/usr/bin/doas", "doas", "-n", "/usr/bin/desk", "netmount", (char *)NULL);
		_exit(1);
	}
	close(pair[1]);
	if (child < 0 || send(pair[0], r, sizeof *r, MSG_NOSIGNAL) != sizeof *r) {
		close(pair[0]);
		goto failed;
	}
	shutdown(pair[0], SHUT_WR);
	explicit_bzero(r->password, sizeof r->password);
	network.fd = pair[0];
	strcpy(network.status, disconnect ? "Disconnecting..." : "Connecting...");
	return;
failed:
	explicit_bzero(r->password, sizeof r->password);
	strcpy(network.status, "Cannot start the connection helper.");
}

static void network_poll(void)
{
	struct net_result reply;
	int n = recv(network.fd, &reply, sizeof reply, MSG_DONTWAIT);
	if (n < 0 && (errno == EAGAIN || errno == EINTR)) return;
	close(network.fd);
	network.fd = -1;
	if (n != sizeof reply) strcpy(network.status, "Connection helper unavailable.");
	else if (reply.error) {
		const char *msg = reply.error == EINVAL ? "Check the server address and share name." :
		                  reply.error == EEXIST ? "A volume with that name is already connected." :
		                  reply.error == EACCES ? "Access denied. Check the account or guest access." :
		                  reply.error == EOPNOTSUPP ? "This login or protocol is not supported." :
		                  strerror(reply.error);
		snprintf(network.status, sizeof network.status, "%.60s", msg);
	} else if (network.request.disconnect) {
		char path[FIND_PATH];
		if (!find_join(path, NETWORK_DIR, reply.name))
			for (View *v = views+1; v < views+WINDOWS; v++)
				if (v->win && (!strcmp(v->path, path) || below(v->path, path))) close_view(v);
		network_list();
		strcpy(network.status, "Disconnected.");
	} else {
		int i = 0;
		while (i < network.recent && strcmp(base(network.addresses[i]), reply.name)) i++;
		if (i == network.recent && i < 32) network.recent++;
		if (i == 32) i--;
		memmove(network.addresses+1, network.addresses, i*sizeof network.addresses[0]);
		strcpy(network.addresses[0], network.request.url);
		network_show(F_NETWORK);
		if (!network.view.win) return;
		for (int i = 0; i < network.count; i++) if (!strcmp(network.names[i], reply.name)) network.selected = i;
		if (network.selected >= NET_ROWS) network.first = network.selected-NET_ROWS+1;
		if (network_open(reply.name)) strcpy(network.status, "Connected. Could not open the volume.");
	}
	network_draw();
}

static void network_event(struct desk_event e)
{
	View *v = &network.view;
	if (network.fd >= 0) return;
	int key = e.kind == DESK_EV_KEY && e.value;
	int click = e.kind == DESK_EV_MOUSE_DOWN;
	if (e.kind == DESK_EV_CLOSE || (key && (e.code == KEY_ESC ||
	    (e.code == KEY_W && (e.mods & DESK_MOD_META))))) {
		explicit_bzero(&network.request, sizeof network.request);
		close_view(v);
		return;
	}
	if ((e.kind == DESK_EV_MENU && (e.code == F_CONNECT || e.code == F_NETWORK)) ||
	    (key && e.code == KEY_K && (e.mods & DESK_MOD_META))) {
		network_show(key ? (e.mods & DESK_MOD_SHIFT ? F_NETWORK : F_CONNECT) : e.code);
		return;
	}
	if (!key && !click) return;
	int buttons = click && e.y >= 198 && e.y < 222;
	if (v->dialog == F_CONNECT) {
		if (buttons && e.x >= 14 && e.x < 114) { network_show(F_NETWORK); return; }
		if (buttons && e.x >= 122 && e.x < 224 && network.recent) {
			explicit_bzero(&network.request, sizeof network.request);
			strcpy(network.request.url, network.addresses[0]);
			network.field = 1;
		}
		if (buttons && e.x >= 240 && e.x < 316) {
			explicit_bzero(&network.request, sizeof network.request);
			close_view(v);
			return;
		}
		if ((key && e.code == KEY_ENTER) || (buttons && e.x >= 327 && e.x < 414)) network_start(0);
		else if (click && e.y >= 12 && e.y < 105) network.field = (e.y-12)/31;
		else if (key && e.code == KEY_TAB) network.field = (network.field + (e.mods & DESK_MOD_SHIFT ? 2 : 1))%3;
		else if (key && !(e.mods & DESK_MOD_META)) {
			char *p = net_field(network.field);
			size_t len = strlen(p), limit = network.field == 0 ? sizeof network.request.url :
			                              network.field == 1 ? sizeof network.request.user : sizeof network.request.password;
			if (e.code == KEY_BACKSPACE && len) p[len-1] = 0;
			else if (e.ch >= 32 && e.ch < 127 && len+1 < limit) { p[len] = e.ch; p[len+1] = 0; }
		}
	} else {
		int row = network.first + (e.y-32)/18;
		if ((buttons && e.x >= 14 && e.x < 169) || (key && e.code == KEY_ENTER && !network.count)) {
			network_show(F_CONNECT);
			return;
		}
		if (click && e.y >= 32 && e.y < 158 && row < network.count) {
			if (row == network.selected && network.last_click &&
			    e.time_ms-network.last_click < wm_click_ms(500))
				network_open(network.names[row]);
			network.last_click = e.time_ms;
			network.selected = row;
		}
		if (key && e.code == KEY_DOWN && network.selected+1 < network.count) network.selected++;
		if (key && e.code == KEY_UP && network.selected) network.selected--;
		if (network.selected < network.first) network.first = network.selected;
		if (network.selected >= network.first+NET_ROWS) network.first = network.selected-NET_ROWS+1;
		if (network.count && buttons && e.x >= 225 && e.x < 325) network_start(1);
		if (network.count && ((buttons && e.x >= 335 && e.x < 415) || (key && e.code == KEY_ENTER)))
			if (network_open(network.names[network.selected])) strcpy(network.status, "Could not open volume.");
	}
	network_draw();
}
