/*
 * copland_fw_core.cpp - see copland_fw_core.h
 *
 * COPLAND_FW_TRACE=N in the environment prints the first N requests on the
 * bus.
 *
 * Part of Copland OS (GPL v2 or later).
 */

#include "copland_fw_core.h"
#include "fw_linux.h"
#include "fw_ohci.h"
#include "fw_sbp2_disk.h"
#include "fw_test_audio.h"
#include <stdio.h>
#include <stdlib.h>

static_assert(COPLAND_FW_VENDOR == FW_PCI_VENDOR && COPLAND_FW_DEVICE == FW_PCI_DEVICE &&
              COPLAND_FW_REGS == FW_BAR0_SIZE, "copland_fw_core.h and fw_ohci.h disagree");

struct CoplandFw {
	FwOhci ohci;
	FwSbp2Disk disk;
	FwLinuxNode bus;
	FwTestAudio test;
	bool has_bus, has_test;
	void (*irq)(void *, int);
	uint64_t (*clock_ns)(void *);
	void *opaque;
};

static void irq(void *p, bool on)
{
	CoplandFw *fw = (CoplandFw *)p;
	fw->irq(fw->opaque, on);
}

// A device on a real bus sets the pace
static uint64_t clock_ns(void *p)
{
	CoplandFw *fw = (CoplandFw *)p;
	return fw->has_bus ? fw->bus.Clock() : fw->clock_ns(fw->opaque);
}

static unsigned trace_left;

static void trace(const char *name, uint64_t offset, unsigned len, int result, const void *)
{
	if (trace_left) {
		trace_left--;
		fprintf(stderr, "firewire: %s %012llx %u: %d\n", name, (unsigned long long)offset, len, result);
	}
}

CoplandFw *copland_fw_new(int (*memory)(void *, uint32_t, void *, size_t, int), void (*irq_fn)(void *, int),
                          uint64_t (*clock)(void *), void *opaque)
{
	CoplandFw *fw = new CoplandFw;
	fw->has_bus = fw->has_test = false;
	fw->clock_ns = clock;
	fw->irq = irq_fn;
	fw->opaque = opaque;
	fw->ohci.Bind(memory, opaque, irq, fw, clock_ns, fw);
	const char *n = getenv("COPLAND_FW_TRACE");
	if (n && (trace_left = (unsigned)strtoul(n, NULL, 10)))
		fw->ohci.SetTrace(trace);
	return fw;
}

void copland_fw_free(CoplandFw *fw)
{
	delete fw;
}

int copland_fw_open_disk(CoplandFw *fw, const char *path, int writable)
{
	return fw->disk.Open(path, writable) ? 0 : -1;
}

void copland_fw_open_bus(CoplandFw *fw, const char *path, unsigned delay_ms)
{
	fw->bus.Configure(path, delay_ms);
	fw->has_bus = true;
}

void copland_fw_test_audio(CoplandFw *fw)
{
	fw->has_test = true;
}

void copland_fw_reset(CoplandFw *fw)
{
	fw->ohci.PowerOn();
	if (fw->disk.blocks())
		fw->ohci.Attach(&fw->disk);
	else if (fw->has_test)
		fw->ohci.Attach(&fw->test);
	else if (fw->bus.Present())
		fw->ohci.Attach(&fw->bus);
}

uint32_t copland_fw_read(CoplandFw *fw, uint32_t offset) { return fw->ohci.ReadReg(offset); }

void copland_fw_write(CoplandFw *fw, uint32_t offset, uint32_t value) { fw->ohci.WriteReg(offset, value); }

int copland_fw_tick(CoplandFw *fw)
{
	if (fw->has_bus)
		switch (fw->bus.Service()) {
		case FwLinuxNode::NONE: break;
		case FwLinuxNode::UNPLUGGED: fw->ohci.Attach(0); break;
		default: fw->ohci.Attach(&fw->bus); break;
		}
	fw->ohci.Tick();
	if (fw->has_bus)
		fw->bus.Flush();
	return fw->ohci.ReadReg(0x50) >> 17 & 1;        // HCControl.linkEnable
}
