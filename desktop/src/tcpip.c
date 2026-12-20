/* Native TCP/IP and BlueSCSI Wi-Fi controls. Only local administrator
 * input can change Wi-Fi credentials or request a new DHCP lease. */
#define _GNU_SOURCE
#include "tcpip.h"
#include "controls.h"
#include "../../macbox/bluescsi_wifi.h"
#include <arpa/inet.h>
#include <errno.h>
#include <linux/input.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

enum { W = 416, TABS = 36, MAX_CONTROLS = 9 };
struct adapter {
	char name[IFNAMSIZ], title[40], driver[64];
	int ethernet;
};
static struct adapter *cards;
static int tab, count;
static const Rect tabs[] = {{35, 8, 207, 36}, {209, 8, 381, 36}};
static const Rect prev_tab = {5, 9, 30, 32}, next_tab = {386, 9, 411, 32};
static Win *window;
static uint32_t next;
static int admin, confirm, pressed_tab;
static UiState ui;
static pid_t client;
static const char *status = "";
static char lease_name[IFNAMSIZ];
static int compact, height;
static Rect left, middle, right, ssid_box, password_box;
static void layout(void)
{
	/* A compact Mac has room for two complete network rows above the Dock. */
	compact = wm_screen->h < 460;
	height = TABS + (compact ? 212 : 306);
	int y = compact ? 150 : 233;
	left = rect_make(18,y,104,24);
	middle = rect_make(133,y,118,24);
	right = rect_make(263,y,135,24);
	ssid_box = rect_make(98,compact ? 72 : 145,300,24);
	password_box = rect_offset(ssid_box,0,29);
}

static char iface[IFNAMSIZ];
static int is_wifi(void) { return wifi_index(iface) >= 0; }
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
enum { NET_LIST = 1, NET_SSID, NET_KEY, NET_SAVE, NET_RECALL, NET_FORGET, NET_SCAN, NET_JOIN,
       NET_TCP, NET_WIFI, NET_REFRESH, NET_CANCEL, NET_RENEW };
static struct wifi_state wifi;
static struct wifi_request credentials;
static int radio, first_ap, selected_ap = -1, pending = -1;
static const char *notice;
static int detected(void)
{
	struct sockaddr_un addr = {0};
	wifi_path(wifi_index(iface), &addr);
	return if_nametoindex(iface) && !access(addr.sun_path, F_OK);
}
static int working(void) { return wifi.state == WIFI_JOINING || wifi.state == WIFI_SCANNING; }
static int can_edit(void) { return admin && !working() && wifi.state != WIFI_OFFLINE; }
static void clear_key(void) { explicit_bzero(credentials.key, sizeof credentials.key); credentials.remember = 0; }
static void disconnect_panel(void)
{
	clear_key();
	if (pending >= 0)
		close(pending);
	pending = -1;
	ui = (UiState){0};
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
	pending = wifi_request_send(wifi_index(iface), &request);
	explicit_bzero(&request, sizeof request);
	if (pending < 0)
		wifi.state = WIFI_OFFLINE;
	next = 0;
}
/* Keep the network queries out of keyboard editing and scrollbar tracking.
 * Polling still catches DHCP or device changes while the panel is open. */
static struct link_info {
	int missing, present, up;
	char ip[16], mask[16], router[16], dns[16], mac[24];
} info;
static int refresh_link(void)
{
	struct link_info v = {.ip = "Unassigned", .mask = "--", .router = "--", .dns = "--", .mac = "--"};
	v.missing = is_wifi() && !detected();
	if (v.missing) {
		wifi.state = WIFI_OFFLINE;
		if (!info.missing) disconnect_panel();
		confirm = 0;
	} else {
		struct ifreq req = {0};
		strcpy(req.ifr_name, iface);
		int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
		v.present = fd >= 0 && !ioctl(fd, SIOCGIFFLAGS, &req);
		v.up = v.present && (req.ifr_flags & IFF_UP) && (req.ifr_flags & IFF_RUNNING);
		if (v.present) {
			address(fd, SIOCGIFADDR, v.ip);
			if (!radio) {
				address(fd, SIOCGIFNETMASK, v.mask);
				if (cards[tab].ethernet && !ioctl(fd, SIOCGIFHWADDR, &req)) {
					unsigned char *a = (unsigned char *)req.ifr_hwaddr.sa_data;
					snprintf(v.mac, sizeof v.mac, "%02X:%02X:%02X:%02X:%02X:%02X",
						 a[0], a[1], a[2], a[3], a[4], a[5]);
				}
			}
		}
		if (fd >= 0)
			close(fd);
		if (!radio) {
			gateway(v.router);
			resolver(v.dns);
		}
	}
	if (!memcmp(&info, &v, sizeof v))
		return 0;
	info = v;
	return 1;
}

