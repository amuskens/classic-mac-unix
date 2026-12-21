// Tests of macprintd on Linux: the socket protocol, limits, the PDF
// folder (names, symbolic links, ownership), and forwarding to fake raw,
// LPD and IPP printers on 127.0.0.1. Run as root (in the build container)
// it also checks the users' rights: files owned by the user, other users'
// jobs invisible, root sees all. As an ordinary user it runs macprintd
// with -T and skips those.
//   test_daemon path/to/macprintd
#include "../macprint_proto.h"
#include "pdfcheck.h"
#include "pictgen.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static int fails, checks;
#define CHECK(c, ...)                                                       \
    do {                                                                    \
        checks++;                                                           \
        if (!(c)) {                                                         \
            fails++;                                                        \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);            \
            fprintf(stderr, __VA_ARGS__);                                   \
            fputc('\n', stderr);                                            \
        }                                                                   \
    } while (0)

static char dir[256], sockp[320], spool[320], confp[320], passwdp[320], logp[320];
static bool root;
static unsigned A, B;           // two users (the same one when not root)
static char homeA[320], homeB[320];
static pid_t dpid;
static int port_raw, port_lpd, port_ipp, port_ipp_bad;
static pid_t servers[4];

static void path(char* out, const char* a, const char* b) { snprintf(out, 320, "%s/%s", a, b); }

static void write_file(const char* p, const char* text, mode_t mode = 0644)
{
    int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd < 0) { perror(p); exit(1); }
    mp_write_all(fd, text, strlen(text));
    close(fd);
}

static bool read_path(const char* p, Buf* b)
{
    int fd = open(p, O_RDONLY);
    if (fd < 0) return false;
    buf_init(b, 256 << 20);
    uint8_t t[65536];
    ssize_t r;
    while ((r = read(fd, t, sizeof t)) > 0) buf_put(b, t, (size_t)r);
    close(fd);
    return true;
}

// ---------------------------------------------------------------- client

