// SPDX-License-Identifier: GPL-2.0-or-later
/*
 * privprof: a QEMU TCG plugin for 32-bit PowerPC guests that counts the
 * privileged and sensitive instructions a guest executes in supervisor
 * mode. These are the instructions that would each leave the guest under
 * KVM Book3S PR. See README.md in this directory.
 *
 * Counts, per site (guest PC and opcode) and per class:
 *   - privileged/sensitive instructions, split by MSR[PR] at translation
 *     time (TCG keys translation blocks by it);
 *   - guest instructions and translation blocks by mode;
 *   - exceptions by vector and by SRR1[PR], with the source PC of the
 *     interesting vectors;
 *   - values written to BAT and segment registers (same or changed);
 *   - supervisor translation block executions by start PC (tbprof=on);
 *   - misaligned accesses by FP, lmw/stmw, string and reservation
 *     instructions (align=on).
 * It also emulates mfspr/mtspr THRM1-3 as the Copland KVM patch does
 * (a fixed 40 degrees), because QEMU's 7450 model otherwise spins in
 * Mac OS 9's temperature poll loop.
 *
 * Args (comma separated, as -plugin privprof.dylib,out=PREFIX,...):
 *   out=<prefix>   writes <prefix>.tot every 5 s, <prefix>.sites.NNN every
 *                  siteiv seconds and <prefix>.regs once (default "privprof")
 *   siteiv=<s>     seconds between site dumps (default 30)
 *   tbprof=on|off  count supervisor TB executions per start PC (default on)
 *   rdtb=on|off    read the guest timebase into each .tot line (default off;
 *                  makes every privileged-insn callback request register
 *                  access, which is slower)
 *   thrm=on|off    emulate THRM1-3 (default on)
 *   align=on|off   count misaligned accesses (default off; slows the guest)
 *   check=on|off   read MSR in every callback and compare with the
 *                  translation-time mode (default off; slow)
 */
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <qemu-plugin.h>

QEMU_PLUGIN_EXPORT int qemu_plugin_version = QEMU_PLUGIN_VERSION;

enum { C_NONE = -1 };
#define NCLS 64
static const char *cls_name[NCLS];
static int ncls;

static int cls_get(const char *n)
{
    for (int i = 0; i < ncls; i++) {
        if (!strcmp(cls_name[i], n)) {
            return i;
        }
    }
    if (ncls == NCLS - 1) {
        return NCLS - 1;
    }
    cls_name[ncls] = g_strdup(n);
    return ncls++;
}

/* counters [mode][class]; mode 0 = supervisor, 1 = user */
static uint64_t cnt[2][NCLS];
static uint64_t insns[2];      /* guest instructions by mode */
static uint64_t tbs[2];
static uint64_t exc[2][64];     /* exceptions by vector>>8 and SRR1[PR] */
static uint64_t exc_other;
static uint64_t mode_mismatch, checks;
static struct qemu_plugin_register *reg_gpr[32];
static uint32_t thrm_val[3];
static uint64_t thrm_emul;
/* value tracking for BAT (spr 528-575) and SR writes: same vs changed */
static uint32_t bat_last[48], sr_last[16];
static bool bat_seen[48], sr_seen[16];
static uint64_t bat_same, bat_chg, sr_same, sr_chg, batgrp_chg, batgrp_same;
static uint32_t last_bat_pc; static bool grp_changed;
/* alignment-candidate classes, indexed by ac */
#define NAC 8
static const char *ac_name[NAC] = {"fps","fpd","lmstmw","string","resv","dcbz","unused","fpd4"};
static uint64_t ac_exec[2][NAC], ac_mis[2][NAC];
typedef struct { uint32_t pc, insn; int mode, ac; uint64_t exec, mis; bool fresh; } ASite;
static GPtrArray *asites;
static GHashTable *aht;
static ASite *acur;

typedef struct {
    uint32_t pc, insn;
    int mode, cls;
    uint64_t count;
} Site;
static GPtrArray *sites;
static GHashTable *site_ht;

typedef struct {
    uint32_t pc;
    int ninsn;
    uint64_t count;
} TBSite;
static GPtrArray *tbsites;
static GHashTable *tb_ht;

