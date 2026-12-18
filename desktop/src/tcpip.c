/* Native TCP/IP and BlueSCSI Wi-Fi controls. Only local administrator
 * input can change Wi-Fi credentials or request a new DHCP lease. */
#define _GNU_SOURCE
#include "tcpip.h"
#include "../../macbox/bluescsi_wifi.h"
#include <arpa/inet.h>
#include <errno.h>
#include <net/if.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

enum { W = 416, H = 274 };
static Win *window;
static uint32_t next;
static int admin, confirm, pressed;
static pid_t client;
static const char *status = "";
static const Rect left = {18, 233, 122, 257}, right = {263, 233, 398, 257};

static const char *iface = "eth0";
static void address(int sock, unsigned long op, char *out)
{
	struct ifreq r = {0};
	strcpy(r.ifr_name, iface);
	if (ioctl(sock, op, &r) == 0)
		inet_ntop(AF_INET, &((struct sockaddr_in *)&r.ifr_addr)->sin_addr, out, INET_ADDRSTRLEN);
}

static void gateway(char *out)
{
	FILE *f = fopen("/proc/net/route", "re");
	if (!f)
		return;
	char line[256];
	unsigned dest, gw, flags;
	char dev[16];
	while (fgets(line, sizeof line, f)) {
		if (sscanf(line, "%15s %x %x %x", dev, &dest, &gw, &flags) == 4 && !strcmp(dev, iface) &&
		    !dest && (flags & 3) == 3) {
			/* /proc exposes the host-order integer representation of the network bytes. */
			inet_ntop(AF_INET, &gw, out, INET_ADDRSTRLEN);
			break;
		}
	}
	fclose(f);
}
static void resolver(char *out)
{
	FILE *f = fopen("/etc/resolv.conf", "re");
	if (!f)
		return;
	char line[256], ip[46];
	struct in_addr addr;
	while (fgets(line, sizeof line, f)) {
		if (sscanf(line, " nameserver %45s", ip) == 1 && inet_pton(AF_INET, ip, &addr) == 1) {
			inet_ntop(AF_INET, &addr, out, INET_ADDRSTRLEN);
			break;
		}
	}
	fclose(f);
}
static void button(Surface *s, Rect r, const char *label, int down, int disabled)
{
	int x = (r.x0 + r.x1 - gfx_text_width(label, 1)) / 2;
	gfx_fill(s, r, down ? C_BLACK : C_WHITE);
	gfx_frame(s, r, disabled ? C_GRAY3 : C_BLACK);
	gfx_text(s, x, r.y0 + 16, label, disabled ? C_GRAY4 : down ? C_WHITE : C_BLACK, 1);
}
static const Rect middle = {133, 233, 251, 257}, ssid_box = {98, 145, 398, 169},
		  password_box = {98, 174, 398, 198};