static int conn(unsigned uid)
{
    // SO_PEERCRED records the effective ids at connect()
    if (root && uid) { setegid(uid); seteuid(uid); }
    int fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    strcpy(sa.sun_path, sockp);
    int r = connect(fd, (struct sockaddr*)&sa, sizeof sa);
    if (root && uid) { seteuid(0); setegid(0); }
    if (r) { perror("connect"); exit(1); }
    struct timeval tv = { 20, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    return fd;
}

static bool pkt(int fd, const char* type, uint32_t len, const void* body, size_t n)
{
    static uint8_t b[MP_MAX_PACKET + 64];
    struct mp_hdr h;
    memcpy(h.type, type, 4);
    h.len = len;
    memcpy(b, &h, 8);
    if (n) memcpy(b + 8, body, n);
    return send(fd, b, n + 8, MSG_NOSIGNAL) == (ssize_t)(n + 8);
}
static bool pkt(int fd, const char* type, const void* body = 0, size_t n = 0) { return pkt(fd, type, (uint32_t)n, body, n); }

// Next packet: type into t, body into b; returns body length, -1 on EOF
static long rpkt(int fd, char* t, uint8_t* b, size_t max)
{
    static uint8_t x[MP_MAX_PACKET + 64];
    ssize_t n = recv(fd, x, sizeof x, 0);
    if (n < 8) return -1;
    memcpy(t, x, 4);
    t[4] = 0;
    size_t bl = (size_t)n - 8;
    if (bl > max) bl = max;
    memcpy(b, x + 8, bl);
    return (long)bl;
}

// Reads OK/ERR: returns id for OK, 0 for ERR (message in err)
static uint32_t answer(int fd, char* err = 0, size_t errsz = 0)
{
    char t[5];
    uint8_t b[512];
    long n = rpkt(fd, t, b, sizeof b - 1);
    if (err && errsz) err[0] = 0;
    if (n < 0) { if (err) snprintf(err, errsz, "(closed)"); return 0; }
    b[n] = 0;
    if (!strcmp(t, "OK  ") && n >= 4) { uint32_t id; memcpy(&id, b, 4); return id; }
    if (err) snprintf(err, errsz, "%s", (char*)b);
    return 0;
}

static void job(int fd, uint32_t kind, const char* name, const char* printer, int pages_hint = 1)
{
    struct mp_job j;
    memset(&j, 0, sizeof j);
    j.kind = kind;
    j.pages_hint = (uint32_t)pages_hint;
    strncpy(j.name, name, sizeof j.name);
    strncpy(j.app, "test_daemon", sizeof j.app);
    strncpy(j.printer, printer, sizeof j.printer);
    pkt(fd, "JOB ", &j, sizeof j);
}

// A whole picture as one PAGE, or split into continuation packets
static void page(int fd, const Buf* pict, size_t split = 0)
{
    if (!split) { pkt(fd, "PAGE", pict->p, pict->n); return; }
    for (size_t at = 0; at < pict->n; at += split) {
        size_t k = pict->n - at < split ? pict->n - at : split;
        pkt(fd, "PAGE", (uint32_t)k | (at ? MP_CONT : 0), pict->p + at, k);
    }
}

struct Item { uint32_t id, uid, state, pages; char name[64], printer[32]; };

static int list(unsigned uid, Item* out, int max)
{
    int fd = conn(uid);
    pkt(fd, "LIST");
    int n = 0;
    for (;;) {
        char t[5];
        uint8_t b[256];
        long l = rpkt(fd, t, b, sizeof b);
        if (l < 0 || !strcmp(t, "END ")) break;
        if (!strcmp(t, "ITEM") && l >= (long)sizeof(struct mp_item) && n < max) {
            struct mp_item it;
            memcpy(&it, b, sizeof it);
            out[n].id = it.id; out[n].uid = it.uid; out[n].state = it.state; out[n].pages = it.pages;
            memcpy(out[n].name, it.name, 64); out[n].name[63] = 0;
            memcpy(out[n].printer, it.printer, 32); out[n].printer[31] = 0;
            n++;
        }
    }
    close(fd);
    return n;
}

// Waits until the job leaves the queue (-1) or fails (MP_STATE_FAILED)
static int wait_job(unsigned uid, uint32_t id, int secs = 30)
{
    for (int i = 0; i < secs * 20; i++) {
        Item it[64];
        int n = list(uid, it, 64);
        bool found = false;
        for (int k = 0; k < n; k++)
            if (it[k].id == id) {
                found = true;
                if (it[k].state == MP_STATE_FAILED) return MP_STATE_FAILED;
            }
        if (!found) return -1;
        usleep(50000);
    }
    return -2;
}

// Waits until uid has n jobs still arriving (packets on different
// connections are not ordered)
static bool wait_receiving(unsigned uid, int n)
{
    for (int i = 0; i < 200; i++) {
        Item it[64];
        int k = list(uid, it, 64), r = 0;
        for (int j = 0; j < k; j++) if (it[j].state == MP_STATE_RECEIVING) r++;
        if (r == n) return true;
        usleep(20000);
    }
    return false;
}

static void dismiss_failed(unsigned uid)
{
    Item it[64];
    int n = list(uid, it, 64);
    for (int i = 0; i < n; i++)
        if (it[i].state == MP_STATE_FAILED) {
            int fd = conn(uid);
            uint32_t v = it[i].id;
            pkt(fd, "CNCL", &v, 4);
            answer(fd);
            close(fd);
        }
}

static uint32_t print_pict(unsigned uid, const char* name, const char* printer, const Buf* pict, char* err = 0, size_t errsz = 0)
{
    int fd = conn(uid);
    job(fd, MP_KIND_PICT, name, printer);
    page(fd, pict);
    pkt(fd, "END ");
    uint32_t id = answer(fd, err, errsz);
    close(fd);
    return id;
}

// ---------------------------------------------------------------- fake printers

static int listen_tcp(int* port)
{
    int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    int one = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(s, (struct sockaddr*)&a, sizeof a) || listen(s, 8)) { perror("listen"); exit(1); }
    socklen_t al = sizeof a;
    getsockname(s, (struct sockaddr*)&a, &al);
    *port = ntohs(a.sin_port);
    return s;
}

static bool rd_exact(int fd, void* p, size_t n)
{
    uint8_t* b = (uint8_t*)p;
    while (n) {
        ssize_t r = read(fd, b, n);
        if (r <= 0) return false;
        b += r;
        n -= (size_t)r;
    }
    return true;
}

static bool rd_line(int fd, char* out, size_t max)
{
    size_t n = 0;
    while (n + 1 < max) {
        char c;
        if (read(fd, &c, 1) != 1) return false;
        out[n++] = c;
        if (c == '\n') break;
    }
    out[n] = 0;
    return true;
}

