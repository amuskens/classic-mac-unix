/*
 * pci-pt-test: /init for scripts/test-pci-pt.py. Checks the pci-pt driver
 * against QEMU's e1000 (registers, interrupt, DMA) and RTL8139 (I/O region,
 * small memory region, ROM). QEMU only: it lets a card write to its own
 * memory. Never run it on a real Mac.
 *
 * On the kernel command line: line=1 if the interrupt is masked at the line,
 * twins=1 if two e1000 cards share one line, guest=1 in a guest whose cards are
 * passed through by copland-pci-pt.
 */
#include <dirent.h>
#include <endian.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define REGION(n) ((off_t)(n) << 40)
enum { ROM = 6, CONFIG, IRQ };
/* e1000 registers */
enum {
    STATUS = 0x8, ICR = 0xc0, ICS = 0xc8, IMS = 0xd0, TCTL = 0x400,
    TDBAL = 0x3800, TDBAH = 0x3804, TDLEN = 0x3808, TDH = 0x3810, TDT = 0x3818
};
#define CAUSE 4    /* link change: any cause bit will do */
static int failed;

static void check(int ok, const char *what)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
    failed += !ok;
}

/* Card registers: little-endian, as on the bus */
static uint32_t rd(int fd, off_t at)
{
    uint32_t v = 0xdeadbeef;
    if (pread(fd, &v, 4, at) != 4)
        printf("     read at %llx: %s\n", (long long)at, strerror(errno));
    return le32toh(v);
}

static int wr(int fd, off_t at, uint32_t v)
{
    v = htole32(v);
    return pwrite(fd, &v, 4, at) == 4;
}

static void unmask(int fd, uint32_t on)
{
    if (pwrite(fd, &on, 4, REGION(IRQ)) != 4)
        check(0, "interrupt control");
}
static int refused(ssize_t r, int want) { return r < 0 && errno == want; }

/* A new interrupt within ms? */
static int fired(int fd, int ms)
{
    struct pollfd p = { fd, POLLIN, 0 };
    uint32_t n;
    return poll(&p, 1, ms) == 1 && pread(fd, &n, 4, REGION(IRQ)) == 4;
}

/* The devices whose vendor and device match, as "0001:10:13.0" */
static int find(const char *vendor, const char *device, char names[][16], int max)
{
    DIR *d = opendir("/sys/bus/pci/devices");
    struct dirent *e;
    int n = 0;

    while (d && (e = readdir(d)) && n < max) {
        const char *want[] = { vendor, device }, *file[] = { "vendor", "device" };
        int same = e->d_name[0] != '.';
        for (int i = 0; same && i < 2; i++) {
            char path[300], text[16] = "";
            snprintf(path, sizeof path, "/sys/bus/pci/devices/%s/%s", e->d_name, file[i]);
            FILE *f = fopen(path, "r");
            same = f && fgets(text, sizeof text, f) && !strncmp(text, want[i], 6);
            if (f) fclose(f);
        }
        if (same) snprintf(names[n++], 16, "%.15s", e->d_name);
    }
    if (d) closedir(d);
    return n;
}

static int card(const char *name)
{
    char path[64];
    snprintf(path, sizeof path, "/dev/pci-pt-%s", name);
    return open(path, O_RDWR | O_NONBLOCK);
}

static int sysfs_command(const char *name, int set)
{
    char path[80];
    uint8_t c[2] = { 0 };
    snprintf(path, sizeof path, "/sys/bus/pci/devices/%s/config", name);
    int fd = open(path, O_RDWR);
    if (pread(fd, c, 2, 4) != 2) return -1;
    if (set && (c[0] |= set, pwrite(fd, c, 2, 4) != 2)) return -1;
    close(fd);
    return c[0];
}

