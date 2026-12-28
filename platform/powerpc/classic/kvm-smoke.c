/*
 * PPC32 Book3S smoke test. Each guest reports through one write to unmapped MMIO.
 *
 * kvm-smoke runs the core cases and then the magic page cases. It prints
 * KVM PASS or KVM FAIL for the core cases and MAGIC PASS or MAGIC FAIL for
 * the magic page ones, and exits 1 if a core case failed, 2 if only a
 * magic page case failed, and 0 if all passed. kvm-smoke --core and
 * kvm-smoke --magic run one group. kvm-smoke time [N] is no test: it times
 * a trapped and a patched mfsprg in timebase ticks.
 */
#include <errno.h>
#include <fcntl.h>
#include <linux/kvm.h>
#include <signal.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <unistd.h>

#define CHECK(call) do { if ((call) < 0) { perror(#call); return 1; } } while (0)
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

/* An empty pending mask must not redirect execution to reset (0x100). */
static const uint32_t multiply[] = {
    0x38600006, /* li r3,6 */
    0x1c630007, /* mulli r3,r3,7 */
    0x3c800010, /* lis r4,0x10 */
    0x90640000, /* stw r3,0(r4) */
    0x48000000  /* b . */
};
/* The decrementer vector reports 0x900. */
static const uint32_t vector[] = {
    0x3c800010, /* lis r4,0x10 */
    0x38600900, /* li r3,0x900 */
    0x90640000, /* stw r3,0(r4) */
    0x48000000  /* b . */
};
/* The alignment vector reports the faulting address. */
static const uint32_t alignment[] = {
    0x7c7302a6, /* mfdar r3 */
    0x3c800010, /* lis r4,0x10 */
    0x90640000, /* stw r3,0(r4) */
    0x48000000  /* b . */
};
/* A supervisor with r1 = 0 and no magic page must still take interrupts. */
static const uint32_t timer[] = {
    0x3c600001, /* lis r3,1 */
    0x7c7603a6, /* mtdec r3 */
    0x7c8000a6, /* mfmsr r4 */
    0x60848000, /* ori r4,r4,MSR_EE */
    0x7c800124, /* mtmsr r4 */
    0x48000000  /* b . */
};
/* Mac OS 9 loads a positive and then a negative count to interrupt at once. */
static const uint32_t edge[] = {
    0x3c607fff, /* lis r3,0x7fff */
    0x7c7603a6, /* mtdec r3 */
    0x3860ffff, /* li r3,-1 */
    0x7c7603a6, /* mtdec r3 */
    0x7c8000a6, /* mfmsr r4 */
    0x60848000, /* ori r4,r4,MSR_EE */
    0x7c800124, /* mtmsr r4 */
    0x48000000  /* b . */
};
/* Mac OS 9 waits for THRM1 to report a finished comparison. */
static const uint32_t thermal[] = {
    0x3c603f80, /* lis r3,0x3f80: threshold 127 */
    0x60630001, /* ori r3,r3,THRM1_V */
    0x7c7cfba6, /* mtspr THRM1,r3 */
    0x7c9cfaa6, /* mfspr r4,THRM1 */
    0x74804000, /* andis. r0,r4,THRM1_TIV */
    0x4182fff8, /* beq -8 */
    0x3ca00010, /* lis r5,0x10 */
    0x90850000, /* stw r4,0(r5) */
    0x48000000  /* b . */
};

/* A G4 faults on this store. An emulated host completes it and reports 1. */
static const uint32_t unaligned[] = {
    0x38602000, /* li r3,0x2000 */
    0xbfc30001, /* stmw r30,1(r3) */
    0x3c800010, /* lis r4,0x10 */
    0x38600001, /* li r3,1 */
    0x90640000, /* stw r3,0(r4) */
    0x48000000  /* b . */
};

/*
 * The MMU guest runs from 0x1000 with r3 = iterations and r4 = test. IBAT0
 * maps the first 128 KB one to one for supervisor and user, so it can run
 * with IR on or off and in either state. Segments 1-4 map their first page
 * through the hash table at 0x10000, DBAT1 maps 0x50000000 and IBAT1 maps
 * 0x70000000, and each test reads values back through these translations.
 * The sc vector returns to r12 in supervisor real mode. The guest reports
 * 0x600d0000 | test, or 0x0bad0000 | check (0x700 for a check in user mode).
 */
#define EXPECT(reg, value, id) \
    "lis 8," #value "@h\n ori 8,8," #value "@l\n li 9," #id "\n" \
    " cmpw " #reg ",8\n bne .Lmg_fail\n"
#define LOAD(ea) "lis 6," #ea "\n lwz 7,0(6)\n"
/* Point reg at a label without a relocation. */
#define ADDR(reg, label) "bl 0f\n0: mflr " #reg "\n addi " #reg "," #reg "," #label "-0b\n"
/* Run the code at label user in user mode with IR and DR; its sc resumes at back. */
#define USER(user, back) \
    ADDR(12, back) ADDR(5, user) \
    " mtspr 26,5\n li 5,0x5030\n mtspr 27,5\n rfi\n"
/* Call the code IBAT1 maps at 0x70000100; it returns the block's number in r7. */
#define CALL_IBAT1 "lis 6,0x7000\n ori 6,6,0x100\n mtlr 6\n blrl\n"
extern const uint32_t mmu_guest[], mmu_guest_sc[], mmu_guest_end[];
__asm__(
    "	.pushsection .text\n	.balign 4\n	.globl mmu_guest, mmu_guest_sc, mmu_guest_end\n"
    "mmu_guest:\n"
    "	lis 5,1\n mtspr 25,5\n"                    /* SDR1: 64 KB at 0x10000 */
    "	li 5,0x101\n mtsr 1,5\n li 5,0x102\n mtsr 2,5\n"
    "	li 5,0x103\n mtsr 3,5\n li 5,0x104\n mtsr 4,5\n"
    "	li 5,0x105\n mtsr 5,5\n li 5,0x107\n mtsr 7,5\n" /* BAT-only */
    "	li 5,2\n mtspr 529,5\n li 5,3\n mtspr 528,5\n" /* IBAT0 0 -> 0 */
    "	lis 5,4\n ori 5,5,2\n mtspr 539,5\n"       /* DBAT1 0x50000000 */
    "	lis 5,0x5000\n ori 5,5,2\n mtspr 538,5\n"  /*   -> 0x40000 */
    "	lis 5,4\n ori 5,5,2\n mtspr 531,5\n"       /* IBAT1 0x70000000 */
    "	lis 5,0x7000\n ori 5,5,2\n mtspr 530,5\n"  /*   -> 0x40000 */
    "	li 20,0x1020\n li 21,0x1030\n li 22,0x1000\n" /* IR, IR|DR, none */
    "	li 10,0x104\n"
    "	mtmsr 20\n mtctr 3\n"
    ".Lmg_loop:\n"
    "	cmpwi 4,1\n beq .Lmg_mode\n cmpwi 4,2\n beq .Lmg_seg\n"
    "	cmpwi 4,3\n beq .Lmg_bat\n cmpwi 4,4\n beq .Lmg_user\n"
    "	cmpwi 4,5\n beq .Lmg_pool\n b .Lmg_alias\n"
    /* Mac OS 9 switches mode for every exception and rfi. */
    ".Lmg_mode:\n"
    "	mtmsr 21\n"
    LOAD(0x1000) EXPECT(7, 0x5e900001, 1)
    LOAD(0x2000) EXPECT(7, 0x5e900002, 2)
    LOAD(0x3000) EXPECT(7, 0x5e900003, 3)
    LOAD(0x4000) EXPECT(7, 0x5e900004, 4)
    "	mtmsr 22\n"
    LOAD(4) EXPECT(7, 0xba700000, 5)
    /* r25 and r26 must come back from emulated mfspr and mfmsr. */
    "	mfctr 23\n mtspr 272,23\n mfspr 25,272\n li 9,6\n cmpw 25,23\n bne .Lmg_fail\n"
    "	mfmsr 26\n" EXPECT(26, 0x1000, 7)
    "	mtmsr 20\n"
    LOAD(4) EXPECT(7, 0xba700000, 8)
    "	b .Lmg_next\n"
    /* A segment register written in one mode must reach the others. */
    ".Lmg_seg:\n"
    "	li 5,0x201\n mtsr 1,5\n mtmsr 21\n"
    LOAD(0x1000) EXPECT(7, 0xa17e0001, 11)
    LOAD(0x2000) EXPECT(7, 0x5e900002, 12)
    "	li 5,0x101\n mtsr 1,5\n"
    LOAD(0x1000) EXPECT(7, 0x5e900001, 13)
    "	mtmsr 20\n b .Lmg_next\n"
    /*
     * BAT rewrites as the nanokernel does them on an address space switch,
     * with translation on and with it off.
     */
    ".Lmg_bat:\n"
    "	mtmsr 21\n"
    LOAD(0x5000) EXPECT(7, 0xba700000, 21)
    LOAD(0x1000) EXPECT(7, 0x5e900001, 22)
    LOAD(0x2000) EXPECT(7, 0x5e900002, 23)
    LOAD(0x3000) EXPECT(7, 0x5e900003, 24)
    LOAD(0x4000) EXPECT(7, 0x5e900004, 25)
    "	li 5,0\n mtspr 538,5\n lis 5,6\n ori 5,5,2\n mtspr 539,5\n"
    "	lis 5,0x5000\n ori 5,5,2\n mtspr 538,5\n"  /* DBAT1 -> 0x60000 */
    LOAD(0x5000) EXPECT(7, 0xba710000, 26)
    "	lis 5,4\n ori 5,5,2\n mtspr 541,5\n"       /* DBAT2 covers */
    "	lis 5,0x2000\n ori 5,5,2\n mtspr 540,5\n"  /*   segment 2 */
    LOAD(0x2000) EXPECT(7, 0xba700000, 27)
    "	li 5,0\n mtspr 540,5\n"
    LOAD(0x2000) EXPECT(7, 0x5e900002, 28)
    "	mtmsr 22\n"                                /* real mode */
    "	li 5,0\n mtspr 538,5\n lis 5,4\n ori 5,5,2\n mtspr 539,5\n"
    "	lis 5,0x5000\n ori 5,5,2\n mtspr 538,5\n"  /* DBAT1 -> 0x40000 */
    "	mtspr 538,5\n"                             /* unchanged */
    "	mtmsr 21\n"
    LOAD(0x5000) EXPECT(7, 0xba700000, 29)
    LOAD(0x1000) EXPECT(7, 0x5e900001, 30)
    CALL_IBAT1 EXPECT(7, 1, 31)
    "	li 5,0\n mtspr 530,5\n lis 5,6\n ori 5,5,2\n mtspr 531,5\n"
    "	lis 5,0x7000\n ori 5,5,2\n mtspr 530,5\n"  /* IBAT1 -> 0x60000 */
    CALL_IBAT1 EXPECT(7, 2, 32)
    "	mtmsr 22\n"
    "	li 5,0\n mtspr 530,5\n lis 5,4\n ori 5,5,2\n mtspr 531,5\n"
    "	lis 5,0x7000\n ori 5,5,2\n mtspr 530,5\n"  /* IBAT1 -> 0x40000 */
    "	mtmsr 21\n"
    CALL_IBAT1 EXPECT(7, 1, 33)
    "	mtmsr 22\n"                                /* same value again */
    "	li 5,0\n mtspr 538,5\n lis 5,4\n ori 5,5,2\n mtspr 539,5\n"
    "	lis 5,0x5000\n ori 5,5,2\n mtspr 538,5\n"
    "	mtmsr 21\n"
    LOAD(0x5000) EXPECT(7, 0xba700000, 34)
    "	mtmsr 20\n b .Lmg_next\n"
    /*
     * User mode sees the segment register the supervisor last wrote. SR4
     * alternates between VSID 0x104 and 0x204 on each iteration.
     */
    ".Lmg_user:\n"
    "	xori 10,10,0x300\n mtsr 4,10\n"
    "	lis 11,0x5e90\n ori 11,11,4\n cmpwi 10,0x104\n beq 1f\n ori 11,11,0x204\n1:\n"
    USER(.Lmu_user, .Lmu_back)
    ".Lmu_user:\n"
    LOAD(0x1000) EXPECT(7, 0x5e900001, 41)
    LOAD(0x4000) " li 9,42\n cmpw 7,11\n bne .Lmg_fail\n"
    "	li 0,0\n sc\n"
    ".Lmu_back:\n"
    "	mtmsr 21\n"
    LOAD(0x4000) " li 9,43\n cmpw 7,11\n bne .Lmg_fail\n"
    LOAD(0x1000) EXPECT(7, 0x5e900001, 44)
    "	mtmsr 20\n b .Lmg_next\n"
    /*
     * Wrap the 2048-entry host VSID pool while user mode is not running,
     * with a load through each new segment so that host VSIDs given out
     * again have shadow pages at offset 0, and a switch to IR-only mode
     * and back after each. User mode must not reuse the host VSID it had
     * for segment 1 before. The loop count is POOL_VSIDS.
     */
    ".Lmg_pool:\n"
    USER(.Lmp_user1, .Lmp_back1)
    ".Lmp_user1:\n"
    LOAD(0x1000) EXPECT(7, 0x5e900001, 51)
    "	li 0,0\n sc\n"
    ".Lmp_back1:\n"
    "	mtmsr 21\n lis 10,1\n li 11,2600\n"
    "2:	mtsr 2,10\n"
    LOAD(0x2000) EXPECT(7, 0xc0de0002, 52)
    "	mtmsr 20\n mtmsr 21\n"                     /* switch modes */
    "	addi 10,10,1\n addi 11,11,-1\n cmpwi 11,0\n bne 2b\n"
    "	li 5,0x102\n mtsr 2,5\n"
    LOAD(0x1000) EXPECT(7, 0x5e900001, 54)
    USER(.Lmp_user2, .Lmp_back2)
    ".Lmp_user2:\n"
    LOAD(0x1000) EXPECT(7, 0x5e900001, 53)
    "	li 0,0\n sc\n"
    ".Lmp_back2:\n"
    "	mtmsr 20\n b .Lmg_next\n"
    /*
     * Segments 1 and 3 share VSID 0x101. VSIDs 0x300 and 0x503 hash to the
     * same sid map slots as 0x101 and push it out, so a fault in segment 1
     * gives it a new host VSID. A fault in segment 3 then finds that one
     * and must not leave segment 3 on the old host VSID.
     */
    ".Lmg_alias:\n"
    "	mtmsr 21\n"
    LOAD(0x1000) EXPECT(7, 0x5e900001, 61)
    "	li 5,0x101\n mtsr 3,5\n"
    "	li 5,0x300\n mtsr 2,5\n li 5,0x503\n mtsr 2,5\n"
    "	lis 6,0x1000\n lwz 7,0x1000(6)\n" EXPECT(7, 0x5e910001, 62)
    "	lis 6,0x3000\n lwz 7,0x2000(6)\n" EXPECT(7, 0x5e920001, 63)
    "	li 5,0x102\n mtsr 2,5\n li 5,0x103\n mtsr 3,5\n"
    "	mtmsr 20\n"
    ".Lmg_next:\n"
    "	bdnz .Lmg_loop\n"
    "	mtmsr 20\n lis 5,0x10\n oris 7,4,0x600d\n stw 7,0(5)\n b .\n"
    ".Lmg_fail:\n"
    "	mtmsr 20\n lis 5,0x10\n oris 9,9,0x0bad\n stw 9,0(5)\n b .\n"
    "mmu_guest_sc:\n"
    "	mtlr 12\n blr\n"
    "mmu_guest_end:\n"
    "	.popsection\n"
);

