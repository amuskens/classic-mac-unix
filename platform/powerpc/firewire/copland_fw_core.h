/*
 * copland_fw_core.h - the FireWire controller and disk for C callers
 *
 * One caller at a time: QEMU's global lock is held for every call.
 *
 * Part of Copland OS (GPL v2 or later).
 */

#ifndef COPLAND_FW_CORE_H
#define COPLAND_FW_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define COPLAND_FW_VENDOR 0x104c
#define COPLAND_FW_DEVICE 0x8020
#define COPLAND_FW_REGS   0x1000

typedef struct CoplandFw CoplandFw;

/* memory: 0 if all of it was moved */
CoplandFw *copland_fw_new(int (*memory)(void *, uint32_t, void *, size_t, int),
                          void (*irq)(void *, int),
                          uint64_t (*clock_ns)(void *), void *opaque);
void copland_fw_free(CoplandFw *fw);
int copland_fw_open_disk(CoplandFw *fw, const char *path, int writable);
/* a device on this computer's own FireWire bus: /dev/fwN, or "auto" */
void copland_fw_open_bus(CoplandFw *fw, const char *path, unsigned delay_ms);
/* a stand-in for an audio interface, to test with */
void copland_fw_test_audio(CoplandFw *fw);
void copland_fw_reset(CoplandFw *fw);
uint32_t copland_fw_read(CoplandFw *fw, uint32_t offset);
void copland_fw_write(CoplandFw *fw, uint32_t offset, uint32_t value);
int copland_fw_tick(CoplandFw *fw);     /* 1 while the link is on */

#ifdef __cplusplus
}
#endif

#endif
