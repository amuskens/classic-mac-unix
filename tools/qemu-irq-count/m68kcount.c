// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * m68kcount: a QEMU TCG plugin for m68k Linux guests (q800) that counts,
 * per Linux thread, the instructions it runs in user and supervisor mode,
 * its kernel entries by exception vector, and the privileged and
 * FPU-state instructions it executes. Made to count what the macbox Mac
 * thread does per Mac 60 Hz interrupt while the Mac computes. Counts
 * only: nothing here is a timing of a real 68040. See README.md.
 *
 * How it attributes work to threads: the kernel keeps every thread's
 * kernel stack in one THREAD_SIZE (8 KB) block, so the supervisor stack
 * pointer rounded down to 8 KB names the thread. It is read in the
 * discontinuity callback of every exception and interrupt (from the frame
 * the CPU has just pushed: old SR, PC and the format/vector word) and in
 * every supervisor RTE. Between those points the last thread seen gets the
 * instructions. Supervisor/user mode is read at translation time (m68k
 * translation blocks are keyed by SR[S]).
 *
 * Args (comma separated, -plugin m68kcount.so,out=PREFIX,...):
 *   out=<prefix>  output prefix (default "m68kcount")
 *   iv=<s>        seconds between automatic dumps (default 0 = none)
 *   lowpc=<hex>   user PCs below this count as Mac code (default 40000000)
 *
 * A dump is also written whenever the file PREFIX.req appears: its first
 * line is the label, and the file is removed. Dumps go to PREFIX.dump.
 */
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

#define THREAD_MASK 0xffffe000u	/* THREAD_SIZE 8 KB */
#define NTHR 1024
#define NVEC 256

/* privileged/FPU-state classes */
enum {
    P_MOVE_FROM_SR, P_MOVE_TO_SR, P_ANDI_SR, P_ORI_SR, P_EORI_SR,
    P_MOVE_USP, P_RTE, P_STOP, P_RESET, P_MOVEC, P_MOVES,
    P_CINV_CPUSH, P_PFLUSH_PTEST, P_FSAVE, P_FRESTORE,
    P_ALINE, P_EMULOP, P_TRAP, P_ILLEGAL, P_MOVE_FROM_CCR, NP
};
static const char *pname[NP] = {
    "move_from_sr", "move_to_sr", "andi_sr", "ori_sr", "eori_sr",
    "move_usp", "rte", "stop", "reset", "movec", "moves",
    "cinv_cpush", "pflush_ptest", "fsave", "frestore",
    "aline", "emulop", "trap", "illegal", "move_from_ccr"
};

typedef struct {
    uint32_t id;		/* kernel stack base; 0 = free slot */
    uint64_t ins_ulow, ins_uhigh, ins_s;
    uint64_t tb_u, tb_s;
    uint64_t ent_u[NVEC];	/* kernel entries from user mode by vector */
    uint64_t ent_s[NVEC];	/* exceptions/interrupts taken in supervisor mode */
    uint64_t priv_u[NP], priv_s[NP];	/* executions by class and mode */
    uint64_t rte_to_user, rte_redirect;
    /* kernel episodes (entry from user mode to the RTE back to user mode)
     * by entry vector and what ran: bit 0 the ADB handler, bit 1 the
     * timer handler; count and supervisor instructions */
    uint64_t ep_n[NVEC * 4], ep_ins[NVEC * 4];
    /* Mac interrupt episodes (irqpc= to the return to the interrupted PC) */
    uint64_t mi_n, mi_ulow, mi_uhigh, mi_s, mi_ent, mi_abort;
} Thr;

static Thr thr[NTHR];
static Thr *cur;
static uint64_t disc_bad, disc_int, disc_exc, disc_host, unattributed;
static uint32_t last_entry_pc;	/* user PC of the last entry from user mode */
static int last_entry_user;
static char *outp;
static FILE *fdump;
static double iv, t0;
static uint32_t lowpc = 0x40000000;
static struct qemu_plugin_register *reg_sp, *reg_sr;
static GByteArray *rbuf;
static GHashTable *site_ht;	/* (vec<<32|pc) -> count, user entries; and redirect targets */
static uint64_t ins_all;	/* every instruction of the guest */
#define NREG 512	/* user PCs below 32 MB in 64 KB blocks */
static uint64_t region[NREG + 1];
static volatile int want_ticks;
static uint32_t mac_ticks;	/* the Mac's Ticks ($16A), read from a user TB below lowpc */
static uint64_t mac_ticks_ins;	/* ins_all when it was read */
static uint32_t adb_pc, timer_pc, irq_pc;
/* the current kernel episode */
static Thr *ep_thr;
static int ep_vec = -1, ep_flags;
static uint64_t ep_s0;	/* ep_thr->ins_s at its start */
/* the current Mac interrupt episode */
static Thr *mi_thr;
static uint32_t mi_ret;
static uint64_t mi_ulow0, mi_uhigh0, mi_s0, mi_ent0, mi_ins0;
static uint64_t ent_total(Thr *t)
{
    uint64_t n = 0;
    for (int v = 0; v < NVEC; v++) {
        n += t->ent_u[v];
    }
    return n;
}
static pthread_mutex_t dump_lock = PTHREAD_MUTEX_INITIALIZER;

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

