"""16-bit x86 instruction decoder (8086 .. 386 in 16-bit code segments, plus x87).

Based on the V30 decoder of LOHT-Recomp, reworked for Windows 3.1 protected-mode code:
- code is addressed per segment: decode(code, seg, ip) where `code` is that segment's bytes;
- 0x66 (operand size) and 0x67 (address size) prefixes, 32-bit registers, 0F xx opcodes;
- x87 instructions (D8..DF) decoded with their real mnemonics;
- far operands are left as raw values; the mapper resolves them through the NE relocations.
"""
from dataclasses import dataclass, field

R8 = ["AL", "CL", "DL", "BL", "AH", "CH", "DH", "BH"]
R16 = ["AX", "CX", "DX", "BX", "SP", "BP", "SI", "DI"]
R32 = ["EAX", "ECX", "EDX", "EBX", "ESP", "EBP", "ESI", "EDI"]
SREG = ["ES", "CS", "SS", "DS", "FS", "GS"]
EA16 = ["BX+SI", "BX+DI", "BP+SI", "BP+DI", "SI", "DI", "BP", "BX"]
ALU = ["ADD", "OR", "ADC", "SBB", "AND", "SUB", "XOR", "CMP"]
SHF = ["ROL", "ROR", "RCL", "RCR", "SHL", "SHR", "SAL", "SAR"]
CC = ["O", "NO", "C", "NC", "Z", "NZ", "BE", "A", "S", "NS", "PE", "PO", "L", "GE", "LE", "G"]
JCC = ["J" + c for c in CC]

SEQ, JMP, JCC_, CALL, RET, JMPF, CALLF, RETF, IRET, IJMP, ICALL, IJMPF, ICALLF, HALT, BAD = (
    "seq", "jmp", "jcc", "call", "ret", "jmpf", "callf", "retf", "iret",
    "ijmp", "icall", "ijmpf", "icallf", "halt", "bad")
TERMINATORS = {JMP, RET, JMPF, RETF, IRET, IJMP, IJMPF, HALT, BAD}


@dataclass
class Op:
    kind: str                 # reg8 reg16 reg32 sreg imm mem rel far st
    val: object = None        # reg index / imm value / (seg, off) for far / st index
    size: int = 0             # memory operand size in bytes (1,2,4,6,8,10,14,94,108) or 0
    base: str = None          # mem: "BX+SI" etc., or 32-bit form "EAX+ECX*4"; None = direct
    disp: int = 0
    seg: str = None           # explicit segment override
    a32: bool = False         # 32-bit address size

    def text(self):
        k = self.kind
        if k == "reg8": return R8[self.val]
        if k == "reg16": return R16[self.val]
        if k == "reg32": return R32[self.val]
        if k == "sreg": return SREG[self.val]
        if k == "imm": return f"0x{self.val:x}"
        if k == "rel": return f"0x{self.val:04x}"
        if k == "far": return f"{self.val[0]:04X}:{self.val[1]:04X}"
        if k == "st": return f"ST({self.val})"
        if k == "mem":
            sz = {1: "byte ", 2: "word ", 4: "dword ", 6: "fword ", 8: "qword ", 10: "tbyte "}.get(self.size, "")
            seg = f"{self.seg}:" if self.seg else ""
            if self.base is None:
                inner = f"0x{self.disp:x}"
            elif self.disp:
                m = 0xFFFFFFFF if self.a32 else 0xFFFF
                d = self.disp if self.disp <= m >> 1 else self.disp - (m + 1)
                inner = f"{self.base}{'+' if d >= 0 else '-'}0x{abs(d):x}"
            else:
                inner = self.base
            return f"{sz}{seg}[{inner}]"
        return "?"