// Each server takes connections forever and writes each one's capture to
// DIR/<name>-<n>.bin
static pid_t serve(const char* name, int s, int kind, unsigned ipp_status)
{
    pid_t pid = fork();
    if (pid) { close(s); return pid; }
    for (int n = 1;; n++) {
        int c = accept(s, 0, 0);
        if (c < 0) _exit(0);
        Buf cap;
        buf_init(&cap, 256 << 20);
        if (kind == 0) {                        // raw
            uint8_t t[65536];
            ssize_t r;
            while ((r = read(c, t, sizeof t)) > 0) buf_put(&cap, t, (size_t)r);
        } else if (kind == 1) {                 // LPD
            char line[600];
            if (rd_line(c, line, sizeof line) && line[0] == 2) {
                buf_puts(&cap, line);
                write(c, "", 1);
                while (rd_line(c, line, sizeof line)) {
                    buf_puts(&cap, line);
                    unsigned long len = strtoul(line + 1, 0, 10);
                    write(c, "", 1);
                    uint8_t* d = (uint8_t*)malloc(len + 1);
                    if (!rd_exact(c, d, len + 1)) break;
                    buf_put(&cap, d, len);
                    buf_puts(&cap, "\n--\n");
                    free(d);
                    write(c, "", 1);
                }
            }
        } else {                                // IPP
            char head[4096];
            size_t hn = 0;
            while (hn + 1 < sizeof head && read(c, head + hn, 1) == 1) {
                hn++;
                if (hn >= 4 && !memcmp(head + hn - 4, "\r\n\r\n", 4)) break;
            }
            head[hn] = 0;
            buf_put(&cap, head, hn);
            const char* cl = strstr(head, "Content-Length: ");
            unsigned long len = cl ? strtoul(cl + 16, 0, 10) : 0;
            uint8_t* d = (uint8_t*)malloc(len + 1);
            if (rd_exact(c, d, len)) buf_put(&cap, d, len);
            free(d);
            uint8_t resp[9] = { 1, 1, (uint8_t)(ipp_status >> 8), (uint8_t)ipp_status, 0, 0, 0, 1, 3 };
            char h[200];
            snprintf(h, sizeof h, "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nContent-Type: application/ipp\r\nContent-Length: 9\r\n\r\n");
            write(c, h, strlen(h));
            write(c, resp, sizeof resp);
        }
        close(c);
        char p[320];
        snprintf(p, sizeof p, "%s/%s-%d.bin", dir, name, n);
        int fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        mp_write_all(fd, cap.p, cap.n);
        close(fd);
        buf_free(&cap);
    }
}

static bool capture(const char* name, int n, Buf* b)
{
    char p[320];
    snprintf(p, sizeof p, "%s/%s-%d.bin", dir, name, n);
    for (int i = 0; i < 100; i++) {
        if (read_path(p, b)) return true;
        usleep(50000);
    }
    return false;
}

static const uint8_t* memmem_(const Buf* b, const void* n, size_t nl)
{
    for (size_t i = 0; i + nl <= b->n; i++)
        if (!memcmp(b->p + i, n, nl)) return b->p + i;
    return 0;
}

// ---------------------------------------------------------------- set-up

static void make_pict(Buf* out, const char* text)
{
    PB p;
    pb_begin(&p, 2, 0, 0, 200, 300);
    pb_op(&p, 0x0031); pb_rect(&p, 10, 10, 50, 100);
    pb_op(&p, 0x0028); pb_pt(&p, 80, 10); pb_text(&p, text);
    pb_end(&p);
    *out = p.b;
}

static void start_daemon(const char* bin)
{
    dpid = fork();
    if (!dpid) {
        int lf = open(logp, O_WRONLY | O_CREAT | O_APPEND, 0644);
        dup2(lf, 1);
        dup2(lf, 2);
        if (root) execl(bin, "macprintd", "-f", "-S", sockp, "-d", spool, "-c", confp, "-p", passwdp, (char*)0);
        else execl(bin, "macprintd", "-f", "-T", "-S", sockp, "-d", spool, "-c", confp, "-p", passwdp, (char*)0);
        _exit(127);
    }
    for (int i = 0; i < 100; i++) {
        int fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
        struct sockaddr_un sa;
        memset(&sa, 0, sizeof sa);
        sa.sun_family = AF_UNIX;
        strcpy(sa.sun_path, sockp);
        int r = connect(fd, (struct sockaddr*)&sa, sizeof sa);
        close(fd);
        if (!r) return;
        usleep(50000);
    }
    fprintf(stderr, "macprintd did not start; log:\n");
    Buf l;
    if (read_path(logp, &l)) fwrite(l.p, 1, l.n, stderr);
    exit(1);
}

