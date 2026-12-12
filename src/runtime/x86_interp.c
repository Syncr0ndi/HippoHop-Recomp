/* x86 interpreter for 16-bit protected-mode code (8086/286 + 386 extensions + x87 dispatch).
 *
 * Runs from CS:IP until a far transfer lands on a thunk selector (Windows API call or host
 * return), or c->stop is set. Used for all code before the recompiler exists, and later as the
 * fallback for code the code map doesn't cover.
 */
#include "x86.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>


typedef struct {
    int mod, reg, rm, mem, seg;
    uint32_t ea;
} MR;

typedef struct {
    int seg;        /* segment override or -1 */
    int rep;        /* 0, 1 = F3, 2 = F2 */
    int o32, a32;
} PFX;

static inline uint8_t f8(X86 *c) { uint8_t v = c->mem[(c->sbase[X86_CS] + c->ip) & X86_MEM_MASK]; c->ip++; return v; }
static inline uint16_t f16(X86 *c) { uint16_t v = f8(c); return (uint16_t)(v | (f8(c) << 8)); }
static inline uint32_t f32(X86 *c) { uint32_t v = f16(c); return v | ((uint32_t)f16(c) << 16); }

static void modrm(X86 *c, const PFX *p, MR *m) {
    uint8_t b = f8(c);
    m->mod = b >> 6; m->reg = (b >> 3) & 7; m->rm = b & 7;
    if (m->mod == 3) { m->mem = 0; return; }
    m->mem = 1;
    int dseg = X86_DS;
    uint32_t ea = 0;
    if (!p->a32) {
        switch (m->rm) {
        case 0: ea = BX_ + SI_; break;
        case 1: ea = BX_ + DI_; break;
        case 2: ea = BP_ + SI_; dseg = X86_SS; break;
        case 3: ea = BP_ + DI_; dseg = X86_SS; break;
        case 4: ea = SI_; break;
        case 5: ea = DI_; break;
        case 6: if (m->mod == 0) ea = f16(c); else { ea = BP_; dseg = X86_SS; } break;
        default: ea = BX_; break;
        }
        if (m->mod == 1) ea += (uint32_t)(int8_t)f8(c);
        else if (m->mod == 2) ea += f16(c);
        ea &= 0xFFFF;
    } else {
        if (m->rm == 4) {
            uint8_t sib = f8(c);
            int ss = sib >> 6, idx = (sib >> 3) & 7, base = sib & 7;
            if (base == 5 && m->mod == 0) ea = f32(c);
            else { ea = c->r[base].e; if (base == 4 || base == 5) dseg = X86_SS; }
            if (idx != 4) ea += c->r[idx].e << ss;
        } else if (m->rm == 5 && m->mod == 0) {
            ea = f32(c);
        } else {
            ea = c->r[m->rm].e;
            if (m->rm == 5) dseg = X86_SS;
        }
        if (m->mod == 1) ea += (uint32_t)(int8_t)f8(c);
        else if (m->mod == 2) ea += f32(c);
    }
    m->ea = ea;
    m->seg = p->seg >= 0 ? p->seg : dseg;
}

static inline uint32_t mrd_(X86 *c, int s, uint32_t o, int w) { return w == 1 ? rd8(c, s, o) : w == 2 ? rd16(c, s, o) : rd32(c, s, o); }
static inline void mwr_(X86 *c, int s, uint32_t o, uint32_t v, int w) {
    if (w == 1) wr8(c, s, o, (uint8_t)v); else if (w == 2) wr16(c, s, o, (uint16_t)v); else wr32(c, s, o, v);
}
static inline uint32_t reg_rd(X86 *c, int r, int w) { return w == 1 ? *x86_r8(c, r) : w == 2 ? c->r[r].w : c->r[r].e; }
static inline void reg_wr(X86 *c, int r, uint32_t v, int w) {
    if (w == 1) *x86_r8(c, r) = (uint8_t)v; else if (w == 2) c->r[r].w = (uint16_t)v; else c->r[r].e = v;
}
static inline uint32_t rm_rd(X86 *c, MR *m, int w) { return m->mem ? mrd_(c, m->seg, m->ea, w) : reg_rd(c, m->rm, w); }
static inline void rm_wr(X86 *c, MR *m, uint32_t v, int w) { if (m->mem) mwr_(c, m->seg, m->ea, v, w); else reg_wr(c, m->rm, v, w); }