@dataclass
class Insn:
    seg: int
    ip: int
    length: int
    mnem: str
    ops: list = field(default_factory=list)
    flow: str = SEQ
    target: int = None        # near target ip for direct near flow
    prefix: list = field(default_factory=list)   # REP / REPNZ / LOCK
    o32: bool = False         # operand size 32
    segovr: str = None
    raw: bytes = b""

    def text(self):
        p = " ".join(self.prefix)
        s = self.mnem + (" " + ",".join(o.text() for o in self.ops) if self.ops else "")
        return (p + " " + s) if p else s


class _Rd:
    def __init__(self, code, ip):
        self.code, self.ip = code, ip

    def b(self):
        if self.ip >= len(self.code):
            raise IndexError("decode past end of segment")
        v = self.code[self.ip]; self.ip += 1
        return v

    def w(self):
        lo = self.b(); return lo | (self.b() << 8)

    def d(self):
        lo = self.w(); return lo | (self.w() << 16)

    def sb(self):
        v = self.b(); return v - 256 if v & 0x80 else v


def _modrm(rd, size, seg, a32, regkind=None):
    """Returns (reg field, operand, mod). `size` is the memory size / register width."""
    m = rd.b()
    mod, reg, rm = m >> 6, (m >> 3) & 7, m & 7
    if mod == 3:
        kind = regkind or {1: "reg8", 2: "reg16", 4: "reg32"}.get(size, "reg16")
        return reg, Op(kind, rm), mod
    if not a32:
        if mod == 0 and rm == 6:
            return reg, Op("mem", size=size, base=None, disp=rd.w(), seg=seg), mod
        disp = 0
        if mod == 1: disp = rd.sb() & 0xFFFF
        elif mod == 2: disp = rd.w()
        return reg, Op("mem", size=size, base=EA16[rm], disp=disp, seg=seg), mod
    # 32-bit addressing
    base = None
    if rm == 4:
        sib = rd.b(); ss, idx, bs = sib >> 6, (sib >> 3) & 7, sib & 7
        parts = []
        if bs == 5 and mod == 0:
            disp = rd.d()
        else:
            parts.append(R32[bs]); disp = 0
        if idx != 4:
            parts.append(R32[idx] + (f"*{1 << ss}" if ss else ""))
        base = "+".join(parts) or None
        if mod == 1: disp = rd.sb() & 0xFFFFFFFF
        elif mod == 2: disp = rd.d()
    elif mod == 0 and rm == 5:
        disp = rd.d()
    else:
        base = R32[rm]; disp = 0
        if mod == 1: disp = rd.sb() & 0xFFFFFFFF
        elif mod == 2: disp = rd.d()
    return reg, Op("mem", size=size, base=base, disp=disp, seg=seg, a32=True), mod


