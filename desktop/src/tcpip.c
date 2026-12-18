/* Native Ethernet panel. Only input delivered to the server's own
 * confirmation button can start the fixed, one-shot DHCP client. */
#define _GNU_SOURCE
#include "tcpip.h"
#include <arpa/inet.h>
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

static void address(int sock, unsigned long op, char *out)
{
	struct ifreq r = {.ifr_name = "eth0"};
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
	while (fgets(line, sizeof line, f)) {
		if (sscanf(line, "eth0 %x %x %x", &dest, &gw, &flags) == 3 && !dest && (flags & 3) == 3) {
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
static void draw(void)
{
	if (!window)
		return;
	Surface s;
	surface_init(&s, window->buf, W, H, W);
	char ip[16] = "Unassigned", mask[16] = "--", router[16] = "--", dns[16] = "--", mac[24] = "--";
	struct ifreq req = {.ifr_name = "eth0"};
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
	gfx_text(&s, 39, 24, "Ethernet  (eth0)", C_BLACK, 1);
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
		 confirm ? "Request a new DHCP lease on eth0?"
			 : "Linux supplies the Mac's external connection.",
		 C_BLACK, 1);
	gfx_text(&s, 18, 199,
		 confirm ? "This may replace the address, router and DNS."
			 : "Mac OS keeps its own private network settings.",
		 C_BLACK, 0);
	gfx_text(&s, 18, 219, !admin ? "Administrator access required to renew." : status, C_BLUE, 0);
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
		execle("/sbin/udhcpc", "udhcpc", "-f", "-i", "eth0", "-q", "-n", "-t", "3", "-s",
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
		window = NULL;
		return;
	}
	if (e->kind == DESK_EV_DEACTIVATE) {
		confirm = pressed = 0;
		draw();
		return;
	}
	if (e->kind != DESK_EV_MOUSE_DOWN && e->kind != DESK_EV_MOUSE_UP)
		return;
	int hit = rect_contains(left, e->x, e->y)			 ? 1
		  : rect_contains(right, e->x, e->y) && admin && !client ? 2
									 : 0;
	if (e->kind == DESK_EV_MOUSE_DOWN) {
		pressed = hit;
	} else {
		if (pressed == hit && hit) {
			if (hit == 1)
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
		draw();
		next = now + 3000;
	}
}
