// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * wakepath: a QEMU TCG plugin for m68k Linux guests (q800) that counts,
 * inside windows the guest marks itself, what the kernel executes: the
 * instructions of every translation block (so a per-symbol histogram can
 * be built from vmlinux), every access to I/O (QEMU "is_io" memory, i.e.
 * the Mac's VIA, SCC, ESP, ... space), the cache, ATC and FPU-state
 * instructions, and the exceptions taken. It also runs a crude model of
 * the 68040's caches and ATCs over the same accesses, to give miss counts
 * a person can price. Counts only: nothing here is a timing of a 68040.
 *
 * Window markers: the guest executes "move.l #0x5741XXXX,%d7" in user
 * mode (words 2e3c 5741 XXXX). XXXX = 0: start the cache/ATC model (so it
 * is warm when a window opens); odd: open window XXXX (counters reset);
 * even: close the window and write a dump labelled XXXX-1.
 *
 * Cache model (an approximation, see README.md): 4 KB I and 4 KB D, 16 B
 * lines, 64 sets x 4 ways, LRU (the 040 uses a pseudo-random choice),
 * copyback with allocation on a write miss (copyback pages), I/O never
 * cached. Lines are tagged by physical address for data and by
 * (mode, virtual address) for code. ATC model: 64-entry I and D ATCs,
 * 16 sets x 4 ways, LRU, tagged by (S, 4 KB page); supervisor entries are
 * treated as global (pflushan keeps them). CINVA/CPUSHA and PFLUSHA(N)
 * empty the models; line and page forms act on the line/page in An.
 *
 * Args: out=<prefix> (dump file <prefix>.dump); callers=<hex>:<hex>...
 * (kernel function entry addresses whose callers, the return address at
 * (sp) on entry, are counted; at most 16).
 */
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

typedef struct {
    uint32_t pc;
    uint8_t s;
    uint64_t execs, ins, imiss, dmiss, dwb, atci, atcd, ld, st, ior, iow;
} Rec;

enum { C_CINV, C_CPUSH, C_PFLUSH, C_PTEST, C_FSAVE, C_FRESTORE, C_FMOVEM, C_FMOVEMC,
       C_FPOTHER, C_MOVEC, C_RTE, C_STOP, C_MOVES, C_TRAP, NC };
static const char *cname[NC] = { "cinv", "cpush", "pflush", "ptest", "fsave", "frestore",
    "fmovem", "fmovem_ctl", "fp_other", "movec", "rte", "stop", "moves", "trap" };

typedef struct {
    Rec *r;
    uint32_t n;
    uint8_t s, nl;
    uint32_t line[24];		/* distinct 16 B lines of the block's code */
} TBI;

typedef struct {
    TBI *b;
    uint32_t pc;
    uint16_t w;
    int cls;
} INS;

static int on, simon, win;
static FILE *fdump;
static GHashTable *recs;	/* (s<<32|pc) -> Rec */
static GHashTable *io_ht;	/* (addr<<32|pc) -> uint64[2] r,w */
static GHashTable *cls_ht;	/* (cls<<32|pc) -> uint64 */
static uint64_t vec_u[256], vec_s[256];
static uint64_t ins_tot, ins_s, ins_u;
static struct qemu_plugin_register *reg_a[8], *reg_sp, *reg_d7, *reg_sr_h;
static GByteArray *rbuf;
static GHashTable *call_ht;	/* (pc<<32|return address) -> uint64, for callers= */
static uint32_t watch[16];
static int nwatch;

/* ---- cache / ATC model ---- */
#define SETS 64
#define WAYS 4
typedef struct { uint64_t tag[SETS][WAYS]; uint32_t age[SETS][WAYS]; uint8_t dirty[SETS][WAYS]; uint32_t clk; } Cache;
#define ASETS 16
typedef struct { uint64_t tag[ASETS][WAYS]; uint32_t age[ASETS][WAYS]; uint32_t clk; } Atc;
static Cache ic, dc;
static Atc ia, da;
static uint64_t pushes_dirty;	/* dirty lines written back by CPUSH */

/* returns 1 on miss; *wb set if a dirty line was evicted */
static int cache_access(Cache *c, uint64_t addr, int store, int *wb)
{
    uint64_t line = addr >> 4;
    unsigned set = line & (SETS - 1);
    uint64_t tag = line | (1ull << 63);
    c->clk++;
    for (int w = 0; w < WAYS; w++) {
        if (c->tag[set][w] == tag) {
            c->age[set][w] = c->clk;
            if (store) {
                c->dirty[set][w] = 1;
            }
            return 0;
        }
    }
    int v = 0;
    for (int w = 1; w < WAYS; w++) {
        if (c->age[set][w] < c->age[set][v]) {
            v = w;
        }
    }
    if (wb) {
        *wb = c->tag[set][v] && c->dirty[set][v];
    }
    c->tag[set][v] = tag;
    c->age[set][v] = c->clk;
    c->dirty[set][v] = store;
    return 1;
}

static void cache_flush(Cache *c, int push)
{
    for (int s = 0; s < SETS; s++) {
        for (int w = 0; w < WAYS; w++) {
            if (push && c->tag[s][w] && c->dirty[s][w]) {
                pushes_dirty++;
            }
            c->tag[s][w] = 0;
            c->dirty[s][w] = 0;
        }
    }
}

static void cache_flush_range(Cache *c, uint64_t a, uint64_t len, int push, int istag)
{
    for (uint64_t x = a & ~15ull; x < a + len; x += 16) {
        uint64_t line = x >> 4;
        unsigned set = line & (SETS - 1);
        for (int w = 0; w < WAYS; w++) {
            /* I lines are tagged by (mode, vaddr): match either mode */
            uint64_t t = c->tag[set][w] & ~(1ull << 63);
            if (c->tag[set][w] && ((t & 0xffffffffull) == (line & 0xffffffffull) || (!istag && t == line))) {
                if (push && c->dirty[set][w]) {
                    pushes_dirty++;
                }
                c->tag[set][w] = 0;
                c->dirty[set][w] = 0;
            }
        }
    }
}

static int atc_access(Atc *a, int s, uint32_t vaddr)
{
    uint64_t page = vaddr >> 12;
    unsigned set = page & (ASETS - 1);
    uint64_t tag = page | ((uint64_t)s << 32) | (1ull << 63);
    a->clk++;
    for (int w = 0; w < WAYS; w++) {
        if (a->tag[set][w] == tag) {
            a->age[set][w] = a->clk;
            return 0;
        }
    }
    int v = 0;
    for (int w = 1; w < WAYS; w++) {
        if (a->age[set][w] < a->age[set][v]) {
            v = w;
        }
    }
    a->tag[set][v] = tag;
    a->age[set][v] = a->clk;
    return 1;
}

static void atc_flush(Atc *a, int keep_s, int page_only, uint32_t vaddr)
{
    for (int s = 0; s < ASETS; s++) {
        for (int w = 0; w < WAYS; w++) {
            uint64_t t = a->tag[s][w];
            if (!t) {
                continue;
            }
            if (page_only && (t & 0xfffff) != (vaddr >> 12)) {
                continue;
            }
            if (keep_s && (t >> 32 & 1)) {
                continue;
            }
            a->tag[s][w] = 0;
        }
    }
}

/* ---- helpers ---- */
static uint32_t rdreg(struct qemu_plugin_register *r)
{
    g_byte_array_set_size(rbuf, 0);
    if (!r || !qemu_plugin_read_register(r, rbuf)) {
        return 0;
    }
    if (rbuf->len < 4) {
        return rbuf->len == 2 ? (rbuf->data[0] << 8 | rbuf->data[1]) : 0;
    }
    return (uint32_t)rbuf->data[0] << 24 | rbuf->data[1] << 16 | rbuf->data[2] << 8 | rbuf->data[3];
}

static void cnt_add(GHashTable *h, uint64_t key, int idx, int n)
{
    uint64_t *v = g_hash_table_lookup(h, &key);
    if (!v) {
        uint64_t *k = g_new(uint64_t, 1);
        *k = key;
        v = g_new0(uint64_t, n);
        g_hash_table_insert(h, k, v);
    }
    v[idx]++;
}

static Rec *rec_get(uint32_t pc, int s)
{
    uint64_t key = (uint64_t)s << 32 | pc;
    Rec *r = g_hash_table_lookup(recs, &key);
    if (!r) {
        uint64_t *k = g_new(uint64_t, 1);
        *k = key;
        r = g_new0(Rec, 1);
        r->pc = pc;
        r->s = s;
        g_hash_table_insert(recs, k, r);
    }
    return r;
}

/* ---- callbacks ---- */
static void tb_cb(unsigned int vcpu, void *ud)
{
    TBI *b = ud;
    if (simon) {
        for (int i = 0; i < b->nl; i++) {
            int miss = cache_access(&ic, (uint64_t)b->line[i] << 4 | (uint64_t)b->s << 40, 0, NULL);
            int am = (i == 0 || (b->line[i] >> 8) != (b->line[i - 1] >> 8)) ? atc_access(&ia, b->s, b->line[i] << 4) : 0;
            if (on) {
                b->r->imiss += miss;
                b->r->atci += am;
            }
        }
    }
    if (!on) {
        return;
    }
    b->r->execs++;
    b->r->ins += b->n;
    ins_tot += b->n;
    if (b->s) {
        ins_s += b->n;
    } else {
        ins_u += b->n;
    }
}

static void mem_cb(unsigned int vcpu, qemu_plugin_meminfo_t info, uint64_t vaddr, void *ud)
{
    INS *in = ud;
    Rec *r = in->b->r;
    int st = qemu_plugin_mem_is_store(info);
    struct qemu_plugin_hwaddr *hw = qemu_plugin_get_hwaddr(info, vaddr);
    int io = hw && qemu_plugin_hwaddr_is_io(hw);
    /* with -icount an I/O access not at the end of its block makes QEMU
     * rerun the block with only memory callbacks (CF_MEMI_ONLY): its
     * instructions are counted once, by the first run */
    if (io) {
        if (on) {
            if (st) {
                r->iow++;
            } else {
                r->ior++;
            }
            cnt_add(io_ht, (uint64_t)(uint32_t)vaddr << 32 | in->pc, st, 2);
        }
        return;
    }
    if (!simon) {
        return;
    }
    uint64_t pa = hw ? qemu_plugin_hwaddr_phys_addr(hw) : vaddr;
    int wb = 0;
    int miss = cache_access(&dc, pa, st, &wb);
    int am = atc_access(&da, in->b->s, (uint32_t)vaddr);
    if (on) {
        if (st) {
            r->st++;
        } else {
            r->ld++;
        }
        r->dmiss += miss;
        r->dwb += wb;
        r->atcd += am;
    }
}

static void mark_cb(unsigned int vcpu, void *ud)
{
    INS *in = ud;
    /* the insn has not run yet: its immediate was saved at translation */
    unsigned cmd = (unsigned)in->cls;
    if (cmd == 0) {
        simon = 1;
        return;
    }
    if (cmd & 1) {
        GHashTableIter it;
        gpointer k, v;
        g_hash_table_iter_init(&it, recs);
        while (g_hash_table_iter_next(&it, &k, &v)) {
            Rec *r = v;
            uint32_t pc = r->pc;
            uint8_t s = r->s;
            memset(r, 0, sizeof *r);
            r->pc = pc;
            r->s = s;
        }
        g_hash_table_remove_all(io_ht);
        g_hash_table_remove_all(cls_ht);
        g_hash_table_remove_all(call_ht);
        memset(vec_u, 0, sizeof vec_u);
        memset(vec_s, 0, sizeof vec_s);
        ins_tot = ins_s = ins_u = 0;
        pushes_dirty = 0;
        win = cmd;
        on = 1;
        return;
    }
    on = 0;
    fprintf(fdump, "W %u ins %llu s %llu u %llu pushdirty %llu\n", cmd - 1, (unsigned long long)ins_tot,
            (unsigned long long)ins_s, (unsigned long long)ins_u, (unsigned long long)pushes_dirty);
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init(&it, recs);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        Rec *r = v;
        if (!r->execs && !r->dmiss && !r->imiss && !r->ld && !r->st && !r->ior && !r->iow) {
            continue;
        }
        fprintf(fdump, "P %d %08x %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu %llu\n", r->s, r->pc,
                (unsigned long long)r->execs, (unsigned long long)r->ins, (unsigned long long)r->imiss,
                (unsigned long long)r->dmiss, (unsigned long long)r->dwb, (unsigned long long)r->atci,
                (unsigned long long)r->atcd, (unsigned long long)r->ld, (unsigned long long)r->st,
                (unsigned long long)r->ior, (unsigned long long)r->iow);
    }
    g_hash_table_iter_init(&it, io_ht);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        uint64_t key = *(uint64_t *)k, *c = v;
        fprintf(fdump, "IO %08x %08x %llu %llu\n", (unsigned)(key >> 32), (unsigned)key,
                (unsigned long long)c[0], (unsigned long long)c[1]);
    }
    g_hash_table_iter_init(&it, cls_ht);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        uint64_t key = *(uint64_t *)k, *c = v;
        fprintf(fdump, "C %s %08x %llu\n", cname[key >> 32], (unsigned)key, (unsigned long long)c[0]);
    }
    g_hash_table_iter_init(&it, call_ht);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        uint64_t key = *(uint64_t *)k, *c = v;
        fprintf(fdump, "R %08x %08x %llu\n", (unsigned)(key >> 32), (unsigned)key, (unsigned long long)c[0]);
    }
    for (int i = 0; i < 256; i++) {
        if (vec_u[i] || vec_s[i]) {
            fprintf(fdump, "V %d %llu %llu\n", i, (unsigned long long)vec_u[i], (unsigned long long)vec_s[i]);
        }
    }
    fprintf(fdump, "E\n");
    fflush(fdump);
}