/* exceptions by from_pc for selected vectors (program 0x700, DSI 0x300, ISI 0x400) */
static GHashTable *excpc_ht;

static struct qemu_plugin_register *reg_msr, *reg_srr1, *reg_tbl, *reg_tbu;
static double site_iv = 30.0;
static uint64_t gtb;
static bool rdtb = false;
static GByteArray *rbuf;
static bool tbprof = true, check = false, thrm_emu = true, align_chk = false;
static char *outp;
static FILE *ftot;
static double t0, last_tot, last_sites;
static int nsamp;

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static uint32_t rd32(struct qemu_plugin_register *r)
{
    g_byte_array_set_size(rbuf, 0);
    int n = qemu_plugin_read_register(r, rbuf);
    if (n <= 0 && rbuf->len == 0) {
        static bool warned;
        if (!warned) {
            warned = true;
            fprintf(stderr, "privprof: register read failed (callback without register access?)\n");
        }
        return 0xffffffff;
    }
    uint32_t v = 0;
    /* target byte order (big endian), take the last 4 bytes */
    int len = rbuf->len;
    for (int i = len >= 4 ? len - 4 : 0; i < len; i++) {
        v = (v << 8) | rbuf->data[i];
    }
    return v;
}

static void dump_tot(double t)
{
    fprintf(ftot, "T %.1f abs %.1f gtb %" PRIu64 " ins_s %" PRIu64 " ins_u %" PRIu64 " tb_s %" PRIu64
            " tb_u %" PRIu64 " chk %" PRIu64 " mism %" PRIu64 " excoth %" PRIu64 " thrm %" PRIu64 " bat_same %" PRIu64 " bat_chg %" PRIu64 " batgrp_same %" PRIu64 " batgrp_chg %" PRIu64 " sr_same %" PRIu64 " sr_chg %" PRIu64,
            t - t0, t, gtb, insns[0], insns[1], tbs[0], tbs[1], checks, mode_mismatch,
            exc_other, thrm_emul, bat_same, bat_chg, batgrp_same, batgrp_chg, sr_same, sr_chg);
    for (int m = 0; m < 2; m++) {
        for (int c = 0; c < ncls; c++) {
            if (cnt[m][c]) {
                fprintf(ftot, " %c:%s %" PRIu64, m ? 'u' : 's', cls_name[c],
                        cnt[m][c]);
            }
        }
    }
    for (int m = 0; m < 2; m++) {
        for (int c = 0; c < NAC; c++) {
            if (ac_exec[m][c] || ac_mis[m][c]) {
                fprintf(ftot, " A%c_%s %" PRIu64 " M%c_%s %" PRIu64, m ? 'u' : 's', ac_name[c], ac_exec[m][c], m ? 'u' : 's', ac_name[c], ac_mis[m][c]);
            }
        }
    }
    for (int m = 0; m < 2; m++) {
        for (int v = 0; v < 64; v++) {
            if (exc[m][v]) {
                fprintf(ftot, " X%c%03x %" PRIu64, m ? 'u' : 's', v << 8,
                        exc[m][v]);
            }
        }
    }
    fprintf(ftot, "\n");
    fflush(ftot);
}