#define MMU_RAM 0x80000
#define POOL_VSIDS 2600 /* more than the host's 2048 VSIDs */
static const char *const stat_names[] = {
    "sum_exits", "emulated_inst_exits", "pf_storage", "sp_storage",
    "pf_instruc", "sp_instruc"
};
#define STATS COUNT(stat_names)

/* Enter a guest page in the 64 KB hash table at 0x10000. */
static void map_page(uint32_t *ram, uint32_t vsid, uint32_t ea, uint32_t pa)
{
    uint32_t hash = (vsid ^ ((ea >> 12) & 0xffff)) & 0x3ff;
    uint32_t *pteg = ram + (0x10000 + (hash << 6)) / 4;
    for (int i = 0; i < 16; i += 2) {
        if (pteg[i] & 0x80000000) continue;
        pteg[i + 1] = pa | 2; /* PP: read/write */
        pteg[i] = 0x80000000 | vsid << 7 | ((ea >> 22) & 0x3f);
        return;
    }
}

/* Read the named counters from the vcpu's binary statistics. */
static int read_stats(int fd, uint64_t *value)
{
    struct kvm_stats_header h;
    if (pread(fd, &h, sizeof h, 0) != sizeof h) return -1;
    size_t size = sizeof(struct kvm_stats_desc) + h.name_size;
    char *descs = malloc(size * h.num_desc);
    if (!descs || pread(fd, descs, size * h.num_desc, h.desc_offset) !=
                  (ssize_t)(size * h.num_desc)) {
        free(descs);
        return -1;
    }
    size_t found = 0;
    for (uint32_t i = 0; i < h.num_desc; i++) {
        struct kvm_stats_desc *d = (void *)(descs + i * size);
        for (size_t n = 0; n < STATS; n++)
            if (!strcmp(d->name, stat_names[n]) &&
                pread(fd, &value[n], sizeof value[n], h.data_offset + d->offset) ==
                    sizeof value[n])
                found++;
    }
    free(descs);
    if (found != STATS) {
        printf("  missing KVM statistics: found %zu of %zu\n", found, (size_t)STATS);
        return -1;
    }
    return 0;
}

/*
 * The KVM PR magic page that the host sets (kvm-pr-magic-page.patch). The
 * toolchain's headers do not have these ids.
 */
#define KVM_REG_PPC_MAGIC_PAGE (KVM_REG_PPC | KVM_REG_SIZE_U64 | 0xf00)
#define KVM_REG_PPC_MAGIC_PATCH(n) (KVM_REG_PPC | KVM_REG_SIZE_U64 | (0xf01 + (n)))
#define MAGIC_ENABLE 0x1
#define MAGIC_ACTIVE 0x2
#define MAGIC_PATCH 0x4
#define MAGIC_ACTIVATES 0x1
#define MAGIC_PAGE 0xffffc000u
#define MAGIC_ON (MAGIC_PAGE | MAGIC_ENABLE | MAGIC_ACTIVE)

static int set_reg(int cpu, uint64_t id, uint64_t value)
{
    struct kvm_one_reg reg = { .id = id, .addr = (uintptr_t)&value };
    return ioctl(cpu, KVM_SET_ONE_REG, &reg);
}

static int get_reg(int cpu, uint64_t id, uint64_t *value)
{
    struct kvm_one_reg reg = { .id = id, .addr = (uintptr_t)value };
    return ioctl(cpu, KVM_GET_ONE_REG, &reg);
}

/* The magic page the next guest() or mmu_run() sets, or 0 for none. */
static uint64_t magic_setting;

static int set_magic(int cpu)
{
    if (!magic_setting) return 0;
    if (set_reg(cpu, KVM_REG_PPC_MAGIC_PAGE, magic_setting) < 0) {
        perror("  KVM_REG_PPC_MAGIC_PAGE");
        return -1;
    }
    return 0;
}

/*
 * KVM_RUN with a 120 s alarm. Nested under TCG on a busy host one run of a
 * loop can take longer, so the run goes on while the guest's loop counter
 * (CTR) moves, up to 480 s in all. A guest that hangs stops the counter.
 */
static int run_watched(int cpu)
{
    struct kvm_regs regs;
    if (ioctl(cpu, KVM_GET_REGS, &regs) < 0) return -1;
    uint64_t ctr = regs.ctr;
    for (int restarts = 0;; restarts++) {
        alarm(120);
        int rc = ioctl(cpu, KVM_RUN, 0);
        alarm(0);
        if (rc == 0 || errno != EINTR || restarts == 3) return rc;
        if (ioctl(cpu, KVM_GET_REGS, &regs) < 0 || regs.ctr == ctr) {
            errno = EINTR;
            return -1;
        }
        printf("  still running after %d s, ctr %#llx\n", 120 * (restarts + 1),
               (unsigned long long)regs.ctr);
        ctr = regs.ctr;
    }
}