static void cls_cb(unsigned int vcpu, void *ud)
{
    INS *in = ud;
    uint16_t w = in->w;
    if (in->cls == C_CINV || in->cls == C_CPUSH) {
        int caches = w >> 6 & 3, scope = w >> 3 & 3, push = in->cls == C_CPUSH;
        if (simon) {
            uint32_t an = scope != 3 ? rdreg(reg_a[w & 7]) : 0;
            for (int c = 0; c < 2; c++) {
                if (!(caches & (c ? 2 : 1))) {
                    continue;
                }
                Cache *cc = c ? &ic : &dc;
                if (scope == 3) {
                    cache_flush(cc, push && !c);
                } else {
                    /* An holds a physical address for line/page forms */
                    cache_flush_range(cc, scope == 1 ? an : an & ~0xfffu, scope == 1 ? 16 : 4096, push && !c, c);
                }
            }
        }
    } else if (in->cls == C_PFLUSH && simon) {
        int op = w >> 3 & 3;
        uint32_t an = op < 2 ? rdreg(reg_a[w & 7]) : 0;
        atc_flush(&ia, !(op & 1), op < 2, an);
        atc_flush(&da, !(op & 1), op < 2, an);
    }
    if (on) {
        cnt_add(cls_ht, (uint64_t)in->cls << 32 | in->pc, 0, 1);
    }
}

