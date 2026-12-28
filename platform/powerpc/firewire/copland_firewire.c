/*
 * copland_firewire.c - an OHCI 1394 (FireWire) PCI card for QEMU 7.2,
 * with an optional FireWire device
 *
 *   -device copland-firewire[,disk=PATH[,writable=on]]
 *   -device copland-firewire,bus=/dev/fwN|auto[,delay=MS]
 *
 * PATH is a raw image or a disk of the host's. The controller and the disk
 * are in fw_ohci.cpp and fw_sbp2_disk.cpp; this file is their PCI card.
 * With bus=, a device on the host's own FireWire bus is on the Mac's
 * (fw_linux.cpp). test-audio=on plugs in a stand-in for one.
 *
 * Part of Copland OS (GPL v2 or later).
 */

#include "qemu/osdep.h"
#include "hw/pci/pci.h"
#include "hw/qdev-properties.h"
#include "migration/vmstate.h"
#include "qapi/error.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qom/object.h"
#include "copland_fw_core.h"

#define TYPE_COPLAND_FIREWIRE "copland-firewire"
OBJECT_DECLARE_SIMPLE_TYPE(CoplandFireWire, COPLAND_FIREWIRE)

struct CoplandFireWire {
    PCIDevice pci;
    MemoryRegion regs;
    QEMUTimer tick;
    CoplandFw *fw;
    char *disk;
    bool writable;
    char *bus;
    uint32_t delay;
    bool test_audio;
};

static int fw_memory(void *opaque, uint32_t addr, void *buf, size_t len,
                     int write)
{
    PCIDevice *pci = opaque;
    MemTxResult r = write ? pci_dma_write(pci, addr, buf, len)
                          : pci_dma_read(pci, addr, buf, len);
    return r == MEMTX_OK ? 0 : -1;
}

static void fw_irq(void *opaque, int level)
{
    pci_set_irq(PCI_DEVICE(opaque), level);
}

static uint64_t fw_clock(void *opaque)
{
    return qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL);
}

/* Until a driver starts the link there is nothing to time */
static void fw_tick(void *opaque)
{
    CoplandFireWire *s = opaque;
    int linked = copland_fw_tick(s->fw);

    timer_mod(&s->tick, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) +
              (linked ? 1 : 20) * SCALE_MS);
}

static uint64_t fw_read(void *opaque, hwaddr addr, unsigned size)
{
    CoplandFireWire *s = opaque;
    return copland_fw_read(s->fw, addr);
}

static void fw_write(void *opaque, hwaddr addr, uint64_t value, unsigned size)
{
    CoplandFireWire *s = opaque;
    copland_fw_write(s->fw, addr, value);
}

/* OHCI allows only whole registers to be accessed (4.1) */
static const MemoryRegionOps fw_ops = {
    .read = fw_read,
    .write = fw_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
    .impl = { .min_access_size = 4, .max_access_size = 4 },
};

static void fw_reset(DeviceState *dev)
{
    CoplandFireWire *s = COPLAND_FIREWIRE(dev);

    copland_fw_reset(s->fw);
    timer_mod(&s->tick, qemu_clock_get_ns(QEMU_CLOCK_VIRTUAL) + 20 * SCALE_MS);
}

static void fw_realize(PCIDevice *pci, Error **errp)
{
    CoplandFireWire *s = COPLAND_FIREWIRE(pci);

    if (!!(s->disk && *s->disk) + !!(s->bus && *s->bus) + s->test_audio > 1) {
        error_setg(errp, "the FireWire port takes one device");
        return;
    }
    s->fw = copland_fw_new(fw_memory, fw_irq, fw_clock, pci);
    if (s->disk && *s->disk &&
        copland_fw_open_disk(s->fw, s->disk, s->writable) != 0) {
        error_setg_errno(errp, errno, "cannot use FireWire disk %s", s->disk);
        copland_fw_free(s->fw);
        s->fw = NULL;
        return;
    }
    if (s->bus && *s->bus) {
        copland_fw_open_bus(s->fw, s->bus, s->delay);
    }
    if (s->test_audio) {
        copland_fw_test_audio(s->fw);
    }
    pci->config[PCI_CLASS_PROG] = 0x10;         /* OHCI */
    pci_config_set_interrupt_pin(pci->config, 1);
    memory_region_init_io(&s->regs, OBJECT(s), &fw_ops, s,
                          TYPE_COPLAND_FIREWIRE, COPLAND_FW_REGS);
    pci_register_bar(pci, 0, PCI_BASE_ADDRESS_SPACE_MEMORY, &s->regs);
    timer_init_ns(&s->tick, QEMU_CLOCK_VIRTUAL, fw_tick, s);
}

static void fw_exit(PCIDevice *pci)
{
    CoplandFireWire *s = COPLAND_FIREWIRE(pci);

    timer_del(&s->tick);
    copland_fw_free(s->fw);
}

static Property fw_properties[] = {
    DEFINE_PROP_STRING("disk", CoplandFireWire, disk),
    DEFINE_PROP_BOOL("writable", CoplandFireWire, writable, false),
    DEFINE_PROP_STRING("bus", CoplandFireWire, bus),
    DEFINE_PROP_UINT32("delay", CoplandFireWire, delay, 6),
    DEFINE_PROP_BOOL("test-audio", CoplandFireWire, test_audio, false),
    DEFINE_PROP_END_OF_LIST(),
};

/* The controller's state is not in a snapshot, so savevm must refuse */
static const VMStateDescription fw_vmstate = {
    .name = TYPE_COPLAND_FIREWIRE,
    .unmigratable = 1,
};

static void fw_class_init(ObjectClass *class, void *data)
{
    DeviceClass *dc = DEVICE_CLASS(class);
    PCIDeviceClass *k = PCI_DEVICE_CLASS(class);

    k->realize = fw_realize;
    k->exit = fw_exit;
    k->vendor_id = COPLAND_FW_VENDOR;
    k->device_id = COPLAND_FW_DEVICE;
    k->class_id = PCI_CLASS_SERIAL_FIREWIRE;
    dc->desc = "OHCI 1394 controller with an optional FireWire disk";
    dc->reset = fw_reset;
    dc->vmsd = &fw_vmstate;
    dc->hotpluggable = false;
    device_class_set_props(dc, fw_properties);
    set_bit(DEVICE_CATEGORY_STORAGE, dc->categories);
}

static const TypeInfo fw_info = {
    .name = TYPE_COPLAND_FIREWIRE,
    .parent = TYPE_PCI_DEVICE,
    .instance_size = sizeof(CoplandFireWire),
    .class_init = fw_class_init,
    .interfaces = (InterfaceInfo[]) {
        { INTERFACE_CONVENTIONAL_PCI_DEVICE },
        { },
    },
};

static void fw_register(void)
{
    type_register_static(&fw_info);
}
type_init(fw_register)
