#include "netprint.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

enum { CONNECT_TIMEOUT_MS = 30000, IO_TIMEOUT_S = 120 };

static int tcp_connect(const Url* u, char* err, size_t errsz)
{
    struct addrinfo hints, *res = 0;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    int g = getaddrinfo(u->host, u->port, &hints, &res);
    if (g || !res) {
        snprintf(err, errsz, "cannot find %s: %s", u->host, gai_strerror(g));
        return -1;
    }
    int fd = -1;
    int last = 0;
    for (struct addrinfo* a = res; a && fd < 0; a = a->ai_next) {
        fd = socket(a->ai_family, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd < 0) { last = errno; continue; }
        int fl = fcntl(fd, F_GETFL);
        fcntl(fd, F_SETFL, fl | O_NONBLOCK);
        int r = connect(fd, a->ai_addr, a->ai_addrlen);
        if (r < 0 && errno == EINPROGRESS) {
            struct pollfd p = { fd, POLLOUT, 0 };
            int pr;
            do pr = poll(&p, 1, CONNECT_TIMEOUT_MS); while (pr < 0 && errno == EINTR);
            if (pr == 0) { r = -1; errno = ETIMEDOUT; }
            else {
                int e = 0;
                socklen_t el = sizeof e;
                getsockopt(fd, SOL_SOCKET, SO_ERROR, &e, &el);
                r = e ? -1 : 0;
                if (e) errno = e;
            }
        }
        if (r < 0) {
            last = errno;
            close(fd);
            fd = -1;
            continue;
        }
        fcntl(fd, F_SETFL, fl);
        struct timeval tv = { IO_TIMEOUT_S, 0 };
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    }
    freeaddrinfo(res);
    if (fd < 0) snprintf(err, errsz, "cannot connect to %s port %s: %s", u->host, u->port, strerror(last));
    return fd;
}

static bool send_all(int s, const void* p, size_t n)
{
    const uint8_t* b = (const uint8_t*)p;
    while (n) {
        ssize_t w = send(s, b, n, MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return false;
        b += w;
        n -= (size_t)w;
    }
    return true;
}

static bool send_str(int s, const char* str) { return send_all(s, str, strlen(str)); }

// The document, from the start of its file
static bool send_doc(int s, const NetJob* j, char* err, size_t errsz)
{
    static uint8_t buf[16384];
    unsigned long left = j->size;
    off_t at = 0;
    while (left) {
        size_t k = left < sizeof buf ? left : sizeof buf;
        ssize_t r = pread(j->fd, buf, k, at);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) { snprintf(err, errsz, "cannot read the spool file"); return false; }
        if (!send_all(s, buf, (size_t)r)) {
            snprintf(err, errsz, "printer stopped taking data: %s", strerror(errno));
            return false;
        }
        at += r;
        left -= (unsigned long)r;
    }
    return true;
}

static bool recv_byte(int s, uint8_t* b)
{
    for (;;) {
        ssize_t r = recv(s, b, 1, 0);
        if (r < 0 && errno == EINTR) continue;
        return r == 1;
    }
}

// Printable ASCII only, at most max bytes (LPD control file fields)
static void lpd_field(const char* in, char* out, size_t max)
{
    size_t o = 0;
    for (const unsigned char* p = (const unsigned char*)in; *p && o < max; p++)
        out[o++] = (*p > ' ' && *p < 0x7F) ? (char)*p : (*p == ' ' ? ' ' : '_');
    out[o] = 0;
    if (!o) strcpy(out, "x");
}

static bool raw_socket(const char* addr, const NetJob* j, char* err, size_t errsz)
{
    Url u;
    if (!url_parse(addr, "9100", &u, err, errsz)) return false;
    int s = tcp_connect(&u, err, errsz);
    if (s < 0) return false;
    bool ok = send_doc(s, j, err, errsz);
    if (ok) {
        shutdown(s, SHUT_WR);
        // let the printer close first; whatever it says is discarded
        char t[512];
        struct timeval tv = { 30, 0 };
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        while (recv(s, t, sizeof t, 0) > 0) {}
    }
    close(s);
    return ok;
}

