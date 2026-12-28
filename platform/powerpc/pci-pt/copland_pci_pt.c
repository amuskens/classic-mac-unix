/*
 * copland-pci-pt: show a real PCI card to the guest, with bus mastering off.
 *
 * For Mac OS 9 on a Power Mac G4 without an IOMMU, on top of the kernel
 * driver drivers/pci/pci-pt.c (kernel.patch). QEMU 7.2.
 * See Copland docs/pci-passthrough.md.
 *
 *   -device copland-pci-pt,host=0001:10:13.0[,log=FILE][,rom=off][,path=DEV]
 *
 * path is /dev/pci-pt-HOST unless given. Opening that needs root. To run QEMU
 * as an ordinary user, open it first and pass it with -add-fd and
 * path=/dev/fdset/N.
 *
 * Every register access goes through QEMU. The card is never mapped into the
 * guest: KVM on 32-bit Book3S maps all guest memory cached, which is wrong for
 * registers.
 *
 * The guest gets the card's IDs and BAR sizes, at addresses it chooses.
 * Config writes never reach the card. The guest can set its own bus master
 * bit, but the card's stays off. The card's capability list is hidden.
 *
 * QEMU cannot see the guest driver finish with an interrupt. As VFIO does, it
 * takes the guest's first access to the card after an interrupt as the sign,
 * drops the line and unmasks the card. If the card still wants service, it
 * interrupts again.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

#include "qemu/osdep.h"
#include "hw/pci/pci.h"
#include "hw/qdev-properties.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qemu/bswap.h"
#include "qemu/cutils.h"
#include "qemu/error-report.h"
#include "qemu/main-loop.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qom/object.h"

#define TYPE_COPLAND_PCI_PT "copland-pci-pt"
OBJECT_DECLARE_SIMPLE_TYPE(CoplandPciPt, COPLAND_PCI_PT)

/* File layout of /dev/pci-pt-*, as in the kernel driver */
#define REGION(n)     ((off_t)(n) << 40)
#define REGION_ROM    6
#define REGION_CONFIG 7
#define REGION_IRQ    8
#define NUM_BARS      6

typedef struct PtRegion {
    CoplandPciPt *s;
    MemoryRegion mr;
    int index;
} PtRegion;

struct CoplandPciPt {
    PCIDevice pdev;
    char *host, *path, *log_name;
    bool use_rom;
    int fd;
    bool has_irq, irq_pending, master_seen;
    PtRegion bar[NUM_BARS];
    FILE *log;
    char last[96];          /* the last access logged, without its time */
    unsigned repeats;
};

/* ------------------------------------------------------------------- log */

static void pt_log_flush(CoplandPciPt *s)
{
    if (s->log && s->repeats) {
        fprintf(s->log, "            (%u more)\n", s->repeats);
    }
    s->repeats = 0;
}

/* One line per event. A run of the same line, as in polling, is counted. */
static void G_GNUC_PRINTF(2, 3) pt_log(CoplandPciPt *s, const char *fmt, ...)
{
    char line[sizeof(s->last)];
    va_list ap;

    if (!s->log) {
        return;
    }
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (!strcmp(line, s->last)) {
        s->repeats++;
        return;
    }
    pt_log_flush(s);
    pstrcpy(s->last, sizeof(s->last), line);
    fprintf(s->log, "%11.6f %s\n",
            qemu_clock_get_ns(QEMU_CLOCK_REALTIME) / 1e9, line);
}

/* ------------------------------------------------------------- interrupt */

static void pt_unmask(CoplandPciPt *s, uint32_t on)
{
    if (s->has_irq && pwrite(s->fd, &on, sizeof(on), REGION(REGION_IRQ)) < 0) {
        warn_report_once("copland-pci-pt: interrupt control: %s", strerror(errno));
    }
}

static void pt_irq_ready(void *opaque)
{
    CoplandPciPt *s = opaque;
    uint32_t count;

    if (pread(s->fd, &count, sizeof(count), REGION(REGION_IRQ)) != sizeof(count)) {
        return;
    }
    pt_log(s, "irq");
    s->irq_pending = true;
    pci_set_irq(&s->pdev, 1);
}

