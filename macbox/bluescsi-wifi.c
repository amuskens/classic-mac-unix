/* BlueSCSI v2 DaynaPort userspace driver. See firmware/network.{c,h}.
 * All SCSI transactions run here, never on the desktop input thread. */
#define _GNU_SOURCE
#include "bluescsi_wifi.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/if_tun.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <poll.h>
#include <scsi/sg.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <time.h>

static int device, tap, net;
static struct wifi_state state;
static char wanted[33];
static int64_t deadline;
static int auto_dhcp;
static int64_t dhcp_after;
static int link_up;
static int lease_pending;
static pid_t dhcp;
static volatile sig_atomic_t stop;
static void quit(int sig) { stop = 1; }
static int64_t now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}
static unsigned be16(const uint8_t *p) { return p[0] * 256u + p[1]; }
static int command(int op, int sub, int control, void *data, unsigned size)
{
	unsigned char cdb[6] = {op, sub, 0, size >> 8, size, control}, sense[64];
	int out = op == 0x0a || (op == 0x1c && sub == 5);
	sg_io_hdr_t io = {.interface_id = 'S',
			  .cmd_len = 6,
			  .cmdp = cdb,
			  .sbp = sense,
			  .mx_sb_len = sizeof sense,
			  .dxfer_direction = !size ? SG_DXFER_NONE
					     : out ? SG_DXFER_TO_DEV
						   : SG_DXFER_FROM_DEV,
			  .dxfer_len = size,
			  .dxferp = data,
			  .timeout = 4000};
	if (ioctl(device, SG_IO, &io) < 0 || (io.info & SG_INFO_OK_MASK) != SG_INFO_OK || io.resid < 0 ||
	    (unsigned)io.resid > size)
		return -1;
	return size - io.resid;
}
/* Firmware prefixes INFO and RESULTS with a big-endian byte count.
 * Copy fields individually, independent of host alignment and byte order. */
