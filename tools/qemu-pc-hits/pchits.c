// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * pchits: a QEMU TCG plugin for m68k guests that counts how often chosen
 * code addresses run, who called them, and which supervisor instructions
 * touch an I/O window (for example VIA1 on a q800). Counts only: nothing
 * here is a timing of a real 68040.
 *
 * Args (comma separated, -plugin pchits.dylib,out=PREFIX,...):
 *   out=<prefix>     output prefix (default "pchits"); dumps go to PREFIX.dump
 *   pc=<hex>:<name>  count executions of the instruction at <hex> (repeatable)
 *   caller=<name>    for that pc= entry (a function's first instruction),
 *                    also count the return address at (SP) (repeatable)
 *   io=<lo>-<hi>     count supervisor data accesses to [lo, hi] by the
 *                    PC of the instruction that made them
 *   fn=<lo>-<hi>:<name>  count the instructions executed in [lo, hi)
 *                    (a function's own body, callees not included)
 *
 * A dump is written whenever PREFIX.req appears (its first line is the
 * label; the file is removed) and at exit. Counts are cumulative; take
 * differences between dumps.
 */
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

#define NPC 64

typedef struct {
    uint32_t pc;
    char *name;
    int caller;
    uint64_t hits;
} PC;

static PC pcs[NPC];
static int npc;

typedef struct {
    uint32_t lo, hi;
    char *name;
    uint64_t ins;
} FN;

static FN fns[NPC];
static int nfn;

static void fn_cb(unsigned int vcpu, void *ud)
{
    fns[(int)(uintptr_t)ud].ins++;
}
static uint32_t io_lo = 1, io_hi = 0;
static GHashTable *callers;	/* (idx << 32 | ret) -> count */
static GHashTable *iohits;	/* pc -> count */
static struct qemu_plugin_register *reg_sp, *reg_sr;
static GByteArray *rbuf;
static char *outp;
static FILE *fdump;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t ins_s, ins_u;

static uint32_t rdreg(struct qemu_plugin_register *r)
{
    g_byte_array_set_size(rbuf, 0);
    if (!qemu_plugin_read_register(r, rbuf) || rbuf->len < 2) {
        return 0;
    }
    if (rbuf->len < 4) {
        return rbuf->data[0] << 8 | rbuf->data[1];
    }
    return (uint32_t)rbuf->data[0] << 24 | rbuf->data[1] << 16 | rbuf->data[2] << 8 | rbuf->data[3];
}

static void bump(GHashTable *h, uint64_t key)
{
    uint64_t *v = g_hash_table_lookup(h, &key);
    if (!v) {
        uint64_t *k = g_new(uint64_t, 1);
        *k = key;
        v = g_new0(uint64_t, 1);
        g_hash_table_insert(h, k, v);
    }
    (*v)++;
}

static void pc_cb(unsigned int vcpu, void *ud)
{
    int i = (int)(uintptr_t)ud;
    pcs[i].hits++;
    if (pcs[i].caller) {
        uint32_t sp = rdreg(reg_sp);
        g_byte_array_set_size(rbuf, 0);
        uint32_t ret = 0;
        if (qemu_plugin_read_memory_vaddr(sp, rbuf, 4) && rbuf->len >= 4) {
            ret = (uint32_t)rbuf->data[0] << 24 | rbuf->data[1] << 16 | rbuf->data[2] << 8 | rbuf->data[3];
        }
        pthread_mutex_lock(&lock);
        bump(callers, (uint64_t)i << 32 | ret);
        pthread_mutex_unlock(&lock);
    }
}

static void mem_cb(unsigned int vcpu, qemu_plugin_meminfo_t info, uint64_t va, void *ud)
{
    if (va >= io_lo && va <= io_hi) {
        pthread_mutex_lock(&lock);
        bump(iohits, (uint64_t)(uintptr_t)ud);
        pthread_mutex_unlock(&lock);
    }
}

static void tb_cnt(unsigned int vcpu, void *ud)
{
    uintptr_t v = (uintptr_t)ud;
    if (v & 1) {
        ins_s += v >> 1;
    } else {
        ins_u += v >> 1;
    }
}

static void tb_trans(struct qemu_plugin_tb *tb, void *ud)
{
    int s = (rdreg(reg_sr) & 0x2000) != 0;
    size_t n = qemu_plugin_tb_n_insns(tb);
    qemu_plugin_register_vcpu_tb_exec_cb(tb, tb_cnt, QEMU_PLUGIN_CB_NO_REGS,
                                         (void *)(uintptr_t)(n << 1 | s));
    for (size_t j = 0; j < n; j++) {
        struct qemu_plugin_insn *in = qemu_plugin_tb_get_insn(tb, j);
        uint32_t a = qemu_plugin_insn_vaddr(in);
        for (int i = 0; i < npc; i++) {
            if (pcs[i].pc == a) {
                qemu_plugin_register_vcpu_insn_exec_cb(in, pc_cb,
                    pcs[i].caller ? QEMU_PLUGIN_CB_R_REGS : QEMU_PLUGIN_CB_NO_REGS,
                    (void *)(uintptr_t)i);
            }
        }
        for (int i = 0; i < nfn; i++) {
            if (a >= fns[i].lo && a < fns[i].hi) {
                qemu_plugin_register_vcpu_insn_exec_cb(in, fn_cb, QEMU_PLUGIN_CB_NO_REGS,
                                                       (void *)(uintptr_t)i);
            }
        }
        if (s && io_lo <= io_hi) {
            qemu_plugin_register_vcpu_mem_cb(in, mem_cb, QEMU_PLUGIN_CB_NO_REGS,
                                             QEMU_PLUGIN_MEM_RW, (void *)(uintptr_t)a);
        }
    }
}

static void dump(const char *label)
{
    pthread_mutex_lock(&lock);
    fprintf(fdump, "D %s ins_s %llu ins_u %llu\n", label,
            (unsigned long long)ins_s, (unsigned long long)ins_u);
    for (int i = 0; i < npc; i++) {
        fprintf(fdump, "P %s %08x %llu\n", pcs[i].name, pcs[i].pc, (unsigned long long)pcs[i].hits);
    }
    for (int i = 0; i < nfn; i++) {
        fprintf(fdump, "F %s %08x %llu\n", fns[i].name, fns[i].lo, (unsigned long long)fns[i].ins);
    }
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init(&it, callers);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        uint64_t key = *(uint64_t *)k;
        fprintf(fdump, "C %s %08x %llu\n", pcs[key >> 32].name, (uint32_t)key,
                (unsigned long long)*(uint64_t *)v);
    }
    g_hash_table_iter_init(&it, iohits);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        fprintf(fdump, "I %08x %llu\n", (uint32_t)*(uint64_t *)k, (unsigned long long)*(uint64_t *)v);
    }
    fprintf(fdump, "E\n");
    fflush(fdump);
    pthread_mutex_unlock(&lock);
}