static void dump_sites(double t)
{
    char *fn = g_strdup_printf("%s.sites.%03d", outp, nsamp++);
    FILE *f = fopen(fn, "w");
    g_free(fn);
    if (!f) {
        return;
    }
    fprintf(f, "# t %.1f ins_s %" PRIu64 " ins_u %" PRIu64 " gtb %" PRIu64 "\n", t - t0,
            insns[0], insns[1], gtb);
    for (guint i = 0; i < sites->len; i++) {
        Site *s = g_ptr_array_index(sites, i);
        if (s->count) {
            fprintf(f, "P %08x %08x %c %s %" PRIu64 "\n", s->pc, s->insn,
                    s->mode ? 'u' : 's', cls_name[s->cls], s->count);
        }
    }
    for (guint i = 0; i < tbsites->len; i++) {
        TBSite *s = g_ptr_array_index(tbsites, i);
        if (s->count) {
            fprintf(f, "B %08x %d %" PRIu64 "\n", s->pc, s->ninsn, s->count);
        }
    }
    for (guint i = 0; i < asites->len; i++) {
        ASite *a = g_ptr_array_index(asites, i);
        if (a->mis) {
            fprintf(f, "A %08x %08x %c %s %" PRIu64 " %" PRIu64 "\n", a->pc, a->insn,
                    a->mode ? 'u' : 's', ac_name[a->ac], a->exec, a->mis);
        }
    }
    GHashTableIter it;
    gpointer k, v;
    g_hash_table_iter_init(&it, excpc_ht);
    while (g_hash_table_iter_next(&it, &k, &v)) {
        uint64_t key = *(uint64_t *)k;
        fprintf(f, "E %03x %c %08x %" PRIu64 "\n", (unsigned)(key >> 40),
                (key >> 32) & 1 ? 'u' : 's', (uint32_t)key, *(uint64_t *)v);
    }
    fclose(f);
}

static struct qemu_plugin_scoreboard *sb;
typedef struct {
    uint64_t ins[2];
    uint64_t tb[2];
} SB;
static void sync_sb(void)
{
    SB *e = qemu_plugin_scoreboard_find(sb, 0);
    insns[0] = e->ins[0];
    insns[1] = e->ins[1];
    tbs[0] = e->tb[0];
    tbs[1] = e->tb[1];
}

static inline void maybe_dump(void)
{
    static unsigned k;
    if ((++k & 1023) == 0) {
        double t = now();
        sync_sb();
        if (rdtb && reg_tbl && reg_tbu) {
            uint32_t hi = rd32(reg_tbu), lo = rd32(reg_tbl), hi2 = rd32(reg_tbu);
            if (hi2 != hi) {
                lo = rd32(reg_tbl);
            }
            gtb = ((uint64_t)hi2 << 32) | lo;
        }
        if (t - last_tot >= 5.0) {
            last_tot = t;
            dump_tot(t);
        }
        if (t - last_sites >= site_iv) {
            last_sites = t;
            dump_sites(t);
        }
    }
}

static void wr32(struct qemu_plugin_register *r, uint32_t v)
{
    g_byte_array_set_size(rbuf, 0);
    qemu_plugin_read_register(r, rbuf);
    int len = rbuf->len;
    for (int i = len - 1; i >= 0; i--) {
        rbuf->data[i] = v & 0xff;
        v = (i >= len - 4) ? v >> 8 : 0;
    }
    qemu_plugin_write_register(r, rbuf);
}
/* emulate mtspr/mfspr THRM1-3 like our KVM patch (fixed 40 degrees) */
static void thrm_cb(unsigned int vcpu, void *ud)
{
    Site *s = ud;
    s->count++;
    cnt[s->mode][s->cls]++;
    thrm_emul++;
    uint32_t w = s->insn;
    uint32_t spr = ((w >> 16) & 0x1f) | (((w >> 11) & 0x1f) << 5);
    int r = (w >> 21) & 31, i = spr - 1020;
    if (i < 0 || i > 2) {
        return;
    }
    if (((w >> 1) & 0x3ff) == 467) {
        thrm_val[i] = rd32(reg_gpr[r]);
    } else {
        uint32_t t = thrm_val[i];
        if (i < 2 && (t & 1)) {
            int below = (t & (0x7fu << 23)) < (40u << 23);
            t &= ~0x80000000u;
            t |= 0x40000000u;
            if (below == !(t & 4)) {
                t |= 0x80000000u;
            }
        }
        wr32(reg_gpr[r], t);
    }
    qemu_plugin_set_pc(s->pc + 4);
}

