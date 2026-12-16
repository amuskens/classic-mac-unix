/*
 * macbox - run a 32-bit-clean Mac ROM (and later System 7) natively on the
 * host 68k CPU, inside an ordinary Linux user process.
 *
 * Milestone 1 skeleton (see docs/macbox-design.md):
 *   - maps Mac RAM (low memory included) at 0, the ROM at 0x40800000 and a
 *     scratch page that stands in for hardware registers;
 *   - applies the Basilisk II "32-bit ROM" boot patches that keep the ROM
 *     away from real hardware (ported from BasiliskII/src/rom_patches.cpp,
 *     patch_rom_32(), minus slot ROM and drivers);
 *   - runs the ROM in user mode. Privileged instructions (SR moves, RTE,
 *     MOVEC, cache and PMMU ops, FSAVE/FRESTORE, STOP) fault into SIGILL and
 *     are emulated against a virtual SR, as in the NetBSD/m68k native path of
 *     BasiliskII/src/Unix/main_unix.cpp (sigill_handler);
 *   - A-line traps get a format-0 exception frame on the Mac stack and are
 *     sent to the Mac's own trap dispatcher through the vector at 0x28;
 *   - EMUL_OP opcodes (0x71xx, an illegal MOVEQ form) call host C code on
 *     the Mac stack through a trampoline (BasiliskII/src/Unix/asm_support.s);
 *   - a 60.15 Hz SIGALRM becomes a level-1 autovector interrupt when the
 *     virtual interrupt mask allows it.
 * It stops at the EMUL_OP that Basilisk uses to install its drivers
 * (ROM+0x1142): by then the Memory Manager, trap tables and most of the
 * Start Manager have run natively.
 *
 * Build: m68k-linux-gnu-gcc -m68030 -Os -static -Wall
 *          -fno-delete-null-pointer-checks -o macbox macbox.c
 * Run (root): echo 0 > /proc/sys/vm/mmap_min_addr
 *             macbox -r /path/to/QUADRA650.ROM [-m 8] [-t] [-T]
 *
 * Large parts are ports of Basilisk II, (C) 1997-2008 Christian Bauer,
 * GPL v2 or later; so is this file.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>

/* ------------------------------------------------------------------ layout */

#define RAM_BASE      0x00000000u   /* low memory globals live in RAM 0..0x2800 */
#define ROM_BASE      0x40800000u   /* where a real Quadra/IIci sees its ROM */
#define ROM_MAX       0x00100000u
#define IO_BASE       0x50000000u   /* left unmapped: hardware access -> SIGSEGV */
#define IO_END        0x60000000u
#define FB_BASE       0x60000000u   /* reserved for the M2 frame buffer */
#define SCRATCH_BASE  0x6F000000u   /* fake hardware registers (Basilisk ScratchMem) */
#define SCRATCH_SIZE  0x00010000u
#define HOST_BASE     0x80000000u   /* this program, its heap, stack, mmaps */

#define SCRATCH_MEM   (SCRATCH_BASE + SCRATCH_SIZE / 2)

static uint32_t ram_size = 8u << 20;
static uint32_t rom_size;

/* ---------------------------------------------------------- virtual CPU */

#define SR_T1   0x8000
#define SR_T0   0x4000
#define SR_S    0x2000
#define SR_M    0x1000
#define SR_IPL  0x0700
#define SR_SYS  (SR_T1 | SR_T0 | SR_S | SR_M | SR_IPL)   /* bits we keep virtually */

/* Referenced from the assembly below, hence global and "used". */
__attribute__((used)) volatile uint16_t mb_vsr = 0x2700;  /* system byte of SR */
__attribute__((used)) volatile uint32_t mb_intflags;      /* pending virtual IRQ sources */

static uint32_t v_vbr, v_cacr, v_sfc, v_dfc, v_usp, v_msp, v_isp;
static uint32_t v_tc, v_mmusr;
static int cpu_type = 3;   /* 3 = 68030, 4 = 68040 (what the ROM is told) */
static int fpu_type = 1;

/* Interrupt sources (BasiliskII/src/include/main.h) */
enum {
    INTFLAG_60HZ = 1, INTFLAG_1HZ = 2, INTFLAG_SERIAL = 4, INTFLAG_ETHER = 8,
    INTFLAG_AUDIO = 16, INTFLAG_TIMER = 32, INTFLAG_ADB = 64, INTFLAG_NMI = 128
};

/* EMUL_OP opcodes (BasiliskII/src/include/emul_op.h) */
enum {
    M68K_EXEC_RETURN = 0x7100, M68K_EMUL_BREAK, M68K_EMUL_OP_SHUTDOWN,
    M68K_EMUL_OP_RESET, M68K_EMUL_OP_CLKNOMEM, M68K_EMUL_OP_READ_XPRAM,
    M68K_EMUL_OP_READ_XPRAM2, M68K_EMUL_OP_PATCH_BOOT_GLOBS,
    M68K_EMUL_OP_FIX_BOOTSTACK, M68K_EMUL_OP_FIX_MEMSIZE,
    M68K_EMUL_OP_INSTALL_DRIVERS, M68K_EMUL_OP_SERD,
    M68K_EMUL_OP_SONY_OPEN, M68K_EMUL_OP_SONY_PRIME, M68K_EMUL_OP_SONY_CONTROL,
    M68K_EMUL_OP_SONY_STATUS, M68K_EMUL_OP_DISK_OPEN, M68K_EMUL_OP_DISK_PRIME,
    M68K_EMUL_OP_DISK_CONTROL, M68K_EMUL_OP_DISK_STATUS, M68K_EMUL_OP_CDROM_OPEN,
    M68K_EMUL_OP_CDROM_PRIME, M68K_EMUL_OP_CDROM_CONTROL, M68K_EMUL_OP_CDROM_STATUS,
    M68K_EMUL_OP_VIDEO_OPEN, M68K_EMUL_OP_VIDEO_CONTROL, M68K_EMUL_OP_VIDEO_STATUS,
    M68K_EMUL_OP_SERIAL_OPEN, M68K_EMUL_OP_SERIAL_PRIME, M68K_EMUL_OP_SERIAL_CONTROL,
    M68K_EMUL_OP_SERIAL_STATUS, M68K_EMUL_OP_SERIAL_CLOSE, M68K_EMUL_OP_ETHER_OPEN,
    M68K_EMUL_OP_ETHER_CONTROL, M68K_EMUL_OP_ETHER_READ_PACKET, M68K_EMUL_OP_ADBOP,
    M68K_EMUL_OP_INSTIME, M68K_EMUL_OP_RMVTIME, M68K_EMUL_OP_PRIMETIME,
    M68K_EMUL_OP_MICROSECONDS, M68K_EMUL_OP_SCSI_DISPATCH, M68K_EMUL_OP_IRQ,
    M68K_EMUL_OP_PUT_SCRAP, M68K_EMUL_OP_GET_SCRAP, M68K_EMUL_OP_CHECKLOAD,
    M68K_EMUL_OP_AUDIO, M68K_EMUL_OP_EXTFS_COMM, M68K_EMUL_OP_EXTFS_HFS,
    M68K_EMUL_OP_BLOCK_MOVE, M68K_EMUL_OP_SOUNDIN_OPEN, M68K_EMUL_OP_SOUNDIN_PRIME,
    M68K_EMUL_OP_SOUNDIN_CONTROL, M68K_EMUL_OP_SOUNDIN_STATUS,
    M68K_EMUL_OP_SOUNDIN_CLOSE, M68K_EMUL_OP_DEBUGUTIL, M68K_EMUL_OP_IDLE_TIME,
    M68K_EMUL_OP_SUSPEND, M68K_EMUL_OP_MAX,
    /* macbox-private opcodes */
    MB_OP_QEMU_SR = 0x71FC,     /* -Q: a MOVE to/from SR the ROM had here */
    MB_OP_IRQPOINT = 0x71FE     /* return from trampoline with an IRQ pending */
};

#define M68K_NOP    0x4e71
#define M68K_RTS    0x4e75
#define M68K_JMP    0x4ef9

/* Register block shared with the assembly trampoline (layout fixed:
 * d0-d7 at 0, a0-a7 at 32, ccr word at 64, pc at 66; m68k aligns longs to 2). */
struct M68kRegisters {
    uint32_t d[8];
    uint32_t a[8];
    uint16_t sr;
    uint32_t pc;
};
_Static_assert(offsetof(struct M68kRegisters, sr) == 64, "regs.sr");
_Static_assert(offsetof(struct M68kRegisters, pc) == 66, "regs.pc");

/* --------------------------------------------------------------- options */

static const char *rom_path, *xpram_path = "macbox.xpram";
static int opt_trace, opt_atrace, opt_continue, opt_nopatch, opt_model = 5;
static long opt_maxevents;

/* ---------------------------------------------------------------- stats */

static unsigned long n_atrap, n_priv, n_emulop, n_irq, n_irq_deferred, n_ticks,
                     n_fline, n_events;

/* A small ring of recent events, printed on fatal errors. */
#define RING 32
static struct { uint32_t pc; uint16_t op; char kind; } ring[RING];
static unsigned ring_pos;
static void ring_add(char kind, uint32_t pc, uint16_t op)
{
    ring[ring_pos % RING].pc = pc;
    ring[ring_pos % RING].op = op;
    ring[ring_pos % RING].kind = kind;
    ring_pos++;
}

/* -------------------------------------------------------------- output */

static void msg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void msg(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (n > (int)sizeof buf - 1) n = sizeof buf - 1;
    if (n > 0) { ssize_t r = write(2, buf, n); (void)r; }
}

/* --------------------------------------------------- guest memory access */
/* The host is big-endian and Mac addresses are host addresses (Basilisk's
 * REAL_ADDRESSING). The empty asm hides small constant addresses from GCC,
 * which otherwise treats e.g. *(uint32_t *)0x16a as a null dereference. */

static inline uintptr_t mac_addr(uint32_t a)
{
    uintptr_t p = a;
    __asm__("" : "+r"(p));
    return p;
}
static inline uint8_t  rd8(uint32_t a)  { return *(volatile uint8_t  *)mac_addr(a); }
static inline uint16_t rd16(uint32_t a) { return *(volatile uint16_t *)mac_addr(a); }
static inline uint32_t rd32(uint32_t a) { return *(volatile uint32_t *)mac_addr(a); }
static inline void wr8(uint32_t a, uint8_t v)   { *(volatile uint8_t  *)mac_addr(a) = v; }
static inline void wr16(uint32_t a, uint16_t v) { *(volatile uint16_t *)mac_addr(a) = v; }
static inline void wr32(uint32_t a, uint32_t v) { *(volatile uint32_t *)mac_addr(a) = v; }
static inline uint8_t *host_ptr(uint32_t a) { return (uint8_t *)mac_addr(a); }

static int is_guest_pc(uint32_t pc) { return pc < HOST_BASE; }

/* Set/clear interrupt flags with one read-modify-write instruction, so a
 * signal cannot split it (as BasiliskII/src/Unix/asm_support.s does). */
static inline void intflag_set(uint32_t f)
{
    __asm__ volatile("or.l %1,%0" : "+m"(mb_intflags) : "d"(f) : "cc");
}
static inline void intflag_clear(uint32_t f)
{
    __asm__ volatile("and.l %1,%0" : "+m"(mb_intflags) : "d"(~f) : "cc");
}

/* Local time offset, computed once: localtime_r() takes a lock and must not
 * be called from the tick signal handler. */
static long tz_offset;
static uint32_t mac_datetime(void)
{
    return (uint32_t)(time(NULL) + tz_offset + 2082844800u);   /* secs since 1904 */
}

