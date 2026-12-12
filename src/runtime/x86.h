/* 16-bit protected-mode x86 CPU (286 + the 386 extensions Windows 3.1 programs use) for running
 * Windows 3.1 code. Shared by the interpreter and (later) recompiled code.
 *
 * Memory model: one flat host buffer (`mem`, X86_MEM_SIZE bytes). A Windows-style LDT maps each
 * selector to a base in that buffer and a limit. Segment register loads cache the base, so a
 * memory access is mem[(sbase[seg] + offset) & X86_MEM_MASK].
 *
 * Calls into the host: selectors marked DESC_THUNK do not hold code. When CS:IP lands on one, the
 * runtime calls the thunk handler with (selector, ip) instead of executing; the handler emulates
 * a Windows API function and returns like RETF n. The same mechanism ends host-initiated calls
 * into game code (x86_call_far).
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>

typedef struct X86 X86;
typedef void (*x86_fn)(X86 *c);

enum { X86_ES = 0, X86_CS = 1, X86_SS = 2, X86_DS = 3, X86_FS = 4, X86_GS = 5 };
enum { X86_AX, X86_CX, X86_DX, X86_BX, X86_SP, X86_BP, X86_SI, X86_DI };

#define X86_MEM_SIZE (64u << 20)
#define X86_MEM_MASK (X86_MEM_SIZE - 1)
#define X86_LDT_SIZE 8192

/* descriptor flags */
enum {
    DESC_PRESENT = 1, DESC_CODE = 2, DESC_DATA = 4, DESC_THUNK = 8, DESC_HUGE_HEAD = 16
};

typedef struct {
    uint32_t base, limit;      /* limit = last valid offset */
    uint16_t flags;
    uint16_t owner;            /* module index + 1 (0 = none) */
    uint16_t segnum;           /* NE segment number in the owner module, 0 = allocated block */
    uint16_t count;            /* huge block: number of 64 KB selectors starting here */
} X86Desc;

typedef union {
    uint32_t e;
    uint16_t w;
    struct { uint8_t l, h; } b;
} X86Reg;

struct X86 {
    X86Reg r[8];
    uint16_t sreg[6];
    uint32_t sbase[6];
    uint16_t ip;
    uint8_t cf, pf, af, zf, sf, of, df, ifl, tf, nt, iopl;
    /* x87 */
    double st[8];
    uint8_t ftop, ftag[8];          /* ftag: 0 valid, 3 empty */
    uint16_t fcw, fsw;
    /* machine */
    uint8_t *mem;
    X86Desc *ldt;
    void *host;
    void (*thunk)(X86 *c);          /* CS is a DESC_THUNK selector */
    void (*sync)(X86 *c);           /* called at sync points (timers, messages) */
    void (*int_handler)(X86 *c, int vec);   /* software interrupts (INT 21h etc.) */
    int32_t cycles;
    uint64_t insns;                 /* instructions interpreted */
    int stop;                       /* set by the host to unwind x86_run */
    uint32_t brk[4]; int nbrk;      /* debugging: CS:IP breakpoints (cs << 16 | ip) */
    void (*on_brk)(X86 *c);
    /* recompiled code: per selector index, an array (limit + 1 entries) of the C function that can
     * be entered at each offset (NULL = not an entry). NULL table = interpreter only. */
    x86_fn **code_tab;
    int xfer;                       /* set by an instruction that transferred control */
    int tail_depth;                 /* nested cross-function jumps in recompiled code (TinyCC) */
    uint64_t interp_insns;          /* instructions run by the interpreter (not recompiled code) */
};

/* 8-bit register index (AL CL DL BL AH CH DH BH) */
static inline uint8_t *x86_r8(X86 *c, int i) { return i < 4 ? &c->r[i].b.l : &c->r[i - 4].b.h; }

