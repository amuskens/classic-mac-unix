/*
 * printconf.h - the printing configuration and the print service's
 * client protocol, for the Printers control panel (docs/printing-spec.md
 * sections 3.1 and 3.2). No drawing and no privileges: the desktop server
 * writes /etc/macprint/printers.conf for administrators only after
 * printconf_parse() accepts the text, and reads and writes ~/.macprint
 * as the session user.
 *
 * printers.conf:
 *   printer NAME KIND ADDRESS     KIND = pdf, ipp, socket or lpd
 *   default NAME
 *   appletalk "NBP NAME" PRINTER
 * Names with spaces are quoted. '#' starts a comment line.
 */
#ifndef DESK_PRINTCONF_H
#define DESK_PRINTCONF_H
#include <stdint.h>

#define PRINTERS_CONF "/etc/macprint/printers.conf"
#define MACPRINT_SOCKET "/run/macprint/socket"
#define PC_PRINTERS 16
#define PC_APPLETALK 8
#define PC_NAME 32		/* printer names: 1-31 bytes */
#define PC_NBP 33		/* AppleTalk (NBP) object names: 1-32 bytes */
#define PC_ADDRESS 128
#define PC_PATH 256

enum { PK_PDF, PK_IPP, PK_SOCKET, PK_LPD, PK_KINDS };
extern const char *const printconf_kinds[PK_KINDS];	/* "pdf", "ipp", ... */

typedef struct {
	char name[PC_NAME];
	int kind;
	char address[PC_ADDRESS];
} PrintPrinter;

typedef struct {
	char name[PC_NBP];
	char printer[PC_NAME];
} PrintAppleTalk;

typedef struct {
	PrintPrinter printers[PC_PRINTERS];
	int count;
	char def[PC_NAME];		/* "" = none */
	PrintAppleTalk appletalk[PC_APPLETALK];
	int nappletalk;
} PrintConf;

/* The configuration of a new system: the PDF printer, as the default. */
void printconf_defaults(PrintConf *c);
/* Strict: 0 if every line is valid, else the number of the first bad
 * line (c is then partly filled). References are checked too: the
 * default and every AppleTalk printer must exist, names are unique. */
int printconf_parse(PrintConf *c, const char *text);
/* Returns the length, or -1 if size is too small. */
int printconf_format(const PrintConf *c, char *out, int size);

/* Validation, also used by the panel while typing. */
int printconf_name_ok(const char *name);
int printconf_nbp_ok(const char *name);
int printconf_address_ok(int kind, const char *address);
int printconf_find(const PrintConf *c, const char *name);	/* index or -1 */
/* Add or replace a network printer. 0, or -1 if invalid or full. */
int printconf_add(PrintConf *c, const char *name, int kind, const char *address);
/* Remove a printer and the AppleTalk names that print to it. The PDF
 * printer stays. If it was the default, the PDF printer becomes it. */
int printconf_remove(PrintConf *c, const char *name);
/* The AppleTalk name of a printer ("" if none); setting "" removes it. */
const char *printconf_appletalk(const PrintConf *c, const char *printer);
int printconf_set_appletalk(PrintConf *c, const char *printer, const char *nbp);

/* ~/.macprint: pdf_folder PATH and open_pdf 0|1. Other lines are kept. */
typedef struct {
	char folder[PC_PATH];
	int open_pdf;
	char other[512];		/* unknown lines, written back unchanged */
} PrintUser;
void printconf_user_defaults(PrintUser *u, const char *home);
void printconf_user_parse(PrintUser *u, const char *text);
int printconf_user_format(const PrintUser *u, char *out, int size);
/* An absolute path without control characters or "..". */
int printconf_folder_ok(const char *path);

/* ---------------------------------------------------- macprintd client
 * SOCK_SEQPACKET packets: a 4-byte ASCII type, a native uint32_t length
 * of the body that follows, then the body. */
typedef struct {
	char type[4];
	uint32_t len;
} MpHeader;
/* ITEM body: one job. Strings are NUL-padded. */
typedef struct {
	uint32_t id, uid, state, pages;
	char name[64];
	char printer[32];
} MpItem;
/* ITEM states, as in print/macprint_proto.h (MP_STATE_*): the client is
 * still sending, waiting in the queue, printing, failed (listed for ten
 * minutes; CNCL removes it). */
enum { MP_SENDING, MP_WAITING, MP_PRINTING, MP_FAILED };
#define MP_JOBS 32
const char *printconf_state(uint32_t state);
/* Send LIST and collect the ITEM answers until END. The socket should
 * have a receive timeout. Returns the number of jobs, or -1. */
int printconf_list(int fd, MpItem *jobs, int max);
/* Send CNCL. 0 when the service answers OK (or closes without ERR
 * after the packet went out), -1 on ERR or failure. */
int printconf_cancel(int fd, uint32_t id);
#endif