static void network_row(Surface *s, Rect r, int index, int selected)
{
	const struct wifi_ap *a = &wifi.list[index];
	uint8_t ink = selected ? C_WHITE : can_edit() ? C_BLACK : C_GRAY4;
	if (a->secured) {
		gfx_frame(s, rect_make(r.x0 + 7, r.y0 + 4, 6, 7), ink);
		gfx_fill(s, rect_make(r.x0 + 5, r.y0 + 9, 10, 7), ink);
	}
	Rect clip = s->clip;
	r.x1 -= 152;
	s->clip = rect_isect(clip, r);
	gfx_text(s, r.x0 + 20, r.y0 + 14, a->ssid, ink, 0);
	s->clip = clip;
	char signal[16];
	snprintf(signal, sizeof signal, "%d dBm", a->rssi);
	gfx_text(s, r.x1 + 68 - gfx_text_width(signal, 0), r.y0 + 14, signal, ink, 0);
	gfx_text(s, r.x1 + 80, r.y0 + 14, a->secured ? "Password" : "Open", ink, 0);
}

static int controls(UiControl *c)
{
	int n = 0;
	if (info.missing) {
		c[n++] = (UiControl){NET_REFRESH, UI_BUTTON, left, "Refresh"};
	} else if (radio) {
		int disabled = can_edit() ? 0 : UI_DISABLED;
		int y = compact ? 182 : 266;
		int saved = wifi.saved[0] ? disabled : UI_DISABLED;
		c[n++] = (UiControl){NET_LIST, UI_LIST, rect_make(18,compact ? 25 : 34,380,compact ? 42 : 102), .count = wifi.count,
			.value = selected_ap, .first = &first_ap, .row = network_row,
			.flags = disabled ? UI_READONLY : 0};
		c[n++] = (UiControl){NET_SSID, UI_FIELD, ssid_box, .flags = disabled};
		c[n++] = (UiControl){NET_KEY, UI_FIELD, password_box, .flags = disabled};
		c[n++] = (UiControl){NET_TCP, UI_BUTTON, left, "TCP/IP"};
		c[n++] = (UiControl){NET_SCAN, UI_BUTTON, middle, "Scan", .flags = disabled};
		c[n++] = (UiControl){NET_JOIN, UI_BUTTON, right, "Join",
			.flags = !disabled && credentials.ssid[0] ? UI_DEFAULT : UI_DISABLED};
		c[n++] = (UiControl){NET_SAVE, UI_CHECK, rect_make(18,y,140,24), "Save password",
			.value = credentials.remember, .flags = disabled};
		c[n++] = (UiControl){NET_RECALL, UI_BUTTON, rect_make(163,y,113,24), "Use saved", .flags = saved};
		c[n++] = (UiControl){NET_FORGET, UI_BUTTON, rect_make(285,y,113,24), "Forget", .flags = saved};
	} else {
		c[n++] = (UiControl){confirm ? NET_CANCEL : NET_REFRESH, UI_BUTTON, left,
			confirm ? "Cancel" : "Refresh", .flags = confirm ? UI_DEFAULT : 0};
		if (is_wifi() && !confirm)
			c[n++] = (UiControl){NET_WIFI, UI_BUTTON, middle, "Networks..."};
		c[n++] = (UiControl){NET_RENEW, UI_BUTTON, right,
			confirm ? "Renew" : client ? "Requesting..." : "Renew DHCP...",
			.flags = !admin || client || !info.present || !cards[tab].ethernet ? UI_DISABLED : 0};
	}
	return n;
}

