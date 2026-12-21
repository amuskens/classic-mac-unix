/*
 * The macprintd socket protocol (docs/printing-spec.md 3.1, docs/printing.md).
 * Plain C, shared by the daemon, the macprint CLI, macbox (the PDF Printer),
 * papd (AppleTalk) and the Printers control panel.
 *
 * Every packet on the SOCK_SEQPACKET socket starts with this header:
 *   type  four ASCII characters in this byte order ("JOB ", "PAGE", ...);
 *         on the big-endian m68k that is also the uint32_t 'JOB '
 *   len   length of the body that follows the header, native byte order.
 *         For PAGE, bit 31 marks a continuation of the previous PAGE.
 *         (The daemon also accepts len = whole packet including the header.)
 * Packets are at most MP_MAX_PACKET bytes including the header.
 */
#ifndef MACPRINT_PROTO_H
#define MACPRINT_PROTO_H

#include <stdint.h>

#define MP_SOCKET_PATH  "/run/macprint/socket"
#define MP_MAX_PACKET   65536u          /* header + body */
#define MP_DATA_MAX     61440u          /* DATA body (60 KB) */
#define MP_CONT         0x80000000u     /* PAGE: continuation of the last page */

#define MP_KIND_PICT    1u              /* PAGE packets, one PICT per page */
#define MP_KIND_PS      2u              /* DATA packets, PostScript */
#define MP_KIND_PDF     3u              /* DATA packets, PDF */

#define MP_LIMIT_JOB_BYTES   (64u << 20)
#define MP_LIMIT_PAGES       500u
#define MP_LIMIT_USER_JOBS   8u

/* ITEM state */
#define MP_STATE_RECEIVING 0u           /* the client is still sending */
#define MP_STATE_QUEUED    1u
#define MP_STATE_PRINTING  2u           /* converting or sending */
#define MP_STATE_FAILED    3u           /* kept for 10 minutes, then dropped */

struct mp_hdr {
    char     type[4];
    uint32_t len;
};

/* "JOB " body (144 bytes). Strings are NUL-padded; a string that fills the
 * field needs no NUL. MacRoman or UTF-8 (the daemon converts to UTF-8). */
struct mp_job {
    uint32_t kind;          /* MP_KIND_* */
    uint32_t pages_hint;    /* 0 = unknown */
    int32_t  page_w;        /* points (1/72 inch); 0 = the PICT frame */
    int32_t  page_h;
    char     name[64];      /* document name: the PDF's file name and title */
    char     app[32];       /* application, the PDF's Creator */
    char     printer[32];   /* "" = default for the kind */
};

/* "ITEM" body (112 bytes), answer to LIST. name and printer are UTF-8. */
struct mp_item {
    uint32_t id;
    uint32_t uid;
    uint32_t state;         /* MP_STATE_* */
    uint32_t pages;
    char     name[64];
    char     printer[32];
};

/* "OK  " body: uint32_t job id (END, CNCL).
 * "ERR " body: UTF-8 message, NUL-terminated, the NUL counted in len.
 * "CNCL" body: uint32_t job id.
 * "LIST", "ABRT", and the daemon's closing "END " after ITEMs: empty body. */

#endif