static int mmu_run(int test, uint32_t iterations, uint64_t *stats)
{
    int kvm, vm, cpu, size, statfd, rc;
    CHECK(kvm = open("/dev/kvm", O_RDWR));
    CHECK(vm = ioctl(kvm, KVM_CREATE_VM, 0));
    uint32_t *ram = mmap(NULL, MMU_RAM, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (ram == MAP_FAILED) return 1;
    for (uint32_t v = 0x300; v <= 0x900; v += 0x100) {
        uint32_t *p = ram + v / 4;
        p[0] = 0x3c800010; /* lis r4,0x10 */
        p[1] = 0x38600000 | v; /* li r3,vector */
        p[2] = 0x90640000; /* stw r3,0(r4) */
        p[3] = 0x48000000; /* b . */
    }
    memcpy(ram + 0x1000 / 4, mmu_guest, (mmu_guest_end - mmu_guest) * 4);
    ram[0xc00 / 4] = 0x48000002 | (0x1000 + 4 * (uint32_t)(mmu_guest_sc - mmu_guest));
    for (uint32_t k = 1; k <= 4; k++) {
        ram[(0x30000 + k * 0x1000) / 4] = 0x5e900000 | k;
        map_page(ram, 0x100 + k, k << 28, 0x30000 + k * 0x1000);
    }
    ram[0x35000 / 4] = 0xa17e0001;
    map_page(ram, 0x201, 0x10000000, 0x35000);
    ram[0x36000 / 4] = 0x5e900204;
    map_page(ram, 0x204, 0x40000000, 0x36000);
    ram[0x37000 / 4] = 0xc0de0002;
    for (uint32_t v = 0x10000; v < 0x10000 + POOL_VSIDS; v++)
        map_page(ram, v, 0x20000000, 0x37000);
    ram[0x38000 / 4] = 0x5e910001;
    map_page(ram, 0x101, 0x10001000, 0x38000);
    ram[0x39000 / 4] = 0x5e920001;
    map_page(ram, 0x101, 0x10002000, 0x39000);
    /* DBAT1 and IBAT1 blocks: a word to load, and li r7,n; blr at 0x100. */
    ram[0x40000 / 4] = 0xba700000;
    ram[0x40100 / 4] = 0x38e00001;
    ram[0x40104 / 4] = 0x4e800020;
    ram[0x60000 / 4] = 0xba710000;
    ram[0x60100 / 4] = 0x38e00002;
    ram[0x60104 / 4] = 0x4e800020;
    __builtin___clear_cache((char *)ram, (char *)ram + MMU_RAM);
    struct kvm_userspace_memory_region slot = {
        .memory_size = MMU_RAM, .userspace_addr = (uintptr_t)ram
    };
    CHECK(ioctl(vm, KVM_SET_USER_MEMORY_REGION, &slot));
    CHECK(cpu = ioctl(vm, KVM_CREATE_VCPU, 0));
    CHECK(set_magic(cpu));
    CHECK(size = ioctl(kvm, KVM_GET_VCPU_MMAP_SIZE, 0));
    CHECK(statfd = ioctl(cpu, KVM_GET_STATS_FD, NULL));
    struct kvm_run *run = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, cpu, 0);
    if (run == MAP_FAILED) return 1;
    struct kvm_regs regs;
    CHECK(ioctl(cpu, KVM_GET_REGS, &regs));
    regs.pc = 0x1000;
    regs.msr = 0x1000; /* MSR_ME */
    regs.gpr[1] = 0x8000;
    regs.gpr[3] = iterations;
    regs.gpr[4] = test;
    CHECK(ioctl(cpu, KVM_SET_REGS, &regs));
    rc = run_watched(cpu);
    uint32_t got = 0;
    if (rc == 0 && run->exit_reason == KVM_EXIT_MMIO && run->mmio.is_write)
        got = (uint32_t)run->mmio.data[0] << 24 | run->mmio.data[1] << 16 |
              run->mmio.data[2] << 8 | run->mmio.data[3];
    rc = got == (0x600d0000u | test) ? 0 : 1;
    if (rc) {
        ioctl(cpu, KVM_GET_REGS, &regs);
        /* The fail path ors 0x0bad0000 into r9; a hang leaves the check in r9. */
        unsigned check = got >> 16 == 0x0bad ? got & 0xffff : (unsigned)regs.gpr[9] & 0xffff;
        printf("  guest reported %#x at pc %#llx: check %u, r7 %#llx, expected r8 %#llx\n",
               (unsigned)got, (unsigned long long)regs.pc, check,
               (unsigned long long)regs.gpr[7],
               (unsigned long long)regs.gpr[8]);
    }
    if (read_stats(statfd, stats)) rc = 1;
    munmap(run, size);
    munmap(ram, MMU_RAM);
    close(statfd);
    close(cpu);
    close(vm);
    close(kvm);
    return rc;
}

/* Run a test twice and print the exits that one more iteration costs. */
static int mmu_test(const char *name, int test)
{
    enum { FEW = 16, MORE = 16 + 512 };
    uint64_t few[STATS] = { 0 }, more[STATS] = { 0 };
    int rc = mmu_run(test, FEW, few) || mmu_run(test, MORE, more);
    printf("%s: %s\n", name, rc ? "FAILED" : "ok");
    if (rc) return rc;
    printf("  per iteration:");
    for (size_t n = 0; n < STATS; n++)
        printf(" %s %.2f", stat_names[n], (double)(more[n] - few[n]) / (MORE - FEW));
    putchar('\n');
    return rc;
}

/* Run a test once and print the exits it took in all. */
static int mmu_once(const char *name, int test)
{
    uint64_t stats[STATS] = { 0 };
    int rc = mmu_run(test, 1, stats);
    printf("%s: %s\n", name, rc ? "FAILED" : "ok");
    if (rc) return rc;
    printf("  in all:");
    for (size_t n = 0; n < STATS; n++)
        printf(" %s %llu", stat_names[n], (unsigned long long)stats[n]);
    putchar('\n');
    return rc;
}

static void expired(int sig)
{
    (void)sig;
}

static int guest(const char *name, const uint32_t *code, size_t words,
                 uint32_t r1, uint32_t expect, uint32_t also)
{
    int kvm, vm, cpu, size, rc;
    CHECK(kvm = open("/dev/kvm", O_RDWR));
    if (ioctl(kvm, KVM_GET_API_VERSION, 0) != KVM_API_VERSION)
        return 1;
    CHECK(vm = ioctl(kvm, KVM_CREATE_VM, 0));
    uint32_t *ram = mmap(NULL, 65536, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (ram == MAP_FAILED) return 1;
    memcpy(ram + 0x600 / 4, alignment, sizeof alignment);
    memcpy(ram + 0x900 / 4, vector, sizeof vector);
    memcpy(ram + 0x1000 / 4, code, words * 4);
    __builtin___clear_cache((char *)ram, (char *)ram + 65536);
    struct kvm_userspace_memory_region slot = {
        .memory_size = 65536, .userspace_addr = (uintptr_t)ram
    };
    CHECK(ioctl(vm, KVM_SET_USER_MEMORY_REGION, &slot));
    CHECK(cpu = ioctl(vm, KVM_CREATE_VCPU, 0));
    CHECK(set_magic(cpu));
    CHECK(size = ioctl(kvm, KVM_GET_VCPU_MMAP_SIZE, 0));
    struct kvm_run *run = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, cpu, 0);
    if (run == MAP_FAILED) return 1;
    struct kvm_regs regs;
    CHECK(ioctl(cpu, KVM_GET_REGS, &regs));
    regs.pc = 0x1000;
    regs.msr = 0x1000; /* MSR_ME */
    regs.gpr[1] = r1;
    CHECK(ioctl(cpu, KVM_SET_REGS, &regs));
    /* A missing interrupt leaves the guest spinning. */
    alarm(3);
    rc = ioctl(cpu, KVM_RUN, 0);
    alarm(0);
    uint32_t got = 0;
    int ok = rc == 0 && run->exit_reason == KVM_EXIT_MMIO && run->mmio.is_write &&
             run->mmio.phys_addr == 0x100000 && run->mmio.len == 4;
    if (ok) {
        got = (uint32_t)run->mmio.data[0] << 24 | run->mmio.data[1] << 16 |
              run->mmio.data[2] << 8 | run->mmio.data[3];
        ok = got == expect || got == also;
    }
    printf("%s: %s (exit %u, value %#x)\n", name, ok ? "ok" : "FAILED",
           rc ? 0 : run->exit_reason, (unsigned)got);
    munmap(run, size);
    munmap(ram, 65536);
    close(cpu);
    close(vm);
    close(kvm);
    return !ok;
}

/*
 * The magic page guest runs from 0x1000 with r3 = iterations and r4 = test,
 * in a 512 KB VM with the page at MAGIC_PAGE (0xffffc000, where lwz rD,d(0)
 * reaches it with d = 0xc000 + the field's offset). IBAT0 maps the code
 * and DBAT0 all of RAM one to one, and SR15 holds VSID 0x10f. Nothing is
 * mapped at the page's address but in tests 19 and 20, so a load from it
 * that the page does not catch exits to user space, which returns MMIO_WORD. A store to 0x100004
 * stops the guest so that the host can act, and the guest reports
 * 0x600d0000 | test, or 0x0bad0000 | check at 0x100000.
 */
#define MP(off) "-0x4000+" #off
#define MEXPECT(reg, value, id) \
    "lis 15," #value "@h\n ori 15,15," #value "@l\n li 9," #id "\n" \
    " cmpw " #reg ",15\n bne .Lx_fail\n"
/* A field read through the page equals the trapped mfspr and the value set. */
#define CMPF(spr, off, reg, id) \
    "mfspr 14," #spr "\n lwz 15," MP(off) "(0)\n li 9," #id "\n" \
    " cmpw 14,15\n bne .Lx_fail\n cmpw 15," #reg "\n bne .Lx_fail\n"
/* A new value stored through the page is what the trapped mfspr returns. */
#define STF(spr, off, reg, id) \
    "addi " #reg "," #reg ",0x10\n stw " #reg "," MP(off) "(0)\n" \
    " mfspr 14," #spr "\n li 9," #id "\n cmpw 14," #reg "\n bne .Lx_fail\n"