static void flush_caches(void)
{
    /* FLUSH_SCOPE_ALL (3), FLUSH_CACHE_BOTH (3). On a 020/030 any flush is
     * a whole-cache CACR write anyway; SCOPE_ALL needs CAP_SYS_ADMIN. */
    if (syscall(SYS_cacheflush, 0, 3, 3, 0) < 0) {
        syscall(SYS_cacheflush, (long)ROM_BASE, 2, 3, (long)rom_size);
        syscall(SYS_cacheflush, (long)RAM_BASE, 2, 3, (long)ram_size);
    }
}

/* ------------------------------------------------------ ucontext helpers */

#define GREGS(uc) ((uc)->uc_mcontext.gregs)
/* The kernel keeps the exception frame's format/vector word right after the
 * 216-byte FPU state in the ucontext filler (arch/m68k/kernel/signal.c:
 * uc_formatvec = uc_filler[FPCONTEXT_SIZE/4]), followed by the extra words
 * of long frames (uc_extra). */
static int opt_qemu;
static inline unsigned long *uc_formatvec(ucontext_t *uc)
{
    /* qemu-user never fills this slot; what is there is stale. */
    if (opt_qemu) uc->__glibc_reserved1[54] = 0;
    return &uc->__glibc_reserved1[54];
}
static inline uint8_t *uc_extra(ucontext_t *uc)
{
    return (uint8_t *)&uc->__glibc_reserved1[55];
}

static uint16_t full_sr(greg_t *g) { return (mb_vsr & SR_SYS) | (g[R_PS] & 0xff); }

static void push16(greg_t *g, uint16_t v) { g[R_SP] -= 2; wr16(g[R_SP], v); }
static void push32(greg_t *g, uint32_t v) { g[R_SP] -= 4; wr32(g[R_SP], v); }

static void dump_state(ucontext_t *uc, const char *why);
static int qemu_orig_op(uint32_t pc);

/* Build a 68020+ exception frame on the Mac stack (Mac OS keeps everything
 * on one supervisor stack, so the frame goes on A7) and continue at the
 * Mac's own handler from the vector table. format 2 frames carry the address
 * of the faulting instruction (CHK, TRAPV, DIVZ, TRACE). */
static void take_exception(ucontext_t *uc, uint16_t vecoff, uint32_t pc,
                           int format, uint32_t iaddr, int ipl)
{
    greg_t *g = GREGS(uc);
    uint16_t sr = full_sr(g);
    if (opt_trace && vecoff != 0x28)
        msg("exception vector %03x (pc=%08x sr=%04x) -> Mac handler %08x\n", vecoff,
            (unsigned)pc, sr, (unsigned)rd32(v_vbr + vecoff));
    if (format == 2)
        push32(g, iaddr);
    push16(g, (uint16_t)((format << 12) | vecoff));
    push32(g, pc);
    push16(g, sr);
    mb_vsr = (mb_vsr | SR_S) & ~(SR_T1 | SR_T0);
    if (ipl >= 0)
        mb_vsr = (mb_vsr & ~SR_IPL) | (ipl << 8);
    g[R_PC] = rd32(v_vbr + vecoff);
    /* Resume with a plain format-0 frame: drop any bus-error state. */
    *uc_formatvec(uc) = vecoff & 0xfff;
}

/* Deliver a pending virtual interrupt if the Mac would take one now. */
static void deliver_pending(ucontext_t *uc)
{
    greg_t *g = GREGS(uc);
    if (!mb_intflags || (mb_vsr & SR_IPL))
        return;
    if (!is_guest_pc(g[R_PC]) || (*uc_formatvec(uc) >> 12) != 0) {
        n_irq_deferred++;           /* in host code or mid-instruction: later */
        return;
    }
    n_irq++;
    /* Level 1 autovector (VIA1), as Basilisk does for every source; the
     * ROM's level-1 handler is patched to call EMUL_OP_IRQ. */
    take_exception(uc, 0x64, g[R_PC], 0, 0, 1);
}

/* Write the system byte of SR, CCR into the context. */
static void set_sr(ucontext_t *uc, uint16_t sr)
{
    greg_t *g = GREGS(uc);
    static int warned;
    g[R_PS] = (g[R_PS] & ~0xff) | (sr & 0xff);
    mb_vsr = sr & SR_SYS;
    if (!(sr & SR_S) && !warned) {
        warned = 1;
        msg("macbox: guest cleared the S bit (user mode) at pc=%08x; ignored\n",
            (unsigned)g[R_PC]);
    }
}

/* ------------------------------------------------- effective addresses */

enum { EA_DREG, EA_AREG, EA_MEM, EA_IMM };
typedef struct { int kind; int reg; uint32_t addr; uint32_t imm; } ea_t;

static uint32_t index_value(greg_t *g, uint16_t ext)
{
    int r = (ext >> 12) & 7;
    uint32_t v = (ext & 0x8000) ? (uint32_t)g[R_A0 + r] : (uint32_t)g[R_D0 + r];
    if (!(ext & 0x0800))
        v = (uint32_t)(int32_t)(int16_t)v;
    return v << ((ext >> 9) & 3);
}

/* Brief or full (020+) extension word format for (d8,An,Xn) and (d8,PC,Xn). */
static uint32_t indexed_ea(greg_t *g, uint32_t base, uint32_t *ext)
{
    uint16_t w = rd16(*ext); *ext += 2;
    if (!(w & 0x0100))
        return base + (int8_t)(w & 0xff) + index_value(g, w);
    uint32_t bd = 0, od = 0, x = 0;
    if (w & 0x0080) base = 0;                          /* BS */
    switch ((w >> 4) & 3) {                            /* BD size */
    case 2: bd = (int32_t)(int16_t)rd16(*ext); *ext += 2; break;
    case 3: bd = rd32(*ext); *ext += 4; break;
    }
    if (!(w & 0x0040)) x = index_value(g, w);          /* IS */
    int iis = w & 7;
    if (iis == 0)
        return base + bd + x;
    switch (iis & 3) {
    case 2: od = (int32_t)(int16_t)rd16(*ext); *ext += 2; break;
    case 3: od = rd32(*ext); *ext += 4; break;
    }
    if (w & 0x0040)                                    /* memory indirect */
        return rd32(base + bd) + od;
    if (iis & 4)                                       /* postindexed */
        return rd32(base + bd) + x + od;
    return rd32(base + bd + x) + od;                   /* preindexed */
}

/* Decode an effective address. *ext points at the next extension word and is
 * advanced. size is the operand size (1, 2, 4, 8) for (An)+ / -(An) / #imm. */
static int decode_ea(greg_t *g, int mode, int reg, int size, uint32_t *ext, ea_t *ea)
{
    int step = (size == 1 && reg == 7) ? 2 : size;
    memset(ea, 0, sizeof *ea);
    ea->kind = EA_MEM;
    ea->reg = reg;
    switch (mode) {
    case 0: ea->kind = EA_DREG; return 1;
    case 1: ea->kind = EA_AREG; return 1;
    case 2: ea->addr = g[R_A0 + reg]; return 1;
    case 3: ea->addr = g[R_A0 + reg]; g[R_A0 + reg] += step; return 1;
    case 4: g[R_A0 + reg] -= step; ea->addr = g[R_A0 + reg]; return 1;
    case 5: ea->addr = g[R_A0 + reg] + (int16_t)rd16(*ext); *ext += 2; return 1;
    case 6: ea->addr = indexed_ea(g, g[R_A0 + reg], ext); return 1;
    case 7:
        switch (reg) {
        case 0: ea->addr = (uint32_t)(int32_t)(int16_t)rd16(*ext); *ext += 2; return 1;
        case 1: ea->addr = rd32(*ext); *ext += 4; return 1;
        case 2: ea->addr = *ext + (int16_t)rd16(*ext); *ext += 2; return 1;
        case 3: { uint32_t pcb = *ext; ea->addr = indexed_ea(g, pcb, ext); return 1; }
        case 4:
            ea->kind = EA_IMM;
            if (size == 4) { ea->imm = rd32(*ext); *ext += 4; }
            else { ea->imm = rd16(*ext); if (size == 1) ea->imm &= 0xff; *ext += 2; }
            return 1;
        }
    }
    return 0;
}

static uint32_t ea_read(greg_t *g, ea_t *ea, int size)
{
    uint32_t v;
    switch (ea->kind) {
    case EA_DREG: v = g[R_D0 + ea->reg]; break;
    case EA_AREG: v = g[R_A0 + ea->reg]; break;
    case EA_IMM:  return ea->imm;
    default:
        return size == 1 ? rd8(ea->addr) : size == 2 ? rd16(ea->addr) : rd32(ea->addr);
    }
    return size == 1 ? (v & 0xff) : size == 2 ? (v & 0xffff) : v;
}

static void ea_write(greg_t *g, ea_t *ea, int size, uint32_t v)
{
    uint32_t *r;
    switch (ea->kind) {
    case EA_DREG:
        r = (uint32_t *)&g[R_D0 + ea->reg];
        *r = size == 1 ? (*r & ~0xffu) | (v & 0xff)
           : size == 2 ? (*r & ~0xffffu) | (v & 0xffff) : v;
        return;
    case EA_AREG:
        g[R_A0 + ea->reg] = size == 2 ? (uint32_t)(int32_t)(int16_t)v : v;
        return;
    case EA_MEM:
        if (size == 1) wr8(ea->addr, v);
        else if (size == 2) wr16(ea->addr, v);
        else wr32(ea->addr, v);
        return;
    }
}

/* ----------------------------------------------- privileged instructions */

static uint32_t *movec_reg(uint16_t cr)
{
    switch (cr) {
    case 0x000: return &v_sfc;
    case 0x001: return &v_dfc;
    case 0x002: return &v_cacr;
    case 0x003: return &v_tc;        /* 040 TC */
    case 0x800: return &v_usp;
    case 0x801: return &v_vbr;
    case 0x803: return &v_msp;
    case 0x804: return &v_isp;
    case 0x805: return &v_mmusr;     /* 040 MMUSR */
    }
    return NULL;                     /* ITT/DTT/URP/SRP/CAAR: read as 0 */
}

/* FRESTORE of a null frame resets the FPU: do that in the saved context. */
static void fpu_reset(ucontext_t *uc)
{
    fpregset_t *f = &uc->uc_mcontext.fpregs;
    f->f_pcr = 0;
    f->f_psr = 0;
    f->f_fpiaddr = 0;
    for (int i = 0; i < 8; i++) {           /* non-signalling NaN */
        f->f_fpregs[i][0] = 0x7fff0000;
        f->f_fpregs[i][1] = 0xffffffff;
        f->f_fpregs[i][2] = 0xffffffff;
    }
}

/* 68030 PMMU (cpID 0) instructions: the MMU is "off" for the Mac. */
static int emulate_pmmu030(ucontext_t *uc, uint32_t pc, uint16_t op)
{
    greg_t *g = GREGS(uc);
    uint32_t ext = pc + 2;
    uint16_t w = rd16(ext); ext += 2;
    int mode = (op >> 3) & 7, reg = op & 7;
    ea_t ea;
    switch (w & 0xe000) {
    case 0x0000:            /* PMOVE TT0/TT1 */
    case 0x4000:            /* PMOVE TC/SRP/CRP */
    case 0x6000: {          /* PMOVE MMUSR */
        int preg = (w >> 10) & 7, size = 4;            /* TT0/TT1/TC: long */
        if ((w & 0xe000) == 0x6000) size = 2;           /* MMUSR: word */
        else if ((w & 0xe000) == 0x4000 && (preg == 2 || preg == 3)) size = 8;  /* SRP/CRP */
        if (!decode_ea(g, mode, reg, size, &ext, &ea)) return 0;
        if (w & 0x0200) {   /* MMU register -> memory: MMU off, all zero */
            if (size == 8) {
                if (ea.kind != EA_MEM) return 0;
                wr32(ea.addr, 0); wr32(ea.addr + 4, 0);
            } else
                ea_write(g, &ea, size, size == 2 ? v_mmusr : 0);
        }
        break;
    }
    case 0x2000:            /* PLOAD / PFLUSH: nothing cached, nothing to do */
        if (((w >> 10) & 7) == 6 && !decode_ea(g, mode, reg, 4, &ext, &ea)) return 0;
        if ((w & 0xfc00) == 0x2000 && !decode_ea(g, mode, reg, 4, &ext, &ea)) return 0;
        break;
    case 0x8000:            /* PTEST: report "no fault" */
        if (!decode_ea(g, mode, reg, 4, &ext, &ea)) return 0;
        v_mmusr = 0;
        break;
    default:
        return 0;
    }
    g[R_PC] = ext;
    return 1;
}

