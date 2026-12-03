/* Checks the runtime's ALU/shift/multiply helpers against the host x86 CPU (random operands,
 * result and defined flags). Run: hippo_alu_test [iterations] */
#include "x86.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CF 0x001
#define PF 0x004
#define AF 0x010
#define ZF 0x040
#define SF 0x080
#define OF 0x800
#define ALL (CF | PF | AF | ZF | SF | OF)

static uint64_t rng = 88172645463325252ull;
static uint32_t rnd(void) {
    rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
    uint32_t v = (uint32_t)rng;
    switch (rng >> 60) {           /* bias towards edge values */
    case 0: return 0;
    case 1: return 0xFFFFFFFFu;
    case 2: return 0x80000000u >> (v & 31);
    case 3: return v & 0xFF;
    default: return v;
    }
}

static int fails;
static void check(const char *what, int w, uint32_t a, uint32_t b, unsigned cin, uint32_t got, uint32_t exp,
                  uint32_t gotf, uint32_t expf, uint32_t mask) {
    uint32_t m = w == 1 ? 0xFF : w == 2 ? 0xFFFF : 0xFFFFFFFFu;
    if (((got ^ exp) & m) || ((gotf ^ expf) & mask)) {
        if (fails++ < 40)
            printf("FAIL %-6s w%d a=%08X b=%08X cf=%u: got %08X fl %03X, cpu %08X fl %03X (mask %03X)\n",
                   what, w, a & m, b, cin, got & m, gotf & mask, exp & m, expf & mask, mask);
    }
}

/* run "op src, dst" natively for width w with carry-in */
#define NATIVE2(INS, W, T, SUF)                                                                   \
    static uint32_t n_##INS##W(uint32_t a, uint32_t b, unsigned cin, uint32_t *fl) {               \
        T d = (T)a, s = (T)b; uint64_t f = cin;                                                     \
        __asm__ volatile("push %[f]\n\tpopfq\n\t" #INS SUF " %[s], %[d]\n\tpushfq\n\tpop %[f]"      \
                         : [d] "+r"(d), [f] "+r"(f) : [s] "r"(s) : "cc");                           \
        *fl = (uint32_t)f; return (uint32_t)d;                                                      \
    }
#define NATIVE_ALL(INS) NATIVE2(INS, 1, uint8_t, "b") NATIVE2(INS, 2, uint16_t, "w") NATIVE2(INS, 4, uint32_t, "l")
NATIVE_ALL(add) NATIVE_ALL(or) NATIVE_ALL(adc) NATIVE_ALL(sbb) NATIVE_ALL(and) NATIVE_ALL(sub) NATIVE_ALL(xor) NATIVE_ALL(cmp)

#define NATIVE_SH(INS, W, T, SUF)                                                                   \
    static uint32_t s_##INS##W(uint32_t a, unsigned n, unsigned cin, uint32_t *fl) {               \
        T d = (T)a; uint64_t f = cin; uint8_t c = (uint8_t)n;                                       \
        __asm__ volatile("push %[f]\n\tpopfq\n\t" #INS SUF " %%cl, %[d]\n\tpushfq\n\tpop %[f]"      \
                         : [d] "+r"(d), [f] "+r"(f) : "c"(c) : "cc");                               \
        *fl = (uint32_t)f; return (uint32_t)d;                                                      \
    }
#define NATIVE_SH_ALL(INS) NATIVE_SH(INS, 1, uint8_t, "b") NATIVE_SH(INS, 2, uint16_t, "w") NATIVE_SH(INS, 4, uint32_t, "l")
NATIVE_SH_ALL(rol) NATIVE_SH_ALL(ror) NATIVE_SH_ALL(rcl) NATIVE_SH_ALL(rcr) NATIVE_SH_ALL(shl) NATIVE_SH_ALL(shr) NATIVE_SH_ALL(sar)

typedef uint32_t (*nat2)(uint32_t, uint32_t, unsigned, uint32_t *);
typedef uint32_t (*natsh)(uint32_t, unsigned, unsigned, uint32_t *);