def decode(code, segnum, ip):
    rd = _Rd(code, ip)
    prefix, seg, o32, a32 = [], None, False, False
    while True:
        o = rd.b()
        if o in (0x26, 0x2E, 0x36, 0x3E):
            seg = SREG[(o >> 3) & 3]; continue
        if o in (0x64, 0x65):
            seg = SREG[o - 0x60]; continue
        if o == 0x66: o32 = True; continue
        if o == 0x67: a32 = True; continue
        if o in (0xF2, 0xF3, 0xF0):
            prefix.append({0xF2: "REPNZ", 0xF3: "REP", 0xF0: "LOCK"}[o]); continue
        break
    W = 4 if o32 else 2               # operand width for "word" sized opcodes
    rW = (lambda i: Op("reg32", i)) if o32 else (lambda i: Op("reg16", i))

    def I(m, ops=(), flow=SEQ, target=None):
        return Insn(segnum, ip, 0, m, list(ops), flow, target, prefix, o32, seg)
    r8 = lambda i: Op("reg8", i)
    r16 = lambda i: Op("reg16", i)
    imm = lambda v: Op("imm", v)
    immW = lambda: rd.d() if o32 else rd.w()
    sx8 = lambda: rd.sb() & (0xFFFFFFFF if o32 else 0xFFFF)
    mr = lambda size, **k: _modrm(rd, size, seg, a32, **k)
    ins = None

    if o < 0x40 and (o & 7) < 6:
        sz = 1 if (o & 1) == 0 else W
        mn = ALU[o >> 3]; f = o & 7
        if f < 4:
            reg, e, _ = mr(sz)
            g = r8(reg) if sz == 1 else rW(reg)
            ins = I(mn, (e, g) if f < 2 else (g, e))
        elif f == 4: ins = I(mn, (r8(0), imm(rd.b())))
        else: ins = I(mn, (rW(0), imm(immW())))
    elif o in (0x06, 0x0E, 0x16, 0x1E): ins = I("PUSH", (Op("sreg", o >> 3),))
    elif o in (0x07, 0x17, 0x1F): ins = I("POP", (Op("sreg", o >> 3),))
    elif o == 0x0F: ins = _ext(rd, seg, a32, o32, I, W, rW, mr, imm, sx8, immW)
    elif o in (0x27, 0x2F, 0x37, 0x3F): ins = I({0x27: "DAA", 0x2F: "DAS", 0x37: "AAA", 0x3F: "AAS"}[o])
    elif 0x40 <= o < 0x60: ins = I(["INC", "DEC", "PUSH", "POP"][(o - 0x40) >> 3], (rW(o & 7),))
    elif o == 0x60: ins = I("PUSHAD" if o32 else "PUSHA")
    elif o == 0x61: ins = I("POPAD" if o32 else "POPA")
    elif o == 0x62:
        reg, e, _ = mr(2 * W); ins = I("BOUND", (rW(reg), e))
    elif o == 0x63:
        reg, e, _ = mr(2); ins = I("ARPL", (e, r16(reg)))
    elif o == 0x68: ins = I("PUSH", (imm(immW()),))
    elif o == 0x6A: ins = I("PUSH", (imm(sx8()),))
    elif o in (0x69, 0x6B):
        reg, e, _ = mr(W)
        v = immW() if o == 0x69 else sx8()
        ins = I("IMUL", (rW(reg), e, imm(v)))
    elif 0x6C <= o <= 0x6F:
        ins = I(["INSB", "INSD" if o32 else "INSW", "OUTSB", "OUTSD" if o32 else "OUTSW"][o - 0x6C])
    elif 0x70 <= o <= 0x7F:
        d = rd.sb(); t = (rd.ip + d) & 0xFFFF
        ins = I(JCC[o - 0x70], (Op("rel", t),), JCC_, t)
    elif 0x80 <= o <= 0x83:
        sz = 1 if o in (0x80, 0x82) else W
        reg, e, _ = mr(sz)
        v = immW() if o == 0x81 else (sx8() if o == 0x83 else rd.b())
        ins = I(ALU[reg], (e, imm(v)))
    elif 0x84 <= o <= 0x8B:
        sz = 1 if (o & 1) == 0 else W
        reg, e, _ = mr(sz)
        g = r8(reg) if sz == 1 else rW(reg)
        mn = {0x84: "TEST", 0x86: "XCHG", 0x88: "MOV", 0x8A: "MOV"}[o & 0xFE]
        ins = I(mn, (g, e) if o >= 0x8A else (e, g))
    elif o == 0x8C:
        reg, e, _ = mr(2); ins = I("MOV", (e, Op("sreg", reg))) if reg < 6 else I("BAD", (), BAD)
    elif o == 0x8D:
        reg, e, _ = mr(0); ins = I("LEA", (rW(reg), e))
    elif o == 0x8E:
        reg, e, _ = mr(2)
        ins = I("MOV", (Op("sreg", reg), e)) if reg < 6 and reg != 1 else I("BAD", (), BAD)
    elif o == 0x8F:
        reg, e, _ = mr(W); ins = I("POP", (e,))
    elif o == 0x90: ins = I("NOP")
    elif 0x91 <= o <= 0x97: ins = I("XCHG", (rW(0), rW(o & 7)))
    elif o == 0x98: ins = I("CWDE" if o32 else "CBW")
    elif o == 0x99: ins = I("CDQ" if o32 else "CWD")
    elif o == 0x9A:
        off = rd.w(); s = rd.w(); ins = I("CALLF", (Op("far", (s, off)),), CALLF)
    elif o == 0x9B: ins = I("WAIT")
    elif 0x9C <= o <= 0x9F:
        ins = I([("PUSHFD" if o32 else "PUSHF"), ("POPFD" if o32 else "POPF"), "SAHF", "LAHF"][o - 0x9C])
    elif 0xA0 <= o <= 0xA3:
        sz = 1 if (o & 1) == 0 else W
        m = Op("mem", size=sz, disp=rd.d() if a32 else rd.w(), seg=seg, a32=a32)
        a = r8(0) if sz == 1 else rW(0)
        ins = I("MOV", (a, m) if o < 0xA2 else (m, a))
    elif 0xA4 <= o <= 0xAF and o not in (0xA8, 0xA9):
        base = ["MOVS", "MOVS", "CMPS", "CMPS", None, None, "STOS", "STOS", "LODS", "LODS", "SCAS", "SCAS"][o - 0xA4]
        sfx = "B" if (o & 1) == 0 else ("D" if o32 else "W")
        ins = I(base + sfx)
        if a32: ins.mnem += "_A32"
    elif o == 0xA8: ins = I("TEST", (r8(0), imm(rd.b())))
    elif o == 0xA9: ins = I("TEST", (rW(0), imm(immW())))
    elif 0xB0 <= o <= 0xB7: ins = I("MOV", (r8(o & 7), imm(rd.b())))
    elif 0xB8 <= o <= 0xBF: ins = I("MOV", (rW(o & 7), imm(immW())))
    elif o in (0xC0, 0xC1, 0xD0, 0xD1, 0xD2, 0xD3):
        sz = 1 if (o & 1) == 0 else W
        reg, e, _ = mr(sz)
        cnt = imm(rd.b()) if o < 0xD0 else (imm(1) if o < 0xD2 else r8(1))
        ins = I(SHF[reg], (e, cnt))
    elif o == 0xC2: ins = I("RET", (imm(rd.w()),), RET)
    elif o == 0xC3: ins = I("RET", (), RET)
    elif o in (0xC4, 0xC5):
        reg, e, _ = mr(2 + W); ins = I("LES" if o == 0xC4 else "LDS", (rW(reg), e))
    elif o in (0xC6, 0xC7):
        sz = 1 if o == 0xC6 else W
        reg, e, _ = mr(sz)
        ins = I("MOV", (e, imm(rd.b() if sz == 1 else immW())))
    elif o == 0xC8: a = rd.w(); b = rd.b(); ins = I("ENTER", (imm(a), imm(b)))
    elif o == 0xC9: ins = I("LEAVE")
    elif o == 0xCA: ins = I("RETF", (imm(rd.w()),), RETF)
    elif o == 0xCB: ins = I("RETF", (), RETF)
    elif o == 0xCC: ins = I("INT", (imm(3),))
    elif o == 0xCD: ins = I("INT", (imm(rd.b()),))
    elif o == 0xCE: ins = I("INTO")
    elif o == 0xCF: ins = I("IRET", (), IRET)
    elif o in (0xD4, 0xD5): ins = I("AAM" if o == 0xD4 else "AAD", (imm(rd.b()),))
    elif o == 0xD6: ins = I("SALC")
    elif o == 0xD7: ins = I("XLAT")
    elif 0xD8 <= o <= 0xDF: ins = _fpu(o, rd, seg, a32, I, mr)
    elif 0xE0 <= o <= 0xE3:
        d = rd.sb(); t = (rd.ip + d) & 0xFFFF
        mn = ["LOOPNZ", "LOOPZ", "LOOP", "JCXZ"][o - 0xE0]
        if a32: mn += "_A32"
        ins = I(mn, (Op("rel", t),), JCC_, t)
    elif 0xE4 <= o <= 0xE7:
        p = imm(rd.b()); a = r8(0) if (o & 1) == 0 else rW(0)
        ins = I("IN", (a, p)) if o < 0xE6 else I("OUT", (p, a))
    elif o == 0xE8:
        d = rd.d() if o32 else rd.w(); t = (rd.ip + d) & 0xFFFF
        ins = I("CALL", (Op("rel", t),), CALL, t)
    elif o == 0xE9:
        d = rd.d() if o32 else rd.w(); t = (rd.ip + d) & 0xFFFF
        ins = I("JMP", (Op("rel", t),), JMP, t)
    elif o == 0xEA:
        off = rd.w(); s = rd.w(); ins = I("JMPF", (Op("far", (s, off)),), JMPF)
    elif o == 0xEB:
        d = rd.sb(); t = (rd.ip + d) & 0xFFFF
        ins = I("JMP", (Op("rel", t),), JMP, t)
    elif 0xEC <= o <= 0xEF:
        a = r8(0) if (o & 1) == 0 else rW(0); dx = r16(2)
        ins = I("IN", (a, dx)) if o < 0xEE else I("OUT", (dx, a))
    elif o == 0xF4: ins = I("HLT", (), HALT)
    elif o == 0xF5: ins = I("CMC")
    elif o in (0xF6, 0xF7):
        sz = 1 if o == 0xF6 else W
        reg, e, _ = mr(sz)
        mn = ["TEST", "TEST", "NOT", "NEG", "MUL", "IMUL", "DIV", "IDIV"][reg]
        if reg < 2: ins = I(mn, (e, imm(rd.b() if sz == 1 else immW())))
        else: ins = I(mn, (e,))
    elif 0xF8 <= o <= 0xFD: ins = I(["CLC", "STC", "CLI", "STI", "CLD", "STD"][o - 0xF8])
    elif o == 0xFE:
        reg, e, _ = mr(1)
        ins = I(["INC", "DEC"][reg], (e,)) if reg < 2 else I("BAD", (), BAD)
    elif o == 0xFF:
        reg, e, mod = mr(W)
        if reg == 0: ins = I("INC", (e,))
        elif reg == 1: ins = I("DEC", (e,))
        elif reg == 2: e.size = 2; ins = I("CALL", (e,), ICALL)
        elif reg == 3: e.size = 4; ins = I("CALLF", (e,), ICALLF)
        elif reg == 4: e.size = 2; ins = I("JMP", (e,), IJMP)
        elif reg == 5: e.size = 4; ins = I("JMPF", (e,), IJMPF)
        elif reg == 6: ins = I("PUSH", (e,))
        else: ins = I("BAD", (), BAD)
    else:
        ins = I("BAD", (), BAD)

    ins.length = rd.ip - ip
    ins.raw = bytes(code[ip:rd.ip])
    if a32 and not ins.mnem.endswith("_A32") and not any(op.kind == "mem" and op.a32 for op in ins.ops):
        ins.prefix = ins.prefix + ["A32"]
    return ins