/* MOVE16 does not exist on the 68030; the ROM only uses it when told the CPU
 * is a 68040, but emulate it anyway (16-byte aligned line copy). */
static int emulate_move16(ucontext_t *uc, uint32_t pc, uint16_t op)
{
    greg_t *g = GREGS(uc);
    uint32_t src, dst, next = pc + 2;
    int ay = op & 7;
    if ((op & 0xfff8) == 0xf620) {          /* MOVE16 (Ax)+,(Ay)+ */
        uint16_t w = rd16(pc + 2);
        int ax = op & 7; ay = (w >> 12) & 7;
        src = g[R_A0 + ax] & ~15u; dst = g[R_A0 + ay] & ~15u;
        memmove(host_ptr(dst), host_ptr(src), 16);
        g[R_A0 + ax] += 16;
        if (ay != ax) g[R_A0 + ay] += 16;
        g[R_PC] = pc + 4;
        return 1;
    }
    uint32_t abs = rd32(pc + 2); next = pc + 6;
    switch (op & 0xfff8) {
    case 0xf600: src = g[R_A0 + ay]; dst = abs; g[R_A0 + ay] += 16; break;  /* (Ay)+,xxx.L */
    case 0xf608: src = abs; dst = g[R_A0 + ay]; g[R_A0 + ay] += 16; break;  /* xxx.L,(Ay)+ */
    case 0xf610: src = g[R_A0 + ay]; dst = abs; break;                      /* (Ay),xxx.L */
    case 0xf618: src = abs; dst = g[R_A0 + ay]; break;                      /* xxx.L,(Ay) */
    default: return 0;
    }
    memmove(host_ptr(dst & ~15u), host_ptr(src & ~15u), 16);
    g[R_PC] = next;
    return 1;
}

/* Emulate one supervisor-only (or 030-missing) instruction at pc.
 * Returns 1 if handled (context updated), 0 if unknown. */
static int emulate_priv(ucontext_t *uc, uint32_t pc, uint16_t op)
{
    greg_t *g = GREGS(uc);
    uint32_t ext = pc + 2;
    ea_t ea;
    int mode = (op >> 3) & 7, reg = op & 7;

    switch (op) {
    case 0x007c: set_sr(uc, full_sr(g) | rd16(ext));   g[R_PC] = pc + 4; return 1; /* ORI #,SR  */
    case 0x027c: set_sr(uc, full_sr(g) & rd16(ext));   g[R_PC] = pc + 4; return 1; /* ANDI #,SR */
    case 0x0a7c: set_sr(uc, full_sr(g) ^ rd16(ext));   g[R_PC] = pc + 4; return 1; /* EORI #,SR */
    case 0x4e72:                                                       /* STOP #imm */
        set_sr(uc, rd16(ext));
        g[R_PC] = pc + 4;
        if (!mb_intflags || (mb_vsr & SR_IPL)) {
            /* Idle until the next virtual interrupt: let SIGALRM in. */
            sigset_t m;
            sigprocmask(SIG_SETMASK, NULL, &m);
            sigdelset(&m, SIGALRM);
            while (!(mb_intflags && !(mb_vsr & SR_IPL)))
                sigsuspend(&m);
        }
        return 1;
    case 0x4e73: {                                                     /* RTE */
        /* Frame sizes beyond the 8-byte format-0 frame, by format
         * (as BasiliskII/src/Unix/main_unix.cpp sigill_handler). */
        static const int frame_adj[16] = { 0, 0, 4, 4, 8, 0, 0, 52, 50, 12, 24, 84, 16, 0, 0, 0 };
        uint32_t sp = g[R_SP];
        uint16_t sr = rd16(sp);
        uint32_t newpc = rd32(sp + 2);
        int fmt = rd16(sp + 6) >> 12;
        g[R_SP] = sp + 8 + frame_adj[fmt];
        set_sr(uc, sr);
        g[R_PC] = newpc;
        return 1;
    }
    case 0x4e70:                                                       /* RESET */
        msg("macbox: guest executed RESET at %08x (restart/shutdown)\n", (unsigned)pc);
        exit(0);
    case 0x4e7a: case 0x4e7b: {                                        /* MOVEC */
        uint16_t w = rd16(ext);
        uint32_t *rn = (uint32_t *)&g[((w & 0x8000) ? R_A0 : R_D0) + ((w >> 12) & 7)];
        uint32_t *cr = movec_reg(w & 0xfff);
        if (op == 0x4e7a) {                         /* Rc -> Rn */
            *rn = cr ? *cr : 0;
        } else {                                    /* Rn -> Rc */
            if (cr) *cr = *rn;
            if ((w & 0xfff) == 0x002) flush_caches();  /* CACR write: flush */
        }
        g[R_PC] = pc + 4;
        return 1;
    }
    }

    switch (op & 0xfff8) {
    case 0x4e60: v_usp = g[R_A0 + reg]; g[R_PC] = pc + 2; return 1;   /* MOVE An,USP */
    case 0x4e68: g[R_A0 + reg] = v_usp; g[R_PC] = pc + 2; return 1;   /* MOVE USP,An */
    }

    switch (op & 0xffc0) {
    case 0x46c0:                                                       /* MOVE <ea>,SR */
        if (!decode_ea(g, mode, reg, 2, &ext, &ea)) return 0;
        set_sr(uc, ea_read(g, &ea, 2));
        g[R_PC] = ext;
        return 1;
    case 0x40c0:                                                       /* MOVE SR,<ea> */
        if (!decode_ea(g, mode, reg, 2, &ext, &ea)) return 0;
        ea_write(g, &ea, 2, full_sr(g));
        g[R_PC] = ext;
        return 1;
    case 0xf300:                                                       /* FSAVE <ea> */
        if (!decode_ea(g, mode, reg, 4, &ext, &ea) || ea.kind != EA_MEM) return 0;
        /* Idle frame (version 0x41, size 0), as Basilisk writes. The real
         * FP registers stay in the FPU; the Process Manager saves them with
         * FMOVEM, which is not privileged. */
        wr32(ea.addr, fpu_type ? 0x41000000 : 0);
        g[R_PC] = ext;
        return 1;
    case 0xf340: {                                                     /* FRESTORE <ea> */
        int pi = (mode == 3);
        if (!decode_ea(g, mode, reg, pi ? 0 : 4, &ext, &ea) || ea.kind != EA_MEM) return 0;
        uint32_t hdr = rd32(ea.addr);
        if ((hdr >> 24) == 0)
            fpu_reset(uc);
        if (pi)
            g[R_A0 + reg] += 4 + ((hdr >> 16) & 0xff);
        g[R_PC] = ext;
        return 1;
    }
    case 0x0e00: case 0x0e40: case 0x0e80: {                           /* MOVES */
        static const int sz[3] = { 1, 2, 4 };
        int size = sz[(op >> 6) & 3];
        uint16_t w = rd16(ext); ext += 2;
        uint32_t *rn = (uint32_t *)&g[((w & 0x8000) ? R_A0 : R_D0) + ((w >> 12) & 7)];
        if (!decode_ea(g, mode, reg, size, &ext, &ea) || ea.kind != EA_MEM) return 0;
        if (w & 0x0800) ea_write(g, &ea, size, *rn);
        else {
            uint32_t v = ea_read(g, &ea, size);
            if (w & 0x8000) *rn = size == 1 ? (uint32_t)(int8_t)v : size == 2 ? (uint32_t)(int16_t)v : v;
            else { ea_t d = { EA_DREG, (w >> 12) & 7, 0, 0 }; ea_write(g, &d, size, v); }
        }
        g[R_PC] = ext;
        return 1;
    }
    }

    if ((op & 0xffc0) == 0xf000)                                       /* 030 PMMU */
        return emulate_pmmu030(uc, pc, op);
    if ((op & 0xff00) == 0xf400) {                                     /* 040 CINV/CPUSH */
        flush_caches();
        g[R_PC] = pc + 2;
        return 1;
    }
    if ((op & 0xffe0) == 0xf500 || (op & 0xffd8) == 0xf548) {         /* 040 PFLUSH/PTEST */
        g[R_PC] = pc + 2;
        return 1;
    }
    if ((op & 0xffc0) == 0xf600)                                       /* MOVE16 */
        return emulate_move16(uc, pc, op);
    return 0;
}

/* --------------------------------------------------- EMUL_OP trampoline */

/* Host side of an EMUL_OP runs as ordinary C on the Mac stack, after the
 * signal handler has returned, exactly like Basilisk's NetBSD/m68k native
 * mode (Unix/asm_support.s EmulOpTrampoline). It may call back into Mac code
 * with mb_execute68k()/mb_execute68k_trap() (Unix/asm_support.s Execute68k,
 * Execute68kTrap). Virtual interrupts are masked while host code runs. */
void mb_emul_op(int opcode, struct M68kRegisters *r);
void mb_emulop_trampoline(void);
void mb_irqpoint(void);
void mb_execute68k(uint32_t addr, struct M68kRegisters *r);
void mb_execute68k_trap(int trap, struct M68kRegisters *r);