static void setup()
{
    snprintf(dir, sizeof dir, "/tmp/mp-test-%d", (int)getpid());
    mkdir(dir, 0755);
    chmod(dir, 0755);
    path(sockp, dir, "run/socket");
    path(spool, dir, "spool");
    path(confp, dir, "printers.conf");
    path(passwdp, dir, "passwd");
    path(logp, dir, "macprintd.log");
    root = geteuid() == 0;
    A = root ? 1000 : getuid();
    B = root ? 1001 : getuid();
    path(homeA, dir, "alice");
    path(homeB, dir, "bob");
    mkdir(homeA, 0700);
    mkdir(homeB, 0700);
    if (root) { chown(homeA, A, A); chown(homeB, B, B); }
    char pw[2048];
    snprintf(pw, sizeof pw,
             "root:x:0:0:root:%s/roothome:/bin/sh\n"
             "alice:x:%u:%u:Alice:%s:/bin/sh\n"
             "%s",
             dir, A, A, homeA, root ? "" : "");
    if (root) {
        size_t l = strlen(pw);
        snprintf(pw + l, sizeof pw - l, "bob:x:%u:%u:Bob:%s:/bin/sh\n", B, B, homeB);
    }
    write_file(passwdp, pw);
    char roothome[320];
    path(roothome, dir, "roothome");
    mkdir(roothome, 0700);
    int s_raw = listen_tcp(&port_raw), s_lpd = listen_tcp(&port_lpd);
    int s_ipp = listen_tcp(&port_ipp), s_bad = listen_tcp(&port_ipp_bad);
    servers[0] = serve("raw", s_raw, 0, 0);
    servers[1] = serve("lpd", s_lpd, 1, 0);
    servers[2] = serve("ipp", s_ipp, 2, 0x0000);
    servers[3] = serve("ippbad", s_bad, 2, 0x040A);
    char conf[2048];
    snprintf(conf, sizeof conf,
             "# test printers\n"
             "printer PDF        pdf     -\n"
             "printer Laser      socket  127.0.0.1:%d\n"
             "printer \"Lab Printer\" lpd lpd://127.0.0.1:%d/lab\n"
             "printer Office     ipp     ipp://127.0.0.1:%d/ipp/print\n"
             "printer Picky      ipp     http://127.0.0.1:%d/ipp/print\n"
             "printer Secure     ipp     ipps://127.0.0.1/ipp/print\n"
             "printer Broken     bogus   x\n"
             "default Laser\n"
             "appletalk \"Linux Printer\" Laser\n",
             port_raw, port_lpd, port_ipp, port_ipp_bad);
    write_file(confp, conf);
}

// ---------------------------------------------------------------- tests

static void prefs(const char* home, unsigned uid, const char* text)
{
    char p[320];
    path(p, home, ".macprint");
    if (!text) { unlink(p); return; }
    write_file(p, text, 0600);
    if (root) chown(p, uid, uid);
}

static void test_pdf_printer()
{
    Buf pict;
    make_pict(&pict, "Hello");
    char err[256];
    uint32_t id = print_pict(A, "Report: Q3/4", "", &pict, err, sizeof err);
    CHECK(id, "PICT job accepted (%s)", err);
    CHECK(wait_job(A, id) == -1, "PICT job done");
    char f[400];
    snprintf(f, sizeof f, "%s/Documents/Printed/Report: Q3-4.pdf", homeA);
    Buf pdf;
    PdfInfo in;
    bool have = read_path(f, &pdf);
    CHECK(have, "PDF at %s", f);
    if (have) {
        CHECK(pdf_check(pdf.p, pdf.n, &in) && in.pages == 1, "PDF good (%s)", in.err);
        CHECK(count_str(&in.content, "(Hello) Tj") == 1, "text in the PDF");
        struct stat st;
        stat(f, &st);
        CHECK(st.st_uid == A, "PDF owned by the user (%u)", (unsigned)st.st_uid);
        buf_free(&pdf);
    }
    // the same name again: a new file next to it
    id = print_pict(A, "Report: Q3/4", "pdf", &pict, err, sizeof err);
    CHECK(id && wait_job(A, id) == -1, "second job (%s)", err);
    snprintf(f, sizeof f, "%s/Documents/Printed/Report: Q3-4 2.pdf", homeA);
    CHECK(access(f, F_OK) == 0, "unique name %s", f);

    // several pages, the first split into continuation packets
    Buf p2;
    make_pict(&p2, "Second");
    int fd = conn(A);
    job(fd, MP_KIND_PICT, "Two pages", "");
    page(fd, &pict, 7);
    page(fd, &p2);
    pkt(fd, "END ");
    id = answer(fd, err, sizeof err);
    close(fd);
    CHECK(id && wait_job(A, id) == -1, "two-page job (%s)", err);
    snprintf(f, sizeof f, "%s/Documents/Printed/Two pages.pdf", homeA);
    if (read_path(f, &pdf)) {
        CHECK(pdf_check(pdf.p, pdf.n, &in) && in.pages == 2, "two pages (%d, %s)", in.pages, in.err);
        CHECK(count_str(&in.content, "(Second) Tj") == 1 && count_str(&in.content, "(Hello) Tj") == 1, "both pages drawn");
        buf_free(&pdf);
    } else CHECK(false, "no %s", f);

    // a PDF to the PDF printer is copied as it is
    const char* doc = "%PDF-1.4\n% a tiny test document\n%%EOF\n";
    fd = conn(A);
    job(fd, MP_KIND_PDF, "Copied", "PDF");
    pkt(fd, "DATA", doc, strlen(doc));
    pkt(fd, "END ");
    id = answer(fd, err, sizeof err);
    close(fd);
    CHECK(id && wait_job(A, id) == -1, "PDF copy job (%s)", err);
    snprintf(f, sizeof f, "%s/Documents/Printed/Copied.pdf", homeA);
    if (read_path(f, &pdf)) {
        CHECK(pdf.n == strlen(doc) && !memcmp(pdf.p, doc, pdf.n), "PDF copied unchanged");
        buf_free(&pdf);
    } else CHECK(false, "no %s", f);

    // garbage as a page: an empty page, no crash
    Buf junk;
    buf_init(&junk, 1024);
    buf_puts(&junk, "not a picture, just some text that is long enough");
    id = print_pict(A, "Junk", "", &junk, err, sizeof err);
    CHECK(id && wait_job(A, id) == -1, "junk page still makes a PDF (%s)", err);
    snprintf(f, sizeof f, "%s/Documents/Printed/Junk.pdf", homeA);
    CHECK(access(f, F_OK) == 0, "Junk.pdf");
    // a PDF folder from ~/.macprint
    prefs(homeA, A, "pdf_folder ~/My PDFs/2026\nopen_pdf 1\n");
    id = print_pict(A, "Prefs", "", &pict, err, sizeof err);
    CHECK(id && wait_job(A, id) == -1, "job with pdf_folder (%s)", err);
    snprintf(f, sizeof f, "%s/My PDFs/2026/Prefs.pdf", homeA);
    CHECK(access(f, F_OK) == 0, "PDF in the folder from ~/.macprint");
    prefs(homeA, A, 0);
    buf_free(&pict);
    buf_free(&p2);
    buf_free(&junk);
}