static inline uint32_t alu(X86 *c, int op, uint32_t a, uint32_t b, int w) {
    return w == 1 ? x86_alu8(c, op, (uint8_t)a, (uint8_t)b) : w == 2 ? x86_alu16(c, op, (uint16_t)a, (uint16_t)b) : x86_alu32(c, op, a, b);
}
static inline uint32_t shf(X86 *c, int op, uint32_t v, unsigned n, int w) {
    return w == 1 ? x86_shift8(c, op, (uint8_t)v, n) : w == 2 ? x86_shift16(c, op, (uint16_t)v, n) : x86_shift32(c, op, v, n);
}
static inline uint32_t incw(X86 *c, uint32_t v, int w) { return w == 1 ? inc8(c, (uint8_t)v) : w == 2 ? inc16(c, (uint16_t)v) : inc32(c, v); }
static inline uint32_t decw(X86 *c, uint32_t v, int w) { return w == 1 ? dec8(c, (uint8_t)v) : w == 2 ? dec16(c, (uint16_t)v) : dec32(c, v); }
static inline void szpw(X86 *c, uint32_t v, int w) { if (w == 1) szp8(c, (uint8_t)v); else if (w == 2) szp16(c, (uint16_t)v); else szp32(c, v); }

static void load_seg_checked(X86 *c, int s, uint16_t sel) {
    if (sel > 3 && !(c->ldt[sel >> 3].flags & DESC_PRESENT)) x86_seg_fault(c, s, sel);
    x86_load_seg(c, s, sel);
}

static int far_to(X86 *c, uint16_t sel, uint16_t ip) {
    c->xfer = 1;
    if (sel <= 3 || !(c->ldt[sel >> 3].flags & DESC_PRESENT)) x86_fatal(c, "far transfer to invalid selector %04X:%04X", sel, ip);
    x86_far_jump(c, sel, ip);
    return x86_cs_is_thunk(c);
}

static void push_w(X86 *c, uint32_t v, int w) { if (w == 4) push32(c, v); else push16(c, (uint16_t)v); }
static uint32_t pop_w(X86 *c, int w) { return w == 4 ? pop32(c) : pop16(c); }

static void divide_error(X86 *c, uint16_t ip0) { c->ip = ip0; x86_fatal(c, "divide error"); }

/* bit test family on r/m with a bit offset; mem operand with a register offset addresses a bit string */
static void bitop(X86 *c, MR *m, int w, int32_t off, int isreg, int op) {
    uint32_t v;
    int bits = w * 8;
    if (m->mem && isreg) {
        int32_t k = off >> (bits == 16 ? 4 : 5);
        m->ea += (uint32_t)(k * w);
        if (!c->ifl) {} /* nothing */
        off &= bits - 1;
    } else off &= bits - 1;
    v = rm_rd(c, m, w);
    c->cf = (v >> off) & 1;
    switch (op) {
    case 1: rm_wr(c, m, v | (1u << off), w); break;
    case 2: rm_wr(c, m, v & ~(1u << off), w); break;
    case 3: rm_wr(c, m, v ^ (1u << off), w); break;
    default: break;
    }
}

/* Executes one instruction. Returns 1 when control reached a thunk selector. Sets c->xfer when
 * the instruction transferred control (taken jump, call, return, far transfer). */
