/* x87 FPU on host doubles. Precision is 53 bits instead of 64; the game only uses the FPU for
 * angles, square roots and similar maths, where that difference doesn't show. */
#include "x86.h"
#include <math.h>
#include <string.h>

#define ST(i) c->st[(c->ftop + (i)) & 7]
#define C0 0x0100
#define C1 0x0200
#define C2 0x0400
#define C3 0x4000

void x87_init(X86 *c) {
    c->fcw = 0x037F; c->fsw = 0; c->ftop = 0;
    for (int i = 0; i < 8; i++) { c->ftag[i] = 3; c->st[i] = 0; }
}

static void sync_top(X86 *c) { c->fsw = (uint16_t)((c->fsw & ~0x3800) | ((c->ftop & 7) << 11)); }
static void fpush(X86 *c, double v) {
    c->ftop = (c->ftop - 1) & 7;
    c->st[c->ftop] = v; c->ftag[c->ftop] = 0; sync_top(c);
}
static double fpop(X86 *c) {
    double v = c->st[c->ftop];
    c->ftag[c->ftop] = 3; c->ftop = (c->ftop + 1) & 7; sync_top(c);
    return v;
}

static double round_cw(X86 *c, double v) {
    switch ((c->fcw >> 10) & 3) {
    case 0: return nearbyint(v);       /* host default: round to nearest even */
    case 1: return floor(v);
    case 2: return ceil(v);
    default: return trunc(v);
    }
}

static double ld80(X86 *c, int s, uint32_t ea) {
    uint64_t mant = (uint64_t)rd32(c, s, ea) | ((uint64_t)rd32(c, s, ea + 4) << 32);
    uint16_t se = rd16(c, s, ea + 8);
    int sign = se >> 15, exp = se & 0x7FFF;
    double v;
    if (exp == 0 && mant == 0) v = 0;
    else if (exp == 0x7FFF) v = (mant << 1) ? NAN : INFINITY;
    else v = ldexp((double)mant, exp - 16383 - 63);
    return sign ? -v : v;
}
static void st80(X86 *c, int s, uint32_t ea, double v) {
    uint16_t se = 0; uint64_t mant = 0;
    if (signbit(v)) { se = 0x8000; v = -v; }
    if (isnan(v)) { se |= 0x7FFF; mant = 0xC000000000000000ull; }
    else if (isinf(v)) { se |= 0x7FFF; mant = 0x8000000000000000ull; }
    else if (v != 0) {
        int e; double f = frexp(v, &e);          /* v = f * 2^e, 0.5 <= f < 1 */
        mant = (uint64_t)ldexp(f, 64);
        se |= (uint16_t)(e - 1 + 16383);
    }
    wr32(c, s, ea, (uint32_t)mant); wr32(c, s, ea + 4, (uint32_t)(mant >> 32)); wr16(c, s, ea + 8, se);
}
static float ldf(X86 *c, int s, uint32_t ea) { uint32_t u = rd32(c, s, ea); float f; memcpy(&f, &u, 4); return f; }
static double ldd(X86 *c, int s, uint32_t ea) {
    uint64_t u = (uint64_t)rd32(c, s, ea) | ((uint64_t)rd32(c, s, ea + 4) << 32); double d; memcpy(&d, &u, 8); return d;
}
static void stf(X86 *c, int s, uint32_t ea, double v) { float f = (float)v; uint32_t u; memcpy(&u, &f, 4); wr32(c, s, ea, u); }
static void std_(X86 *c, int s, uint32_t ea, double v) {
    uint64_t u; memcpy(&u, &v, 8); wr32(c, s, ea, (uint32_t)u); wr32(c, s, ea + 4, (uint32_t)(u >> 32));
}

static void compare(X86 *c, double a, double b) {
    c->fsw &= (uint16_t)~(C0 | C2 | C3);
    if (isnan(a) || isnan(b)) c->fsw |= C0 | C2 | C3;
    else if (a < b) c->fsw |= C0;
    else if (a == b) c->fsw |= C3;
}

static double arith(int op, double a, double b) {
    switch (op) {
    case 0: return a + b;
    case 1: return a * b;
    case 4: return a - b;
    case 5: return b - a;
    case 6: return a / b;
    default: return b / a;
    }
}

static int64_t to_int(X86 *c, double v, int64_t lo, int64_t hi) {
    double r = round_cw(c, v);
    if (isnan(r) || r < (double)lo || r > (double)hi) { c->fsw |= 1; return lo; }   /* invalid: integer indefinite */
    return (int64_t)r;
}

static void env_store(X86 *c, int s, uint32_t ea) {
    uint16_t tag = 0;
    for (int i = 0; i < 8; i++) tag |= (uint16_t)((c->ftag[i] & 3) << (2 * i));
    sync_top(c);
    wr16(c, s, ea, c->fcw); wr16(c, s, ea + 2, c->fsw); wr16(c, s, ea + 4, tag);
    for (int i = 6; i < 14; i += 2) wr16(c, s, ea + (uint32_t)i, 0);
}
static void env_load(X86 *c, int s, uint32_t ea) {
    c->fcw = rd16(c, s, ea); c->fsw = rd16(c, s, ea + 2);
    uint16_t tag = rd16(c, s, ea + 4);
    for (int i = 0; i < 8; i++) c->ftag[i] = (tag >> (2 * i)) & 3;
    c->ftop = (c->fsw >> 11) & 7;
}