static Thr *thr_get(uint32_t id)
{
    uint32_t h = (id >> 13) * 2654435761u;
    for (int k = 0; k < NTHR; k++) {
        Thr *t = &thr[(h + k) % NTHR];
        if (t->id == id) {
            return t;
        }
        if (t->id == 0) {
            t->id = id;
            return t;
        }
    }
    return &thr[0];
}

static uint32_t rdreg(struct qemu_plugin_register *r)
{
    g_byte_array_set_size(rbuf, 0);
    if (!qemu_plugin_read_register(r, rbuf)) {
        return 0;
    }
    int n = rbuf->len;
    if (n < 4) {
        return n == 2 ? (rbuf->data[0] << 8 | rbuf->data[1]) : 0;
    }
    return (uint32_t)rbuf->data[0] << 24 | rbuf->data[1] << 16 | rbuf->data[2] << 8 | rbuf->data[3];
}

static int rdmem(uint32_t a, void *p, size_t n)
{
    g_byte_array_set_size(rbuf, 0);
    if (!qemu_plugin_read_memory_vaddr(a, rbuf, n) || rbuf->len < n) {
        return 0;
    }
    memcpy(p, rbuf->data, n);
    return 1;
}

static void site_add(uint64_t key)
{
    uint64_t *v = g_hash_table_lookup(site_ht, &key);
    if (!v) {
        uint64_t *k = g_new(uint64_t, 1);
        *k = key;
        v = g_new0(uint64_t, 1);
        g_hash_table_insert(site_ht, k, v);
    }
    (*v)++;
}

/* site keys: bits 56-63 kind (1 = user entry, 2 = rte redirect target), 32-47 vector, 0-31 pc */
static void discon_cb(unsigned int vcpu, enum qemu_plugin_discon_type type,
                      uint64_t from_pc, uint64_t to_pc, void *ud)
{
    if (type == QEMU_PLUGIN_DISCON_INTERRUPT) {
        disc_int++;
    } else if (type == QEMU_PLUGIN_DISCON_EXCEPTION) {
        disc_exc++;
    } else {
        disc_host++;
    }
    uint32_t sp = rdreg(reg_sp);
    uint8_t f[8];
    if (!rdmem(sp, f, 8)) {
        if (disc_bad < 20) {
            fprintf(stderr, "m68kcount: bad discon type %d from %08x to %08x sp %08x sr %04x reglen %u\n",
                    type, (unsigned)from_pc, (unsigned)to_pc, sp, rdreg(reg_sr), rbuf->len);
        }
        disc_bad++;
        return;
    }
    uint16_t osr = f[0] << 8 | f[1];
    uint16_t fv = f[6] << 8 | f[7];
    unsigned vec = (fv & 0xfff) >> 2;
    cur = thr_get(sp & THREAD_MASK);
    if (osr & 0x2000) {
        cur->ent_s[vec]++;
    } else {
        cur->ent_u[vec]++;
        ep_thr = cur;
        ep_vec = vec;
        ep_flags = 0;
        ep_s0 = cur->ins_s;
        last_entry_pc = (uint32_t)from_pc;
        last_entry_user = 1;
        if ((uint32_t)from_pc < lowpc) {
            site_add(1ull << 56 | (uint64_t)vec << 32 | (uint32_t)from_pc);
        }
    }
}

