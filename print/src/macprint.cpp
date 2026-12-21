// macprint: the command line client of macprintd (docs/printing.md)
//   macprint list
//   macprint cancel ID
//   macprint send [-P printer] [-J name] [-s WxH] FILE|-   (PDF, PostScript or PICT)
//   macprint pict2pdf IN.pict OUT.pdf [WxH]                 (local conversion)
#include "../macprint_proto.h"
#include "convert.h"
#include "pict.h"
#include "util.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

namespace {

const char* sock_path()
{
    const char* e = getenv("MACPRINT_SOCKET");
    return e && *e ? e : MP_SOCKET_PATH;
}

int connect_daemon()
{
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    const char* p = sock_path();
    if (strlen(p) >= sizeof sa.sun_path) { fprintf(stderr, "macprint: socket path too long\n"); return -1; }
    strcpy(sa.sun_path, p);
    int fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
    if (fd < 0 || connect(fd, (struct sockaddr*)&sa, sizeof sa)) {
        fprintf(stderr, "macprint: cannot reach the print service at %s: %s\n", p, strerror(errno));
        if (fd >= 0) close(fd);
        return -1;
    }
    return fd;
}

bool send_pkt(int fd, const char* type, uint32_t len, const void* body, size_t n)
{
    static uint8_t b[MP_MAX_PACKET];
    if (n + 8 > sizeof b) return false;
    struct mp_hdr h;
    memcpy(h.type, type, 4);
    h.len = len;
    memcpy(b, &h, 8);
    if (n) memcpy(b + 8, body, n);
    for (;;) {
        ssize_t w = send(fd, b, n + 8, MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) continue;
        if (w != (ssize_t)(n + 8)) { fprintf(stderr, "macprint: send: %s\n", strerror(errno)); return false; }
        return true;
    }
}

// Receives one packet; returns the body length or -1
long recv_pkt(int fd, char* type, uint8_t* body, size_t max)
{
    static uint8_t b[MP_MAX_PACKET + 16];
    ssize_t n;
    do n = recv(fd, b, sizeof b, 0); while (n < 0 && errno == EINTR);
    if (n < 8) {
        fprintf(stderr, "macprint: the print service closed the connection\n");
        return -1;
    }
    memcpy(type, b, 4);
    type[4] = 0;
    size_t bl = (size_t)n - 8;
    if (bl > max) bl = max;
    memcpy(body, b + 8, bl);
    return (long)bl;
}

// OK -> id, ERR -> message on stderr
bool answer(int fd, uint32_t* id)
{
    char type[5];
    uint8_t body[512];
    long n = recv_pkt(fd, type, body, sizeof body - 1);
    if (n < 0) return false;
    if (!strcmp(type, "OK  ") && n >= 4) {
        memcpy(id, body, 4);
        return true;
    }
    body[n] = 0;
    fprintf(stderr, "macprint: %s\n", !strcmp(type, "ERR ") ? (char*)body : "unexpected answer");
    return false;
}

const char* user_name(unsigned uid, char* buf, size_t n)
{
    PwEnt pw;
    if (mp_getpw_uid("/etc/passwd", uid, &pw)) snprintf(buf, n, "%s", pw.name);
    else snprintf(buf, n, "%u", uid);
    return buf;
}

int cmd_list()
{
    int fd = connect_daemon();
    if (fd < 0) return 1;
    if (!send_pkt(fd, "LIST", 0, 0, 0)) return 1;
    static const char* const states[] = { "receiving", "queued", "printing", "failed" };
    int n = 0;
    for (;;) {
        char type[5];
        uint8_t body[512];
        long len = recv_pkt(fd, type, body, sizeof body);
        if (len < 0) return 1;
        if (!strcmp(type, "END ")) break;
        if (strcmp(type, "ITEM") || len < (long)sizeof(struct mp_item)) continue;
        struct mp_item it;
        memcpy(&it, body, sizeof it);
        it.name[sizeof it.name - 1] = 0;
        it.printer[sizeof it.printer - 1] = 0;
        if (!n++) printf("%-6s %-10s %-9s %5s  %-16s %s\n", "ID", "USER", "STATE", "PAGES", "PRINTER", "NAME");
        char u[40];
        printf("%-6u %-10s %-9s %5u  %-16s %s\n", it.id, user_name(it.uid, u, sizeof u),
               it.state < 4 ? states[it.state] : "?", it.pages, it.printer, it.name);
    }
    if (!n) printf("no print jobs\n");
    close(fd);
    return 0;
}

int cmd_cancel(const char* arg)
{
    char* e;
    unsigned long id = strtoul(arg, &e, 10);
    if (*e || !id || id > 0xFFFFFFFFul) { fprintf(stderr, "macprint: bad job id %s\n", arg); return 2; }
    int fd = connect_daemon();
    if (fd < 0) return 1;
    uint32_t v = (uint32_t)id, got;
    if (!send_pkt(fd, "CNCL", 4, &v, 4) || !answer(fd, &got)) return 1;
    printf("job %u cancelled\n", got);
    close(fd);
    return 0;
}

bool read_all(int fd, Buf* b)
{
    uint8_t t[65536];
    for (;;) {
        ssize_t r = read(fd, t, sizeof t);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) return false;
        if (r == 0) return !b->err;
        buf_put(b, t, (size_t)r);
        if (b->err) return false;
    }
}

