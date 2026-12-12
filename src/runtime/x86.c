/* x86 runtime core: non-inline instruction semantics, the run loop and host <-> game calls. */
#include "x86.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void (*x86_fatal_hook)(const char *report);
uint16_t x86_return_sel;

/* recent far transfers, for crash reports */
int x86_no_fast;
static uint32_t recent[64];
static unsigned recent_pos;
static int call_depth;

void x86_note_transfer(X86 *c) { recent[recent_pos++ & 63] = ((uint32_t)c->sreg[X86_CS] << 16) | c->ip; }

/* ---------------------------------------------------------------- ALU by index */
uint8_t x86_alu8(X86 *c, int op, uint8_t a, uint8_t b) {
    switch (op) {
    case 0: return add8(c, a, b, 0);
    case 1: return or8(c, a, b);
    case 2: return add8(c, a, b, c->cf);
    case 3: return sub8(c, a, b, c->cf);
    case 4: return and8(c, a, b);
    case 5: return sub8(c, a, b, 0);
    case 6: return xor8(c, a, b);
    default: sub8(c, a, b, 0); return a;
    }
}
uint16_t x86_alu16(X86 *c, int op, uint16_t a, uint16_t b) {
    switch (op) {
    case 0: return add16(c, a, b, 0);
    case 1: return or16(c, a, b);
    case 2: return add16(c, a, b, c->cf);
    case 3: return sub16(c, a, b, c->cf);
    case 4: return and16(c, a, b);
    case 5: return sub16(c, a, b, 0);
    case 6: return xor16(c, a, b);
    default: sub16(c, a, b, 0); return a;
    }
}
uint32_t x86_alu32(X86 *c, int op, uint32_t a, uint32_t b) {
    switch (op) {
    case 0: return add32(c, a, b, 0);
    case 1: return or32(c, a, b);
    case 2: return add32(c, a, b, c->cf);
    case 3: return sub32(c, a, b, c->cf);
    case 4: return and32(c, a, b);
    case 5: return sub32(c, a, b, 0);
    case 6: return xor32(c, a, b);
    default: sub32(c, a, b, 0); return a;
    }
}

/* ---------------------------------------------------------------- shifts (count masked to 5 bits, 286+) */
#define X86_SHIFT(W, T, SZP)                                                                         \
    T x86_shift##W(X86 *c, int op, T v, unsigned n) {                                                \
        n &= 31;                                                                                     \
        if (!n) return v;                                                                            \
        uint64_t r = v; const unsigned top = W - 1; const uint64_t mask = (W == 32) ? 0xFFFFFFFFull : ((1ull << W) - 1); \
        if (op == SH_ROL || op == SH_ROR) {                                                          \
            unsigned k = n % W;                                                                      \
            if (op == SH_ROL) { if (k) r = ((r << k) | (r >> (W - k))) & mask; c->cf = r & 1; c->of = (uint8_t)(((r >> top) ^ r) & 1); } \
            else { if (k) r = ((r >> k) | (r << (W - k))) & mask; c->cf = (r >> top) & 1; c->of = (uint8_t)(((r >> top) ^ (r >> (top - 1))) & 1); } \
            return (T)r;                                                                             \
        }                                                                                            \
        if (op == SH_RCL || op == SH_RCR) {                                                          \
            unsigned k = n % (W + 1);                                                                \
            if (!k) return v;                                                                        \
            for (unsigned i = 0; i < k; i++) {                                                       \
                unsigned o = c->cf;                                                                  \
                if (op == SH_RCL) { c->cf = (r >> top) & 1; r = ((r << 1) | o) & mask; }             \
                else { c->cf = r & 1; r = (r >> 1) | ((uint64_t)o << top); }                         \
            }                                                                                        \
            if (op == SH_RCL) c->of = (uint8_t)(((r >> top) & 1) ^ c->cf);                           \
            else c->of = (uint8_t)(((r >> top) ^ (r >> (top - 1))) & 1);                             \
            return (T)r;                                                                             \
        }                                                                                            \
        switch (op) {                                                                                \
        case SH_SHL: case SH_SAL:                                                                    \
            c->cf = n <= W ? (uint8_t)((r >> (W - n)) & 1) : 0; r = n < W ? (r << n) & mask : 0;      \
            c->of = (uint8_t)(((r >> top) & 1) ^ c->cf); break;                                       \
        case SH_SHR:                                                                                 \
            c->cf = n <= W ? (uint8_t)((r >> (n - 1)) & 1) : 0; c->of = (uint8_t)((v >> top) & 1);    \
            r = n < W ? r >> n : 0; break;                                                           \
        default: { /* SAR */                                                                         \
            int64_t s = (W == 8) ? (int8_t)v : (W == 16) ? (int16_t)v : (int64_t)(int32_t)v;         \
            unsigned k = n < W ? n : W;                                                              \
            c->cf = (uint8_t)((s >> (k - 1)) & 1); s >>= (k < W ? k : W - 1); if (k == W) s = s < 0 ? -1 : 0; \
            r = (uint64_t)s & mask; c->of = 0; break; }                                              \
        }                                                                                            \
        SZP(c, (T)r); c->af = 0; return (T)r;                                                        \
    }