static void wifi_field(Surface *s, int password)
{
	Rect box = password ? password_box : ssid_box;
	uint8_t ink = can_edit() ? C_BLACK : C_GRAY4;
	int focused = can_edit() && ui.focus == (password ? NET_KEY : NET_SSID);
	gfx_text(s, 18, box.y0+16, password ? "Password" : "SSID", ink, 1);
	gfx_frame(s, box, ink);
	if (focused) gfx_frame(s, rect_inset(box,1), C_BLUE);
	char mask[sizeof credentials.key];
	const char *v = credentials.ssid;
	if (password) {
		size_t n = strlen(credentials.key);
		memset(mask, '*', n);
		mask[n] = 0;
		v = mask;
	}
	int end = gfx_text(s, 104, box.y0+16, gfx_text_tail(v,282,0), ink, 0);
	if (focused) gfx_vline(s, end+1, box.y0+5, box.y1-5, C_BLACK);
}

static void wifi_draw(Surface *s)
{
	char text[96];
	snprintf(text, sizeof text, "BlueSCSI ID %d", wifi.target);
	int title_y = compact ? 18 : 24;
	gfx_text(s, 18, title_y, text, C_BLACK, 1);
	gfx_set_clip(s, rect_make(148, 4, 250, 27));
	gfx_text(s, 149, title_y, wifi.current.ssid[0] ? wifi.current.ssid : "Not connected", C_BLACK, 0);
	gfx_set_clip(s, rect_make(0, 0, W, height));
	wifi_field(s,0);
	wifi_field(s,1);
	const char *msg = !admin   ? "Administrator access required."
			  : notice ? notice
				   : wifi_message(wifi.state);
	if (admin && !notice && wifi.state == WIFI_IDLE && wifi.current.ssid[0]) {
		const char *ip = info.ip[0] == 'U' ? "No IPv4 address" : info.ip;
		snprintf(text, sizeof text, "%s    Channel %d   %d dBm", ip, wifi.current.channel, wifi.current.rssi);
		msg = text;
	}
	int status_y = compact ? 141 : 219;
	if (wifi.save_failed) msg = "Cannot update saved password.";
	if (wifi.saved[0] && gfx_text_width(msg, 0) < 210) {
		snprintf(text + 64, 32, "Saved: %.22s", wifi.saved);
		gfx_set_clip(s, rect_make(235, status_y-17, 163, 22));
		gfx_text(s, 235, status_y, text + 64, C_GRAY5, 0);
		gfx_set_clip(s, rect_make(0, 0, W, height));
	}
	gfx_text(s, 18, status_y, msg, C_BLUE, 0);
}

/* Retain a particular row when multiple access points share an SSID. */
static void match_ssid(void)
{
	if (selected_ap >= 0 && selected_ap < wifi.count && !strcmp(wifi.list[selected_ap].ssid, credentials.ssid))
		return;
	selected_ap = -1;
	for (int i = 0; credentials.ssid[0] && i < wifi.count; i++)
		if (!strcmp(wifi.list[i].ssid, credentials.ssid)) {
			selected_ap = i;
			break;
		}
}

