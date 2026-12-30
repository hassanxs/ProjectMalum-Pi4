// SPDX-License-Identifier: MIT
/* The kernel LSE emulation for ARMv8.0 cores (core/kernel/v8_0_lse_el1.c, malum_el1_lse_emulate) against the real
 * instructions, under qemu-aarch64 -cpu max. Each case is one LSE instruction followed by RET; it runs once for real
 * on memory and x1..x7, and once through the emulator on a copy, which reads the instruction at the frame's ELR as
 * the EL1 trap would. Memory is aligned, so the emulator never needs EL2.
 *
 * Usage: test_v8_0_lse [ROUNDS]   (random operands per instruction, default 2000)
 * Prints "PASS" at the end; exits non-zero on the first mismatch. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint64_t x[31];
    uint64_t elr;
    uint64_t spsr;
    uint64_t fallback;
} LseFrame;
int malum_el1_lse_emulate(LseFrame *f);

/* Operands: x1 = Rs, x2 = Rt, x3 = address; CASP uses x4:x5 (Rs) and x6:x7 (Rt). */
#define CASES(X)                                                                                                    \
    X(cas, "cas x1, x2, [x3]", 8) X(casa, "casa x1, x2, [x3]", 8) X(casl, "casl x1, x2, [x3]", 8)                  \
    X(casal, "casal x1, x2, [x3]", 8) X(casw, "cas w1, w2, [x3]", 4) X(casalw, "casal w1, w2, [x3]", 4)            \
    X(cash, "cash w1, w2, [x3]", 2) X(casalh, "casalh w1, w2, [x3]", 2) X(casb, "casb w1, w2, [x3]", 1)            \
    X(casalb, "casalb w1, w2, [x3]", 1)                                                                            \
    X(casp, "casp x4, x5, x6, x7, [x3]", 16) X(caspal, "caspal x4, x5, x6, x7, [x3]", 16)                          \
    X(caspw, "casp w4, w5, w6, w7, [x3]", 8) X(caspalw, "caspal w4, w5, w6, w7, [x3]", 8)                          \
    X(swp, "swp x1, x2, [x3]", 8) X(swpal, "swpal x1, x2, [x3]", 8) X(swpw, "swp w1, w2, [x3]", 4)                 \
    X(swph, "swph w1, w2, [x3]", 2) X(swpb, "swpb w1, w2, [x3]", 1)                                                \
    X(ldadd, "ldadd x1, x2, [x3]", 8) X(ldaddal, "ldaddal x1, x2, [x3]", 8) X(ldaddw, "ldadd w1, w2, [x3]", 4)      \
    X(ldaddh, "ldaddh w1, w2, [x3]", 2) X(ldaddb, "ldaddb w1, w2, [x3]", 1)                                        \
    X(ldclr, "ldclr x1, x2, [x3]", 8) X(ldclrw, "ldclral w1, w2, [x3]", 4)                                         \
    X(ldeor, "ldeor x1, x2, [x3]", 8) X(ldeorh, "ldeorl w1, w2, [x3]", 2)                                          \
    X(ldset, "ldset x1, x2, [x3]", 8) X(ldsetb, "ldseta w1, w2, [x3]", 1)                                          \
    X(ldsmax, "ldsmax x1, x2, [x3]", 8) X(ldsmaxw, "ldsmax w1, w2, [x3]", 4) X(ldsmaxb, "ldsmaxb w1, w2, [x3]", 1) \
    X(ldsmin, "ldsmin x1, x2, [x3]", 8) X(ldsminh, "ldsminh w1, w2, [x3]", 2)                                      \
    X(ldumax, "ldumax x1, x2, [x3]", 8) X(ldumaxw, "ldumax w1, w2, [x3]", 4) X(ldumaxb, "ldumaxb w1, w2, [x3]", 1) \
    X(ldumin, "ldumin x1, x2, [x3]", 8) X(lduminh, "lduminh w1, w2, [x3]", 2)                                      \
    X(stadd, "stadd x1, [x3]", 8) X(stclrw, "stclr w1, [x3]", 4) X(stsetb, "stsetb w1, [x3]", 1)

