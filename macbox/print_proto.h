/*
 * print_proto.h - the ".LinuxPrint" driver that macbox installs in the Mac
 * (basilisk/print_macbox.cpp) and the PDF Printer driver calls
 * (tools/pdfprinter/). Plain C, no includes: the 68k code uses it too.
 * docs/pdf-printer.md describes the whole path.
 *
 * Control calls (PBControlSync on ".LinuxPrint"), csParam offsets in bytes:
 *
 *   PRN_CS_JOB     +0 ptr to a PrnJob block, +4 its length (PRN_JOB_LEN).
 *                  Starts a job (an open one is abandoned first).
 *   PRN_CS_PAGE    +0 ptr to a whole PICT (no 512-byte file header),
 *                  +4 its length. Sent as one page.
 *   PRN_CS_END     ends the job; out: +8 the service's job id.
 *   PRN_CS_ABORT   abandons the job.
 *   PRN_CS_ERRTEXT +0 ptr to a buffer, +4 its size (>= 2): the text of the
 *                  last error as a Pascal string (MacRoman), for an alert.
 *   PRN_CS_HELLO   out: +8 PRN_SIG, +12 PRN_VERSION.
 *
 * All multi-byte fields are big-endian (the Mac's order).
 */
#ifndef PRINT_PROTO_H
#define PRINT_PROTO_H

#define PRN_DRIVER_NAME "\013.LinuxPrint"	/* Pascal string, for OpenDriver */

#define PRN_CS_JOB      128
#define PRN_CS_PAGE     129
#define PRN_CS_END      130
#define PRN_CS_ABORT    131
#define PRN_CS_ERRTEXT  132
#define PRN_CS_HELLO    133

#define PRN_SIG         0x4D425052	/* 'MBPR' */
#define PRN_VERSION     1

/* PrnJob: the JOB fields of docs/printing-spec.md 3.1 with Mac strings
   (MacRoman, NUL-terminated); macbox converts them to UTF-8.
     +0  kind (1 = PICT pages)     +4  pages_hint (0 = unknown)
     +8  page width, points        +12 page height, points
     +16 name[64]  +80 app[32]  +112 printer[32] (empty = the PDF printer) */
#define PRN_JOB_LEN     144

/* Errors (OSErr). The text for an alert comes from PRN_CS_ERRTEXT. */
#define PRN_E_PARAM     (-50)	/* paramErr: a bad pointer, length or field */
#define PRN_E_NOSERVICE (-28)	/* notOpenErr: macprintd cannot be reached */
#define PRN_E_IO        (-36)	/* ioErr: sending failed, the job is gone */
#define PRN_E_REFUSED   (-27)	/* the service answered ERR */
#define PRN_E_NOJOB     (-1)	/* qErr: PAGE or END without a JOB */
#define PRN_E_LIMIT     (-108)	/* memFullErr: over 64 MB or 500 pages */

#endif