#define MMIO_WORD 0x4d4d494fu /* "MMIO" */
extern const uint32_t magic_guest[], magic_guest_sc[], magic_guest_end[];
extern const uint32_t patch_body[], patch_body_end[], user_site[], fp_site[], fp_site_end[];
extern const uint32_t bnd_a[], bnd_start[], bnd_d[], bnd_e[], bnd_p[], bnd_end[], poff_site[];
extern const uint32_t time_site[];
__asm__(
    "	.pushsection .text\n	.balign 4\n	.globl magic_guest, magic_guest_sc, magic_guest_end\n"
    "	.globl patch_body, patch_body_end, user_site, fp_site, fp_site_end\n"
    "	.globl bnd_a, bnd_start, bnd_d, bnd_e, bnd_p, bnd_end, poff_site, time_site\n"
    "magic_guest:\n"
    "	li 5,2\n mtspr 529,5\n li 5,3\n mtspr 528,5\n"   /* IBAT0 128 KB */
    "	li 5,2\n mtspr 537,5\n li 5,0xf\n mtspr 536,5\n" /* DBAT0 512 KB */
    "	lis 5,1\n mtspr 25,5\n"                          /* SDR1: 64 KB at 0x10000 */
    "	li 5,0x10f\n mtsr 15,5\n"
    "	li 22,0x1000\n li 21,0x1030\n li 20,0x1020\n li 23,0x1010\n" /* none, IR|DR, IR, DR */
    "	li 26,0\n mr 25,4\n mtctr 3\n"
    "	cmpwi 4,1\n beq .Lx_match\n cmpwi 4,12\n beq .Lx_match\n"
    "	cmpwi 4,13\n beq .Lx_bat\n cmpwi 4,7\n beq .Lx_off\n"
    "	cmpwi 4,8\n beq .Lx_hc\n cmpwi 4,14\n beq .Lx_hc\n"
    "	cmpwi 4,3\n beq .Lx_patch\n cmpwi 4,4\n beq .Lx_user\n"
    "	cmpwi 4,5\n beq .Lx_bounds\n cmpwi 4,15\n beq .Lx_noact\n"
    "	cmpwi 4,6\n beq .Lx_armed\n cmpwi 4,10\n beq .Lx_changed\n"
    "	cmpwi 4,16\n beq .Lx_fp\n cmpwi 4,17\n beq .Lx_poff\n"
    "	cmpwi 4,19\n beq .Lx_stale\n cmpwi 4,20\n beq .Lx_stale\n"
    "	cmpwi 4,21\n beq .Lx_time\n"
    "	li 9,0\n b .Lx_fail\n"
    /*
     * Values set through trapped mtspr read back through the page in real
     * and translated mode, values stored through the page read back with
     * trapped mfspr, then a loop of page loads and stores alone.
     */
    ".Lx_match:\n"
    "	lis 5,0x1111\n ori 5,5,1\n mtspr 272,5\n lis 6,0x2222\n ori 6,6,2\n mtspr 273,6\n"
    "	lis 7,0x3333\n ori 7,7,3\n mtspr 274,7\n lis 8,0x4444\n ori 8,8,4\n mtspr 275,8\n"
    "	lis 10,0x5555\n ori 10,10,5\n mtspr 26,10\n lis 11,0x6666\n ori 11,11,6\n mtspr 27,11\n"
    "	lis 12,0x7777\n ori 12,12,7\n mtspr 19,12\n lis 13,0x0888\n ori 13,13,8\n mtspr 18,13\n"
    "	li 26,0x100\n bl .Lx_cmp\n"
    "	mtmsr 21\n li 26,0x200\n bl .Lx_cmp\n li 26,0x300\n bl .Lx_store\n mtmsr 22\n"
    "	li 26,0x400\n bl .Lx_cmp\n li 26,0x500\n bl .Lx_store\n li 26,0x600\n bl .Lx_cmp\n"
    ".Lxm_loop:\n"
    "	lwz 14," MP(0x24) "(0)\n stw 14," MP(0x24) "(0)\n lwz 14," MP(0x2c) "(0)\n stw 14," MP(0x2c) "(0)\n"
    "	lwz 14," MP(0x34) "(0)\n stw 14," MP(0x34) "(0)\n lwz 14," MP(0x3c) "(0)\n stw 14," MP(0x3c) "(0)\n"
    "	lwz 14," MP(0x44) "(0)\n stw 14," MP(0x44) "(0)\n lwz 14," MP(0x4c) "(0)\n stw 14," MP(0x4c) "(0)\n"
    "	lwz 14," MP(0x54) "(0)\n stw 14," MP(0x54) "(0)\n lwz 14," MP(0x60) "(0)\n stw 14," MP(0x60) "(0)\n"
    "	lwz 14," MP(0x5c) "(0)\n"
    "	bdnz .Lxm_loop\n"
    "	li 26,0x700\n bl .Lx_cmp\n b .Lx_pass\n"
    ".Lx_cmp:\n"
    CMPF(272, 0x24, 5, 1) CMPF(273, 0x2c, 6, 2) CMPF(274, 0x34, 7, 3) CMPF(275, 0x3c, 8, 4)
    CMPF(26, 0x44, 10, 5) CMPF(27, 0x4c, 11, 6) CMPF(19, 0x54, 12, 7) CMPF(18, 0x60, 13, 8)
    "	mfmsr 14\n lwz 15," MP(0x5c) "(0)\n li 9,9\n cmpw 14,15\n bne .Lx_fail\n"
    "	blr\n"
    ".Lx_store:\n"
    STF(272, 0x24, 5, 11) STF(273, 0x2c, 6, 12) STF(274, 0x34, 7, 13) STF(275, 0x3c, 8, 14)
    STF(26, 0x44, 10, 15) STF(27, 0x4c, 11, 16) STF(19, 0x54, 12, 17) STF(18, 0x60, 13, 18)
    "	blr\n"
    /*
     * DBAT1 maps 0xfffe0000-0xffffffff, which holds the page, to RAM. The
     * page wins over the BAT, also after the BAT is rewritten as the
     * nanokernel does on an address space switch.
     */
    ".Lx_bat:\n"
    "	lis 5,0x1111\n ori 5,5,13\n mtspr 272,5\n"
    "	lis 6,4\n ori 6,6,2\n mtspr 539,6\n lis 6,0xfffe\n ori 6,6,2\n mtspr 538,6\n"
    "	mtmsr 21\n"
    "	lis 6,0xfffe\n lwz 14,0(6)\n" MEXPECT(14, 0xba7e0000, 41)
    "	lwz 14," MP(0x24) "(0)\n li 9,42\n cmpw 14,5\n bne .Lx_fail\n"
    "	li 6,0\n mtspr 538,6\n lis 6,6\n ori 6,6,2\n mtspr 539,6\n"
    "	lis 6,0xfffe\n ori 6,6,2\n mtspr 538,6\n"         /* DBAT1 -> 0x60000 */
    "	lis 6,0xfffe\n lwz 14,0(6)\n" MEXPECT(14, 0xba7e0001, 43)
    "	lwz 14," MP(0x24) "(0)\n li 9,44\n cmpw 14,5\n bne .Lx_fail\n"
    "	mtmsr 22\n lwz 14," MP(0x24) "(0)\n li 9,45\n cmpw 14,5\n bne .Lx_fail\n"
    "	b .Lx_pass\n"
    /* The host turns the page off at the sync. */
    ".Lx_off:\n"
    "	lis 5,0x1111\n ori 5,5,7\n mtspr 272,5\n"
    "	lwz 14," MP(0x24) "(0)\n li 9,71\n cmpw 14,5\n bne .Lx_fail\n"
    "	li 7,7\n bl .Lx_sync\n"
    "	lwz 14," MP(0x24) "(0)\n" MEXPECT(14, 0x4d4d494f, 72)
    "	b .Lx_pass\n"
    /*
     * KVM_HC_PPC_MAP_MAGIC_PAGE (KVM vendor 42, call 4) for 0x30000, with and
     * without a host page. Test 14 shows that the call itself works.
     */
    ".Lx_hc:\n"
    "	lis 5,0x1111\n ori 5,5,8\n mtspr 272,5\n"
    "	lis 0,0x4b56\n ori 0,0,0x4d21\n lis 11,0x2a\n ori 11,11,4\n lis 3,3\n lis 4,3\n sc\n"
    "	cmpwi 25,14\n beq .Lxh_open\n"
    MEXPECT(3, 12, 81)                                   /* EV_UNIMPLEMENTED */
    "	lwz 14," MP(0x24) "(0)\n li 9,82\n cmpw 14,5\n bne .Lx_fail\n"
    "	lis 6,3\n lwz 14,0x24(6)\n" MEXPECT(14, 0x5e5e3024, 83)
    "	b .Lx_pass\n"
    ".Lxh_open:\n"
    MEXPECT(3, 0, 84)                                    /* EV_SUCCESS */
    "	lis 6,3\n lwz 14,0x24(6)\n li 9,85\n cmpw 14,5\n bne .Lx_fail\n"
    "	lwz 14," MP(0x24) "(0)\n" MEXPECT(14, 0x4d4d494f, 86)
    "	b .Lx_pass\n"
    /*
     * Patch on trap: every row of the table, with r0 and r31 among the
     * registers, in a loop that checks each value and a running sum.
     */
    ".Lx_patch:\n"
    "	lis 24,0x1234\n ori 24,24,0x5670\n li 28,0\n li 29,0\n"
    ".Lxp_loop:\n"
    "	addi 24,24,1\n mr 0,24\n addi 31,24,0x100\n addi 5,24,0x200\n addi 6,24,0x300\n"
    "	addi 7,24,0x400\n addi 8,24,0x500\n addi 10,24,0x600\n addi 11,24,0x700\n"
    "patch_body:\n"
    "	mtspr 272,0\n mtspr 273,31\n mtspr 274,5\n mtspr 275,6\n"
    "	mtspr 26,7\n mtspr 27,8\n mtspr 19,10\n mtspr 18,11\n"
    "	mfspr 12,272\n mfspr 13,273\n mfspr 14,274\n mfspr 15,275\n"
    "	mfspr 16,26\n mfspr 17,27\n mfspr 18,19\n mfspr 0,18\n mfmsr 19\n"
    "patch_body_end:\n"
    "	li 9,31\n cmpw 12,24\n bne .Lx_fail\n li 9,32\n cmpw 13,31\n bne .Lx_fail\n"
    "	li 9,33\n cmpw 14,5\n bne .Lx_fail\n li 9,34\n cmpw 15,6\n bne .Lx_fail\n"
    "	li 9,35\n cmpw 16,7\n bne .Lx_fail\n li 9,36\n cmpw 17,8\n bne .Lx_fail\n"
    "	li 9,37\n cmpw 18,10\n bne .Lx_fail\n li 9,38\n cmpw 0,11\n bne .Lx_fail\n"
    "	li 9,39\n cmpw 19,22\n bne .Lx_fail\n"
    "	add 28,28,12\n add 28,28,13\n add 28,28,14\n add 28,28,15\n add 28,28,16\n"
    "	add 28,28,17\n add 28,28,18\n add 28,28,0\n add 28,28,19\n"
    "	add 29,29,24\n add 29,29,31\n add 29,29,5\n add 29,29,6\n add 29,29,7\n"
    "	add 29,29,8\n add 29,29,10\n add 29,29,11\n add 29,29,22\n"
    "	li 9,40\n cmpw 28,29\n bne .Lx_fail\n"
    "	bdnz .Lxp_loop\n b .Lx_pass\n"
    /*
     * User mode: a load of the page's address through the guest PTE gets
     * RAM, and a table word in an allowed range takes the program check.
     */
    ".Lx_user:\n"
    USER(.Lxu_load, .Lxu_back)
    ".Lxu_load:\n"
    "	lwz 7," MP(0x24) "(0)\n li 0,0\n sc\n"
    ".Lxu_back:\n"
    "	mtmsr 22\n" MEXPECT(7, 0x5e5e0024, 51)
    USER(user_site, .Lxu_fail)
    "user_site:\n"
    "	mfspr 3,272\n li 0,0\n sc\n"
    ".Lxu_fail:\n"
    "	li 9,52\n b .Lx_fail\n"
    /*
     * Sites just outside the range, and inside it with IR = 1 and in split
     * real mode (IR = 0, DR = 1), keep trapping.
     */
    ".Lx_bounds:\n"
    "	bl bnd_a\n bl bnd_end\n"
    "	mtmsr 20\n bl bnd_d\n mtmsr 22\n"
    "	mtmsr 23\n bl bnd_e\n mtmsr 22\n"
    "	bdnz .Lx_bounds\n b .Lx_pass\n"
    /* A trap in a range without ACTIVATES leaves an armed page off. */
    ".Lx_noact:\n"
    "	lis 5,0x1111\n ori 5,5,15\n mtspr 272,5\n"
    "	bl bnd_a\n"
    "	lwz 14," MP(0x24) "(0)\n" MEXPECT(14, 0x4d4d494f, 151)
    "	b .Lx_pass\n"
    /*
     * An armed page is not there until a table word traps in an activating
     * range. mfpvr there traps too, but does not activate it.
     */
    ".Lx_armed:\n"
    "	lis 5,0x1111\n ori 5,5,6\n mtspr 272,5\n"
    "	lwz 14," MP(0x24) "(0)\n" MEXPECT(14, 0x4d4d494f, 61)
    "	bl bnd_p\n"
    "	lwz 14," MP(0x24) "(0)\n" MEXPECT(14, 0x4d4d494f, 62)
    "	bl bnd_start\n"
    "	lwz 14," MP(0x24) "(0)\n li 9,63\n cmpw 14,5\n bne .Lx_fail\n"
    "	b .Lx_pass\n"
    /*
     * With the page at 0x7000, code run from it is not the word in RAM
     * behind it. The word that trapped is mfsprg r3,0 and the RAM word is
     * mfsprg r4,0, so the RAM word must stay.
     */
    ".Lx_changed:\n"
    "	lis 5,0x1111\n ori 5,5,10\n mtspr 272,5\n"
    "	lis 6,0x7c70\n ori 6,6,0x42a6\n stw 6,0x7800(0)\n"
    "	lis 6,0x4e80\n ori 6,6,0x20\n stw 6,0x7804(0)\n"
    "	li 6,0x7800\n dcbst 0,6\n sync\n icbi 0,6\n isync\n"
    ".Lxc_loop:\n"
    "	li 3,0\n li 6,0x7800\n mtlr 6\n blrl\n"
    "	li 9,101\n cmpw 3,5\n bne .Lx_fail\n"
    "	bdnz .Lxc_loop\n b .Lx_pass\n"
    /*
     * The patched mfmsr matches the trapped one with the FPU in use. KVM PR
     * loads the FPU at the mtmsr and at every KVM_RUN while MSR_FP is set,
     * so no fadd here takes the FP unavailable exit: only a reschedule of
     * the vCPU thread inside KVM_RUN gives the FPU up in between.
     */
    ".Lx_fp:\n"
    "	ori 6,22,0x2000\n mtmsr 6\n fmr 1,1\n"
    ".Lxf_loop:\n"
    "	mfmsr 14\n"
    "fp_site:\n"
    "	mfmsr 15\n"
    "fp_site_end:\n"
    "	li 9,161\n cmpw 14,15\n bne .Lx_fail\n"
    "	li 6,0x3000\n li 9,162\n cmpw 15,6\n bne .Lx_fail\n"
    "	fadd 1,1,1\n bdnz .Lxf_loop\n b .Lx_pass\n"
    /* A patched load reaches no page once the host turns it off. */
    ".Lx_poff:\n"
    "	lis 5,0x1111\n ori 5,5,17\n mtspr 272,5\n"
    "	bl poff_site\n li 9,171\n cmpw 3,5\n bne .Lx_fail\n"
    "	bl poff_site\n li 9,172\n cmpw 3,5\n bne .Lx_fail\n"
    "	li 7,7\n bl .Lx_sync\n"
    "	bl poff_site\n" MEXPECT(3, 0x4d4d494f, 173)
    "	b .Lx_pass\n"
    /*
     * Tests 19 and 20 put RAM at the page's address, as the ROM is on the
     * Mac. A real-mode load from it before the page is live gets RAM, then
     * the page goes live by a trap in an activating range (19) or by SET at
     * the sync (20), and the next load must get the page, not a stale
     * mapping of the RAM.
     */
    ".Lx_stale:\n"
    "	lis 5,0x1111\n ori 5,5,19\n mtspr 272,5\n"
    "	lwz 14," MP(0x24) "(0)\n" MEXPECT(14, 0x5e5e4024, 191)
    "	cmpwi 25,20\n beq .Lxs_set\n"
    "	bl bnd_start\n b .Lxs_live\n"
    ".Lxs_set:\n"
    "	li 7,20\n bl .Lx_sync\n"
    ".Lxs_live:\n"
    "	lwz 14," MP(0x24) "(0)\n li 9,192\n cmpw 14,5\n bne .Lx_fail\n"
    "	b .Lx_pass\n"
    /* kvm-smoke time: a loop of one mfsprg, ticks in r13:r14. */
    ".Lx_time:\n"
    "	lis 5,0x1111\n ori 5,5,21\n mtspr 272,5\n"
    ".Lxt_tb0:\n"
    "	mftbu 16\n mftb 17\n mftbu 18\n cmpw 16,18\n bne .Lxt_tb0\n"
    ".Lxt_loop:\n"
    "time_site:\n"
    "	mfspr 3,272\n bdnz .Lxt_loop\n"
    ".Lxt_tb1:\n"
    "	mftbu 19\n mftb 20\n mftbu 18\n cmpw 19,18\n bne .Lxt_tb1\n"
    "	subfc 14,17,20\n subfe 13,16,19\n li 9,211\n cmpw 3,5\n bne .Lx_fail\n"
    "	b .Lx_pass\n"
    "bnd_a:\n"
    "	mfspr 3,272\n"
    "bnd_start:\n"
    "	mfspr 3,273\n blr\n"
    "bnd_d:\n"
    "	mfspr 3,274\n blr\n"
    "bnd_e:\n"
    "	mfspr 3,275\n blr\n"
    "bnd_p:\n"
    "	mfspr 3,287\n blr\n"
    "bnd_end:\n"
    "	mfspr 3,26\n blr\n"
    "poff_site:\n"
    "	mfspr 3,272\n blr\n"
    ".Lx_sync:\n"
    "	lis 15,0x10\n stw 7,4(15)\n blr\n"
    ".Lx_pass:\n"
    "	mtmsr 22\n lis 15,0x10\n oris 7,25,0x600d\n stw 7,0(15)\n b .\n"
    ".Lx_fail:\n"
    "	mtmsr 22\n or 9,9,26\n lis 15,0x10\n oris 9,9,0x0bad\n stw 9,0(15)\n b .\n"
    "magic_guest_sc:\n"
    "	mtlr 12\n blr\n"
    "magic_guest_end:\n"
    "	.popsection\n"
);

