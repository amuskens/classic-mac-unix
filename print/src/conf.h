// /etc/macprint/printers.conf and ~/.macprint (docs/printing-spec.md 3.2)
#ifndef MP_CONF_H
#define MP_CONF_H

#include <stddef.h>

enum PrinterKind { PK_PDF, PK_IPP, PK_SOCKET, PK_LPD };

struct Printer {
    char name[32];
    PrinterKind kind;
    char addr[256];
};

struct AppleTalkName {
    char name[33];
    int printer;        // index into Conf.p
};

enum { CONF_MAX_PRINTERS = 64, CONF_MAX_APPLETALK = 16 };

struct Conf {
    Printer p[CONF_MAX_PRINTERS];
    int n;
    int def;            // the "default" line, -1 if none
    AppleTalkName at[CONF_MAX_APPLETALK];
    int nat;
};

// Reads the file; a missing file gives the PDF printer only. There is
// always a PDF printer ("PDF" if the file names none). Bad lines are
// skipped and reported in warn (may be 0).
void conf_load(const char* path, Conf* c, char* warn, size_t warnsz);
int conf_find(const Conf* c, const char* name);     // case-insensitive; -1
int conf_first(const Conf* c, bool network);        // first PDF or network printer
const char* conf_kind_name(PrinterKind k);

struct UserPrefs {
    char pdf_folder[512];   // "" = Documents/Printed in the home folder
    bool open_pdf;
};
// Parses the text of ~/.macprint
void prefs_parse(const char* text, UserPrefs* u);

// host[:port] or [v6]:port, with an optional scheme://; path after '/'
struct Url {
    char host[256];
    char port[8];
    char path[256];
};
bool url_parse(const char* addr, const char* default_port, Url* u, char* err, size_t errsz);

#endif
