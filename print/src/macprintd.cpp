// macprintd: the print service (docs/printing-spec.md 3.1, docs/printing.md).
//
// Process structure, from most to least privileged:
//   macprintd (root)   accepts jobs on the socket and spools them; parses
//                      only packet headers and the fixed JOB record.
//   worker (root, one at a time, nice 10, own process group)
//                      opens the spool file, makes the user's PDF file with
//                      the user's file system rights (setfsuid/setfsgid,
//                      no symbolic links followed), renames it when done.
//   converter (nobody, seccomp: read/write/memory only, rlimits)
//                      turns the PICT pages into PDF, written to a
//                      descriptor the worker opened.
//   sender (nobody, no new privileges)
//                      sends a file to a network printer.
#include "../macprint_proto.h"
#include "conf.h"
#include "convert.h"
#include "netprint.h"
#include "sandbox.h"
#include "util.h"

#include <grp.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/fsuid.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

namespace {

enum {
    MAX_CLIENTS = 32,
    MAX_JOBS = 64,
    IDLE_TIMEOUT = 600,         // s without a packet in the middle of a job
    FAILED_KEEP = 600,          // s a failed job stays in the list
    NOBODY = 65534,
    PKT_MAX = MP_MAX_PACKET,
};

struct Opts {
    const char* sock = MP_SOCKET_PATH;
    const char* spool = "/var/spool/macprint";
    const char* conf = "/etc/macprint/printers.conf";
    const char* passwd = "/etc/passwd";
    const char* log = "/var/log/macprint.log";
    bool foreground = false;
    bool test = false;              // -T: may run as an ordinary user
    bool tick = false;              // -t: wake every second, as before
    unsigned long spool_budget = 192ul << 20;
} opt;

struct Job {
    bool used;
    uint32_t id;
    unsigned uid, gid;
    uint32_t kind, state, pages, pages_hint;
    char name[200], app[100], printer[32];
    PrinterKind pkind;
    char addr[256];
    int32_t page_w, page_h;
    int data_fd;
    unsigned long bytes;
    bool page_open;
    size_t offs[MP_LIMIT_PAGES + 1];
    int client;                     // receiving client, -1
    pid_t worker;
    int msg_fd;
    time_t ended;
    char msg[300];
    bool cancel;
    unsigned long seq;
};

struct Client {
    int fd;
    unsigned uid, gid;
    int job;                        // index into jobs, -1
    bool failed;                    // the job was refused: skip until END/ABRT
    char err[200];
    time_t last;
};

Job jobs[MAX_JOBS];
Client clients[MAX_CLIENTS];
int nclients;
int listen_fd = -1, spool_fd = -1, log_fd = 2;
int sig_pipe[2] = { -1, -1 };
uint32_t next_id = 1;
unsigned long next_seq = 1;
volatile sig_atomic_t got_term;
uint8_t pkt[PKT_MAX + 64];

// ---------------------------------------------------------------- logging

void timestamp(char* out, size_t n)
{
    long now = (long)time(0);
    long days = now / 86400, secs = now % 86400;
    long z = days + 719468, era = z / 146097, doe = z - era * 146097;
    long yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    long d = doy - (153 * mp + 2) / 5 + 1, m = mp < 10 ? mp + 3 : mp - 9;
    long y = yoe + era * 400 + (m <= 2);
    snprintf(out, n, "%04ld-%02ld-%02ld %02ld:%02ld:%02ldZ", y, m, d, secs / 3600, secs / 60 % 60, secs % 60);
}

void logm(const char* fmt, ...)
{
    char b[900], ts[32];
    timestamp(ts, sizeof ts);
    int k = snprintf(b, sizeof b, "%s macprintd: ", ts);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(b + k, sizeof b - k - 1, fmt, ap);
    va_end(ap);
    size_t n = strlen(b);
    b[n++] = '\n';
    if (!opt.foreground && log_fd > 2) {
        struct stat st;
        if (fstat(log_fd, &st) == 0 && st.st_size > 256 * 1024) {
            char old[512];
            snprintf(old, sizeof old, "%s.old", opt.log);
            rename(opt.log, old);
            int fd = open(opt.log, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0640);
            if (fd >= 0) { dup2(fd, log_fd); close(fd); }
        }
    }
    mp_write_all(log_fd, b, n);
}

// ---------------------------------------------------------------- packets

bool send_pkt(int fd, const char* type, const void* body, size_t n)
{
    uint8_t b[512];
    if (n + 8 > sizeof b) return false;
    struct mp_hdr h;
    memcpy(h.type, type, 4);
    h.len = (uint32_t)n;
    memcpy(b, &h, 8);
    if (n) memcpy(b + 8, body, n);
    for (;;) {
        ssize_t w = send(fd, b, n + 8, MSG_DONTWAIT | MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) continue;
        return w == (ssize_t)(n + 8);
    }
}

bool send_err(int fd, const char* msg)
{
    char m[256];
    mp_strlcpy_utf8(m, msg, sizeof m);
    return send_pkt(fd, "ERR ", m, strlen(m) + 1);
}

bool send_ok(int fd, uint32_t id) { return send_pkt(fd, "OK  ", &id, sizeof id); }

// ---------------------------------------------------------------- jobs

int active_jobs(unsigned uid, bool any_user)
{
    int n = 0;
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].used && jobs[i].state != MP_STATE_FAILED && (any_user || jobs[i].uid == uid)) n++;
    return n;
}

unsigned long spooled_bytes()
{
    unsigned long n = 0;
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].used) n += jobs[i].bytes;
    return n;
}

