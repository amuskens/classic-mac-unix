// Sending a print file to a network printer: raw TCP (port 9100),
// LPD (RFC 1179) and IPP/1.1 Print-Job over plain HTTP/1.1.
#ifndef MP_NETPRINT_H
#define MP_NETPRINT_H

#include "conf.h"

#include <stdint.h>

struct NetJob {
    int fd;                 // the document, read from offset 0
    unsigned long size;
    uint32_t id;
    const char* user;       // requesting user name
    const char* name;       // job name (UTF-8)
    const char* format;     // MIME type: application/pdf, application/postscript
};

// Returns true when the printer took the whole job
bool net_send(PrinterKind kind, const char* addr, const NetJob* j, char* err, size_t errsz);

#endif