static void test_symlinks()
{
    Buf pict;
    make_pict(&pict, "Link");
    char victim[320], link[320], f[400], err[256];
    path(victim, dir, "victim");
    mkdir(victim, 0777);
    chmod(victim, 0777);
    // ~/Links -> DIR/victim
    path(link, homeA, "Links");
    symlink(victim, link);
    if (root) lchown(link, A, A);
    prefs(homeA, A, "pdf_folder Links/Out\n");
    uint32_t id = print_pict(A, "Through a link", "", &pict, err, sizeof err);
    CHECK(id && wait_job(A, id) == MP_STATE_FAILED, "folder through a symbolic link refused");
    snprintf(f, sizeof f, "%s/Out", victim);
    CHECK(access(f, F_OK) != 0, "nothing made through the link");
    Item it[64];
    int n = list(A, it, 64);
    for (int i = 0; i < n; i++) if (it[i].id == id) { int fd = conn(A); uint32_t v = id; pkt(fd, "CNCL", &v, 4); CHECK(answer(fd) == id, "dismiss failed job"); close(fd); }
    // the final folder itself a link
    char printed[320];
    snprintf(printed, sizeof printed, "%s/Documents/Linked", homeA);
    symlink(victim, printed);
    prefs(homeA, A, "pdf_folder Documents/Linked\n");
    id = print_pict(A, "Through a link 2", "", &pict, err, sizeof err);
    CHECK(id && wait_job(A, id) == MP_STATE_FAILED, "PDF folder that is a link refused");
    if (root) {
        // a folder that belongs to someone else
        prefs(homeA, A, "pdf_folder /tmp\n");
        id = print_pict(A, "Not mine", "", &pict, err, sizeof err);
        CHECK(id && wait_job(A, id) == MP_STATE_FAILED, "PDF folder of another user refused");
        // relative .. refused
        prefs(homeA, A, "pdf_folder ../bob\n");
        id = print_pict(A, "Dotdot", "", &pict, err, sizeof err);
        CHECK(id && wait_job(A, id) == MP_STATE_FAILED, ".. refused");
    }
    // a link with the temporary file's name is not followed
    prefs(homeA, A, 0);
    char tmpl[400], target[320];
    path(target, dir, "victim/target");
    write_file(target, "keep");
    // next job id: find from a receiving job
    int fd = conn(A);
    job(fd, MP_KIND_PICT, "probe", "");
    wait_receiving(A, 1);
    Item it2[64];
    n = list(A, it2, 64);
    uint32_t next = 0;
    for (int i = 0; i < n; i++) if (it2[i].state == MP_STATE_RECEIVING) next = it2[i].id + 1;
    pkt(fd, "ABRT");
    close(fd);
    snprintf(tmpl, sizeof tmpl, "%s/Documents/Printed/.macprint-%u.part", homeA, next);
    symlink(target, tmpl);
    if (root) lchown(tmpl, A, A);
    id = print_pict(A, "Temp link", "", &pict, err, sizeof err);
    CHECK(id == next, "job id as expected (%u, %u)", id, next);
    CHECK(wait_job(A, id) == -1, "job done despite a planted link");
    Buf t;
    CHECK(read_path(target, &t) && t.n == 4 && !memcmp(t.p, "keep", 4), "link target untouched");
    dismiss_failed(A);
    buf_free(&pict);
}

