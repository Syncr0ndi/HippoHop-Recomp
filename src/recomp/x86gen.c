/* Run-time x86 -> C code generator (see x86gen.h).
 *
 * Every instruction is emitted the way the interpreter's step() executes it (x86_interp.c), using
 * the same helpers, so the two cannot disagree on semantics; rare system instructions are handed
 * to the interpreter one at a time (x86_step). Control flow follows the shared rules:
 *  - each instruction: insns++, cycles -= 2 (as step() does);
 *  - after a taken transfer to game code: x86_sync_check (timer callbacks), like x86_interpret;
 *  - calls push the real return address, run the callee, then continue only if CS:IP is the
 *    return address (else return to the dispatcher: always correct, even for odd stack tricks);
 *  - jumps to another function are bounded nested calls (no guaranteed tail calls in TinyCC). */
#include "x86gen.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ string builder */
typedef struct { char *p; size_t n, cap; } SB;
static void sb_reserve(SB *b, size_t more) {
    if (b->n + more + 1 <= b->cap) return;
    size_t c = b->cap ? b->cap : 1 << 20;
    while (c < b->n + more + 1) c *= 2;
    b->p = realloc(b->p, c); b->cap = c;
}
static void sb_puts(SB *b, const char *s) { size_t l = strlen(s); sb_reserve(b, l); memcpy(b->p + b->n, s, l); b->n += l; b->p[b->n] = 0; }
static void sb_printf(SB *b, const char *fmt, ...) {
    va_list ap, ap2; va_start(ap, fmt); va_copy(ap2, ap);
    int l = vsnprintf(NULL, 0, fmt, ap); va_end(ap);
    sb_reserve(b, (size_t)l); vsnprintf(b->p + b->n, (size_t)l + 1, fmt, ap2); va_end(ap2);
    b->n += (size_t)l;
}

/* ------------------------------------------------------------------ program model */
enum { FL_SEQ, FL_JMP, FL_JCC, FL_CALL, FL_RET, FL_STOP };   /* for label discovery */

typedef struct {
    uint16_t ip, len;
    uint8_t flow;            /* FL_* */
    uint16_t target;         /* near direct target (FL_JMP/FL_JCC/FL_CALL) */
    int has_target;
    int func;                /* index of the C function it belongs to */
} Ins;

typedef struct {
    int seg;                 /* index into G.segs */
    uint16_t sel;
    const uint8_t *code;     /* host pointer to the segment's first byte */
    uint32_t size;
    Ins *ins; int nins;
    int *at;                 /* ip -> index in ins, -1 */
    uint8_t *label;          /* ip -> 1 if label */
    int *func_of;            /* ip -> function index (valid for instruction starts) */
    uint16_t *fstart; int nf;   /* function start ips, sorted */
} Seg;

typedef struct {
    X86 *c;
    Seg *segs; int nsegs;
    GenStats *st;
    SB out;
    /* current instruction */
    Seg *s; uint16_t ip0; uint32_t pos;
    int dry;                 /* pass 1: decode only */
    Ins *cur;
} Gen;

static uint8_t g8(Gen *g) { uint8_t v = g->s->code[g->pos & 0xFFFF]; g->pos++; return v; }
static uint16_t g16(Gen *g) { uint16_t v = g8(g); return (uint16_t)(v | (g8(g) << 8)); }
static uint32_t g32(Gen *g) { uint32_t v = g16(g); return v | ((uint32_t)g16(g) << 16); }

static void E(Gen *g, const char *fmt, ...) {
    if (g->dry) return;
    va_list ap, ap2; va_start(ap, fmt); va_copy(ap2, ap);
    int l = vsnprintf(NULL, 0, fmt, ap); va_end(ap);
    sb_reserve(&g->out, (size_t)l); vsnprintf(g->out.p + g->out.n, (size_t)l + 1, fmt, ap2); va_end(ap2);
    g->out.n += (size_t)l;
}

/* rotating buffers for expression strings */
static char *tmp(void) { static char b[16][160]; static int i; return b[i++ & 15]; }

static const char *SEGN[6] = { "X86_ES", "X86_CS", "X86_SS", "X86_DS", "X86_FS", "X86_GS" };

static const char *reg(int r, int w) {
    char *t = tmp();
    if (w == 1) sprintf(t, "c->r[%d].b.%c", r & 3, r < 4 ? 'l' : 'h');
    else if (w == 2) sprintf(t, "c->r[%d].w", r);
    else sprintf(t, "c->r[%d].e", r);
    return t;
}
static const char *ty(int w) { return w == 1 ? "uint8_t" : w == 2 ? "uint16_t" : "uint32_t"; }
static int bits(int w) { return w * 8; }

/* ------------------------------------------------------------------ prefixes / modrm */
typedef struct { int seg, rep, o32, a32; } PFX;
typedef struct { int mod, reg, rm, mem, seg; char ea[128]; } MR;

static void modrm(Gen *g, const PFX *p, MR *m) {
    uint8_t b = g8(g);
    m->mod = b >> 6; m->reg = (b >> 3) & 7; m->rm = b & 7;
    if (m->mod == 3) { m->mem = 0; m->ea[0] = 0; return; }
    m->mem = 1;
    int dseg = X86_DS;
    char base[96] = "";
    if (!p->a32) {
        static const char *B16[8] = { "BX_ + SI_", "BX_ + DI_", "BP_ + SI_", "BP_ + DI_", "SI_", "DI_", "BP_", "BX_" };
        int32_t disp = 0;
        int nobase = 0;
        if (m->rm == 2 || m->rm == 3) dseg = X86_SS;
        if (m->rm == 6) { if (m->mod == 0) { disp = g16(g); nobase = 1; } else dseg = X86_SS; }
        if (m->mod == 1) disp = (int8_t)g8(g);
        else if (m->mod == 2) disp = (int16_t)g16(g);
        if (nobase) snprintf(m->ea, sizeof m->ea, "0x%04X", (unsigned)(disp & 0xFFFF));
        else if (disp) snprintf(m->ea, sizeof m->ea, "(uint16_t)(%s + %d)", B16[m->rm], disp);
        else snprintf(m->ea, sizeof m->ea, "(uint16_t)(%s)", B16[m->rm]);
    } else {
        int32_t disp = 0;
        if (m->rm == 4) {
            uint8_t sib = g8(g);
            int ss = sib >> 6, idx = (sib >> 3) & 7, bs = sib & 7;
            if (bs == 5 && m->mod == 0) { disp = (int32_t)g32(g); base[0] = 0; }
            else { snprintf(base, sizeof base, "c->r[%d].e", bs); if (bs == 4 || bs == 5) dseg = X86_SS; }
            if (idx != 4) {
                size_t l = strlen(base);
                snprintf(base + l, sizeof base - l, "%s(c->r[%d].e << %d)", l ? " + " : "", idx, ss);
            }
        } else if (m->rm == 5 && m->mod == 0) {
            disp = (int32_t)g32(g);
        } else {
            snprintf(base, sizeof base, "c->r[%d].e", m->rm);
            if (m->rm == 5) dseg = X86_SS;
        }
        if (m->mod == 1) disp += (int8_t)g8(g);
        else if (m->mod == 2) disp += (int32_t)g32(g);
        if (!base[0]) snprintf(m->ea, sizeof m->ea, "0x%08Xu", (uint32_t)disp);
        else if (disp) snprintf(m->ea, sizeof m->ea, "(uint32_t)(%s + 0x%08Xu)", base, (uint32_t)disp);
        else snprintf(m->ea, sizeof m->ea, "(uint32_t)(%s)", base);
    }
    m->seg = p->seg >= 0 ? p->seg : dseg;
}