/* entry of a watched function: count its return address, at (sp) */
static void call_cb(unsigned int vcpu, void *ud)
{
    if (!on) {
        return;
    }
    uint32_t sp = rdreg(reg_sp);
    g_byte_array_set_size(rbuf, 0);
    if (!qemu_plugin_read_memory_vaddr(sp, rbuf, 4) || rbuf->len < 4) {
        return;
    }
    uint32_t ret = (uint32_t)rbuf->data[0] << 24 | rbuf->data[1] << 16 | rbuf->data[2] << 8 | rbuf->data[3];
    cnt_add(call_ht, (uint64_t)(uintptr_t)ud << 32 | ret, 0, 1);
}

static void discon_cb(unsigned int vcpu, enum qemu_plugin_discon_type type,
                      uint64_t from_pc, uint64_t to_pc, void *ud)
{
    if (!on) {
        return;
    }
    uint32_t sp = rdreg(reg_sp);
    g_byte_array_set_size(rbuf, 0);
    if (!qemu_plugin_read_memory_vaddr(sp, rbuf, 8) || rbuf->len < 8) {
        return;
    }
    uint16_t osr = rbuf->data[0] << 8 | rbuf->data[1];
    unsigned vec = ((rbuf->data[6] << 8 | rbuf->data[7]) & 0xfff) >> 2;
    if (osr & 0x2000) {
        vec_s[vec]++;
    } else {
        vec_u[vec]++;
    }
}