int cmd_send(int argc, char** argv)
{
    const char* printer = "";
    const char* name = 0;
    int pw = 0, ph = 0;
    int i = 0;
    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (!strcmp(argv[i], "-P") && i + 1 < argc) printer = argv[++i];
        else if (!strcmp(argv[i], "-J") && i + 1 < argc) name = argv[++i];
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &pw, &ph) != 2) { fprintf(stderr, "macprint: -s WxH in points\n"); return 2; }
        } else { fprintf(stderr, "macprint: unknown option %s\n", argv[i]); return 2; }
    }
    if (i + 1 != argc) { fprintf(stderr, "usage: macprint send [-P printer] [-J name] [-s WxH] FILE\n"); return 2; }
    const char* file = argv[i];
    int in = strcmp(file, "-") ? open(file, O_RDONLY) : 0;
    if (in < 0) { fprintf(stderr, "macprint: %s: %s\n", file, strerror(errno)); return 1; }
    // the first packet's worth decides the kind; the rest is streamed
    static uint8_t buf[MP_MAX_PACKET];
    size_t have = 0;
    for (;;) {
        ssize_t r = read(in, buf + have, sizeof buf - 8 - have);
        if (r < 0 && errno == EINTR) continue;
        if (r < 0) { fprintf(stderr, "macprint: %s: %s\n", file, strerror(errno)); return 1; }
        if (r == 0) break;
        have += (size_t)r;
        if (have >= 1024) break;
    }
    uint32_t kind;
    size_t start = 0;
    PictInfo pi;
    if (have >= 5 && !memcmp(buf, "%PDF-", 5)) kind = MP_KIND_PDF;
    else if (have >= 2 && !memcmp(buf, "%!", 2)) kind = MP_KIND_PS;
    else if (pict_probe(buf, have, &pi)) { kind = MP_KIND_PICT; start = pi.start; }
    else { fprintf(stderr, "macprint: %s is not a PDF, PostScript or PICT file\n", file); return 1; }
    struct mp_job jb;
    memset(&jb, 0, sizeof jb);
    jb.kind = kind;
    jb.pages_hint = kind == MP_KIND_PICT ? 1 : 0;
    jb.page_w = pw;
    jb.page_h = ph;
    if (!name) {
        const char* sl = strrchr(file, '/');
        name = sl ? sl + 1 : file;
    }
    strncpy(jb.name, name, sizeof jb.name);
    strncpy(jb.app, "macprint", sizeof jb.app);
    strncpy(jb.printer, printer, sizeof jb.printer);
    int fd = connect_daemon();
    if (fd < 0) return 1;
    if (!send_pkt(fd, "JOB ", sizeof jb, &jb, sizeof jb)) return 1;
    // a PICT file's 512-byte header is not part of the picture
    memmove(buf, buf + start, have - start);
    have -= start;
    size_t chunk = kind == MP_KIND_PICT ? MP_MAX_PACKET - 8 : MP_DATA_MAX;
    unsigned long total = 0;
    bool first = true, eof = false;
    while (!eof || have) {
        while (!eof && have < chunk) {
            ssize_t r = read(in, buf + have, chunk - have);
            if (r < 0 && errno == EINTR) continue;
            if (r < 0) { fprintf(stderr, "macprint: %s: %s\n", file, strerror(errno)); return 1; }
            if (r == 0) eof = true;
            have += r > 0 ? (size_t)r : 0;
        }
        size_t k = have < chunk ? have : chunk;
        if (!k && !first) break;
        uint32_t len = (uint32_t)k;
        if (kind == MP_KIND_PICT && !first) len |= MP_CONT;
        if (!send_pkt(fd, kind == MP_KIND_PICT ? "PAGE" : "DATA", len, buf, k)) return 1;
        memmove(buf, buf + k, have - k);
        have -= k;
        total += k;
        first = false;
        if (total > MP_LIMIT_JOB_BYTES) { fprintf(stderr, "macprint: %s is larger than 64 MB\n", file); return 1; }
    }
    if (in) close(in);
    uint32_t id;
    if (!send_pkt(fd, "END ", 0, 0, 0) || !answer(fd, &id)) return 1;
    printf("job %u queued\n", id);
    close(fd);
    return 0;
}