#define AX_ c->r[X86_AX].w
#define CX_ c->r[X86_CX].w
#define DX_ c->r[X86_DX].w
#define BX_ c->r[X86_BX].w
#define SP_ c->r[X86_SP].w
#define BP_ c->r[X86_BP].w
#define SI_ c->r[X86_SI].w
#define DI_ c->r[X86_DI].w

/* ---------------------------------------------------------------- selectors */
static inline unsigned x86_sel_index(uint16_t sel) { return sel >> 3; }
static inline uint16_t x86_index_sel(unsigned idx) { return (uint16_t)((idx << 3) | 7); }
static inline uint32_t x86_sel_base(X86 *c, uint16_t sel) { return c->ldt[sel >> 3].base; }
static inline void x86_load_seg(X86 *c, int s, uint16_t sel) {
    c->sreg[s] = sel;
    c->sbase[s] = c->ldt[sel >> 3].base;
}
void x86_seg_fault(X86 *c, int s, uint16_t sel);

/* ---------------------------------------------------------------- memory */
static inline uint8_t *x86_ptr(X86 *c, uint32_t lin) { return c->mem + (lin & X86_MEM_MASK); }
static inline uint32_t x86_lin(X86 *c, int s, uint32_t off) { return (c->sbase[s] + off) & X86_MEM_MASK; }
static inline uint8_t rd8(X86 *c, int s, uint32_t o) { return c->mem[x86_lin(c, s, o)]; }
static inline uint16_t rd16(X86 *c, int s, uint32_t o) {
    uint32_t a = x86_lin(c, s, o); return (uint16_t)(c->mem[a] | (c->mem[(a + 1) & X86_MEM_MASK] << 8));
}
static inline uint32_t rd32(X86 *c, int s, uint32_t o) {
    return rd16(c, s, o) | ((uint32_t)rd16(c, s, o + 2) << 16);
}
/* debugging write watchpoint (HIPPO_WATCH): x86_watch_len == 0 disables it */
extern uint32_t x86_watch_len;
void x86_watch_setup(void);
void x86_watch_check(X86 *c, uint32_t lin, uint32_t n);
#ifdef X86_GENERATED
#define X86_WATCH(c, a, n) ((void)0)        /* generated code imports no host data */
#else
#define X86_WATCH(c, a, n) do { if (x86_watch_len) x86_watch_check(c, a, n); } while (0)
#endif
static inline void wr8(X86 *c, int s, uint32_t o, uint8_t v) {
    uint32_t a = x86_lin(c, s, o);
    X86_WATCH(c, a, 1);
    c->mem[a] = v;
}
static inline void wr16(X86 *c, int s, uint32_t o, uint16_t v) {
    uint32_t a = x86_lin(c, s, o);
    X86_WATCH(c, a, 2);
    c->mem[a] = (uint8_t)v; c->mem[(a + 1) & X86_MEM_MASK] = (uint8_t)(v >> 8);
}
static inline void wr32(X86 *c, int s, uint32_t o, uint32_t v) { wr16(c, s, o, (uint16_t)v); wr16(c, s, o + 2, (uint16_t)(v >> 16)); }

/* linear helpers for the host (API layer) */
static inline uint16_t lrd16(X86 *c, uint32_t a) { return (uint16_t)(c->mem[a & X86_MEM_MASK] | (c->mem[(a + 1) & X86_MEM_MASK] << 8)); }
static inline uint32_t lrd32(X86 *c, uint32_t a) { return lrd16(c, a) | ((uint32_t)lrd16(c, a + 2) << 16); }
static inline void lwr16(X86 *c, uint32_t a, uint16_t v) { c->mem[a & X86_MEM_MASK] = (uint8_t)v; c->mem[(a + 1) & X86_MEM_MASK] = (uint8_t)(v >> 8); }
static inline void lwr32(X86 *c, uint32_t a, uint32_t v) { lwr16(c, a, (uint16_t)v); lwr16(c, a + 2, (uint16_t)(v >> 16)); }
/* far pointer (seg:off as a 32-bit value, segment in the high word) to linear */
static inline uint32_t x86_far(X86 *c, uint32_t segoff) {
    return (c->ldt[(segoff >> 19) & (X86_LDT_SIZE - 1)].base + (segoff & 0xFFFF)) & X86_MEM_MASK;
}
static inline void *x86_farptr(X86 *c, uint32_t segoff) { return c->mem + x86_far(c, segoff); }