static int step(X86 *c) {
    uint16_t ip0 = c->ip;
    PFX p = { -1, 0, 0, 0 };
    uint8_t op;
    MR m;
    for (;;) {
        op = f8(c);
        switch (op) {
        case 0x26: p.seg = X86_ES; continue;
        case 0x2E: p.seg = X86_CS; continue;
        case 0x36: p.seg = X86_SS; continue;
        case 0x3E: p.seg = X86_DS; continue;
        case 0x64: p.seg = X86_FS; continue;
        case 0x65: p.seg = X86_GS; continue;
        case 0x66: p.o32 = 1; continue;
        case 0x67: p.a32 = 1; continue;
        case 0xF0: continue;
        case 0xF2: p.rep = 2; continue;
        case 0xF3: p.rep = 1; continue;
        }
        break;
    }
    const int W = p.o32 ? 4 : 2;
    const int dseg = p.seg >= 0 ? p.seg : X86_DS;
    c->insns++;
    c->cycles -= 2;

    if (op < 0x40 && (op & 7) < 6) {
        int aop = op >> 3, f = op & 7, w = (f & 1) ? W : 1;
        if (f < 4) {
            modrm(c, &p, &m);
            uint32_t a, b, r;
            if (f < 2) { a = rm_rd(c, &m, w); b = reg_rd(c, m.reg, w); r = alu(c, aop, a, b, w); if (aop != 7) rm_wr(c, &m, r, w); }
            else { a = reg_rd(c, m.reg, w); b = rm_rd(c, &m, w); r = alu(c, aop, a, b, w); if (aop != 7) reg_wr(c, m.reg, r, w); }
        } else {
            uint32_t b = w == 1 ? f8(c) : w == 2 ? f16(c) : f32(c);
            uint32_t r = alu(c, aop, reg_rd(c, 0, w), b, w);
            if (aop != 7) reg_wr(c, 0, r, w);
        }
        return 0;
    }
    switch (op) {
    case 0x06: push16(c, c->sreg[X86_ES]); return 0;
    case 0x0E: push16(c, c->sreg[X86_CS]); return 0;
    case 0x16: push16(c, c->sreg[X86_SS]); return 0;
    case 0x1E: push16(c, c->sreg[X86_DS]); return 0;
    case 0x07: load_seg_checked(c, X86_ES, pop16(c)); return 0;
    case 0x17: load_seg_checked(c, X86_SS, pop16(c)); return 0;
    case 0x1F: load_seg_checked(c, X86_DS, pop16(c)); return 0;
    case 0x27: x86_daa(c); return 0;
    case 0x2F: x86_das(c); return 0;
    case 0x37: x86_aaa(c); return 0;
    case 0x3F: x86_aas(c); return 0;
    case 0x0F: goto ext;
    }
    if (op >= 0x40 && op < 0x60) {
        int r = op & 7;
        switch (op >> 3) {
        case 8: reg_wr(c, r, incw(c, reg_rd(c, r, W), W), W); break;
        case 9: reg_wr(c, r, decw(c, reg_rd(c, r, W), W), W); break;
        case 10: { uint32_t v = reg_rd(c, r, W); push_w(c, v, W); break; }   /* PUSH SP pushes the old value */
        default: { uint32_t v = pop_w(c, W); reg_wr(c, r, v, W); break; }
        }
        return 0;
    }
    if (op >= 0x70 && op <= 0x7F) {
        int8_t d = (int8_t)f8(c);
        if (x86_cond(c, op & 15)) { c->ip = (uint16_t)(c->ip + d); c->xfer = 1; }
        return 0;
    }
    switch (op) {
    case 0x60: {
        uint32_t sp = p.o32 ? c->r[X86_SP].e : SP_;
        for (int i = 0; i < 8; i++) push_w(c, i == 4 ? sp : reg_rd(c, i, W), W);
        return 0;
    }
    case 0x61:
        for (int i = 7; i >= 0; i--) { uint32_t v = pop_w(c, W); if (i != 4) reg_wr(c, i, v, W); }
        return 0;
    case 0x62: modrm(c, &p, &m); return 0;     /* BOUND: assume in range */
    case 0x63: modrm(c, &p, &m); c->zf = 0; return 0;   /* ARPL */
    case 0x68: push_w(c, W == 4 ? f32(c) : f16(c), W); return 0;
    case 0x6A: { int8_t v = (int8_t)f8(c); push_w(c, (uint32_t)(int32_t)v, W); return 0; }
    case 0x69: case 0x6B: {
        modrm(c, &p, &m);
        uint32_t a = rm_rd(c, &m, W);
        uint32_t b = op == 0x69 ? (W == 4 ? f32(c) : f16(c)) : (uint32_t)(int32_t)(int8_t)f8(c);
        reg_wr(c, m.reg, W == 4 ? x86_imul32x(c, a, b) : x86_imul16x(c, (uint16_t)a, (uint16_t)b), W);
        return 0;
    }
    case 0x6C: case 0x6D: case 0x6E: case 0x6F:
        x86_fatal(c, "string port I/O at %04X:%04X", c->sreg[X86_CS], ip0);
        return 0;
    case 0x80: case 0x81: case 0x82: case 0x83: {
        int w = (op & 1) ? W : 1;
        modrm(c, &p, &m);
        uint32_t a = rm_rd(c, &m, w);
        uint32_t b = op == 0x81 ? (W == 4 ? f32(c) : f16(c)) : op == 0x83 ? (uint32_t)(int32_t)(int8_t)f8(c) : f8(c);
        uint32_t r = alu(c, m.reg, a, b, w);
        if (m.reg != 7) rm_wr(c, &m, r, w);
        return 0;
    }
    case 0x84: case 0x85: {
        int w = (op & 1) ? W : 1;
        modrm(c, &p, &m);
        uint32_t r = rm_rd(c, &m, w) & reg_rd(c, m.reg, w);
        c->cf = c->of = c->af = 0; szpw(c, r, w);
        return 0;
    }
    case 0x86: case 0x87: {
        int w = (op & 1) ? W : 1;
        modrm(c, &p, &m);
        uint32_t a = rm_rd(c, &m, w), b = reg_rd(c, m.reg, w);
        rm_wr(c, &m, b, w); reg_wr(c, m.reg, a, w);
        return 0;
    }
    case 0x88: case 0x89: { int w = (op & 1) ? W : 1; modrm(c, &p, &m); rm_wr(c, &m, reg_rd(c, m.reg, w), w); return 0; }
    case 0x8A: case 0x8B: { int w = (op & 1) ? W : 1; modrm(c, &p, &m); reg_wr(c, m.reg, rm_rd(c, &m, w), w); return 0; }
    case 0x8C: modrm(c, &p, &m); rm_wr(c, &m, c->sreg[m.reg], m.mem ? 2 : W); return 0;
    case 0x8D: modrm(c, &p, &m); reg_wr(c, m.reg, m.ea, W); return 0;
    case 0x8E: modrm(c, &p, &m); load_seg_checked(c, m.reg, (uint16_t)rm_rd(c, &m, 2)); return 0;
    case 0x8F: {
        uint32_t v = pop_w(c, W);   /* SP is incremented before the address is computed */
        modrm(c, &p, &m); rm_wr(c, &m, v, W);
        return 0;
    }
    case 0x90: return 0;
    case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97: {
        uint32_t a = reg_rd(c, 0, W); reg_wr(c, 0, reg_rd(c, op & 7, W), W); reg_wr(c, op & 7, a, W);
        return 0;
    }
    case 0x98:
        if (W == 4) c->r[X86_AX].e = (uint32_t)(int32_t)(int16_t)AX_;
        else AX_ = (uint16_t)(int16_t)(int8_t)c->r[X86_AX].b.l;
        return 0;
    case 0x99:
        if (W == 4) c->r[X86_DX].e = (c->r[X86_AX].e & 0x80000000u) ? 0xFFFFFFFFu : 0;
        else DX_ = (AX_ & 0x8000) ? 0xFFFF : 0;
        return 0;
    case 0x9A: {
        uint16_t off = f16(c), sel = f16(c);
        push16(c, c->sreg[X86_CS]); push16(c, c->ip);
        return far_to(c, sel, off);
    }
    case 0x9B: return 0;
    case 0x9C: push_w(c, x86_get_flags(c), W); return 0;
    case 0x9D: { uint32_t f = pop_w(c, W); x86_set_flags(c, (x86_get_flags(c) & ~0x7FD5u) | (f & 0x7FD5u)); return 0; }
    case 0x9E: { uint8_t a = c->r[X86_AX].b.h; c->cf = a & 1; c->pf = (a >> 2) & 1; c->af = (a >> 4) & 1; c->zf = (a >> 6) & 1; c->sf = (a >> 7) & 1; return 0; }
    case 0x9F: c->r[X86_AX].b.h = (uint8_t)x86_get_flags(c); return 0;
    case 0xA0: case 0xA1: case 0xA2: case 0xA3: {
        int w = (op & 1) ? W : 1;
        uint32_t off = p.a32 ? f32(c) : f16(c);
        if (op < 0xA2) reg_wr(c, 0, mrd_(c, dseg, off, w), w);
        else mwr_(c, dseg, off, reg_rd(c, 0, w), w);
        return 0;
    }
    case 0xA4: case 0xA5: x86_movs(c, (op & 1) ? W : 1, dseg, p.rep ? 1 : 0, p.a32); return 0;
    case 0xA6: case 0xA7: x86_cmps(c, (op & 1) ? W : 1, dseg, p.rep, p.a32); return 0;
    case 0xA8: { uint8_t r = c->r[X86_AX].b.l & f8(c); c->cf = c->of = c->af = 0; szp8(c, r); return 0; }
    case 0xA9: { uint32_t r = reg_rd(c, 0, W) & (W == 4 ? f32(c) : f16(c)); c->cf = c->of = c->af = 0; szpw(c, r, W); return 0; }
    case 0xAA: case 0xAB: x86_stos(c, (op & 1) ? W : 1, p.rep ? 1 : 0, p.a32); return 0;
    case 0xAC: case 0xAD: x86_lods(c, (op & 1) ? W : 1, dseg, p.rep ? 1 : 0, p.a32); return 0;
    case 0xAE: case 0xAF: x86_scas(c, (op & 1) ? W : 1, p.rep, p.a32); return 0;
    }
    if (op >= 0xB0 && op <= 0xB7) { *x86_r8(c, op & 7) = f8(c); return 0; }
    if (op >= 0xB8 && op <= 0xBF) { reg_wr(c, op & 7, W == 4 ? f32(c) : f16(c), W); return 0; }
    switch (op) {
    case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3: {
        int w = (op & 1) ? W : 1;
        modrm(c, &p, &m);
        uint32_t v = rm_rd(c, &m, w);
        unsigned n = op < 0xD0 ? f8(c) : op < 0xD2 ? 1 : c->r[X86_CX].b.l;
        rm_wr(c, &m, shf(c, m.reg, v, n, w), w);
        return 0;
    }
    case 0xC2: { uint16_t n = f16(c); c->ip = pop16(c); SP_ += n; c->xfer = 1; return 0; }
    case 0xC3: c->ip = pop16(c); c->xfer = 1; return 0;
    case 0xC4: case 0xC5: {
        modrm(c, &p, &m);
        uint32_t off = mrd_(c, m.seg, m.ea, W);
        uint16_t sel = rd16(c, m.seg, m.ea + (uint32_t)W);
        load_seg_checked(c, op == 0xC4 ? X86_ES : X86_DS, sel);
        reg_wr(c, m.reg, off, W);
        return 0;
    }
    case 0xC6: case 0xC7: {
        int w = (op & 1) ? W : 1;
        modrm(c, &p, &m);
        uint32_t v = w == 1 ? f8(c) : w == 2 ? f16(c) : f32(c);
        rm_wr(c, &m, v, w);
        return 0;
    }
    case 0xC8: { uint16_t sz = f16(c); uint8_t lv = f8(c); x86_enter(c, sz, lv); return 0; }
    case 0xC9: SP_ = BP_; if (W == 4) c->r[X86_BP].e = pop32(c); else BP_ = pop16(c); return 0;
    case 0xCA: case 0xCB: {
        uint16_t n = op == 0xCA ? f16(c) : 0;
        uint16_t ip = pop16(c), cs = pop16(c);
        SP_ += n;
        return far_to(c, cs, ip);
    }
    case 0xCC: case 0xCD: case 0xCE: {
        int vec = op == 0xCC ? 3 : op == 0xCD ? f8(c) : 4;
        if (op == 0xCE && !c->of) return 0;
        if (!c->int_handler) x86_fatal(c, "INT %02X without handler", vec);
        c->int_handler(c, vec);
        return x86_cs_is_thunk(c);
    }
    case 0xCF: {
        uint16_t ip = pop16(c), cs = pop16(c), f = pop16(c);
        x86_set_flags(c, f);
        return far_to(c, cs, ip);
    }
    case 0xD4: if (!x86_aam(c, f8(c))) divide_error(c, ip0); return 0;
    case 0xD5: x86_aad(c, f8(c)); return 0;
    case 0xD6: c->r[X86_AX].b.l = c->cf ? 0xFF : 0; return 0;
    case 0xD7: c->r[X86_AX].b.l = rd8(c, dseg, (uint16_t)(BX_ + c->r[X86_AX].b.l)); return 0;
    case 0xD8: case 0xD9: case 0xDA: case 0xDB: case 0xDC: case 0xDD: case 0xDE: case 0xDF: {
        uint8_t mb = c->mem[(c->sbase[X86_CS] + c->ip) & X86_MEM_MASK];
        modrm(c, &p, &m);
        x87_exec(c, op, mb, m.mem ? m.seg : -1, m.ea);
        return 0;
    }
    case 0xE0: case 0xE1: case 0xE2: case 0xE3: {
        int8_t d = (int8_t)f8(c);
        int take;
        if (op == 0xE3) take = p.a32 ? c->r[X86_CX].e == 0 : CX_ == 0;
        else {
            uint32_t n;
            if (p.a32) n = --c->r[X86_CX].e; else n = --CX_;
            take = n != 0;
            if (op == 0xE0) take = take && !c->zf;
            if (op == 0xE1) take = take && c->zf;
        }
        if (take) { c->ip = (uint16_t)(c->ip + d); c->xfer = 1; }
        return 0;
    }
    case 0xE4: case 0xE5: case 0xEC: case 0xED: {
        if (op < 0xEC) f8(c);
        reg_wr(c, 0, 0xFFFFFFFFu, (op & 1) ? W : 1);   /* no hardware: floating bus */
        return 0;
    }
    case 0xE6: case 0xE7: case 0xEE: case 0xEF:
        if (op < 0xEE) f8(c);
        return 0;
    case 0xE8: {
        uint16_t d = W == 4 ? (uint16_t)f32(c) : f16(c);
        push16(c, c->ip); c->ip = (uint16_t)(c->ip + d); c->xfer = 1;
        return 0;
    }
    case 0xE9: { uint16_t d = W == 4 ? (uint16_t)f32(c) : f16(c); c->ip = (uint16_t)(c->ip + d); c->xfer = 1; return 0; }
    case 0xEA: { uint16_t off = f16(c), sel = f16(c); return far_to(c, sel, off); }
    case 0xEB: { int8_t d = (int8_t)f8(c); c->ip = (uint16_t)(c->ip + d); c->xfer = 1; return 0; }
    case 0xF4: x86_fatal(c, "HLT"); return 0;
    case 0xF5: c->cf ^= 1; return 0;
    case 0xF6: case 0xF7: {
        int w = (op & 1) ? W : 1;
        modrm(c, &p, &m);
        uint32_t v = rm_rd(c, &m, w);
        switch (m.reg) {
        case 0: case 1: {
            uint32_t b = w == 1 ? f8(c) : w == 2 ? f16(c) : f32(c);
            c->cf = c->of = c->af = 0; szpw(c, v & b, w); break;
        }
        case 2: rm_wr(c, &m, ~v, w); break;
        case 3: rm_wr(c, &m, alu(c, 5, 0, v, w), w); c->cf = v != 0; break;
        case 4: if (w == 1) x86_mul8(c, (uint8_t)v); else if (w == 2) x86_mul16(c, (uint16_t)v); else x86_mul32(c, v); break;
        case 5: if (w == 1) x86_imul8(c, (uint8_t)v); else if (w == 2) x86_imul16(c, (uint16_t)v); else x86_imul32(c, v); break;
        case 6: if (!(w == 1 ? x86_div8(c, (uint8_t)v) : w == 2 ? x86_div16(c, (uint16_t)v) : x86_div32(c, v))) divide_error(c, ip0); break;
        default: if (!(w == 1 ? x86_idiv8(c, (uint8_t)v) : w == 2 ? x86_idiv16(c, (uint16_t)v) : x86_idiv32(c, v))) divide_error(c, ip0); break;
        }
        return 0;
    }
    case 0xF8: c->cf = 0; return 0;
    case 0xF9: c->cf = 1; return 0;
    case 0xFA: c->ifl = 0; return 0;
    case 0xFB: c->ifl = 1; return 0;
    case 0xFC: c->df = 0; return 0;
    case 0xFD: c->df = 1; return 0;
    case 0xFE: case 0xFF: {
        int w = op == 0xFE ? 1 : W;
        modrm(c, &p, &m);
        switch (m.reg) {
        case 0: rm_wr(c, &m, incw(c, rm_rd(c, &m, w), w), w); return 0;
        case 1: rm_wr(c, &m, decw(c, rm_rd(c, &m, w), w), w); return 0;
        }
        if (op == 0xFE) break;
        switch (m.reg) {
        case 2: { uint16_t t = (uint16_t)rm_rd(c, &m, 2); push16(c, c->ip); c->ip = t; c->xfer = 1; return 0; }
        case 3: {
            uint16_t off = rd16(c, m.seg, m.ea), sel = rd16(c, m.seg, m.ea + 2);
            push16(c, c->sreg[X86_CS]); push16(c, c->ip);
            return far_to(c, sel, off);
        }
        case 4: c->ip = (uint16_t)rm_rd(c, &m, 2); c->xfer = 1; return 0;
        case 5: { uint16_t off = rd16(c, m.seg, m.ea), sel = rd16(c, m.seg, m.ea + 2); return far_to(c, sel, off); }
        case 6: push_w(c, rm_rd(c, &m, W), W); return 0;
        }
        break;
    }
    }
    c->ip = ip0;
    x86_fatal(c, "unimplemented opcode %02X at %04X:%04X", op, c->sreg[X86_CS], ip0);
    return 0;

ext: {
    uint8_t o2 = f8(c);
    if (o2 >= 0x80 && o2 <= 0x8F) {
        uint16_t d = W == 4 ? (uint16_t)f32(c) : f16(c);
        if (x86_cond(c, o2 & 15)) { c->ip = (uint16_t)(c->ip + d); c->xfer = 1; }
        return 0;
    }
    if (o2 >= 0x90 && o2 <= 0x9F) { modrm(c, &p, &m); rm_wr(c, &m, (uint32_t)x86_cond(c, o2 & 15), 1); return 0; }
    switch (o2) {
    case 0x00: {
        modrm(c, &p, &m);
        uint16_t sel = (uint16_t)rm_rd(c, &m, 2);
        switch (m.reg) {
        case 0: rm_wr(c, &m, 0, 2); return 0;          /* SLDT */
        case 1: rm_wr(c, &m, 0, 2); return 0;          /* STR */
        case 4: case 5:                                /* VERR / VERW */
            c->zf = sel > 3 && (c->ldt[sel >> 3].flags & DESC_PRESENT) && !(c->ldt[sel >> 3].flags & DESC_THUNK) &&
                    (m.reg == 4 || (c->ldt[sel >> 3].flags & DESC_DATA));
            return 0;
        }
        break;
    }
    case 0x01: modrm(c, &p, &m); if (m.reg == 4) { rm_wr(c, &m, 0xFFF1, 2); return 0; } break;   /* SMSW */
    case 0x02: case 0x03: {           /* LAR / LSL */
        modrm(c, &p, &m);
        uint16_t sel = (uint16_t)rm_rd(c, &m, 2);
        X86Desc *d = &c->ldt[sel >> 3];
        if (sel <= 3 || !(d->flags & DESC_PRESENT)) { c->zf = 0; return 0; }
        c->zf = 1;
        if (o2 == 0x03) reg_wr(c, m.reg, d->limit, W);
        else reg_wr(c, m.reg, (d->flags & DESC_CODE) ? 0xFA00u : 0xF200u, W);
        return 0;
    }
    case 0x06: return 0;
    case 0xA0: push16(c, c->sreg[X86_FS]); return 0;
    case 0xA1: load_seg_checked(c, X86_FS, pop16(c)); return 0;
    case 0xA8: push16(c, c->sreg[X86_GS]); return 0;
    case 0xA9: load_seg_checked(c, X86_GS, pop16(c)); return 0;
    case 0xA3: case 0xAB: case 0xB3: case 0xBB: {
        modrm(c, &p, &m);
        int32_t off = W == 4 ? (int32_t)c->r[m.reg].e : (int16_t)c->r[m.reg].w;
        bitop(c, &m, W, off, 1, o2 == 0xA3 ? 0 : o2 == 0xAB ? 1 : o2 == 0xB3 ? 2 : 3);
        return 0;
    }
    case 0xBA: {
        modrm(c, &p, &m);
        if (m.reg < 4) break;
        bitop(c, &m, W, f8(c), 0, m.reg - 4);
        return 0;
    }
    case 0xA4: case 0xA5: case 0xAC: case 0xAD: {
        modrm(c, &p, &m);
        uint32_t d = rm_rd(c, &m, W), s = reg_rd(c, m.reg, W);
        unsigned n = (o2 & 1) ? c->r[X86_CX].b.l : f8(c);
        int right = o2 >= 0xAC;
        rm_wr(c, &m, W == 4 ? x86_shld32(c, d, s, n, right) : x86_shld16(c, (uint16_t)d, (uint16_t)s, n, right), W);
        return 0;
    }
    case 0xAF: {
        modrm(c, &p, &m);
        uint32_t a = reg_rd(c, m.reg, W), b = rm_rd(c, &m, W);
        reg_wr(c, m.reg, W == 4 ? x86_imul32x(c, a, b) : x86_imul16x(c, (uint16_t)a, (uint16_t)b), W);
        return 0;
    }
    case 0xB0: case 0xB1: {
        int w = (o2 & 1) ? W : 1;
        modrm(c, &p, &m);
        uint32_t d = rm_rd(c, &m, w), a = reg_rd(c, 0, w);
        alu(c, 7, a, d, w);
        if (c->zf) rm_wr(c, &m, reg_rd(c, m.reg, w), w); else reg_wr(c, 0, d, w);
        return 0;
    }
    case 0xB2: case 0xB4: case 0xB5: {
        modrm(c, &p, &m);
        uint32_t off = mrd_(c, m.seg, m.ea, W);
        uint16_t sel = rd16(c, m.seg, m.ea + (uint32_t)W);
        load_seg_checked(c, o2 == 0xB2 ? X86_SS : o2 == 0xB4 ? X86_FS : X86_GS, sel);
        reg_wr(c, m.reg, off, W);
        return 0;
    }
    case 0xB6: case 0xB7: case 0xBE: case 0xBF: {
        modrm(c, &p, &m);
        int sw = (o2 & 1) ? 2 : 1;
        uint32_t v = rm_rd(c, &m, sw);
        if (o2 >= 0xBE) v = sw == 1 ? (uint32_t)(int32_t)(int8_t)v : (uint32_t)(int32_t)(int16_t)v;
        reg_wr(c, m.reg, v, W);
        return 0;
    }
    case 0xBC: case 0xBD: {
        modrm(c, &p, &m);
        uint32_t v = rm_rd(c, &m, W);
        if (!v) { c->zf = 1; return 0; }
        c->zf = 0;
        int i;
        if (o2 == 0xBC) { for (i = 0; !((v >> i) & 1); i++) {} }
        else { for (i = W * 8 - 1; !((v >> i) & 1); i--) {} }
        reg_wr(c, m.reg, (uint32_t)i, W);
        return 0;
    }
    case 0xC0: case 0xC1: {
        int w = (o2 & 1) ? W : 1;
        modrm(c, &p, &m);
        uint32_t d = rm_rd(c, &m, w), s = reg_rd(c, m.reg, w);
        rm_wr(c, &m, alu(c, 0, d, s, w), w);
        reg_wr(c, m.reg, d, w);
        return 0;
    }
    case 0xC8: case 0xC9: case 0xCA: case 0xCB: case 0xCC: case 0xCD: case 0xCE: case 0xCF: {
        uint32_t v = c->r[o2 & 7].e;
        c->r[o2 & 7].e = (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24);
        return 0;
    }
    }
    c->ip = ip0;
    x86_fatal(c, "unimplemented opcode 0F %02X at %04X:%04X", o2, c->sreg[X86_CS], ip0);
    return 0;
}
}