__asm__(
"	.pushsection .text\n"
"	.even\n"
"	.globl	mb_emulop_trampoline\n"
"	.type	mb_emulop_trampoline,@function\n"
"mb_emulop_trampoline:\n"
"	move.l	%sp,%a0\n"              /* a0 = &regs, built by the SIGILL handler */
"	move.w	mb_vsr,%d0\n"
"	move.w	%d0,-(%sp)\n"           /* save virtual SR */
"	or.w	#0x0700,%d0\n"
"	move.w	%d0,mb_vsr\n"           /* mask virtual interrupts */
"	move.l	%a0,-(%sp)\n"           /* arg 2: regs */
"	move.l	66(%a0),%a1\n"
"	addq.l	#2,66(%a0)\n"           /* resume after the EMUL_OP word */
"	moveq	#0,%d0\n"
"	move.w	(%a1),%d0\n"
"	move.l	%d0,-(%sp)\n"           /* arg 1: opcode */
"	jsr	mb_emul_op\n"
"	addq.l	#4,%sp\n"
"	move.l	(%sp)+,%a0\n"
"	move.w	(%sp)+,mb_vsr\n"        /* restore virtual SR; sp == &regs again */
"	move.l	60(%sp),%a1\n"          /* a7 as left by the EMUL_OP (RESET moves it) */
"	move.l	66(%sp),-(%a1)\n"       /* pc for rtr */
"	move.w	64(%sp),-(%a1)\n"       /* ccr for rtr */
"	move.l	%a1,60(%sp)\n"
"	tst.l	mb_intflags\n"
"	jeq	1f\n"
"	move.w	mb_vsr,%d0\n"
"	and.w	#0x0700,%d0\n"
"	jne	1f\n"
"	movem.l	(%sp),%d0-%d7/%a0-%a6\n"
"	move.l	60(%sp),%sp\n"
"	.globl	mb_irqpoint\n"
"mb_irqpoint:\n"
"	.short	0x71fe\n"               /* SIGILL: pop ccr/pc, take the interrupt */
"1:	movem.l	(%sp),%d0-%d7/%a0-%a6\n"
"	move.l	60(%sp),%sp\n"
"	rtr\n"
"\n"
"	.globl	mb_execute68k\n"        /* void mb_execute68k(uint32 addr, regs *r) */
"	.type	mb_execute68k,@function\n"
"mb_execute68k:\n"
"	move.l	4(%sp),%d0\n"
"	move.l	8(%sp),%a0\n"
"	movem.l	%d2-%d7/%a2-%a6,-(%sp)\n"
"	move.l	%a0,-(%sp)\n"
"	pea	mb_exec68k_ret\n"
"	move.l	%d0,-(%sp)\n"
"	movem.l	(%a0),%d0-%d7/%a0-%a6\n"
"	rts\n"                          /* into the Mac routine; it rts's back */
"mb_exec68k_ret:\n"
"	move.l	%a6,-(%sp)\n"
"	move.l	4(%sp),%a6\n"
"	movem.l	%d0-%d7/%a0-%a5,(%a6)\n"
"	move.l	(%sp)+,56(%a6)\n"
"	addq.l	#4,%sp\n"
"	movem.l	(%sp)+,%d2-%d7/%a2-%a6\n"
"	rts\n"
"\n"
"	.globl	mb_execute68k_trap\n"   /* void mb_execute68k_trap(int trap, regs *r) */
"	.type	mb_execute68k_trap,@function\n"
"mb_execute68k_trap:\n"
"	move.l	4(%sp),%d0\n"
"	move.l	8(%sp),%a0\n"
"	movem.l	%d2-%d7/%a2-%a6,-(%sp)\n"
"	move.l	%a0,-(%sp)\n"
"	move.w	%d0,-(%sp)\n"           /* trap word */
"	subq.l	#8,%sp\n"               /* fake A-line exception frame */
"	movem.l	(%a0),%d0-%d7/%a0-%a6\n"
"	move.l	%a2,-(%sp)\n"
"	move.l	%d2,-(%sp)\n"
"	lea	mb_exectrap_ret,%a2\n"  /* dispatcher returns through a2 */
"	move.w	16(%sp),%d2\n"          /* trap word in d2 */
"	move.l	0x28.w,-(%sp)\n"        /* jmp ([$28.w],10): dispatcher entry +10 */
"	add.l	#10,(%sp)\n"
"	rts\n"
"mb_exectrap_ret:\n"
"	move.l	%a6,-(%sp)\n"
"	move.l	6(%sp),%a6\n"
"	movem.l	%d0-%d7/%a0-%a5,(%a6)\n"
"	move.l	(%sp)+,56(%a6)\n"
"	addq.l	#6,%sp\n"
"	movem.l	(%sp)+,%d2-%d7/%a2-%a6\n"
"	rts\n"
"	.popsection\n"
);

/* SIGILL on an EMUL_OP: push the register block on the Mac stack and return
 * from the signal into the trampoline (Unix/main_unix.cpp, 0x7100 case). */
static void emulop_enter(ucontext_t *uc, uint32_t pc)
{
    greg_t *g = GREGS(uc);
    uint32_t a7 = g[R_SP];
    uint32_t sp = a7;
    sp -= 4; wr32(sp, pc);
    sp -= 2; wr16(sp, g[R_PS] & 0xff);
    for (int i = 7; i >= 0; i--) { sp -= 4; wr32(sp, i == 7 ? a7 : (uint32_t)g[R_A0 + i]); }
    for (int i = 7; i >= 0; i--) { sp -= 4; wr32(sp, g[R_D0 + i]); }
    g[R_SP] = sp;
    g[R_PC] = (greg_t)(uintptr_t)mb_emulop_trampoline;
}

/* ----------------------------------------------------- signal handlers */

static void fatal(ucontext_t *uc, const char *why)
{
    dump_state(uc, why);
    _exit(3);
}

static void count_event(ucontext_t *uc)
{
    if (opt_maxevents && ++n_events >= (unsigned long)opt_maxevents) {
        dump_state(uc, "event limit (-n) reached");
        _exit(0);
    }
}

static void on_sigill(int sig, siginfo_t *si, void *ucv)
{
    ucontext_t *uc = ucv;
    greg_t *g = GREGS(uc);
    uint32_t pc = g[R_PC];
    uint16_t vecoff = *uc_formatvec(uc) & 0xfff;
    (void)sig; (void)si;

    if (!is_guest_pc(pc)) {
        if (pc == (uint32_t)(uintptr_t)mb_irqpoint) {
            /* Trampoline tail with an interrupt pending: finish the rtr by hand. */
            uint32_t sp = g[R_SP];
            g[R_PS] = (g[R_PS] & ~0xff) | (rd16(sp) & 0xff);
            g[R_PC] = rd32(sp + 2);
            g[R_SP] = sp + 6;
            deliver_pending(uc);
            return;
        }
        fatal(uc, "SIGILL in macbox host code");
    }

    uint16_t op = rd16(pc);
    count_event(uc);

    if (vecoff == 0) {
        /* No format/vector word in the context (not a real m68k kernel,
         * e.g. qemu-user): derive the vector from si_code and the opcode. */
        if (si->si_code == ILL_PRVOPC) vecoff = 0x20;
        else if ((op & 0xf000) == 0xa000) vecoff = 0x28;
        else if ((op & 0xf000) == 0xf000) vecoff = 0x2c;
        else if (si->si_code == ILL_ILLTRP) vecoff = 0x80 + 4 * (rd16(pc - 2) & 15);
        else vecoff = 0x10;
    }

    switch (vecoff) {
    case 0x28:                                          /* Line A: Mac trap */
        n_atrap++;
        ring_add('A', pc, op);
        if (opt_atrace)
            msg("A-trap %04x at %08x  d0=%08x a0=%08x\n", op, (unsigned)pc,
                (unsigned)g[R_D0], (unsigned)g[R_A0]);
        /* Frame: SR, PC of the A-line word itself, format 0 / vector 0x28
         * (as Unix/main_unix.cpp sigill_handler builds it). */
        take_exception(uc, 0x28, pc, 0, 0, -1);
        break;

    case 0x10:                                          /* illegal instruction */
        if (op == MB_OP_QEMU_SR && opt_qemu) {
            int orig = qemu_orig_op(pc);
            if (orig >= 0 && emulate_priv(uc, pc, orig)) {
                n_priv++;
                ring_add('Q', pc, orig);
                if (opt_trace)
                    msg("priv %04x %04x at %08x -> sr=%04x pc=%08x (-Q)\n", orig, rd16(pc + 2),
                        (unsigned)pc, full_sr(g), (unsigned)g[R_PC]);
                break;
            }
        }
        if ((op & 0xff00) == 0x7100) {
            n_emulop++;
            ring_add('E', pc, op);
            if (opt_trace)
                msg("EMUL_OP %04x at %08x\n", op, (unsigned)pc);
            emulop_enter(uc, pc);
            return;                                     /* IRQs: trampoline tail */
        }
        if (emulate_priv(uc, pc, op)) {                 /* (qemu-user reports some */
            n_priv++;                                   /*  priv. violations so)   */
            ring_add('P', pc, op);
            if (opt_trace)
                msg("priv %04x %04x at %08x -> sr=%04x pc=%08x\n", op, rd16(pc + 2),
                    (unsigned)pc, full_sr(g), (unsigned)g[R_PC]);
            break;
        }
        ring_add('I', pc, op);
        take_exception(uc, 0x10, pc, 0, 0, -1);         /* Mac's illegal handler */
        break;

    case 0x20:                                          /* privilege violation */
    case 0x2c:                                          /* line F */
        if (emulate_priv(uc, pc, op)) {
            n_priv++;
            ring_add(vecoff == 0x20 ? 'P' : 'F', pc, op);
            if (opt_trace)
                msg("priv %04x %04x at %08x -> sr=%04x pc=%08x\n", op, rd16(pc + 2),
                    (unsigned)pc, full_sr(g), (unsigned)g[R_PC]);
            break;
        }
        if (vecoff == 0x2c) {                           /* genuine F-line trap */
            n_fline++;
            ring_add('F', pc, op);
            take_exception(uc, 0x2c, pc, 0, 0, -1);
            break;
        }
        fatal(uc, "unhandled privileged instruction");
        break;

    default:
        if (vecoff >= 0x84 && vecoff <= 0xb8) {         /* TRAP #1..#14 */
            ring_add('T', pc, op);
            take_exception(uc, vecoff, pc, 0, 0, -1);   /* pc is already past it */
            break;
        }
        fatal(uc, "unexpected SIGILL vector");
    }
    deliver_pending(uc);
}

/* Integer and FP exceptions go to the Mac's vectors. */
static void on_sigfpe(int sig, siginfo_t *si, void *ucv)
{
    ucontext_t *uc = ucv;
    greg_t *g = GREGS(uc);
    uint16_t vecoff = *uc_formatvec(uc) & 0xfff;
    int fmt = *uc_formatvec(uc) >> 12;
    (void)sig;
    if (!is_guest_pc(g[R_PC]))
        fatal(uc, "SIGFPE in macbox host code");
    ring_add('X', g[R_PC], vecoff);
    if (fmt == 2)       /* DIVZ, CHK, TRAPV: next pc + instruction address */
        take_exception(uc, vecoff, g[R_PC], 2, (uint32_t)(uintptr_t)si->si_addr, -1);
    else
        take_exception(uc, vecoff, g[R_PC], 0, 0, -1);
    deliver_pending(uc);
}

static void on_sigtrap(int sig, siginfo_t *si, void *ucv)
{
    ucontext_t *uc = ucv;
    greg_t *g = GREGS(uc);
    uint16_t vecoff = *uc_formatvec(uc) & 0xfff;
    (void)sig; (void)si;
    if (vecoff == 0xbc && is_guest_pc(g[R_PC])) {      /* TRAP #15 */
        take_exception(uc, 0xbc, g[R_PC], 0, 0, -1);
        return;
    }
    fatal(uc, "SIGTRAP");
}

static const char *io_name(uint32_t a)
{
    /* Quadra 650/800 and IIci physical map, for diagnostics only. */
    if (a >= 0x50f00000 && a < 0x50f02000) return "VIA1";
    if (a >= 0x50f02000 && a < 0x50f04000) return "VIA2";
    if (a >= 0x50f0c000 && a < 0x50f0e000) return "SCC";
    if (a >= 0x50f0f000 && a < 0x50f12000) return "SCSI";
    if (a >= 0x50f14000 && a < 0x50f16000) return "ASC (sound)";
    if (a >= 0x50f1e000 && a < 0x50f20000) return "SWIM/IWM";
    if (a >= 0x50f26000 && a < 0x50f28000) return "RBV";
    if (a >= 0x50f00000 && a < 0x51000000) return "I/O space";
    if (a >= 0x5ffffff0 && a <= 0x5fffffff) return "model ID register";
    if (a >= 0xf9000000 && a < 0xff000000) return "NuBus slot space (video?)";
    if (a >= IO_BASE && a < IO_END) return "I/O region";
    if (a >= ROM_BASE && a < ROM_BASE + ROM_MAX) return "ROM";
    if (a >= HOST_BASE) return "macbox host memory";
    return "unmapped";
}

static void on_sigsegv(int sig, siginfo_t *si, void *ucv)
{
    ucontext_t *uc = ucv;
    greg_t *g = GREGS(uc);
    uint32_t a = (uint32_t)(uintptr_t)si->si_addr;
    int fmt = *uc_formatvec(uc) >> 12;
    char why[160];
    const char *rw = "?";
    if (fmt == 0xa || fmt == 0xb) {         /* 020/030 bus cycle fault: SSW bit 6 = read */
        uint16_t ssw = *(uint16_t *)(uc_extra(uc) + 2);
        rw = (ssw & 0x0040) ? "read" : "write";
    } else if (fmt == 7) {                  /* 040 access error: SSW bit 8 = read */
        uint16_t ssw = *(uint16_t *)(uc_extra(uc) + 4);
        rw = (ssw & 0x0100) ? "read" : "write";
    }
    snprintf(why, sizeof why, "%s: %s of %08x (%s), frame format %x",
             sig == SIGBUS ? "SIGBUS" : "SIGSEGV", rw, (unsigned)a, io_name(a), fmt);
    if (!is_guest_pc(g[R_PC]))
        fatal(uc, "fault in macbox host code (bad Mac pointer passed to host?)");
    /* M1: every hardware access is a missing ROM patch; stop and report.
     * Later: emulate the access, or send a bus error to the Mac (vector 8). */
    fatal(uc, why);
}