static void pt_irq_done(CoplandPciPt *s)
{
    if (s->irq_pending) {
        s->irq_pending = false;
        pci_set_irq(&s->pdev, 0);
        pt_unmask(s, 1);
    }
}

/* ------------------------------------------------------------- registers */

static uint64_t pt_read(void *opaque, hwaddr addr, unsigned size)
{
    PtRegion *r = opaque;
    uint8_t buf[8];
    uint32_t v = 0xffffffff >> (32 - 8 * size);

    if (pread(r->s->fd, buf, size, REGION(r->index) + addr) == size) {
        v = ldn_le_p(buf, size);
    } else {
        warn_report_once("copland-pci-pt: BAR %d read failed: %s", r->index, strerror(errno));
    }
    pt_log(r->s, "r%u bar%d+%05" HWADDR_PRIx " %0*x", size, r->index, addr, size * 2, v);
    pt_irq_done(r->s);
    return v;
}

static void pt_write(void *opaque, hwaddr addr, uint64_t v, unsigned size)
{
    PtRegion *r = opaque;
    uint8_t buf[8];

    stn_le_p(buf, size, v);
    if (pwrite(r->s->fd, buf, size, REGION(r->index) + addr) != size) {
        warn_report_once("copland-pci-pt: BAR %d write failed: %s", r->index, strerror(errno));
    }
    pt_log(r->s, "w%u bar%d+%05" HWADDR_PRIx " %0*x", size, r->index, addr, size * 2, (uint32_t)v);
    pt_irq_done(r->s);
}

static const MemoryRegionOps pt_ops = {
    .read = pt_read,
    .write = pt_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 1, .max_access_size = 8 },
    .impl = { .min_access_size = 1, .max_access_size = 4 },
};

/* ---------------------------------------------------------- config space */

/* Registers past the header are the card's own: show the live value. */
static uint32_t pt_config_read(PCIDevice *pdev, uint32_t addr, int len)
{
    CoplandPciPt *s = COPLAND_PCI_PT(pdev);
    uint32_t v = pci_default_read_config(pdev, addr, len);
    uint8_t buf[8];

    if (addr >= PCI_CONFIG_HEADER_SIZE &&
        pread(s->fd, buf, len, REGION(REGION_CONFIG) + addr) == len) {
        v = ldn_le_p(buf, len);
    }
    pt_log(s, "r%d config+%02x %0*x", len, addr, len * 2, v);
    return v;
}

static void pt_config_write(PCIDevice *pdev, uint32_t addr, uint32_t v, int len)
{
    CoplandPciPt *s = COPLAND_PCI_PT(pdev);

    pt_log(s, "w%d config+%02x %0*x%s", len, addr, len * 2, v,
           addr >= PCI_CONFIG_HEADER_SIZE ? " DROPPED" : "");
    if (addr >= PCI_CONFIG_HEADER_SIZE) {
        return;
    }
    pci_default_write_config(pdev, addr, v, len);
    if (!s->master_seen &&
        (pci_get_word(pdev->config + PCI_COMMAND) & PCI_COMMAND_MASTER)) {
        s->master_seen = true;
        pt_log(s, "guest turned bus mastering on; the card's stays off");
        warn_report("copland-pci-pt: the guest turned bus mastering on. "
                    "It stays off on the card %s.", s->host);
    }
}

/* ----------------------------------------------------------------- setup */