X86_SHIFT(8, uint8_t, szp8)
X86_SHIFT(16, uint16_t, szp16)
X86_SHIFT(32, uint32_t, szp32)

uint16_t x86_shld16(X86 *c, uint16_t d, uint16_t s, unsigned n, int right) {
    n &= 31;
    if (!n) return d;
    uint32_t r;
    if (!right) {
        uint32_t x = ((uint32_t)d << 16) | s;
        if (n > 16) x = ((uint32_t)s << 16) | d, n -= 16;  /* undefined on hardware; behave like 386 */
        r = (uint16_t)(x >> (16 - n)); c->cf = (uint8_t)((x >> (32 - n)) & 1);
    } else {
        uint32_t x = ((uint32_t)s << 16) | d;
        r = (uint16_t)(x >> n); c->cf = (uint8_t)((x >> (n - 1)) & 1);
    }
    c->of = (uint8_t)(((r ^ d) >> 15) & 1); szp16(c, (uint16_t)r);
    return (uint16_t)r;
}
uint32_t x86_shld32(X86 *c, uint32_t d, uint32_t s, unsigned n, int right) {
    n &= 31;
    if (!n) return d;
    uint64_t r;
    if (!right) {
        uint64_t x = ((uint64_t)d << 32) | s;
        r = (uint32_t)(x >> (32 - n)); c->cf = (uint8_t)((x >> (64 - n)) & 1);
    } else {
        uint64_t x = ((uint64_t)s << 32) | d;
        r = (uint32_t)(x >> n); c->cf = (uint8_t)((x >> (n - 1)) & 1);
    }
    c->of = (uint8_t)((((uint32_t)r ^ d) >> 31) & 1); szp32(c, (uint32_t)r);
    return (uint32_t)r;
}

