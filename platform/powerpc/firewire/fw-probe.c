/*
 * fw-probe.c - what is on this computer's FireWire bus
 *
 * Lists each /dev/fwN with its identifier, its maker and its names. For a
 * Digi 002 or 003 it also reads a few registers. It writes nothing to any
 * device.
 *
 * Part of Copland OS (GPL v2 or later).
 */

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/firewire-cdev.h>
#include <linux/firewire-constants.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

static uint32_t rom[256];
static unsigned quads;
static uint32_t vendor, model, version;

/* A text leaf: two quadlets of header, then ASCII */
static void text(const char *indent, unsigned at)
{
    if (at + 2 >= quads || rom[at + 1] || rom[at + 2])
        return;
    unsigned n = rom[at] >> 16;
    printf("%sname      ", indent);
    for (unsigned i = 2; i < n && at + 1 + i < quads; i++)
        for (int s = 24; s >= 0; s -= 8) {
            char c = rom[at + 1 + i] >> s;
            if (c >= ' ' && c < 127)
                putchar(c);
        }
    putchar('\n');
}

static void directory(const char *indent, unsigned at, int depth)
{
    unsigned n = at < quads ? rom[at] >> 16 : 0;
    for (unsigned i = at + 1; i <= at + n && i < quads; i++) {
        unsigned key = rom[i] >> 24, value = rom[i] & 0xffffff;
        switch (key) {
        case 0x03: printf("%svendor    %06x%s\n", indent, value, value == 0x00a07e ? " (Digidesign)" : ""); vendor = value; break;
        case 0x17: printf("%smodel     %06x\n", indent, value); model = value; break;
        case 0x12: printf("%sspecifier %06x\n", indent, value); break;
        case 0x13: printf("%sversion   %06x\n", indent, value); version = value; break;
        case 0x81: text(indent, i + value); break;
        case 0xd1: case 0xc3:
            if (depth < 2) {
                printf("%s%s\n", indent, key == 0xd1 ? "unit" : "vendor directory");
                directory(depth ? "      " : "    ", i + value, depth + 1);
            }
        }
    }
}

static int quadlet(int fd, uint32_t generation, uint64_t offset, uint32_t *value)
{
    uint64_t buf[64];
    const union fw_cdev_event *e = (const void *)buf;
    struct fw_cdev_send_request r = { .tcode = TCODE_READ_QUADLET_REQUEST, .length = 4, .offset = offset,
                                      .closure = offset, .generation = generation };
    struct pollfd p = { fd, POLLIN, 0 };
    if (ioctl(fd, FW_CDEV_IOC_SEND_REQUEST, &r))
        return -1;
    while (poll(&p, 1, 1000) > 0 && read(fd, buf, sizeof buf) > 0)
        if (e->common.type == FW_CDEV_EVENT_RESPONSE && e->response.closure == offset) {
            if (e->response.rcode)
                return (int)e->response.rcode;
            *value = ntohl(e->response.data[0]);
            return 0;
        }
    return -1;
}

int main(void)
{
    unsigned devices = 0, buses = 0;
    for (unsigned i = 0; i < 32; i++) {
        char path[32];
        struct fw_cdev_event_bus_reset bus = { 0 };
        struct fw_cdev_get_info info = { .version = 5, .rom_length = sizeof rom, .rom = (uintptr_t)rom,
                                         .bus_reset = (uintptr_t)&bus };
        snprintf(path, sizeof path, "/dev/fw%u", i);
        int fd = open(path, O_RDWR);
        if (fd < 0) {
            if (errno != ENOENT && errno != ENXIO)
                printf("%s: %s\n", path, strerror(errno));
            continue;
        }
        memset(rom, 0, sizeof rom);
        vendor = model = version = 0;
        if (ioctl(fd, FW_CDEV_IOC_GET_INFO, &info)) {
            printf("%s: %s\n", path, strerror(errno));
            close(fd);
            continue;
        }
        quads = info.rom_length / 4 < 256 ? info.rom_length / 4 : 256;
        if (bus.node_id == bus.local_node_id) {
            buses++;
            printf("%s: this computer, bus %u, node %u\n", path, info.card, bus.node_id & 63);
        } else {
            devices++;
            printf("%s: a device on bus %u, node %u, S%d\n  identifier %08x%08x\n", path, info.card,
                   bus.node_id & 63, 100 << ioctl(fd, FW_CDEV_IOC_GET_SPEED), rom[3], rom[4]);
            directory("  ", 5, 0);
            if (vendor == 0x00a07e && version == 1 && (model == 1 || model == 2)) {
                static const struct { uint16_t at; const char *what; } reg[] = {
                    { 0x000, "streaming state" }, { 0x100, "channels" }, { 0x110, "sample rate" }, { 0x118, "clock source" } };
                static const char *const rate[] = { "44.1 kHz", "48 kHz", "88.2 kHz", "96 kHz" };
                printf("  This is a Digi 002 or 003, the %s model.\n", model == 1 ? "console" : "rack");
                for (unsigned k = 0; k < 4; k++) {
                    uint32_t v = 0;
                    int rc = quadlet(fd, bus.generation, 0xffffe0000000ull + reg[k].at, &v);
                    if (rc)
                        printf("    %-16s no answer (%d)\n", reg[k].what, rc);
                    else
                        printf("    %-16s %08x %s\n", reg[k].what, v, reg[k].at == 0x110 && v < 4 ? rate[v] : "");
                }
            }
        }
        close(fd);
    }
    if (!buses)
        puts("No FireWire port was found, or this program may not open it (run it as root).");
    else if (!devices)
        puts("Nothing is plugged into the FireWire port, or it is switched off.");
    return devices ? 0 : 1;
}