/* Give the card one packet to send. It should report back in the descriptor. */
static int dma_lands(int fd, volatile uint8_t *page, uint32_t phys)
{
    static const uint8_t send[16] = { [8] = 64, [11] = 1 | 8 };    /* end, report */
    uint32_t data = htole32(phys + 2048);

    memset((void *)page, 0, 4096);
    memcpy((void *)page, send, 16);
    memcpy((void *)page, &data, 4);
    wr(fd, TCTL, 0);
    wr(fd, TDBAL, phys);
    wr(fd, TDBAH, 0);
    wr(fd, TDLEN, 128);
    wr(fd, TDH, 0);
    wr(fd, TDT, 0);
    wr(fd, TCTL, 2);
    wr(fd, TDT, 1);
    usleep(200000);
    printf("     descriptor status %d\n", page[12]);
    return page[12] & 1;
}

static void test_e1000(const char *name, int guest)
{
    uint8_t *page = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_POPULATE, -1, 0);
    uint64_t entry = 0;
    uint32_t v;
    char path[80];

    int fd = card(name);
    check(fd >= 0, "open");
    check(refused(card(name), EBUSY), "a second open is refused");
    check(rd(fd, REGION(CONFIG)) == 0x100e8086, "config space holds the IDs");
    check(refused(pwrite(fd, "\7", 1, REGION(CONFIG) + 4), EPERM), "config writes are refused");
    check(refused(pread(fd, &v, 4, 2), EINVAL) && refused(pread(fd, &v, 4, 1 << 20), EINVAL),
          "misaligned and out-of-range reads are refused");
    check(refused(pread(fd, &v, 4, REGION(2)), ENXIO) && refused(pread(fd, &v, 4, REGION(9)), ENXIO),
          "missing regions are refused");

    check(rd(fd, STATUS) & 0x80000000, "register read");
    check(wr(fd, TDBAL, 0x12345670) && rd(fd, TDBAL) == 0x12345670, "register write");
    volatile uint32_t *m = mmap(NULL, 1 << 17, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (m == MAP_FAILED) {
        check(0, "map the registers");
        return;
    }
    check(le32toh(m[TDBAL / 4]) == 0x12345670, "mapped registers agree with pread");
    m[TDBAL / 4] = htole32(0x0badcaf0);
    check(rd(fd, TDBAL) == 0x0badcaf0, "mapped register write");
    check(mmap(NULL, 2 << 20, PROT_READ, MAP_SHARED, fd, 0) == MAP_FAILED, "an oversized map is refused");

    rd(fd, ICR);
    wr(fd, IMS, CAUSE);
    wr(fd, ICS, CAUSE);
    check(!fired(fd, 200), "no interrupt before the first unmask");
    unmask(fd, 1);
    check(fired(fd, 1000), "a waiting interrupt arrives on unmask");
    check(!fired(fd, 200), "it fires once and masks itself");
    unmask(fd, 1);
    check(fired(fd, 1000), "it returns if the card was not quieted");
    rd(fd, ICR);
    unmask(fd, 1);
    check(!fired(fd, 200), "quieting the card stops it");
    wr(fd, ICS, CAUSE);
    check(fired(fd, 1000), "the next interrupt arrives");
    rd(fd, ICR);
    unmask(fd, 1);
    unmask(fd, 0);
    wr(fd, ICS, CAUSE);
    check(!fired(fd, 200), "masking by hand works");
    rd(fd, ICR);

    int pm = open("/proc/self/pagemap", O_RDONLY);
    int got = pread(pm, &entry, 8, (off_t)((uintptr_t)page / 4096) * 8) == 8;
    uint32_t phys = entry * 4096;
    if (!got || !(entry >> 63) || !phys) {
        check(0, "physical address of the DMA page");
    } else {
        check(!(sysfs_command(name, 0) & 4), "bus mastering is off");
        check(!dma_lands(fd, page, phys), "the card cannot write memory");
        /* The control: the same request must land once root turns it on. */
        sysfs_command(name, 4);
        if (guest)
            check(!dma_lands(fd, page, phys), "nor when the guest turns bus mastering on");
        else
            check(dma_lands(fd, page, phys), "control: it can with bus mastering on");
    }
    munmap((void *)m, 1 << 17);
    close(fd);
    check(!(sysfs_command(name, 0) & 4), "closing turns bus mastering off again");
    fd = card(name);
    check(fd >= 0 && !fired(fd, 100), "it opens again");
    wr(fd, ICS, CAUSE);
    unmask(fd, 1);
    check(fired(fd, 1000), "interrupts work after reopening");
    rd(fd, ICR);
    close(fd);

    snprintf(path, sizeof path, "/dev/pci-pt-%s", name);
    chmod(path, 0666);
    if (fork() == 0) {
        if (setuid(501)) _exit(2);
        _exit(!refused(card(name), EPERM));
    }
    int status;
    wait(&status);
    chmod(path, 0600);
    check(status == 0, "a user without the capability cannot open it");
}