/* ---------------------------------------------------------------- mul / div */
#define AL_ c->r[X86_AX].b.l
#define AH_ c->r[X86_AX].b.h
void x86_mul8(X86 *c, uint8_t v) { AX_ = (uint16_t)(AL_ * v); c->cf = c->of = AH_ != 0; }
void x86_imul8(X86 *c, uint8_t v) { int16_t r = (int16_t)((int8_t)AL_ * (int8_t)v); AX_ = (uint16_t)r; c->cf = c->of = r != (int8_t)r; }
void x86_mul16(X86 *c, uint16_t v) { uint32_t r = (uint32_t)AX_ * v; AX_ = (uint16_t)r; DX_ = (uint16_t)(r >> 16); c->cf = c->of = DX_ != 0; }
void x86_imul16(X86 *c, uint16_t v) {
    int32_t r = (int32_t)(int16_t)AX_ * (int16_t)v; AX_ = (uint16_t)r; DX_ = (uint16_t)((uint32_t)r >> 16); c->cf = c->of = r != (int16_t)r;
}
void x86_mul32(X86 *c, uint32_t v) {
    uint64_t r = (uint64_t)c->r[X86_AX].e * v; c->r[X86_AX].e = (uint32_t)r; c->r[X86_DX].e = (uint32_t)(r >> 32);
    c->cf = c->of = (r >> 32) != 0;
}
void x86_imul32(X86 *c, uint32_t v) {
    int64_t r = (int64_t)(int32_t)c->r[X86_AX].e * (int32_t)v; c->r[X86_AX].e = (uint32_t)r; c->r[X86_DX].e = (uint32_t)((uint64_t)r >> 32);
    c->cf = c->of = r != (int32_t)r;
}
uint16_t x86_imul16x(X86 *c, uint16_t a, uint16_t b) { int32_t r = (int32_t)(int16_t)a * (int16_t)b; c->cf = c->of = r != (int16_t)r; return (uint16_t)r; }
uint32_t x86_imul32x(X86 *c, uint32_t a, uint32_t b) { int64_t r = (int64_t)(int32_t)a * (int32_t)b; c->cf = c->of = r != (int32_t)r; return (uint32_t)r; }
bool x86_div8(X86 *c, uint8_t v) {
    if (!v) return false;
    unsigned q = AX_ / v; if (q > 0xFF) return false;
    AH_ = (uint8_t)(AX_ % v); AL_ = (uint8_t)q; return true;
}
bool x86_idiv8(X86 *c, uint8_t v) {
    if (!v) return false;
    int n = (int16_t)AX_, d = (int8_t)v, q = n / d;
    if (q > 127 || q < -128) return false;
    AH_ = (uint8_t)(n % d); AL_ = (uint8_t)q; return true;
}
bool x86_div16(X86 *c, uint16_t v) {
    if (!v) return false;
    uint32_t n = ((uint32_t)DX_ << 16) | AX_, q = n / v; if (q > 0xFFFF) return false;
    DX_ = (uint16_t)(n % v); AX_ = (uint16_t)q; return true;
}
bool x86_idiv16(X86 *c, uint16_t v) {
    if (!v) return false;
    int32_t n = (int32_t)(((uint32_t)DX_ << 16) | AX_), d = (int16_t)v;
    if (n == INT32_MIN && d == -1) return false;
    int32_t q = n / d;
    if (q > 32767 || q < -32768) return false;
    DX_ = (uint16_t)(n % d); AX_ = (uint16_t)q; return true;
}
bool x86_div32(X86 *c, uint32_t v) {
    if (!v) return false;
    uint64_t n = ((uint64_t)c->r[X86_DX].e << 32) | c->r[X86_AX].e, q = n / v; if (q > 0xFFFFFFFFull) return false;
    c->r[X86_DX].e = (uint32_t)(n % v); c->r[X86_AX].e = (uint32_t)q; return true;
}
bool x86_idiv32(X86 *c, uint32_t v) {
    if (!v) return false;
    int64_t n = (int64_t)(((uint64_t)c->r[X86_DX].e << 32) | c->r[X86_AX].e), d = (int32_t)v;
    if (n == INT64_MIN && d == -1) return false;
    int64_t q = n / d;
    if (q > INT32_MAX || q < INT32_MIN) return false;
    c->r[X86_DX].e = (uint32_t)(n % d); c->r[X86_AX].e = (uint32_t)q; return true;
}

/* ---------------------------------------------------------------- BCD */
void x86_daa(X86 *c) {
    uint8_t old = AL_; unsigned ocf = c->cf;
    if ((AL_ & 0xF) > 9 || c->af) { c->cf = (uint8_t)(ocf | (AL_ > 0xF9)); AL_ += 6; c->af = 1; } else c->af = 0;
    if (old > 0x99 || ocf) { AL_ += 0x60; c->cf = 1; } else c->cf = 0;
    szp8(c, AL_);
}
void x86_das(X86 *c) {
    uint8_t old = AL_; unsigned ocf = c->cf;
    if ((AL_ & 0xF) > 9 || c->af) { c->cf = (uint8_t)(ocf | (AL_ < 6)); AL_ -= 6; c->af = 1; } else c->af = 0;
    if (old > 0x99 || ocf) { AL_ -= 0x60; c->cf = 1; } else c->cf = 0;
    szp8(c, AL_);
}
void x86_aaa(X86 *c) {
    if ((AL_ & 0xF) > 9 || c->af) { AX_ += 0x106; c->af = c->cf = 1; } else c->af = c->cf = 0;
    AL_ &= 0xF;
}
void x86_aas(X86 *c) {
    if ((AL_ & 0xF) > 9 || c->af) { AX_ -= 6; AH_ -= 1; c->af = c->cf = 1; } else c->af = c->cf = 0;
    AL_ &= 0xF;
}
bool x86_aam(X86 *c, uint8_t base) {
    if (!base) return false;
    AH_ = AL_ / base; AL_ = AL_ % base; szp8(c, AL_); return true;
}
void x86_aad(X86 *c, uint8_t base) { AL_ = (uint8_t)(AL_ + AH_ * base); AH_ = 0; szp8(c, AL_); }