int main(int argc, char **argv) {
    int iters = argc > 1 ? atoi(argv[1]) : 200000;
    X86 cpu; memset(&cpu, 0, sizeof cpu);
    X86 *c = &cpu;
    static const nat2 alu_n[8][3] = {
        { n_add1, n_add2, n_add4 }, { n_or1, n_or2, n_or4 }, { n_adc1, n_adc2, n_adc4 }, { n_sbb1, n_sbb2, n_sbb4 },
        { n_and1, n_and2, n_and4 }, { n_sub1, n_sub2, n_sub4 }, { n_xor1, n_xor2, n_xor4 }, { n_cmp1, n_cmp2, n_cmp4 } };
    static const char *alu_name[8] = { "ADD", "OR", "ADC", "SBB", "AND", "SUB", "XOR", "CMP" };
    static const natsh sh_n[8][3] = {
        { s_rol1, s_rol2, s_rol4 }, { s_ror1, s_ror2, s_ror4 }, { s_rcl1, s_rcl2, s_rcl4 }, { s_rcr1, s_rcr2, s_rcr4 },
        { s_shl1, s_shl2, s_shl4 }, { s_shr1, s_shr2, s_shr4 }, { s_shl1, s_shl2, s_shl4 }, { s_sar1, s_sar2, s_sar4 } };
    static const char *sh_name[8] = { "ROL", "ROR", "RCL", "RCR", "SHL", "SHR", "SAL", "SAR" };
    for (int it = 0; it < iters; it++) {
        uint32_t a = rnd(), b = rnd();
        unsigned cin = (unsigned)(rnd() & 1);
        for (int wi = 0; wi < 3; wi++) {
            int w = 1 << wi;
            for (int op = 0; op < 8; op++) {
                uint32_t ef, exp = alu_n[op][wi](a, b, cin, &ef);
                c->cf = (uint8_t)cin;
                uint32_t got = w == 1 ? x86_alu8(c, op, (uint8_t)a, (uint8_t)b) : w == 2 ? x86_alu16(c, op, (uint16_t)a, (uint16_t)b) : x86_alu32(c, op, a, b);
                uint32_t mask = (op == 1 || op == 4 || op == 6) ? (ALL & ~AF) : ALL;   /* AF undefined for logic ops */
                check(alu_name[op], w, a, b, cin, got, exp, x86_get_flags(c), ef, mask);
            }
            for (int op = 0; op < 8; op++) {
                unsigned n = b & 31;
                if (it & 1) n &= 3;
                uint32_t ef, exp = sh_n[op][wi](a, n, cin, &ef);
                memset(c, 0, sizeof *c);
                c->cf = (uint8_t)cin;
                uint32_t pre = x86_get_flags(c);
                uint32_t got = w == 1 ? x86_shift8(c, op, (uint8_t)a, n) : w == 2 ? x86_shift16(c, op, (uint16_t)a, n) : x86_shift32(c, op, a, n);
                uint32_t gf = x86_get_flags(c);
                uint32_t mask;
                if (n == 0) mask = ALL;                                   /* nothing changes */
                else if (op <= 3) mask = CF | (n == 1 ? OF : 0);          /* rotates: CF (+OF for 1) */
                else mask = (ALL & ~AF) & ~(n == 1 ? 0 : OF);             /* shifts: AF undefined, OF only for 1 */
                if (op <= 3 && n) {   /* rotate count of 0 after masking modulo leaves flags alone */
                    unsigned eff = (op <= 1) ? n % (w * 8) : n % (w * 8 + 1);
                    if (!eff && op >= 2) mask = ALL;
                }
                if (op >= 4 && n >= (unsigned)w * 8 && w < 4) mask &= ~CF;  /* CF undefined when count >= width (8/16) */
                (void)pre;
                check(sh_name[op], w, a, n, cin, got, exp, gf, ef, mask);
            }
        }
    }
    /* multiply / divide / double shifts */
    for (int it = 0; it < iters; it++) {
        uint32_t a = rnd(), b = rnd(), d = rnd();
        /* MUL/IMUL 16: DX:AX = AX * src */
        {
            uint16_t ax = (uint16_t)a, dx; uint64_t f = 0;
            uint16_t s = (uint16_t)b;
            __asm__ volatile("push %[f]\n\tpopfq\n\tmulw %[s]\n\tpushfq\n\tpop %[f]" : "+a"(ax), "=d"(dx), [f] "+r"(f) : [s] "r"(s) : "cc");
            memset(c, 0, sizeof *c); c->r[0].w = (uint16_t)a;
            x86_mul16(c, s);
            check("MUL16", 4, a, b, 0, ((uint32_t)c->r[2].w << 16) | c->r[0].w, ((uint32_t)dx << 16) | ax, x86_get_flags(c), (uint32_t)f, CF | OF);
        }
        {
            uint16_t ax = (uint16_t)a, dx; uint64_t f = 0;
            uint16_t s = (uint16_t)b;
            __asm__ volatile("push %[f]\n\tpopfq\n\timulw %[s]\n\tpushfq\n\tpop %[f]" : "+a"(ax), "=d"(dx), [f] "+r"(f) : [s] "r"(s) : "cc");
            memset(c, 0, sizeof *c); c->r[0].w = (uint16_t)a;
            x86_imul16(c, s);
            check("IMUL16", 4, a, b, 0, ((uint32_t)c->r[2].w << 16) | c->r[0].w, ((uint32_t)dx << 16) | ax, x86_get_flags(c), (uint32_t)f, CF | OF);
        }
        {
            uint32_t eax = a, edx; uint64_t f = 0;
            __asm__ volatile("push %[f]\n\tpopfq\n\tmull %[s]\n\tpushfq\n\tpop %[f]" : "+a"(eax), "=d"(edx), [f] "+r"(f) : [s] "r"(b) : "cc");
            memset(c, 0, sizeof *c); c->r[0].e = a;
            x86_mul32(c, b);
            check("MUL32lo", 4, a, b, 0, c->r[0].e, eax, x86_get_flags(c), (uint32_t)f, CF | OF);
            check("MUL32hi", 4, a, b, 0, c->r[2].e, edx, 0, 0, 0);
        }
        {   /* DIV 16: DX:AX / src (only when no overflow) */
            uint16_t s = (uint16_t)(b | 1), hi = (uint16_t)(d % s);
            uint16_t ax = (uint16_t)a, dx = hi;
            __asm__ volatile("divw %[s]" : "+a"(ax), "+d"(dx) : [s] "r"(s) : "cc");
            memset(c, 0, sizeof *c); c->r[0].w = (uint16_t)a; c->r[2].w = hi;
            x86_div16(c, s);
            check("DIV16", 4, a, s, 0, ((uint32_t)c->r[2].w << 16) | c->r[0].w, ((uint32_t)dx << 16) | ax, 0, 0, 0);
        }
        {   /* IDIV 16 with a small dividend so the quotient fits */
            int16_t s = (int16_t)(b | 1); if (s == -1) s = 3;
            int32_t n = (int16_t)a;
            uint16_t ax = (uint16_t)n, dx = (uint16_t)((uint32_t)n >> 16);
            __asm__ volatile("idivw %[s]" : "+a"(ax), "+d"(dx) : [s] "r"(s) : "cc");
            memset(c, 0, sizeof *c); c->r[0].w = (uint16_t)n; c->r[2].w = (uint16_t)((uint32_t)n >> 16);
            x86_idiv16(c, (uint16_t)s);
            check("IDIV16", 4, a, (uint16_t)s, 0, ((uint32_t)c->r[2].w << 16) | c->r[0].w, ((uint32_t)dx << 16) | ax, 0, 0, 0);
        }
        {   /* SHLD / SHRD 16 and 32 with count 1..15 */
            unsigned n = (b & 15) ? (b & 15) : 1;
            uint16_t x = (uint16_t)a, y = (uint16_t)d; uint64_t f = 0; uint8_t cl = (uint8_t)n;
            __asm__ volatile("push %[f]\n\tpopfq\n\tshldw %%cl, %[y], %[x]\n\tpushfq\n\tpop %[f]" : [x] "+r"(x), [f] "+r"(f) : [y] "r"(y), "c"(cl) : "cc");
            memset(c, 0, sizeof *c);
            uint16_t g = x86_shld16(c, (uint16_t)a, (uint16_t)d, n, 0);
            check("SHLD16", 2, a, d, 0, g, x, x86_get_flags(c), (uint32_t)f, (CF | ZF | SF | PF) | (n == 1 ? OF : 0));
            x = (uint16_t)a; f = 0;
            __asm__ volatile("push %[f]\n\tpopfq\n\tshrdw %%cl, %[y], %[x]\n\tpushfq\n\tpop %[f]" : [x] "+r"(x), [f] "+r"(f) : [y] "r"(y), "c"(cl) : "cc");
            memset(c, 0, sizeof *c);
            g = x86_shld16(c, (uint16_t)a, (uint16_t)d, n, 1);
            check("SHRD16", 2, a, d, 0, g, x, x86_get_flags(c), (uint32_t)f, (CF | ZF | SF | PF) | (n == 1 ? OF : 0));
            unsigned n32 = (b & 31) ? (b & 31) : 1; uint8_t cl32 = (uint8_t)n32;
            uint32_t x32 = a; f = 0;
            __asm__ volatile("push %[f]\n\tpopfq\n\tshrdl %%cl, %[y], %[x]\n\tpushfq\n\tpop %[f]" : [x] "+r"(x32), [f] "+r"(f) : [y] "r"(d), "c"(cl32) : "cc");
            memset(c, 0, sizeof *c);
            uint32_t g32 = x86_shld32(c, a, d, n32, 1);
            check("SHRD32", 4, a, d, 0, g32, x32, x86_get_flags(c), (uint32_t)f, (CF | ZF | SF | PF) | (n32 == 1 ? OF : 0));
        }
    }
    printf("%s: %d failures in %d iterations\n", fails ? "FAILED" : "ok", fails, iters);
    return fails ? 1 : 0;
}