static void test_twins(char names[][16], int line)
{
    int a = card(names[0]), b = card(names[1]);

    check(a >= 0, "first of two cards on one line opens");
    if (line) {
        check(refused(b, EBUSY), "the second is refused, as the line would be shared");
        close(a);
        return;
    }
    check(b >= 0, "the second opens too");
    rd(a, ICR);
    rd(b, ICR);
    wr(a, IMS, CAUSE);
    wr(b, IMS, CAUSE);
    unmask(a, 1);
    unmask(b, 1);
    wr(b, ICS, CAUSE);
    check(fired(b, 1000) && !fired(a, 200), "an interrupt reaches only its own card");
    wr(a, ICS, CAUSE);
    check(fired(a, 1000), "one card left interrupting does not block the other");
    rd(a, ICR);
    rd(b, ICR);
    close(a);
    close(b);
}

static void test_rtl(const char *name)
{
    unsigned char io[6], mem[6], rom[2] = { 0 };
    int fd = card(name), same = fd >= 0;

    check(same, "RTL8139 opens, so Linux's own driver did not take it");
    for (int i = 0; i < 6; i++)
        same = same && pread(fd, io + i, 1, i) == 1 && pread(fd, mem + i, 1, REGION(1) + i) == 1;
    check(same && !memcmp(io, "\x52\x54\0\x12\x34\x56", 6), "I/O region holds the MAC address");
    check(same && !memcmp(io, mem, 6), "memory region agrees");
    check(mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, REGION(1)) == MAP_FAILED &&
          mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0) == MAP_FAILED,
          "small and I/O regions cannot be mapped");
    check(pread(fd, rom, 2, REGION(ROM)) == 2 && rom[0] == 0x55 && rom[1] == 0xaa, "ROM signature");
    check(refused(pwrite(fd, "", 1, REGION(ROM)), EPERM), "ROM writes are refused");
    close(fd);
}

int main(void)
{
    char e1000[2][16], rtl[1][16];
    const char *s = getenv("line"), *t = getenv("twins"), *g = getenv("guest");
    int line = s && *s == '1', twins = t && *t == '1', guest = g && *g == '1';

    setvbuf(stdout, NULL, _IOLBF, 0);
    mount("proc", "/proc", "proc", 0, NULL);
    mount("sysfs", "/sys", "sysfs", 0, NULL);
    mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
    check(find("0x8086", "0x100e", e1000, 2) == 1 + twins, "e1000 cards present");
    if (twins) {
        test_twins(e1000, line);
    } else {
        test_e1000(e1000[0], guest);
        check(find("0x10ec", "0x8139", rtl, 1) == 1, "RTL8139 present");
        test_rtl(rtl[0]);
    }
    printf(failed ? "PCI-PT FAIL %d\n" : "PCI-PT PASS\n", failed);
    fflush(stdout);
    sleep(1);
    reboot(RB_POWER_OFF);
    for (;;) pause();
}