#define MAGIC_RAM 0x80000
static const char *const magic_stat_names[] = {
    "sum_exits", "emulated_inst_exits", "pf_storage", "mmio_exits", "magic_patches"
};
#define MSTATS COUNT(magic_stat_names)
#define NO_STAT UINT64_MAX

struct mvm {
    int kvm, vm, cpu, statfd, size;
    uint32_t *ram;
    struct kvm_run *run;
    unsigned mmio_reads; /* loads of the page's address that reached user space */
    uint32_t result;     /* what the guest reported */
};

static uint32_t at(const uint32_t *label)
{
    return 0x1000 + 4 * (uint32_t)(label - magic_guest);
}

static uint32_t be32(const uint8_t *p)
{
    return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

/* Read one counter, or NO_STAT if this kernel does not have it. */
static uint64_t read_stat(int fd, const char *name)
{
    struct kvm_stats_header h;
    uint64_t value = NO_STAT;
    if (pread(fd, &h, sizeof h, 0) != sizeof h) return NO_STAT;
    size_t size = sizeof(struct kvm_stats_desc) + h.name_size;
    char *descs = malloc(size * h.num_desc);
    if (descs && pread(fd, descs, size * h.num_desc, h.desc_offset) ==
                     (ssize_t)(size * h.num_desc))
        for (uint32_t i = 0; i < h.num_desc; i++) {
            struct kvm_stats_desc *d = (void *)(descs + i * size);
            if (!strcmp(d->name, name) &&
                pread(fd, &value, sizeof value, h.data_offset + d->offset) != sizeof value)
                value = NO_STAT;
        }
    free(descs);
    return value;
}

static void mvm_close(struct mvm *m)
{
    if (m->run) munmap(m->run, m->size);
    if (m->ram) munmap(m->ram, MAGIC_RAM);
    if (m->statfd >= 0) close(m->statfd);
    if (m->cpu >= 0) close(m->cpu);
    if (m->vm >= 0) close(m->vm);
    if (m->kvm >= 0) close(m->kvm);
}

static int mvm_open(struct mvm *m, int test, uint32_t iterations)
{
    memset(m, 0, sizeof *m);
    m->kvm = m->vm = m->cpu = m->statfd = -1;
    CHECK(m->kvm = open("/dev/kvm", O_RDWR));
    CHECK(m->vm = ioctl(m->kvm, KVM_CREATE_VM, 0));
    uint32_t *ram = mmap(NULL, MAGIC_RAM, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (ram == MAP_FAILED) return 1;
    m->ram = ram;
    for (uint32_t v = 0x300; v <= 0x900; v += 0x100) {
        uint32_t *p = ram + v / 4;
        p[0] = 0x3c800010; /* lis r4,0x10 */
        p[1] = 0x38600000 | v; /* li r3,vector */
        p[2] = 0x90640000; /* stw r3,0(r4) */
        p[3] = 0x48000000; /* b . */
    }
    /* The code ends below 0x7000, where test 10 puts the page. */
    if ((magic_guest_end - magic_guest) * 4 > 0x6000) return 1;
    memcpy(ram + 0x1000 / 4, magic_guest, (magic_guest_end - magic_guest) * 4);
    ram[0xc00 / 4] = 0x48000002 | at(magic_guest_sc);
    /* Pages that hold their own address, where a load must not land. */
    for (uint32_t i = 0; i < 0x400; i++) {
        ram[0x3c000 / 4 + i] = 0x5e5e0000 | i * 4; /* the PTE's page */
        ram[0x5c000 / 4 + i] = 0x5e5e1000 | i * 4; /* the BAT's, then */
        ram[0x7c000 / 4 + i] = 0x5e5e2000 | i * 4; /*   the new BAT's */
        ram[0x30000 / 4 + i] = 0x5e5e3000 | i * 4; /* the hypercall's */
    }
    ram[0x40000 / 4] = 0xba7e0000;
    ram[0x60000 / 4] = 0xba7e0001;
    __builtin___clear_cache((char *)ram, (char *)ram + MAGIC_RAM);
    struct kvm_userspace_memory_region slot = {
        .memory_size = MAGIC_RAM, .userspace_addr = (uintptr_t)ram
    };
    CHECK(ioctl(m->vm, KVM_SET_USER_MEMORY_REGION, &slot));
    CHECK(m->cpu = ioctl(m->vm, KVM_CREATE_VCPU, 0));
    CHECK(m->size = ioctl(m->kvm, KVM_GET_VCPU_MMAP_SIZE, 0));
    CHECK(m->statfd = ioctl(m->cpu, KVM_GET_STATS_FD, NULL));
    m->run = mmap(NULL, m->size, PROT_READ | PROT_WRITE, MAP_SHARED, m->cpu, 0);
    if (m->run == MAP_FAILED) {
        m->run = NULL;
        return 1;
    }
    struct kvm_regs regs;
    CHECK(ioctl(m->cpu, KVM_GET_REGS, &regs));
    regs.pc = 0x1000;
    regs.msr = 0x1000; /* MSR_ME */
    regs.gpr[1] = 0x8000;
    regs.gpr[3] = iterations;
    regs.gpr[4] = test;
    CHECK(ioctl(m->cpu, KVM_SET_REGS, &regs));
    return 0;
}

/* Run to the guest's report. sync is called for each store to 0x100004. */
static int mvm_go(struct mvm *m, int (*sync)(struct mvm *, uint32_t))
{
    struct kvm_run *run = m->run;
    for (;;) {
        int rc = run_watched(m->cpu);
        if (rc < 0) {
            printf("  KVM_RUN: %s\n", strerror(errno));
            return 1;
        }
        if (run->exit_reason != KVM_EXIT_MMIO || run->mmio.len != 4) {
            printf("  unexpected exit %u\n", run->exit_reason);
            return 1;
        }
        uint64_t addr = run->mmio.phys_addr;
        uint32_t data = be32(run->mmio.data);
        if (run->mmio.is_write && addr == 0x100000) {
            m->result = data;
            return 0;
        }
        if (run->mmio.is_write && addr == 0x100004) {
            if (!sync || sync(m, data)) {
                printf("  sync %#x failed\n", (unsigned)data);
                return 1;
            }
        } else if (!run->mmio.is_write && (addr & ~0xfffull) == MAGIC_PAGE) {
            m->mmio_reads++;
            for (int i = 0; i < 4; i++)
                run->mmio.data[i] = (uint8_t)(MMIO_WORD >> (24 - 8 * i));
        } else {
            printf("  unexpected MMIO %s at %#llx\n", run->mmio.is_write ? "store" : "load",
                   (unsigned long long)addr);
            return 1;
        }
    }
}

/* Check the report, and print where the guest stopped if it is wrong. */
static int mvm_expect(struct mvm *m, uint32_t expect)
{
    if (m->result == expect) return 0;
    struct kvm_regs regs;
    ioctl(m->cpu, KVM_GET_REGS, &regs);
    printf("  guest reported %#x, expected %#x, at pc %#llx: r9 %#llx, r14 %#llx, r15 %#llx\n",
           (unsigned)m->result, (unsigned)expect, (unsigned long long)regs.pc,
           (unsigned long long)regs.gpr[9], (unsigned long long)regs.gpr[14],
           (unsigned long long)regs.gpr[15]);
    return 1;
}

static int mvm_stats(struct mvm *m, uint64_t *stats)
{
    for (size_t n = 0; n < MSTATS; n++)
        stats[n] = read_stat(m->statfd, magic_stat_names[n]);
    return stats[0] == NO_STAT || stats[1] == NO_STAT;
}

/* Fail with a message unless cond holds. */
static int need(int cond, const char *what)
{
    if (!cond) printf("  %s\n", what);
    return !cond;
}

static int magic_get(struct mvm *m, uint64_t *value)
{
    if (get_reg(m->cpu, KVM_REG_PPC_MAGIC_PAGE, value) == 0) return 0;
    perror("  get KVM_REG_PPC_MAGIC_PAGE");
    return 1;
}

/*
 * Run a magic page test. FEW and MORE iterations give the exits one more
 * iteration costs; a test run once prints its exits in all.
 */
enum { M_FEW = 16, M_MORE = 16 + 512 };
static int magic_case(const char *name, int (*fn)(int, uint32_t, uint64_t *), int test,
                      int per_iteration, int stat, double most)
{
    uint64_t few[MSTATS], more[MSTATS];
    int rc = per_iteration ? fn(test, M_FEW, few) || fn(test, M_MORE, more)
                           : fn(test, 1, more);
    double cost = 0;
    if (!rc && per_iteration && stat >= 0) {
        cost = (double)(int64_t)(more[stat] - few[stat]) / (M_MORE - M_FEW);
        if (cost > most) {
            printf("  %s per iteration %.2f, more than %.2f\n", magic_stat_names[stat], cost, most);
            rc = 1;
        }
    }
    printf("%s: %s\n", name, rc ? "FAILED" : "ok");
    if (rc) return 1;
    printf(per_iteration ? "  per iteration:" : "  in all:");
    for (size_t n = 0; n < MSTATS; n++) {
        if (more[n] == NO_STAT) continue;
        if (per_iteration)
            printf(" %s %.2f", magic_stat_names[n],
                   (double)(int64_t)(more[n] - few[n]) / (M_MORE - M_FEW));
        else
            printf(" %s %llu", magic_stat_names[n], (unsigned long long)more[n]);
    }
    putchar('\n');
    return 0;
}

/* Tests 1 (with a guest PTE for the page's address) and 12 (with none). */
static int magic_match(int test, uint32_t n, uint64_t *stats)
{
    struct mvm m;
    int rc = mvm_open(&m, test, n);
    if (!rc && test == 1) map_page(m.ram, 0x10f, MAGIC_PAGE, 0x3c000);
    if (!rc) rc = set_reg(m.cpu, KVM_REG_PPC_MAGIC_PAGE, MAGIC_ON) < 0;
    if (!rc) rc = mvm_go(&m, NULL) || mvm_expect(&m, 0x600d0000 | test) ||
                  need(m.mmio_reads == 0, "a page load reached user space");
    if (!rc) rc = mvm_stats(&m, stats);
    mvm_close(&m);
    return rc;
}

static int sync_off(struct mvm *m, uint32_t code)
{
    return code != 7 || set_reg(m->cpu, KVM_REG_PPC_MAGIC_PAGE, 0) < 0;
}

/* Tests 13 (a guest BAT over the page) and 7 (turned off at the sync). */
static int magic_simple(int test, uint32_t n, uint64_t *stats)
{
    struct mvm m;
    uint64_t value = 0;
    int rc = mvm_open(&m, test, n);
    if (!rc) rc = set_reg(m.cpu, KVM_REG_PPC_MAGIC_PAGE, MAGIC_ON) < 0;
    if (!rc) rc = mvm_go(&m, sync_off) || mvm_expect(&m, 0x600d0000 | test);
    if (!rc && test == 7)
        rc = need(m.mmio_reads == 1, "the load after the page was off did not reach user space") ||
             magic_get(&m, &value) || need(value == 0, "the page is still set");
    if (!rc && test != 7) rc = need(m.mmio_reads == 0, "a page load reached user space");
    if (!rc) rc = mvm_stats(&m, stats);
    mvm_close(&m);
    return rc;
}

/* Tests 8 (the host set the page) and 14 (it did not). */
static int magic_hypercall(int test, uint32_t n, uint64_t *stats)
{
    struct mvm m;
    uint64_t value = 1;
    int rc = mvm_open(&m, test, n);
    if (!rc && test == 8) rc = set_reg(m.cpu, KVM_REG_PPC_MAGIC_PAGE, MAGIC_ON) < 0;
    if (!rc) rc = mvm_go(&m, NULL) || mvm_expect(&m, 0x600d0000 | test) ||
                  magic_get(&m, &value) ||
                  need(value == (test == 8 ? MAGIC_ON : 0), "the host page changed") ||
                  need(m.mmio_reads == (test == 8 ? 0u : 1u), "wrong loads reached user space");
    if (!rc) rc = mvm_stats(&m, stats);
    mvm_close(&m);
    return rc;
}

/* The kernel takes valid values and refuses the others. */
static int magic_interface(void)
{
    struct mvm m;
    uint64_t value;
    static const struct { uint64_t id, value; int ok; } sets[] = {
        { KVM_REG_PPC_MAGIC_PAGE, MAGIC_PAGE | MAGIC_ENABLE | 0x8, 0 }, /* unknown flag */
        { KVM_REG_PPC_MAGIC_PAGE, MAGIC_PAGE, 0 },                      /* not enabled */
        { KVM_REG_PPC_MAGIC_PAGE, MAGIC_PAGE | MAGIC_ACTIVE, 0 },
        { KVM_REG_PPC_MAGIC_PAGE, MAGIC_ENABLE | MAGIC_ACTIVE, 0 },     /* page 0 */
        { KVM_REG_PPC_MAGIC_PAGE, 1ull << 32 | MAGIC_PAGE | MAGIC_ENABLE, 0 },
        { KVM_REG_PPC_MAGIC_PAGE, 0x10000 | MAGIC_ENABLE | MAGIC_PATCH, 0 }, /* no d(0) */
        { KVM_REG_PPC_MAGIC_PAGE, 0x10000 | MAGIC_ENABLE, 1 },
        { KVM_REG_PPC_MAGIC_PAGE, 0x7000 | MAGIC_ENABLE | MAGIC_PATCH, 1 },
        { KVM_REG_PPC_MAGIC_PAGE, MAGIC_PAGE | MAGIC_ENABLE | MAGIC_PATCH, 1 },
        { KVM_REG_PPC_MAGIC_PAGE, MAGIC_ON | MAGIC_PATCH, 1 },
        { KVM_REG_PPC_MAGIC_PAGE, 0, 1 },
        { KVM_REG_PPC_MAGIC_PATCH(0), 0x1000ull << 32 | 0x2002, 0 },   /* bit 1 */
        { KVM_REG_PPC_MAGIC_PATCH(0), 0x2000ull << 32 | 0x1000, 0 },   /* end first */
        { KVM_REG_PPC_MAGIC_PATCH(0), 0x1002ull << 32 | 0x2000, 0 },   /* unaligned */
        { KVM_REG_PPC_MAGIC_PATCH(3), 0x1000ull << 32 | 0x2001, 1 },
        { KVM_REG_PPC_MAGIC_PATCH(4), 0, 0 },                          /* no fifth */
    };
    int rc = mvm_open(&m, 0, 1);
    if (!rc && get_reg(m.cpu, KVM_REG_PPC_MAGIC_PAGE, &value) < 0) {
        printf("magic page: not supported (%s)\n", strerror(errno));
        mvm_close(&m);
        return 1;
    }
    if (!rc) rc = need(value == 0, "the page is set before the host set it");
    for (size_t i = 0; !rc && i < COUNT(sets); i++) {
        int ok = set_reg(m.cpu, sets[i].id, sets[i].value) == 0;
        uint64_t back = ~0ull;
        if (ok && sets[i].ok) get_reg(m.cpu, sets[i].id, &back);
        if (ok != sets[i].ok || (ok && back != sets[i].value)) {
            printf("  set %#llx to %#llx: %s, read back %#llx\n",
                   (unsigned long long)sets[i].id, (unsigned long long)sets[i].value,
                   ok ? "taken" : "refused", (unsigned long long)back);
            rc = 1;
        }
    }
    printf("magic page: ONE_REG interface: %s\n", rc ? "FAILED" : "ok");
    mvm_close(&m);
    return rc;
}

/* Words in guest RAM against what they must be. */
static int words(struct mvm *m, const uint32_t *label, const uint32_t *expect, size_t n,
                 const char *what)
{
    int rc = 0;
    for (size_t i = 0; i < n; i++) {
        uint32_t got = m->ram[(at(label) + 4 * i) / 4];
        if (got != expect[i]) {
            printf("  %s: word %#x is %#x, expected %#x\n", what, (unsigned)(at(label) + 4 * i),
                   (unsigned)got, (unsigned)expect[i]);
            rc = 1;
        }
    }
    return rc;
}

static int set_range(struct mvm *m, int n, uint32_t start, uint32_t end, int activates)
{
    return set_reg(m->cpu, KVM_REG_PPC_MAGIC_PATCH(n),
                   (uint64_t)start << 32 | end | (activates ? MAGIC_ACTIVATES : 0)) < 0;
}

#define ARMED (MAGIC_PAGE | MAGIC_ENABLE | MAGIC_PATCH)

/* Test 3, with PATCH, and test 18, the same loop without it for comparison. */
static int magic_patch(int test, uint32_t n, uint64_t *stats)
{
    /* The 17 words of patch_body as lwz and stw from the page at 0xffffc000. */
    static const uint32_t patched[] = {
        0x9000c024, 0x93e0c02c, 0x90a0c034, 0x90c0c03c, 0x90e0c044, 0x9100c04c,
        0x9140c054, 0x9160c060, 0x8180c024, 0x81a0c02c, 0x81c0c034, 0x81e0c03c,
        0x8200c044, 0x8220c04c, 0x8240c054, 0x8000c060, 0x8260c05c
    };
    struct mvm m;
    uint64_t page = test == 3 ? ARMED : MAGIC_PAGE | MAGIC_ENABLE, value = 0;
    int rc = mvm_open(&m, 3, n) || set_range(&m, 0, at(patch_body), at(patch_body_end), 1) ||
             set_reg(m.cpu, KVM_REG_PPC_MAGIC_PAGE, page) < 0;
    if (!rc) rc = mvm_go(&m, NULL) || mvm_expect(&m, 0x600d0003) || mvm_stats(&m, stats) ||
                  magic_get(&m, &value) || need(m.mmio_reads == 0, "a page load reached user space");
    if (!rc && test == 3)
        rc = need(value == (page | MAGIC_ACTIVE), "the page is not active") ||
             words(&m, patch_body, patched, COUNT(patched), "patched loop") ||
             need(stats[4] == COUNT(patched), "magic_patches is not 17");
    if (!rc && test != 3)
        rc = need(value == page, "the page changed") ||
             words(&m, patch_body, patch_body, COUNT(patched), "loop without PATCH");
    mvm_close(&m);
    return rc;
}

/* Test 4: page active and patching, a guest PTE for the page's address. */
static int magic_user(int test, uint32_t n, uint64_t *stats)
{
    struct mvm m;
    int rc = mvm_open(&m, test, n);
    if (!rc) map_page(m.ram, 0x10f, MAGIC_PAGE, 0x3c000);
    rc = rc || set_range(&m, 0, at(user_site), at(user_site) + 4, 1) ||
         set_reg(m.cpu, KVM_REG_PPC_MAGIC_PAGE, ARMED | MAGIC_ACTIVE) < 0 ||
         mvm_go(&m, NULL) || mvm_expect(&m, 0x700) || mvm_stats(&m, stats) ||
         words(&m, user_site, user_site, 1, "user mode site") ||
         need(stats[4] == 0, "something was patched");
    mvm_close(&m);
    return rc;
}

/* Tests 5 (bounds, IR = 1, split real mode), 15 (no ACTIVATES) and 6 (armed). */
static int magic_bounds(int test, uint32_t n, uint64_t *stats)
{
    struct mvm m;
    uint64_t value = 0;
    uint32_t b = 0x8060c02c; /* bnd_start: mfsprg r3,1 as lwz r3,sprg1 */
    int rc = mvm_open(&m, test, n) ||
             set_range(&m, 0, at(bnd_start), at(bnd_end), test != 15) ||
             set_reg(m.cpu, KVM_REG_PPC_MAGIC_PAGE, ARMED) < 0;
    if (!rc && test == 5) {
        /*
         * Split real mode runs bnd_e at pc | 0xfb000000. Map RAM there too and
         * allow that range, so that a kernel that took the PC for the
         * physical address would patch the word.
         */
        struct kvm_userspace_memory_region alias = {
            .slot = 1, .guest_phys_addr = 0xfb000000, .memory_size = MAGIC_RAM,
            .userspace_addr = (uintptr_t)m.ram
        };
        rc = ioctl(m.vm, KVM_SET_USER_MEMORY_REGION, &alias) < 0 ||
             set_range(&m, 1, 0xfb000000 | at(bnd_start), 0xfb000000 | at(bnd_end), 1);
    }
    if (!rc) rc = mvm_go(&m, NULL) || mvm_expect(&m, 0x600d0000 | test) ||
                  mvm_stats(&m, stats) || magic_get(&m, &value);
    if (rc) goto out;
    rc = words(&m, bnd_a, bnd_a, 1, "START - 4") || words(&m, bnd_end, bnd_end, 1, "END") ||
         words(&m, bnd_d, bnd_d, 1, "IR = 1 site") || words(&m, bnd_e, bnd_e, 1, "split real site") ||
         words(&m, bnd_p, bnd_p, 1, "mfpvr site");
    if (test == 15)
        rc |= need(value == ARMED, "the page is active") ||
              words(&m, bnd_start, bnd_start, 1, "range without ACTIVATES") ||
              need(stats[4] == 0, "something was patched") ||
              need(m.mmio_reads == 1, "the armed page caught a load");
    else
        rc |= need(value == (ARMED | MAGIC_ACTIVE), "the page is not active") ||
              words(&m, bnd_start, &b, 1, "site in the range") ||
              need(stats[4] == 1, "magic_patches is not 1") ||
              need(m.mmio_reads == (test == 6 ? 2u : 0u), "wrong loads reached user space");
out:
    mvm_close(&m);
    return rc;
}

/* Test 10: the page at 0x7000, over RAM that holds a different word. */
static int magic_changed(int test, uint32_t n, uint64_t *stats)
{
    struct mvm m;
    static const uint32_t ram_word = 0x7c9042a6; /* mfsprg r4,0 */
    int rc = mvm_open(&m, test, n);
    if (!rc) {
        m.ram[0x7800 / 4] = ram_word;
        __builtin___clear_cache((char *)m.ram + 0x7800, (char *)m.ram + 0x7804);
    }
    rc = rc || set_range(&m, 0, 0x7000, 0x8000, 1) ||
         set_reg(m.cpu, KVM_REG_PPC_MAGIC_PAGE, 0x7000 | MAGIC_ENABLE | MAGIC_ACTIVE | MAGIC_PATCH) < 0 ||
         mvm_go(&m, NULL) || mvm_expect(&m, 0x600d0000 | test) || mvm_stats(&m, stats) ||
         need(m.ram[0x7800 / 4] == ram_word, "the RAM word was patched") ||
         need(stats[4] == 0, "something was patched");
    mvm_close(&m);
    return rc;
}

/* Tests 16 (lazy FP) and 17 (off after patching), each with one site. */
static int magic_site(int test, uint32_t n, uint64_t *stats)
{
    struct mvm m;
    uint64_t value = 1;
    const uint32_t *site = test == 16 ? fp_site : poff_site;
    uint32_t patched = test == 16 ? 0x81e0c05c : 0x8060c024;
    int rc = mvm_open(&m, test, n) || set_range(&m, 0, at(site), at(site) + 4, 1) ||
             set_reg(m.cpu, KVM_REG_PPC_MAGIC_PAGE, ARMED) < 0 ||
             mvm_go(&m, sync_off) || mvm_expect(&m, 0x600d0000 | test) ||
             mvm_stats(&m, stats) || magic_get(&m, &value) ||
             words(&m, site, &patched, 1, "site") ||
             need(stats[4] == 1, "magic_patches is not 1");
    if (!rc && test == 17)
        rc = need(value == 0, "the page is still set") ||
             need(m.mmio_reads == 1, "the patched load after the page was off did not reach user space");
    mvm_close(&m);
    return rc;
}

static int sync_on(struct mvm *m, uint32_t code)
{
    return code != 20 || set_reg(m->cpu, KVM_REG_PPC_MAGIC_PAGE, MAGIC_ON) < 0;
}

/*
 * Tests 19 (activation by a trap) and 20 (SET): RAM at the page's address
 * that holds its own address, read in real mode before the page is live.
 */
static int magic_stale(int test, uint32_t n, uint64_t *stats)
{
    struct mvm m;
    uint64_t value = 0;
    uint32_t b = 0x8060c02c; /* bnd_start: mfsprg r3,1 as lwz r3,sprg1 */
    uint32_t *under = mmap(NULL, 0x1000, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (under == MAP_FAILED) return 1;
    for (uint32_t i = 0; i < 0x400; i++) under[i] = 0x5e5e4000 | i * 4;
    int rc = mvm_open(&m, test, n);
    if (!rc) {
        struct kvm_userspace_memory_region slot = {
            .slot = 2, .guest_phys_addr = MAGIC_PAGE, .memory_size = 0x1000,
            .userspace_addr = (uintptr_t)under
        };
        rc = ioctl(m.vm, KVM_SET_USER_MEMORY_REGION, &slot) < 0;
    }
    if (!rc && test == 19)
        rc = set_range(&m, 0, at(bnd_start), at(bnd_end), 1) ||
             set_reg(m.cpu, KVM_REG_PPC_MAGIC_PAGE, ARMED) < 0;
    if (!rc) rc = mvm_go(&m, sync_on) || mvm_expect(&m, 0x600d0000 | test) ||
                  mvm_stats(&m, stats) || magic_get(&m, &value) ||
                  need(m.mmio_reads == 0, "a load reached user space");
    if (!rc && test == 19)
        rc = need(value == (ARMED | MAGIC_ACTIVE), "the page is not active") ||
             words(&m, bnd_start, &b, 1, "site in the range") ||
             need(stats[4] == 1, "magic_patches is not 1");
    if (!rc && test == 20)
        rc = need(value == MAGIC_ON, "the page is not set") ||
             need(stats[4] == 0, "something was patched");
    mvm_close(&m);
    munmap(under, 0x1000);
    return rc;
}

/* mmu_test 1 with the page set must keep the shadow segments of each mode. */
static int magic_modes(void)
{
    enum { FEW = 16, MORE = 16 + 512 };
    uint64_t few[STATS] = { 0 }, more[STATS] = { 0 };
    magic_setting = MAGIC_ON;
    int rc = mmu_run(1, FEW, few) || mmu_run(1, MORE, more);
    magic_setting = 0;
    double faults = rc ? 0 : (double)(more[2] - few[2]) / (MORE - FEW);
    if (!rc && faults > 0.5) {
        printf("  pf_storage per iteration %.2f: the segments of the other modes were lost\n",
               faults);
        rc = 1;
    }
    printf("mode switches with the magic page: %s\n", rc ? "FAILED" : "ok");
    if (rc) return rc;
    printf("  per iteration:");
    for (size_t n = 0; n < STATS; n++)
        printf(" %s %.2f", stat_names[n], (double)(more[n] - few[n]) / (MORE - FEW));
    putchar('\n');
    return 0;
}

static int test_magic(void)
{
    if (magic_interface()) return 1; /* the rest need the interface */
    int rc = magic_case("magic page loads match emulation", magic_match, 1, 1, 1, 0.0);
    rc |= magic_case("magic page with no guest PTE or BAT", magic_match, 12, 0, -1, 0);
    rc |= magic_case("magic page ahead of a guest BAT", magic_simple, 13, 0, -1, 0);
    magic_setting = MAGIC_ON;
    rc |= guest("timer interrupt with r1 = 0 and the magic page", timer, COUNT(timer),
                0, 0x900, 0x900);
    magic_setting = 0;
    rc |= magic_case("turning the magic page off", magic_simple, 7, 0, -1, 0);
    rc |= magic_case("map hypercall refused", magic_hypercall, 8, 0, -1, 0);
    rc |= magic_case("map hypercall without a host page", magic_hypercall, 14, 0, -1, 0);
    rc |= magic_modes();
    rc |= magic_case("patch on trap", magic_patch, 3, 1, 1, 0.0);
    rc |= magic_case("the same loop without PATCH", magic_patch, 18, 1, -1, 0);
    rc |= magic_case("user mode is not patched", magic_user, 4, 0, -1, 0);
    rc |= magic_case("allow list bounds and translated sites", magic_bounds, 5, 1, 1, 8.0);
    rc |= magic_case("a range without ACTIVATES", magic_bounds, 15, 0, -1, 0);
    rc |= magic_case("armed page is out of the way", magic_bounds, 6, 0, -1, 0);
    rc |= magic_case("changed word is not patched", magic_changed, 10, 1, -1, 0);
    rc |= magic_case("patched mfmsr with the FPU in use", magic_site, 16, 1, 1, 1.0);
    rc |= magic_case("turning a patched page off", magic_site, 17, 0, -1, 0);
    rc |= magic_case("RAM under the page is dropped at activation", magic_stale, 19, 0, -1, 0);
    rc |= magic_case("RAM under the page is dropped at SET", magic_stale, 20, 0, -1, 0);
    return rc;
}

/*
 * kvm-smoke time [N] (DESIGN E3): timebase ticks per iteration of a loop
 * of N (10^6) mfsprg r3,0 that trap every time, with the page live but no
 * patching, and of the same loop patched into a load from the page at its
 * first trap. Nested under TCG the figures say nothing about a G4, and
 * 10^6 traps take longer there than the 480 s a run may take.
 */
static int time_run(uint64_t page, int patch, uint32_t loops, double *ticks)
{
    struct mvm m;
    struct kvm_regs regs;
    int rc = mvm_open(&m, 21, loops) ||
             (patch && set_range(&m, 0, at(time_site), at(time_site) + 4, 1)) ||
             set_reg(m.cpu, KVM_REG_PPC_MAGIC_PAGE, page) < 0 ||
             mvm_go(&m, NULL) || mvm_expect(&m, 0x600d0015) ||
             ioctl(m.cpu, KVM_GET_REGS, &regs) < 0;
    if (!rc)
        *ticks = (double)((uint64_t)(uint32_t)regs.gpr[13] << 32 | (uint32_t)regs.gpr[14]) /
                 loops;
    mvm_close(&m);
    return rc;
}

static int test_time(uint32_t loops)
{
    double trapped = 0, patched = 0;
    char line[128];
    if (magic_interface()) return 1;
    if (time_run(MAGIC_ON, 0, loops, &trapped) || time_run(ARMED, 1, loops, &patched)) {
        puts("magic page timing: FAILED");
        return 1;
    }
    printf("mfsprg r3,0, %u iterations: %.2f timebase ticks each trapped, %.2f patched\n",
           (unsigned)loops, trapped, patched);
    FILE *f = fopen("/proc/cpuinfo", "r");
    while (f && fgets(line, sizeof line, f))
        if (!strncmp(line, "timebase", 8)) printf("  %s", line);
    if (f) fclose(f);
    return 0;
}

static int test(void)
{
    int rc = guest("multiply", multiply, COUNT(multiply), 0x8000, 42, 42);
    if (rc) return rc; /* the later guests need a working KVM */
    rc |= guest("timer interrupt with r1 = 0", timer, COUNT(timer), 0, 0x900, 0x900);
    rc |= guest("negative decrementer", edge, COUNT(edge), 0x8000, 0x900, 0x900);
    /* 40 degrees is below threshold 127: valid, not exceeded. */
    rc |= guest("thermal sensor", thermal, COUNT(thermal), 0x8000, 0x7f800001, 0x7f800001);
    rc |= guest("unaligned store address", unaligned, COUNT(unaligned), 0x8000, 0x2001, 1);
    rc |= mmu_test("translation across MSR IR/DR changes", 1);
    rc |= mmu_test("segment registers written in another mode", 2);
    rc |= mmu_test("BAT rewrites", 3);
    rc |= mmu_test("user and supervisor segments", 4);
    rc |= mmu_once("host VSID pool wrap", 5);
    rc |= mmu_once("two segments with one VSID after a sid map collision", 6);
    return rc;
}

int main(int argc, char **argv)
{
    int core = argc < 2 || !strcmp(argv[1], "--core");
    int magic = argc < 2 || !strcmp(argv[1], "--magic");
    int timing = argc >= 2 && !strcmp(argv[1], "time");
    unsigned long loops = argc == 3 ? strtoul(argv[2], NULL, 0) : 1000000;
    if ((!core && !magic && !timing) || argc > 3 || (argc == 3 && !timing) || !loops) {
        fprintf(stderr, "usage: kvm-smoke [--core | --magic | time [N]]\n");
        return 1;
    }
    if (getpid() == 1) mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
    struct sigaction action = { .sa_handler = expired };
    sigaction(SIGALRM, &action, NULL);
    int rc = 0;
    if (timing) {
        rc = test_time(loops);
    } else if (core) {
        rc = test();
        puts(rc ? "KVM FAIL" : "KVM PASS");
    }
    if (magic && !rc) {
        int failed = test_magic();
        puts(failed ? "MAGIC FAIL" : "MAGIC PASS");
        rc = failed ? 2 : 0;
    }
    fflush(NULL);
    if (getpid() == 1) reboot(RB_POWER_OFF);
    return rc;
}