static void wifi_action(int hit, const struct desk_event *e)
{
	if (hit == NET_TCP) {
		disconnect_panel();
		radio = 0;
		refresh_link();
		return;
	}
	if (!can_edit())
		return;
	notice = NULL;
	if (hit == NET_SCAN) {
		first_ap = 0;
		query(WIFI_SCAN);
	} else if (hit == NET_SAVE)
		credentials.remember = ui.value;
	else if ((hit == NET_RECALL || hit == NET_FORGET) && wifi.saved[0]) {
		clear_key();
		ui.focus = 0;
		query(hit == NET_RECALL ? WIFI_RECALL : WIFI_FORGET);
	} else if (hit == NET_LIST && ui.value >= 0 && ui.value < wifi.count) {
		selected_ap = ui.value;
		const struct wifi_ap *a = &wifi.list[selected_ap];
		strcpy(credentials.ssid, a->ssid);
		clear_key();
		/* Arrow keys browse. A click or Return goes straight to the next step. */
		if (e->kind == DESK_EV_MOUSE_UP || e->code == KEY_ENTER || e->code == KEY_KPENTER || e->code == KEY_SPACE)
			ui.focus = a->secured ? NET_KEY : NET_JOIN;
	} else if (hit == NET_JOIN && credentials.ssid[0]) {
		int secured = 0;
		for (int i = 0; i < wifi.count; i++)
			if (!strcmp(wifi.list[i].ssid, credentials.ssid))
				secured |= wifi.list[i].secured;
		if ((secured || credentials.key[0]) && strlen(credentials.key) < 8) {
			notice = "Enter a password of 8 to 63 characters.";
			ui.focus = NET_KEY;
			return;
		}
		ui.focus = 0;
		query(WIFI_JOIN);
	}
}

static int wifi_key(const struct desk_event *e)
{
	if (!can_edit() || (ui.focus != NET_SSID && ui.focus != NET_KEY))
		return 0;
	int ssid = ui.focus == NET_SSID;
	char *v = ssid ? credentials.ssid : credentials.key;
	size_t n = strlen(v), limit = ssid ? sizeof credentials.ssid - 1 : sizeof credentials.key - 1;
	if (e->ch == 8 && n)
		v[n - 1] = 0;
	else if (e->ch >= 32 && e->ch < 127) {
		if (n == limit) {
			notice = "Field is full.";
			return 1;
		}
		v[n] = e->ch;
		v[n + 1] = 0;
	} else
		return 0;
	notice = NULL;
	if (ssid) {
		clear_key();
		match_ssid();
	}
	return 1;
}

static void describe(struct adapter *card, const char *name, int fd)
{
	char path[96], target[256];
	struct ifreq r = {0};
	strcpy(card->name, name);
	strcpy(r.ifr_name, name);
	card->ethernet = !ioctl(fd, SIOCGIFHWADDR, &r) && r.ifr_hwaddr.sa_family == ARPHRD_ETHER;
	int blue = wifi_index(name) >= 0;
	snprintf(path, sizeof path, "/sys/class/net/%s/wireless", name);
	const char *kind = blue || !access(path, F_OK) ? "Wi-Fi" :
		card->ethernet ? "Ethernet" : "Network";
	snprintf(card->title, sizeof card->title, "%s (%s)", kind, name);
	snprintf(path, sizeof path, "/sys/class/net/%s/device/driver", name);
	ssize_t n = readlink(path, target, sizeof target - 1);
	if (n > 0) target[n] = 0;
	char *base = n > 0 ? strrchr(target, '/') : NULL;
	snprintf(card->driver, sizeof card->driver, "%.63s", blue ? "BlueSCSI DaynaPort" :
		 base ? base + 1 : kind);
}

static void select_tab(int i)
{
	disconnect_panel();
	memset(&wifi, 0, sizeof wifi);
	memset(&credentials, 0, sizeof credentials);
	tab = i;
	strcpy(iface, cards[i].name);
	radio = is_wifi();
	confirm = pressed_tab = first_ap = 0;
	selected_ap = -1;
	notice = NULL;
	next = 0;
	refresh_link();
	if (radio && !info.missing) query(WIFI_STATUS);
}

/* Enumerate only on open and explicit refresh. Never change the target
 * under an in-progress DHCP confirmation or Wi-Fi password entry. */
