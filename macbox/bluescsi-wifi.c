/* BlueSCSI v2 DaynaPort userspace driver. See firmware/network.{c,h}.
 * All SCSI transactions run here, never on the desktop input thread. */
#define _GNU_SOURCE
#include "bluescsi_wifi.h"
#include "bluescsi_poll.h"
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
/* April 2026 firmware returns six zero bytes for the BSSID even after
 * joining. Treat its SSID as a candidate link and let DHCP confirm IP.
 * Never report the security of INFO as known on that firmware. */
static int associated(const struct wifi_ap *ap)
{
	return ap->ssid[0] && !(ap->bssid[0] & 1);
}

struct adapter {
	int fd, sg, connected;
	struct sg_scsi_id id;
	uint8_t mac[6];
};
static char iface[IFNAMSIZ] = WIFI_IF, profile[128];
static int slot;
static int probe(struct adapter *all)
{
	int count = 0;
	for (int i = 0; i < 256 && count < WIFI_MAX; i++) {
		char path[80];
		snprintf(path, sizeof path, "/sys/class/scsi_generic/sg%d/device/type", i);
		FILE *f = fopen(path, "r");
		if (!f) continue;
		int type = fgetc(f), end = fgetc(f);
		fclose(f);
		if (type != '3' || end != '\n') continue;
		snprintf(path, sizeof path, "/dev/sg%d", i);
		device = open(path, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
		if (device < 0) continue;
		struct wifi_ap ap = {0};
		struct sg_scsi_id id = {0};
		uint8_t inquiry[36] = {0}, stats[18] = {0};
		if (ioctl(device, SG_GET_SCSI_ID, &id) || id.scsi_type != 3 ||
		    command(0x12, 0, 0, inquiry, sizeof inquiry) != 36 || inquiry[0] != 3 ||
		    memcmp(inquiry+8, "Dayna   SCSI/Link       ", 24) || !info(&ap) ||
		    command(9, 0, 0, stats, sizeof stats) != 18 || (stats[0]&1) ||
		    !memcmp(stats, "\0\0\0\0\0\0", 6)) {
			close(device);
			continue;
		}
		fprintf(stderr, "BlueSCSI: DaynaPort %d:%d:%d:%d on %s (%s)\n",
		        id.host_no, id.channel, id.scsi_id, id.lun, path,
		        associated(&ap) ? "SSID reported" : "no association");
		/* Multiple targets on one board share a radio and frame queue. */
		int k = 0;
		while (k < count && memcmp(all[k].mac, stats, 6)) k++;
		if (k < count) {
			fprintf(stderr, "BlueSCSI: skipping duplicate MAC for sg%d and sg%d\n", all[k].sg, i);
			close(device);
			continue;
		}
		all[count] = (struct adapter){device, i, associated(&ap), id, {0}};
		memcpy(all[count].mac, stats, 6);
		if (count && !all[0].connected && all[count].connected) {
			struct adapter tmp = all[0];
			all[0] = all[count];
			all[count] = tmp;
		}
		count++;
	}
	return count;
}
static int setup_tap(uint8_t *mac)
{
	struct ifreq r = {.ifr_flags = IFF_TAP | IFF_NO_PI | IFF_TUN_EXCL};
	strcpy(r.ifr_name, iface);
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
/* Returns 1 if a frame was addressed to this adapter alone, 0 if there
 * were none or only broadcast and multicast frames, -1 on a bad reply.
 * Counts the frames passed on and their bytes. */
static int receive_frames(const uint8_t *p, int n, int *frames, int *bytes)
{
	int unicast = 0;
	*frames = *bytes = 0;
	/* 6-byte DaynaPort header per packet, length includes Ethernet FCS. */
	for (;;) {
		if (n < 6)
			return -1;
		unsigned size = be16(p);
		int more = p[5] & 16;
		p += 6;
		n -= 6;
		if (!size && !more)
			return unicast;
		if (size < 18 || size > 1520 || size > (unsigned)n)
			return -1;
		if (!(p[0] & 1)) unicast = 1;
		++*frames;
		*bytes += size;
		if (write(tap, p, size - 4) < 0 && errno != EAGAIN && errno != EIO)
			return -1;
		if (!more)
			return unicast;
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
/* Only explicit panel opt-in creates a profile. Firmware credentials
 * never travel over this protocol. Keep at most one profile per target. */
static struct wifi_request pending_save;
static int load_profile(struct wifi_request *r)
{
	int fd = open(profile, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	if (fd < 0) return 0;
	struct stat st;
	int ok = !fstat(fd, &st) && S_ISREG(st.st_mode) && !st.st_uid &&
	         (st.st_mode & 0777) == 0600 && st.st_size == sizeof *r &&
	         read(fd, r, sizeof *r) == sizeof *r && r->ssid[0] &&
	         !r->ssid[32] && !r->key[63] && strlen(r->key) >= 8;
	close(fd);
	if (ok) strcpy(state.saved, r->ssid);
	return ok;
}
static void save_profile(void)
{
	char tmp[160];
	snprintf(tmp, sizeof tmp, "%s.XXXXXX", profile);
	state.save_failed = 1;
	if (mkdir("/etc/bluescsi-wifi", 0700) && errno != EEXIST) return;
	int fd = mkstemp(tmp);
	if (fd < 0) return;
	int ok = write(fd, &pending_save, sizeof pending_save) == sizeof pending_save && !fsync(fd);
	if (!close(fd) && ok && !rename(tmp, profile)) {
		strcpy(state.saved, pending_save.ssid);
		state.save_failed = 0;
	} else unlink(tmp);
}
static void begin_join(struct wifi_request *req)
{
	state.save_failed = 0;
	state.from_firmware = 0;
	state.state = join(req) == 0 ? WIFI_JOINING : WIFI_JOIN_FAILED;
	if (state.state == WIFI_JOINING) {
		strcpy(wanted, req->ssid);
		if (req->op == WIFI_JOIN && req->remember && req->key[0]) {
			strcpy(pending_save.ssid, req->ssid);
			strcpy(pending_save.key, req->key);
		}
		deadline = now() + 30000;
	}
}
static void recall(void)
{
	struct wifi_request req = {0};
	if (load_profile(&req)) begin_join(&req);
	else state.state = WIFI_JOIN_FAILED;
	explicit_bzero(&req, sizeof req);
}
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
			begin_join(&req);
		} else if (req.op == WIFI_RECALL) {
			recall();
		} else if (req.op == WIFI_FORGET) {
			state.save_failed = unlink(profile) && errno != ENOENT;
			if (!state.save_failed) memset(state.saved, 0, sizeof state.saved);
		}
		send(fd, &state, sizeof state, MSG_NOSIGNAL);
	}
done:
	explicit_bzero(&req, sizeof req);
	close(fd);
}
static int lease_lock, automatic_address;
static int64_t primary_had_address; /* when a spare last saw bswifi0 with one */
/* What bluescsi_poll.h decides DHCP and standby from. */
static void peers(struct wifi_peers *w)
{
	memset(w, 0, sizeof *w);
	w->primary = slot == 0;
	for (int i = -2; i < WIFI_MAX; i++) {
		struct ifreq r = {0};
		if (i == -2) strcpy(r.ifr_name, iface);
		else if (i < 0) strcpy(r.ifr_name, "eth0");
		else snprintf(r.ifr_name, IFNAMSIZ, "bswifi%d", i);
		if (i >= 0 && !strcmp(r.ifr_name, iface)) continue;
		int has = !ioctl(net, SIOCGIFADDR, &r);
		if (i == -2) w->own_addr = has;
		else w->other_addr |= has;
		if (i == 0 && has) primary_had_address = now();
	}
	if (!w->primary && if_nametoindex("bswifi0")) {
		w->primary_present = 1;
		int64_t wait = now() - primary_had_address;
		w->primary_wait = wait > WIFI_PRIMARY_GRACE ? WIFI_PRIMARY_GRACE : (int)wait;
	}
}
static void lease(void)
{
	if (!auto_dhcp || !lease_pending || now() < dhcp_after || dhcp > 0) return;
	dhcp_after = now() + 3000;
	if (flock(lease_lock, LOCK_EX | LOCK_NB)) return;
	/* The lease script writes the system default route and resolv.conf,
	 * so only one interface gets an address, bswifi0 first. */
	struct wifi_peers w;
	peers(&w);
	if (!wifi_may_lease(&w)) {
		flock(lease_lock, LOCK_UN);
		return;
	}
	fprintf(stderr, "BlueSCSI: requesting DHCP on %s\n", iface);
	dhcp = fork();
	if (!dhcp) {
		execl("/sbin/udhcpc", "udhcpc", "-f", "-i", iface, "-n", "-q", "-t", "5", "-s",
		      "/etc/udhcpc.script", (char *)NULL);
		_exit(127);
	}
	if (dhcp < 0) flock(lease_lock, LOCK_UN);
	else lease_pending = 0;
}
static void release_address(void)
{
	if (dhcp > 0) kill(dhcp, SIGTERM);
	if (automatic_address) {
		struct ifreq r = {0};
		strcpy(r.ifr_name, iface);
		r.ifr_addr.sa_family = AF_INET;
		ioctl(net, SIOCSIFADDR, &r);
		automatic_address = 0;
	}
}
static void carrier(int connected)
{
	if (connected == link_up)
		return;
	ioctl(tap, TUNSETCARRIER, &connected);
	link_up = connected;
	if (!connected) {
		lease_pending = 0;
		release_address();
	}
}
static void update(void)
{
	if (state.state == WIFI_SCANNING) {
		poll_scan();
		return;
	}
	struct wifi_ap cur = {0};
	if (!info(&cur)) {
		if (state.state == WIFI_JOINING && now() < deadline) return;
		explicit_bzero(&pending_save, sizeof pending_save);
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
	if (changed && associated(&state.current)) release_address();
	carrier(associated(&cur));
	state.current = cur;
	if (state.state == WIFI_JOINING) {
		if (associated(&cur) && !strcmp(cur.ssid, wanted)) {
			state.state = WIFI_IDLE;
			if (pending_save.key[0]) save_profile();
			changed = 1;
		} else if (now() >= deadline)
			state.state = WIFI_JOIN_FAILED;
		if (state.state != WIFI_JOINING) explicit_bzero(&pending_save, sizeof pending_save);
	}
	if (changed) {
		fprintf(stderr, "BlueSCSI: %s reports SSID%s\n", iface,
		        !memcmp(cur.bssid, (uint8_t[6]){0}, 6) ? " without BSSID" : "");
		lease_pending = 1;
	}
}
/* A spare without an address while another interface carries the
 * network. bswifi0 is never on standby. */
static int standby(void)
{
	struct wifi_peers w;
	peers(&w);
	return wifi_standby(&w, link_up);
}
static int setting(const char *name, int low, int high, int value)
{
	const char *s = getenv(name);
	char *end;
	long n = s ? strtol(s, &end, 10) : 0;
	return s && *s && !*end && n >= low && n <= high ? (int)n : value;
}
/* The quiet ramp's A/B switch, /etc/bluescsi-wifi-quiet-ramp: a percent
 * (0 for the linear climb, or 101 to 400) and optionally the word "any"
 * (the hint alone is enough, no busy Mac needed). Without the file the
 * worker's own setting holds. Returns 1 if the file changed since the
 * last call (made, removed or written again), 0 if not. */
#define QUIET_RAMP_FILE "/etc/bluescsi-wifi-quiet-ramp"
static int ramp_switch(int fallback_pct, int fallback_any, int *pct, int *any)
{
	static struct stat last;
	static int seen = -1;
	struct stat st;
	int there = stat(QUIET_RAMP_FILE, &st) == 0;
	if (there == seen && (!there || (st.st_ino == last.st_ino && st.st_size == last.st_size &&
	                                 st.st_mtim.tv_sec == last.st_mtim.tv_sec &&
	                                 st.st_mtim.tv_nsec == last.st_mtim.tv_nsec)))
		return 0;
	seen = there;
	last = st;
	*pct = fallback_pct;
	*any = fallback_any;
	char text[32] = "";
	int fd = there ? open(QUIET_RAMP_FILE, O_RDONLY | O_CLOEXEC) : -1;
	if (fd >= 0) {
		ssize_t n = read(fd, text, sizeof text - 1);
		close(fd);
		text[n > 0 ? n : 0] = 0;
		char *end;
		long v = strtol(text, &end, 10);
		if (end != text && (v == 0 || (v > 100 && v <= 400))) {
			*pct = (int)v;
			*any = strstr(end, "any") != NULL;
		}
	}
	if (*pct <= 100) *pct = 0;
	return 1;
}
static int serve(const struct adapter *a)
{
	device = a->fd;
	state.target = a->id.scsi_id;
	snprintf(iface, sizeof iface, "bswifi%d", slot);
	snprintf(profile, sizeof profile, "/etc/bluescsi-wifi/%d-%d-%d-%d",
	         a->id.host_no, a->id.channel, state.target, a->id.lun);
	fprintf(stderr, "BlueSCSI: %s using /dev/sg%d (SCSI ID %d)\n", iface, a->sg, state.target);
	state.from_firmware = 1;
	struct wifi_request saved = {0};
	load_profile(&saved);
	explicit_bzero(&saved, sizeof saved);
	int64_t recall_after = now() + 12000;
	primary_had_address = now(); /* a spare lets bswifi0 ask first */
	lease_lock = open("/run/bluescsi-lease.lock", O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (lease_lock < 0) return 1;
	uint8_t mac[6];
	memcpy(mac, a->mac, 6);
	if (setup_tap(mac) < 0) {
		perror("BlueSCSI TAP");
		return 1;
	}
	int server = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	struct sockaddr_un addr = {0};
	wifi_path(slot, &addr);
	unlink(addr.sun_path);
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
	fprintf(stderr, "BlueSCSI Wi-Fi: %s ready\n", iface);
	memset(&state.current, 0, sizeof state.current);
	// Give rcS's parallel eth0 DHCP attempt first choice of the default route.
	dhcp_after = now() + (if_nametoindex("eth0") ? 12000 : 0);
	int64_t refresh = 0, rx = 0;
	int failures = 0, waiting = 0;
	/* bluescsi_poll.h and docs/networking.md describe these. With
	 * BLUESCSI_WIFI_FAST_POLL=1 the adapter is polled as it was before. */
	struct wifi_poll pace = {
		.idle_ms = WIFI_POLL_FAST,
		.idle_max = setting("BLUESCSI_WIFI_IDLE_MS", 20, 2000, 250),
		.standby_ms = setting("BLUESCSI_WIFI_STANDBY_MS", 0, 10000, 1000),
		.old = setting("BLUESCSI_WIFI_FAST_POLL", 0, 1, 0),
	};
	if (pace.old) fprintf(stderr, "BlueSCSI: %s polling at the old rate\n", iface);
	/* desk's quiet hint (bluescsi_poll.h): looked at with the link, every
	 * 3 s. BLUESCSI_WIFI_QUIET_MS=0 ignores it. */
	const int base_idle = pace.idle_max, base_standby = pace.standby_ms;
	const int quiet_ms = setting("BLUESCSI_WIFI_QUIET_MS", 0, 5000, 1000);
	pace.quiet_standby = setting("BLUESCSI_WIFI_QUIET_STANDBY_MS", 1000, 60000, WIFI_QUIET_STANDBY);
	/* desk's input hint (/run/desk/input, desktop/src/input_hint.h):
	 * while someone types or moves the mouse, idle reads come at the
	 * quiet rate too. Looked at before each read, since a burst of input
	 * is shorter than the 3 s between status reads. Each read is a SCSI
	 * command that the CPU drives on an NCR 5380 Mac. */
	int quiet = 0, input = 0, eased = 0;
	/* The quiet ramp (bluescsi_poll.h, wifi_poll_ramp): while the hint
	 * is shown and desk's /run/desk/busy says its Mac computes, the idle
	 * interval grows by BLUESCSI_WIFI_QUIET_RAMP percent a read (101 to
	 * 400; 0, the default until the Quadra A/B is done, keeps the 10 and
	 * 25 ms steps; WIFI_QUIET_RAMP, 150, is the factor to try). With
	 * BLUESCSI_WIFI_QUIET_RAMP_ANY=1 the hint alone is enough. For an
	 * A/B without a restart, /etc/bluescsi-wifi-quiet-ramp overrides
	 * both (ramp_switch); it is looked at every 3 s. Each time it
	 * changes, the worker logs its read counts, so the A/B can see how
	 * many reads each run made and how many of them were ramped. */
	const int env_pct = setting("BLUESCSI_WIFI_QUIET_RAMP", 0, 400, WIFI_QUIET_RAMP_DEFAULT);
	const int env_any = setting("BLUESCSI_WIFI_QUIET_RAMP_ANY", 0, 1, 0);
	int ramp_pct = 0, ramp_any = 0, mac_busy = 0, busy_logged = 0;
	unsigned long reads = 0, quiet_reads = 0, ramp_reads = 0, busy_changes = 0;
	if (quiet_ms && !pace.old) ramp_switch(env_pct, env_any, &ramp_pct, &ramp_any);
	if (quiet_ms && !pace.old && !ramp_pct)
		fprintf(stderr, "BlueSCSI: %s quiet ramp off (linear climb)\n", iface);
	else if (quiet_ms && !pace.old)
		fprintf(stderr, "BlueSCSI: %s quiet ramp x%d.%02d%s\n", iface, ramp_pct / 100, ramp_pct % 100,
		        ramp_any ? " under the quiet hint" : " under the quiet hint while its Mac is busy");
	while (!stop) {
		int status;
		if (dhcp > 0 && waitpid(dhcp, &status, WNOHANG) == dhcp) {
			dhcp = 0;
			automatic_address = WIFEXITED(status) && !WEXITSTATUS(status);
			if (!link_up) release_address();
			else if (!automatic_address) {
				lease_pending = 1;
				dhcp_after = now() + 20000;
			}
			flock(lease_lock, LOCK_UN);
		}
		if (now() >= refresh) {
			update();
			if (state.from_firmware && state.saved[0] && !link_up &&
			    now() >= recall_after && state.state == WIFI_IDLE) recall();
			int q = quiet_ms && access("/run/desk/quiet", F_OK) == 0;
			if (quiet_ms && !pace.old && ramp_switch(env_pct, env_any, &ramp_pct, &ramp_any))
				fprintf(stderr, "BlueSCSI: %s quiet ramp x%d.%02d%s (" QUIET_RAMP_FILE "); "
				        "reads %lu, under the hint %lu, ramped %lu, busy changes %lu\n", iface,
				        ramp_pct / 100, ramp_pct % 100,
				        !ramp_pct ? " off" : ramp_any ? " any" : " while busy",
				        reads, quiet_reads, ramp_reads, busy_changes);
			if (q != quiet) {
				quiet = q;
				eased = quiet || input;
				wifi_poll_quiet(&pace, eased, quiet_ms, base_idle, base_standby);
				if (quiet && pace.idle_max != base_idle)
					fprintf(stderr, "BlueSCSI: %s a Mac is in front: idle reads every %d ms at most\n",
					        iface, pace.idle_max);
				else if (!pace.old && quiet_ms > base_idle && !quiet)
					fprintf(stderr, "BlueSCSI: %s idle reads every %d ms at most\n", iface, base_idle);
			}
			if (standby() != waiting) {
				waiting = !waiting;
				if (!pace.old && pace.standby_ms > pace.idle_max)
					fprintf(stderr, "BlueSCSI: %s %s\n", iface, waiting ?
					        "is a spare without an address while another interface has one: polling slowly" :
					        "polling at the normal rate");
			}
			refresh = now() + wifi_refresh_ms(&pace, busy(), quiet, waiting && dhcp <= 0);
		}
		/* Linux activates the transmit queue asynchronously after carrier
		 * comes up. Wait for linkwatch before injecting packets or DHCP. */
		struct ifreq flags = {0};
		strcpy(flags.ifr_name, iface);
		if (!link_up || ioctl(net, SIOCGIFFLAGS, &flags) || !(flags.ifr_flags & IFF_RUNNING))
			rx = now() + (link_up ? 20 : 200);
		if (now() >= rx && quiet_ms) {
			input = access("/run/desk/input", F_OK) == 0;
			if ((quiet || input) != eased) {
				eased = quiet || input;
				wifi_poll_quiet(&pace, eased, quiet_ms, base_idle, base_standby);
			}
			/* Looked at before each read, like the input hint: a
			 * Mac is busy 0.5 s after its last idle point. */
			int ramp_on = ramp_pct && quiet && pace.idle_max > base_idle;
			int b = ramp_on && !ramp_any && access("/run/desk/busy", F_OK) == 0;
			/* The first changes are logged; the counts above, logged
			 * with each change of the switch, are the record after. */
			if (b != mac_busy) {
				busy_changes++;
				if (busy_logged < 40 && ++busy_logged)
					fprintf(stderr, "BlueSCSI: %s quiet ramp %s (the Mac is %s)\n", iface,
					        b ? "on" : "paused", b ? "busy" : "idle or the ramp is off");
			}
			mac_busy = b;
			pace.ramp = ramp_on && (ramp_any || mac_busy) ? ramp_pct : 0;
		}
		if (now() >= rx) {
			lease();
			/* Firmware stops after crossing 3048 frame bytes. Allow
			 * another maximum frame plus all possible packet headers.
			 * Only the bytes the command returned are read, so only
			 * the first header needs clearing. */
			static uint8_t data[6144];
			int frames, bytes;
			memset(data, 0, 6);
			int n = command(8, 0, 0xc0, data, sizeof data);
			reads++;
			quiet_reads += quiet;
			ramp_reads += pace.ramp != 0;
			int ours = receive_frames(data, n, &frames, &bytes);
			if (ours < 0) {
				if (failures < 6 && ++failures == 5)
					fprintf(stderr, "BlueSCSI: %s repeated frame read errors, retrying\n", iface);
				rx = now() + (failures >= 5 ? 2000 : 500);
			} else {
				failures = 0;
				/* Yield the shared SCSI bus to disk and CD after an idle
				 * period. Resume fast polling on TX or on a frame
				 * addressed to us. An adapter that is asking for its
				 * own address is not on standby. */
				rx = now() + wifi_poll_next(&pace, ours, frames, bytes, waiting && dhcp <= 0);
			}
		}
		struct pollfd p[2] = {{server, POLLIN, 0}, {tap, POLLIN, 0}};
		/* A standby adapter reads once a second. Scan and join progress
		 * and the link check must not wait for that. */
		int delay = (rx < refresh ? rx : refresh) - now();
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
				int bytes = n < 60 ? 60 : n;
				static int tx_error;
				int failed = command(10, 0, 0, frame, bytes) != bytes;
				if (failed && !tx_error) fprintf(stderr, "BlueSCSI: %s frame write failed\n", iface);
				tx_error = failed;
				int soon = wifi_poll_sent(&pace);
				if (rx > now() + soon) rx = now() + soon;
			}
		}
	}
	unlink(addr.sun_path);
	command(0x0e, 0, 0, NULL, 0);
	return stop ? 0 : 1;
}

/* Independent workers keep blocking SG commands, scans, DHCP and TAP
 * queues separate. The inherited lock prevents another probe on this bus. */
static int run(void)
{
	int lock = open("/run/bluescsi-wifi.lock", O_CREAT | O_RDWR | O_CLOEXEC, 0600);
	if (lock < 0 || flock(lock, LOCK_EX | LOCK_NB)) return 1;
	struct adapter all[WIFI_MAX];
	int n = probe(all);
	if (!n) return 0;
	if (n == 1) return serve(all);
	pid_t children[WIFI_MAX] = {0};
	signal(SIGTERM, quit);
	signal(SIGINT, quit);
	for (slot = 0; slot < n; slot++) {
		children[slot] = fork();
		if (children[slot] == 0) {
			for (int j = 0; j < n; j++) if (j != slot) close(all[j].fd);
			return serve(all+slot);
		}
		if (children[slot] < 0) perror("BlueSCSI worker");
	}
	for (int i = 0; i < n; i++) close(all[i].fd);
	int live = 1;
	while (!stop && live) {
		live = 0;
		for (int i = 0; i < n; i++) if (children[i] > 0) {
			if (waitpid(children[i], NULL, WNOHANG) == children[i]) children[i] = 0;
			else live++;
		}
		if (live) sleep(1);
	}
	for (int i = 0; i < n; i++) if (children[i] > 0) kill(children[i], SIGTERM);
	while (wait(NULL) > 0 || errno == EINTR) {}
	return stop ? 0 : 1;
}

static void show(const struct wifi_ap *ap, int scan)
{
	printf("%4d dBm  ch %-3d %-7s  ", ap->rssi, ap->channel, !scan ? "unknown" : ap->secured ? "secured" : "open");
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
		int fd = wifi_request_send(slot, req);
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
			show(&state.current, 0);
		else
			puts("Not associated");
		printf("%s (SCSI %d): %s\n", iface, state.target, wifi_message(state.state));
		return state.state == WIFI_OFFLINE;
	}
	if (state.state != WIFI_IDLE) {
		fprintf(stderr, "%s\n", wifi_message(state.state));
		return 1;
	}
	if (op == WIFI_SCAN) {
		for (int i = 0; i < state.count; i++)
			show(&state.list[i], 1);
		if (!state.count)
			puts("No networks found");
	} else
		show(&state.current, 0);
	return 0;
}
int main(int argc, char **argv)
{
	struct wifi_request req = {0};
	if (argc >= 4 && !strcmp(argv[1], "-i")) {
		slot = wifi_index(argv[2]);
		if (slot < 0 || !strcmp(argv[3], "run")) return 2;
		strcpy(iface, argv[2]);
		argv += 2;
		argc -= 2;
	}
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
	fprintf(stderr, "usage: bluescsi-wifi [-i bswifiN] status | scan | join SSID | run [--no-dhcp]\n");
	return 2;
}