def _ext(rd, seg, a32, o32, I, W, rW, mr, imm, sx8, immW):
    o2 = rd.b()
    r16 = lambda i: Op("reg16", i)
    if o2 == 0x00:
        reg, e, _ = mr(2)
        return I(["SLDT", "STR", "LLDT", "LTR", "VERR", "VERW", "BAD", "BAD"][reg], (e,))
    if o2 == 0x01:
        reg, e, _ = mr(6)
        return I(["SGDT", "SIDT", "LGDT", "LIDT", "SMSW", "BAD", "LMSW", "INVLPG"][reg], (e,))
    if o2 in (0x02, 0x03):
        reg, e, _ = mr(2); return I("LAR" if o2 == 2 else "LSL", (rW(reg), e))
    if o2 == 0x06: return I("CLTS")
    if 0x80 <= o2 <= 0x8F:
        d = rd.d() if o32 else rd.w(); t = (rd.ip + d) & 0xFFFF
        return I(JCC[o2 - 0x80], (Op("rel", t),), JCC_, t)
    if 0x90 <= o2 <= 0x9F:
        _, e, _ = mr(1); return I("SET" + CC[o2 - 0x90], (e,))
    if o2 in (0xA0, 0xA8): return I("PUSH", (Op("sreg", 4 if o2 == 0xA0 else 5),))
    if o2 in (0xA1, 0xA9): return I("POP", (Op("sreg", 4 if o2 == 0xA1 else 5),))
    if o2 == 0xA2: return I("CPUID")
    if o2 in (0xA3, 0xAB, 0xB3, 0xBB):
        reg, e, _ = mr(W)
        return I({0xA3: "BT", 0xAB: "BTS", 0xB3: "BTR", 0xBB: "BTC"}[o2], (e, rW(reg)))
    if o2 in (0xA4, 0xA5, 0xAC, 0xAD):
        reg, e, _ = mr(W)
        cnt = imm(rd.b()) if o2 in (0xA4, 0xAC) else Op("reg8", 1)
        return I("SHLD" if o2 < 0xA8 else "SHRD", (e, rW(reg), cnt))
    if o2 == 0xAF:
        reg, e, _ = mr(W); return I("IMUL", (rW(reg), e))
    if o2 in (0xB0, 0xB1):
        sz = 1 if o2 == 0xB0 else W
        reg, e, _ = mr(sz); return I("CMPXCHG", (e, Op("reg8", reg) if sz == 1 else rW(reg)))
    if o2 in (0xB2, 0xB4, 0xB5):
        reg, e, _ = mr(2 + W); return I({0xB2: "LSS", 0xB4: "LFS", 0xB5: "LGS"}[o2], (rW(reg), e))
    if o2 in (0xB6, 0xB7, 0xBE, 0xBF):
        ssz = 1 if o2 in (0xB6, 0xBE) else 2
        reg, e, _ = mr(ssz)
        return I("MOVZX" if o2 < 0xB8 else "MOVSX", (rW(reg), e))
    if o2 == 0xBA:
        reg, e, _ = mr(W)
        if reg < 4: return I("BAD", ())
        return I(["BT", "BTS", "BTR", "BTC"][reg - 4], (e, imm(rd.b())))
    if o2 in (0xBC, 0xBD):
        reg, e, _ = mr(W); return I("BSF" if o2 == 0xBC else "BSR", (rW(reg), e))
    if o2 in (0xC0, 0xC1):
        sz = 1 if o2 == 0xC0 else W
        reg, e, _ = mr(sz); return I("XADD", (e, Op("reg8", reg) if sz == 1 else rW(reg)))
    if 0xC8 <= o2 <= 0xCF: return I("BSWAP", (Op("reg32", o2 & 7),))
    if o2 == 0x31: return I("RDTSC")
    return I("BAD", (), BAD)


