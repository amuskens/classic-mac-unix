/* Compare deterministic PPC arithmetic results and FPSCR flags across builds.
 * Run as a process or an initramfs /init on the same PowerPC model. */
#include <stdint.h>
#include <stdio.h>
#include <sys/reboot.h>
#include <unistd.h>

typedef union { double d; uint64_t bits; } fp;
static uint32_t seed = 127;
static uint32_t next(void)
{
    seed ^= seed << 13;
    seed ^= seed >> 17;
    return seed ^= seed << 5;
}

static uint64_t input(unsigned i)
{
    static const uint64_t special[] = {
        0, 1, 0x8000000000000000ULL, 0x0010000000000000ULL,
        0x7fefffffffffffffULL, 0x7ff0000000000000ULL,
        0x7ff8000000001234ULL, 0x7ff0000000001234ULL
    };
    if (i % 7 == 0) return special[next() % 8];
    uint64_t hi = next();
    return (hi << 32) | next();
}

#define RUN(instruction) __asm__ volatile( \
    "mtfsf 255,%2\n\t" instruction "\n\tmffs %1" \
    : "=&f"(r.d), "=&f"(fpscr.d) : "f"(control.d), "f"(a.d), "f"(b.d), "f"(c.d))

/* Reuse the left operand as the destination and request CR1 updates.
 * Capture CR1 immediately, before the next C expression can change it. */
#define RECORD(instruction) __asm__ volatile( \
    "mtfsf 255,%3\n\t" instruction "\n\tmfcr %2\n\tmffs %1" \
    : "+f"(a.d), "=&f"(fpscr.d), "=r"(cr) \
    : "f"(control.d), "f"(b.d), "f"(c.d) : "cr1")

int main(void)
{
    for (unsigned op = 0; op < 5; op++) {
        uint64_t values = 0, flags = 0, record = 0;
        for (unsigned i = 0; i < 8192; i++) {
            fp a = {.bits=input(i)}, b = {.bits=input(i+1)}, c = {.bits=input(i+2)};
            fp control = {.bits=i / 2048}, r, fpscr;
            switch (op) {
            case 0: RUN("fadd %0,%3,%4"); break;
            case 1: RUN("fsub %0,%3,%4"); break;
            case 2: RUN("fmul %0,%3,%4"); break;
            case 3: RUN("fdiv %0,%3,%4"); break;
            default: RUN("fmadd %0,%3,%4,%5"); break;
            }
            values = values * 31 + r.bits;
            flags = flags * 31 + (uint32_t)fpscr.bits;
            /* Repeat with an overlapping destination and the record bit. */
            unsigned cr;
            switch (op) {
            case 0: RECORD("fadd. %0,%0,%4"); break;
            case 1: RECORD("fsub. %0,%0,%4"); break;
            case 2: RECORD("fmul. %0,%0,%4"); break;
            case 3: RECORD("fdiv. %0,%0,%4"); break;
            default: RECORD("fmadd. %0,%0,%4,%5"); break;
            }
            if (r.bits != a.bits) {
                printf("alias mismatch op=%u case=%u\n", op, i);
                return 1;
            }
            record = record * 31 + ((cr >> 24) & 15);
        }
        printf("RESULT %u %016llx %016llx %016llx\n", op,
               (unsigned long long)values, (unsigned long long)flags,
               (unsigned long long)record);
    }
    fflush(stdout);
    if (getpid() == 1) reboot(RB_POWER_OFF);
    return 0;
}