static void test_protocol()
{
    char err[256];
    Buf pict;
    make_pict(&pict, "P");
    // LIST and CNCL of a job that is still arriving
    int fd = conn(A);
    job(fd, MP_KIND_PICT, "Arriving", "");
    page(fd, &pict);
    wait_receiving(A, 1);
    Item it[64];
    int n = list(A, it, 64);
    uint32_t id = 0;
    for (int i = 0; i < n; i++)
        if (!strcmp(it[i].name, "Arriving")) {
            id = it[i].id;
            CHECK(it[i].state == MP_STATE_RECEIVING && it[i].pages == 1 && it[i].uid == A && !strcmp(it[i].printer, "PDF"),
                  "ITEM of a receiving job (state %u pages %u printer %s)", it[i].state, it[i].pages, it[i].printer);
        }
    CHECK(id, "receiving job listed");
    if (root) {
        Item ib[64];
        int nb = list(B, ib, 64);
        bool seen = false;
        for (int i = 0; i < nb; i++) if (ib[i].id == id) seen = true;
        CHECK(!seen, "another user does not see the job");
        int fb = conn(B);
        uint32_t v = id;
        pkt(fb, "CNCL", &v, 4);
        CHECK(!answer(fb, err, sizeof err) && strstr(err, "no such job"), "another user cannot cancel (%s)", err);
        close(fb);
        Item ir[64];
        int nr = list(0, ir, 64);
        seen = false;
        for (int i = 0; i < nr; i++) if (ir[i].id == id) seen = true;
        CHECK(seen, "root sees every job");
    }
    int fc = conn(A);
    uint32_t v = id;
    pkt(fc, "CNCL", &v, 4);
    CHECK(answer(fc, err, sizeof err) == id, "owner cancels (%s)", err);
    close(fc);
    pkt(fd, "END ");
    CHECK(!answer(fd, err, sizeof err) && strstr(err, "cancelled"), "END after cancel: %s", err);
    // the connection goes on: ABRT, then a new job
    job(fd, MP_KIND_PICT, "Aborted", "");
    page(fd, &pict);
    pkt(fd, "ABRT");
    job(fd, MP_KIND_PICT, "After abort", "");
    page(fd, &pict);
    pkt(fd, "END ");
    id = answer(fd, err, sizeof err);
    CHECK(id && wait_job(A, id) == -1, "job after ABRT on the same connection (%s)", err);
    // macbox keeps one connection for all its jobs: JOB..END, JOB..END
    for (int k = 0; k < 2; k++) {
        job(fd, MP_KIND_PICT, k ? "Kept 2" : "Kept 1", "");
        page(fd, &pict, 7);
        pkt(fd, "END ");
        id = answer(fd, err, sizeof err);
        CHECK(id && wait_job(A, id) == -1, "job %d of two after END on one connection (%s)", k + 1, err);
    }
    close(fd);

    struct { uint32_t kind; const char* printer; const char* data; const char* want; } bad[] = {
        { MP_KIND_PICT, "Nowhere", 0, "no printer" },
        { MP_KIND_PS, "PDF", "%!PS\n", "PostScript cannot" },
        { MP_KIND_PICT, "Laser", 0, "cannot print Mac pages" },
        { MP_KIND_PICT, "Broken", 0, "no printer" },
        { MP_KIND_PS, "Secure", "%!PS\n", "" },
        { 9, "", 0, "unknown job kind" },
        { MP_KIND_PDF, "PDF", "not a pdf", "not a PDF" },
    };
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        fd = conn(A);
        job(fd, bad[i].kind, "Bad", bad[i].printer);
        if (bad[i].data) pkt(fd, "DATA", bad[i].data, strlen(bad[i].data));
        else page(fd, &pict);
        pkt(fd, "END ");
        uint32_t r = answer(fd, err, sizeof err);
        if (bad[i].want[0]) CHECK(!r && strstr(err, bad[i].want), "bad job %zu: %s", i, err);
        else if (r) {
            // ipps is refused when it is sent
            CHECK(wait_job(A, r) == MP_STATE_FAILED, "ipps printer fails");
            uint32_t vv = r;
            int f2 = conn(A); pkt(f2, "CNCL", &vv, 4); answer(f2); close(f2);
        }
        close(fd);
    }
    // packets out of place
    fd = conn(A);
    page(fd, &pict);
    pkt(fd, "END ");
    CHECK(!answer(fd, err, sizeof err) && strstr(err, "PAGE without JOB"), "PAGE without JOB: %s", err);
    pkt(fd, "END ");
    CHECK(!answer(fd, err, sizeof err) && strstr(err, "END without JOB"), "END without JOB: %s", err);
    job(fd, MP_KIND_PICT, "No pages", "");
    pkt(fd, "END ");
    CHECK(!answer(fd, err, sizeof err) && strstr(err, "no pages"), "empty job: %s", err);
    job(fd, MP_KIND_PS, "Data kind", "Laser");
    page(fd, &pict);
    pkt(fd, "END ");
    CHECK(!answer(fd, err, sizeof err) && strstr(err, "PAGE in a"), "PAGE in a PostScript job: %s", err);
    pkt(fd, "XXXX");
    CHECK(!answer(fd, err, sizeof err) && strstr(err, "unknown packet"), "unknown packet: %s", err);
    pkt(fd, "JOB ", "short", 5);
    pkt(fd, "END ");
    CHECK(!answer(fd, err, sizeof err) && strstr(err, "short JOB"), "short JOB: %s", err);
    job(fd, MP_KIND_PICT, "Cont", "");
    pkt(fd, "PAGE", 3 | MP_CONT, "abc", 3);
    pkt(fd, "END ");
    CHECK(!answer(fd, err, sizeof err) && strstr(err, "continuation"), "continuation first: %s", err);
    // whole-packet length is accepted too
    job(fd, MP_KIND_PICT, "Whole length", "");
    pkt(fd, "PAGE", (uint32_t)pict.n + 8, pict.p, pict.n);
    pkt(fd, "END ");
    id = answer(fd, err, sizeof err);
    CHECK(id && wait_job(A, id) == -1, "length counting the header (%s)", err);
    // a wrong length closes the connection
    pkt(fd, "PAGE", 12345, "abc", 3);
    CHECK(!answer(fd, err, sizeof err) && strstr(err, "length"), "bad length: %s", err);
    CHECK(!answer(fd, err, sizeof err) && !strcmp(err, "(closed)"), "closed after a bad length");
    close(fd);
    // an oversized packet
    fd = conn(A);
    static uint8_t big[70000];
    struct mp_hdr h = { { 'P', 'A', 'G', 'E' }, sizeof big - 8 };
    memcpy(big, &h, 8);
    send(fd, big, sizeof big, MSG_NOSIGNAL);
    CHECK(!answer(fd, err, sizeof err), "oversized packet refused (%s)", err);
    close(fd);
    buf_free(&pict);
}