static void aexec_cb(unsigned int vcpu, void *ud)
{
    ASite *a = ud;
    a->exec++;
    ac_exec[a->mode][a->ac]++;
    a->fresh = true;
    acur = a;
}
static void amem_cb(unsigned int vcpu, qemu_plugin_meminfo_t info, uint64_t va, void *ud)
{
    ASite *a = ud;
    if (!a->fresh) {
        return;
    }
    a->fresh = false;
    bool mis;
    switch (a->ac) {
    case 0: mis = va & 3; break;
    case 1: mis = va & 3; break;   /* 7450: FP ld/st not word aligned -> alignment */
    case 2: case 3: case 4: mis = va & 3; break;
    case 5: mis = false; break;
    default: mis = false;
    }
    if (a->ac == 1 && !mis && (va & 7)) {
        /* word- but not doubleword-aligned double: counted separately below */
        ac_mis[a->mode][7]++;
    }
    if (mis) {
        a->mis++;
        ac_mis[a->mode][a->ac]++;
    }
}
static int aclass(uint32_t w)
{
    uint32_t op = w >> 26, xo = (w >> 1) & 0x3ff;
    switch (op) {
    case 48: case 49: case 52: case 53: return 0;  /* lfs lfsu stfs stfsu */
    case 50: case 51: case 54: case 55: return 1;  /* lfd lfdu stfd stfdu */
    case 46: case 47: return 2;
    case 31:
        switch (xo) {
        case 535: case 567: case 663: case 695: return 0; /* lfsx lfsux stfsx stfsux */
        case 599: case 631: case 727: case 759: case 983: return 1; /* lfdx lfdux stfdx stfdux stfiwx */
        case 533: case 597: case 661: case 725: return 3;
        case 20: case 150: return 4;
        case 1014: return 5;
        }
    }
    return -1;
}

static void wtrack_cb(unsigned int vcpu, void *ud)
{
    Site *s = ud;
    s->count++;
    cnt[s->mode][s->cls]++;
    uint32_t w = s->insn;
    uint32_t xo = (w >> 1) & 0x3ff;
    uint32_t v = rd32(reg_gpr[(w >> 21) & 31]);
    if (xo == 467) {
        uint32_t spr = ((w >> 16) & 0x1f) | (((w >> 11) & 0x1f) << 5);
        int i = spr - 528;
        if (i >= 0 && i < 48) {
            /* group: consecutive BAT writes within 64 bytes of code */
            if (s->pc - last_bat_pc > 64) {
                if (last_bat_pc) {
                    if (grp_changed) batgrp_chg++; else batgrp_same++;
                }
                grp_changed = false;
            }
            last_bat_pc = s->pc;
            if (bat_seen[i] && bat_last[i] == v) {
                bat_same++;
            } else {
                bat_chg++;
                grp_changed = true;
            }
            bat_seen[i] = true;
            bat_last[i] = v;
        }
    } else {
        int n = (xo == 210) ? ((w >> 16) & 15) : (rd32(reg_gpr[(w >> 11) & 31]) >> 28);
        if (sr_seen[n] && sr_last[n] == v) {
            sr_same++;
        } else {
            sr_chg++;
        }
        sr_seen[n] = true;
        sr_last[n] = v;
    }
    maybe_dump();
}

static void priv_cb(unsigned int vcpu, void *ud)
{
    Site *s = ud;
    s->count++;
    cnt[s->mode][s->cls]++;
    if (check && reg_msr) {
        uint32_t msr = rd32(reg_msr);
        checks++;
        if (((msr >> 14) & 1) != (uint32_t)s->mode) {
            mode_mismatch++;
        }
    }
    maybe_dump();
}

static void tb_cb(unsigned int vcpu, void *ud)
{
    TBSite *s = ud;
    s->count++;
}

static uint64_t *excpc_slot(uint64_t key)
{
    uint64_t *v = g_hash_table_lookup(excpc_ht, &key);
    if (!v) {
        uint64_t *k = g_new(uint64_t, 1);
        *k = key;
        v = g_new0(uint64_t, 1);
        g_hash_table_insert(excpc_ht, k, v);
    }
    return v;
}