static bool lpd(const char* addr, const NetJob* j, char* err, size_t errsz)
{
    Url u;
    if (!url_parse(addr, "515", &u, err, errsz)) return false;
    char queue[100];
    lpd_field(u.path[0] == '/' ? u.path + 1 : u.path, queue, 99);
    if (!strcmp(queue, "x") && u.path[1] == 0) {
        snprintf(err, errsz, "%s: no queue name (lpd://host/queue)", addr);
        return false;
    }
    char host[32], user[32], name[100];
    char hn[256] = "copland";
    gethostname(hn, sizeof hn - 1);
    lpd_field(hn, host, 31);
    lpd_field(j->user, user, 31);
    lpd_field(j->name, name, 99);
    for (char* p = queue; *p; p++) if (*p == ' ') *p = '_';
    for (char* p = host; *p; p++) if (*p == ' ') *p = '_';
    for (char* p = user; *p; p++) if (*p == ' ') *p = '_';
    int s = tcp_connect(&u, err, errsz);
    if (s < 0) return false;
    char line[512], ctl[512];
    unsigned num = j->id % 1000;
    snprintf(ctl, sizeof ctl, "H%s\nP%s\nJ%s\nN%s\nldfA%03u%s\nUdfA%03u%s\n",
             host, user, name, name, num, host, num, host);
    uint8_t ack = 1;
    bool ok = false;
    snprintf(line, sizeof line, "\002%s\n", queue);
    if (!send_str(s, line) || !recv_byte(s, &ack) || ack) {
        snprintf(err, errsz, "the LPD server refused queue %s", queue);
        goto out;
    }
    snprintf(line, sizeof line, "\002%u cfA%03u%s\n", (unsigned)strlen(ctl), num, host);
    if (!send_str(s, line) || !recv_byte(s, &ack) || ack ||
        !send_all(s, ctl, strlen(ctl) + 1) || !recv_byte(s, &ack) || ack) {
        snprintf(err, errsz, "the LPD server refused the control file");
        goto out;
    }
    snprintf(line, sizeof line, "\003%lu dfA%03u%s\n", j->size, num, host);
    if (!send_str(s, line) || !recv_byte(s, &ack) || ack) {
        snprintf(err, errsz, "the LPD server refused the data file");
        goto out;
    }
    if (!send_doc(s, j, err, errsz)) goto out;
    if (!send_all(s, "", 1) || !recv_byte(s, &ack) || ack) {
        snprintf(err, errsz, "the LPD server did not accept the data");
        goto out;
    }
    ok = true;
out:
    close(s);
    return ok;
}

static void ipp_attr(Buf* b, uint8_t tag, const char* name, const char* value)
{
    size_t nl = strlen(name), vl = strlen(value);
    if (vl > 1023) vl = 1023;
    buf_putc(b, (char)tag);
    buf_putc(b, (char)(nl >> 8)); buf_putc(b, (char)nl);
    buf_put(b, name, nl);
    buf_putc(b, (char)(vl >> 8)); buf_putc(b, (char)vl);
    buf_put(b, value, vl);
}

static const char* ipp_status_name(unsigned st)
{
    switch (st) {
    case 0x0400: return "bad request";
    case 0x0401: return "forbidden";
    case 0x0402: return "authentication required";
    case 0x0403: return "not authorized";
    case 0x0404: return "not possible";
    case 0x0406: return "printer not found";
    case 0x040A: return "document format not supported";
    case 0x0500: return "printer internal error";
    case 0x0502: return "operation not supported";
    case 0x0503: return "IPP version not supported";
    case 0x0506: return "printer not accepting jobs";
    case 0x0507: return "printer busy";
    default: return "error";
    }
}