#define DEFINE(id, text, bytes)                                                                \
    __asm__(".text\n.p2align 2\n.globl case_" #id "\ncase_" #id ":\n" text "\nret\n");          \
    void case_##id(void);
CASES(DEFINE)

static const struct {
    const char *name;
    void (*fn)(void);
    int bytes;
} cases[] = {
#define ROW(id, text, bytes) {#id, case_##id, bytes},
    CASES(ROW)
};

/* run_real(fn, regs): x1..x7 = regs[1..7], call fn, regs[1..7] = x1..x7. */
void run_real(void (*fn)(void), uint64_t regs[8]);
__asm__(".text\n.p2align 2\n.globl run_real\nrun_real:\n"
        "stp x29, x30, [sp, #-32]!\nstr x19, [sp, #16]\nmov x19, x1\nmov x9, x0\n"
        "ldp x0, x1, [x19]\nldp x2, x3, [x19, #16]\nldp x4, x5, [x19, #32]\nldp x6, x7, [x19, #48]\n"
        "blr x9\n"
        "stp x0, x1, [x19]\nstp x2, x3, [x19, #16]\nstp x4, x5, [x19, #32]\nstp x6, x7, [x19, #48]\n"
        "ldr x19, [sp, #16]\nldp x29, x30, [sp], #32\nret\n");

static uint64_t rng = 0x243f6a8885a308d3ULL;
static uint64_t rnd(void) {
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng * 2685821657736338717ULL;
}

/* Small values often, so the signed and unsigned max/min and equal compares see both sides. */
static uint64_t operand(void) {
    const uint64_t r = rnd();
    switch (r & 3) {
    case 0: return r >> 60;
    case 1: return -(r >> 61);
    default: return rnd();
    }
}

int main(int argc, char **argv) {
    const int rounds = argc > 1 ? atoi(argv[1]) : 2000;
    static uint8_t mem_real[32] __attribute__((aligned(16))), mem_emu[32] __attribute__((aligned(16)));
    for (size_t k = 0; k < sizeof cases / sizeof cases[0]; ++k) {
        for (int round = 0; round < rounds; ++round) {
            uint64_t regs[8];
            for (int i = 0; i < 8; ++i) regs[i] = operand();
            for (int i = 0; i < 32; ++i) mem_real[i] = (uint8_t)rnd();
            /* Every other round the compare value equals memory, so CAS also takes its store path. */
            if (round & 1) {
                memcpy(&regs[1], mem_real, 8);
                memcpy(&regs[4], mem_real, 8);
                memcpy(&regs[5], mem_real + (cases[k].bytes == 16 ? 8 : 4), 8);
                if (cases[k].bytes == 8 && strstr(cases[k].name, "caspw")) {
                    regs[4] = (uint32_t)regs[4];
                    regs[5] = *(const uint32_t *)(mem_real + 4);
                }
            }
            memcpy(mem_emu, mem_real, sizeof mem_emu);

            LseFrame f;
            memset(&f, 0, sizeof f);
            for (int i = 0; i < 8; ++i) f.x[i] = regs[i];
            f.x[3] = (uint64_t)(uintptr_t)mem_emu;
            f.elr = (uint64_t)(uintptr_t)cases[k].fn;

            regs[3] = (uint64_t)(uintptr_t)mem_real;
            run_real(cases[k].fn, regs);
            if (!malum_el1_lse_emulate(&f))
                return printf("%s: not emulated\n", cases[k].name), 1;
            if (f.elr != (uint64_t)(uintptr_t)cases[k].fn + 4)
                return printf("%s: ELR not advanced\n", cases[k].name), 1;
            f.x[3] = regs[3]; /* the address registers differ on purpose */
            for (int i = 1; i < 8; ++i)
                if (f.x[i] != regs[i])
                    return printf("%s round %d: x%d emulated %#llx, real %#llx\n", cases[k].name, round, i,
                                  (unsigned long long)f.x[i], (unsigned long long)regs[i]), 1;
            if (memcmp(mem_emu, mem_real, sizeof mem_real))
                return printf("%s round %d: memory differs\n", cases[k].name, round), 1;
        }
        printf("%s: ok\n", cases[k].name);
    }
    printf("%zu instructions x %d rounds\n", sizeof cases / sizeof cases[0], rounds);
    puts("PASS");
    return 0;
}