static int classify(uint16_t w, uint16_t w2, int s)
{
    if ((w & 0xff00) == 0xf400) return (w & 0x20) ? C_CPUSH : C_CINV;
    if ((w & 0xffe0) == 0xf500) return C_PFLUSH;
    if ((w & 0xffd8) == 0xf548) return C_PTEST;
    if ((w & 0xffc0) == 0xf300) return C_FSAVE;
    if ((w & 0xffc0) == 0xf340) return C_FRESTORE;
    if ((w & 0xffc0) == 0xf200) {
        unsigned op = w2 >> 13;
        if (op == 6 || op == 7) return C_FMOVEM;
        if (op == 4 || op == 5) return C_FMOVEMC;
        return C_FPOTHER;
    }
    if ((w & 0xff80) == 0xf280) return C_FPOTHER;	/* fbcc */
    if (!s) return -1;
    if ((w & 0xfffe) == 0x4e7a) return C_MOVEC;
    if (w == 0x4e73) return C_RTE;
    if (w == 0x4e72) return C_STOP;
    if ((w & 0xff00) == 0x0e00 && (w & 0xc0) != 0xc0) return C_MOVES;
    return -1;
}

static void tb_trans(struct qemu_plugin_tb *tb, void *ud)
{
    size_t n = qemu_plugin_tb_n_insns(tb);
    uint32_t pc = qemu_plugin_tb_vaddr(tb);
    /* mode: m68k TBs are keyed by SR[S]; read it now */
    int s = (rdreg(reg_sr_h) & 0x2000) != 0;
    TBI *b = g_new0(TBI, 1);
    b->n = n;
    b->s = s;
    b->r = rec_get(s ? pc : 0xffffffffu, s);
    for (size_t i = 0; i < n; i++) {
        struct qemu_plugin_insn *in = qemu_plugin_tb_get_insn(tb, i);
        uint32_t a = qemu_plugin_insn_vaddr(in);
        size_t sz = qemu_plugin_insn_size(in);
        for (uint32_t l = a >> 4; l <= (uint32_t)((a + sz - 1) >> 4); l++) {
            if (b->nl == 0 || b->line[b->nl - 1] != l) {
                if (b->nl < 24) {
                    b->line[b->nl++] = l;
                }
            }
        }
        uint8_t d[6] = {0};
        size_t got = qemu_plugin_insn_data(in, d, 6);
        INS *x = g_new0(INS, 1);
        x->b = b;
        x->pc = a;
        x->w = d[0] << 8 | d[1];
        qemu_plugin_register_vcpu_mem_cb(in, mem_cb, QEMU_PLUGIN_CB_NO_REGS, QEMU_PLUGIN_MEM_RW, x);
        if (got >= 6 && !s && d[0] == 0x2e && d[1] == 0x3c && d[2] == 0x57 && d[3] == 0x41) {
            x->cls = d[4] << 8 | d[5];
            qemu_plugin_register_vcpu_insn_exec_cb(in, mark_cb, QEMU_PLUGIN_CB_NO_REGS, x);
            continue;
        }
        if (got < 2) {
            continue;
        }
        int c = classify(x->w, got >= 4 ? (d[2] << 8 | d[3]) : 0, s);
        if (c < 0) {
            continue;
        }
        x->cls = c;
        qemu_plugin_register_vcpu_insn_exec_cb(in, cls_cb, QEMU_PLUGIN_CB_R_REGS, x);
    }
    qemu_plugin_register_vcpu_tb_exec_cb(tb, tb_cb, QEMU_PLUGIN_CB_NO_REGS, b);
    for (int i = 0; s && i < nwatch; i++) {
        if (watch[i] == pc) {
            qemu_plugin_register_vcpu_tb_exec_cb(tb, call_cb, QEMU_PLUGIN_CB_R_REGS, (void *)(uintptr_t)pc);
        }
    }
}