static void discon_cb(unsigned int vcpu, enum qemu_plugin_discon_type type,
                      uint64_t from_pc, uint64_t to_pc, void *ud0)
{
    uint32_t vec = to_pc & 0xffffffff;
    if ((vec & 0xfff00000) == 0xfff00000) {
        vec &= 0xfffff;
    }
    if (vec >= 0x100 && vec < 0x4000 && (vec & 0xff) == 0) {
        uint32_t srr1 = reg_srr1 ? rd32(reg_srr1) : 0;
        int pr = (srr1 >> 14) & 1;
        exc[pr][(vec >> 8) & 63]++;
        if (vec == 0x700 || vec == 0x300 || vec == 0x400 || vec == 0x600 ||
            vec == 0x800 || vec == 0xf20 || vec == 0x1000 || vec == 0x1100 ||
            vec == 0x1200 || vec == 0xc00) {
            (*excpc_slot(((uint64_t)vec << 40) | ((uint64_t)pr << 32) |
                         (uint32_t)from_pc))++;
        }
    } else {
        exc_other++;
    }
}

/* classify an instruction; returns class name or NULL if not interesting */
static const char *classify(uint32_t w, char *buf)
{
    uint32_t op = w >> 26;
    if (op == 17) {
        return "sc";
    }
    if (op == 19) {
        uint32_t xo = (w >> 1) & 0x3ff;
        if (xo == 50) {
            return "rfi";
        }
        return NULL;
    }
    if (op != 31) {
        return NULL;
    }
    uint32_t xo = (w >> 1) & 0x3ff;
    uint32_t spr = ((w >> 16) & 0x1f) | (((w >> 11) & 0x1f) << 5);
    switch (xo) {
    case 83: return "mfmsr";
    case 146: return "mtmsr";
    case 595: return "mfsr";
    case 659: return "mfsrin";
    case 210: return "mtsr";
    case 242: return "mtsrin";
    case 306: return "tlbie";
    case 370: return "tlbia";
    case 566: return "tlbsync";
    case 470: return "dcbi";
    case 978: return "tlbld";
    case 1010: return "tlbli";
    case 339:
    case 467:
        if (!(spr & 0x10)) {
            return NULL; /* user SPR (XER, LR, CTR, ...) */
        }
        {
            const char *n = NULL;
            switch (spr) {
            case 18: n = "DSISR"; break;
            case 19: n = "DAR"; break;
            case 22: n = "DEC"; break;
            case 25: n = "SDR1"; break;
            case 26: n = "SRR0"; break;
            case 27: n = "SRR1"; break;
            case 272: case 273: case 274: case 275:
                n = NULL; break;
            case 276: case 277: case 278: case 279:
                n = NULL; break;
            case 282: n = "EAR"; break;
            case 284: n = "TBL"; break;
            case 285: n = "TBU"; break;
            case 287: n = "PVR"; break;
            case 1008: n = "HID0"; break;
            case 1009: n = "HID1"; break;
            case 1017: n = "L2CR"; break;
            case 1018: n = "L3CR"; break;
            case 1019: n = "ICTC"; break;
            case 1020: n = "THRM1"; break;
            case 1021: n = "THRM2"; break;
            case 1022: n = "THRM3"; break;
            case 1023: n = "PIR"; break;
            case 1013: n = "DABR"; break;
            case 1010: n = "IABR"; break;
            case 952: case 953: case 954: case 956: case 957: case 958:
                n = "PMC/MMCR"; break;
            case 1014: n = "MSSCR0"; break;
            case 1015: n = "MSSSR0"; break;
            default: break;
            }
            if (spr >= 272 && spr <= 279) {
                sprintf(buf, "%s_SPRG%d", xo == 339 ? "mfspr" : "mtspr", spr - 272);
                return buf;
            }
            if (spr >= 528 && spr <= 543) {
                sprintf(buf, "%s_%cBAT", xo == 339 ? "mfspr" : "mtspr",
                        spr < 536 ? 'I' : 'D');
                return buf;
            }
            if (spr >= 560 && spr <= 575) {
                sprintf(buf, "%s_%cBAT4-7", xo == 339 ? "mfspr" : "mtspr",
                        spr < 568 ? 'I' : 'D');
                return buf;
            }
            if (n) {
                sprintf(buf, "%s_%s", xo == 339 ? "mfspr" : "mtspr", n);
            } else {
                sprintf(buf, "%s_%d", xo == 339 ? "mfspr" : "mtspr", spr);
            }
            return buf;
        }
    default:
        return NULL;
    }
}