/* r/m operand access; memory operands use the local `ea` (declared by need_ea) */
static void need_ea(Gen *g, MR *m) { if (m->mem) E(g, "uint32_t ea = %s; ", m->ea); }
static const char *rm_rd(MR *m, int w) {
    if (!m->mem) return reg(m->rm, w);
    char *t = tmp();
    sprintf(t, "rd%d(c, %s, ea)", bits(w), SEGN[m->seg]);
    return t;
}
static void rm_wr(Gen *g, MR *m, int w, const char *v) {
    if (!m->mem) E(g, "%s = (%s)(%s); ", reg(m->rm, w), ty(w), v);
    else E(g, "wr%d(c, %s, ea, (%s)(%s)); ", bits(w), SEGN[m->seg], ty(w), v);
}

/* ALU op by index (ADD OR ADC SBB AND SUB XOR CMP) as an expression */
static const char *alu(int op, int w, const char *a, const char *b) {
    char *t = tmp();
    int n = bits(w);
    switch (op) {
    case 0: sprintf(t, "add%d(c, %s, %s, 0)", n, a, b); break;
    case 1: sprintf(t, "or%d(c, %s, %s)", n, a, b); break;
    case 2: sprintf(t, "add%d(c, %s, %s, c->cf)", n, a, b); break;
    case 3: sprintf(t, "sub%d(c, %s, %s, c->cf)", n, a, b); break;
    case 4: sprintf(t, "and%d(c, %s, %s)", n, a, b); break;
    case 5: sprintf(t, "sub%d(c, %s, %s, 0)", n, a, b); break;
    case 6: sprintf(t, "xor%d(c, %s, %s)", n, a, b); break;
    default: sprintf(t, "sub%d(c, %s, %s, 0)", n, a, b); break;
    }
    return t;
}
static uint32_t imm(Gen *g, int w) { return w == 1 ? g8(g) : w == 2 ? g16(g) : g32(g); }

/* ------------------------------------------------------------------ control flow emission */
static const char *fname(Gen *g, Seg *s, uint16_t ip) {
    char *t = tmp();
    if (g->dry || !s->fstart) { strcpy(t, "f"); return t; }
    sprintf(t, "f%d_%04X", s->seg, s->fstart[s->func_of[ip]]);
    return t;
}
static int is_start(Seg *s, uint32_t ip) { return s->at && ip < s->size && s->at[ip] >= 0; }

/* continue at near target t in this segment after a taken transfer (sync point included) */
static void go_near(Gen *g, uint16_t t) {
    Seg *s = g->s;
    if (g->dry) return;
    E(g, "c->ip = 0x%04X; if (x86_sync_check(c)) return; ", t);
    if (!is_start(s, t) || !s->label[t]) E(g, "return; ");
    else if (s->func_of[t] == g->cur->func) E(g, "goto L_%04X; ", t);
    else E(g, "TAIL(%s); ", fname(g, s, t));
}
/* after a call returns: continue at the return label if CS:IP is the return address */
static void after_call(Gen *g, uint16_t ret) {
    Seg *s = g->s;
    if (g->dry) return;
    E(g, "if (c->ip != 0x%04X || c->sreg[1] != 0x%04X || c->stop) return; ", ret, s->sel);
    if (!is_start(s, ret) || !s->label[ret]) E(g, "return; ");
    else if (s->func_of[ret] == g->cur->func) E(g, "goto L_%04X; ", ret);
    else E(g, "TAIL(%s); ", fname(g, s, ret));
}

/* the segment loaded at selector sel, if we generate code for it */
static Seg *seg_of_sel(Gen *g, uint16_t sel) {
    for (int i = 0; i < g->nsegs; i++) if (g->segs[i].sel == sel) return &g->segs[i];
    return NULL;
}
static int sel_is_thunk(Gen *g, uint16_t sel) {
    X86Desc *d = &g->c->ldt[sel >> 3];
    return sel > 3 && (d->flags & DESC_PRESENT) && (d->flags & DESC_THUNK);
}

/* direct far call to sel:off returning to ret */
static void far_call(Gen *g, uint16_t sel, uint16_t off, uint16_t ret) {
    if (g->dry) return;
    Seg *t = seg_of_sel(g, sel);
    E(g, "push16(c, 0x%04X); push16(c, 0x%04X); ", g->s->sel, ret);
    if (sel_is_thunk(g, sel)) {
        E(g, "x86_far_jump(c, 0x%04X, 0x%04X); c->thunk(c); ", sel, off);
    } else if (t && is_start(t, off) && t->label[off]) {
        E(g, "x86_far_jump(c, 0x%04X, 0x%04X); if (x86_sync_check(c)) return; %s(c); ", sel, off, fname(g, t, off));
    } else {
        E(g, "if (x86_far_xfer(c, 0x%04X, 0x%04X)) c->thunk(c); else { if (x86_sync_check(c)) return; "
             "x86_run_until(c, 0x%04X, 0x%04X, (uint16_t)(SP_ + 4)); } ", sel, off, g->s->sel, ret);
    }
    after_call(g, ret);
}

/* the interpreter runs this one instruction */
static void delegate(Gen *g, int opkey) {
    g->st->delegated++;
    if (opkey >= 0 && opkey < 512) g->st->delegated_ops[opkey]++;
    E(g, "c->ip = 0x%04X; if (x86_step(c) || c->ip != 0x%04X || c->sreg[1] != 0x%04X) return; ",
      g->ip0, (uint16_t)(g->ip0 + g->cur->len), g->s->sel);
}