static void *watcher(void *p)
{
    char *req = g_strdup_printf("%s.req", outp);
    for (;;) {
        usleep(100000);
        FILE *f = fopen(req, "r");
        if (!f) {
            continue;
        }
        char label[128] = "req";
        if (fgets(label, sizeof label, f)) {
            label[strcspn(label, "\r\n ")] = 0;
        }
        fclose(f);
        unlink(req);
        dump(label[0] ? label : "req");
    }
    return NULL;
}

static void vcpu_init(unsigned int vcpu, void *ud)
{
    GArray *regs = qemu_plugin_get_registers();
    for (guint i = 0; i < regs->len; i++) {
        qemu_plugin_reg_descriptor *d = &g_array_index(regs, qemu_plugin_reg_descriptor, i);
        if (!strcmp(d->name, "sp") || !strcmp(d->name, "a7")) {
            reg_sp = d->handle;
        }
        if (!strcmp(d->name, "ps") || !strcmp(d->name, "sr")) {
            reg_sr = d->handle;
        }
    }
    g_array_free(regs, TRUE);
    if (!reg_sp || !reg_sr) {
        fprintf(stderr, "pchits: no sp/sr register\n");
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
    outp = g_strdup("pchits");
    for (int i = 0; i < argc; i++) {
        if (g_str_has_prefix(argv[i], "out=")) {
            outp = g_strdup(argv[i] + 4);
        } else if (g_str_has_prefix(argv[i], "pc=") && npc < NPC) {
            char *c = strchr(argv[i] + 3, ':');
            pcs[npc].pc = strtoul(argv[i] + 3, NULL, 16);
            pcs[npc].name = g_strdup(c ? c + 1 : argv[i] + 3);
            npc++;
        } else if (g_str_has_prefix(argv[i], "caller=")) {
            for (int j = 0; j < npc; j++) {
                if (!strcmp(pcs[j].name, argv[i] + 7)) {
                    pcs[j].caller = 1;
                }
            }
        } else if (g_str_has_prefix(argv[i], "fn=") && nfn < NPC) {
            char *e, *c = strchr(argv[i] + 3, ':');
            fns[nfn].lo = strtoul(argv[i] + 3, &e, 16);
            fns[nfn].hi = (*e == '-') ? strtoul(e + 1, NULL, 16) : fns[nfn].lo + 2;
            fns[nfn].name = g_strdup(c ? c + 1 : argv[i] + 3);
            nfn++;
        } else if (g_str_has_prefix(argv[i], "io=")) {
            char *e;
            io_lo = strtoul(argv[i] + 3, &e, 16);
            io_hi = (*e == '-') ? strtoul(e + 1, NULL, 16) : io_lo;
        }
    }
    rbuf = g_byte_array_new();
    callers = g_hash_table_new(g_int64_hash, g_int64_equal);
    iohits = g_hash_table_new(g_int64_hash, g_int64_equal);
    fdump = fopen(g_strdup_printf("%s.dump", outp), "w");
    if (!fdump) {
        return -1;
    }
    pthread_t th;
    pthread_create(&th, NULL, watcher, NULL);
    qemu_plugin_register_vcpu_init_cb(id, vcpu_init, NULL);
    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans, NULL);
    qemu_plugin_register_atexit_cb(id, at_exit, NULL);
    return 0;
}