/* ---------------------------------------------------------------- strings */
extern int x86_no_fast;
static inline uint32_t sidx(X86 *c, int reg, int a32) { return a32 ? c->r[reg].e : c->r[reg].w; }
static inline void sadv(X86 *c, int reg, int a32, int d) {
    if (a32) c->r[reg].e += (uint32_t)d; else c->r[reg].w = (uint16_t)(c->r[reg].w + d);
}
static inline uint32_t scount(X86 *c, int a32) { return a32 ? c->r[X86_CX].e : c->r[X86_CX].w; }
static inline void sdec(X86 *c, int a32) { if (a32) c->r[X86_CX].e--; else c->r[X86_CX].w--; }

static inline uint32_t mrd(X86 *c, int s, uint32_t o, int w) { return w == 1 ? rd8(c, s, o) : w == 2 ? rd16(c, s, o) : rd32(c, s, o); }
static inline void mwr(X86 *c, int s, uint32_t o, uint32_t v, int w) {
    if (w == 1) wr8(c, s, o, (uint8_t)v); else if (w == 2) wr16(c, s, o, (uint16_t)v); else wr32(c, s, o, v);
}
static inline void cmpw(X86 *c, uint32_t a, uint32_t b, int w) {
    if (w == 1) sub8(c, (uint8_t)a, (uint8_t)b, 0); else if (w == 2) sub16(c, (uint16_t)a, (uint16_t)b, 0); else sub32(c, a, b, 0);
}

