/* PPC32 Book3S smoke test. Each guest reports through one write to unmapped MMIO. */
#include <fcntl.h>
#include <linux/kvm.h>
#include <signal.h>
#include <stdio.h>
#include <stdint.h>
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
