// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * m68kwake: a QEMU TCG plugin for m68k Linux guests (q800) that records
 * the full instruction and data-address trace of timed wakes, so the
 * kernel path of one wake can be counted offline (instructions by
 * function, distinct 16-byte I and D cache lines, I/O accesses,
 * privileged and FPU-state instructions). It counts. It does not time
 * anything: nothing it writes is a timing of a real 68040.
 *
 * A "window" starts at an entry to the kernel from user mode (thread A,
 * named by its kernel stack: SP rounded down to 8 KB) during which the
 * kernel runs the wake address (wake=, normally hrtimer_wakeup), and it
 * ends at the first RTE that returns to user mode in thread A again. For
 * a poll(NULL,0,T) waker that is: the tick that wakes it, the switch to
 * the waker, its return to user, its next poll() and the switch back.
 * Episodes (entry from user to RTE to user) without the wake address are
 * written too, as the baseline (for a computing thread these are mostly
 * plain ticks).
 *
 * Recording happens only while the file FILE.arm exists (checked every
 * 256 entries from user mode).
 *
 * Args: out=FILE (trace), wake=HEX, nwin=N (windows to write, default
 * 300), nbase=N (baseline episodes to write, default 300).
 *
 * Trace: a sequence of blocks. Block header: two big-endian-free host
 * uint32 words, kind (0 baseline, 1 window) and the number of records.
 * A record is two uint32 words (a, b):
 *   instruction  a = PC,    b = 0x10000000 | S<<24 | size<<16 | opcode
 *   data access  a = vaddr, b = 0x20000000 | S<<24 | store<<1 | 0
 *                               (size in bits 8-15)
 *   entry        a = vector, b = 0x30000000 | old SR
 *   rte to user  a = new PC, b = 0x40000000
 */
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

#define THREAD_MASK 0xffffe000u
#define CAP (8u << 20)

static uint32_t *buf;
static uint32_t nrec;
static int overflow;
static FILE *fo;
static uint32_t wake_pc;
static int nwin = 300, nbase = 300;
static int wwin, wbase;
static uint64_t nwin_all, nbase_all, nabort;
static struct qemu_plugin_register *reg_sp, *reg_sr;
static GByteArray *rbuf;
static int cur_s;	/* mode of the current instruction (for mem records) */

enum { IDLE, PEND, INWIN };
static int state = IDLE;
static int armed;
static unsigned arm_poll;
static char *armfile;	/* recording only while this file exists */
static uint32_t wthr;

static void rec(uint32_t a, uint32_t b)
{
    if (nrec >= CAP) {
        overflow = 1;
        return;
    }
    buf[2 * nrec] = a;
    buf[2 * nrec + 1] = b;
    nrec++;
}