/* Sizes and kinds come from the host's sysfs: seven lines, BARs then ROM. */
static bool pt_resources(CoplandPciPt *s, uint64_t size[NUM_BARS + 1],
                         uint64_t flags[NUM_BARS + 1], Error **errp)
{
    g_autofree char *name = g_strdup_printf("/sys/bus/pci/devices/%s/resource", s->host);
    g_autofree char *text = NULL;
    g_auto(GStrv) line = NULL;
    int i;

    if (!g_file_get_contents(name, &text, NULL, NULL)) {
        error_setg(errp, "cannot read %s", name);
        return false;
    }
    line = g_strsplit(text, "\n", 0);
    for (i = 0; i <= NUM_BARS; i++) {
        uint64_t start, end;

        if (!line[i] || sscanf(line[i], "%" SCNx64 " %" SCNx64 " %" SCNx64,
                               &start, &end, &flags[i]) != 3) {
            error_setg(errp, "cannot understand %s", name);
            return false;
        }
        size[i] = flags[i] && end ? end - start + 1 : 0;
    }
    return true;
}

static bool pt_load_rom(CoplandPciPt *s, uint64_t size, Error **errp)
{
    PCIDevice *pdev = &s->pdev;
    Error *err = NULL;
    uint64_t at = 0;
    uint8_t *rom;

    memory_region_init_rom(&pdev->rom, OBJECT(s), "copland-pci-pt.rom", size, &err);
    if (err) {
        error_propagate(errp, err);
        return false;
    }
    rom = memory_region_get_ram_ptr(&pdev->rom);
    memset(rom, 0xff, size);
    while (at < size) {
        ssize_t n = pread(s->fd, rom + at, size - at, REGION(REGION_ROM) + at);
        if (n <= 0) {
            break;
        }
        at += n;
    }
    pdev->has_rom = true;
    pci_register_bar(pdev, PCI_ROM_SLOT, 0, &pdev->rom);
    pt_log(s, "rom %" PRIu64 " bytes, starts %02x %02x", at, rom[0], rom[1]);
    return true;
}

static void pt_realize(PCIDevice *pdev, Error **errp)
{
    CoplandPciPt *s = COPLAND_PCI_PT(pdev);
    uint64_t size[NUM_BARS + 1], flags[NUM_BARS + 1];
    uint8_t real[PCI_CONFIG_HEADER_SIZE];
    g_autofree char *path = NULL;
    int i;

    s->fd = -1;
    if (!s->host || strchr(s->host, '/')) {
        error_setg(errp, "host= must name the card, as in 0001:10:13.0");
        return;
    }
    if (!pt_resources(s, size, flags, errp)) {
        return;
    }
    path = s->path ? g_strdup(s->path) : g_strdup_printf("/dev/pci-pt-%s", s->host);
    s->fd = qemu_open(path, O_RDWR | O_NONBLOCK, errp);
    if (s->fd < 0) {
        return;
    }
    if (s->log_name) {
        s->log = fopen(s->log_name, "w");
        if (!s->log) {
            error_setg_errno(errp, errno, "cannot write %s", s->log_name);
            return;
        }
        setvbuf(s->log, NULL, _IOLBF, 0);    /* keep the last lines if we die */
    }
    /* The driver takes at most four bytes of config space at a time. */
    for (i = 0; i < PCI_CONFIG_HEADER_SIZE; i += 4) {
        if (pread(s->fd, real + i, 4, REGION(REGION_CONFIG) + i) != 4) {
            error_setg_errno(errp, errno, "cannot read the card's config space");
            return;
        }
    }
    memcpy(pdev->config + PCI_VENDOR_ID, real + PCI_VENDOR_ID, 4);
    memcpy(pdev->config + PCI_REVISION_ID, real + PCI_REVISION_ID, 4);
    memcpy(pdev->config + PCI_SUBSYSTEM_VENDOR_ID, real + PCI_SUBSYSTEM_VENDOR_ID, 4);
    pdev->config[PCI_INTERRUPT_PIN] = real[PCI_INTERRUPT_PIN];
    pdev->config[PCI_MIN_GNT] = real[PCI_MIN_GNT];
    pdev->config[PCI_MAX_LAT] = real[PCI_MAX_LAT];

    for (i = 0; i < NUM_BARS; i++) {
        /* The low bits of a real BAR are its type: I/O, 64-bit, prefetchable. */
        uint8_t type = real[PCI_BASE_ADDRESS_0 + 4 * i];

        if (!size[i]) {
            continue;
        }
        type &= type & PCI_BASE_ADDRESS_SPACE_IO ? 0x3 : 0xf;
        s->bar[i].s = s;
        s->bar[i].index = i;
        memory_region_init_io(&s->bar[i].mr, OBJECT(s), &pt_ops, &s->bar[i],
                              "copland-pci-pt.bar", size[i]);
        pci_register_bar(pdev, i, type, &s->bar[i].mr);
        pt_log(s, "bar%d %s %" PRIu64 " bytes", i,
               type & PCI_BASE_ADDRESS_SPACE_IO ? "io" : "memory", size[i]);
    }
    if (size[NUM_BARS] && s->use_rom && !pdev->romfile &&
        !pt_load_rom(s, size[NUM_BARS], errp)) {
        return;
    }
    s->has_irq = real[PCI_INTERRUPT_PIN] != 0;
    if (s->has_irq) {
        qemu_set_fd_handler(s->fd, pt_irq_ready, NULL, s);
        pt_unmask(s, 1);
    }
}