static const Rect more = {329, 107, 389, 130};
static struct wifi_state wifi;
static struct wifi_request credentials;
static int radio, field, page, pending = -1;
static const char *notice;
static int detected(void) { return if_nametoindex(WIFI_IF) && !access(WIFI_SOCKET, F_OK); }
static int working(void) { return wifi.state == WIFI_JOINING || wifi.state == WIFI_SCANNING; }
static void clear_key(void) { explicit_bzero(credentials.key, sizeof credentials.key); }
static void disconnect_panel(void)
{
	clear_key();
	if (pending >= 0)
		close(pending);
	pending = -1;
	field = 0;
}
static void query(int op)
{
	if (pending >= 0)
		close(pending);
	struct wifi_request request = {.op = op};
	if (op == WIFI_JOIN) {
		request = credentials;
		request.op = op;
		clear_key();
	}
	pending = wifi_request_send(&request);
	explicit_bzero(&request, sizeof request);
	if (pending < 0)
		wifi.state = WIFI_OFFLINE;
	next = 0;
}
static void wifi_draw(Surface *s)
{
	char text[96];
	gfx_fill(s, rect_make(0, 0, W, H), C_WHITE);
	gfx_text(s, 18, 24, "BlueSCSI Wi-Fi", C_BLACK, 1);
	gfx_set_clip(s, rect_make(148, 4, 250, 27));
	gfx_text(s, 149, 24, wifi.current.ssid[0] ? wifi.current.ssid : "Not connected", C_BLACK, 0);
	gfx_set_clip(s, rect_make(0, 0, W, H));
	gfx_frame(s, rect_make(18, 34, 380, 102), C_BLACK);
	if (!wifi.count)
		gfx_text(s, 28, 58, "Scan for networks or enter an SSID below.", C_GRAY5, 0);
	for (int i = 0; i < 5 && page + i < wifi.count; i++) {
		struct wifi_ap *a = wifi.list + page + i;
		int y = 35 + 20 * i, sel = !strcmp(a->ssid, credentials.ssid);
		if (sel)
			gfx_fill(s, rect_make(19, y, 305, 20), C_BLACK);
		gfx_set_clip(s, rect_make(22, y, 183, 20));
		gfx_text(s, 25, y + 14, a->ssid, sel ? C_WHITE : C_BLACK, 0);
		gfx_set_clip(s, rect_make(0, 0, W, H));
		snprintf(text, sizeof text, "%d dBm  %s", a->rssi, a->secured ? "Locked" : "Open");
		gfx_text(s, 210, y + 14, text, sel ? C_WHITE : C_BLACK, 0);
	}
	if (wifi.count > 5)
		button(s, more, page ? "Back" : "More", pressed == 6, 0);
	for (int i = 0; i < 2; i++) {
		Rect box = i ? password_box : ssid_box;
		gfx_text(s, 18, box.y0 + 16, i ? "Password" : "SSID", C_BLACK, 1);
		gfx_frame(s, box, C_BLACK);
		if (field == i + 1)
			gfx_frame(s, rect_inset(box, 1), C_BLUE);
		const char *v = credentials.ssid;
		if (i) {
			size_t n = strlen(credentials.key);
			memset(text, '*', n);
			text[n] = 0;
			v = text;
		}
		while (gfx_text_width(v, 0) > 282)
			v++;
		gfx_text(s, 104, box.y0 + 16, v, C_BLACK, 0);
		if (field == i + 1)
			gfx_vline(s, 105 + gfx_text_width(v, 0), box.y0 + 5, box.y1 - 5, C_BLACK);
	}
	const char *msg = !admin   ? "Administrator access required."
			  : notice ? notice
				   : wifi_message(wifi.state);
	if (admin && !notice && wifi.state == WIFI_IDLE && wifi.current.ssid[0]) {
		snprintf(text, sizeof text, "Channel %d   %d dBm", wifi.current.channel, wifi.current.rssi);
		msg = text;
	}
	gfx_text(s, 18, 219, msg, C_BLUE, 0);
	button(s, left, "TCP/IP", pressed == 1, 0);
	button(s, middle, "Scan", pressed == 3, !admin || working());
	button(s, right, "Join", pressed == 2, !admin || working() || !credentials.ssid[0]);
	wm_damage(window, rect_make(0, 0, W, H));
}
static void wifi_action(int hit)
{
	if (hit == 1) {
		disconnect_panel();
		radio = 0;
		return;
	}
	if (hit == 6) {
		page = page ? 0 : 5;
		return;
	}
	if (!admin || working())
		return;
	notice = NULL;
	if (hit == 3) {
		page = 0;
		query(WIFI_SCAN);
	} else if (hit == 4 || hit == 5)
		field = hit - 3;
	else if (hit >= 10 && page + hit - 10 < wifi.count) {
		struct wifi_ap *a = wifi.list + page + hit - 10;
		strcpy(credentials.ssid, a->ssid);
		clear_key();
		field = a->secured ? 2 : 0;
	} else if (hit == 2 && credentials.ssid[0]) {
		int secured = 0;
		for (int i = 0; i < wifi.count; i++)
			if (!strcmp(wifi.list[i].ssid, credentials.ssid))
				secured |= wifi.list[i].secured;
		if ((secured || credentials.key[0]) && strlen(credentials.key) < 8) {
			notice = "Enter a password of 8 to 63 characters.";
			field = 2;
			return;
		}
		field = 0;
		query(WIFI_JOIN);
	}
}
static void wifi_key(const struct desk_event *e)
{
	if (!admin || !e->value || working() || e->mods & (DESK_MOD_CTRL | DESK_MOD_ALT | DESK_MOD_META))
		return;
	if (e->ch == '\t') {
		field = field == 1 ? 2 : 1;
		return;
	}
	if (e->ch == 27) {
		clear_key();
		field = 0;
		return;
	}
	if (e->ch == '\n') {
		wifi_action(2);
		return;
	}
	if (!field)
		return;
	char *v = field == 1 ? credentials.ssid : credentials.key;
	size_t n = strlen(v), limit = field == 1 ? 32 : 63;
	notice = NULL;
	if (e->ch == 8 && n)
		v[n - 1] = 0;
	else if (e->ch >= 32 && e->ch < 127) {
		if (n == limit) {
			notice = "Field is full.";
			return;
		}
		v[n] = e->ch;
		v[n + 1] = 0;
	} else
		return;
	if (field == 1)
		clear_key();
}