// In a fresh child: put a at fd 3 and b at fd 4. Either may already be 3
// or 4 (the daemon's own descriptors are low numbers), so both are first
// copied above them; sb_close_from(5) closes the copies.
bool fds_to_3_4(int a, int b)
{
    int ha = fcntl(a, F_DUPFD, 10), hb = fcntl(b, F_DUPFD, 10);
    return ha >= 0 && hb >= 0 && dup2(ha, 3) == 3 && dup2(hb, 4) == 4;
}

void spool_name(char* out, size_t n, uint32_t id, const char* file)
{
    if (file) snprintf(out, n, "%u/%s", id, file);
    else snprintf(out, n, "%u", id);
}

void remove_spool(uint32_t id)
{
    char p[64];
    spool_name(p, sizeof p, id, "data");
    unlinkat(spool_fd, p, 0);
    spool_name(p, sizeof p, id, "out.pdf");
    unlinkat(spool_fd, p, 0);
    spool_name(p, sizeof p, id, 0);
    unlinkat(spool_fd, p, AT_REMOVEDIR);
}

void remove_job(int ji)
{
    Job* j = &jobs[ji];
    if (!j->used) return;
    if (j->data_fd >= 0) close(j->data_fd);
    if (j->msg_fd >= 0) close(j->msg_fd);
    remove_spool(j->id);
    if (j->client >= 0) {
        Client* c = &clients[j->client];
        c->job = -1;
        c->failed = true;
        snprintf(c->err, sizeof c->err, "the job was cancelled");
    }
    memset(j, 0, sizeof *j);
    j->data_fd = j->msg_fd = -1;
    j->client = -1;
}

// Refuses the client's job from now on; END answers with the message
void fail_client(Client* c, const char* msg)
{
    if (c->job >= 0) {
        Job* j = &jobs[c->job];
        logm("job %u from uid %u refused: %s", j->id, c->uid, msg);
        j->client = -1;
        remove_job(c->job);
        c->job = -1;
    } else {
        logm("job from uid %u refused: %s", c->uid, msg);
    }
    c->failed = true;
    mp_strlcpy_utf8(c->err, msg, sizeof c->err);
}

