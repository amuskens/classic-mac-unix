#include "conf.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <unistd.h>

const char* conf_kind_name(PrinterKind k)
{
    switch (k) {
    case PK_PDF: return "pdf";
    case PK_IPP: return "ipp";
    case PK_SOCKET: return "socket";
    default: return "lpd";
    }
}

// Splits a line into at most 4 tokens; "double quotes" group words.
static int tokens(char* line, char** tok, int max)
{
    int n = 0;
    char* p = line;
    while (*p && n < max) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p || *p == '#') break;
        if (*p == '"') {
            tok[n++] = ++p;
            while (*p && *p != '"') p++;
        } else {
            tok[n++] = p;
            while (*p && *p != ' ' && *p != '\t') p++;
        }
        if (*p) *p++ = 0;
    }
    return n;
}

static void warn_add(char* warn, size_t warnsz, int line, const char* msg)
{
    if (!warn || !warnsz) return;
    size_t n = strlen(warn);
    if (n + 64 >= warnsz) return;
    snprintf(warn + n, warnsz - n, "%sline %d: %s", n ? "; " : "", line, msg);
}

void conf_load(const char* path, Conf* c, char* warn, size_t warnsz)
{
    memset(c, 0, sizeof *c);
    c->def = -1;
    if (warn && warnsz) warn[0] = 0;
    char* text = (char*)malloc(65536 + 1);
    size_t len = 0;
    int fd = text ? open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW) : -1;
    if (fd >= 0) {
        ssize_t r;
        while (len < 65536 && ((r = read(fd, text + len, 65536 - len)) > 0 || (r < 0 && errno == EINTR)))
            if (r > 0) len += (size_t)r;
        close(fd);
    }
    if (text) text[len] = 0;
    // default/appletalk lines may name printers defined later: two passes
    char pending_default[64] = "";
    struct { char name[33]; char printer[32]; int line; } at[CONF_MAX_APPLETALK];
    int nat = 0;
    int lineno = 0;
    for (char* line = text; line && *line;) {
        char* nl = strchr(line, '\n');
        if (nl) *nl = 0;
        lineno++;
        char* tok[4];
        int nt = tokens(line, tok, 4);
        if (nt == 0) {
        } else if (!strcmp(tok[0], "printer") && nt == 4) {
            PrinterKind k;
            if (!strcmp(tok[2], "pdf")) k = PK_PDF;
            else if (!strcmp(tok[2], "ipp")) k = PK_IPP;
            else if (!strcmp(tok[2], "socket")) k = PK_SOCKET;
            else if (!strcmp(tok[2], "lpd")) k = PK_LPD;
            else { warn_add(warn, warnsz, lineno, "unknown printer kind"); goto next; }
            if (!tok[1][0] || strlen(tok[1]) >= sizeof c->p[0].name) { warn_add(warn, warnsz, lineno, "bad name"); goto next; }
            if (strlen(tok[3]) >= sizeof c->p[0].addr) { warn_add(warn, warnsz, lineno, "address too long"); goto next; }
            if (k != PK_PDF && (!strcmp(tok[3], "-") || !tok[3][0])) { warn_add(warn, warnsz, lineno, "no address"); goto next; }
            if (conf_find(c, tok[1]) >= 0) { warn_add(warn, warnsz, lineno, "duplicate name"); goto next; }
            if (c->n == CONF_MAX_PRINTERS) { warn_add(warn, warnsz, lineno, "too many printers"); goto next; }
            Printer* p = &c->p[c->n++];
            strcpy(p->name, tok[1]);
            p->kind = k;
            strcpy(p->addr, tok[3]);
        } else if (!strcmp(tok[0], "default") && nt == 2) {
            snprintf(pending_default, sizeof pending_default, "%s", tok[1]);
        } else if (!strcmp(tok[0], "appletalk") && nt == 3) {
            if (strlen(tok[1]) >= sizeof at[0].name || strlen(tok[2]) >= sizeof at[0].printer || !tok[1][0])
                warn_add(warn, warnsz, lineno, "bad appletalk line");
            else if (nat < CONF_MAX_APPLETALK) {
                strcpy(at[nat].name, tok[1]);
                strcpy(at[nat].printer, tok[2]);
                at[nat].line = lineno;
                nat++;
            }
        } else {
            warn_add(warn, warnsz, lineno, "not understood");
        }
    next:
        line = nl ? nl + 1 : 0;
    }
    free(text);
    if (conf_first(c, false) < 0 && c->n < CONF_MAX_PRINTERS) {
        Printer* p = &c->p[c->n++];
        strcpy(p->name, conf_find(c, "PDF") < 0 ? "PDF" : "PDF Printer");
        p->kind = PK_PDF;
        strcpy(p->addr, "-");
    }
    if (pending_default[0]) {
        c->def = conf_find(c, pending_default);
        if (c->def < 0) warn_add(warn, warnsz, 0, "default printer not defined");
    }
    for (int i = 0; i < nat; i++) {
        int pi = conf_find(c, at[i].printer);
        if (pi < 0) { warn_add(warn, warnsz, at[i].line, "appletalk printer not defined"); continue; }
        strcpy(c->at[c->nat].name, at[i].name);
        c->at[c->nat].printer = pi;
        c->nat++;
    }
}