/* Also runs when realize fails */
static void pt_close(CoplandPciPt *s)
{
    if (s->fd >= 0) {
        qemu_set_fd_handler(s->fd, NULL, NULL, NULL);
        qemu_close(s->fd);
        s->fd = -1;
    }
    if (s->log) {
        pt_log_flush(s);
        fclose(s->log);
        s->log = NULL;
    }
}

static void pt_exit(PCIDevice *pdev)
{
    pt_close(COPLAND_PCI_PT(pdev));
}

static void pt_init(Object *obj)
{
    COPLAND_PCI_PT(obj)->fd = -1;
}

static void pt_finalize(Object *obj)
{
    pt_close(COPLAND_PCI_PT(obj));
}

static void pt_reset(DeviceState *dev)
{
    CoplandPciPt *s = COPLAND_PCI_PT(dev);

    pt_log(s, "guest reset; the card itself is not reset");
    pt_irq_done(s);
    s->master_seen = false;
}

static Property pt_properties[] = {
    DEFINE_PROP_STRING("host", CoplandPciPt, host),
    DEFINE_PROP_STRING("path", CoplandPciPt, path),
    DEFINE_PROP_STRING("log", CoplandPciPt, log_name),
    DEFINE_PROP_BOOL("rom", CoplandPciPt, use_rom, true),
    DEFINE_PROP_END_OF_LIST(),
};

/* A real card's state cannot be saved, so neither can the machine. */
static const VMStateDescription pt_vmstate = {
    .name = TYPE_COPLAND_PCI_PT,
    .unmigratable = 1,
};

static void pt_class_init(ObjectClass *klass, void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);
    PCIDeviceClass *k = PCI_DEVICE_CLASS(klass);

    k->realize = pt_realize;
    k->exit = pt_exit;
    k->config_read = pt_config_read;
    k->config_write = pt_config_write;
    /* Replaced by the card's own in realize */
    k->vendor_id = 0xffff;
    k->device_id = 0xffff;
    k->class_id = PCI_CLASS_OTHERS;
    dc->desc = "Real PCI card without bus mastering (Copland)";
    dc->reset = pt_reset;
    dc->vmsd = &pt_vmstate;
    dc->hotpluggable = false;
    device_class_set_props(dc, pt_properties);
    set_bit(DEVICE_CATEGORY_MISC, dc->categories);
}

static const TypeInfo pt_type = {
    .name = TYPE_COPLAND_PCI_PT,
    .parent = TYPE_PCI_DEVICE,
    .instance_size = sizeof(CoplandPciPt),
    .instance_init = pt_init,
    .instance_finalize = pt_finalize,
    .class_init = pt_class_init,
    .interfaces = (InterfaceInfo[]) {
        { INTERFACE_CONVENTIONAL_PCI_DEVICE },
        { },
    },
};

static void pt_register(void)
{
    type_register_static(&pt_type);
}
type_init(pt_register)