void handle_job(Client* c, const uint8_t* body, size_t n)
{
    if (n < sizeof(struct mp_job)) { fail_client(c, "short JOB packet"); return; }
    struct mp_job jb;
    memcpy(&jb, body, sizeof jb);
    if (jb.kind < MP_KIND_PICT || jb.kind > MP_KIND_PDF) { fail_client(c, "unknown job kind"); return; }
    char pname[100];
    mp_text_utf8(jb.printer, sizeof jb.printer, pname, sizeof pname);
    Conf* conf = (Conf*)malloc(sizeof(Conf));
    if (!conf) { fail_client(c, "out of memory"); return; }
    char warn[300];
    conf_load(opt.conf, conf, warn, sizeof warn);
    int pi;
    if (pname[0]) {
        pi = conf_find(conf, pname);
        if (pi < 0) {
            char m[200];
            snprintf(m, sizeof m, "there is no printer \"%s\"", pname);
            free(conf);
            fail_client(c, m);
            return;
        }
    } else if (jb.kind == MP_KIND_PICT) {
        pi = conf_first(conf, false);
    } else {
        pi = conf->def >= 0 && conf->p[conf->def].kind != PK_PDF ? conf->def : conf_first(conf, true);
        if (pi < 0 && jb.kind == MP_KIND_PDF) pi = conf_first(conf, false);
        if (pi < 0) { free(conf); fail_client(c, "no network printer is set up (Printers control panel)"); return; }
    }
    Printer pr = conf->p[pi];
    free(conf);
    if (jb.kind == MP_KIND_PICT && pr.kind != PK_PDF && pr.kind != PK_IPP) {
        char m[200];
        snprintf(m, sizeof m, "\"%s\" cannot print Mac pages (only the PDF printer and IPP printers can)", pr.name);
        fail_client(c, m);
        return;
    }
    if (jb.kind == MP_KIND_PS && pr.kind == PK_PDF) {
        fail_client(c, "PostScript cannot be saved as PDF; choose a network printer");
        return;
    }
    if (active_jobs(c->uid, false) >= (int)MP_LIMIT_USER_JOBS) { fail_client(c, "too many print jobs waiting (8)"); return; }
    if (active_jobs(0, true) >= MAX_JOBS - 4) { fail_client(c, "the print queue is full"); return; }
    if (spooled_bytes() >= opt.spool_budget) { fail_client(c, "the spool folder is full"); return; }
    int ji = -1;
    for (int i = 0; i < MAX_JOBS; i++)
        if (!jobs[i].used) { ji = i; break; }
    if (ji < 0) { fail_client(c, "the print queue is full"); return; }
    Job* j = &jobs[ji];
    memset(j, 0, sizeof *j);
    j->data_fd = j->msg_fd = -1;
    j->client = -1;
    j->id = next_id++;
    if (next_id == 0 || next_id > 999999) next_id = 1;
    char p[64];
    spool_name(p, sizeof p, j->id, 0);
    remove_spool(j->id);
    if (mkdirat(spool_fd, p, 0700)) { fail_client(c, "cannot make the spool folder"); return; }
    spool_name(p, sizeof p, j->id, "data");
    j->data_fd = openat(spool_fd, p, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (j->data_fd < 0) { remove_spool(j->id); fail_client(c, "cannot make the spool file"); return; }
    j->used = true;
    j->uid = c->uid;
    j->gid = c->gid;
    j->kind = jb.kind;
    j->state = MP_STATE_RECEIVING;
    j->pages_hint = jb.pages_hint;
    mp_text_utf8(jb.name, sizeof jb.name, j->name, sizeof j->name);
    mp_text_utf8(jb.app, sizeof jb.app, j->app, sizeof j->app);
    if (!j->name[0]) strcpy(j->name, "Untitled");
    snprintf(j->printer, sizeof j->printer, "%s", pr.name);
    j->pkind = pr.kind;
    snprintf(j->addr, sizeof j->addr, "%s", pr.addr);
    j->page_w = jb.page_w >= 18 && jb.page_w <= 14400 ? jb.page_w : 0;
    j->page_h = jb.page_h >= 18 && jb.page_h <= 14400 ? jb.page_h : 0;
    j->client = (int)(c - clients);
    c->job = ji;
}

void handle_payload(Client* c, bool page, uint32_t lenword, const uint8_t* body, size_t n)
{
    if (c->failed) return;
    if (c->job < 0) { fail_client(c, page ? "PAGE without JOB" : "DATA without JOB"); return; }
    Job* j = &jobs[c->job];
    if (page != (j->kind == MP_KIND_PICT)) { fail_client(c, page ? "PAGE in a PostScript/PDF job" : "DATA in a PICT job"); return; }
    if (page) {
        bool cont = lenword & MP_CONT;
        if (cont && !j->page_open) { fail_client(c, "continuation without a page"); return; }
        if (!cont) {
            if (j->pages >= MP_LIMIT_PAGES) { fail_client(c, "more than 500 pages"); return; }
            j->offs[j->pages++] = j->bytes;
            j->page_open = true;
        }
    }
    if (j->bytes + n > MP_LIMIT_JOB_BYTES) { fail_client(c, "the job is larger than 64 MB"); return; }
    if (spooled_bytes() + n > opt.spool_budget) { fail_client(c, "the spool folder is full"); return; }
    if (n && !mp_write_all(j->data_fd, body, n)) { fail_client(c, "cannot write the spool file (disk full?)"); return; }
    j->bytes += n;
}

void handle_end(Client* c)
{
    if (c->failed) {
        send_err(c->fd, c->err);
        c->failed = false;
        c->err[0] = 0;
        return;
    }
    if (c->job < 0) { send_err(c->fd, "END without JOB"); return; }
    Job* j = &jobs[c->job];
    const char* bad = 0;
    char head[8] = { 0 };
    if (j->kind == MP_KIND_PICT && !j->pages) bad = "the job has no pages";
    else if (j->kind != MP_KIND_PICT && !j->bytes) bad = "the job is empty";
    else if (j->kind == MP_KIND_PDF && (pread(j->data_fd, head, 5, 0) != 5 || memcmp(head, "%PDF-", 5)))
        bad = "the data is not a PDF file";
    if (bad) {
        fail_client(c, bad);
        send_err(c->fd, c->err);
        c->failed = false;
        return;
    }
    j->offs[j->pages] = j->bytes;
    close(j->data_fd);
    j->data_fd = -1;
    j->state = MP_STATE_QUEUED;
    j->seq = next_seq++;
    j->client = -1;
    c->job = -1;
    logm("job %u queued: uid %u, %s, %u pages, %lu bytes, printer %s, \"%s\"", j->id, j->uid,
         j->kind == MP_KIND_PICT ? "PICT" : j->kind == MP_KIND_PS ? "PostScript" : "PDF",
         j->pages, j->bytes, j->printer, j->name);
    send_ok(c->fd, j->id);
}

void handle_list(Client* c)
{
    for (int i = 0; i < MAX_JOBS; i++) {
        Job* j = &jobs[i];
        if (!j->used || (c->uid != 0 && j->uid != c->uid)) continue;
        struct mp_item it;
        memset(&it, 0, sizeof it);
        it.id = j->id;
        it.uid = j->uid;
        it.state = j->state;
        it.pages = j->kind == MP_KIND_PICT ? j->pages : j->pages_hint;
        mp_strlcpy_utf8(it.name, j->name, sizeof it.name);
        mp_strlcpy_utf8(it.printer, j->printer, sizeof it.printer);
        if (!send_pkt(c->fd, "ITEM", &it, sizeof it)) return;
    }
    send_pkt(c->fd, "END ", 0, 0);
}

void handle_cancel(Client* c, const uint8_t* body, size_t n)
{
    uint32_t id;
    if (n < 4) { send_err(c->fd, "CNCL needs a job id"); return; }
    memcpy(&id, body, 4);
    for (int i = 0; i < MAX_JOBS; i++) {
        Job* j = &jobs[i];
        if (!j->used || j->id != id) continue;
        if (c->uid != 0 && c->uid != j->uid) break;     // as if there were none
        logm("job %u cancelled by uid %u", id, c->uid);
        if (j->state == MP_STATE_PRINTING && j->worker > 0) {
            j->cancel = true;
            kill(-j->worker, SIGTERM);
        } else {
            remove_job(i);
        }
        send_ok(c->fd, id);
        return;
    }
    send_err(c->fd, "no such job");
}

void close_client(int ci)
{
    Client* c = &clients[ci];
    if (c->job >= 0) {
        logm("job %u abandoned by its client", jobs[c->job].id);
        jobs[c->job].client = -1;
        remove_job(c->job);
    }
    close(c->fd);
    // keep the array dense: move the last client here
    int last = nclients - 1;
    if (ci != last) {
        clients[ci] = clients[last];
        if (clients[ci].job >= 0) jobs[clients[ci].job].client = ci;
    }
    nclients--;
}

// Returns false if the client must be closed
bool handle_packet(int ci)
{
    Client* c = &clients[ci];
    struct iovec iov = { pkt, sizeof pkt };
    struct msghdr mh;
    memset(&mh, 0, sizeof mh);
    mh.msg_iov = &iov;
    mh.msg_iovlen = 1;
    ssize_t n;
    do n = recvmsg(c->fd, &mh, MSG_DONTWAIT); while (n < 0 && errno == EINTR);
    if (n < 0) return errno == EAGAIN || errno == EWOULDBLOCK;
    if (n == 0) return false;
    c->last = time(0);
    if ((mh.msg_flags & MSG_TRUNC) || n > (ssize_t)PKT_MAX || n < 8) {
        send_err(c->fd, "bad packet size");
        return false;
    }
    struct mp_hdr h;
    memcpy(&h, pkt, 8);
    size_t body = (size_t)n - 8;
    uint32_t len = h.len & ~MP_CONT;
    if (len != body && len != (uint32_t)n) {
        send_err(c->fd, "packet length does not match");
        return false;
    }
    const uint8_t* b = pkt + 8;
    if (!memcmp(h.type, "JOB ", 4)) {
        if (c->job >= 0 || c->failed) { fail_client(c, "JOB inside a job"); return true; }
        handle_job(c, b, body);
    } else if (!memcmp(h.type, "PAGE", 4)) {
        handle_payload(c, true, h.len, b, body);
    } else if (!memcmp(h.type, "DATA", 4)) {
        handle_payload(c, false, h.len, b, body);
    } else if (!memcmp(h.type, "END ", 4)) {
        handle_end(c);
    } else if (!memcmp(h.type, "ABRT", 4)) {
        if (c->job >= 0) {
            logm("job %u abandoned (ABRT)", jobs[c->job].id);
            jobs[c->job].client = -1;
            remove_job(c->job);
            c->job = -1;
        }
        c->failed = false;
    } else if (!memcmp(h.type, "LIST", 4)) {
        handle_list(c);
    } else if (!memcmp(h.type, "CNCL", 4)) {
        handle_cancel(c, b, body);
    } else {
        send_err(c->fd, "unknown packet type");
    }
    return true;
}

// ---------------------------------------------------------------- worker

volatile sig_atomic_t worker_cancel;
void on_worker_term(int) { worker_cancel = 1; }

// Waits for a child; a cancel request kills it
int wait_child(pid_t pid)
{
    int st = 0;
    for (;;) {
        pid_t r = waitpid(pid, &st, 0);
        if (r == pid) return st;
        if (r < 0 && errno != EINTR) return -1;
        if (worker_cancel) kill(pid, SIGKILL);
    }
}

// Reads what a child wrote to its pipe (after it exited)
void read_pipe(int fd, char* out, size_t n)
{
    size_t got = 0;
    out[0] = 0;
    while (got + 1 < n) {
        ssize_t r = read(fd, out + got, n - 1 - got);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        got += (size_t)r;
    }
    out[got] = 0;
}

void describe_status(int st, char* out, size_t n)
{
    if (WIFSIGNALED(st)) {
        int sig = WTERMSIG(st);
        snprintf(out, n, "%s (signal %d)", sig == SIGXCPU ? "took too long" : sig == SIGSYS ? "was stopped by the sandbox" : "crashed", sig);
    } else {
        snprintf(out, n, "failed (status %d)", WIFEXITED(st) ? WEXITSTATUS(st) : -1);
    }
}

// The converter, in a confined child. out_fd receives the PDF.
bool convert_job(const Job* j, int data_fd, unsigned long size, int out_fd, char* msg, size_t msgsz)
{
    int p[2];
    if (pipe(p)) { snprintf(msg, msgsz, "pipe: %s", strerror(errno)); return false; }
    long now = (long)time(0);
    pid_t pid = fork();
    if (pid < 0) {
        snprintf(msg, msgsz, "fork: %s", strerror(errno));
        close(p[0]); close(p[1]);
        return false;
    }
    if (pid == 0) {
        signal(SIGTERM, SIG_DFL);
        const uint8_t* map = 0;
        if (size) {
            map = (const uint8_t*)mmap(0, size, PROT_READ, MAP_PRIVATE, data_fd, 0);
            if (map == MAP_FAILED) _exit(3);
        }
        if (!fds_to_3_4(out_fd, p[1])) _exit(3);
        sb_close_from(5, -1);
        if (!sb_drop(NOBODY, NOBODY)) _exit(4);
        sb_limits(3600, 512ul << 20, size + (96ul << 20), 5);
        char note[600] = "";
        if (!sb_seccomp_convert()) strcpy(note, "(no seccomp filter) ");
        size_t nl = strlen(note);
        bool ok = convert_picts(3, map, j->offs, j->pages, j->page_w, j->page_h, j->name, j->app, now,
                                note + nl, sizeof note - nl);
        mp_write_all(4, note, strlen(note));
        _exit(ok ? 0 : 2);
    }
    close(p[1]);
    int st = wait_child(pid);
    char note[600];
    read_pipe(p[0], note, sizeof note);
    close(p[0]);
    if (worker_cancel) { snprintf(msg, msgsz, "cancelled"); return false; }
    if (st < 0 || !WIFEXITED(st) || WEXITSTATUS(st)) {
        char d[100];
        describe_status(st, d, sizeof d);
        snprintf(msg, msgsz, "conversion %s%s%s", d, note[0] ? ": " : "", note);
        return false;
    }
    if (note[0]) snprintf(msg, msgsz, "notes: %s", note);
    return true;
}

bool send_job(const Job* j, const char* user, int fd, unsigned long size, const char* format, char* msg, size_t msgsz)
{
    int p[2];
    if (pipe(p)) { snprintf(msg, msgsz, "pipe: %s", strerror(errno)); return false; }
    pid_t pid = fork();
    if (pid < 0) {
        snprintf(msg, msgsz, "fork: %s", strerror(errno));
        close(p[0]); close(p[1]);
        return false;
    }
    if (pid == 0) {
        signal(SIGTERM, SIG_DFL);
        // only the document and the message pipe
        if (!fds_to_3_4(fd, p[1])) _exit(3);
        sb_close_from(5, -1);
        if (!sb_drop(NOBODY, NOBODY)) _exit(4);
        sb_limits(3600, 0, 0, 64);
        NetJob nj = { 3, size, j->id, user, j->name, format };
        char err[300];
        bool ok = net_send(j->pkind, j->addr, &nj, err, sizeof err);
        if (!ok) mp_write_all(4, err, strlen(err));
        _exit(ok ? 0 : 2);
    }
    close(p[1]);
    int st = wait_child(pid);
    char err[300];
    read_pipe(p[0], err, sizeof err);
    close(p[0]);
    if (worker_cancel) { snprintf(msg, msgsz, "cancelled"); return false; }
    if (st < 0 || !WIFEXITED(st) || WEXITSTATUS(st)) {
        if (err[0]) snprintf(msg, msgsz, "%s: %s", j->printer, err);
        else { char d[100]; describe_status(st, d, sizeof d); snprintf(msg, msgsz, "sending %s", d); }
        return false;
    }
    snprintf(msg, msgsz, "sent to %s", j->printer);
    return true;
}

// Opens (making them if needed) the folders of `path` below `base`
// without following symbolic links. Runs with the user's fsuid.
int open_folder(int base, const char* path, char* err, size_t errsz)
{
    int fd = dup(base);
    if (fd < 0) return -1;
    char comp[256];
    const char* p = path;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char* e = p;
        while (*e && *e != '/') e++;
        size_t n = (size_t)(e - p);
        if (n >= sizeof comp) { close(fd); snprintf(err, errsz, "folder name too long"); return -1; }
        memcpy(comp, p, n);
        comp[n] = 0;
        p = e;
        if (!strcmp(comp, ".")) continue;
        if (!strcmp(comp, "..")) { close(fd); snprintf(err, errsz, "the PDF folder must not contain \"..\""); return -1; }
        int nfd = openat(fd, comp, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (nfd < 0 && errno == ENOENT) {
            if (mkdirat(fd, comp, 0755) && errno != EEXIST) {
                snprintf(err, errsz, "cannot make folder %s: %s", comp, strerror(errno));
                close(fd);
                return -1;
            }
            nfd = openat(fd, comp, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        }
        if (nfd < 0) {
            snprintf(err, errsz, "cannot open folder %s: %s", comp,
                     errno == ELOOP || errno == ENOTDIR ? "not a folder (links are not followed)" : strerror(errno));
            close(fd);
            return -1;
        }
        close(fd);
        fd = nfd;
    }
    return fd;
}

bool rename_unique(int dirfd, const char* tmp, const char* base, char* final, size_t finalsz)
{
    for (int k = 1; k < 1000; k++) {
        if (k == 1) snprintf(final, finalsz, "%s.pdf", base);
        else snprintf(final, finalsz, "%s %d.pdf", base, k);
#ifdef SYS_renameat2
        long r = syscall(SYS_renameat2, dirfd, tmp, dirfd, final, 1 /* RENAME_NOREPLACE */);
        if (r == 0) return true;
        if (errno == EEXIST) continue;
        if (errno != ENOSYS && errno != EINVAL) return false;
#endif
        if (linkat(dirfd, tmp, dirfd, final, 0) == 0) {
            unlinkat(dirfd, tmp, 0);
            return true;
        }
        if (errno != EEXIST) return false;
    }
    errno = EEXIST;
    return false;
}

// PDF printer: the file goes into the user's PDF folder
bool save_pdf(const Job* j, const PwEnt* pw, int data_fd, unsigned long size, char* msg, size_t msgsz)
{
    // (The forked worker: drop root's other groups too, so only the
    // user's own rights reach the PDF folder.)
    gid_t only = pw->gid;
    if (geteuid() == 0 && setgroups(1, &only)) {
        snprintf(msg, msgsz, "cannot take the user's rights");
        return false;
    }
    setfsgid(pw->gid);
    setfsuid(pw->uid);
    if (geteuid() == 0 && ((unsigned)setfsuid((uid_t)-1) != pw->uid || (unsigned)setfsgid((gid_t)-1) != pw->gid)) {
        snprintf(msg, msgsz, "cannot take the user's rights");
        return false;
    }
    int home = open(pw->home, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (home < 0) { snprintf(msg, msgsz, "cannot open home folder %s: %s", pw->home, strerror(errno)); return false; }
    UserPrefs up;
    char text[4097];
    text[0] = 0;
    int pf = openat(home, ".macprint", O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
    if (pf >= 0) {
        struct stat st;
        if (fstat(pf, &st) == 0 && S_ISREG(st.st_mode)) read_pipe(pf, text, sizeof text);
        close(pf);
    }
    prefs_parse(text, &up);
    const char* folder = up.pdf_folder[0] ? up.pdf_folder : "Documents/Printed";
    int base = home;
    bool abs = folder[0] == '/';
    if (folder[0] == '~' && (folder[1] == '/' || !folder[1])) folder += 1;
    else if (abs) base = open("/", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    char err[200] = "";
    int dir = base >= 0 ? open_folder(base, folder, err, sizeof err) : -1;
    if (base != home && base >= 0) close(base);
    close(home);
    if (dir < 0) { snprintf(msg, msgsz, "PDF folder %s: %s", folder, err[0] ? err : strerror(errno)); return false; }
    struct stat st;
    if (fstat(dir, &st) || st.st_uid != pw->uid) {
        close(dir);
        snprintf(msg, msgsz, "the PDF folder %s does not belong to the user", folder);
        return false;
    }
    char tmp[64];
    snprintf(tmp, sizeof tmp, ".macprint-%u.part", j->id);
    int out = openat(dir, tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (out < 0 && errno == EEXIST) {
        unlinkat(dir, tmp, 0);
        out = openat(dir, tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    }
    if (out < 0) { snprintf(msg, msgsz, "cannot make a file in %s: %s", folder, strerror(errno)); close(dir); return false; }
    fchmod(out, 0644);
    bool ok;
    char note[600] = "";
    if (j->kind == MP_KIND_PICT) {
        ok = convert_job(j, data_fd, size, out, note, sizeof note);
    } else {
        // a PDF: copy it
        static uint8_t b[16384];
        unsigned long left = size;
        off_t at = 0;
        ok = true;
        while (ok && left) {
            ssize_t r = pread(data_fd, b, left < sizeof b ? left : sizeof b, at);
            if (r < 0 && errno == EINTR) continue;
            if (r <= 0 || !mp_write_all(out, b, (size_t)r)) { ok = false; snprintf(note, sizeof note, "write: %s", strerror(errno)); }
            at += r > 0 ? r : 0;
            left -= r > 0 ? (unsigned long)r : 0;
        }
    }
    if (ok && fsync(out)) { ok = false; snprintf(note, sizeof note, "write: %s", strerror(errno)); }
    if (close(out)) ok = false;
    if (!ok || worker_cancel) {
        unlinkat(dir, tmp, 0);
        close(dir);
        snprintf(msg, msgsz, "%s", worker_cancel ? "cancelled" : note);
        return false;
    }
    char base_name[200], final[260];
    mp_safe_filename(j->name, base_name, 120);
    if (!rename_unique(dir, tmp, base_name, final, sizeof final)) {
        snprintf(msg, msgsz, "cannot name the PDF: %s", strerror(errno));
        unlinkat(dir, tmp, 0);
        close(dir);
        return false;
    }
    close(dir);
    snprintf(msg, msgsz, "saved %s in %s%s%s", final, folder, note[0] ? "; " : "", note);
    return true;
}

// Runs in the forked worker; returns the exit status
int run_job(const Job* j, char* msg, size_t msgsz)
{
    PwEnt pw;
    if (!mp_getpw_uid(opt.passwd, j->uid, &pw)) {
        if (j->uid != 0) { snprintf(msg, msgsz, "uid %u is not in %s", j->uid, opt.passwd); return 1; }
        pw.uid = 0; pw.gid = 0;
        strcpy(pw.name, "root");
        strcpy(pw.home, "/root");
    }
    char p[64];
    spool_name(p, sizeof p, j->id, "data");
    int fd = openat(spool_fd, p, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    struct stat st;
    if (fd < 0 || fstat(fd, &st)) { snprintf(msg, msgsz, "spool file missing"); return 1; }
    unsigned long size = (unsigned long)st.st_size;
    if (j->pkind == PK_PDF) return save_pdf(j, &pw, fd, size, msg, msgsz) ? 0 : 1;
    if (j->kind == MP_KIND_PICT) {
        spool_name(p, sizeof p, j->id, "out.pdf");
        int out = openat(spool_fd, p, O_RDWR | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (out < 0) { snprintf(msg, msgsz, "cannot make the PDF in the spool folder"); return 1; }
        char note[600];
        if (!convert_job(j, fd, size, out, note, sizeof note)) { snprintf(msg, msgsz, "%s", note); return 1; }
        close(fd);
        fd = out;
        if (fstat(fd, &st)) return 1;
        size = (unsigned long)st.st_size;
    }
    const char* fmt = j->kind == MP_KIND_PS ? "application/postscript" : "application/pdf";
    return send_job(j, pw.name, fd, size, fmt, msg, msgsz) ? 0 : 1;
}

void start_worker(int ji)
{
    Job* j = &jobs[ji];
    int p[2];
    if (pipe2(p, O_CLOEXEC)) return;
    pid_t pid = fork();
    if (pid < 0) {
        close(p[0]); close(p[1]);
        return;
    }
    if (pid == 0) {
        setpgid(0, 0);
        struct sigaction sa;
        memset(&sa, 0, sizeof sa);
        sa.sa_handler = on_worker_term;
        sigaction(SIGTERM, &sa, 0);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGINT, SIG_IGN);
        // only the message pipe and the spool folder stay open
        if (!fds_to_3_4(p[1], spool_fd)) _exit(1);
        spool_fd = 4;
        sb_close_from(5, -1);
        setpriority(PRIO_PROCESS, 0, 10);
        char msg[600] = "";
        int rc = run_job(j, msg, sizeof msg);
        mp_write_all(3, msg, strlen(msg));
        _exit(rc);
    }
    setpgid(pid, pid);
    close(p[1]);
    fcntl(p[0], F_SETFL, O_NONBLOCK);
    j->msg_fd = p[0];
    j->worker = pid;
    j->state = MP_STATE_PRINTING;
    logm("job %u printing (worker %d)", j->id, (int)pid);
}

void schedule()
{
    int best = -1;
    for (int i = 0; i < MAX_JOBS; i++) {
        if (!jobs[i].used) continue;
        if (jobs[i].state == MP_STATE_PRINTING) return;
        if (jobs[i].state == MP_STATE_QUEUED && (best < 0 || jobs[i].seq < jobs[best].seq)) best = i;
    }
    if (best >= 0) start_worker(best);
}

void reap()
{
    for (;;) {
        int st;
        pid_t pid = waitpid(-1, &st, WNOHANG);
        if (pid <= 0) return;
        for (int i = 0; i < MAX_JOBS; i++) {
            Job* j = &jobs[i];
            if (!j->used || j->worker != pid) continue;
            char msg[600] = "";
            if (j->msg_fd >= 0) read_pipe(j->msg_fd, msg, sizeof msg);
            j->worker = 0;
            if (j->cancel) {
                logm("job %u cancelled", j->id);
                remove_job(i);
            } else if (WIFEXITED(st) && WEXITSTATUS(st) == 0) {
                logm("job %u done: %s", j->id, msg);
                remove_job(i);
            } else {
                if (!msg[0]) describe_status(st, msg, sizeof msg);
                logm("job %u failed: %s", j->id, msg);
                j->state = MP_STATE_FAILED;
                j->ended = time(0);
                mp_strlcpy_utf8(j->msg, msg, sizeof j->msg);
                if (j->msg_fd >= 0) close(j->msg_fd);
                j->msg_fd = -1;
                remove_spool(j->id);
                j->bytes = 0;
            }
        }
    }
}

// How long poll() may sleep: until the first client or failed job runs
// out its time, or for ever. SIGCHLD and SIGTERM still wake it through
// sig_pipe. It woke once a second before, which on a 16 MHz 68030 cost
// about 0.5% of the processor with nothing to print. -1 for ever.
int poll_timeout(time_t now)
{
    if (opt.tick) return 1000;
    long wait = -1;
    for (int i = 0; i < nclients; i++)
        if (clients[i].job >= 0 || clients[i].failed) {
            long t = (long)(clients[i].last + IDLE_TIMEOUT - now) + 1;
            if (wait < 0 || t < wait) wait = t;
        }
    for (int i = 0; i < MAX_JOBS; i++) {
        // a worker that could not start (fork or pipe failed): retry
        if (jobs[i].used && jobs[i].state == MP_STATE_QUEUED) return 1000;
        if (jobs[i].used && jobs[i].state == MP_STATE_FAILED) {
            long t = (long)(jobs[i].ended + FAILED_KEEP - now) + 1;
            if (wait < 0 || t < wait) wait = t;
        }
    }
    if (wait < 0) return -1;
    if (wait < 1) wait = 1;
    return wait > 3600 ? 3600000 : (int)(wait * 1000);
}

// ---------------------------------------------------------------- set-up

void on_signal(int sig)
{
    if (sig == SIGTERM || sig == SIGINT) got_term = 1;
    int e = errno;
    if (sig_pipe[1] >= 0) { char c = 0; ssize_t r = write(sig_pipe[1], &c, 1); (void)r; }
    errno = e;
}

bool secure_dir(const char* path, mode_t mode)
{
    if (mkdir(path, mode) && errno != EEXIST) return false;
    struct stat st;
    if (lstat(path, &st) || !S_ISDIR(st.st_mode) || st.st_uid != geteuid()) return false;
    return chmod(path, mode) == 0;
}

void clean_spool()
{
    DIR* d = fdopendir(dup(spool_fd));
    if (!d) return;
    struct dirent* e;
    while ((e = readdir(d))) {
        char* end;
        unsigned long id = strtoul(e->d_name, &end, 10);
        if (*end || !id) continue;
        remove_spool((uint32_t)id);
    }
    closedir(d);
}

int usage()
{
    fprintf(stderr,
            "usage: macprintd [-f] [-t] [-T] [-S socket] [-d spool] [-c printers.conf]\n"
            "                 [-p passwd] [-l logfile] [-B spool-MB]\n");
    return 2;
}

} // namespace

int macprintd_main(int argc, char** argv)
{
    int c;
    while ((c = getopt(argc, argv, "ftTS:d:c:p:l:B:")) != -1) {
        switch (c) {
        case 'f': opt.foreground = true; break;
        case 't': opt.tick = true; break;
        case 'T': opt.test = true; break;
        case 'S': opt.sock = optarg; break;
        case 'd': opt.spool = optarg; break;
        case 'c': opt.conf = optarg; break;
        case 'p': opt.passwd = optarg; break;
        case 'l': opt.log = optarg; break;
        case 'B': opt.spool_budget = strtoul(optarg, 0, 10) << 20; break;
        default: return usage();
        }
    }
    if (geteuid() != 0 && !opt.test) {
        fprintf(stderr, "macprintd: must run as root (or -T for tests)\n");
        return 1;
    }
    umask(077);
    for (int i = 0; i < MAX_JOBS; i++) { jobs[i].data_fd = jobs[i].msg_fd = -1; jobs[i].client = -1; }
    if (strlen(opt.sock) >= sizeof(((struct sockaddr_un*)0)->sun_path)) {
        fprintf(stderr, "macprintd: socket path too long\n");
        return 1;
    }
    // the socket's folder, e.g. /run/macprint (root's, 0755)
    char sdir[256];
    snprintf(sdir, sizeof sdir, "%s", opt.sock);
    char* slash = strrchr(sdir, '/');
    if (slash && slash != sdir) {
        *slash = 0;
        if (!secure_dir(sdir, 0755)) { fprintf(stderr, "macprintd: %s: not a safe folder\n", sdir); return 1; }
    }
    if (!secure_dir(opt.spool, 0700)) { fprintf(stderr, "macprintd: %s: not a safe folder\n", opt.spool); return 1; }
    spool_fd = open(opt.spool, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (spool_fd < 0) { perror(opt.spool); return 1; }
    clean_spool();

    struct sockaddr_un sa;
    memset(&sa, 0, sizeof sa);
    sa.sun_family = AF_UNIX;
    strcpy(sa.sun_path, opt.sock);
    // another macprintd?
    int probe = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (probe >= 0 && connect(probe, (struct sockaddr*)&sa, sizeof sa) == 0) {
        fprintf(stderr, "macprintd: already running on %s\n", opt.sock);
        return 1;
    }
    if (probe >= 0) close(probe);
    struct stat st;
    if (lstat(opt.sock, &st) == 0) {
        if (!S_ISSOCK(st.st_mode)) { fprintf(stderr, "macprintd: %s exists and is not a socket\n", opt.sock); return 1; }
        unlink(opt.sock);
    }
    listen_fd = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (listen_fd < 0 || bind(listen_fd, (struct sockaddr*)&sa, sizeof sa) || chmod(opt.sock, 0666) || listen(listen_fd, 16)) {
        perror("macprintd: socket");
        return 1;
    }
    if (pipe2(sig_pipe, O_CLOEXEC | O_NONBLOCK)) return 1;
    struct sigaction sg;
    memset(&sg, 0, sizeof sg);
    sg.sa_handler = on_signal;
    sigaction(SIGCHLD, &sg, 0);
    sigaction(SIGTERM, &sg, 0);
    sigaction(SIGINT, &sg, 0);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGHUP, SIG_IGN);

    if (!opt.foreground) {
        int lf = open(opt.log, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0640);
        pid_t pid = fork();
        if (pid < 0) return 1;
        if (pid > 0) _exit(0);
        setsid();
        if (chdir("/")) {}
        int nul = open("/dev/null", O_RDWR);
        if (nul >= 0) { dup2(nul, 0); dup2(nul, 1); dup2(nul, 2); if (nul > 2) close(nul); }
        if (lf >= 0) { log_fd = lf; }
    }
    logm("started (pid %d) on %s, spool %s", (int)getpid(), opt.sock, opt.spool);

    struct pollfd pfd[2 + MAX_CLIENTS];
    while (!got_term) {
        pfd[0].fd = listen_fd; pfd[0].events = POLLIN;
        pfd[1].fd = sig_pipe[0]; pfd[1].events = POLLIN;
        for (int i = 0; i < nclients; i++) { pfd[2 + i].fd = clients[i].fd; pfd[2 + i].events = POLLIN; }
        int n = poll(pfd, 2 + nclients, poll_timeout(time(0)));
        if (n < 0 && errno != EINTR) break;
        if (n > 0 && (pfd[1].revents & POLLIN)) {
            char t[64];
            while (read(sig_pipe[0], t, sizeof t) > 0) {}
        }
        reap();
        if (got_term) break;
        time_t now = time(0);
        // clients, from the back so that closing one does not skip another
        int had = nclients;
        for (int i = had - 1; i >= 0; i--) {
            if (n <= 0 || !(pfd[2 + i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            bool keep = true;
            for (int k = 0; k < 16 && keep && i < nclients; k++) {
                size_t before = nclients;
                keep = handle_packet(i);
                if (before != (size_t)nclients) break;
                // stop when no more packets are waiting
                struct pollfd q = { clients[i].fd, POLLIN, 0 };
                if (poll(&q, 1, 0) <= 0 || !(q.revents & POLLIN)) break;
            }
            if (!keep) close_client(i);
        }
        if (n > 0 && (pfd[0].revents & POLLIN)) {
            for (;;) {
                int fd = accept4(listen_fd, 0, 0, SOCK_CLOEXEC | SOCK_NONBLOCK);
                if (fd < 0) break;
                struct ucred cr;
                socklen_t cl = sizeof cr;
                if (nclients == MAX_CLIENTS || getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &cl)) {
                    send_err(fd, "too many connections");
                    close(fd);
                    continue;
                }
                Client* c = &clients[nclients++];
                memset(c, 0, sizeof *c);
                c->fd = fd;
                c->uid = cr.uid;
                c->gid = cr.gid;
                c->job = -1;
                c->last = now;
            }
        }
        for (int i = nclients - 1; i >= 0; i--)
            if ((clients[i].job >= 0 || clients[i].failed) && now - clients[i].last > IDLE_TIMEOUT) close_client(i);
        for (int i = 0; i < MAX_JOBS; i++)
            if (jobs[i].used && jobs[i].state == MP_STATE_FAILED && now - jobs[i].ended > FAILED_KEEP) remove_job(i);
        schedule();
    }
    logm("stopping");
    for (int i = 0; i < MAX_JOBS; i++)
        if (jobs[i].used && jobs[i].worker > 0) kill(-jobs[i].worker, SIGTERM);
    for (int i = 0; i < MAX_JOBS; i++) {
        if (jobs[i].used && jobs[i].worker > 0) waitpid(jobs[i].worker, 0, 0);
        jobs[i].client = -1;
        remove_job(i);
    }
    unlink(opt.sock);
    return 0;
}