/* ------------------------------------------------------ 60 Hz interrupt */

static void on_tick(int sig, siginfo_t *si, void *ucv)
{
    static int sub;
    ucontext_t *uc = ucv;
    (void)sig; (void)si;
    n_ticks++;
    if (++sub >= 60) {          /* ~1 Hz: update Time (0x20c) like one_second() */
        sub = 0;
        wr32(0x20c, mac_datetime());
        intflag_set(INTFLAG_1HZ);
    }
    intflag_set(INTFLAG_60HZ);
    deliver_pending(uc);
}

/* -------------------------------------------------------------- XPRAM */

static uint8_t xpram[256];

static void xpram_init(void)
{
    int fd = open(xpram_path, O_RDONLY);
    if (fd >= 0) { if (read(fd, xpram, sizeof xpram) < 0) memset(xpram, 0, sizeof xpram); close(fd); }
    /* Defaults from BasiliskII/src/main.cpp InitAll() */
    if (xpram[0x0c] != 0x4e || xpram[0x0d] != 0x75 || xpram[0x0e] != 0x4d || xpram[0x0f] != 0x63) {
        memset(xpram, 0, sizeof xpram);
        xpram[0x0c] = 0x4e; xpram[0x0d] = 0x75; xpram[0x0e] = 0x4d; xpram[0x0f] = 0x63; /* NuMc */
        xpram[0x01] = 0x80;   /* don't wait for SCSI devices */
        xpram[0x10] = 0xa8; xpram[0x13] = 0x22; xpram[0x14] = 0xcc; xpram[0x15] = 0x0a;
        xpram[0x16] = 0xcc; xpram[0x17] = 0x0a; xpram[0x1d] = 0x02; xpram[0x1e] = 0x63;
        xpram[0x08] = 0x13; xpram[0x09] = 0x88; xpram[0x0b] = 0xcc;
        xpram[0x76] = 0x00; xpram[0x77] = 0x01;   /* OSDefault = MacOS */
    }
    xpram[0x56] = 0x42; xpram[0x57] = 0x32;      /* 'B2' video mode signature */
    xpram[0x58] = 0x80; xpram[0x59] = 0;          /* 1 bpp */
}

static void xpram_save(void)
{
    int fd = open(xpram_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) { if (write(fd, xpram, sizeof xpram) < 0) { /* ignore */ } close(fd); }
}

/* -------------------------------------------------------- Time Manager */
/* Port of BasiliskII/src/timer.cpp without PRECISE_TIMING: tasks are
 * checked from the 60 Hz interrupt. Mac time units: >0 ms, <0 -us. */

enum { qType = 4, tmAddr = 6, tmCount = 10, tmWakeUp = 14 };
#define MAX_TM 128
static struct { uint32_t task; int64_t wakeup; int used; } tmq[MAX_TM];

static int64_t now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}
static int64_t mac2us(int32_t t) { return t > 0 ? (int64_t)t * 1000 : -(int64_t)t; }
static int32_t us2mac(int64_t us)
{
    if (us < 0) return 0;
    return us > 0x7fffffff ? (int32_t)(us / 1000) : (int32_t)-us;
}
static int tm_find(uint32_t tm)
{
    for (int i = 0; i < MAX_TM; i++) if (tmq[i].used && tmq[i].task == tm) return i;
    return -1;
}

static int16_t ins_time(uint32_t tm, uint16_t trap)
{
    wr16(tm + qType, (rd16(tm + qType) & 0x1fff) | ((trap << 4) & 0x6000));
    if (tm_find(tm) >= 0) return 0;
    for (int i = 0; i < MAX_TM; i++)
        if (!tmq[i].used) { tmq[i].used = 1; tmq[i].task = tm; tmq[i].wakeup = 0; return 0; }
    msg("macbox: Time Manager queue full\n");
    return 0;
}

static int16_t rmv_time(uint32_t tm)
{
    int i = tm_find(tm);
    if (i < 0) return 0;
    if (rd16(tm + qType) & 0x8000) {
        wr16(tm + qType, rd16(tm + qType) & 0x7fff);
        wr32(tm + tmCount, us2mac(tmq[i].wakeup - now_us()));
    } else
        wr32(tm + tmCount, 0);
    tmq[i].used = 0;
    return 0;
}

static int16_t prime_time(uint32_t tm, int32_t t)
{
    int i = tm_find(tm);
    if (i < 0) { msg("macbox: PrimeTime(%08x): not installed\n", (unsigned)tm); return 0; }
    int64_t delay = mac2us(t);
    if ((rd16(tm + qType) & 0x4000) && rd32(tm + tmWakeUp)) {   /* extended, drift-free */
        /* tmCount is a long (RmvTime stores it with wr32). Basilisk's
         * timer.cpp:459 reads only its high word, which is wrong. */
        if (t == 0) delay = mac2us((int32_t)rd32(tm + tmCount));
        tmq[i].wakeup += delay;
    } else
        tmq[i].wakeup = now_us() + delay;
    if (rd16(tm + qType) & 0x4000)
        wr32(tm + tmWakeUp, 0x12345678);
    wr16(tm + qType, rd16(tm + qType) | 0x8000);
    return 0;
}

static void timer_interrupt(void)
{
    int64_t now = now_us();
    for (int i = 0; i < MAX_TM; i++) {
        if (!tmq[i].used) continue;
        uint32_t tm = tmq[i].task;
        if ((rd16(tm + qType) & 0x8000) && tmq[i].wakeup <= now) {
            wr16(tm + qType, rd16(tm + qType) & 0x7fff);
            uint32_t addr = rd32(tm + tmAddr);
            if (addr) {
                struct M68kRegisters r;
                memset(&r, 0, sizeof r);
                r.a[0] = addr;
                r.a[1] = tm;
                mb_execute68k(addr, &r);
            }
        }
    }
}

/* ------------------------------------------------------------------ ADB */
/* Minimal port of BasiliskII/src/adb.cpp ADBOp(): a mouse at 3, keyboard
 * at 2, no events yet (M3 feeds evdev in here). */

static uint8_t mouse_reg3[2] = { 0x63, 0x01 }, key_reg2[2] = { 0xff, 0xff },
               key_reg3[2] = { 0x62, 0x05 };

static void adb_op(uint8_t op, uint32_t data)
{
    if ((op & 0x0f) == 0) {             /* SendReset */
        mouse_reg3[0] = 0x63; mouse_reg3[1] = 0x01;
        key_reg2[0] = key_reg2[1] = 0xff;
        key_reg3[0] = 0x62; key_reg3[1] = 0x05;
        return;
    }
    uint8_t adr = op >> 4, cmd = (op >> 2) & 3, reg = op & 3;
    uint8_t *r3 = adr == (mouse_reg3[0] & 0x0f) ? mouse_reg3 :
                  adr == (key_reg3[0] & 0x0f) ? key_reg3 : NULL;
    if (!r3) { if (cmd == 3) wr8(data, 0); return; }
    if (cmd == 2 && reg == 3) {         /* Listen R3 */
        uint8_t d1 = rd8(data + 1), d2 = rd8(data + 2);
        if (d2 == 0xfe) r3[0] = (r3[0] & 0xf0) | (d1 & 0x0f);
        else if (d2 == 0x00) r3[0] = (r3[0] & 0xd0) | (d1 & 0x2f);
        else if (r3 == mouse_reg3 && (d2 == 1 || d2 == 2 || d2 == 4)) r3[1] = d2;
    } else if (cmd == 2 && reg == 2 && r3 == key_reg3) {
        key_reg2[0] = rd8(data + 1); key_reg2[1] = rd8(data + 2);
    } else if (cmd == 3) {              /* Talk */
        if (reg == 3) {
            wr8(data, 2); wr8(data + 1, (r3[0] & 0xf0) | (rand() & 0x0f)); wr8(data + 2, r3[1]);
        } else if (reg == 2 && r3 == key_reg3) {
            wr8(data, 2); wr8(data + 1, 0xff); wr8(data + 2, key_reg2[1] | 0xf8);
        } else
            wr8(data, 0);               /* no pending events */
    }
}

/* -------------------------------------------------- qemu-user test mode */
/* qemu-m68k (user mode) does not decode MOVE to/from SR at all: its
 * translator aborts instead of raising a privilege violation. With -Q those
 * opcodes in the ROM are swapped for MB_OP_QEMU_SR and the original word is
 * kept here, so the ROM can be smoke-tested without a real m68k kernel.
 * qemu-user also aborts (instead of SIGILL) on other privilege violations,
 * so ORI/ANDI/EORI #imm,SR, RTE and STOP are swapped too. Heuristic, since
 * code and data are not separated: only plausible immediates. Never use -Q
 * on real hardware. */
#define QEMU_MAX 4096
static struct { uint32_t addr; uint16_t op; } qemu_sr[QEMU_MAX];
static int n_qemu_sr;

static void qemu_scan_rom(void)
{
    for (uint32_t o = 0; o + 4 <= rom_size && n_qemu_sr < QEMU_MAX; o += 2) {
        uint16_t w = rd16(ROM_BASE + o), x = rd16(ROM_BASE + o + 2);
        int hit = (w == 0x46fc && (x & 0xf8ff) == 0x2000) || w == 0x46df ||
                  (w & 0xfff8) == 0x46c0 || w == 0x40e7 || (w & 0xfff8) == 0x40c0 ||
                  (w & 0xfff8) == 0x40d0 || w == 0x4e73 ||
                  ((w == 0x007c || w == 0x027c || w == 0x0a7c) &&
                   ((x & 0xff) == 0 || (x & 0xff) == 0xff)) ||
                  (w == 0x4e72 && (x & 0xf8ff) == 0x2000);
        if (!hit) continue;
        qemu_sr[n_qemu_sr].addr = ROM_BASE + o;
        qemu_sr[n_qemu_sr].op = w;
        n_qemu_sr++;
        wr16(ROM_BASE + o, MB_OP_QEMU_SR);
    }
    msg("macbox: -Q: replaced %d MOVE to/from SR words in the ROM\n", n_qemu_sr);
}

static int qemu_orig_op(uint32_t pc)
{
    int lo = 0, hi = n_qemu_sr - 1;     /* table is sorted by address */
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (qemu_sr[mid].addr == pc) return qemu_sr[mid].op;
        if (qemu_sr[mid].addr < pc) lo = mid + 1; else hi = mid - 1;
    }
    return -1;
}

/* ------------------------------------------------------------ ROM patches */

static uint32_t universal_info;

static uint32_t find_rom_data(uint32_t start, uint32_t end, const uint8_t *d, uint32_t n)
{
    for (uint32_t o = start; o < end && o + n <= rom_size; o++)
        if (!memcmp(host_ptr(ROM_BASE + o), d, n)) return o;
    return 0;
}

/* BasiliskII/src/rom_patches.cpp find_rom_trap(): walk the ROM's
 * compressed trap table to the routine's ROM offset. */
static uint32_t find_rom_trap(uint16_t trap)
{
    const uint8_t *bp = host_ptr(ROM_BASE + rd32(ROM_BASE + 0x22));
    uint16_t t = 0xa800;
    uint32_t ofs = 0;
    for (int pass = 0; pass < 2; pass++, t = 0xa000) {
        for (int i = 0; i < 0x400; i++) {
            int unimpl = 0;
            uint8_t b = *bp++;
            if (b == 0x80) unimpl = 1;
            else if (b == 0xff) { ofs = (bp[0] << 24) | (bp[1] << 16) | (bp[2] << 8) | bp[3]; bp += 4; }
            else if (b & 0x80) { int16_t add = (b & 0x7f) << 1; if (!add) return 0; ofs += add; }
            else { int16_t add = (int16_t)(((b << 8) | *bp++) << 1); if (!add) return 0; ofs += add; }
            if (t == trap) return unimpl ? 0 : ofs;
            t++;
        }
    }
    return 0;
}