# x87 tables: (opcode low 3 bits, reg) for memory forms -> (mnemonic, memory size)
_FPU_MEM = {
    0: [("FADD", 4), ("FMUL", 4), ("FCOM", 4), ("FCOMP", 4), ("FSUB", 4), ("FSUBR", 4), ("FDIV", 4), ("FDIVR", 4)],
    1: [("FLD", 4), (None, 0), ("FST", 4), ("FSTP", 4), ("FLDENV", 14), ("FLDCW", 2), ("FSTENV", 14), ("FSTCW", 2)],
    2: [("FIADD", 4), ("FIMUL", 4), ("FICOM", 4), ("FICOMP", 4), ("FISUB", 4), ("FISUBR", 4), ("FIDIV", 4), ("FIDIVR", 4)],
    3: [("FILD", 4), (None, 0), ("FIST", 4), ("FISTP", 4), (None, 0), ("FLD", 10), (None, 0), ("FSTP", 10)],
    4: [("FADD", 8), ("FMUL", 8), ("FCOM", 8), ("FCOMP", 8), ("FSUB", 8), ("FSUBR", 8), ("FDIV", 8), ("FDIVR", 8)],
    5: [("FLD", 8), (None, 0), ("FST", 8), ("FSTP", 8), ("FRSTOR", 94), (None, 0), ("FSAVE", 94), ("FSTSW", 2)],
    6: [("FIADD", 2), ("FIMUL", 2), ("FICOM", 2), ("FICOMP", 2), ("FISUB", 2), ("FISUBR", 2), ("FIDIV", 2), ("FIDIVR", 2)],
    7: [("FILD", 2), (None, 0), ("FIST", 2), ("FISTP", 2), ("FBLD", 10), ("FILD", 8), ("FBSTP", 10), ("FISTP", 8)],
}
_D9_REG = {0xE0: "FCHS", 0xE1: "FABS", 0xE4: "FTST", 0xE5: "FXAM", 0xE8: "FLD1", 0xE9: "FLDL2T", 0xEA: "FLDL2E",
           0xEB: "FLDPI", 0xEC: "FLDLG2", 0xED: "FLDLN2", 0xEE: "FLDZ", 0xF0: "F2XM1", 0xF1: "FYL2X",
           0xF2: "FPTAN", 0xF3: "FPATAN", 0xF4: "FXTRACT", 0xF5: "FPREM1", 0xF6: "FDECSTP", 0xF7: "FINCSTP",
           0xF8: "FPREM", 0xF9: "FYL2XP1", 0xFA: "FSQRT", 0xFB: "FSINCOS", 0xFC: "FRNDINT", 0xFD: "FSCALE",
           0xFE: "FSIN", 0xFF: "FCOS", 0xD0: "FNOP"}
