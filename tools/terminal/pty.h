/*
 * pty.h - Mac side of the .LinuxPTY driver (macbox/basilisk/pty_macbox.cpp).
 * All calls are synchronous and return at once.
 */
#ifndef PTY_H
#define PTY_H

#include <MacTypes.h>

#define kPtyExited 1    /* the shell has exited */
#define kPtyEOF    2    /* ... and all of its output has been read */

OSErr Pty_Init(void);                                   /* open the driver; noErr if macbox has it */
OSErr Pty_NewSession(short rows, short cols, long owner, short *sid, long *pid);
long  Pty_Write(short sid, const void *buf, long len);  /* bytes taken, or < 0 error */
long  Pty_Read(short sid, void *buf, long max, unsigned short *flags);  /* bytes read, or < 0 */
OSErr Pty_SetSize(short sid, short rows, short cols);
OSErr Pty_Signal(short sid, short sig);
OSErr Pty_CloseSession(short sid);
OSErr Pty_CloseOwner(long owner);
short Pty_RefNum(void);

#endif