static void rom_w(uint32_t ofs, uint16_t w) { wr16(ROM_BASE + ofs, w); }
static void rom_nops(uint32_t ofs, int n) { while (n--) { rom_w(ofs, M68K_NOP); ofs += 2; } }
static void rom_jmp(uint32_t ofs, uint32_t target)
{
    rom_w(ofs, M68K_JMP); rom_w(ofs + 2, target >> 16); rom_w(ofs + 4, target & 0xffff);
}

#define FIND(name, s, e, ...) \
    static const uint8_t name##_dat[] = { __VA_ARGS__ }; \
    uint32_t name = find_rom_data(s, e, name##_dat, sizeof name##_dat)
#define NEED(x) do { if (!(x)) { msg("macbox: ROM patch site '%s' (macbox.c:%d) not found\n", #x, __LINE__); return 0; } } while (0)

/* A port of patch_rom_32() (BasiliskII/src/rom_patches.cpp:1016-1661) for a
 * real-addressing native CPU, minus the slot ROM (video/ethernet), the
 * .Sony/.Disk/.AppleCD/serial drivers and the clipboard and resource-loader
 * hooks: those belong to milestone 2/3. Line numbers refer to that file. */
static int patch_rom(void)
{
    uint32_t base;

    /* UniversalInfo (1022-1026) */
    FIND(univ, 0x3400, 0x3c00, 0xdc, 0x00, 0x05, 0x05, 0x3f, 0xff, 0x01, 0x00);
    NEED(univ);
    universal_info = univ - 0x10;

    /* Disable all NuBus slots. Basilisk keeps slot 0 (0x03) for its own slot
     * ROM; we have none yet, so slot 0 is off too (1028-1032). */
    uint8_t *bp = host_ptr(ROM_BASE + universal_info + rd32(ROM_BASE + universal_info + 12));
    for (int i = 0; i < 16; i++) bp[i] = 0x08;

    host_ptr(ROM_BASE + universal_info)[18] = (uint8_t)opt_model;   /* productKind (1034-1036) */

    /* Hardware base addresses in the decoder table -> scratch memory,
     * except ASC (1038-1057, USE_SCRATCHMEM_SUBTERFUGE). */
    base = ROM_BASE + universal_info + rd32(ROM_BASE + universal_info);
    for (uint32_t p = ROM_BASE + 0x94a; rd16(p) != 0xffff; p += 4) {
        int16_t o = (int16_t)rd16(p);
        uint16_t lmg = rd16(p + 2);
        if (lmg != 0xcc0) wr32(base + o * 4, SCRATCH_MEM);
    }

    if (!fpu_type) host_ptr(ROM_BASE + universal_info)[22] = 4;     /* FPU optional (1063-1067) */

    /* Reset: EMUL_OP_RESET; jmp ROM+0xba (1069-1074) */
    rom_w(0x8c, M68K_EMUL_OP_RESET);
    rom_jmp(0x8e, ROM_BASE + 0xba);
    rom_nops(0xc2, 2);                          /* no GetHardwareInfo (1076-1079) */
    rom_nops(0xc6, 15);                         /* don't init VIAs (1081-1097) */
    rom_w(0x7c0, 0x7e00 + cpu_type);            /* fake CPU type test (1099-1102) */
    rom_w(0x7c2, M68K_RTS);

    FIND(clear_globs, 0xa00, 0xb00, 0x42, 0x9a, 0x36, 0x0a, 0x66, 0xfa);   /* (1104-1112) */
    if (clear_globs) rom_nops(clear_globs + 2, 2);

    /* InitMMU: no MMU, no RBV, don't touch the MMU (1114-1154) */
    if (rom_size <= 0x80000) { FIND(m1, 0x4000, 0x50000, 0x0c, 0x47, 0x00, 0x03, 0x62, 0x00, 0xfe); base = m1; }
    else { FIND(m1, 0x80000, 0x90000, 0x0c, 0x47, 0x00, 0x04, 0x62, 0x00, 0xfd); base = m1; }
    NEED(base);
    rom_nops(base, 4); rom_w(base + 10, 0x7000); rom_w(base + 12, M68K_NOP);
    {
        static const uint8_t d[] = { 0x08, 0x06, 0x00, 0x0d, 0x67 };
        base = rom_size <= 0x80000 ? find_rom_data(0x4000, 0x50000, d, sizeof d)
                                   : find_rom_data(0x80000, 0x90000, d, sizeof d);
        if (base) host_ptr(ROM_BASE + base)[4] = 0x60;
    }
    {
        static const uint8_t d[] = { 0x0c, 0x2e, 0x00, 0x01, 0xff, 0xe6, 0x66, 0x0c, 0x4c, 0xed, 0x03, 0x87, 0xff, 0xe8 };
        base = rom_size <= 0x80000 ? find_rom_data(0x4000, 0x50000, d, sizeof d)
                                   : find_rom_data(0x80000, 0x90000, d, sizeof d);
        NEED(base);
        rom_w(base + 6, M68K_NOP);
    }

    /* XPRAM reads (1156-1182) */
    FIND(rx1, 0x40000, 0x50000, 0x26, 0x4e, 0x41, 0xf9, 0x50, 0xf0, 0x00, 0x00, 0x08, 0x90, 0x00, 0x02);
    if (rx1) { rom_w(rx1, M68K_EMUL_OP_READ_XPRAM); rom_w(rx1 + 2, 0x4ed6); }
    FIND(rx2, 0x40000, 0x50000, 0x26, 0x4e, 0x08, 0x92, 0x00, 0x02, 0xea, 0x59, 0x02, 0x01, 0x00, 0x07, 0x00, 0x01, 0x00, 0xb8);
    if (rx2) { rom_w(rx2, M68K_EMUL_OP_READ_XPRAM); rom_w(rx2 + 2, 0x4ed6); }
    if (rom_size > 0x80000) {
        FIND(rx3, 0x80000, 0x90000, 0x48, 0xe7, 0xe0, 0x60, 0x02, 0x01, 0x00, 0x70, 0x0c, 0x01, 0x00, 0x20);
        if (rx3) { rom_w(rx3, M68K_EMUL_OP_READ_XPRAM2); rom_w(rx3 + 2, M68K_RTS); }
    }

    /* ClkNoMem (1184-1194) */
    base = find_rom_trap(0xa053);
    if (base && rd16(ROM_BASE + base) == 0x4ed5) {
        FIND(cnm, 0xb0000, 0xb8000, 0x40, 0xc2, 0x00, 0x7c, 0x07, 0x00, 0x48, 0x42);
        base = cnm;
    }
    NEED(base);
    rom_w(base, M68K_EMUL_OP_CLKNOMEM); rom_w(base + 2, 0x4ed5);

    rom_w(0x10e, M68K_EMUL_OP_PATCH_BOOT_GLOBS); rom_w(0x110, M68K_NOP);    /* (1196-1199) */

    FIND(scc, 0xa00, 0xa80, 0x08, 0x38, 0x00, 0x01, 0x0d, 0xd1, 0x67, 0x04); /* no SCC (1201-1206) */
    NEED(scc);
    rom_w(scc, M68K_RTS);

    if (rd16(ROM_BASE + 0x4234) == 0x50f1 && rd16(ROM_BASE + 0x4236) == 0xa101)
        rom_nops(0x4232, 5);                                                /* (1208-1216) */
    rom_w(0x9c0, M68K_RTS);                                                 /* no IWM (1218-1220) */
    rom_w(0x9a0, M68K_RTS);                                                 /* no SCSI (1222-1224) */
    FIND(asc, 0x4000, 0x5000, 0x26, 0x68, 0x00, 0x30, 0x12, 0x00, 0xeb, 0x01);
    if (asc) rom_w(asc, 0x4ed6);                                            /* no ASC (1226-1233) */
    rom_nops(0x190, 2);                                                     /* no ext cache (1235-1238) */
    rom_w(0x9f4c, M68K_RTS);                                                /* DisableIntSources (1240-1242) */

    /* SetupTimeK: fixed DBRA timing constants (1244-1259) */
    {
        static const uint16_t t[] = { 0x31fc, 10000, 0x0d00, 0x31fc, 10000, 0x0d02,
                                      0x31fc, 10000, 0x0b24, 0x31fc, 10000, 0x0cea, M68K_RTS };
        for (unsigned i = 0; i < sizeof t / 2; i++) rom_w(0x800 + 2 * i, t[i]);
    }

    /* System zone at RAM start (1261-1268, REAL_ADDRESSING) */
    rom_w(0x50a, (RAM_BASE + 0x2000) >> 16); rom_w(0x50c, (RAM_BASE + 0x2000) & 0xffff);
    rom_w(0x50e, (RAM_BASE + 0x3800) >> 16); rom_w(0x510, (RAM_BASE + 0x3800) & 0xffff);

    /* Fake handle at 0 -> scratch (1270-1282) */
    rom_w(0xccaa, 0x203c); rom_w(0xccac, SCRATCH_MEM >> 16); rom_w(0xccae, SCRATCH_MEM & 0xffff);

    if (rd16(ROM_BASE + 0xdba2) == 0x662c) rom_w(0xdba2, 0x602c);           /* (1291-1296) */

    rom_w(0xb0e2, 0x4cdf); rom_w(0xb0e4, 0x1f3f); rom_w(0xb0e6, M68K_RTS);  /* InitTimeMgr (1298-1302) */

    FIND(mid, 0x40000, 0x50000, 0x20, 0x7c, 0x5f, 0xff, 0xff, 0xfc, 0x72, 0x07, 0xc2, 0x90);
    if (mid) rom_nops(mid + 8, 4);                                          /* (1304-1314) */
    FIND(mid2, 0x4000, 0x5000, 0x45, 0xf9, 0x5f, 0xff, 0xff, 0xfc, 0x20, 0x12);
    if (mid2) { rom_w(mid2 + 6, 0x7000); rom_w(mid2 + 8, 0xb040); rom_w(mid2 + 10, 0x4ed6); }

    /* (1327-1329) InstallSlotROM(): not yet -- milestone 2. */

    FIND(nubus, 0x5000, 0x6000, 0x45, 0xfa, 0x00, 0x0a, 0x42, 0xa7, 0x10, 0x11);
    if (nubus) rom_nops(nubus + 6, 3);                                      /* (1331-1340) */

    static const uint8_t lea[] = { 0x41, 0xf9 };
    base = find_rom_data(0x226, 0x22a, lea, 2); NEED(base); rom_nops(base, 5);  /* EnableOneSecInts */
    base = find_rom_data(0x230, 0x234, lea, 2);                             /* Enable60HzInts */
    if (!base && rd16(ROM_BASE + 0x230) == 0x6100) base = 0x230;
    NEED(base); rom_nops(base, 5);

    /* CompBootStack / fix memory size (1369-1391) */
    {
        static const uint16_t t[] = { 0x2038, 0x010c, 0xd0b8, 0x02a6, 0xe288, 0x0880, 0x0000,
                                      0x0440, 0x0400, 0x2040, M68K_EMUL_OP_FIX_MEMSIZE, M68K_RTS };
        for (unsigned i = 0; i < sizeof t / 2; i++) rom_w(0x490 + 2 * i, t[i]);
    }
    FIND(fms2, 0x4c000, 0x4c080, 0x22, 0x30, 0x81, 0xe2, 0x0d, 0xdc, 0xff, 0xba, 0xd2, 0xb0,
         0x81, 0xe2, 0x0d, 0xdc, 0xff, 0xec, 0x21, 0xc1, 0x1e, 0xf8);
    if (fms2) rom_nops(fms2 + 16, 2);

    /* Install-drivers hook = milestone-1 checkpoint (1393-1404) */
    rom_w(0x1142, M68K_EMUL_OP_INSTALL_DRIVERS);
    rom_nops(0x1144, 4); rom_w(0x1144 + 12, M68K_NOP);

    /* InitADB: don't write to VIA (1406-1442) */
    if (rd16(ROM_BASE + 0xa8a8) == 0) {
        rom_nops(0xb2c6a, 3);
        rom_nops(0xb2d2e, 12); rom_nops(0xb2d2e + 28, 2);
    } else {
        rom_nops(0xa8a8, 3);
        rom_nops(0xa662, 5); rom_nops(0xa662 + 14, 2);
    }

    base = find_rom_data(0x2ee, 0x2f2, lea, 2); NEED(base); rom_nops(base, 5);  /* EnableSlotInts */

    /* GetDevBase: don't mangle frame buffer base (1454-1471) */
    rom_nops(0x5b78, 2); rom_w(0x5b7c, 0x2401); rom_w(0x5b7e, 0x605e);
    if (rom_size > 0x80000) {
        FIND(fb, 0x8c000, 0x8d000, 0x22, 0x78, 0x0d, 0xd8, 0xd3, 0xe9, 0x00, 0x08);
        if (fb) { rom_w(fb, 0x2401); rom_w(fb + 2, M68K_RTS); }
    }

    /* VIA2 (1473-1487) */
    FIND(via2, 0xa000, 0xa400, 0x20, 0x78, 0x0c, 0xec, 0x11, 0x7c, 0x00, 0x90);
    NEED(via2); rom_w(via2 + 4, M68K_RTS);
    FIND(via2b, 0x40000, 0x44000, 0x20, 0x78, 0x0c, 0xec, 0x11, 0x7c, 0x00, 0x90, 0x00, 0x13, 0x4e, 0x75);
    if (via2b) rom_w(via2b + 4, M68K_RTS);

    /* PTEST in BlockMove and SANE (1489-1515) */
    if (rom_size > 0x80000) {
        FIND(bm, 0x87000, 0x87800, 0x20, 0x5f, 0x22, 0x5f, 0x0c, 0x38, 0x00, 0x04, 0x01, 0x2f);
        if (bm) { rom_w(bm + 4, M68K_EMUL_OP_BLOCK_MOVE); rom_w(bm + 6, 0x7000); rom_w(bm + 8, M68K_RTS); }
        FIND(pt2, 0, rom_size, 0x0c, 0x38, 0x00, 0x04, 0x01, 0x2f, 0x6d, 0x54, 0x48, 0xe7, 0xf8, 0x60);
        if (pt2) {
            rom_w(pt2 + 8, M68K_NOP); rom_w(pt2 + 10, 0xf4f8); rom_w(pt2 + 12, M68K_NOP);
            rom_w(pt2 + 14, 0x7000); rom_w(pt2 + 16, M68K_RTS);
        }
    }

    FIND(md, 0x4f100, 0x4f180, 0x30, 0x3c, 0xa8, 0x9f, 0xa7, 0x46, 0x30, 0x3c, 0xa0, 0x5c, 0xa2, 0x47);
    if (md) rom_w(md + 10, M68K_NOP);                                       /* (1517-1524) */

    /* ADBOp() replacement (1569-1570, adbop_patch at 682-705) */
    {
        static const uint16_t t[] = {
            0x40e7, 0x007c, 0x0700, M68K_EMUL_OP_ADBOP, 0x48e7, 0x70f0, 0x2648, 0x4aab, 0x0004,
            0x6700, 0x0018, 0x2053, 0x226b, 0x0004, 0x246b, 0x0008, 0x2678, 0x0cf8, 0x4e91,
            0x7000, 0x6000, 0x0004, 0x7000, 0x4cdf, 0x0f0e, 0x46df, M68K_RTS };
        base = find_rom_trap(0xa07c); NEED(base);
        for (unsigned i = 0; i < sizeof t / 2; i++) rom_w(base + 2 * i, t[i]);
    }

    /* Time Manager (1572-1597) */
    base = find_rom_trap(0xa058); NEED(base);
    rom_w(base, M68K_EMUL_OP_INSTIME); rom_w(base + 2, M68K_RTS);
    base = find_rom_trap(0xa059); NEED(base);
    {
        static const uint16_t t[] = { 0x40e7, 0x007c, 0x0700, M68K_EMUL_OP_RMVTIME, 0x46df, M68K_RTS };
        for (unsigned i = 0; i < 6; i++) rom_w(base + 2 * i, t[i]);
    }
    base = find_rom_trap(0xa05a); NEED(base);
    {
        static const uint16_t t[] = { 0x40e7, 0x007c, 0x0700, M68K_EMUL_OP_PRIMETIME, 0x46df, M68K_RTS,
                                      M68K_EMUL_OP_MICROSECONDS, M68K_RTS,
                                      M68K_EMUL_OP_DEBUGUTIL, M68K_RTS };
        for (unsigned i = 0; i < sizeof t / 2; i++) rom_w(base + 2 * i, t[i]);
        /* Basilisk installs Microseconds/DebugUtil (base+12, base+16) later,
         * from InstallDrivers() with SetOSTrapAddress. */
    }

    /* SCSIDispatch() (1599-1603) */
    base = find_rom_trap(0xa815); NEED(base);
    rom_w(base, M68K_EMUL_OP_SCSI_DISPATCH); rom_w(base + 2, 0x2e49); rom_w(base + 4, 0x4ed0);

    base = find_rom_trap(0xa05b); NEED(base);                               /* PowerOff (1619-1621) */
    rom_w(base, M68K_EMUL_OP_SHUTDOWN);

    /* VIA interrupt handler: every level-1 interrupt is "60 Hz", whose
     * handler calls EMUL_OP_IRQ (1646-1659). */
    rom_w(0x9bc4, 0x7002); rom_nops(0x9bc6, 4);
    rom_nops(0xa296, 2); rom_w(0xa29a, M68K_EMUL_OP_IRQ); rom_w(0xa29c, 0x4a80); rom_w(0xa29e, 0x67f4);
    return 1;
}

/* ---------------------------------------------------------------- EmulOp */

static int has_mac_started(void) { return rd32(0xcfc) == 0x574c5343; }   /* 'WLSC' */

static void dump_lowmem(void)
{
    msg("  MemTop($108)=%08x BufPtr($10c)=%08x SysZone($2a6)=%08x ApplZone($2aa)=%08x\n",
        (unsigned)rd32(0x108), (unsigned)rd32(0x10c), (unsigned)rd32(0x2a6), (unsigned)rd32(0x2aa));
    msg("  ROMBase($2ae)=%08x Ticks($16a)=%u Time($20c)=%08x CPUFlag($12f)=%u\n",
        (unsigned)rd32(0x2ae), (unsigned)rd32(0x16a), (unsigned)rd32(0x20c), rd8(0x12f));
    msg("  vectors: Line-A($28)=%08x Line-F($2c)=%08x Lvl1($64)=%08x BusErr($08)=%08x\n",
        (unsigned)rd32(0x28), (unsigned)rd32(0x2c), (unsigned)rd32(0x64), (unsigned)rd32(0x08));
    msg("  trap tables: OS($400)=%08x Toolbox($e00)=%08x\n",
        (unsigned)rd32(0x400), (unsigned)rd32(0xe00));
}

static void print_stats(void)
{
    msg("macbox: A-traps %lu, priv ops %lu, EMUL_OPs %lu, F-line %lu, IRQs %lu (deferred %lu), ticks %lu\n",
        n_atrap, n_priv, n_emulop, n_fline, n_irq, n_irq_deferred, n_ticks);
}

void mb_emul_op(int opcode, struct M68kRegisters *r)
{
    switch (opcode) {
    case M68K_EMUL_BREAK:
        msg("macbox: EMUL_BREAK at pc=%08x\n", (unsigned)(r->pc - 2));
        print_stats();
        exit(0);

    case M68K_EMUL_OP_SHUTDOWN:
        msg("macbox: Mac shut down\n");
        print_stats();
        xpram_save();
        exit(0);

    case M68K_EMUL_OP_RESET: {            /* emul_op.cpp:87-119 */
        msg("macbox: ROM reset entry reached (EMUL_OP_RESET)\n");
        memset(&tmq, 0, sizeof tmq);
        memset(host_ptr(RAM_BASE + ram_size - 4096), 0, 4096);
        uint32_t bg = RAM_BASE + ram_size - 0x1c;     /* BootGlobs at top of RAM */
        wr32(bg + 0x00, RAM_BASE);
        wr32(bg + 0x04, ram_size);
        wr32(bg + 0x08, 0xffffffff);
        wr32(bg + 0x0c, 0);
        uint32_t ui = ROM_BASE + universal_info;
        r->d[0] = rd32(ui + 0x18);                    /* AddrMapFlags */
        r->d[1] = rd32(ui + 0x1c);                    /* UnivROMFlags */
        r->d[2] = rd32(ui + 0x10);                    /* HWCfgFlags/IDs */
        if (fpu_type) r->d[2] |= 0x10000000; else r->d[2] &= 0xefffffff;
        r->a[0] = ui + rd32(ui);                      /* AddrMap */
        r->a[1] = ui;
        r->a[6] = bg;
        r->a[7] = RAM_BASE + 0x10000;                 /* boot stack */
        break;
    }

    case M68K_EMUL_OP_CLKNOMEM: {         /* emul_op.cpp:121-187 */
        int is_read = (r->d[1] & 0x80) != 0;
        if ((r->d[1] & 0x78) == 0x38) {
            uint8_t reg = ((r->d[1] << 5) & 0xe0) | ((r->d[1] >> 10) & 0x1f);
            if (is_read) {
                r->d[2] = xpram[reg];
                int localtalk = !(xpram[0xe0] || xpram[0xe1]);
                if (reg == 0x8a) r->d[2] |= 0x05;     /* 32-bit mode always on */
                if (localtalk && reg >= 0xe0 && reg <= 0xe3) {
                    static const uint8_t lt[4] = { 0x00, 0xf1, 0x00, 0x0a };
                    r->d[2] = lt[reg - 0xe0];
                }
            } else {
                if (reg == 0x8a) r->d[2] |= 0x05;
                xpram[reg] = r->d[2];
            }
        } else {
            uint8_t reg = (r->d[1] >> 2) & 0x1f;
            if (reg >= 0x10 || (reg >= 0x08 && reg < 0x0c)) {
                if (is_read) r->d[2] = xpram[reg]; else xpram[reg] = r->d[2];
            } else if (reg < 0x08 && is_read) {
                uint32_t t = mac_datetime();
                r->d[2] = (t >> (8 * (reg & 3))) & 0xff;
            }
        }
        r->d[0] = 0;
        r->d[1] = r->d[2];
        break;
    }

    case M68K_EMUL_OP_READ_XPRAM:  r->d[1] = xpram[r->d[1] & 0xff]; break;
    case M68K_EMUL_OP_READ_XPRAM2: r->d[0] = xpram[r->d[0] & 0xff]; break;

    case M68K_EMUL_OP_PATCH_BOOT_GLOBS:   /* emul_op.cpp:199-205 */
        wr32(r->a[4] - 20, RAM_BASE + ram_size);      /* MemTop */
        wr8(r->a[4] - 26, 0);                         /* no MMU */
        wr8(r->a[4] - 25, rd8(r->a[4] - 25) | 1);
        r->a[6] = RAM_BASE + ram_size;
        break;

    case M68K_EMUL_OP_FIX_BOOTSTACK:
        r->a[1] = RAM_BASE + ram_size * 3 / 4;
        break;

    case M68K_EMUL_OP_FIX_MEMSIZE: {      /* emul_op.cpp:212-218 */
        uint32_t diff = rd32(0x1ef8) - rd32(0x1ef4);
        wr32(0x1ef8, ram_size);
        wr32(0x1ef4, ram_size - diff);
        break;
    }

    case M68K_EMUL_OP_INSTALL_DRIVERS:
        msg("\nmacbox: MILESTONE 1 -- ROM reached the driver-install hook (ROM+0x1142)\n");
        dump_lowmem();
        print_stats();
        if (!opt_continue) { xpram_save(); exit(0); }
        msg("macbox: continuing without drivers (-c)\n");
        break;

    case M68K_EMUL_OP_ADBOP:
        adb_op(r->d[0], rd32(r->a[0]));
        break;
    case M68K_EMUL_OP_INSTIME:    r->d[0] = (uint16_t)ins_time(r->a[0], r->d[1]); break;
    case M68K_EMUL_OP_RMVTIME:    r->d[0] = (uint16_t)rmv_time(r->a[0]); break;
    case M68K_EMUL_OP_PRIMETIME:  r->d[0] = (uint16_t)prime_time(r->a[0], r->d[0]); break;
    case M68K_EMUL_OP_MICROSECONDS: {
        uint64_t t = (uint64_t)now_us();
        r->a[0] = t >> 32;
        r->d[0] = (uint32_t)t;
        break;
    }

    case M68K_EMUL_OP_SCSI_DISPATCH: {    /* emul_op.cpp:389-450, no SCSI bus */
        /* Parameter bytes per selector; the result word sits just above them. */
        static const int8_t stack[16] = { 0, 0, 2, 6, 12, 4, 4, -1, 4, 4, 0, 2, 4, 2, 0, -1 };
        uint32_t ret = rd32(r->a[7]);
        uint16_t sel = rd16(r->a[7] + 4);
        r->a[7] += 6;
        if (sel > 14 || stack[sel] < 0) {
            msg("macbox: SCSIDispatch(%u): bad selector\n", sel);
            exit(3);
        }
        /* Reset/Get/Stat/MsgIn/MsgOut/MgrBusy -> 0; Select/Cmd/... -> scCommErr */
        uint16_t res = (sel == 0 || sel == 1 || sel == 10 || sel == 12 || sel == 13 || sel == 14) ? 0 : 2;
        wr16(r->a[7] + stack[sel], res);
        r->a[0] = ret;
        r->a[1] = r->a[7] + stack[sel];
        break;
    }

    case M68K_EMUL_OP_IRQ:                /* emul_op.cpp:452-520 */
        r->d[0] = 0;
        if (mb_intflags & INTFLAG_60HZ) {
            intflag_clear(INTFLAG_60HZ);
            wr32(0x16a, rd32(0x16a) + 1);             /* Ticks */
            if (has_mac_started()) {
                timer_interrupt();
                struct M68kRegisters r2;
                memset(&r2, 0, sizeof r2);
                mb_execute68k_trap(0xa072, &r2);      /* DoVBLTask(0) */
                r->d[0] = 1;
            }
        }
        /* Other sources have no drivers yet (M2/M3): just acknowledge. */
        intflag_clear(INTFLAG_1HZ | INTFLAG_SERIAL | INTFLAG_ETHER | INTFLAG_AUDIO |
                      INTFLAG_TIMER | INTFLAG_ADB | INTFLAG_NMI);
        break;

    case M68K_EMUL_OP_BLOCK_MOVE:
        flush_caches();
        break;

    case M68K_EMUL_OP_DEBUGUTIL:          /* macos_util.cpp DebugUtil() */
        r->d[0] = r->d[0] <= 3 ? (r->d[0] == 0 ? 3 : 0) : (uint32_t)-50;
        break;

    case M68K_EMUL_OP_IDLE_TIME:
        if (rd32(0x14c) == 0) usleep(10000);
        r->a[0] = rd32(0x2b6);
        break;

    default:
        msg("macbox: EMUL_OP %04x not implemented yet (pc=%08x)\n", opcode, (unsigned)(r->pc - 2));
        print_stats();
        exit(3);
    }
}

/* ------------------------------------------------------------- diagnostics */

static void dump_state(ucontext_t *uc, const char *why)
{
    greg_t *g = GREGS(uc);
    uint32_t pc = g[R_PC];
    msg("\nmacbox: %s\n", why);
    msg("  pc=%08x sr=%04x (virtual %04x) formatvec=%04lx\n", (unsigned)pc,
        full_sr(g), mb_vsr, *uc_formatvec(uc));
    if (is_guest_pc(pc) && (pc < RAM_BASE + ram_size || (pc >= ROM_BASE && pc < ROM_BASE + rom_size)))
        msg("  code: %04x %04x %04x %04x  (ROM offset %08x)\n", rd16(pc), rd16(pc + 2),
            rd16(pc + 4), rd16(pc + 6), (unsigned)(pc - ROM_BASE));
    for (int i = 0; i < 8; i++)
        msg("  d%d=%08x a%d=%08x\n", i, (unsigned)g[R_D0 + i], i, (unsigned)g[R_A0 + i]);
    msg("  recent events (oldest first):\n");
    for (unsigned i = ring_pos > RING ? ring_pos - RING : 0; i < ring_pos; i++)
        msg("    %c %08x %04x\n", ring[i % RING].kind, (unsigned)ring[i % RING].pc, ring[i % RING].op);
    dump_lowmem();
    print_stats();
}

/* ----------------------------------------------------------------- setup */

static void *map_at(uint32_t addr, uint32_t size, const char *what)
{
    void *p = mmap((void *)(uintptr_t)addr, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED || (uintptr_t)p != addr) {
        msg("macbox: cannot map %s at %08x (%u KB): %s%s\n", what, (unsigned)addr,
            (unsigned)(size >> 10), strerror(errno),
            addr == 0 ? " -- run as root with: echo 0 > /proc/sys/vm/mmap_min_addr" : "");
        exit(1);
    }
    return p;
}

static void detect_cpu(void)
{
    FILE *f = fopen("/proc/cpuinfo", "r");
    char line[128];
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        if (!strncmp(line, "CPU:", 4)) {
            if (strstr(line, "68040") || strstr(line, "68060")) cpu_type = 4;
            else if (strstr(line, "68030")) cpu_type = 3;
            else if (strstr(line, "68020")) cpu_type = 2;
        }
        if (!strncmp(line, "FPU:", 4))
            fpu_type = !strstr(line, "none") && !strstr(line, "emulat");
    }
    fclose(f);
}