static void flush_block(int kind)
{
    if (!overflow) {
        uint32_t h[2] = { kind, nrec };
        fwrite(h, 4, 2, fo);
        fwrite(buf, 8, nrec, fo);
        fflush(fo);
    }
    nrec = 0;
    overflow = 0;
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

static void discon_cb(unsigned int vcpu, enum qemu_plugin_discon_type type,
                      uint64_t from_pc, uint64_t to_pc, void *ud)
{
    uint32_t sp = rdreg(reg_sp);
    uint8_t f[8];
    if (!rdmem(sp, f, 8)) {
        return;
    }
    uint16_t osr = f[0] << 8 | f[1];
    uint16_t fv = f[6] << 8 | f[7];
    unsigned vec = (fv & 0xfff) >> 2;
    if (!(osr & 0x2000) && state == IDLE && (++arm_poll & 255) == 0) {
        armed = access(armfile, F_OK) == 0;
    }
    if (!(osr & 0x2000) && state == IDLE && armed) {
        state = PEND;
        wthr = sp & THREAD_MASK;
        nrec = 0;
        overflow = 0;
    }
    if (state != IDLE) {
        rec(vec, 0x30000000u | osr);
    }
}

static void rte_cb(unsigned int vcpu, void *ud)
{
    uint32_t sp = rdreg(reg_sp);
    uint8_t f[6];
    if (state == IDLE || !rdmem(sp, f, 6)) {
        return;
    }
    uint16_t nsr = f[0] << 8 | f[1];
    uint32_t npc = (uint32_t)f[2] << 24 | f[3] << 16 | f[4] << 8 | f[5];
    if (nsr & 0x2000) {
        return;
    }
    rec(npc, 0x40000000u);
    if (state == PEND) {
        nbase_all++;
        if (wbase < nbase) {
            flush_block(0);
            wbase++;
        }
        nrec = 0;
        state = IDLE;
    } else if ((sp & THREAD_MASK) == wthr) {
        nwin_all++;
        if (wwin < nwin) {
            flush_block(1);
            wwin++;
        }
        nrec = 0;
        state = IDLE;
    } else if (nrec > CAP - 1024) {
        nabort++;
        nrec = 0;
        state = IDLE;
    }
}

static void insn_cb(unsigned int vcpu, void *ud)
{
    uintptr_t u = (uintptr_t)ud;
    uint32_t pc = (uint32_t)(u >> 32);
    uint32_t b = (uint32_t)u;
    cur_s = (b >> 24) & 1;
    if (state == IDLE) {
        return;
    }
    if (pc == wake_pc && state == PEND) {
        state = INWIN;
    }
    rec(pc, b);
}

static void mem_cb(unsigned int vcpu, qemu_plugin_meminfo_t info, uint64_t vaddr, void *ud)
{
    if (state == IDLE) {
        return;
    }
    unsigned sz = 1u << qemu_plugin_mem_size_shift(info);
    rec((uint32_t)vaddr, 0x20000000u | (uint32_t)cur_s << 24 | sz << 8 |
        (qemu_plugin_mem_is_store(info) ? 2 : 0));
}

static void tb_trans(struct qemu_plugin_tb *tb, void *ud)
{
    int s = (rdreg(reg_sr) & 0x2000) != 0;
    size_t n = qemu_plugin_tb_n_insns(tb);
    for (size_t i = 0; i < n; i++) {
        struct qemu_plugin_insn *in = qemu_plugin_tb_get_insn(tb, i);
        uint8_t d[2] = {0};
        qemu_plugin_insn_data(in, d, 2);
        uint32_t pc = (uint32_t)qemu_plugin_insn_vaddr(in);
        uint32_t size = qemu_plugin_insn_size(in);
        uint16_t op = d[0] << 8 | d[1];
        uint32_t b = 0x10000000u | (uint32_t)s << 24 | (size & 0xff) << 16 | op;
        uintptr_t u = (uintptr_t)pc << 32 | b;
        qemu_plugin_register_vcpu_insn_exec_cb(in, insn_cb, QEMU_PLUGIN_CB_NO_REGS, (void *)u);
        qemu_plugin_register_vcpu_mem_cb(in, mem_cb, QEMU_PLUGIN_CB_NO_REGS, QEMU_PLUGIN_MEM_RW, NULL);
        if (s && op == 0x4e73) {
            qemu_plugin_register_vcpu_insn_exec_cb(in, rte_cb, QEMU_PLUGIN_CB_R_REGS, NULL);
        }
    }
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
        fprintf(stderr, "m68kwake: no sp/sr register\n");
        exit(1);
    }
}

static void at_exit(void *p)
{
    fprintf(stderr, "m68kwake: windows %llu (written %d), baseline %llu (written %d), aborted %llu\n",
            (unsigned long long)nwin_all, wwin, (unsigned long long)nbase_all, wbase,
            (unsigned long long)nabort);
    fclose(fo);
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id, const qemu_info_t *info,
                                           int argc, char **argv)
{
    const char *out = "m68kwake.trace";
    for (int i = 0; i < argc; i++) {
        if (g_str_has_prefix(argv[i], "out=")) {
            out = argv[i] + 4;
        } else if (g_str_has_prefix(argv[i], "wake=")) {
            wake_pc = strtoul(argv[i] + 5, NULL, 16);
        } else if (g_str_has_prefix(argv[i], "nwin=")) {
            nwin = atoi(argv[i] + 5);
        } else if (g_str_has_prefix(argv[i], "nbase=")) {
            nbase = atoi(argv[i] + 6);
        }
    }
    if (!wake_pc) {
        fprintf(stderr, "m68kwake: wake= is required\n");
        return -1;
    }
    armfile = g_strdup_printf("%s.arm", out);
    rbuf = g_byte_array_new();
    buf = g_malloc(CAP * 8);
    fo = fopen(out, "wb");
    if (!fo) {
        return -1;
    }
    qemu_plugin_register_vcpu_init_cb(id, vcpu_init, NULL);
    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans, NULL);
    qemu_plugin_register_vcpu_discon_cb(id, QEMU_PLUGIN_DISCON_ALL, discon_cb, NULL);
    qemu_plugin_register_atexit_cb(id, at_exit, NULL);
    return 0;
}