/* ------------------------------------------------------------------ one instruction */
/* Emits the C for the instruction at g->ip0 (or only decodes it when g->dry); fills cur->len/flow. */
static void emit_insn(Gen *g) {
    Ins *in = g->cur;
    PFX p = { -1, 0, 0, 0 };
    uint8_t op;
    MR m;
    g->pos = g->ip0;
    for (;;) {
        op = g8(g);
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
    uint32_t start_pos = g->pos;   /* after prefixes and opcode */
    (void)start_pos;
    in->flow = FL_SEQ; in->has_target = 0;
    /* Length first: decode in dry mode once (positions only), then emit. Every case below reads
     * its operand bytes in the same order as step(). */
#define LEN() do { in->len = (uint16_t)(g->pos - g->ip0); } while (0)
#define CYC() E(g, "c->insns++; c->cycles -= 2; ")
#define NEXT ((uint16_t)(g->ip0 + in->len))

    if (op < 0x40 && (op & 7) < 6) {
        int aop = op >> 3, f = op & 7, w = (f & 1) ? W : 1;
        if (f < 4) {
            modrm(g, &p, &m); LEN(); CYC();
            E(g, "{ "); need_ea(g, &m);
            if (f < 2) {
                const char *r = alu(aop, w, rm_rd(&m, w), reg(m.reg, w));
                if (aop != 7) rm_wr(g, &m, w, r); else E(g, "(void)%s; ", r);
            } else {
                const char *r = alu(aop, w, reg(m.reg, w), rm_rd(&m, w));
                if (aop != 7) E(g, "%s = (%s)(%s); ", reg(m.reg, w), ty(w), r); else E(g, "(void)%s; ", r);
            }
            E(g, "}\n");
        } else {
            uint32_t b = imm(g, w); LEN(); CYC();
            char bs[24]; sprintf(bs, "0x%Xu", b);
            const char *r = alu(aop, w, reg(0, w), bs);
            if (aop != 7) E(g, "%s = (%s)(%s);\n", reg(0, w), ty(w), r); else E(g, "(void)%s;\n", r);
        }
        return;
    }
    switch (op) {
    case 0x06: case 0x0E: case 0x16: case 0x1E:
        LEN(); CYC(); E(g, "push16(c, c->sreg[%d]);\n", op >> 3); return;
    case 0x07: case 0x17: case 0x1F:
        LEN(); CYC(); E(g, "c->ip = 0x%04X; x86_lseg(c, %d, pop16(c));\n", NEXT, op >> 3); return;
    case 0x27: LEN(); CYC(); E(g, "x86_daa(c);\n"); return;
    case 0x2F: LEN(); CYC(); E(g, "x86_das(c);\n"); return;
    case 0x37: LEN(); CYC(); E(g, "x86_aaa(c);\n"); return;
    case 0x3F: LEN(); CYC(); E(g, "x86_aas(c);\n"); return;
    case 0x0F: goto ext;
    }
    if (op >= 0x40 && op < 0x60) {
        int r = op & 7;
        LEN(); CYC();
        switch (op >> 3) {
        case 8: E(g, "%s = inc%d(c, %s);\n", reg(r, W), bits(W), reg(r, W)); break;
        case 9: E(g, "%s = dec%d(c, %s);\n", reg(r, W), bits(W), reg(r, W)); break;
        case 10: E(g, "{ %s v = %s; push%d(c, v); }\n", ty(W), reg(r, W), W == 4 ? 32 : 16); break;
        default: E(g, "{ %s v = pop%d(c); %s = v; }\n", ty(W), W == 4 ? 32 : 16, reg(r, W)); break;
        }
        return;
    }
    if (op >= 0x70 && op <= 0x7F) {
        int8_t d = (int8_t)g8(g); LEN();
        uint16_t t = (uint16_t)(NEXT + d);
        in->flow = FL_JCC; in->target = t; in->has_target = 1;
        CYC(); E(g, "if (x86_cond(c, %d)) { ", op & 15); go_near(g, t); E(g, "}\n");
        return;
    }
    switch (op) {
    case 0x60: {
        LEN(); CYC();
        E(g, "{ uint32_t sp = %s; ", p.o32 ? "c->r[4].e" : "SP_");
        for (int i = 0; i < 8; i++) {
            if (i == 4) E(g, "push%d(c, (%s)sp); ", W == 4 ? 32 : 16, ty(W));
            else E(g, "push%d(c, %s); ", W == 4 ? 32 : 16, reg(i, W));
        }
        E(g, "}\n");
        return;
    }
    case 0x61:
        LEN(); CYC(); E(g, "{ ");
        for (int i = 7; i >= 0; i--) {
            if (i == 4) E(g, "(void)pop%d(c); ", W == 4 ? 32 : 16);
            else E(g, "%s = pop%d(c); ", reg(i, W), W == 4 ? 32 : 16);
        }
        E(g, "}\n");
        return;
    case 0x62: modrm(g, &p, &m); LEN(); CYC(); E(g, ";\n"); return;
    case 0x63: modrm(g, &p, &m); LEN(); CYC(); E(g, "c->zf = 0;\n"); return;
    case 0x68: { uint32_t v = W == 4 ? g32(g) : g16(g); LEN(); CYC(); E(g, "push%d(c, 0x%Xu);\n", W == 4 ? 32 : 16, v); return; }
    case 0x6A: { int8_t v = (int8_t)g8(g); LEN(); CYC();
        if (W == 4) E(g, "push32(c, 0x%08Xu);\n", (uint32_t)(int32_t)v); else E(g, "push16(c, 0x%04X);\n", (uint16_t)(int16_t)v);
        return; }
    case 0x69: case 0x6B: {
        modrm(g, &p, &m);
        uint32_t b = op == 0x69 ? (W == 4 ? g32(g) : g16(g)) : (uint32_t)(int32_t)(int8_t)g8(g);
        LEN(); CYC();
        E(g, "{ "); need_ea(g, &m);
        if (W == 4) E(g, "%s = x86_imul32x(c, %s, 0x%08Xu); }\n", reg(m.reg, 4), rm_rd(&m, 4), b);
        else E(g, "%s = x86_imul16x(c, %s, 0x%04X); }\n", reg(m.reg, 2), rm_rd(&m, 2), (uint16_t)b);
        return;
    }
    case 0x80: case 0x81: case 0x82: case 0x83: {
        int w = (op & 1) ? W : 1;
        modrm(g, &p, &m);
        uint32_t b = op == 0x81 ? (W == 4 ? g32(g) : g16(g)) : op == 0x83 ? (uint32_t)(int32_t)(int8_t)g8(g) : g8(g);
        if (w == 2) b &= 0xFFFF; else if (w == 1) b &= 0xFF;
        LEN(); CYC();
        char bs[24]; sprintf(bs, "0x%Xu", b);
        E(g, "{ "); need_ea(g, &m);
        const char *r = alu(m.reg, w, rm_rd(&m, w), bs);
        if (m.reg != 7) rm_wr(g, &m, w, r); else E(g, "(void)%s; ", r);
        E(g, "}\n");
        return;
    }
    case 0x84: case 0x85: {
        int w = (op & 1) ? W : 1;
        modrm(g, &p, &m); LEN(); CYC();
        E(g, "{ "); need_ea(g, &m);
        E(g, "%s r = (%s)(%s & %s); c->cf = c->of = c->af = 0; szp%d(c, r); }\n", ty(w), ty(w), rm_rd(&m, w), reg(m.reg, w), bits(w));
        return;
    }
    case 0x86: case 0x87: {
        int w = (op & 1) ? W : 1;
        modrm(g, &p, &m); LEN(); CYC();
        E(g, "{ "); need_ea(g, &m);
        E(g, "%s a = %s, b = %s; ", ty(w), rm_rd(&m, w), reg(m.reg, w));
        rm_wr(g, &m, w, "b"); E(g, "%s = a; }\n", reg(m.reg, w));
        return;
    }
    case 0x88: case 0x89: { int w = (op & 1) ? W : 1; modrm(g, &p, &m); LEN(); CYC(); E(g, "{ "); need_ea(g, &m); rm_wr(g, &m, w, reg(m.reg, w)); E(g, "}\n"); return; }
    case 0x8A: case 0x8B: { int w = (op & 1) ? W : 1; modrm(g, &p, &m); LEN(); CYC(); E(g, "{ "); need_ea(g, &m); E(g, "%s = %s; }\n", reg(m.reg, w), rm_rd(&m, w)); return; }
    case 0x8C: {
        modrm(g, &p, &m); LEN(); CYC();
        E(g, "{ "); need_ea(g, &m); rm_wr(g, &m, m.mem ? 2 : W, m.reg < 6 ? (m.reg == 0 ? "c->sreg[0]" : m.reg == 1 ? "c->sreg[1]" : m.reg == 2 ? "c->sreg[2]" : m.reg == 3 ? "c->sreg[3]" : m.reg == 4 ? "c->sreg[4]" : "c->sreg[5]") : "0"); E(g, "}\n");
        if (m.reg >= 6) { in->flow = FL_SEQ; }
        return;
    }
    case 0x8D: modrm(g, &p, &m); LEN(); CYC(); E(g, "%s = (%s)(%s);\n", reg(m.reg, W), ty(W), m.mem ? m.ea : "0"); return;
    case 0x8E: modrm(g, &p, &m); LEN(); CYC();
        E(g, "{ "); need_ea(g, &m); E(g, "c->ip = 0x%04X; x86_lseg(c, %d, %s); }\n", NEXT, m.reg, rm_rd(&m, 2)); return;
    case 0x8F:
        modrm(g, &p, &m); LEN(); CYC();
        /* SP is incremented before the address is computed */
        E(g, "{ %s v = pop%d(c); ", ty(W), W == 4 ? 32 : 16); need_ea(g, &m); rm_wr(g, &m, W, "v"); E(g, "}\n");
        return;
    case 0x90: LEN(); CYC(); E(g, ";\n"); return;
    case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97:
        LEN(); CYC(); E(g, "{ %s a = %s; %s = %s; %s = a; }\n", ty(W), reg(0, W), reg(0, W), reg(op & 7, W), reg(op & 7, W)); return;
    case 0x98: LEN(); CYC();
        if (W == 4) E(g, "c->r[0].e = (uint32_t)(int32_t)(int16_t)AX_;\n"); else E(g, "AX_ = (uint16_t)(int16_t)(int8_t)c->r[0].b.l;\n");
        return;
    case 0x99: LEN(); CYC();
        if (W == 4) E(g, "c->r[2].e = (c->r[0].e & 0x80000000u) ? 0xFFFFFFFFu : 0;\n"); else E(g, "DX_ = (AX_ & 0x8000) ? 0xFFFF : 0;\n");
        return;
    case 0x9A: {
        uint16_t off = g16(g), sel = g16(g); LEN();
        in->flow = FL_CALL; CYC(); far_call(g, sel, off, NEXT); E(g, "\n");
        return;
    }
    case 0x9B: LEN(); CYC(); E(g, ";\n"); return;
    case 0x9C: LEN(); CYC(); E(g, "push%d(c, (%s)x86_get_flags(c));\n", W == 4 ? 32 : 16, ty(W)); return;
    case 0x9D: LEN(); CYC(); E(g, "{ uint32_t f = pop%d(c); x86_set_flags(c, (x86_get_flags(c) & ~0x7FD5u) | (f & 0x7FD5u)); }\n", W == 4 ? 32 : 16); return;
    case 0x9E: LEN(); CYC(); E(g, "{ uint8_t a = c->r[0].b.h; c->cf = a & 1; c->pf = (a >> 2) & 1; c->af = (a >> 4) & 1; c->zf = (a >> 6) & 1; c->sf = (a >> 7) & 1; }\n"); return;
    case 0x9F: LEN(); CYC(); E(g, "c->r[0].b.h = (uint8_t)x86_get_flags(c);\n"); return;
    case 0xA0: case 0xA1: case 0xA2: case 0xA3: {
        int w = (op & 1) ? W : 1;
        uint32_t off = p.a32 ? g32(g) : g16(g); LEN(); CYC();
        if (op < 0xA2) E(g, "%s = rd%d(c, %s, 0x%Xu);\n", reg(0, w), bits(w), SEGN[dseg], off);
        else E(g, "wr%d(c, %s, 0x%Xu, %s);\n", bits(w), SEGN[dseg], off, reg(0, w));
        return;
    }
    case 0xA4: case 0xA5: LEN(); CYC(); E(g, "x86_movs(c, %d, %d, %d, %d);\n", (op & 1) ? W : 1, dseg, p.rep ? 1 : 0, p.a32); return;
    case 0xA6: case 0xA7: LEN(); CYC(); E(g, "x86_cmps(c, %d, %d, %d, %d);\n", (op & 1) ? W : 1, dseg, p.rep, p.a32); return;
    case 0xA8: { uint8_t b = g8(g); LEN(); CYC(); E(g, "{ uint8_t r = c->r[0].b.l & 0x%02X; c->cf = c->of = c->af = 0; szp8(c, r); }\n", b); return; }
    case 0xA9: { uint32_t b = W == 4 ? g32(g) : g16(g); LEN(); CYC();
        E(g, "{ %s r = (%s)(%s & 0x%Xu); c->cf = c->of = c->af = 0; szp%d(c, r); }\n", ty(W), ty(W), reg(0, W), b, bits(W)); return; }
    case 0xAA: case 0xAB: LEN(); CYC(); E(g, "x86_stos(c, %d, %d, %d);\n", (op & 1) ? W : 1, p.rep ? 1 : 0, p.a32); return;
    case 0xAC: case 0xAD: LEN(); CYC(); E(g, "x86_lods(c, %d, %d, %d, %d);\n", (op & 1) ? W : 1, dseg, p.rep ? 1 : 0, p.a32); return;
    case 0xAE: case 0xAF: LEN(); CYC(); E(g, "x86_scas(c, %d, %d, %d);\n", (op & 1) ? W : 1, p.rep, p.a32); return;
    }
    if (op >= 0xB0 && op <= 0xB7) { uint8_t v = g8(g); LEN(); CYC(); E(g, "%s = 0x%02X;\n", reg(op & 7, 1), v); return; }
    if (op >= 0xB8 && op <= 0xBF) { uint32_t v = W == 4 ? g32(g) : g16(g); LEN(); CYC(); E(g, "%s = 0x%Xu;\n", reg(op & 7, W), v); return; }
    switch (op) {
    case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3: {
        int w = (op & 1) ? W : 1;
        modrm(g, &p, &m);
        char ns[24];
        if (op < 0xD0) sprintf(ns, "%u", g8(g)); else if (op < 0xD2) strcpy(ns, "1"); else strcpy(ns, "c->r[1].b.l");
        LEN(); CYC();
        E(g, "{ "); need_ea(g, &m);
        char v[200]; snprintf(v, sizeof v, "x86_shift%d(c, %d, %s, %s)", bits(w), m.reg, rm_rd(&m, w), ns);
        rm_wr(g, &m, w, v); E(g, "}\n");
        return;
    }
    case 0xC2: case 0xC3: {
        uint16_t n = op == 0xC2 ? g16(g) : 0; LEN();
        in->flow = FL_RET; CYC();
        if (n) E(g, "c->ip = pop16(c); SP_ += %u; x86_sync_check(c); return;\n", n);
        else E(g, "c->ip = pop16(c); x86_sync_check(c); return;\n");
        return;
    }
    case 0xC4: case 0xC5: {
        modrm(g, &p, &m); LEN();
        if (!m.mem) { delegate(g, op); E(g, "\n"); return; }
        CYC();
        E(g, "{ "); need_ea(g, &m);
        E(g, "%s off = rd%d(c, %s, ea); uint16_t sel = rd16(c, %s, ea + %d); c->ip = 0x%04X; x86_lseg(c, %d, sel); %s = off; }\n",
          ty(W), bits(W), SEGN[m.seg], SEGN[m.seg], W, NEXT, op == 0xC4 ? X86_ES : X86_DS, reg(m.reg, W));
        return;
    }
    case 0xC6: case 0xC7: {
        int w = (op & 1) ? W : 1;
        modrm(g, &p, &m);
        uint32_t v = imm(g, w); LEN(); CYC();
        char vs[24]; sprintf(vs, "0x%Xu", v);
        E(g, "{ "); need_ea(g, &m); rm_wr(g, &m, w, vs); E(g, "}\n");
        return;
    }
    case 0xC8: { uint16_t sz = g16(g); uint8_t lv = g8(g); LEN(); CYC(); E(g, "x86_enter(c, 0x%04X, %u);\n", sz, lv); return; }
    case 0xC9: LEN(); CYC();
        if (W == 4) E(g, "SP_ = BP_; c->r[5].e = pop32(c);\n"); else E(g, "SP_ = BP_; BP_ = pop16(c);\n");
        return;
    case 0xCA: case 0xCB: {
        uint16_t n = op == 0xCA ? g16(g) : 0; LEN();
        in->flow = FL_RET; CYC();
        E(g, "{ uint16_t ip = pop16(c), cs = pop16(c); SP_ += %u; if (x86_far_xfer(c, cs, ip)) return; x86_sync_check(c); return; }\n", n);
        return;
    }
    case 0xCC: case 0xCD: case 0xCE: {
        int vec = op == 0xCC ? 3 : op == 0xCD ? g8(g) : 4;
        LEN(); CYC();
        if (op == 0xCE) E(g, "if (c->of) ");
        E(g, "{ c->ip = 0x%04X; if (!c->int_handler) x86_fatal(c, \"INT %%02X without handler\", %d); c->int_handler(c, %d); "
             "if (x86_cs_is_thunk(c) || c->ip != 0x%04X || c->sreg[1] != 0x%04X || c->stop) return; }\n", NEXT, vec, vec, NEXT, g->s->sel);
        return;
    }
    case 0xCF:
        LEN(); in->flow = FL_RET; CYC();
        E(g, "{ uint16_t ip = pop16(c), cs = pop16(c), f = pop16(c); x86_set_flags(c, f); if (x86_far_xfer(c, cs, ip)) return; x86_sync_check(c); return; }\n");
        return;
    case 0xD4: { uint8_t b = g8(g); LEN(); CYC(); E(g, "if (!x86_aam(c, %u)) { c->ip = 0x%04X; x86_fatal(c, \"divide error\"); }\n", b, g->ip0); return; }
    case 0xD5: { uint8_t b = g8(g); LEN(); CYC(); E(g, "x86_aad(c, %u);\n", b); return; }
    case 0xD6: LEN(); CYC(); E(g, "c->r[0].b.l = c->cf ? 0xFF : 0;\n"); return;
    case 0xD7: LEN(); CYC(); E(g, "c->r[0].b.l = rd8(c, %s, (uint16_t)(BX_ + c->r[0].b.l));\n", SEGN[dseg]); return;
    case 0xD8: case 0xD9: case 0xDA: case 0xDB: case 0xDC: case 0xDD: case 0xDE: case 0xDF: {
        uint8_t mb = g->s->code[g->pos & 0xFFFF];
        modrm(g, &p, &m); LEN(); CYC();
        E(g, "{ "); need_ea(g, &m);
        E(g, "x87_exec(c, 0x%02X, 0x%02X, %d, %s); }\n", op, mb, m.mem ? m.seg : -1, m.mem ? "ea" : "0");
        return;
    }
    case 0xE0: case 0xE1: case 0xE2: case 0xE3: {
        int8_t d = (int8_t)g8(g); LEN();
        uint16_t t = (uint16_t)(NEXT + d);
        in->flow = FL_JCC; in->target = t; in->has_target = 1;
        CYC();
        if (op == 0xE3) E(g, "if (%s) { ", p.a32 ? "c->r[1].e == 0" : "CX_ == 0");
        else {
            E(g, "if (%s", p.a32 ? "--c->r[1].e != 0" : "--CX_ != 0");
            if (op == 0xE0) E(g, " && !c->zf");
            if (op == 0xE1) E(g, " && c->zf");
            E(g, ") { ");
        }
        go_near(g, t); E(g, "}\n");
        return;
    }
    case 0xE4: case 0xE5: case 0xEC: case 0xED:
        if (op < 0xEC) g8(g);
        LEN(); CYC();
        E(g, "%s = (%s)0xFFFFFFFFu;\n", reg(0, (op & 1) ? W : 1), ty((op & 1) ? W : 1));
        return;
    case 0xE6: case 0xE7: case 0xEE: case 0xEF:
        if (op < 0xEE) g8(g);
        LEN(); CYC(); E(g, ";\n"); return;
    case 0xE8: {
        uint16_t d = W == 4 ? (uint16_t)g32(g) : g16(g); LEN();
        uint16_t t = (uint16_t)(NEXT + d), ret = NEXT;
        in->flow = FL_CALL; in->target = t; in->has_target = 1;
        CYC();
        E(g, "push16(c, 0x%04X); c->ip = 0x%04X; if (x86_sync_check(c)) return; ", ret, t);
        if (is_start(g->s, t) && g->s->label[t]) E(g, "%s(c); ", fname(g, g->s, t));
        else E(g, "x86_run_until(c, 0x%04X, 0x%04X, (uint16_t)(SP_ + 2)); ", g->s->sel, ret);
        after_call(g, ret); E(g, "\n");
        return;
    }
    case 0xE9: case 0xEB: {
        uint16_t d = op == 0xEB ? (uint16_t)(int16_t)(int8_t)g8(g) : W == 4 ? (uint16_t)g32(g) : g16(g); LEN();
        uint16_t t = (uint16_t)(NEXT + d);
        in->flow = FL_JMP; in->target = t; in->has_target = 1;
        CYC(); go_near(g, t); E(g, "\n");
        return;
    }
    case 0xEA: {
        uint16_t off = g16(g), sel = g16(g); LEN();
        in->flow = FL_STOP; CYC();
        Seg *t = seg_of_sel(g, sel);
        E(g, "if (x86_far_xfer(c, 0x%04X, 0x%04X) || x86_sync_check(c)) return; ", sel, off);
        if (t && is_start(t, off) && t->label[off]) E(g, "TAIL(%s);\n", fname(g, t, off)); else E(g, "return;\n");
        return;
    }
    case 0xF4: LEN(); in->flow = FL_STOP; delegate(g, op); E(g, "return;\n"); return;
    case 0xF5: LEN(); CYC(); E(g, "c->cf ^= 1;\n"); return;
    case 0xF6: case 0xF7: {
        int w = (op & 1) ? W : 1;
        modrm(g, &p, &m);
        uint32_t b = 0;
        if (m.reg < 2) b = imm(g, w);
        LEN(); CYC();
        E(g, "{ "); need_ea(g, &m);
        E(g, "%s v = %s; ", ty(w), rm_rd(&m, w));
        switch (m.reg) {
        case 0: case 1: E(g, "c->cf = c->of = c->af = 0; szp%d(c, (%s)(v & 0x%Xu)); ", bits(w), ty(w), b); break;
        case 2: rm_wr(g, &m, w, "~v"); break;
        case 3: { char x[80]; sprintf(x, "sub%d(c, 0, v, 0)", bits(w)); rm_wr(g, &m, w, x); E(g, "c->cf = v != 0; "); break; }
        case 4: E(g, "x86_mul%d(c, v); ", bits(w)); break;
        case 5: E(g, "x86_imul%d(c, v); ", bits(w)); break;
        case 6: E(g, "if (!x86_div%d(c, v)) { c->ip = 0x%04X; x86_fatal(c, \"divide error\"); } ", bits(w), g->ip0); break;
        default: E(g, "if (!x86_idiv%d(c, v)) { c->ip = 0x%04X; x86_fatal(c, \"divide error\"); } ", bits(w), g->ip0); break;
        }
        E(g, "}\n");
        return;
    }
    case 0xF8: LEN(); CYC(); E(g, "c->cf = 0;\n"); return;
    case 0xF9: LEN(); CYC(); E(g, "c->cf = 1;\n"); return;
    case 0xFA: LEN(); CYC(); E(g, "c->ifl = 0;\n"); return;
    case 0xFB: LEN(); CYC(); E(g, "c->ifl = 1;\n"); return;
    case 0xFC: LEN(); CYC(); E(g, "c->df = 0;\n"); return;
    case 0xFD: LEN(); CYC(); E(g, "c->df = 1;\n"); return;
    case 0xFE: case 0xFF: {
        int w = op == 0xFE ? 1 : W;
        modrm(g, &p, &m); LEN();
        if (m.reg <= 1) {
            CYC(); E(g, "{ "); need_ea(g, &m);
            char x[200]; snprintf(x, sizeof x, "%s%d(c, %s)", m.reg ? "dec" : "inc", bits(w), rm_rd(&m, w));
            rm_wr(g, &m, w, x); E(g, "}\n");
            return;
        }
        if (op == 0xFE) break;
        switch (m.reg) {
        case 2:
            in->flow = FL_CALL; CYC();
            E(g, "{ "); need_ea(g, &m);
            E(g, "uint16_t t = (uint16_t)%s; push16(c, 0x%04X); c->ip = t; if (x86_sync_check(c)) return; "
                 "x86_run_until(c, 0x%04X, 0x%04X, (uint16_t)(SP_ + 2)); } ", rm_rd(&m, 2), NEXT, g->s->sel, NEXT);
            after_call(g, NEXT); E(g, "\n");
            return;
        case 3:
            in->flow = FL_CALL;
            if (!m.mem) { in->flow = FL_STOP; delegate(g, 0x1FF); E(g, "return;\n"); return; }
            CYC();
            E(g, "{ "); need_ea(g, &m);
            E(g, "uint16_t off = rd16(c, %s, ea), sel = rd16(c, %s, ea + 2); push16(c, 0x%04X); push16(c, 0x%04X); "
                 "if (x86_far_xfer(c, sel, off)) c->thunk(c); else { if (x86_sync_check(c)) return; "
                 "x86_run_until(c, 0x%04X, 0x%04X, (uint16_t)(SP_ + 4)); } } ",
              SEGN[m.seg], SEGN[m.seg], g->s->sel, NEXT, g->s->sel, NEXT);
            after_call(g, NEXT); E(g, "\n");
            return;
        case 4:
            in->flow = FL_STOP; CYC();
            E(g, "{ "); need_ea(g, &m);
            E(g, "c->ip = (uint16_t)%s; } if (x86_sync_check(c)) return; goto dispatch;\n", rm_rd(&m, 2));
            return;
        case 5:
            in->flow = FL_STOP;
            if (!m.mem) { delegate(g, 0x1FF); E(g, "return;\n"); return; }
            CYC();
            E(g, "{ "); need_ea(g, &m);
            E(g, "uint16_t off = rd16(c, %s, ea), sel = rd16(c, %s, ea + 2); if (x86_far_xfer(c, sel, off)) return; } "
                 "x86_sync_check(c); return;\n", SEGN[m.seg], SEGN[m.seg]);
            return;
        case 6:
            CYC(); E(g, "{ "); need_ea(g, &m);
            E(g, "%s v = %s; push%d(c, v); }\n", ty(W), rm_rd(&m, W), W == 4 ? 32 : 16);
            return;
        }
        break;
    }
    }
    /* anything else: the interpreter decides (it reports invalid opcodes) */
    LEN(); in->flow = FL_STOP;
    delegate(g, op); E(g, "return;\n");
    return;

ext: {
    uint8_t o2 = g8(g);
    if (o2 >= 0x80 && o2 <= 0x8F) {
        uint16_t d = W == 4 ? (uint16_t)g32(g) : g16(g); LEN();
        uint16_t t = (uint16_t)(NEXT + d);
        in->flow = FL_JCC; in->target = t; in->has_target = 1;
        CYC(); E(g, "if (x86_cond(c, %d)) { ", o2 & 15); go_near(g, t); E(g, "}\n");
        return;
    }
    if (o2 >= 0x90 && o2 <= 0x9F) {
        modrm(g, &p, &m); LEN(); CYC();
        E(g, "{ "); need_ea(g, &m);
        char x[40]; sprintf(x, "x86_cond(c, %d)", o2 & 15); rm_wr(g, &m, 1, x); E(g, "}\n");
        return;
    }
    switch (o2) {
    case 0x06: LEN(); CYC(); E(g, ";\n"); return;
    case 0xA0: case 0xA8: LEN(); CYC(); E(g, "push16(c, c->sreg[%d]);\n", o2 == 0xA0 ? X86_FS : X86_GS); return;
    case 0xA1: case 0xA9: LEN(); CYC(); E(g, "c->ip = 0x%04X; x86_lseg(c, %d, pop16(c));\n", NEXT, o2 == 0xA1 ? X86_FS : X86_GS); return;
    case 0xA4: case 0xA5: case 0xAC: case 0xAD: {
        modrm(g, &p, &m);
        char ns[24];
        if (o2 & 1) strcpy(ns, "c->r[1].b.l"); else sprintf(ns, "%u", g8(g));
        LEN(); CYC();
        E(g, "{ "); need_ea(g, &m);
        int right = o2 >= 0xAC;
        char x[300];
        if (W == 4) snprintf(x, sizeof x, "x86_shld32(c, %s, %s, %s, %d)", rm_rd(&m, 4), reg(m.reg, 4), ns, right);
        else snprintf(x, sizeof x, "x86_shld16(c, %s, %s, %s, %d)", rm_rd(&m, 2), reg(m.reg, 2), ns, right);
        rm_wr(g, &m, W, x); E(g, "}\n");
        return;
    }
    case 0xAF:
        modrm(g, &p, &m); LEN(); CYC();
        E(g, "{ "); need_ea(g, &m);
        if (W == 4) E(g, "%s = x86_imul32x(c, %s, %s); }\n", reg(m.reg, 4), reg(m.reg, 4), rm_rd(&m, 4));
        else E(g, "%s = x86_imul16x(c, %s, %s); }\n", reg(m.reg, 2), reg(m.reg, 2), rm_rd(&m, 2));
        return;
    case 0xB2: case 0xB4: case 0xB5: {
        modrm(g, &p, &m); LEN();
        if (!m.mem) { delegate(g, 0x100 + o2); E(g, "\n"); return; }
        CYC();
        E(g, "{ "); need_ea(g, &m);
        E(g, "%s off = rd%d(c, %s, ea); uint16_t sel = rd16(c, %s, ea + %d); c->ip = 0x%04X; x86_lseg(c, %d, sel); %s = off; }\n",
          ty(W), bits(W), SEGN[m.seg], SEGN[m.seg], W, NEXT, o2 == 0xB2 ? X86_SS : o2 == 0xB4 ? X86_FS : X86_GS, reg(m.reg, W));
        return;
    }
    case 0xB6: case 0xB7: case 0xBE: case 0xBF: {
        modrm(g, &p, &m); LEN(); CYC();
        int sw = (o2 & 1) ? 2 : 1;
        E(g, "{ "); need_ea(g, &m);
        if (o2 >= 0xBE) E(g, "%s = (%s)(int32_t)(%s)%s; }\n", reg(m.reg, W), ty(W), sw == 1 ? "int8_t" : "int16_t", rm_rd(&m, sw));
        else E(g, "%s = (%s)%s; }\n", reg(m.reg, W), ty(W), rm_rd(&m, sw));
        return;
    }
    case 0xC8: case 0xC9: case 0xCA: case 0xCB: case 0xCC: case 0xCD: case 0xCE: case 0xCF:
        LEN(); CYC();
        E(g, "{ uint32_t v = c->r[%d].e; c->r[%d].e = (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24); }\n", o2 & 7, o2 & 7);
        return;
    }
    /* system instructions, bit tests, CMPXCHG/XADD, BSF/BSR: the interpreter runs them. Operand
     * bytes still have to be skipped for the length. */
    switch (o2) {
    case 0x00: case 0x01: case 0x02: case 0x03: case 0xA3: case 0xAB: case 0xB3: case 0xBB:
    case 0xB0: case 0xB1: case 0xBC: case 0xBD: case 0xC0: case 0xC1:
        modrm(g, &p, &m); LEN(); delegate(g, 0x100 + o2); E(g, "\n"); return;
    case 0xBA:
        modrm(g, &p, &m); g8(g); LEN(); delegate(g, 0x100 + o2); E(g, "\n"); return;
    }
    LEN(); in->flow = FL_STOP; delegate(g, 0x100 + o2); E(g, "return;\n");
    return;
}
#undef LEN
#undef CYC
#undef NEXT
}

/* ------------------------------------------------------------------ build */
static const char prelude[] =
    "/* Generated at run time from the game's own code. Do not edit. */\n"
    "typedef signed char int8_t; typedef unsigned char uint8_t; typedef short int16_t; typedef unsigned short uint16_t;\n"
    "typedef int int32_t; typedef unsigned int uint32_t; typedef long long int64_t; typedef unsigned long long uint64_t;\n"
    "#define bool _Bool\n#define true 1\n#define false 0\n#define X86_GENERATED 1\n";
static const char prelude2[] =
    "void x86_lseg(X86 *c, int s, uint16_t sel);\n"
    "int x86_far_xfer(X86 *c, uint16_t sel, uint16_t ip);\n"
    "void x86_run_until(X86 *c, uint16_t cs, uint16_t ip, uint16_t sp_min);\n"
    "void x86_enter_other(X86 *c, x86_fn self);\n"
    "typedef struct { uint16_t sel, ip; x86_fn fn; } X86GenEntry;\n"
    "#define TAIL(f) do { if (c->tail_depth < 64) { c->tail_depth++; f(c); c->tail_depth--; } return; } while (0)\n";

char *x86gen_build(X86 *c, const GenSeg *gs, int nsegs, GenStats *st, size_t *len) {
    Gen G; memset(&G, 0, sizeof G);
    Gen *g = &G;
    g->c = c; g->st = st; g->nsegs = nsegs;
    memset(st, 0, sizeof *st);
    g->segs = calloc((size_t)nsegs, sizeof *g->segs);

    /* pass 1: decode every mapped instruction of the loaded code */
    for (int si = 0; si < nsegs; si++) {
        Seg *s = &g->segs[si];
        const HippoSegMap *mp = gs[si].map;
        s->seg = si; s->sel = gs[si].sel; s->size = mp->size;
        uint32_t limit = c->ldt[s->sel >> 3].limit + 1;
        if (s->size > limit) s->size = limit;
        s->code = c->mem + x86_sel_base(c, s->sel);
        s->at = malloc(sizeof(int) * (s->size + 16)); for (uint32_t i = 0; i < s->size + 16; i++) s->at[i] = -1;
        s->label = calloc(s->size + 16, 1);
        s->func_of = calloc(s->size + 16, sizeof(int));
        s->ins = calloc(s->size + 1, sizeof(Ins));
        g->s = s; g->dry = 1;
        uint32_t end = 0;
        for (uint32_t ip = 0; ip < s->size; ip++) {
            if (!((mp->starts[ip >> 3] >> (ip & 7)) & 1)) continue;
            if (ip < end) { st->skipped++; continue; }    /* inside an instruction of the loaded code */
            Ins *in = &s->ins[s->nins];
            in->ip = (uint16_t)ip; g->ip0 = (uint16_t)ip; g->cur = in;
            emit_insn(g);
            if (ip + in->len > s->size) break;
            s->at[ip] = s->nins++;
            end = ip + in->len;
        }
        /* functions: the map's function starts (plus the first instruction) */
        s->fstart = malloc(sizeof(uint16_t) * (size_t)(mp->nfuncs + 1));
        if (s->nins && (mp->nfuncs == 0 || mp->funcs[0] != s->ins[0].ip)) s->fstart[s->nf++] = s->ins[0].ip;
        for (int k = 0; k < mp->nfuncs; k++) if (is_start(s, mp->funcs[k])) s->fstart[s->nf++] = mp->funcs[k];
        int fi = -1;
        for (int k = 0; k < s->nins; k++) {
            while (fi + 1 < s->nf && s->fstart[fi + 1] <= s->ins[k].ip) fi++;
            s->ins[k].func = fi < 0 ? 0 : fi;
            s->func_of[s->ins[k].ip] = s->ins[k].func;
        }
        /* labels: function starts, map labels, direct targets, return points */
        for (int k = 0; k < s->nf; k++) s->label[s->fstart[k]] = 1;
        for (int k = 0; k < mp->nlabels; k++) if (is_start(s, mp->labels[k])) s->label[mp->labels[k]] = 1;
        for (int k = 0; k < s->nins; k++) {
            Ins *in = &s->ins[k];
            if (in->has_target && is_start(s, in->target)) s->label[in->target] = 1;
            if (in->flow == FL_CALL && is_start(s, (uint16_t)(in->ip + in->len))) s->label[(uint16_t)(in->ip + in->len)] = 1;
        }
    }
    /* far call targets into generated segments become labels too */
    for (int si = 0; si < nsegs; si++) {
        Seg *s = &g->segs[si];
        for (int k = 0; k < s->nins; k++) {
            const uint8_t *b = s->code + s->ins[k].ip;
            int n = 0;
            while (n < 4 && (b[n] == 0x26 || b[n] == 0x2E || b[n] == 0x36 || b[n] == 0x3E || b[n] == 0x66 || b[n] == 0x67)) n++;
            if (b[n] == 0x9A || b[n] == 0xEA) {
                uint16_t off = (uint16_t)(b[n + 1] | (b[n + 2] << 8)), sel = (uint16_t)(b[n + 3] | (b[n + 4] << 8));
                Seg *t = seg_of_sel(g, sel);
                if (t && is_start(t, off)) t->label[off] = 1;
            }
        }
    }

    /* pass 2: emit */
    sb_puts(&g->out, prelude);
    {   /* the runtime header, without its #include / #pragma lines */
        const char *h = x86_header_text;
        while (*h) {
            const char *e = strchr(h, '\n'); size_t l = e ? (size_t)(e - h + 1) : strlen(h);
            if (strncmp(h, "#include", 8) && strncmp(h, "#pragma", 7)) { sb_reserve(&g->out, l); memcpy(g->out.p + g->out.n, h, l); g->out.n += l; g->out.p[g->out.n] = 0; }
            h += l;
        }
    }
    sb_puts(&g->out, prelude2);
    for (int si = 0; si < nsegs; si++) {
        Seg *s = &g->segs[si];
        for (int f = 0; f < s->nf; f++) sb_printf(&g->out, "static void f%d_%04X(X86 *c);\n", si, s->fstart[f]);
    }
    g->dry = 0;
    for (int si = 0; si < nsegs; si++) {
        Seg *s = &g->segs[si];
        g->s = s;
        int k = 0;
        for (int f = 0; f < s->nf; f++) {
            st->functions++;
            sb_printf(&g->out, "\nstatic void f%d_%04X(X86 *c) {\ndispatch:\n    switch (c->ip) {\n", si, s->fstart[f]);
            int k0 = k;
            while (k < s->nins && s->ins[k].func == f) {
                if (s->label[s->ins[k].ip]) { sb_printf(&g->out, "    case 0x%04X: goto L_%04X;\n", s->ins[k].ip, s->ins[k].ip); st->labels++; }
                k++;
            }
            sb_printf(&g->out, "    default: x86_enter_other(c, f%d_%04X); return;\n    }\n", si, s->fstart[f]);
            for (int j = k0; j < k; j++) {
                Ins *in = &s->ins[j];
                if (s->label[in->ip]) sb_printf(&g->out, "L_%04X: ", in->ip);
                else sb_puts(&g->out, "    ");
                g->ip0 = in->ip; g->cur = in;
                uint16_t len0 = in->len;
                emit_insn(g);
                st->insns++;
                if (in->len != len0) { sb_printf(&g->out, "#error length changed at %04X\n", in->ip); }
                /* falling through to the next instruction */
                if (in->flow == FL_SEQ || in->flow == FL_JCC || in->flow == FL_CALL) {
                    uint16_t nx = (uint16_t)(in->ip + in->len);
                    int next_here = j + 1 < k && s->ins[j + 1].ip == nx;
                    if (in->flow == FL_CALL) continue;            /* after_call already went to L_ret */
                    if (!next_here) {
                        if (is_start(s, nx) && s->label[nx]) sb_printf(&g->out, "    c->ip = 0x%04X; TAIL(%s);\n", nx, fname(g, s, nx));
                        else sb_printf(&g->out, "    c->ip = 0x%04X; return;\n", nx);
                    }
                }
            }
            sb_puts(&g->out, "}\n");
        }
    }
    /* entry table */
    sb_puts(&g->out, "\nconst X86GenEntry x86gen_entries[] = {\n");
    unsigned n = 0;
    for (int si = 0; si < nsegs; si++) {
        Seg *s = &g->segs[si];
        for (int k = 0; k < s->nins; k++)
            if (s->label[s->ins[k].ip]) { sb_printf(&g->out, "    { 0x%04X, 0x%04X, f%d_%04X },\n", s->sel, s->ins[k].ip, si, s->fstart[s->ins[k].func]); n++; }
    }
    sb_printf(&g->out, "    { 0, 0, 0 }\n};\nconst unsigned x86gen_entry_count = %u;\n", n);

    for (int si = 0; si < nsegs; si++) {
        Seg *s = &g->segs[si];
        free(s->at); free(s->label); free(s->func_of); free(s->ins); free(s->fstart);
    }
    free(g->segs);
    if (len) *len = g->out.n;
    return g->out.p;
}

void x86gen_install(X86 *c, const X86GenEntry *e, unsigned n) {
    if (!c->code_tab) c->code_tab = calloc(X86_LDT_SIZE, sizeof(x86_fn *));
    for (unsigned i = 0; i < n; i++) {
        unsigned idx = e[i].sel >> 3;
        if (!c->code_tab[idx]) c->code_tab[idx] = calloc((size_t)c->ldt[idx].limit + 1, sizeof(x86_fn));
        if (e[i].ip <= c->ldt[idx].limit) c->code_tab[idx][e[i].ip] = e[i].fn;
    }
}
