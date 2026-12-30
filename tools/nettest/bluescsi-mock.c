/* QEMU-only BlueSCSI test target. Substitute sysfs and SG_IO in the test build. TAP, sockets and desktop
 * remain real. */
#define _GNU_SOURCE
#include <assert.h>
#include <fcntl.h>
#include <linux/if_tun.h>
#include <net/if.h>
#include <linux/sockios.h>
#include <scsi/sg.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

FILE *mock_fopen(const char *path, const char *mode)
{
	assert(!strncmp(path, "/sys/class/scsi_generic/", 24));
	if (strcmp(path, "/sys/class/scsi_generic/sg0/device/type") &&
	    strcmp(path, "/sys/class/scsi_generic/sg1/device/type") &&
	    strcmp(path, "/sys/class/scsi_generic/sg2/device/type"))
		return NULL;
	return fmemopen("3\n", 2, "r");
}

static int connected_fd, alias_fd;
int mock_open(const char *path, int flags, ...)
{
	if (!strcmp(path, "/dev/sg2")) return alias_fd = open("/dev/null", flags);
	if (!strcmp(path, "/dev/sg1")) return connected_fd = open("/dev/null", flags);
	if (!strcmp(path, "/dev/sg0")) {
		/* Two independent Linux Ethernet interfaces, like two NuBus NICs. */
		for (int i = 1; i <= 2; i++) {
			int extra = open("/dev/net/tun", O_RDWR | O_CLOEXEC);
			struct ifreq r = {.ifr_flags = IFF_TAP | IFF_NO_PI | IFF_TUN_EXCL};
			snprintf(r.ifr_name, sizeof r.ifr_name, "eth%d", i);
			assert(extra >= 0 && !ioctl(extra, TUNSETIFF, &r));
		}
		return open("/dev/null", flags);
	}
	assert(!strncmp(path, "/etc/bluescsi-wifi/", 19) || !strncmp(path, "/run/", 5) || !strcmp(path, "/dev/net/tun") ||
	       !strcmp(path, "/etc/bluescsi-wifi-quiet-ramp"));
	return open(path, flags, 0600);
}
static int joined = 2, enabled, request_sent, reported;
static void entry(uint8_t *p, const char *name, int secure)
{
	memcpy(p, name, strlen(name));
	p[64] = 2;
	p[69] = 1;
	p[70] = (uint8_t)-51;
	p[71] = 6;
	p[72] = secure;
}

int mock_ioctl(int fd, unsigned long op, ...)
{
	va_list args;
	va_start(args, op);
	void *arg = va_arg(args, void *);
	va_end(args);
	if (op == SG_GET_SCSI_ID) {
		struct sg_scsi_id *id = arg;
		id->scsi_type = 3;
		id->scsi_id = fd == alias_fd ? 6 : fd == connected_fd ? 4 : 2;
		return 0;
	}
	if (op != SG_IO)
		return ioctl(fd, op, arg);
	sg_io_hdr_t *io = arg;
	uint8_t *c = io->cmdp, *p = io->dxferp;
	int n = io->dxfer_len;
	assert(io->cmd_len == 6 && n == c[3] * 256 + c[4]);
	if (c[0] == 0x12) {
		assert(n == 36);
		p[0] = 3;
		memcpy(p + 8, "Dayna   SCSI/Link       2.0f", 28);
	} else if (c[0] == 9) {
		assert(n == 18);
		p[0] = 2;
		p[5] = (fd == connected_fd || fd == alias_fd) ? 9 : 8;
	} else if (c[0] == 14) {
		enabled = c[5] == 128;
	} else if (c[0] == 8) {
		assert(enabled && c[5] == 0xc0 && n >= 5000);
		io->resid = n - 6;
		if (fd == connected_fd) {
			/* Reads of bswifi0 so far, for the quiet ramp check. */
			static unsigned frame_reads;
			int f = open("/run/mock-reads", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
			if (f >= 0) dprintf(f, "%u\n", ++frame_reads), close(f);
		}
		// Two padded Ethernet frames including FCS space. The second asks
		// for our address. A reply tests both directions through Linux.
		if (reported == 1 && !request_sent) {
			static const uint8_t arp[] = {255, 255, 255, 255, 255, 255, 2, 0, 0, 0, 0,   1, 8, 6,
						      0,   1,	8,   0,	  6,   4,   0, 1, 2, 0, 0,   0, 0, 1,
						      192, 0,	2,   1,	  0,   0,   0, 0, 0, 0, 192, 0, 2, 2};
			p[1] = 64;
			p[5] = 16;
			memcpy(p + 6, arp, sizeof arp);
			p[47] = 3;
			p[71] = 64;
			memcpy(p + 76, arp, sizeof arp);
			io->resid = n - 140;
			request_sent = 1;
		}
	} else if (c[0] == 10) {
		assert(enabled && n >= 60 && n <= 1520 && io->dxfer_direction == SG_DXFER_TO_DEV);
		if (p[12] == 8 && !p[13] && p[23] == 17 && p[35] == 68 && p[37] == 67) {
			assert(fd == connected_fd);
			fprintf(stderr, "DHCP request over SCSI\n");
		}
		if (p[12] == 8 && p[13] == 6 && p[21] == 2 && p[31] == 2 && p[41] == 1)
			fprintf(stderr, "ARP round trip passed\n");
	} else {
		assert(c[0] == 28);
		static int scan, polls, reads;
		switch (c[1]) {
		case 1:
			assert(n == 1);
			polls = reads = 0;
			*p = ++scan <= 2 ? 255 : 1;
			break;
		case 2:
			if (scan == 2 && !polls++) {
				*p = 0; /* confirmed active scan */
				break;
			}
			if (scan == 2 && polls == 2)
				return -1;
			assert(n == 1);
			*p = 1;
			break;
		case 3:
			assert(n == 742);
			if (scan == 3 || (scan == 2 && !reads++)) {
				p[1] = 74;
				io->resid = n - 2; /* truncated entry */
				break;
			}
			p[1] = 148;
			entry(p + 2, "Orchard Lab", 1);
			entry(p + 76, "Guest", 0);
			io->resid = n - 150;
			break;
		case 4:
			assert(n == 76);
			p[1] = 74;
			if (fd != connected_fd) break;
			reported = joined;
			if (joined)
				entry(p + 2, joined == 1 ? "Orchard Lab" : "Guest", joined == 1);
			memset(p+66, 0, 6); /* firmware lacks BSSID */
			break;
		case 5:
			assert(n == 130 && io->dxfer_direction == SG_DXFER_TO_DEV && !p[128] && !p[129]);
			if (!strcmp((char *)p, "Guest") && !p[64])
				joined = 2;
			else if (!strcmp((char *)p, "Orchard Lab") && !strcmp((char *)p + 64, "test1234"))
				joined = 1;
			else
				return -1;
			break;
		default:
			assert(0);
		}
	}
	return 0;
}

#define ioctl mock_ioctl
#define open mock_open
#define fopen mock_fopen
#include "../../macbox/bluescsi-wifi.c"
