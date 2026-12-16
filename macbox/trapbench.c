/*
 * trapbench - measure what running Mac OS in a Linux user process costs
 * on the slow path (no kernel help).
 *
 * Classic Mac OS runs in supervisor mode. In a Linux process:
 *   - every A-line Toolbox trap (0xAxxx) raises the Line-A exception,
 *     which Linux delivers as SIGILL;
 *   - every privileged instruction (ORI/ANDI/MOVE to SR, used to mask
 *     interrupts around critical sections) raises a privilege violation,
 *     also SIGILL.
 * This program handles both in a signal handler, the way a first macbox
 * would, and times them. It also checks that page 0 can be mapped,
 * because Mac OS keeps its low-memory globals at 0x000-0x2000+.
 *
 * Run as root, with: sysctl -w vm.mmap_min_addr=0
 */
#define _GNU_SOURCE
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <ucontext.h>
#include <sys/mman.h>

static volatile unsigned long atraps, sr_ops;
static volatile uint16_t virt_sr = 0x2000;   /* virtual supervisor SR */

static void on_sigill(int sig, siginfo_t *si, void *uc_)
{
    (void)sig; (void)si;
    ucontext_t *uc = uc_;
    greg_t *g = uc->uc_mcontext.gregs;
    uint16_t *pc = (uint16_t *)g[R_PC];
    uint16_t op = pc[0];

    if ((op & 0xF000) == 0xA000) {           /* Line-A: Toolbox/OS trap */
        atraps++;
        g[R_PC] += 2;                         /* real macbox: dispatch here */
        return;
    }
    switch (op) {
    case 0x007C:                              /* ORI.W #imm,SR */
        virt_sr |= pc[1]; sr_ops++; g[R_PC] += 4; return;
    case 0x027C:                              /* ANDI.W #imm,SR */
        virt_sr &= pc[1]; sr_ops++; g[R_PC] += 4; return;
    case 0x46FC:                              /* MOVE.W #imm,SR */
        virt_sr = pc[1]; sr_ops++; g[R_PC] += 4; return;
    }
    fprintf(stderr, "trapbench: unexpected SIGILL at %p op=%04x\n", (void *)pc, op);
    _exit(2);
}

static double now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

#define N 20000

int main(int argc, char **argv)
{
    long n = argc > 1 ? atol(argv[1]) : N;
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_sigill;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER;
    sigaction(SIGILL, &sa, NULL);

    /* 1. Low memory at address 0 */
    void *lm = mmap((void *)0, 0x10000, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (lm == MAP_FAILED) {
        perror("trapbench: mmap at 0 (set vm.mmap_min_addr=0)");
    } else {
        volatile uint32_t *memtop = (uint32_t *)0x108;   /* MemTop low-mem global */
        *memtop = 0x00800000;
        printf("low memory mapped at 0: MemTop($108) = $%08x\n", (unsigned)*memtop);
    }

    /* 2. Baseline: a plain subroutine call, what a trap costs natively-ish */
    double t0 = now();
    for (long i = 0; i < n; i++)
        __asm__ volatile("nop");
    double t_loop = now() - t0;

    /* 3. A-line traps */
    t0 = now();
    for (long i = 0; i < n; i++)
        __asm__ volatile(".short 0xA9FF");    /* _Debugger: any A-trap will do */
    double t_atrap = now() - t0 - t_loop;

    /* 4. Interrupt mask/unmask pairs, as Mac OS does around critical sections */
    t0 = now();
    for (long i = 0; i < n; i++)
        __asm__ volatile("ori.w #0x0700,%%sr\n\tandi.w #0xF8FF,%%sr" ::: "cc");
    double t_sr = now() - t0 - t_loop;

    printf("iterations:        %ld\n", n);
    printf("A-line traps:      %lu   %.1f us each   (%.0f/s)\n",
           atraps, t_atrap / n * 1e6, n / t_atrap);
    printf("SR ops (privviol): %lu   %.1f us each   (%.0f/s)\n",
           sr_ops, t_sr / (2.0 * n) * 1e6, 2.0 * n / t_sr);
    printf("virtual SR now:    $%04x\n", virt_sr);
    return 0;
}