static void tb_trans2(struct qemu_plugin_tb *tb, void *ud0)
{
    int mode = 0;
    if (reg_msr) {
        mode = (rd32(reg_msr) >> 14) & 1;
    }
    size_t n = qemu_plugin_tb_n_insns(tb);
    qemu_plugin_u64 ins = { sb, offsetof(SB, ins) + mode * 8 };
    qemu_plugin_u64 tbc = { sb, offsetof(SB, tb) + mode * 8 };
    qemu_plugin_register_vcpu_tb_exec_inline_per_vcpu(
        tb, QEMU_PLUGIN_INLINE_ADD_U64, ins, n);
    qemu_plugin_register_vcpu_tb_exec_inline_per_vcpu(
        tb, QEMU_PLUGIN_INLINE_ADD_U64, tbc, 1);
    if (tbprof && mode == 0) {
        uint32_t pc = qemu_plugin_tb_vaddr(tb);
        uint64_t key = ((uint64_t)pc << 8) | (n & 0xff);
        TBSite *s = g_hash_table_lookup(tb_ht, &key);
        if (!s) {
            s = g_new0(TBSite, 1);
            s->pc = pc;
            s->ninsn = n;
            uint64_t *k = g_new(uint64_t, 1);
            *k = key;
            g_hash_table_insert(tb_ht, k, s);
            g_ptr_array_add(tbsites, s);
        }
        qemu_plugin_register_vcpu_tb_exec_cb(tb, tb_cb, QEMU_PLUGIN_CB_NO_REGS,
                                             s);
    }
    for (size_t i = 0; i < n; i++) {
        struct qemu_plugin_insn *in = qemu_plugin_tb_get_insn(tb, i);
        uint32_t w;
        if (qemu_plugin_insn_data(in, &w, 4) != 4) {
            continue;
        }
        w = GUINT32_FROM_BE(w);
        int ac = align_chk ? aclass(w) : -1;
        if (ac >= 0) {
            uint32_t apc = qemu_plugin_insn_vaddr(in);
            uint64_t akey = ((uint64_t)apc << 1) | mode | ((uint64_t)w << 33);
            ASite *a = g_hash_table_lookup(aht, &akey);
            if (!a) {
                a = g_new0(ASite, 1);
                a->pc = apc; a->insn = w; a->mode = mode; a->ac = ac;
                uint64_t *k = g_new(uint64_t, 1);
                *k = akey;
                g_hash_table_insert(aht, k, a);
                g_ptr_array_add(asites, a);
            }
            qemu_plugin_register_vcpu_insn_exec_cb(in, aexec_cb, QEMU_PLUGIN_CB_NO_REGS, a);
            qemu_plugin_register_vcpu_mem_cb(in, amem_cb, QEMU_PLUGIN_CB_NO_REGS, QEMU_PLUGIN_MEM_RW, a);
        }
        char buf[48];
        const char *c = classify(w, buf);
        if (!c) {
            continue;
        }
        uint32_t pc = qemu_plugin_insn_vaddr(in);
        uint64_t key = ((uint64_t)pc << 1) | mode | ((uint64_t)w << 33);
        Site *s = g_hash_table_lookup(site_ht, &key);
        if (!s) {
            s = g_new0(Site, 1);
            s->pc = pc;
            s->insn = w;
            s->mode = mode;
            s->cls = cls_get(c);
            uint64_t *k = g_new(uint64_t, 1);
            *k = key;
            g_hash_table_insert(site_ht, k, s);
            g_ptr_array_add(sites, s);
        }
        if (strstr(c, "THRM") && thrm_emu) {
            qemu_plugin_register_vcpu_insn_exec_cb(in, thrm_cb,
                                                   QEMU_PLUGIN_CB_RW_REGS_PC, s);
            continue;
        }
        if (mode == 0 && ((strstr(c, "mtspr_") && strstr(c, "BAT")) || !strcmp(c, "mtsr") || !strcmp(c, "mtsrin"))) {
            qemu_plugin_register_vcpu_insn_exec_cb(in, wtrack_cb,
                                                   QEMU_PLUGIN_CB_R_REGS, s);
            continue;
        }
        qemu_plugin_register_vcpu_insn_exec_cb(
            in, priv_cb, (check || rdtb) ? QEMU_PLUGIN_CB_R_REGS : QEMU_PLUGIN_CB_NO_REGS,
            s);
    }
}