/* supervisor RTE: who returns, and to where */
static void rte_cb(unsigned int vcpu, void *ud)
{
    uint32_t sp = rdreg(reg_sp);
    uint8_t f[6];
    cur = thr_get(sp & THREAD_MASK);
    if (!rdmem(sp, f, 6)) {
        return;
    }
    uint16_t nsr = f[0] << 8 | f[1];
    uint32_t npc = (uint32_t)f[2] << 24 | f[3] << 16 | f[4] << 8 | f[5];
    if (!(nsr & 0x2000)) {
        if (ep_thr && ep_vec >= 0) {
            int k = ep_vec * 4 + ep_flags;
            ep_thr->ep_n[k]++;
            ep_thr->ep_ins[k] += ep_thr->ins_s - ep_s0;
        }
        ep_vec = -1;
        if (mi_thr == cur && npc == mi_ret) {
            cur->mi_n++;
            cur->mi_ulow += cur->ins_ulow - mi_ulow0;
            cur->mi_uhigh += cur->ins_uhigh - mi_uhigh0;
            cur->mi_s += cur->ins_s - mi_s0;
            cur->mi_ent += ent_total(cur) - mi_ent0;
            mi_thr = NULL;
        } else if (mi_thr && ins_all - mi_ins0 > 2000000) {
            mi_thr->mi_abort++;
            mi_thr = NULL;
        }
        if (irq_pc && npc == irq_pc && !mi_thr && last_entry_user) {
            mi_thr = cur;
            mi_ret = last_entry_pc;
            mi_ulow0 = cur->ins_ulow;
            mi_uhigh0 = cur->ins_uhigh;
            mi_s0 = cur->ins_s;
            mi_ent0 = ent_total(cur);
            mi_ins0 = ins_all;
        }
        cur->rte_to_user++;
        /* returns to somewhere other than the entry PC or the next few
         * instructions: a redirect (signal, A-line dispatch, Mac interrupt) */
        if (last_entry_user && (npc < last_entry_pc || npc > last_entry_pc + 10) && npc < lowpc) {
            cur->rte_redirect++;
            site_add(2ull << 56 | npc);
        }
        last_entry_user = 0;
    }
}

typedef struct {
    uint32_t n, pc;
    uint8_t s, low;
} TBI;

static void tb_cb(unsigned int vcpu, void *ud)
{
    TBI *b = ud;
    Thr *t = cur;
    ins_all += b->n;
    if (!b->s && b->low) {
        region[b->pc >> 16 < NREG ? b->pc >> 16 : NREG] += b->n;
        if (want_ticks) {
            uint8_t v[4];
            if (rdmem(0x16a, v, 4)) {
                mac_ticks = (uint32_t)v[0] << 24 | v[1] << 16 | v[2] << 8 | v[3];
                mac_ticks_ins = ins_all;
                want_ticks = 0;
            }
        }
    }
    if (!t) {
        unattributed += b->n;
        return;
    }
    if (b->s) {
        if (b->pc == adb_pc) {
            ep_flags |= 1;
        } else if (b->pc == timer_pc) {
            ep_flags |= 2;
        }
        t->ins_s += b->n;
        t->tb_s++;
    } else {
        if (b->low) {
            t->ins_ulow += b->n;
        } else {
            t->ins_uhigh += b->n;
        }
        t->tb_u++;
    }
}

static void priv_cb(unsigned int vcpu, void *ud)
{
    uintptr_t c = (uintptr_t)ud;
    Thr *t = cur;
    if (!t) {
        return;
    }
    if (c & 0x100) {
        t->priv_s[c & 0xff]++;
    } else {
        t->priv_u[c & 0xff]++;
    }
}

static int classify(uint16_t w, uint16_t w2)
{
    if ((w & 0xffc0) == 0x40c0) return P_MOVE_FROM_SR;
    if ((w & 0xffc0) == 0x42c0) return P_MOVE_FROM_CCR;
    if ((w & 0xffc0) == 0x46c0) return P_MOVE_TO_SR;
    if (w == 0x027c) return P_ANDI_SR;
    if (w == 0x007c) return P_ORI_SR;
    if (w == 0x0a7c) return P_EORI_SR;
    if ((w & 0xfff0) == 0x4e60) return P_MOVE_USP;
    if (w == 0x4e73) return P_RTE;
    if (w == 0x4e72) return P_STOP;
    if (w == 0x4e70) return P_RESET;
    if ((w & 0xfffe) == 0x4e7a) return P_MOVEC;
    if ((w & 0xff00) == 0x0e00 && (w & 0xc0) != 0xc0) return P_MOVES;
    if ((w & 0xff00) == 0xf400) return P_CINV_CPUSH;
    if ((w & 0xffc0) == 0xf500) return P_PFLUSH_PTEST;
    if ((w & 0xffc0) == 0xf540) return P_PFLUSH_PTEST;
    if ((w & 0xffc0) == 0xf300) return P_FSAVE;
    if ((w & 0xffc0) == 0xf340) return P_FRESTORE;
    if ((w & 0xf000) == 0xa000) return P_ALINE;
    if ((w & 0xff00) == 0x7100) return P_EMULOP;
    if ((w & 0xfff0) == 0x4e40) return P_TRAP;
    if (w == 0x4afc) return P_ILLEGAL;
    (void)w2;
    return -1;
}