static void draw(void)
{
	if (!window)
		return;
	Surface s;
	surface_init(&s, window->buf, W, H, W);
	if (radio) {
		wifi_draw(&s);
		return;
	}
	int available = detected();
	int wireless = !strcmp(iface, WIFI_IF);
	char ip[16] = "Unassigned", mask[16] = "--", router[16] = "--", dns[16] = "--", mac[24] = "--";
	struct ifreq req = {0};
	strcpy(req.ifr_name, iface);
	int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	int present = fd >= 0 && !ioctl(fd, SIOCGIFFLAGS, &req);
	int up = present && (req.ifr_flags & IFF_UP) && (req.ifr_flags & IFF_RUNNING);
	if (present) {
		address(fd, SIOCGIFADDR, ip);
		address(fd, SIOCGIFNETMASK, mask);
		if (!ioctl(fd, SIOCGIFHWADDR, &req)) {
			unsigned char *a = (unsigned char *)req.ifr_hwaddr.sa_data;
			snprintf(mac, sizeof mac, "%02X:%02X:%02X:%02X:%02X:%02X", a[0], a[1], a[2], a[3],
				 a[4], a[5]);
		}
	}
	if (fd >= 0)
		close(fd);
	gateway(router);
	resolver(dns);
	gfx_fill(&s, rect_make(0, 0, W, H), C_WHITE);
	gfx_disc(&s, 25, 20, 6, up ? palette_nearest(0, 153, 51) : C_GRAY4);
	gfx_circle(&s, 25, 20, 6, C_BLACK);
	gfx_text(&s, 39, 24, wireless ? "BlueSCSI  (" WIFI_IF ")" : "Ethernet  (eth0)", C_BLACK, 1);
	const char *link = !present	  ? "Unavailable"
			   : !up	  ? "Link down"
			   : ip[0] == 'U' ? "No address"
					  : "Link active";
	gfx_text(&s, W - 19 - gfx_text_width(link, 1), 24, link, C_BLACK, 1);
	gfx_frame(&s, rect_make(17, 42, W - 34, 121), C_BLACK);
	gfx_fill(&s, rect_make(27, 36, 109, 14), C_WHITE);
	gfx_text(&s, 32, 47, "IPv4 settings", C_BLACK, 1);
	const char *names[] = {"IP address", "Subnet mask", "Router", "DNS server", "Hardware address"};
	const char *values[] = {ip, mask, router, dns, mac};
	for (int k = 0; k < 5; k++) {
		gfx_text(&s, 35, 67 + 20 * k, names[k], C_BLACK, 0);
		gfx_text(&s, 191, 67 + 20 * k, values[k], C_BLACK, 1);
	}
	gfx_text(&s, 18, 181,
		 confirm
		     ? (wireless ? "Request a lease on " WIFI_IF "?" : "Request a new DHCP lease on eth0?")
		 : available && if_nametoindex("eth0") ? "Click the interface name to switch networks."
						       : "Linux supplies the Mac's external connection.",
		 C_BLACK, 1);
	gfx_text(&s, 18, 199,
		 confirm ? "This may replace the address, router and DNS."
			 : "Mac OS keeps its own private network settings.",
		 C_BLACK, 0);
	gfx_text(&s, 18, 219, !admin ? "Administrator access required to renew." : status, C_BLUE, 0);
	if (available && !confirm)
		button(&s, middle, "Wi-Fi...", pressed == 3, 0);
	button(&s, left, confirm ? "Cancel" : "Refresh", pressed == 1, 0);
	button(&s, right,
	       confirm	? "Renew"
	       : client ? "Requesting..."
			: "Renew DHCP...",
	       pressed == 2, !admin || client);
	wm_damage(window, rect_make(0, 0, W, H));
}
void tcp_open(int allowed)
{
	admin = allowed;
	if (window) {
		wm_select(window);
		draw();
		return;
	}
	iface = detected() ? WIFI_IF : "eth0";
	uint8_t *buf = calloc(W, H);
	if (!buf)
		return;
	window = wm_create(W, H, (wm_screen->w - W) / 2, MENUBAR_H + TITLE_H + 28, "Linux TCP/IP", 0, buf, W,
			   NULL, WK_TCPIP);
	if (!window) {
		free(buf);
		return;
	}
	confirm = pressed = 0;
	next = 0;
	draw();
}
static void renew(void)
{
	client = fork();
	if (!client) {
		char *const env[] = {"PATH=/usr/sbin:/usr/bin:/sbin:/bin", NULL};
		execle("/sbin/udhcpc", "udhcpc", "-f", "-i", iface, "-q", "-n", "-t", "3", "-s",
		       "/etc/udhcpc.script", (char *)NULL, env);
		_exit(127);
	}
	if (client < 0) {
		client = 0;
		status = "Could not start DHCP.";
	} else
		status = "Waiting for a DHCP server...";
}
void tcp_event(Win *w, const struct desk_event *e)
{
	if (!window || w != window)
		return;
	if (e->kind == DESK_EV_CLOSE) {
		disconnect_panel();
		radio = 0;
		window = NULL;
		return;
	}
	if (e->kind == DESK_EV_DEACTIVATE) {
		clear_key();
		field = 0;
		confirm = pressed = 0;
		draw();
		return;
	}
	if (radio && e->kind == DESK_EV_KEY) {
		wifi_key(e);
		draw();
		return;
	}
	if (e->kind != DESK_EV_MOUSE_DOWN && e->kind != DESK_EV_MOUSE_UP)
		return;
	int hit = rect_contains(left, e->x, e->y)			 ? 1
		  : rect_contains(right, e->x, e->y) && admin && !client ? 2
									 : 0;
	if (radio) {
		if (rect_contains(middle, e->x, e->y))
			hit = 3;
		else if (rect_contains(ssid_box, e->x, e->y))
			hit = 4;
		else if (rect_contains(password_box, e->x, e->y))
			hit = 5;
		else if (wifi.count > 5 && rect_contains(more, e->x, e->y))
			hit = 6;
		else if (e->x >= 19 && e->x < 325 && e->y >= 35 && e->y < 135)
			hit = 10 + (e->y - 35) / 20;
	} else if (!confirm && detected()) {
		if (rect_contains(middle, e->x, e->y))
			hit = 3;
		else if (e->x >= 18 && e->x < 220 && e->y < 32 && if_nametoindex("eth0") && !client)
			hit = 4;
	}
	if (e->kind == DESK_EV_MOUSE_DOWN) {
		pressed = hit;
	} else {
		if (pressed == hit && hit) {
			if (radio)
				wifi_action(hit);
			else if (hit == 3) {
				radio = 1;
				page = 0;
				field = 1;
				notice = NULL;
				query(WIFI_STATUS);
			} else if (hit == 4) {
				iface = !strcmp(iface, "eth0") ? WIFI_IF : "eth0";
				status = "";
			} else if (hit == 1)
				confirm = 0;
			else if (!confirm)
				confirm = 1;
			else {
				confirm = 0;
				renew();
			}
		}
		pressed = 0;
	}
	draw();
}
void tcp_reaped(pid_t pid, int result)
{
	if (!client || client != pid)
		return;
	client = 0;
	status =
	    WIFEXITED(result) && !WEXITSTATUS(result) ? "DHCP lease obtained." : "No DHCP lease obtained.";
	draw();
}
int tcp_timeout(uint32_t now, int timeout)
{
	if (!window)
		return timeout;
	int wait = next ? (int)(next - now) : 0;
	if (wait < 0)
		wait = 0;
	return timeout < 0 || wait < timeout ? wait : timeout;
}
void tcp_tick(uint32_t now)
{
	if (window && (!next || (int)(now - next) >= 0)) {
		if (radio) {
			if (pending < 0)
				query(WIFI_STATUS);
			if (pending >= 0) {
				struct wifi_state result;
				int n = recv(pending, &result, sizeof result, MSG_DONTWAIT | MSG_TRUNC);
				if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
					next = now + 100;
					return;
				}
				close(pending);
				pending = -1;
				if (n == sizeof result && result.count <= 10)
					wifi = result;
				else
					wifi.state = WIFI_OFFLINE;
				if (page >= wifi.count)
					page = 0;
			}
		}
		draw();
		next = now + (radio && working() ? 500 : 3000);
	}
}
