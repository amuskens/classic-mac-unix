/*
 * pty.c - Mac side of the .LinuxPTY driver. The csParam layout is
 * documented at the top of macbox/basilisk/pty_macbox.cpp.
 */
#include <Devices.h>
#include <Files.h>
#include <string.h>
#include "pty.h"

enum {
    kOpenSession = 200, kWrite, kSetSize, kSignal, kCloseSession, kCloseOwner,
    kRead = 210, kInfo, kVersion
};

static short gRefNum;

/* byte offsets into csParam */
static void W16(CntrlParam *p, int off, unsigned short v) { p->csParam[off / 2] = (short)v; }
static void W32(CntrlParam *p, int off, unsigned long v)
{
    p->csParam[off / 2] = (short)(v >> 16);
    p->csParam[off / 2 + 1] = (short)(v & 0xFFFF);
}
static unsigned short R16(CntrlParam *p, int off) { return (unsigned short)p->csParam[off / 2]; }
static unsigned long R32(CntrlParam *p, int off)
{
    return ((unsigned long)(unsigned short)p->csParam[off / 2] << 16) | (unsigned short)p->csParam[off / 2 + 1];
}

static OSErr call(CntrlParam *p, short code, Boolean status)
{
    p->ioCompletion = NULL;
    p->ioCRefNum = gRefNum;
    p->csCode = code;
    return status ? PBStatusSync((ParmBlkPtr)p) : PBControlSync((ParmBlkPtr)p);
}

OSErr Pty_Init(void)
{
    ParamBlockRec pb;
    CntrlParam cp;
    OSErr err;

    memset(&pb, 0, sizeof pb);
    pb.ioParam.ioNamePtr = (StringPtr)"\p.LinuxPTY";
    pb.ioParam.ioPermssn = 0;   /* fsCurPerm */
    err = PBOpenSync(&pb);
    if (err != noErr) return err;
    gRefNum = pb.ioParam.ioRefNum;

    memset(&cp, 0, sizeof cp);
    err = call(&cp, kVersion, true);
    if (err != noErr) return err;
    if (R32(&cp, 10) != 'LPT1') return -1;  /* something else with that name */
    return noErr;
}

short Pty_RefNum(void) { return gRefNum; }

OSErr Pty_NewSession(short rows, short cols, long owner, short *sid, long *pid)
{
    CntrlParam cp;
    OSErr err;
    memset(&cp, 0, sizeof cp);
    W16(&cp, 2, rows);
    W16(&cp, 4, cols);
    W32(&cp, 6, owner);
    err = call(&cp, kOpenSession, false);
    if (err == noErr) {
        *sid = (short)R16(&cp, 0);
        *pid = (long)R32(&cp, 18);
    }
    return err;
}

long Pty_Write(short sid, const void *buf, long len)
{
    CntrlParam cp;
    OSErr err;
    memset(&cp, 0, sizeof cp);
    W16(&cp, 0, sid);
    W32(&cp, 2, (unsigned long)buf);
    W32(&cp, 6, len);
    err = call(&cp, kWrite, false);
    if (err != noErr) return err;
    return (long)R32(&cp, 10);
}

long Pty_Read(short sid, void *buf, long max, unsigned short *flags)
{
    CntrlParam cp;
    OSErr err;
    memset(&cp, 0, sizeof cp);
    W16(&cp, 0, sid);
    W32(&cp, 2, (unsigned long)buf);
    W32(&cp, 6, max);
    err = call(&cp, kRead, true);
    if (err != noErr) return err;
    *flags = R16(&cp, 14);
    return (long)R32(&cp, 10);
}

OSErr Pty_SetSize(short sid, short rows, short cols)
{
    CntrlParam cp;
    memset(&cp, 0, sizeof cp);
    W16(&cp, 0, sid);
    W16(&cp, 2, rows);
    W16(&cp, 4, cols);
    return call(&cp, kSetSize, false);
}

OSErr Pty_Signal(short sid, short sig)
{
    CntrlParam cp;
    memset(&cp, 0, sizeof cp);
    W16(&cp, 0, sid);
    W16(&cp, 2, sig);
    return call(&cp, kSignal, false);
}

OSErr Pty_CloseSession(short sid)
{
    CntrlParam cp;
    memset(&cp, 0, sizeof cp);
    W16(&cp, 0, sid);
    return call(&cp, kCloseSession, false);
}

OSErr Pty_CloseOwner(long owner)
{
    CntrlParam cp;
    memset(&cp, 0, sizeof cp);
    W32(&cp, 6, owner);
    return call(&cp, kCloseOwner, false);
}