void x87_exec(X86 *c, uint8_t op, uint8_t modrm, int s, uint32_t ea) {
    int lo = op & 7, reg = (modrm >> 3) & 7, rm = modrm & 7;
    if (s >= 0) {               /* memory forms */
        switch (lo) {
        case 0: { double v = ldf(c, s, ea); if (reg == 2 || reg == 3) { compare(c, ST(0), v); if (reg == 3) fpop(c); } else ST(0) = arith(reg, ST(0), v); return; }
        case 4: { double v = ldd(c, s, ea); if (reg == 2 || reg == 3) { compare(c, ST(0), v); if (reg == 3) fpop(c); } else ST(0) = arith(reg, ST(0), v); return; }
        case 2: { double v = (int32_t)rd32(c, s, ea); if (reg == 2 || reg == 3) { compare(c, ST(0), v); if (reg == 3) fpop(c); } else ST(0) = arith(reg, ST(0), v); return; }
        case 6: { double v = (int16_t)rd16(c, s, ea); if (reg == 2 || reg == 3) { compare(c, ST(0), v); if (reg == 3) fpop(c); } else ST(0) = arith(reg, ST(0), v); return; }
        case 1:
            switch (reg) {
            case 0: fpush(c, ldf(c, s, ea)); return;
            case 2: stf(c, s, ea, ST(0)); return;
            case 3: stf(c, s, ea, fpop(c)); return;
            case 4: env_load(c, s, ea); return;
            case 5: c->fcw = rd16(c, s, ea); return;
            case 6: env_store(c, s, ea); return;
            case 7: wr16(c, s, ea, c->fcw); return;
            }
            break;
        case 3:
            switch (reg) {
            case 0: fpush(c, (int32_t)rd32(c, s, ea)); return;
            case 2: wr32(c, s, ea, (uint32_t)to_int(c, ST(0), INT32_MIN, INT32_MAX)); return;
            case 3: wr32(c, s, ea, (uint32_t)to_int(c, fpop(c), INT32_MIN, INT32_MAX)); return;
            case 5: fpush(c, ld80(c, s, ea)); return;
            case 7: st80(c, s, ea, fpop(c)); return;
            }
            break;
        case 5:
            switch (reg) {
            case 0: fpush(c, ldd(c, s, ea)); return;
            case 2: std_(c, s, ea, ST(0)); return;
            case 3: std_(c, s, ea, fpop(c)); return;
            case 4:     /* FRSTOR */
                env_load(c, s, ea);
                for (int i = 0; i < 8; i++) ST(i) = ld80(c, s, ea + 14 + 10 * (uint32_t)i);
                return;
            case 6:     /* FSAVE */
                env_store(c, s, ea);
                for (int i = 0; i < 8; i++) st80(c, s, ea + 14 + 10 * (uint32_t)i, ST(i));
                x87_init(c);
                return;
            case 7: sync_top(c); wr16(c, s, ea, c->fsw); return;
            }
            break;
        case 7:
            switch (reg) {
            case 0: fpush(c, (int16_t)rd16(c, s, ea)); return;
            case 2: wr16(c, s, ea, (uint16_t)to_int(c, ST(0), INT16_MIN, INT16_MAX)); return;
            case 3: wr16(c, s, ea, (uint16_t)to_int(c, fpop(c), INT16_MIN, INT16_MAX)); return;
            case 5: { int64_t v = (int64_t)((uint64_t)rd32(c, s, ea) | ((uint64_t)rd32(c, s, ea + 4) << 32)); fpush(c, (double)v); return; }
            case 7: { int64_t v = to_int(c, fpop(c), INT64_MIN, INT64_MAX); wr32(c, s, ea, (uint32_t)v); wr32(c, s, ea + 4, (uint32_t)((uint64_t)v >> 32)); return; }
            }
            break;
        }
        x86_fatal(c, "unimplemented x87 memory op %02X /%d", op, reg);
        return;
    }
    /* register forms */
    switch (lo) {
    case 0:
        if (reg == 2 || reg == 3) { compare(c, ST(0), ST(rm)); if (reg == 3) fpop(c); }
        else ST(0) = arith(reg, ST(0), ST(rm));
        return;
    case 4:
        if (reg == 2 || reg == 3) { compare(c, ST(0), ST(rm)); if (reg == 3) fpop(c); return; }
        /* DC: ST(i) = ST(i) op ST(0); /4 is FSUBR, /5 FSUB, /6 FDIVR, /7 FDIV (swapped vs D8) */
        ST(rm) = arith(reg >= 4 ? reg ^ 1 : reg, ST(rm), ST(0));
        return;
    case 6:
        if (reg == 3 && rm == 1) { compare(c, ST(0), ST(1)); fpop(c); fpop(c); return; }   /* FCOMPP */
        if (reg == 2 || reg == 3) { compare(c, ST(0), ST(rm)); fpop(c); return; }
        ST(rm) = arith(reg >= 4 ? reg ^ 1 : reg, ST(rm), ST(0)); fpop(c);
        return;
    case 1:
        if (reg == 0) { double v = ST(rm); fpush(c, v); return; }
        if (reg == 1) { double t = ST(0); ST(0) = ST(rm); ST(rm) = t; return; }
        switch (modrm) {
        case 0xD0: return;
        case 0xE0: ST(0) = -ST(0); return;
        case 0xE1: ST(0) = fabs(ST(0)); return;
        case 0xE4: compare(c, ST(0), 0.0); return;
        case 0xE5: {
            double v = ST(0);
            c->fsw &= (uint16_t)~(C0 | C1 | C2 | C3);
            if (signbit(v)) c->fsw |= C1;
            if (c->ftag[c->ftop] == 3) c->fsw |= C0 | C3;
            else if (isnan(v)) c->fsw |= C0;
            else if (isinf(v)) c->fsw |= C0 | C2;
            else if (v == 0) c->fsw |= C3;
            else c->fsw |= C2;
            return;
        }
        case 0xE8: fpush(c, 1.0); return;
        case 0xE9: fpush(c, 3.321928094887362347870319429489); return;
        case 0xEA: fpush(c, 1.442695040888963407359924681001); return;
        case 0xEB: fpush(c, 3.141592653589793238462643383279); return;
        case 0xEC: fpush(c, 0.301029995663981195213738894724); return;
        case 0xED: fpush(c, 0.693147180559945309417232121458); return;
        case 0xEE: fpush(c, 0.0); return;
        case 0xF0: ST(0) = exp2(ST(0)) - 1; return;
        case 0xF1: { double x = ST(0); fpop(c); ST(0) = ST(0) * log2(x); return; }
        case 0xF2: ST(0) = tan(ST(0)); fpush(c, 1.0); c->fsw &= (uint16_t)~C2; return;
        case 0xF3: { double x = ST(0); fpop(c); ST(0) = atan2(ST(0), x); return; }
        case 0xF4: { double v = ST(0); int e; double f = frexp(v, &e); ST(0) = (double)(e - 1); fpush(c, f * 2); return; }
        case 0xF5: case 0xF8: {
            double q = ST(0) / ST(1);
            double r = (modrm == 0xF8) ? fmod(ST(0), ST(1)) : remainder(ST(0), ST(1));
            int64_t qi = (int64_t)(modrm == 0xF8 ? trunc(q) : nearbyint(q));
            ST(0) = r;
            c->fsw &= (uint16_t)~(C0 | C1 | C2 | C3);
            if (qi & 1) c->fsw |= C1;
            if (qi & 2) c->fsw |= C3;
            if (qi & 4) c->fsw |= C0;
            return;
        }
        case 0xF6: c->ftop = (c->ftop - 1) & 7; sync_top(c); return;
        case 0xF7: c->ftop = (c->ftop + 1) & 7; sync_top(c); return;
        case 0xF9: { double x = ST(0); fpop(c); ST(0) = ST(0) * log2(x + 1); return; }
        case 0xFA: ST(0) = sqrt(ST(0)); return;
        case 0xFB: { double x = ST(0); ST(0) = sin(x); fpush(c, cos(x)); c->fsw &= (uint16_t)~C2; return; }
        case 0xFC: ST(0) = round_cw(c, ST(0)); return;
        case 0xFD: ST(0) = ldexp(ST(0), (int)trunc(ST(1))); return;
        case 0xFE: ST(0) = sin(ST(0)); c->fsw &= (uint16_t)~C2; return;
        case 0xFF: ST(0) = cos(ST(0)); c->fsw &= (uint16_t)~C2; return;
        }
        break;
    case 2:
        if (modrm == 0xE9) { compare(c, ST(0), ST(1)); fpop(c); fpop(c); return; }
        break;
    case 3:
        if (modrm == 0xE2) { c->fsw &= 0x7F00; return; }
        if (modrm == 0xE3) { x87_init(c); return; }
        if (modrm == 0xE0 || modrm == 0xE1 || modrm == 0xE4) return;
        break;
    case 5:
        switch (reg) {
        case 0: c->ftag[(c->ftop + rm) & 7] = 3; return;
        case 2: ST(rm) = ST(0); return;
        case 3: ST(rm) = ST(0); fpop(c); return;
        case 4: compare(c, ST(0), ST(rm)); return;
        case 5: compare(c, ST(0), ST(rm)); fpop(c); return;
        }
        break;
    case 7:
        if (modrm == 0xE0) { sync_top(c); c->r[X86_AX].w = c->fsw; return; }
        break;
    }
    x86_fatal(c, "unimplemented x87 op %02X %02X", op, modrm);
}