static int refresh_cards(void)
{
	struct if_nameindex *list = if_nameindex();
	int n = 0;
	while (list && list[n].if_index) n++;
	struct adapter *fresh = calloc(n + 2, sizeof *fresh);
	if (!fresh) {
		if (list) if_freenameindex(list);
		return 0;
	}
	int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	int used = 0, selected = 0;
	int details = is_wifi() && !radio;
	/* Keep the primary Ethernet and BlueSCSI controls together. */
	if (if_nametoindex("eth0")) describe(&fresh[used++], "eth0", fd);
	describe(&fresh[used++], WIFI_IF, fd);
	for (int i = 0; i < n; i++) {
		const char *name = list[i].if_name;
		if (!strcmp(name, "lo") || !strcmp(name, "eth0") || !strcmp(name, WIFI_IF)) continue;
		describe(&fresh[used++], name, fd);
	}
	if (list) if_freenameindex(list);
	if (fd >= 0) close(fd);
	for (int i = 0; i < used; i++)
		if (!strcmp(iface, fresh[i].name)) selected = i;
	free(cards);
	cards = fresh;
	count = used;
	select_tab(selected);
	if (details && is_wifi() && !info.missing) {
		disconnect_panel();
		radio = 0;
		refresh_link();
	}
	return 1;
}

enum { PREV_TAB = 1, NEXT_TAB, FIRST_TAB };
static int tab_hit(int x, int y)
{
	int first = tab / 2 * 2;
	if (first && rect_contains(prev_tab, x, y)) return PREV_TAB;
	if (first + 2 < count && rect_contains(next_tab, x, y)) return NEXT_TAB;
	for (int i = 0; i < 2 && first + i < count; i++)
		if (rect_contains(tabs[i], x, y)) return FIRST_TAB + first + i;
	return 0;
}

static void draw_tabs(Surface *s)
{
	gfx_fill(s, rect_make(0, 0, W, TABS), C_GRAY2);
	gfx_hline(s, 0, W - 1, TABS - 1, C_BLACK);
	int first = tab / 2 * 2;
	if (count > 2) {
		gfx_button(s, prev_tab, "<", !first ? BUTTON_DISABLED : pressed_tab == PREV_TAB ? BUTTON_DOWN : 0);
		gfx_button(s, next_tab, ">", first + 2 >= count ? BUTTON_DISABLED : pressed_tab == NEXT_TAB ? BUTTON_DOWN : 0);
	}
	for (int i = first; i < first + 2 && i < count; i++) {
		Rect r = tabs[i - first];
		int down = pressed_tab == FIRST_TAB + i;
		if (i != tab) r.y0 += 3;
		gfx_fill(s, r, down ? C_BLACK : i == tab ? C_WHITE : C_GRAY1);
		gfx_frame(s, r, C_BLACK);
		if (i == tab && !down)
			gfx_hline(s, r.x0 + 1, r.x1 - 2, TABS - 1, C_WHITE);
		const char *title = !strcmp(cards[i].name, WIFI_IF) && !cards[i].ethernet ?
			"Wi-Fi (unavailable)" : cards[i].title;
		int bold = i == tab && gfx_text_width(title, 1) <= 165;
		int x = (r.x0 + r.x1 - gfx_text_width(title, bold)) / 2;
		gfx_set_clip(s, rect_inset(r, 1));
		gfx_text(s, x, r.y0 + 18, title, down ? C_WHITE : C_BLACK, bold);
		gfx_set_clip(s, rect_make(0, 0, W, height));
	}
}