static void vcpu_init(unsigned int vcpu, void *ud0)
{
    GArray *regs = qemu_plugin_get_registers();
    FILE *f = fopen(g_strdup_printf("%s.regs", outp), "w");
    for (guint i = 0; i < regs->len; i++) {
        qemu_plugin_reg_descriptor *d =
            &g_array_index(regs, qemu_plugin_reg_descriptor, i);
        if (f) {
            fprintf(f, "%s %s\n", d->name, d->feature ? d->feature : "");
        }
        if (!strcmp(d->name, "tbl") && !reg_tbl) {
            reg_tbl = d->handle;
        }
        if (!strcmp(d->name, "tbu") && !reg_tbu) {
            reg_tbu = d->handle;
        }
        if (d->name[0] == 'r' && d->name[1] >= '0' && d->name[1] <= '9') {
            int k = atoi(d->name + 1);
            if (k >= 0 && k < 32 && !reg_gpr[k]) {
                reg_gpr[k] = d->handle;
            }
        }
        if (!strcmp(d->name, "msr")) {
            reg_msr = d->handle;
        }
        if (!strcmp(d->name, "srr1") || !strcmp(d->name, "SRR1")) {
            reg_srr1 = d->handle;
        }
    }
    if (f) {
        fclose(f);
    }
    g_array_free(regs, TRUE);
}

static void at_exit(void *p)
{
    sync_sb();
    double t = now();
    dump_tot(t);
    dump_sites(t);
    fclose(ftot);
}

QEMU_PLUGIN_EXPORT int qemu_plugin_install(qemu_plugin_id_t id,
                                           const qemu_info_t *info, int argc,
                                           char **argv)
{
    outp = g_strdup("privprof");
    for (int i = 0; i < argc; i++) {
        char *a = argv[i];
        if (g_str_has_prefix(a, "out=")) {
            outp = g_strdup(a + 4);
        } else if (g_str_has_prefix(a, "tbprof=")) {
            qemu_plugin_bool_parse("tbprof", a + 7, &tbprof);
        } else if (g_str_has_prefix(a, "rdtb=")) {
            qemu_plugin_bool_parse("rdtb", a + 5, &rdtb);
        } else if (g_str_has_prefix(a, "siteiv=")) {
            site_iv = atof(a + 7);
        } else if (g_str_has_prefix(a, "thrm=")) {
            qemu_plugin_bool_parse("thrm", a + 5, &thrm_emu);
        } else if (g_str_has_prefix(a, "align=")) {
            qemu_plugin_bool_parse("align", a + 6, &align_chk);
        } else if (g_str_has_prefix(a, "check=")) {
            qemu_plugin_bool_parse("check", a + 6, &check);
        }
    }
    rbuf = g_byte_array_new();
    sites = g_ptr_array_new();
    tbsites = g_ptr_array_new();
    site_ht = g_hash_table_new(g_int64_hash, g_int64_equal);
    tb_ht = g_hash_table_new(g_int64_hash, g_int64_equal);
    excpc_ht = g_hash_table_new(g_int64_hash, g_int64_equal);
    asites = g_ptr_array_new();
    aht = g_hash_table_new(g_int64_hash, g_int64_equal);
    sb = qemu_plugin_scoreboard_new(sizeof(SB));
    ftot = fopen(g_strdup_printf("%s.tot", outp), "w");
    t0 = last_tot = last_sites = now();
    qemu_plugin_register_vcpu_init_cb(id, vcpu_init, NULL);
    qemu_plugin_register_vcpu_tb_trans_cb(id, tb_trans2, NULL);
    qemu_plugin_register_vcpu_discon_cb(id, QEMU_PLUGIN_DISCON_ALL, discon_cb, NULL);
    qemu_plugin_register_atexit_cb(id, at_exit, NULL);
    return 0;
}