void x86_movs(X86 *c, int w, int seg, int rep, int a32) {
    int d = c->df ? -w : w;
    if (!rep) {
        mwr(c, X86_ES, sidx(c, X86_DI, a32), mrd(c, seg, sidx(c, X86_SI, a32), w), w);
        sadv(c, X86_SI, a32, d); sadv(c, X86_DI, a32, d); return;
    }
    uint32_t n = scount(c, a32);
    /* fast path: byte/word/dword copy forward, no overlap hazard within the flat buffer */
    if (!c->df && n && !x86_no_fast) {
        uint32_t s = x86_lin(c, seg, sidx(c, X86_SI, a32)), t = x86_lin(c, X86_ES, sidx(c, X86_DI, a32));
        uint64_t bytes = (uint64_t)n * w;
        if (bytes < X86_MEM_SIZE && s + bytes <= X86_MEM_SIZE && t + bytes <= X86_MEM_SIZE &&
            (t >= s + bytes || s >= t + bytes) && (a32 || (sidx(c, X86_SI, 0) + bytes <= 0x10000 && sidx(c, X86_DI, 0) + bytes <= 0x10000))) {
            if (x86_watch_len) x86_watch_check(c, t, (uint32_t)bytes);
            memcpy(c->mem + t, c->mem + s, (size_t)bytes);
            sadv(c, X86_SI, a32, (int)bytes); sadv(c, X86_DI, a32, (int)bytes);
            if (a32) c->r[X86_CX].e = 0; else c->r[X86_CX].w = 0;
            c->cycles -= (int32_t)(n / 4);
            return;
        }
    }
    while (scount(c, a32)) {
        mwr(c, X86_ES, sidx(c, X86_DI, a32), mrd(c, seg, sidx(c, X86_SI, a32), w), w);
        sadv(c, X86_SI, a32, d); sadv(c, X86_DI, a32, d); sdec(c, a32);
    }
}
void x86_stos(X86 *c, int w, int rep, int a32) {
    int d = c->df ? -w : w;
    uint32_t v = w == 1 ? c->r[X86_AX].b.l : w == 2 ? c->r[X86_AX].w : c->r[X86_AX].e;
    if (!rep) { mwr(c, X86_ES, sidx(c, X86_DI, a32), v, w); sadv(c, X86_DI, a32, d); return; }
    uint32_t n = scount(c, a32);
    if (!c->df && n && w == 1 && !x86_no_fast) {
        uint32_t t = x86_lin(c, X86_ES, sidx(c, X86_DI, a32));
        if (t + n <= X86_MEM_SIZE && (a32 || sidx(c, X86_DI, 0) + n <= 0x10000)) {
            if (x86_watch_len) x86_watch_check(c, t, n);
            memset(c->mem + t, (int)v, n);
            sadv(c, X86_DI, a32, (int)n);
            if (a32) c->r[X86_CX].e = 0; else c->r[X86_CX].w = 0;
            return;
        }
    }
    while (scount(c, a32)) { mwr(c, X86_ES, sidx(c, X86_DI, a32), v, w); sadv(c, X86_DI, a32, d); sdec(c, a32); }
}
void x86_lods(X86 *c, int w, int seg, int rep, int a32) {
    int d = c->df ? -w : w;
    do {
        if (rep && !scount(c, a32)) break;
        uint32_t v = mrd(c, seg, sidx(c, X86_SI, a32), w);
        if (w == 1) c->r[X86_AX].b.l = (uint8_t)v; else if (w == 2) c->r[X86_AX].w = (uint16_t)v; else c->r[X86_AX].e = v;
        sadv(c, X86_SI, a32, d);
        if (rep) sdec(c, a32);
    } while (rep);
}
void x86_cmps(X86 *c, int w, int seg, int rep, int a32) {
    int d = c->df ? -w : w;
    do {
        if (rep && !scount(c, a32)) break;
        uint32_t a = mrd(c, seg, sidx(c, X86_SI, a32), w), b = mrd(c, X86_ES, sidx(c, X86_DI, a32), w);
        cmpw(c, a, b, w);
        sadv(c, X86_SI, a32, d); sadv(c, X86_DI, a32, d);
        if (rep) { sdec(c, a32); if ((rep == 1 && !c->zf) || (rep == 2 && c->zf)) break; }
    } while (rep);
}
void x86_scas(X86 *c, int w, int rep, int a32) {
    int d = c->df ? -w : w;
    uint32_t a = w == 1 ? c->r[X86_AX].b.l : w == 2 ? c->r[X86_AX].w : c->r[X86_AX].e;
    do {
        if (rep && !scount(c, a32)) break;
        cmpw(c, a, mrd(c, X86_ES, sidx(c, X86_DI, a32), w), w);
        sadv(c, X86_DI, a32, d);
        if (rep) { sdec(c, a32); if ((rep == 1 && !c->zf) || (rep == 2 && c->zf)) break; }
    } while (rep);
}
void x86_enter(X86 *c, uint16_t size, uint8_t level) {
    level &= 31;
    push16(c, BP_);
    uint16_t fp = SP_;
    for (int i = 1; i < level; i++) { BP_ -= 2; push16(c, rd16(c, X86_SS, BP_)); }
    if (level) push16(c, fp);
    BP_ = fp; SP_ -= size;
}

/* ---------------------------------------------------------------- control */
void x86_far_jump(X86 *c, uint16_t sel, uint16_t ip) {
    x86_load_seg(c, X86_CS, sel);
    c->ip = ip;
    x86_note_transfer(c);
}

void x86_retf(X86 *c, unsigned argbytes) {
    uint16_t ip = pop16(c), cs = pop16(c);
    SP_ += (uint16_t)argbytes;
    x86_far_jump(c, cs, ip);
}