static void tcp_draw(Surface *s)
{
	gfx_disc(s, 25, 20, 6, info.up ? palette_nearest(0, 153, 51) : C_GRAY4);
	gfx_circle(s, 25, 20, 6, C_BLACK);
	char title[96];
	snprintf(title, sizeof title, "%s (%s)", cards[tab].driver, iface);
	gfx_set_clip(s, rect_make(38, 4, 246, 30));
	gfx_text(s, 39, 24, title, C_BLACK, 1);
	gfx_set_clip(s, rect_make(0, 0, W, height - TABS));
	const char *link = !info.present	  ? "Unavailable"
			   : !info.up	  ? "Link down"
			   : info.ip[0] == 'U' ? "No address"
					  : "Link active";
	gfx_text(s, W - 19 - gfx_text_width(link, 1), 24, link, C_BLACK, 1);
	gfx_frame(s, rect_make(17, 42, W - 34, compact ? 100 : 121), C_BLACK);
	gfx_fill(s, rect_make(27, 36, 109, 14), C_WHITE);
	gfx_text(s, 32, 47, "IPv4 settings", C_BLACK, 1);
	const char *names[] = {"IP address", "Subnet mask", "Router", "DNS (system)", "Hardware address"};
	const char *values[] = {info.ip, info.mask, info.router, info.dns, info.mac};
	int step = compact ? 16 : 20;
	for (int k = 0; k < 5; k++) {
		gfx_text(s, 35, 67 + step * k, names[k], C_BLACK, 0);
		gfx_text(s, 191, 67 + step * k, values[k], C_BLACK, 1);
	}
	snprintf(title, sizeof title, "Request a new DHCP lease on %s?", iface);
	if (compact) {
		gfx_text(s, 18, 191, confirm ? title : !admin ? "Administrator access required to renew." :
		         !strcmp(lease_name, iface) ? status : "", C_BLACK, 0);
		if (confirm) gfx_text(s, 18, 205, "This may replace the address, router and DNS.", C_BLACK, 0);
		return;
	}
	gfx_text(s, 18, 181, confirm ? title : "Linux supplies the Mac's external connection.", C_BLACK, 1);
	gfx_text(s, 18, 199,
		 confirm ? "This may replace the address, router and DNS."
			 : "Mac OS keeps its own private network settings.",
		 C_BLACK, 0);
	gfx_text(s, 18, 219, !admin ? "Administrator access required to renew." : !strcmp(lease_name, iface) ? status : "", C_BLUE, 0);
}

