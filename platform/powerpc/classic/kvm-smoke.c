/* PPC32 Book3S smoke test. Each guest reports through one write to unmapped MMIO. */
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
    alarm(120); /* nested under TCG every exit is slow */
    rc = ioctl(cpu, KVM_RUN, 0);
    alarm(0);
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

static int test(void)
{
    struct sigaction action = { .sa_handler = expired };
    sigaction(SIGALRM, &action, NULL);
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

int main(void)
{
    if (getpid() == 1) mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
    int rc = test();
    puts(rc ? "KVM FAIL" : "KVM PASS");
    fflush(NULL);
    if (getpid() == 1) reboot(RB_POWER_OFF);
    return rc;
}