_ARITH = ["FADD", "FMUL", "FCOM", "FCOMP", "FSUB", "FSUBR", "FDIV", "FDIVR"]


def _fpu(o, rd, seg, a32, I, mr):
    lo = o & 7
    pos = rd.ip
    m = rd.code[pos] if pos < len(rd.code) else 0
    if m < 0xC0:
        reg, e, _ = mr(0)
        mn, sz = _FPU_MEM[lo][reg]
        if mn is None:
            return I("BAD", (), BAD)
        e.size = sz
        return I(mn, (e,))
    rd.b()
    reg, rm = (m >> 3) & 7, m & 7
    st = lambda i: Op("st", i)
    if lo == 0: return I(_ARITH[reg], (st(0), st(rm)))
    if lo == 1:
        if reg == 0: return I("FLD", (st(rm),))
        if reg == 1: return I("FXCH", (st(rm),))
        if m in _D9_REG: return I(_D9_REG[m])
        return I("BAD", (), BAD)
    if lo == 2:
        if m == 0xE9: return I("FUCOMPP")
        if reg < 4: return I(["FCMOVB", "FCMOVE", "FCMOVBE", "FCMOVU"][reg], (st(0), st(rm)))
        return I("BAD", (), BAD)
    if lo == 3:
        if m == 0xE2: return I("FCLEX")
        if m == 0xE3: return I("FINIT")
        if m in (0xE0, 0xE1, 0xE4): return I("FNOP")      # FENI / FDISI / FSETPM: no-ops on 387+
        return I("BAD", (), BAD)
    if lo == 4:
        mn = ["FADD", "FMUL", "FCOM", "FCOMP", "FSUBR", "FSUB", "FDIVR", "FDIV"][reg]
        return I(mn, (st(rm), st(0)))
    if lo == 5:
        mn = ["FFREE", None, "FST", "FSTP", "FUCOM", "FUCOMP", None, None][reg]
        return I(mn, (st(rm),)) if mn else I("BAD", (), BAD)
    if lo == 6:
        if m == 0xD9: return I("FCOMPP")
        mn = ["FADDP", "FMULP", None, None, "FSUBRP", "FSUBP", "FDIVRP", "FDIVP"][reg]
        return I(mn, (st(rm), st(0))) if mn else I("BAD", (), BAD)
    # lo == 7
    if m == 0xE0: return I("FSTSW", (Op("reg16", 0),))
    return I("BAD", (), BAD)