static void test_limits()
{
    char err[256];
    Buf pict;
    make_pict(&pict, "L");
    // 8 jobs per user
    int fds[9];
    for (int i = 0; i < 9; i++) {
        fds[i] = conn(A);
        job(fds[i], MP_KIND_PICT, "Many", "");
        page(fds[i], &pict);
        if (i < 8) CHECK(wait_receiving(A, i + 1), "job %d arriving", i + 1);
    }
    pkt(fds[8], "END ");
    CHECK(!answer(fds[8], err, sizeof err) && strstr(err, "too many"), "ninth job refused: %s", err);
    for (int i = 0; i < 9; i++) close(fds[i]);
    usleep(200000);
    Item it[64];
    CHECK(list(A, it, 64) == 0, "closed connections drop their jobs");
    // 500 pages
    int fd = conn(A);
    job(fd, MP_KIND_PICT, "Pages", "");
    for (int i = 0; i < 501; i++) pkt(fd, "PAGE", "x", 1);
    pkt(fd, "END ");
    CHECK(!answer(fd, err, sizeof err) && strstr(err, "500 pages"), "501 pages refused: %s", err);
    // 64 MB
    job(fd, MP_KIND_PS, "Huge", "Laser");
    static uint8_t chunk[MP_DATA_MAX];
    memset(chunk, '%', sizeof chunk);
    for (unsigned long sent = 0; sent <= MP_LIMIT_JOB_BYTES; sent += sizeof chunk) pkt(fd, "DATA", chunk, sizeof chunk);
    pkt(fd, "END ");
    CHECK(!answer(fd, err, sizeof err) && strstr(err, "64 MB"), "64 MB limit: %s", err);
    close(fd);
    struct stat st;
    char sd[400];
    snprintf(sd, sizeof sd, "%s", spool);
    int left = 0;
    char cmd[500];
    snprintf(cmd, sizeof cmd, "ls %s 2>/dev/null | wc -l", spool);
    FILE* p = popen(cmd, "r");
    if (p) { if (fscanf(p, "%d", &left) != 1) left = -1; pclose(p); }
    CHECK(left == 0, "spool folder empty after refusals (%d)", left);
    if (root) {
        CHECK(stat(spool, &st) == 0 && (st.st_mode & 0777) == 0700 && st.st_uid == 0, "spool folder root 0700");
        CHECK(stat(sockp, &st) == 0 && (st.st_mode & 0777) == 0666, "socket 0666");
    }
    buf_free(&pict);
}