static void tb_trans(struct qemu_plugin_tb *tb, void *ud)
{
    int s = (rdreg(reg_sr) & 0x2000) != 0;
    size_t n = qemu_plugin_tb_n_insns(tb);
    uint32_t pc = qemu_plugin_tb_vaddr(tb);
    TBI *b = g_new0(TBI, 1);
    b->n = n;
    b->s = s;
    b->low = pc < lowpc;
    b->pc = pc;
    qemu_plugin_register_vcpu_tb_exec_cb(tb, tb_cb, QEMU_PLUGIN_CB_NO_REGS, b);
    for (size_t i = 0; i < n; i++) {
        struct qemu_plugin_insn *in = qemu_plugin_tb_get_insn(tb, i);
        uint8_t d[4] = {0};
        size_t got = qemu_plugin_insn_data(in, d, 4);
        if (got < 2) {
            continue;
        }
        int c = classify(d[0] << 8 | d[1], d[2] << 8 | d[3]);
        if (c < 0) {
            continue;
        }
        qemu_plugin_register_vcpu_insn_exec_cb(in, priv_cb, QEMU_PLUGIN_CB_NO_REGS,
                                               (void *)(uintptr_t)(c | (s ? 0x100 : 0)));
        if (s && c == P_RTE) {
            qemu_plugin_register_vcpu_insn_exec_cb(in, rte_cb, QEMU_PLUGIN_CB_R_REGS, NULL);
        }
    }
}

static void dump(const char *label)
{
    pthread_mutex_lock(&dump_lock);
    double t = now() - t0;
    fprintf(fdump, "D %s %.3f ins %llu macticks %u ticksins %llu int %llu exc %llu host %llu bad %llu unattr %llu\n", label, t,
            (unsigned long long)ins_all, mac_ticks, (unsigned long long)mac_ticks_ins,
            (unsigned long long)disc_int, (unsigned long long)disc_exc,
            (unsigned long long)disc_host, (unsigned long long)disc_bad,
            (unsigned long long)unattributed);
    for (int k = 0; k < NTHR; k++) {
        Thr *h = &thr[k];
        if (!h->id) {
            continue;
        }
        fprintf(fdump, "T %08x ulow %llu uhigh %llu s %llu tbu %llu tbs %llu rteu %llu redir %llu\n", h->id,
                (unsigned long long)h->ins_ulow, (unsigned long long)h->ins_uhigh,
                (unsigned long long)h->ins_s, (unsigned long long)h->tb_u,
                (unsigned long long)h->tb_s, (unsigned long long)h->rte_to_user,
                (unsigned long long)h->rte_redirect);
        GString *g = g_string_new("");
        for (int v = 0; v < NVEC; v++) {
            if (h->ent_u[v]) g_string_append_printf(g, " u%d=%llu", v, (unsigned long long)h->ent_u[v]);
            if (h->ent_s[v]) g_string_append_printf(g, " s%d=%llu", v, (unsigned long long)h->ent_s[v]);
        }
        for (int k = 0; k < NVEC * 4; k++) {
            if (h->ep_n[k]) g_string_append_printf(g, " e%d.%d=%llu/%llu", k / 4, k % 4,
                                                   (unsigned long long)h->ep_n[k], (unsigned long long)h->ep_ins[k]);
        }
        if (h->mi_n || h->mi_abort) {
            g_string_append_printf(g, " mi=%llu/%llu/%llu/%llu/%llu/%llu", (unsigned long long)h->mi_n,
                                   (unsigned long long)h->mi_ulow, (unsigned long long)h->mi_uhigh,
                                   (unsigned long long)h->mi_s, (unsigned long long)h->mi_ent,
                                   (unsigned long long)h->mi_abort);
        }
        for (int c = 0; c < NP; c++) {
            if (h->priv_u[c]) g_string_append_printf(g, " U:%s=%llu", pname[c], (unsigned long long)h->priv_u[c]);
            if (h->priv_s[c]) g_string_append_printf(g, " S:%s=%llu", pname[c], (unsigned long long)h->priv_s[c]);
        }
        if (g->len) {
            fprintf(fdump, "V %08x%s\n", h->id, g->str);
        }
        g_string_free(g, TRUE);
    }
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init(&it, site_ht);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        uint64_t key = *(uint64_t *)k, c = *(uint64_t *)v;
        if (c < 4) {
            continue;
        }
        fprintf(fdump, "S %d %u %08x %llu\n", (int)(key >> 56), (unsigned)(key >> 32) & 0xffff,
                (unsigned)key, (unsigned long long)c);
    }
    GString *r = g_string_new("R");
    for (int k = 0; k <= NREG; k++) {
        if (region[k]) {
            g_string_append_printf(r, " %x=%llu", k, (unsigned long long)region[k]);
        }
    }
    fprintf(fdump, "%s\nE\n", r->str);
    g_string_free(r, TRUE);
    fflush(fdump);
    pthread_mutex_unlock(&dump_lock);
}