static void install(int sig, void (*fn)(int, siginfo_t *, void *))
{
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = fn;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaddset(&sa.sa_mask, SIGALRM);    /* no virtual IRQs inside handlers */
    if (sigaction(sig, &sa, NULL) < 0) { perror("sigaction"); exit(1); }
}

static void usage(void)
{
    msg("usage: macbox -r ROMFILE [-m RAM_MB] [-M modelid] [-x xpramfile]\n"
        "              [-t] [-T] [-n maxevents] [-c] [-P]\n"
        "  -t  trace privileged instructions and EMUL_OPs\n"
        "  -T  trace every A-line trap\n"
        "  -n  stop and dump state after N trap/priv events\n"
        "  -c  continue past the milestone-1 checkpoint\n"
        "  -P  do not patch the ROM (shows the first hardware access)\n"
        "  -Q  qemu-user test mode (see qemu_scan_rom); never on hardware\n");
    exit(2);
}

int main(int argc, char **argv)
{
    int c;
    while ((c = getopt(argc, argv, "r:m:M:x:tTn:cPQ")) != -1) {
        switch (c) {
        case 'r': rom_path = optarg; break;
        case 'm': ram_size = (uint32_t)atoi(optarg) << 20; break;
        case 'M': opt_model = atoi(optarg); break;
        case 'x': xpram_path = optarg; break;
        case 't': opt_trace = 1; break;
        case 'T': opt_atrace = 1; break;
        case 'n': opt_maxevents = atol(optarg); break;
        case 'c': opt_continue = 1; break;
        case 'P': opt_nopatch = 1; break;
        case 'Q': opt_qemu = 1; break;
        default: usage();
        }
    }
    if (!rom_path) usage();
    if (ram_size < (1u << 20) || ram_size > 0x40000000u) { msg("macbox: RAM must be 1..1024 MB\n"); return 2; }

    detect_cpu();
    msg("macbox: host CPU 680%d0, FPU %s, RAM %u MB\n", cpu_type, fpu_type ? "yes" : "no",
        (unsigned)(ram_size >> 20));
    if (cpu_type < 3) msg("macbox: warning: 68020 hosts are below the minimum spec\n");

    /* Address space (docs/macbox-design.md section 1) */
    map_at(RAM_BASE, ram_size, "Mac RAM + low memory");
    map_at(ROM_BASE, ROM_MAX, "Mac ROM");
    map_at(SCRATCH_BASE, SCRATCH_SIZE, "hardware scratch area");

    int fd = open(rom_path, O_RDONLY);
    struct stat st;
    if (fd < 0 || fstat(fd, &st) < 0) { msg("macbox: %s: %s\n", rom_path, strerror(errno)); return 1; }
    rom_size = st.st_size;
    if (rom_size != 512 * 1024 && rom_size != 1024 * 1024) {
        msg("macbox: ROM must be a 512 KB or 1 MB 32-bit-clean Mac II-family ROM\n");
        return 1;
    }
    if (read(fd, host_ptr(ROM_BASE), rom_size) != (ssize_t)rom_size) { msg("macbox: short ROM read\n"); return 1; }
    close(fd);
    uint16_t ver = rd16(ROM_BASE + 8);
    msg("macbox: ROM checksum %08x, version %04x, %u KB\n", (unsigned)rd32(ROM_BASE),
        ver, (unsigned)(rom_size >> 10));
    if (ver != 0x067c) {    /* CheckROM(): real addressing needs ROM_VERSION_32 */
        msg("macbox: not a 32-bit-clean ROM (need version 067c, e.g. Quadra 650 F1ACAD13)\n");
        return 1;
    }

    {
        time_t t = time(NULL);
        struct tm lt;
        localtime_r(&t, &lt);
        tz_offset = lt.tm_gmtoff;
    }
    xpram_init();
    if (!opt_nopatch && !patch_rom()) {
        msg("macbox: this ROM does not match the Basilisk II patch set\n");
        return 1;
    }
    if (opt_qemu)
        qemu_scan_rom();
    flush_caches();

    /* Signals: everything runs on an alternate stack so the kernel never
     * writes a signal frame onto the Mac stack. */
    stack_t ss;
    ss.ss_size = 64 * 1024;
    ss.ss_sp = malloc(ss.ss_size);
    ss.ss_flags = 0;
    if (!ss.ss_sp || sigaltstack(&ss, NULL) < 0) { perror("sigaltstack"); return 1; }
    install(SIGILL, on_sigill);
    install(SIGSEGV, on_sigsegv);
    install(SIGBUS, on_sigsegv);
    install(SIGFPE, on_sigfpe);
    install(SIGTRAP, on_sigtrap);
    install(SIGALRM, on_tick);

    struct itimerval it = { { 0, 16625 }, { 0, 16625 } };   /* 60.15 Hz */
    setitimer(ITIMER_REAL, &it, NULL);

    /* Enter the ROM like Basilisk's Start680x0 (Unix/asm_support.s):
     * stack at RAM+0x8000, virtual supervisor mode with interrupts masked,
     * jump to ROM+0x2a (the reset entry). */
    mb_vsr = 0x2700;
    msg("macbox: jumping to ROM at %08x\n", (unsigned)(ROM_BASE + 0x2a));
    __asm__ volatile(
        "move.l %0,%%sp\n\t"
        "jmp (%1)\n"
        : : "a"(RAM_BASE + 0x8000), "a"(ROM_BASE + 0x2a) : "memory");
    __builtin_unreachable();
}