static inline void push16(X86 *c, uint16_t v) { SP_ -= 2; wr16(c, X86_SS, SP_, v); }
static inline uint16_t pop16(X86 *c) { uint16_t v = rd16(c, X86_SS, SP_); SP_ += 2; return v; }
static inline void push32(X86 *c, uint32_t v) { SP_ -= 4; wr32(c, X86_SS, SP_, v); }
static inline uint32_t pop32(X86 *c) { uint32_t v = rd32(c, X86_SS, SP_); SP_ += 4; return v; }

/* ---------------------------------------------------------------- flags */
static inline uint32_t x86_get_flags(X86 *c) {
    return 0x0002u | c->cf | (c->pf << 2) | (c->af << 4) | (c->zf << 6) | (c->sf << 7) | (c->tf << 8) |
           (c->ifl << 9) | (c->df << 10) | (c->of << 11) | ((uint32_t)c->iopl << 12) | ((uint32_t)c->nt << 14);
}
static inline void x86_set_flags(X86 *c, uint32_t f) {
    c->cf = f & 1; c->pf = (f >> 2) & 1; c->af = (f >> 4) & 1; c->zf = (f >> 6) & 1; c->sf = (f >> 7) & 1;
    c->tf = (f >> 8) & 1; c->ifl = (f >> 9) & 1; c->df = (f >> 10) & 1; c->of = (f >> 11) & 1;
    c->iopl = (f >> 12) & 3; c->nt = (f >> 14) & 1;
}
static inline uint8_t x86_pf(uint8_t r) { return (uint8_t)(((0x6996u >> ((r ^ (r >> 4)) & 0xF)) & 1) ^ 1); }
static inline void szp8(X86 *c, uint8_t r) { c->zf = r == 0; c->sf = r >> 7; c->pf = x86_pf(r); }
static inline void szp16(X86 *c, uint16_t r) { c->zf = r == 0; c->sf = r >> 15; c->pf = x86_pf((uint8_t)r); }
static inline void szp32(X86 *c, uint32_t r) { c->zf = r == 0; c->sf = r >> 31; c->pf = x86_pf((uint8_t)r); }

/* ---------------------------------------------------------------- ALU (8/16/32) */
#define X86_ADDSUB(W, T, T2, SZP)                                                                   \
    static inline T add##W(X86 *c, T a, T b, unsigned ci) {                                         \
        T2 r = (T2)a + b + ci; T rr = (T)r;                                                         \
        c->cf = (uint8_t)((r >> W) & 1); c->of = (uint8_t)((((a ^ rr) & (b ^ rr)) >> (W - 1)) & 1);  \
        c->af = (uint8_t)(((a ^ b ^ rr) >> 4) & 1); SZP(c, rr); return rr;                          \
    }                                                                                               \
    static inline T sub##W(X86 *c, T a, T b, unsigned bi) {                                         \
        T2 r = (T2)a - b - bi; T rr = (T)r;                                                         \
        c->cf = (uint8_t)((r >> W) & 1); c->of = (uint8_t)((((a ^ b) & (a ^ rr)) >> (W - 1)) & 1);  \
        c->af = (uint8_t)(((a ^ b ^ rr) >> 4) & 1); SZP(c, rr); return rr;                          \
    }
X86_ADDSUB(8, uint8_t, uint32_t, szp8)
X86_ADDSUB(16, uint16_t, uint32_t, szp16)
X86_ADDSUB(32, uint32_t, uint64_t, szp32)