int x86_step(X86 *c) { c->xfer = 0; return step(c); }

/* ---------------------------------------------------------------- helpers for recompiled code */
void x86_lseg(X86 *c, int s, uint16_t sel) { load_seg_checked(c, s, sel); }
int x86_far_xfer(X86 *c, uint16_t sel, uint16_t ip) { return far_to(c, sel, ip); }

/* Runs from CS:IP until control comes back to cs:ip with the return address popped
 * (SP >= sp_min), as a call made through a pointer must. Returns early on c->stop or when a host
 * return token comes up (the outer run loop owns it). */
void x86_run_until(X86 *c, uint16_t cs, uint16_t ip, uint16_t sp_min) {
    for (;;) {
        if (c->stop) return;
        if (c->sreg[X86_CS] == cs && c->ip == ip && SP_ >= sp_min) return;
        if (x86_cs_is_thunk(c)) {
            if (c->sreg[X86_CS] == x86_return_sel) return;
            c->thunk(c);
            continue;
        }
        x86_fn f = x86_entry(c);
        if (f) f(c); else x86_interpret(c);
    }
}

/* a recompiled function was entered at an offset that belongs to another one */
void x86_enter_other(X86 *c, x86_fn self) {
    x86_fn f = x86_entry(c);
    if (!f) { x86_interpret(c); return; }
    if (f != self && c->tail_depth < 64) { c->tail_depth++; f(c); c->tail_depth--; }
}