int conf_find(const Conf* c, const char* name)
{
    for (int i = 0; i < c->n; i++)
        if (!strcasecmp(c->p[i].name, name)) return i;
    return -1;
}

int conf_first(const Conf* c, bool network)
{
    for (int i = 0; i < c->n; i++)
        if ((c->p[i].kind != PK_PDF) == network) return i;
    return -1;
}

void prefs_parse(const char* text, UserPrefs* u)
{
    memset(u, 0, sizeof *u);
    const char* p = text;
    while (p && *p) {
        const char* nl = strchr(p, '\n');
        size_t n = nl ? (size_t)(nl - p) : strlen(p);
        char line[600];
        if (n < sizeof line) {
            memcpy(line, p, n);
            line[n] = 0;
            char* s = line;
            while (*s == ' ' || *s == '\t') s++;
            char* e = s + strlen(s);
            while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) *--e = 0;
            if (!strncmp(s, "pdf_folder", 10) && (s[10] == ' ' || s[10] == '\t')) {
                char* v = s + 11;
                while (*v == ' ' || *v == '\t') v++;
                size_t vl = strlen(v);
                if (vl >= 2 && v[0] == '"' && v[vl - 1] == '"') { v[vl - 1] = 0; v++; }
                if (strlen(v) < sizeof u->pdf_folder) strcpy(u->pdf_folder, v);
            } else if (!strncmp(s, "open_pdf", 8) && (s[8] == ' ' || s[8] == '\t')) {
                char* v = s + 9;
                while (*v == ' ' || *v == '\t') v++;
                u->open_pdf = *v == '1';
            }
        }
        p = nl ? nl + 1 : 0;
    }
}

bool url_parse(const char* addr, const char* default_port, Url* u, char* err, size_t errsz)
{
    memset(u, 0, sizeof *u);
    const char* p = addr;
    const char* sch = strstr(p, "://");
    if (sch) {
        size_t sl = (size_t)(sch - p);
        if ((sl == 5 && !strncasecmp(p, "https", 5)) || (sl == 4 && !strncasecmp(p, "ipps", 4))) {
            snprintf(err, errsz, "%s: encrypted printing (ipps/https) is not supported", addr);
            return false;
        }
        p = sch + 3;
    }
    const char* hs = p;
    const char* he;
    if (*p == '[') {
        hs = p + 1;
        he = strchr(hs, ']');
        if (!he) { snprintf(err, errsz, "%s: bad address", addr); return false; }
        p = he + 1;
    } else {
        he = p;
        while (*he && *he != ':' && *he != '/') he++;
        p = he;
    }
    size_t hl = (size_t)(he - hs);
    if (!hl || hl >= sizeof u->host) { snprintf(err, errsz, "%s: bad host", addr); return false; }
    memcpy(u->host, hs, hl);
    for (size_t i = 0; i < hl; i++) {
        char c = u->host[i];
        if (!(c == '.' || c == '-' || c == ':' || c == '_' || (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z'))) {
            snprintf(err, errsz, "%s: bad host", addr);
            return false;
        }
    }
    if (*p == ':') {
        p++;
        const char* ps = p;
        while (*p >= '0' && *p <= '9') p++;
        size_t pl = (size_t)(p - ps);
        long v = pl ? strtol(ps, 0, 10) : 0;
        if (!pl || pl >= sizeof u->port || v < 1 || v > 65535) { snprintf(err, errsz, "%s: bad port", addr); return false; }
        memcpy(u->port, ps, pl);
    } else {
        snprintf(u->port, sizeof u->port, "%s", default_port);
    }
    if (*p && *p != '/') { snprintf(err, errsz, "%s: bad address", addr); return false; }
    if (strlen(p) >= sizeof u->path) { snprintf(err, errsz, "%s: path too long", addr); return false; }
    for (const char* q = p; *q; q++)
        if ((unsigned char)*q <= ' ' || *q == 0x7F) { snprintf(err, errsz, "%s: bad path", addr); return false; }
    strcpy(u->path, *p ? p : "/");
    return true;
}