static void draw(void)
{
	if (!window)
		return;
	Surface s;
	surface_init(&s, window->buf, W, height, W);
	draw_tabs(&s);
	surface_init(&s, window->buf + TABS * W, W, height - TABS, W);
	gfx_fill(&s, s.clip, C_WHITE);
	if (info.missing) {
		gfx_text(&s, 18, 27, "No BlueSCSI Wi-Fi adapter detected.", C_BLACK, 1);
		gfx_text(&s, 18, 56, "Check the network target in System Profiler.", C_BLACK, 0);
		gfx_text(&s, 18, 76, "Each SCSI device needs a unique ID.", C_BLACK, 0);
	} else if (radio)
		wifi_draw(&s);
	else
		tcp_draw(&s);
	UiControl c[MAX_CONTROLS];
	int n = controls(c);
	ui_draw(&s, &ui, c, n);
	if (radio && !info.missing && !wifi.count) {
		const char *hint = !wifi.current.ssid[0] ? "Scan for networks or enter an SSID below."
			: wifi.from_firmware ? "Using BlueSCSI firmware settings." : "Adapter reports this network.";
		gfx_text(&s, 28, 58, hint, C_GRAY5, 0);
	}
	wm_damage(window, rect_make(0, 0, W, height));
}
void tcp_open(int allowed)
{
	admin = allowed;
	if (window) {
		wm_select(window);
		if (!admin) {
			clear_key();
			ui = (UiState){0};
			confirm = 0;
		}
		refresh_link();
		draw();
		return;
	}
	iface[0] = 0;
	layout();
	uint8_t *buf = calloc(W, height);
	if (!buf)
		return;
	window = wm_create(W, height, (wm_screen->w - W) / 2, MENUBAR_H + TITLE_H + (compact ? 0 : 28), "Network", 0, buf, W,
			   NULL, WK_TCPIP);
	if (!window) {
		free(buf);
		return;
	}
	if (!refresh_cards()) {
		wm_destroy(window);
		free(buf);
		window = NULL;
	}
	draw();
}
static void renew(void)
{
	strcpy(lease_name, iface);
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
		free(cards);
		cards = NULL;
		window = NULL;
		return;
	}
	if (e->kind == DESK_EV_DEACTIVATE) {
		clear_key();
		ui = (UiState){0};
		confirm = pressed_tab = 0;
		draw();
		return;
	}
	if (e->kind == DESK_EV_KEY) {
		if (!e->value) return;
		if (e->mods == DESK_MOD_CTRL && (e->code == KEY_PAGEUP || e->code == KEY_PAGEDOWN)) {
			int i = tab + (e->code == KEY_PAGEUP ? -1 : 1);
			if (i >= 0 && i < count) {
				select_tab(i);
				draw();
			}
			return;
		}
		if (e->mods & (DESK_MOD_CTRL | DESK_MOD_ALT | DESK_MOD_META))
			return;
		if (e->code == KEY_ESC) {
			clear_key();
			ui = (UiState){0};
			confirm = pressed_tab = 0;
			draw();
			return;
		}
	}
	if (e->kind == DESK_EV_MOUSE_DOWN && !e->code && e->y < TABS) {
		pressed_tab = tab_hit(e->x, e->y);
		if (pressed_tab) draw();
		return;
	}
	if (e->kind == DESK_EV_MOUSE_UP && !e->code && pressed_tab) {
		int hit = tab_hit(e->x, e->y);
		if (hit == pressed_tab && e->value != DESK_CANCEL) {
			int first = tab / 2 * 2;
			select_tab(hit == PREV_TAB ? first - 2 : hit == NEXT_TAB ? first + 2 : hit - FIRST_TAB);
		}
		pressed_tab = 0;
		draw();
		return;
	}

	UiControl c[MAX_CONTROLS];
	int n = controls(c);
	struct desk_event body = *e;
	body.y -= TABS;
	int hit = ui_event(&ui, c, n, rect_make(0, 0, W, height - TABS), &body);
	if (!hit) {
		if (!radio || e->kind != DESK_EV_KEY) return;
		int had_name = !!credentials.ssid[0], row = selected_ap;
		int clear = credentials.key[0] || credentials.remember;
		const char *old_notice = notice;
		if (!wifi_key(e)) return;
		int password = ui.focus == NET_KEY;
		/* Editing the name can invalidate a selected network, its
		 * password, the Save checkbox and the default Join button. */
		if (old_notice != notice || (!password && (clear || row != selected_ap ||
		    had_name != !!credentials.ssid[0]))) {
			draw();
		} else {
			Surface field;
			surface_init(&field, window->buf + TABS*W, W, height-TABS, W);
			field.clip = password ? password_box : ssid_box;
			gfx_fill(&field, field.clip, C_WHITE);
			wifi_field(&field, password);
			wm_damage(window, rect_offset(field.clip, 0, TABS));
		}
		return;
	}
	if (hit == NET_REFRESH)
		refresh_cards();
	else if (hit == NET_WIFI) {
		radio = 1;
		first_ap = 0;
		ui = (UiState){.focus = can_edit() ? NET_SSID : 0};
		notice = NULL;
		query(WIFI_STATUS);
	} else if (hit == NET_CANCEL) {
		confirm = 0;
		ui.focus = 0;
	} else if (hit == NET_RENEW && admin && !client && cards[tab].ethernet && if_nametoindex(iface)) {
		ui.focus = 0;
		if (confirm) renew();
		confirm = !confirm;
	} else if (radio && hit > 0)
		wifi_action(hit, e);
	draw();
}
void tcp_reaped(pid_t pid, int result)
{
	if (!client || client != pid)
		return;
	client = 0;
	status =
	    WIFEXITED(result) && !WEXITSTATUS(result) ? "DHCP lease obtained." : "No DHCP lease obtained.";
	if (window) refresh_link();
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
		int changed = refresh_link();
		if (radio && !info.missing) {
			int previous = wifi.state;
			if (pending < 0)
				query(WIFI_STATUS);
			if (pending >= 0) {
				struct wifi_state result;
				int n = recv(pending, &result, sizeof result, MSG_DONTWAIT | MSG_TRUNC);
				if (n < 0 && (errno == EAGAIN || errno == EINTR)) {
					if (changed) draw();
					next = now + 100;
					return;
				}
				close(pending);
				pending = -1;
				if (n == sizeof result && result.count <= 10) {
					if (memcmp(&wifi, &result, sizeof wifi)) {
						wifi = result;
						if (first_ap >= wifi.count) first_ap = 0;
						match_ssid();
						changed = 1;
					}
				} else
					wifi.state = WIFI_OFFLINE;
			}
			if (wifi.state != previous) changed = 1;
		}
		if (changed) draw();
		next = now + (radio && working() ? 500 : 3000);
	}
}
