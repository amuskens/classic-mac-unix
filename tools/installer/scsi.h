/*
 * scsi.h - the original SCSI Manager (Inside Macintosh IV, V), declared by
 * hand: Retro68's Multiversal interfaces do not have it.
 *
 * Stage 1 of the installer reads only. SCSIWrite and SCSIWBlind are left
 * out on purpose, so that nothing in this program can send data to a disk
 * through the SCSI Manager. Stage 2 adds them together with the safety
 * rules of docs/installer.md.
 */
#ifndef CI_SCSI_H
#define CI_SCSI_H

#include <MacTypes.h>

typedef struct {
    unsigned short scOpcode;
    long scParam1;
    long scParam2;
} CISCSIInstr;                      /* 10 bytes, as the SCSI Manager wants */

enum { ciScInc = 1, ciScNoInc = 2, ciScStop = 7 };

/* _SCSIDispatch (0xA815) with the selector pushed last */
pascal OSErr CISCSIGet(void) M68K_INLINE(0x3F3C, 0x0001, 0xA815);
pascal OSErr CISCSISelect(short targetID) M68K_INLINE(0x3F3C, 0x0002, 0xA815);
pascal OSErr CISCSICmd(Ptr buffer, short count) M68K_INLINE(0x3F3C, 0x0003, 0xA815);
pascal OSErr CISCSIComplete(short *stat, short *message, unsigned long wait) M68K_INLINE(0x3F3C, 0x0004, 0xA815);
pascal OSErr CISCSIRead(Ptr tibPtr) M68K_INLINE(0x3F3C, 0x0005, 0xA815);

#endif