#define X86_LOGIC(name, op, T, szp)                                                                  \
    static inline T name(X86 *c, T a, T b) { T r = (T)(a op b); c->cf = 0; c->of = 0; c->af = 0; szp(c, r); return r; }
X86_LOGIC(and8, &, uint8_t, szp8)   X86_LOGIC(or8, |, uint8_t, szp8)   X86_LOGIC(xor8, ^, uint8_t, szp8)
X86_LOGIC(and16, &, uint16_t, szp16) X86_LOGIC(or16, |, uint16_t, szp16) X86_LOGIC(xor16, ^, uint16_t, szp16)
X86_LOGIC(and32, &, uint32_t, szp32) X86_LOGIC(or32, |, uint32_t, szp32) X86_LOGIC(xor32, ^, uint32_t, szp32)

static inline uint8_t inc8(X86 *c, uint8_t a) { uint8_t r = (uint8_t)(a + 1); c->of = r == 0x80; c->af = (r & 0xF) == 0; szp8(c, r); return r; }
static inline uint8_t dec8(X86 *c, uint8_t a) { uint8_t r = (uint8_t)(a - 1); c->of = r == 0x7F; c->af = (r & 0xF) == 0xF; szp8(c, r); return r; }
static inline uint16_t inc16(X86 *c, uint16_t a) { uint16_t r = (uint16_t)(a + 1); c->of = r == 0x8000; c->af = (r & 0xF) == 0; szp16(c, r); return r; }
static inline uint16_t dec16(X86 *c, uint16_t a) { uint16_t r = (uint16_t)(a - 1); c->of = r == 0x7FFF; c->af = (r & 0xF) == 0xF; szp16(c, r); return r; }
static inline uint32_t inc32(X86 *c, uint32_t a) { uint32_t r = a + 1; c->of = r == 0x80000000u; c->af = (r & 0xF) == 0; szp32(c, r); return r; }
static inline uint32_t dec32(X86 *c, uint32_t a) { uint32_t r = a - 1; c->of = r == 0x7FFFFFFFu; c->af = (r & 0xF) == 0xF; szp32(c, r); return r; }

/* ALU op by index (ADD OR ADC SBB AND SUB XOR CMP); returns result (CMP: unchanged a) */
uint8_t x86_alu8(X86 *c, int op, uint8_t a, uint8_t b);
uint16_t x86_alu16(X86 *c, int op, uint16_t a, uint16_t b);
uint32_t x86_alu32(X86 *c, int op, uint32_t a, uint32_t b);

enum { SH_ROL, SH_ROR, SH_RCL, SH_RCR, SH_SHL, SH_SHR, SH_SAL, SH_SAR };
uint8_t x86_shift8(X86 *c, int op, uint8_t v, unsigned n);
uint16_t x86_shift16(X86 *c, int op, uint16_t v, unsigned n);
uint32_t x86_shift32(X86 *c, int op, uint32_t v, unsigned n);
uint16_t x86_shld16(X86 *c, uint16_t d, uint16_t s, unsigned n, int right);
uint32_t x86_shld32(X86 *c, uint32_t d, uint32_t s, unsigned n, int right);

void x86_mul8(X86 *c, uint8_t v);   void x86_imul8(X86 *c, uint8_t v);
void x86_mul16(X86 *c, uint16_t v); void x86_imul16(X86 *c, uint16_t v);
void x86_mul32(X86 *c, uint32_t v); void x86_imul32(X86 *c, uint32_t v);
uint16_t x86_imul16x(X86 *c, uint16_t a, uint16_t b);
uint32_t x86_imul32x(X86 *c, uint32_t a, uint32_t b);
bool x86_div8(X86 *c, uint8_t v);   bool x86_idiv8(X86 *c, uint8_t v);
bool x86_div16(X86 *c, uint16_t v); bool x86_idiv16(X86 *c, uint16_t v);
bool x86_div32(X86 *c, uint32_t v); bool x86_idiv32(X86 *c, uint32_t v);
void x86_daa(X86 *c); void x86_das(X86 *c); void x86_aaa(X86 *c); void x86_aas(X86 *c);
bool x86_aam(X86 *c, uint8_t base); void x86_aad(X86 *c, uint8_t base);