static bool ipp(const char* addr, const NetJob* j, char* err, size_t errsz)
{
    Url u;
    if (!url_parse(addr, "631", &u, err, errsz)) return false;
    bool v6 = strchr(u.host, ':') != 0;
    char hostport[300], uri[600];
    snprintf(hostport, sizeof hostport, v6 ? "[%s]:%s" : "%s:%s", u.host, u.port);
    snprintf(uri, sizeof uri, "ipp://%s%s", hostport, u.path);
    Buf req;
    buf_init(&req, 8192);
    static const uint8_t head[] = { 1, 1, 0, 2, 0, 0, 0, 1, 1 };  // 1.1 Print-Job, id 1
    buf_put(&req, head, sizeof head);
    ipp_attr(&req, 0x47, "attributes-charset", "utf-8");
    ipp_attr(&req, 0x48, "attributes-natural-language", "en");
    ipp_attr(&req, 0x45, "printer-uri", uri);
    ipp_attr(&req, 0x42, "requesting-user-name", j->user);
    ipp_attr(&req, 0x42, "job-name", j->name[0] ? j->name : "Untitled");
    ipp_attr(&req, 0x49, "document-format", j->format);
    buf_putc(&req, 3);
    if (req.err) { buf_free(&req); snprintf(err, errsz, "out of memory"); return false; }
    char http[1024];
    snprintf(http, sizeof http,
             "POST %s HTTP/1.1\r\nHost: %s\r\nContent-Type: application/ipp\r\n"
             "Content-Length: %lu\r\nConnection: close\r\nUser-Agent: Copland-macprintd\r\n\r\n",
             u.path, hostport, (unsigned long)req.n + j->size);
    int s = tcp_connect(&u, err, errsz);
    if (s < 0) { buf_free(&req); return false; }
    bool sent = send_str(s, http) && send_all(s, req.p, req.n);
    buf_free(&req);
    char serr[200] = "";
    if (sent) sent = send_doc(s, j, serr, sizeof serr);
    // read the answer even after a send error: the printer may have said why
    char resp[8192];
    size_t rn = 0;
    bool ok = false;
    for (;;) {
        if (rn == sizeof resp - 1) break;
        ssize_t r = recv(s, resp + rn, sizeof resp - 1 - rn, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        rn += (size_t)r;
        resp[rn] = 0;
        // stop once the IPP status is in
        char* body = strstr(resp, "\r\n\r\n");
        while (body && !strncmp(resp, "HTTP/1.1 100", 12)) {     // 100 Continue
            size_t skipn = (size_t)(body + 4 - resp);
            memmove(resp, resp + skipn, rn - skipn);
            rn -= skipn;
            resp[rn] = 0;
            body = strstr(resp, "\r\n\r\n");
        }
        if (body && (size_t)(body + 4 - resp) + 64 <= rn) break;
    }
    resp[rn] = 0;
    close(s);
    int code = 0;
    if (rn < 12 || strncmp(resp, "HTTP/1.", 7) || sscanf(resp + 9, "%3d", &code) != 1) {
        snprintf(err, errsz, "%s", serr[0] ? serr : "the printer did not answer");
        return false;
    }
    if (code != 200) {
        snprintf(err, errsz, "the printer answered HTTP %d%s", code,
                 code == 426 ? " (it needs ipps, which is not supported)" :
                 code == 401 ? " (it needs a password)" : "");
        return false;
    }
    char* body = strstr(resp, "\r\n\r\n");
    if (!body) { snprintf(err, errsz, "bad answer from the printer"); return false; }
    *body = 0;
    body += 4;
    size_t bl = rn - (size_t)(body - resp);
    // chunked transfer: skip the first chunk-size line
    for (char* h = strchr(resp, '\n'); h; h = strchr(h + 1, '\n'))
        if (!strncasecmp(h + 1, "transfer-encoding:", 18) && strstr(h, "chunked")) {
            char* le = (char*)memchr(body, '\n', bl);
            if (!le) { bl = 0; break; }
            bl -= (size_t)(le + 1 - body);
            body = le + 1;
            break;
        }
    if (bl < 4) { snprintf(err, errsz, "short IPP answer from the printer"); return false; }
    unsigned st = (unsigned)(uint8_t)body[2] << 8 | (uint8_t)body[3];
    if (st >= 0x0400) {
        snprintf(err, errsz, "the printer refused the job: %s (0x%04x)", ipp_status_name(st), st);
        return false;
    }
    ok = true;
    if (!sent) {
        // a success status without the whole document: do not trust it
        snprintf(err, errsz, "%s", serr[0] ? serr : "sending failed");
        ok = false;
    }
    return ok;
}

bool net_send(PrinterKind kind, const char* addr, const NetJob* j, char* err, size_t errsz)
{
    err[0] = 0;
    switch (kind) {
    case PK_SOCKET: return raw_socket(addr, j, err, errsz);
    case PK_LPD: return lpd(addr, j, err, errsz);
    case PK_IPP: return ipp(addr, j, err, errsz);
    default:
        snprintf(err, errsz, "not a network printer");
        return false;
    }
}