/* Interprets from CS:IP until control reaches a thunk, c->stop is set, or a transfer lands on an
 * entry of recompiled code (the dispatcher continues there). */
/* HIPPO_INTERP_PROFILE: where the interpreter is entered while recompiled code exists, and how
 * many instructions each entry runs (to find code the map misses) */
#define PROF_N 4096
static struct { uint32_t at; uint64_t n, insns; } prof[PROF_N];
static int prof_on = -1;
static void prof_add(uint32_t at, uint64_t insns) {
    unsigned h = (at * 2654435761u) >> 20;
    for (unsigned k = 0; k < PROF_N; k++) {
        unsigned i = (h + k) & (PROF_N - 1);
        if (!prof[i].at || prof[i].at == at) { prof[i].at = at; prof[i].n++; prof[i].insns += insns; return; }
    }
}
int x86_interp_profile_entry(int i, uint32_t *at, uint64_t *insns) {
    if (i < 0 || i >= PROF_N || !prof[i].at) return 0;
    *at = prof[i].at; *insns = prof[i].insns;
    return 1;
}
void x86_interp_profile_dump(void) {
    if (prof_on != 1) return;
    for (int round = 0; round < 40; round++) {
        int best = -1;
        for (int i = 0; i < PROF_N; i++) if (prof[i].at && (best < 0 || prof[i].insns > prof[best].insns)) best = i;
        if (best < 0 || !prof[best].insns) break;
        fprintf(stderr, "[interp] %04X:%04X entered %llu times, %llu instructions\n", prof[best].at >> 16, prof[best].at & 0xFFFF,
                (unsigned long long)prof[best].n, (unsigned long long)prof[best].insns);
        prof[best].insns = 0;
    }
}

void x86_interpret(X86 *c) {
    if (x86_cs_is_thunk(c)) return;
    if (prof_on < 0) prof_on = getenv("HIPPO_INTERP_PROFILE") != NULL;
    if (prof_on && c->code_tab) {
        uint32_t at = ((uint32_t)c->sreg[X86_CS] << 16) | c->ip;
        uint64_t n0 = c->interp_insns;
        prof_on = 0;                       /* not re-entrant: measure the outermost run */
        x86_interpret(c);
        prof_on = 1;
        prof_add(at, c->interp_insns - n0);
        return;
    }
    for (;;) {
        if (c->stop) return;
        if (c->nbrk) {
            uint32_t here = ((uint32_t)c->sreg[X86_CS] << 16) | c->ip;
            for (int k = 0; k < c->nbrk; k++) if (c->brk[k] == here && c->on_brk) c->on_brk(c);
        }
        c->xfer = 0;
        c->interp_insns++;
        if (step(c)) return;
        if (c->xfer) {
            if (x86_sync_check(c) || x86_cs_is_thunk(c)) return;
            if (c->code_tab && x86_entry(c)) return;
        }
    }
}