/* condition code (0..15 as in Jcc) */
static inline int x86_cond(X86 *c, int cc) {
    int r;
    switch (cc >> 1) {
    case 0: r = c->of; break;
    case 1: r = c->cf; break;
    case 2: r = c->zf; break;
    case 3: r = c->cf | c->zf; break;
    case 4: r = c->sf; break;
    case 5: r = c->pf; break;
    case 6: r = c->sf != c->of; break;
    default: r = c->zf | (c->sf != c->of); break;
    }
    return r ^ (cc & 1);
}

/* string ops: w = operand bytes 1/2/4, seg = source segment, rep = 0 / 1 (REP/REPZ) / 2 (REPNZ),
 * a32 = 32-bit addressing (ESI/EDI/ECX) */
void x86_movs(X86 *c, int w, int seg, int rep, int a32);
void x86_cmps(X86 *c, int w, int seg, int rep, int a32);
void x86_stos(X86 *c, int w, int rep, int a32);
void x86_lods(X86 *c, int w, int seg, int rep, int a32);
void x86_scas(X86 *c, int w, int rep, int a32);
void x86_enter(X86 *c, uint16_t size, uint8_t level);

/* x87 */
void x87_init(X86 *c);
void x87_exec(X86 *c, uint8_t op, uint8_t modrm, int memseg, uint32_t ea);

/* ---------------------------------------------------------------- control */
void x86_run(X86 *c);                       /* run until c->stop */
/* Sync points: after an instruction that transfers control to game code (taken jump, call,
 * return, far transfer), both the interpreter and recompiled code run this check. Keeping them at
 * the same instructions makes the two produce identical results in deterministic tests. */
#define X86_SYNC_CYCLES 20000
static inline int x86_sync_check(X86 *c) {   /* returns 1 if the caller must stop running */
    if (c->cycles <= 0) {
        c->cycles += X86_SYNC_CYCLES;
        if (c->sync) c->sync(c);
        return c->stop;
    }
    return 0;
}
/* the recompiled function that can be entered at CS:IP, or NULL */
static inline x86_fn x86_entry(X86 *c) {
    x86_fn *t = c->code_tab ? c->code_tab[c->sreg[1] >> 3] : 0;
    return t && c->ip <= c->ldt[c->sreg[1] >> 3].limit ? t[c->ip] : 0;
}
int x86_step(X86 *c);                       /* interpret one instruction; 1 = reached a thunk */
void x86_interpret(X86 *c);                 /* interpret from CS:IP until a stop/thunk event */
void x86_far_jump(X86 *c, uint16_t sel, uint16_t ip);
void x86_note_transfer(X86 *c);             /* remember CS:IP for crash reports */
static inline bool x86_cs_is_thunk(X86 *c) { return (c->ldt[c->sreg[X86_CS] >> 3].flags & DESC_THUNK) != 0; }
/* Host -> game call (Pascal: caller pushed arguments already). Runs until the callee returns. */
void x86_call_far(X86 *c, uint16_t sel, uint16_t ip);
void x86_retf(X86 *c, unsigned argbytes);   /* used by thunk handlers */
void x86_fatal(X86 *c, const char *fmt, ...);
void x86_trace_dump(X86 *c, char *buf, int size);
void x86_interp_profile_dump(void);        /* HIPPO_INTERP_PROFILE report */
int x86_interp_profile_entry(int i, uint32_t *at, uint64_t *insns);   /* i < 4096 */
extern void (*x86_fatal_hook)(const char *report);
extern uint16_t x86_return_sel;             /* thunk selector used as host return address */
