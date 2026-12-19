#ifndef BLUESCSI_WIFI_H
#define BLUESCSI_WIFI_H
/* Local root-only protocol. Only requests carry credentials. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#define WIFI_SOCKET "/run/bluescsi-wifi.sock"
#define WIFI_IF "bswifi0"
#define WIFI_MAX 8
enum { WIFI_STATUS, WIFI_SCAN, WIFI_JOIN, WIFI_RECALL, WIFI_FORGET };
static inline int wifi_index(const char *name)
{
	return !strncmp(name, "bswifi", 6) && name[6] >= '0' && name[6] < '0'+WIFI_MAX && !name[7]
	       ? name[6]-'0' : -1;
}
static inline void wifi_path(int index, struct sockaddr_un *addr)
{
	addr->sun_family = AF_UNIX;
	if (!index) strcpy(addr->sun_path, WIFI_SOCKET);
	else snprintf(addr->sun_path, sizeof addr->sun_path, "/run/bluescsi-wifi%d.sock", index);
}
enum { WIFI_IDLE, WIFI_SCANNING, WIFI_JOINING, WIFI_SCAN_START, WIFI_JOIN_FAILED, WIFI_OFFLINE,
       WIFI_SCAN_REJECTED, WIFI_SCAN_TIMEOUT, WIFI_SCAN_POLL, WIFI_SCAN_READ, WIFI_SCAN_INVALID };
static inline const char *wifi_message(int state)
{
	switch (state) {
	case WIFI_IDLE:
		return "Ready";
	case WIFI_SCANNING:
		return "Scanning...";
	case WIFI_JOINING:
		return "Joining...";
	case WIFI_SCAN_START:
		return "No reply to scan request.";
	case WIFI_SCAN_REJECTED:
		return "Adapter declined scan.";
	case WIFI_SCAN_TIMEOUT:
		return "Scan timed out.";
	case WIFI_SCAN_POLL:
		return "Cannot read scan status.";
	case WIFI_SCAN_READ:
		return "Cannot read scan results.";
	case WIFI_SCAN_INVALID:
		return "Invalid scan results.";
	case WIFI_JOIN_FAILED:
		return "Join failed. Check SSID and password.";
	default:
		return "Adapter unavailable";
	}
}
struct wifi_request {
	uint8_t op, remember;
	char ssid[33], key[64];
};
struct wifi_ap {
	char ssid[33];
	uint8_t bssid[6];
	int8_t rssi;
	uint8_t channel, secured;
};
struct wifi_state {
	uint8_t state, count, save_failed, from_firmware;
	int target;
	char saved[33];
	struct wifi_ap current, list[10];
};
static inline int wifi_request_send(int index, const struct wifi_request *req)
{
	struct sockaddr_un addr = {0};
	if (index < 0 || index >= WIFI_MAX) return -1;
	wifi_path(index, &addr);
	int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd >= 0 && (connect(fd, (struct sockaddr *)&addr, sizeof addr) ||
			send(fd, req, sizeof *req, MSG_NOSIGNAL) != sizeof *req)) {
		close(fd);
		return -1;
	}
	return fd;
}
#endif