static void vcpu_init(unsigned int vcpu, void *ud)
{
    GArray *regs = qemu_plugin_get_registers();
    for (guint i = 0; i < regs->len; i++) {
        qemu_plugin_reg_descriptor *d = &g_array_index(regs, qemu_plugin_reg_descriptor, i);
        if (!strcmp(d->name, "sp")) {
            reg_sp = d->handle;
            reg_a[7] = d->handle;
        } else if (!strcmp(d->name, "fp")) {
            reg_a[6] = d->handle;
        } else if (!strcmp(d->name, "ps") || !strcmp(d->name, "sr")) {
            reg_sr_h = d->handle;
        } else if (!strcmp(d->name, "d7")) {
            reg_d7 = d->handle;
        } else if (d->name[0] == 'a' && d->name[1] >= '0' && d->name[1] <= '5' && !d->name[2]) {
            reg_a[d->name[1] - '0'] = d->handle;
        }
    }
    g_array_free(regs, TRUE);
    if (!reg_sp || !reg_sr_h) {
        fprintf(stderr, "wakepath: no sp/sr register\n");
        exit(1);
    }
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info,
                                           int argc, char **argv)
{
    const char *outp = "wakepath";
    for (int i = 0; i < argc; i++) {
        if (g_str_has_prefix(argv[i], "out=")) {
            outp = argv[i] + 4;
        } else if (g_str_has_prefix(argv[i], "callers=")) {
            char **v = g_strsplit(argv[i] + 8, ":", 16);
            for (int j = 0; v[j] && nwatch < 16; j++) {
                watch[nwatch++] = strtoul(v[j], NULL, 16);
            }
            g_strfreev(v);
        }
    }
    rbuf = g_byte_array_new();
    recs = g_hash_table_new(g_int64_hash, g_int64_equal);
    io_ht = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, g_free);
    cls_ht = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, g_free);
    call_ht = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, g_free);
    fdump = fopen(g_strdup_printf("%s.dump", outp), "w");
    if (!fdump) {
        return -1;
    }
    qemu_plugin_register_vcpu_init_cb(id, vcpu_init, NULL);
    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans, NULL);
    qemu_plugin_register_vcpu_discon_cb(id, QEMU_PLUGIN_DISCON_EXCEPTION | QEMU_PLUGIN_DISCON_INTERRUPT,
                                        discon_cb, NULL);
    return 0;
}