/* Run until the CS:IP pair (x86_return_sel : token) comes up, handling thunks on the way. */
static void run_until(X86 *c, uint16_t token) {
    for (;;) {
        if (c->stop) return;
        X86Desc *d = &c->ldt[c->sreg[X86_CS] >> 3];
        if (d->flags & DESC_THUNK) {
            if (c->sreg[X86_CS] == x86_return_sel) {
                if (c->ip == token) return;
                x86_fatal(c, "host return token %u reached while waiting for %u", c->ip, token);
            }
            c->thunk(c);
            continue;
        }
        x86_fn f = x86_entry(c);
        if (f) { c->tail_depth = 0; f(c); continue; }
        x86_interpret(c);
    }
}

void x86_call_far(X86 *c, uint16_t sel, uint16_t ip) {
    uint16_t scs = c->sreg[X86_CS], sip = c->ip;
    uint16_t token = (uint16_t)(++call_depth);
    push16(c, x86_return_sel);
    push16(c, token);
    x86_far_jump(c, sel, ip);
    run_until(c, token);
    call_depth--;
    x86_load_seg(c, X86_CS, scs);
    c->ip = sip;
}

void x86_run(X86 *c) { run_until(c, 0xFFFF); }

void x86_trace_dump(X86 *c, char *buf, int size) {
    int n = snprintf(buf, (size_t)size,
                     "CS:IP=%04X:%04X SS:SP=%04X:%04X DS=%04X ES=%04X\n"
                     "EAX=%08X EBX=%08X ECX=%08X EDX=%08X ESI=%08X EDI=%08X EBP=%08X\n"
                     "flags=%04X insns=%llu\nrecent far transfers (oldest first):\n",
                     c->sreg[X86_CS], c->ip, c->sreg[X86_SS], SP_, c->sreg[X86_DS], c->sreg[X86_ES],
                     c->r[0].e, c->r[3].e, c->r[1].e, c->r[2].e, c->r[6].e, c->r[7].e, c->r[5].e,
                     x86_get_flags(c), (unsigned long long)c->insns);
    for (unsigned i = 0; i < 64 && n < size - 16; i++) {
        uint32_t v = recent[(recent_pos + i) & 63];
        if (v) n += snprintf(buf + n, (size_t)(size - n), " %04X:%04X", v >> 16, v & 0xFFFF);
    }
    if (n < size - 2) { buf[n++] = '\n'; buf[n] = 0; }
}

void x86_fatal(X86 *c, const char *fmt, ...) {
    static char report[8192];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(report, sizeof report, fmt, ap);
    va_end(ap);
    if (n < 0) n = 0;
    if (n < (int)sizeof report - 2) { report[n++] = '\n'; report[n] = 0; }
    x86_trace_dump(c, report + n, (int)sizeof report - n);
    fputs(report, stderr);
    if (x86_fatal_hook) x86_fatal_hook(report);
    exit(1);
}

void x86_seg_fault(X86 *c, int s, uint16_t sel) {
    x86_fatal(c, "invalid selector %04X loaded into segment register %d", sel, s);
}

/* ---------------------------------------------------------------- write watchpoint (debugging) */
uint32_t x86_watch_len;
static uint16_t watch_sel;
static uint32_t watch_off;
static unsigned watch_hits;

/* HIPPO_WATCH=SEL:OFF:LEN (hex): log every write into that range of the selector's memory */
void x86_watch_setup(void) {
    extern int x86_no_fast; x86_no_fast = getenv("HIPPO_NOFAST") != NULL;
    const char *w = getenv("HIPPO_WATCH");
    unsigned s, o, l;
    if (w && sscanf(w, "%x:%x:%x", &s, &o, &l) == 3) { watch_sel = (uint16_t)s; watch_off = o; x86_watch_len = l; }
}

void x86_watch_check(X86 *c, uint32_t lin, uint32_t n) {
    uint32_t base = (c->ldt[watch_sel >> 3].base + watch_off) & X86_MEM_MASK;
    if (lin + n <= base || lin >= base + x86_watch_len) return;
    if (watch_hits++ < 400)
        fprintf(stderr, "[watch] %04X:%04X wrote +%X (insn %llu)\n", c->sreg[X86_CS], c->ip, lin - base, (unsigned long long)c->insns);
}