static void test_network()
{
    char err[256];
    // PostScript to the default printer (socket)
    const char* ps = "%!PS-Adobe-3.0\n/Times-Roman findfont 12 scalefont setfont\nshowpage\n";
    int fd = conn(A);
    job(fd, MP_KIND_PS, "PS job", "");
    pkt(fd, "DATA", ps, strlen(ps));
    pkt(fd, "END ");
    uint32_t id = answer(fd, err, sizeof err);
    close(fd);
    CHECK(id && wait_job(A, id) == -1, "PostScript to the default printer (%s)", err);
    Buf c;
    CHECK(capture("raw", 1, &c) && c.n == strlen(ps) && !memcmp(c.p, ps, c.n), "raw printer got the PostScript unchanged");
    // PDF to LPD
    const char* pdf = "%PDF-1.4\n%%EOF\n";
    fd = conn(A);
    job(fd, MP_KIND_PDF, "LPD job", "lab printer");
    pkt(fd, "DATA", pdf, strlen(pdf));
    pkt(fd, "END ");
    id = answer(fd, err, sizeof err);
    close(fd);
    CHECK(id && wait_job(A, id) == -1, "PDF to LPD (%s)", err);
    if (capture("lpd", 1, &c)) {
        CHECK(c.n > 3 && !memcmp(c.p, "\002lab\n", 5), "LPD queue");
        CHECK(memmem_(&c, "\nPalice\n", 8) != 0, "LPD user name");
        CHECK(memmem_(&c, "\nJLPD job\n", 10) != 0, "LPD job name");
        CHECK(memmem_(&c, "ldfA", 4) != 0, "LPD print-literal line");
        CHECK(memmem_(&c, pdf, strlen(pdf)) != 0, "LPD data");
    } else CHECK(false, "no LPD capture");
    // PICT to IPP: converted to PDF on the way
    Buf pict;
    make_pict(&pict, "IPP");
    id = print_pict(A, "IPP job", "Office", &pict, err, sizeof err);
    CHECK(id && wait_job(A, id) == -1, "PICT to IPP (%s)", err);
    if (capture("ipp", 1, &c)) {
        CHECK(!memcmp(c.p, "POST /ipp/print HTTP/1.1\r\n", 26), "IPP request line");
        CHECK(memmem_(&c, "application/ipp", 15) != 0, "IPP content type");
        static const uint8_t op[] = { 1, 1, 0, 2 };
        CHECK(memmem_(&c, op, 4) != 0, "Print-Job operation");
        CHECK(memmem_(&c, "application/pdf", 15) != 0, "document-format");
        CHECK(memmem_(&c, "requesting-user-name\0\005alice", 27) != 0, "user name");
        const uint8_t* pd = memmem_(&c, "%PDF-1.4", 8);
        PdfInfo in;
        CHECK(pd && pdf_check(pd, c.n - (size_t)(pd - c.p), &in) && in.pages == 1, "a good PDF after the IPP header");
    } else CHECK(false, "no IPP capture");
    // an IPP error status fails the job
    const char* ps2 = "%!PS\nshowpage\n";
    fd = conn(A);
    job(fd, MP_KIND_PS, "Refused", "Picky");
    pkt(fd, "DATA", ps2, strlen(ps2));
    pkt(fd, "END ");
    id = answer(fd, err, sizeof err);
    close(fd);
    CHECK(id && wait_job(A, id) == MP_STATE_FAILED, "IPP error status fails the job");
    CHECK(capture("ippbad", 1, &c) && memmem_(&c, "application/postscript", 22), "PostScript format to IPP");
    fd = conn(A);
    uint32_t v = id;
    pkt(fd, "CNCL", &v, 4);
    CHECK(answer(fd) == id, "a failed job can be dismissed");
    close(fd);
    buf_free(&pict);
}

int main(int argc, char** argv)
{
    if (argc < 2) { fprintf(stderr, "usage: test_daemon macprintd\n"); return 2; }
    signal(SIGPIPE, SIG_IGN);
    setup();
    start_daemon(argv[1]);
    printf("test_daemon: %s, as %s\n", dir, root ? "root (users 1000, 1001)" : "an ordinary user (-T)");
    test_pdf_printer();
    test_protocol();
    test_symlinks();
    test_limits();
    test_network();
    CHECK(kill(dpid, 0) == 0, "macprintd still running");
    Buf log;
    if (read_path(logp, &log)) {
        CHECK(!memmem_(&log, "no seccomp filter", 17), "converter ran under seccomp");
        if (fails) fwrite(log.p, 1, log.n, stderr);
    }
    kill(dpid, SIGTERM);
    int st;
    waitpid(dpid, &st, 0);
    CHECK(access(sockp, F_OK) != 0, "socket removed at exit");
    for (int i = 0; i < 4; i++) { kill(servers[i], SIGTERM); waitpid(servers[i], 0, 0); }
    printf("test_daemon: %d checks, %d failed\n", checks, fails);
    if (!fails) {
        char cmd[400];
        snprintf(cmd, sizeof cmd, "rm -rf %s", dir);
        if (system(cmd)) {}
    }
    return fails ? 1 : 0;
}