int cmd_pict2pdf(int argc, char** argv)
{
    if (argc < 2) { fprintf(stderr, "usage: macprint pict2pdf IN.pict OUT.pdf [WxH]\n"); return 2; }
    int pw = 0, ph = 0;
    if (argc > 2 && sscanf(argv[2], "%dx%d", &pw, &ph) != 2) { fprintf(stderr, "macprint: size WxH in points\n"); return 2; }
    int in = open(argv[0], O_RDONLY);
    Buf d;
    buf_init(&d, MP_LIMIT_JOB_BYTES);
    if (in < 0 || !read_all(in, &d)) { fprintf(stderr, "macprint: %s: cannot read it\n", argv[0]); return 1; }
    close(in);
    int out = open(argv[1], O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) { fprintf(stderr, "macprint: %s: %s\n", argv[1], strerror(errno)); return 1; }
    size_t offs[2] = { 0, d.n };
    char note[600];
    const char* s = strrchr(argv[0], '/');
    bool ok = convert_picts(out, d.p, offs, 1, pw, ph, s ? s + 1 : argv[0], "macprint", (long)time(0), note, sizeof note);
    if (close(out)) ok = false;
    if (note[0]) fprintf(stderr, "macprint: %s\n", note);
    buf_free(&d);
    return ok ? 0 : 1;
}

int usage()
{
    fprintf(stderr,
            "usage: macprint list\n"
            "       macprint cancel ID\n"
            "       macprint send [-P printer] [-J name] [-s WxH] FILE   (PDF, PostScript or PICT)\n"
            "       macprint pict2pdf IN.pict OUT.pdf [WxH]\n");
    return 2;
}

} // namespace

int macprint_main(int argc, char** argv)
{
    if (argc < 2) return usage();
    const char* c = argv[1];
    if (!strcmp(c, "list") && argc == 2) return cmd_list();
    if (!strcmp(c, "cancel") && argc == 3) return cmd_cancel(argv[2]);
    if (!strcmp(c, "send")) return cmd_send(argc - 2, argv + 2);
    if (!strcmp(c, "pict2pdf")) return cmd_pict2pdf(argc - 2, argv + 2);
    return usage();
}
