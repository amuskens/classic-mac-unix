/* PPC32 Book3S smoke test. Guest computes 6*7 then writes to unmapped MMIO. */
#include <fcntl.h>
#include <linux/kvm.h>
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <unistd.h>

#define CHECK(call) do { if ((call) < 0) { perror(#call); return 1; } } while (0)

static int test(void)
{
    int kvm, vm, cpu, size;
    CHECK(kvm = open("/dev/kvm", O_RDWR));
    if (ioctl(kvm, KVM_GET_API_VERSION, 0) != KVM_API_VERSION)
        return 1;
    CHECK(vm = ioctl(kvm, KVM_CREATE_VM, 0));
    uint32_t *ram = mmap(NULL, 65536, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (ram == MAP_FAILED) return 1;
    const uint32_t code[] = {
        0x38600006, /* li r3,6 */
        0x1c630007, /* mulli r3,r3,7 */
        0x3c800010, /* lis r4,0x10 */
        0x90640000, /* stw r3,0(r4) */
        0x48000000  /* b . */
    };
    memcpy(ram + 1024, code, sizeof code);
    __builtin___clear_cache((char *)ram, (char *)(ram + 1024) + sizeof code);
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
    /* An empty pending mask must not redirect execution to reset (0x100). */
    regs.pc = 0x1000;
    regs.msr = 0x1000; /* MSR_ME */
    CHECK(ioctl(cpu, KVM_SET_REGS, &regs));
    CHECK(ioctl(cpu, KVM_RUN, 0));
    printf("exit %u\n", run->exit_reason);
    return !(run->exit_reason == KVM_EXIT_MMIO && run->mmio.is_write &&
             run->mmio.phys_addr == 0x100000 && run->mmio.len == 4 &&
             !memcmp(run->mmio.data, "\0\0\0\052", 4));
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