static int entries(struct wifi_ap *ap, unsigned max, const uint8_t *p, int n)
{
	if (n < 2 || be16(p) > n - 2 || be16(p) % 74 || be16(p) / 74 > max)
		return -1;
	int count = be16(p) / 74;
	p += 2;
	for (int i = 0; i < count; i++, p += 74) {
		size_t len = strnlen((const char *)p, 64);
		if (len > 32)
			return -1;
		memset(&ap[i], 0, sizeof ap[i]);
		memcpy(ap[i].ssid, p, len);
		memcpy(ap[i].bssid, p + 64, 6);
		ap[i].rssi = (int8_t)p[70];
		ap[i].channel = p[71];
		ap[i].secured = p[72] & 1;
	}
	return count;
}
static int info(struct wifi_ap *ap)
{
	uint8_t data[76] = {0};
	return entries(ap, 1, data, command(0x1c, 4, 0, data, sizeof data)) == 1;
}
static int associated(const struct wifi_ap *ap)
{
	return ap->ssid[0] && memcmp(ap->bssid, "\0\0\0\0\0\0", 6) && !(ap->bssid[0] & 1);
}
static int probe(uint8_t *mac)
{
	int selected = -1, index = -1;
	/* Check the kernel's device type before opening any generic device.
	 * In particular never issue DaynaPort READ/WRITE to a disk or CD. */
	for (int i = 0; i < 256; i++) {
		char path[80];
		snprintf(path, sizeof path, "/sys/class/scsi_generic/sg%d/device/type", i);
		FILE *f = fopen(path, "r");
		if (!f)
			continue;
		int type = fgetc(f), end = fgetc(f);
		fclose(f);
		if (type != '3' || end != '\n')
			continue;
		snprintf(path, sizeof path, "/dev/sg%d", i);
		device = open(path, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
		if (device < 0)
			continue;
		struct wifi_ap ap = {0};
		uint8_t id[36] = {0}, stats[18] = {0};
		if (command(0x12, 0, 0, id, sizeof id) == 36 && id[0] == 3 &&
		    !memcmp(id + 8, "Dayna   SCSI/Link       ", 24) && info(&ap) &&
		    command(9, 0, 0, stats, sizeof stats) == 18 && !(stats[0] & 1) &&
		    memcmp(stats, "\0\0\0\0\0\0", 6)) {
			fprintf(stderr, "BlueSCSI: DaynaPort on %s (%s)\n", path,
			        associated(&ap) ? "connected" : "no association");
			/* Two boards can be on the bus. Prefer a firmware connection
			 * without sending a join or enabling an unused interface. */
			if (selected < 0 || associated(&ap)) {
				if (selected >= 0) close(selected);
				selected = device;
				index = i;
				memcpy(mac, stats, 6);
				if (associated(&ap)) break;
				continue;
			}
		}
		close(device);
	}
	device = selected;
	if (selected >= 0) fprintf(stderr, "BlueSCSI: using /dev/sg%d\n", index);
	return selected >= 0;
}
static int setup_tap(uint8_t *mac)
{
	struct ifreq r = {.ifr_name = WIFI_IF, .ifr_flags = IFF_TAP | IFF_NO_PI | IFF_TUN_EXCL};
	tap = open("/dev/net/tun", O_RDWR | O_NONBLOCK | O_CLOEXEC);
	net = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (tap < 0 || net < 0 || ioctl(tap, TUNSETIFF, &r))
		return -1;
	r.ifr_hwaddr.sa_family = ARPHRD_ETHER;
	memcpy(r.ifr_hwaddr.sa_data, mac, 6);
	if (ioctl(net, SIOCSIFHWADDR, &r) || ioctl(net, SIOCGIFFLAGS, &r))
		return -1;
	r.ifr_flags |= IFF_UP;
	return ioctl(net, SIOCSIFFLAGS, &r);
}
static int receive_frames(const uint8_t *p, int n)
{
	/* 6-byte DaynaPort header per packet, length includes Ethernet FCS. */
	for (;;) {
		if (n < 6)
			return -1;
		unsigned size = be16(p);
		int more = p[5] & 16;
		p += 6;
		n -= 6;
		if (!size && !more)
			return 0;
		if (size < 18 || size > 1520 || size > (unsigned)n)
			return -1;
		if (write(tap, p, size - 4) < 0 && errno != EAGAIN && errno != EIO)
			return -1;
		if (!more)
			return 0;
		p += size;
		n -= size;
	}
}
static unsigned scan_errors;

static void scan_error(int reason, int detail)
{
	fprintf(stderr, "BlueSCSI: %s (reply %d)\n", wifi_message(reason), detail);
	state.state = reason;
}

static void start_scan(void)
{
	uint8_t result = 0;
	state.count = 0;
	scan_errors = 0;
	int n = command(0x1c, 1, 0, &result, 1);
	if (n != 1 || result != 1) {
		/* Firmware returns -1 for an active scan. A lost start reply
		 * can also leave a scan running. Only adopt a confirmed scan. */
		uint8_t done = 1;
		if (command(0x1c, 2, 0, &done, 1) != 1 || done != 0) {
			scan_error(n == 1 ? WIFI_SCAN_REJECTED : WIFI_SCAN_START, n == 1 ? (int8_t)result : n);
			return;
		}
	}
	state.state = WIFI_SCANNING;
	deadline = now() + 30000;
}

static void poll_scan(void)
{
	uint8_t done = 0;
	if (now() >= deadline) {
		scan_error(WIFI_SCAN_TIMEOUT, 0);
		return;
	}
	int n = command(0x1c, 2, 0, &done, 1);
	if (n != 1 || done > 1) {
		if (++scan_errors >= 3)
			scan_error(WIFI_SCAN_POLL, n == 1 ? done : n);
		return;
	}
	if (!done) {
		scan_errors = 0;
		return;
	}
	uint8_t data[742] = {0};
	n = command(0x1c, 3, 0, data, sizeof data);
	int count = entries(state.list, 10, data, n);
	if (count < 0) {
		if (++scan_errors >= 3)
			scan_error(n < 2 ? WIFI_SCAN_READ : WIFI_SCAN_INVALID, n);
		return;
	}
	state.count = count;
	state.state = WIFI_IDLE;
}
static int join(const struct wifi_request *req)
{
	uint8_t body[130] = {0};
	size_t len = strnlen(req->key, sizeof req->key);
	if (!req->ssid[0] || req->ssid[32] || len > 63 || (len && len < 8))
		return -1;
	memcpy(body, req->ssid, strlen(req->ssid));
	memcpy(body + 64, req->key, len);
	int n = command(0x1c, 5, 0, body, sizeof body);
	explicit_bzero(body, sizeof body);
	return n == 130 ? 0 : -1;
}
static int busy(void) { return state.state == WIFI_SCANNING || state.state == WIFI_JOINING; }
static void request(int server)
{
	int fd = accept4(server, NULL, NULL, SOCK_CLOEXEC);
	if (fd < 0)
		return;
	struct wifi_request req = {0};
	struct pollfd p = {fd, POLLIN, 0};
	if (poll(&p, 1, 100) > 0 && recv(fd, &req, sizeof req, MSG_TRUNC) == sizeof req) {
		if (req.op != WIFI_STATUS && busy())
			goto done;
		if (req.op == WIFI_SCAN) {
			start_scan();
		} else if (req.op == WIFI_JOIN) {
			state.state = join(&req) == 0 ? WIFI_JOINING : WIFI_JOIN_FAILED;
			if (state.state == WIFI_JOINING)
				strcpy(wanted, req.ssid);
			deadline = now() + 30000;
		}
		send(fd, &state, sizeof state, MSG_NOSIGNAL);
	}
done:
	explicit_bzero(&req, sizeof req);
	close(fd);
}
static void lease(void)
{
	if (!lease_pending || now() < dhcp_after || dhcp > 0)
		return;
	lease_pending = 0;
	struct ifreq eth = {.ifr_name = "eth0"};
	if (!auto_dhcp || !ioctl(net, SIOCGIFADDR, &eth)) {
		fprintf(stderr, "BlueSCSI: DHCP skipped (%s)\n", auto_dhcp ? "eth0 has IPv4" : "disabled");
		return;
	}
	fprintf(stderr, "BlueSCSI: requesting DHCP on " WIFI_IF "\n");
	dhcp = fork();
	if (!dhcp) {
		execl("/sbin/udhcpc", "udhcpc", "-f", "-i", WIFI_IF, "-n", "-q", "-t", "5", "-s",
		      "/etc/udhcpc.script", (char *)NULL);
		_exit(127);
	}
}
static void carrier(int connected)
{
	if (connected == link_up)
		return;
	ioctl(tap, TUNSETCARRIER, &connected);
	link_up = connected;
	if (!connected)
		lease_pending = 0;
}
static void update(void)
{
	if (state.state == WIFI_SCANNING) {
		poll_scan();
		return;
	}
	struct wifi_ap cur = {0};
	if (!info(&cur)) {
		state.state = WIFI_OFFLINE;
		carrier(0);
		memset(&state.current, 0, sizeof state.current);
		return;
	}
	if (state.state == WIFI_OFFLINE)
		state.state = WIFI_IDLE;
	int changed =
	    associated(&cur) && (!associated(&state.current) || strcmp(cur.ssid, state.current.ssid));
	if (!associated(&cur))
		memset(&cur, 0, sizeof cur);
	carrier(associated(&cur));
	state.current = cur;
	if (state.state == WIFI_JOINING) {
		if (associated(&cur) && !strcmp(cur.ssid, wanted)) {
			state.state = WIFI_IDLE;
			changed = 1;
		} else if (now() >= deadline)
			state.state = WIFI_JOIN_FAILED;
	}
	if (changed) {
		fprintf(stderr, "BlueSCSI: adapter associated\n");
		lease_pending = 1;
	}
}
static int run(void)
{
	uint8_t mac[6];
	int lock = open("/run/bluescsi-wifi.lock", O_CREAT | O_RDWR | O_CLOEXEC, 0600);
	if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB))
		return 1;
	if (!probe(mac))
		return 0;
	if (setup_tap(mac) < 0) {
		perror("BlueSCSI TAP");
		return 1;
	}
	int server = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	struct sockaddr_un addr = {.sun_family = AF_UNIX, .sun_path = WIFI_SOCKET};
	unlink(WIFI_SOCKET);
	mode_t mask = umask(077);
	if (server < 0 || bind(server, (void *)&addr, sizeof addr) || listen(server, 4) ||
	    command(0x0e, 0, 0x80, NULL, 0) != 0) {
		perror("BlueSCSI Wi-Fi setup");
		return 1;
	}
	umask(mask);
	link_up = 1; /* TAP starts with carrier on. */
	signal(SIGTERM, quit);
	signal(SIGINT, quit);
	fprintf(stderr, "BlueSCSI Wi-Fi: " WIFI_IF " ready\n");
	memset(&state.current, 0, sizeof state.current);
	// Give rcS's parallel eth0 DHCP attempt first choice of the default route.
	dhcp_after = now() + (if_nametoindex("eth0") ? 12000 : 0);
	int64_t refresh = 0, rx = 0;
	int failures = 0, idle_ms = 20;
	while (!stop) {
		if (dhcp > 0 && waitpid(dhcp, NULL, WNOHANG) == dhcp)
			dhcp = 0;
		if (now() >= refresh) {
			update();
			refresh = now() + (busy() ? 400 : 3000);
		}
		/* Linux activates the transmit queue asynchronously after carrier
		 * comes up. Wait for linkwatch before injecting packets or DHCP. */
		struct ifreq flags = {.ifr_name = WIFI_IF};
		if (!link_up || ioctl(net, SIOCGIFFLAGS, &flags) || !(flags.ifr_flags & IFF_RUNNING))
			rx = now() + (link_up ? 20 : 200);
		if (now() >= rx) {
			lease();
			/* Firmware stops after crossing 3048 frame bytes. Allow
			 * another maximum frame plus all possible packet headers. */
			uint8_t data[6144] = {0};
			int n = command(8, 0, 0, data, sizeof data);
			if (receive_frames(data, n) < 0) {
				if (++failures >= 5) {
					fprintf(stderr, "BlueSCSI: five failed frame reads, stopping\n");
					break;
				}
				rx = now() + 500;
			} else {
				failures = 0;
				/* Yield the shared SCSI bus to disk and CD after an idle
				 * period. Resume fast polling on either RX or TX. */
				if (be16(data)) idle_ms = 20;
				else if (idle_ms < 100) idle_ms += 10;
				rx = now() + (be16(data) ? 1 : idle_ms);
			}
		}
		struct pollfd p[2] = {{server, POLLIN, 0}, {tap, POLLIN, 0}};
		int delay = rx - now();
		if (poll(p, 2, delay > 0 ? delay : 0) < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (p[0].revents & POLLIN) {
			request(server);
			if (busy() && refresh > now() + 400)
				refresh = now() + 400;
		}
		if (p[1].revents & POLLIN) {
			uint8_t frame[1520] = {0};
			ssize_t n = read(tap, frame, sizeof frame);
			if (n >= 14) {
				command(10, 0, 0, frame, n < 60 ? 60 : n);
				idle_ms = 20;
				if (rx > now() + 10) rx = now() + 10;
			}
		}
	}
	unlink(WIFI_SOCKET);
	command(0x0e, 0, 0, NULL, 0);
	return stop ? 0 : 1;
}