/* a host thread that writes dumps on request (PREFIX.req) or every iv s;
 * the counters are read without a lock, so a dump can be a few
 * instructions off between its fields */
static void *watcher(void *p)
{
    char *req = g_strdup_printf("%s.req", outp);
    double last = now();
    for (;;) {
        usleep(50000);
        FILE *f = fopen(req, "r");
        if (f) {
            char label[128] = "req";
            if (fgets(label, sizeof label, f)) {
                label[strcspn(label, "\r\n ")] = 0;
            }
            fclose(f);
            unlink(req);
            want_ticks = 1;
            for (int k = 0; k < 40 && want_ticks; k++) {
                usleep(5000);
            }
            dump(label[0] ? label : "req");
        }
        if (iv > 0 && now() - last >= iv) {
            last = now();
            dump("auto");
        }
    }
    return NULL;
}

static void vcpu_init(unsigned int vcpu, void *ud)
{
    GArray *regs = qemu_plugin_get_registers();
    FILE *f = fopen(g_strdup_printf("%s.regs", outp), "w");
    for (guint i = 0; i < regs->len; i++) {
        qemu_plugin_reg_descriptor *d = &g_array_index(regs, qemu_plugin_reg_descriptor, i);
        if (f) {
            fprintf(f, "%s %s\n", d->name, d->feature ? d->feature : "");
        }
        if (!strcmp(d->name, "sp") || !strcmp(d->name, "a7")) {
            reg_sp = d->handle;
        }
        if (!strcmp(d->name, "ps") || !strcmp(d->name, "sr")) {
            reg_sr = d->handle;
        }
    }
    if (f) {
        fclose(f);
    }
    g_array_free(regs, TRUE);
    if (!reg_sp || !reg_sr) {
        fprintf(stderr, "m68kcount: no sp/sr register\n");
        exit(1);
    }
}

static void at_exit(void *p)
{
    dump("exit");
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info,
                                           int argc, char **argv)
{
    outp = g_strdup("m68kcount");
    for (int i = 0; i < argc; i++) {
        if (g_str_has_prefix(argv[i], "out=")) {
            outp = g_strdup(argv[i] + 4);
        } else if (g_str_has_prefix(argv[i], "iv=")) {
            iv = atof(argv[i] + 3);
        } else if (g_str_has_prefix(argv[i], "adb=")) {
            adb_pc = strtoul(argv[i] + 4, NULL, 16);
        } else if (g_str_has_prefix(argv[i], "timer=")) {
            timer_pc = strtoul(argv[i] + 6, NULL, 16);
        } else if (g_str_has_prefix(argv[i], "irqpc=")) {
            irq_pc = strtoul(argv[i] + 6, NULL, 16);
        } else if (g_str_has_prefix(argv[i], "lowpc=")) {
            lowpc = strtoul(argv[i] + 6, NULL, 16);
        }
    }
    rbuf = g_byte_array_new();
    site_ht = g_hash_table_new(g_int64_hash, g_int64_equal);
    fdump = fopen(g_strdup_printf("%s.dump", outp), "w");
    if (!fdump) {
        return -1;
    }
    t0 = now();
    pthread_t th;
    pthread_create(&th, NULL, watcher, NULL);
    qemu_plugin_register_vcpu_init_cb(id, vcpu_init, NULL);
    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans, NULL);
    qemu_plugin_register_vcpu_discon_cb(id, QEMU_PLUGIN_DISCON_ALL, discon_cb, NULL);
    qemu_plugin_register_atexit_cb(id, at_exit, NULL);
    return 0;
}