static void show(const struct wifi_ap *ap)
{
	printf("%4d dBm  ch %-3d %-7s  ", ap->rssi, ap->channel, ap->secured ? "secured" : "open");
	for (const unsigned char *p = (const unsigned char *)ap->ssid; *p; p++)
		if (*p >= 32 && *p < 127)
			putchar(*p);
		else
			printf("\\x%02x", *p);
	putchar('\n');
}
static int client(struct wifi_request *req)
{
	int op = req->op;
	int64_t until = now() + 40000;
	do {
		int fd = wifi_request_send(req);
		explicit_bzero(req, sizeof *req);
		if (fd < 0) {
			fprintf(stderr, "BlueSCSI Wi-Fi unavailable. Check the adapter and root access.\n");
			return 1;
		}
		struct pollfd p = {fd, POLLIN, 0};
		int ok = poll(&p, 1, 6000) > 0 && recv(fd, &state, sizeof state, MSG_TRUNC) == sizeof state;
		close(fd);
		if (!ok) {
			fprintf(stderr, "Driver busy or no reply.\n");
			return 1;
		}
		if (op == WIFI_STATUS || !busy())
			break;
		usleep(500000);
	} while (now() < until);
	if (op == WIFI_STATUS) {
		if (associated(&state.current))
			show(&state.current);
		else
			puts("Not associated");
		printf("%s: %s\n", WIFI_IF, wifi_message(state.state));
		return state.state == WIFI_OFFLINE;
	}
	if (state.state != WIFI_IDLE) {
		fprintf(stderr, "%s\n", wifi_message(state.state));
		return 1;
	}
	if (op == WIFI_SCAN) {
		for (int i = 0; i < state.count; i++)
			show(&state.list[i]);
		if (!state.count)
			puts("No networks found");
	} else
		show(&state.current);
	return 0;
}
int main(int argc, char **argv)
{
	struct wifi_request req = {0};
	if (argc == 2 && !strcmp(argv[1], "status"))
		return client(&req);
	if (argc == 2 && !strcmp(argv[1], "scan")) {
		req.op = WIFI_SCAN;
		return client(&req);
	}
	if (argc == 3 && !strcmp(argv[1], "join") && argv[2][0] && strlen(argv[2]) <= 32) {
		req.op = WIFI_JOIN;
		strcpy(req.ssid, argv[2]);
		char *pw = getpass("Wi-Fi password (empty for open): ");
		if (!pw)
			return 1;
		size_t len = strlen(pw);
		if (len && (len < 8 || len > 63)) {
			explicit_bzero(pw, len);
			fprintf(stderr, "Use 8-63 bytes, or leave empty for an open network.\n");
			return 1;
		}
		memcpy(req.key, pw, len);
		explicit_bzero(pw, len);
		return client(&req);
	}
	if ((argc == 2 || (argc == 3 && !strcmp(argv[2], "--no-dhcp"))) && !strcmp(argv[1], "run")) {
		auto_dhcp = argc == 2;
		return run();
	}
	fprintf(stderr, "usage: bluescsi-wifi status | scan | join SSID | run [--no-dhcp]\n");
	return 2;
}
