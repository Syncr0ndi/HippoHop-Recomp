"""Recursive-descent code mapper for the game's Win16 NE modules.

Usage: python tools/x86/x86map.py <game folder> [--listing]
Writes build/map/report.txt (coverage, conflicts, overlaps, unresolved indirect flow) and, with
--listing, build/map/<module>_seg<N>.lst disassembly (game-derived: build/ is git-ignored).

Roots (in trust order):
  confirmed : module entry point, exported entries, far relocations into code segments,
              far pointers stored in data segments (offset word + SELECTOR fixup),
              PUSH seg(SELECTOR fixup) / PUSH offset pairs (callbacks), manual seeds file
  table     : near jump tables (JMP CS:[BX+tab]) read until an entry is not plausible
  gap       : undecoded bytes that start with a compiler prologue
Like LOHT's mapper, every byte of a new instruction is checked against already decoded
instructions, so overlaps are reported and the less trusted root is dropped.
"""
import collections
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
sys.path.insert(0, os.path.join(HERE, "..", "ne"))
from x86dec import decode, TERMINATORS, JCC_, JMP, CALL, CALLF, JMPF, IJMP, ICALL, IJMPF, ICALLF, BAD  # noqa
from neformat import parse  # noqa

MODULE_FILES = ["T&PHIPPC.EXE", "JUNGU02.DLL", "JUNGA02.DLL", "JUNGS02.DLL", "JUNGR02.DLL"]
# imported functions that never return (flow stops after the call)
NORETURN = {("KERNEL", 1), ("KERNEL", 137)}     # FatalExit, FatalAppExit
TRUST = {"confirmed": 4, "table": 3, "pointer": 2, "gap": 1}

# Windows far-function prologues emitted by Microsoft C 7/8 (the second form is what
# "smart callbacks" /GA produce; both are followed by INC BP; PUSH BP; MOV BP,SP)
PROLOGS = [bytes.fromhex("1e589045558bec1e8ed8"), bytes.fromhex("8cd89045558bec1e8ed8"),
           bytes.fromhex("45558bec1e8ed8"), bytes.fromhex("45558bec"),
           bytes.fromhex("8cd0558bec"), bytes.fromhex("8cd045558bec"), bytes.fromhex("8cd09045558bec")]   # MOV AX,SS (DS = SS callbacks)


class SegMap:
    def __init__(self, mod, seg):
        self.mod, self.seg = mod, seg
        # the linker trims trailing zero bytes: the allocated size holds the full last instruction
        self.code = bytes(seg.data[:max(seg.file_len, seg.minalloc)])
        self.relocs = {r.off: r for r in seg.relocs}
        self.insns = {}          # ip -> Insn
        self.owner = {}          # byte offset -> ip of instruction covering it
        self.root_of = {}        # ip -> root ip
        self.roots = {}          # root ip -> trust name
        self.funcs = set()       # call targets / entries (function starts)
        self.conflicts = []
        self.indirect = []       # (ip, text)
        self.ext_calls = collections.Counter()
        self.table_sites = {}
        self.rejected = []
        self.rejected_ips = set()
        self.evicted = []


class Mapper:
    def __init__(self, game):
        self.mods = {}
        for fn in MODULE_FILES:
            m = parse(os.path.join(game, fn))
            self.mods[m.name] = m
        self.maps = {}
        for m in self.mods.values():
            for s in m.segments:
                if not s.is_data and s.file_len:
                    self.maps[(m.name, s.num)] = SegMap(m, s)
        self.pending = collections.deque()

    # ---------------------------------------------------------------- roots
    def add_root(self, modname, segn, ip, trust, func=True):
        sm = self.maps.get((modname, segn))
        if sm is None or ip >= len(sm.code):
            return
        if func:
            sm.funcs.add(ip)
        if ip in sm.insns or ip in sm.roots:
            if ip in sm.roots and TRUST[trust] > TRUST[sm.roots[ip]]:
                sm.roots[ip] = trust
            return
        if ip in sm.owner:          # lands inside an existing instruction
            sm.roots[ip] = trust    # temporarily, so the eviction compares trust levels
            ok = self._try_evict(sm, sm.owner[ip], ip)
            del sm.roots[ip]
            if not ok:
                sm.conflicts.append((ip, f"root ({trust}) inside insn at {sm.owner[ip]:04x}"))
                return
        if trust != "confirmed" and not self._validate(sm, ip):
            sm.rejected.append((ip, trust))
            return
        sm.roots[ip] = trust
        self.pending.append((sm, ip, ip))

    def _validate(self, sm, ip):
        """Heuristic roots must look like code: no text at the start, and straight-line decoding up
        to the first terminator hits no bad opcode, no segment end and no decoded instruction body."""
        head = sm.code[ip:ip + 8]
        if len(head) == 8 and all(0x20 <= c < 0x7F or c in (9, 10, 13) for c in head):
            return False
        n = 0
        while n < 400:
            if ip >= len(sm.code):
                return False
            if ip in sm.insns:
                return True
            if ip in sm.owner:
                return False
            try:
                ins = decode(sm.code, sm.seg.num, ip)
            except IndexError:
                return False
            if ins.flow == BAD or ins.mnem in ("HLT", "INSB", "INSW", "OUTSB", "OUTSW", "ARPL", "IN", "OUT"):
                return False
            if any(b in sm.owner for b in range(ip + 1, ip + ins.length)):
                return False
            if ins.flow in TERMINATORS:
                return True
            ip += ins.length; n += 1
        return True

    def seed_static(self):
        for m in self.mods.values():
            if m.entry_cs:
                self.add_root(m.name, m.entry_cs, m.entry_ip, "confirmed")
            for e in m.entries.values():
                self.add_root(m.name, e.seg, e.off, "confirmed")
            for s in m.segments:
                for r in s.relocs:
                    if r.kind == "internal" and r.src == 3:        # far pointer into own segment
                        self.add_root(m.name, r.target[0], r.target[1], "confirmed")
                    if r.kind == "internal" and r.src == 2 and r.target[0] != 0:
                        tseg = m.segments[r.target[0] - 1]
                        if tseg.is_data:
                            continue
                        if s.is_data and r.off >= 2:
                            # data: [offset word][selector word] -> far code pointer
                            off = struct.unpack_from("<H", s.data, r.off - 2)[0]
                            self.add_root(m.name, r.target[0], off, "pointer")
                        elif not s.is_data:
                            self._push_pair(m, s, r)
        # imported entries of the game's own DLLs are their exports: already seeded

    def _push_pair(self, m, s, r):
        """PUSH imm16(selector fixup) followed or preceded by PUSH imm16 (offset)."""
        d = s.data
        if r.off >= 1 and d[r.off - 1] == 0x68:
            # PUSH seg ; PUSH off
            if r.off + 2 < len(d) and d[r.off + 2] == 0x68:
                off = struct.unpack_from("<H", d, r.off + 3)[0]
                self.add_root(m.name, r.target[0], off, "pointer")
        if r.off >= 1 and d[r.off - 1] in (0xB8, 0xB9, 0xBA, 0xBB, 0xBE, 0xBF):
            # MOV reg, seg with MOV reg2, off next to it: only accepted when the offset starts
            # with a far prologue (else it's usually a data pointer)
            for p in (r.off - 4, r.off + 2):
                if 0 <= p < len(d) - 2 and d[p] in (0xB8, 0xB9, 0xBA, 0xBB, 0xBE, 0xBF) and p != r.off - 1:
                    off = struct.unpack_from("<H", d, p + 1)[0]
                    sm = self.maps.get((m.name, r.target[0]))
                    if sm and off < len(sm.code) and any(sm.code[off:].startswith(x) for x in PROLOGS):
                        self.add_root(m.name, r.target[0], off, "gap")

    def load_seeds(self, path):
        if not os.path.exists(path):
            return
        for line in open(path, encoding="utf-8"):
            line = line.split("#")[0].split()
            if len(line) >= 3:
                self.add_root(line[0], int(line[1]), int(line[2], 16), "confirmed")

    # ---------------------------------------------------------------- decoding
    def _plausible_entry(self, sm, ip):
        c = sm.code[ip:ip + 10]
        return (any(c.startswith(p) for p in PROLOGS) or c[:3] == b"\x55\x8b\xec"
                or (len(c) >= 4 and c[0] == 0xC8 and c[3] == 0 and c[1] % 2 == 0))   # ENTER n,0

    def _trust(self, sm, root):
        return TRUST[sm.roots.get(root, "confirmed")]

    def _try_evict(self, sm, other_ip, root):
        """Confirmed flow ran into code decoded from a less trusted root: drop that root."""
        if other_ip is None or other_ip < 0:
            return False
        r2 = sm.root_of.get(other_ip)
        if r2 is None or r2 == root or self._trust(sm, r2) >= self._trust(sm, root):
            return False
        for ip in [i for i, r in sm.root_of.items() if r == r2]:
            ins = sm.insns.pop(ip)
            del sm.root_of[ip]
            for b in range(ip, ip + ins.length):
                if sm.owner.get(b) == ip:
                    del sm.owner[b]
        sm.evicted.append((r2, sm.roots.pop(r2, "?")))
        sm.rejected_ips.add(r2)
        sm.funcs.discard(r2)
        # roots whose flow merged into the evicted code must be traced again
        self.pending.extend((sm, r, r) for r in sm.roots)
        return True

    def run(self):
        while self.pending:
            sm, ip, root = self.pending.popleft()
            self._trace(sm, ip, root)

    def _trace(self, sm, ip, root):
        work = [ip]
        while work:
            ip = work.pop()
            while True:
                if ip in sm.insns:
                    break
                if ip >= len(sm.code):
                    sm.conflicts.append((ip, "flow runs past end of segment")); break
                if ip in sm.owner:
                    if self._try_evict(sm, sm.owner[ip], root):
                        continue
                    sm.conflicts.append((ip, f"flow into middle of insn at {sm.owner[ip]:04x} (root {root:04x})")); break
                try:
                    ins = decode(sm.code, sm.seg.num, ip)
                except IndexError:
                    sm.conflicts.append((ip, "decode past end")); break
                clash = [b for b in range(ip + 1, ip + ins.length) if b in sm.owner or b in sm.insns]
                if clash:
                    if self._try_evict(sm, sm.owner.get(clash[0], clash[0]), root):
                        continue
                    sm.conflicts.append((ip, f"insn overlaps decoded byte {clash[0]:04x} (root {root:04x})")); break
                if ins.flow == BAD:
                    sm.conflicts.append((ip, f"bad opcode {ins.raw.hex()} (root {root:04x})")); break
                sm.insns[ip] = ins
                sm.root_of[ip] = root
                for b in range(ip, ip + ins.length):
                    sm.owner[b] = ip
                if self._side_effects(sm, ins):
                    break
                if ins.flow in (JCC_,):
                    work.append(ins.target)
                elif ins.flow == CALL:
                    sm.funcs.add(ins.target); work.append(ins.target)
                elif ins.flow == JMP:
                    work.append(ins.target)
                if ins.flow in TERMINATORS:
                    break
                ip += ins.length

    def _reloc_at(self, sm, ins, size):
        """Relocation covering the last `size` bytes of the instruction (the immediate)."""
        return sm.relocs.get(ins.ip + ins.length - size)

    def _side_effects(self, sm, ins):
        m = sm.mod
        if ins.flow in (CALLF, JMPF):
            r = self._reloc_at(sm, ins, 4)
            rs = self._reloc_at(sm, ins, 2)
            if r is None and rs is not None and rs.kind == "internal" and rs.src == 2:
                # offset in the instruction, only the selector is fixed up
                off = struct.unpack_from("<H", ins.raw, ins.length - 4)[0]
                self.add_root(m.name, rs.target[0], off, "confirmed")
            elif r is None:
                sm.indirect.append((ins.ip, "far call without relocation: " + ins.text()))
            elif r.kind == "internal":
                self.add_root(m.name, r.target[0], r.target[1], "confirmed")
            else:
                sm.ext_calls[r.target] += 1
                return r.target in NORETURN
        elif ins.flow == IJMP:
            op = ins.ops[0]
            if op.kind == "mem" and op.seg == "CS" and op.base in ("BX", "SI", "DI"):
                self._jump_table(sm, ins, op.disp)
            else:
                sm.indirect.append((ins.ip, ins.text()))
        elif ins.flow in (ICALL, ICALLF, IJMPF):
            sm.indirect.append((ins.ip, ins.text()))

    def _jump_table(self, sm, ins, tab):
        """MSC switch: entries are near offsets inside this segment; stop at the first one that
        isn't plausible or that overlaps already decoded code which is not an instruction start."""
        sm.table_sites[ins.ip] = tab
        count = self._table_bound(sm, ins)
        p, n = tab, 0
        targets = []
        if count:
            for k in range(count):
                targets.append(struct.unpack_from("<H", sm.code, tab + 2 * k)[0])
            p = tab + 2 * count
            n = 1 << 30
        sm.table_sites[ins.ip] = (tab, count)
        while p + 2 <= len(sm.code) and n < 512:
            if p in sm.owner and n > 0:
                break
            t = struct.unpack_from("<H", sm.code, p)[0]
            if t >= len(sm.code) or t < 2 or (tab <= t < p + 2):
                break
            targets.append(t); p += 2; n += 1
        # mark table bytes as data so nothing decodes over them
        for b in range(tab, tab + 2 * len(targets)):
            sm.owner.setdefault(b, -1)
        for t in targets:
            self.add_root(sm.mod.name, sm.seg.num, t, "table", func=False)

    def _table_bound(self, sm, ins):
        """MSC switch: CMP AX,n ; JA/JBE ... ; ADD AX,AX ; XCHG AX,BX ; JMP CS:[BX+tab] -> n+1."""
        ip = ins.ip
        for _ in range(6):
            if ip - 1 not in sm.owner or sm.owner[ip - 1] < 0:
                return None
            ip = sm.owner[ip - 1]
            p = sm.insns.get(ip)
            if p is None:
                return None
            if p.mnem == "CMP" and p.ops[0].kind == "reg16" and p.ops[1].kind == "imm":
                return p.ops[1].val + 1
            if p.flow not in ("seq", "jcc", "jmp"):
                return None
        return None

    # ---------------------------------------------------------------- gaps
    def fill_gaps(self):
        changed = True
        while changed:
            changed = False
            for sm in self.maps.values():
                ip = 0
                n = len(sm.code)
                while ip < n:
                    if ip in sm.owner:
                        ip += 1; continue
                    if ip not in sm.roots and ip not in sm.rejected_ips and self._plausible_entry(sm, ip):
                        self.add_root(sm.mod.name, sm.seg.num, ip, "gap")
                        if ip in sm.roots:
                            self.run(); changed = True
                        else:
                            sm.rejected_ips.add(ip)
                    ip += 1

    # ---------------------------------------------------------------- report
    def report(self, dst, listing):
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        out = []
        w = out.append
        tot_code = tot_dec = tot_ins = tot_func = tot_conf = 0
        mn = collections.Counter()
        for (mname, sn), sm in sorted(self.maps.items()):
            n = len(sm.code)
            dec = sum(1 for b in range(n) if sm.owner.get(b, -2) >= 0)
            data = sum(1 for b in range(n) if sm.owner.get(b) == -1)
            undec = n - dec - data
            # gaps that are not just padding
            gaps, b = [], 0
            while b < n:
                if b in sm.owner:
                    b += 1; continue
                e = b
                while e < n and e not in sm.owner:
                    e += 1
                chunk = sm.code[b:e]
                if chunk.strip(b"\x00\x90\xcc"):
                    gaps.append((b, e))
                b = e
            for ins in sm.insns.values():
                mn[ins.mnem] += 1
            tot_code += n; tot_dec += dec; tot_ins += len(sm.insns); tot_func += len(sm.funcs)
            tot_conf += len(sm.conflicts)
            w(f"== {mname} seg{sn}: {n} bytes, code {dec} ({100 * dec / max(n, 1):.1f}%), table data {data}, "
              f"undecoded {undec}, insns {len(sm.insns)}, funcs {len(sm.funcs)}, roots "
              + ", ".join(f"{k} {v}" for k, v in collections.Counter(sm.roots.values()).items())
              + f", rejected {len(sm.rejected)}, evicted {len(sm.evicted)}, conflicts {len(sm.conflicts)}, indirect {len(sm.indirect)}, jump tables {len(sm.table_sites)}")
            for g in gaps[:40]:
                w(f"   gap {g[0]:04x}-{g[1]:04x} ({g[1] - g[0]} bytes)")
            for c in sm.conflicts[:40]:
                w(f"   CONFLICT {c[0]:04x}: {c[1]}")
            for ip, t in sm.indirect[:60]:
                w(f"   indirect {ip:04x}: {t}")
            if listing:
                self._listing(sm, os.path.join(os.path.dirname(dst), f"{mname}_seg{sn}.lst"))
        w("")
        w(f"TOTAL code bytes {tot_code}, decoded {tot_dec} ({100 * tot_dec / tot_code:.1f}%), insns {tot_ins}, "
          f"funcs {tot_func}, conflicts {tot_conf}")
        w("386/x87 instructions used: " + ", ".join(
            f"{k} {v}" for k, v in sorted(mn.items()) if k.startswith(("F", "MOVZX", "MOVSX", "SHLD", "SHRD", "BS", "BT", "SET", "CDQ", "CWDE", "PUSHAD", "POPAD", "LFS", "LGS", "LSS"))
            or k.endswith(("D", "_A32")) and k not in ("ADD", "AND", "CWD", "LEAD")))
        o32 = sum(1 for sm in self.maps.values() for i in sm.insns.values() if i.o32)
        w(f"instructions with 32-bit operands: {o32}")
        w("mnemonics: " + ", ".join(f"{k} {v}" for k, v in mn.most_common()))
        open(dst, "w", encoding="utf-8", newline="\n").write("\n".join(out) + "\n")
        print("\n".join(l for l in out if l.startswith(("==", "TOTAL", "386", "instructions"))))

    def _listing(self, sm, path):
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            ip, n = 0, len(sm.code)
            while ip < n:
                if ip in sm.insns:
                    ins = sm.insns[ip]
                    if ip in sm.funcs:
                        f.write(f"\n; ---- func {sm.mod.name}:{sm.seg.num}:{ip:04x} ({sm.roots.get(ip, 'call')})\n")
                    elif ip in sm.roots:
                        f.write(f"; label ({sm.roots[ip]})\n")
                    note = ""
                    r = None
                    for k in range(ins.length):
                        r = sm.relocs.get(ip + k) or r
                    if r:
                        note = f"   ; fixup {r.kind} {r.target}"
                    f.write(f"{sm.seg.num}:{ip:04x}  {ins.raw.hex():22s} {ins.text()}{note}\n")
                    ip += ins.length
                else:
                    e = ip
                    while e < n and e not in sm.insns:
                        e += 1
                    f.write(f"{sm.seg.num}:{ip:04x}  db {e - ip} bytes {'(table)' if sm.owner.get(ip) == -1 else ''}\n")
                    ip = e


def export_map(m, path):
    """Code map for the run-time recompiler: per code segment, a bitmap of instruction starts and
    the entry labels (function starts and every root). Addresses only, no game bytes."""
    out = ["/* Generated by tools/x86/x86map.py --export. Code map: addresses only, no game bytes. */",
           '#include "hippo_map.h"', ""]
    rows = []
    for (mod, segn), sm in sorted(m.maps.items()):
        size = len(sm.code)
        bits = bytearray((size + 7) // 8)
        for ip in sm.insns:
            bits[ip >> 3] |= 1 << (ip & 7)
        labels = sorted(set(sm.funcs) | set(sm.roots))
        labels = [ip for ip in labels if ip in sm.insns]
        funcs = sorted(ip for ip in sm.funcs if ip in sm.insns)
        tag = f"{mod}_{segn}"
        out.append(f"static const uint8_t bits_{tag}[{len(bits)}] = {{")
        for i in range(0, len(bits), 24):
            out.append("    " + ",".join(f"0x{b:02x}" for b in bits[i:i + 24]) + ",")
        out.append("};")
        for name, arr in (("labels", labels), ("funcs", funcs)):
            out.append(f"static const uint16_t {name}_{tag}[{max(1, len(arr))}] = {{")
            for i in range(0, len(arr), 16):
                out.append("    " + ",".join(f"0x{v:04x}" for v in arr[i:i + 16]) + ",")
            if not arr:
                out.append("    0")
            out.append("};")
        rows.append(f'    {{ "{mod}", {segn}, {size}, bits_{tag}, labels_{tag}, {len(labels)}, funcs_{tag}, {len(funcs)} }},')
    out.append("const HippoSegMap hippo_map[] = {")
    out += rows
    out.append("};")
    out.append(f"const int hippo_map_count = {len(rows)};")
    with open(path, "w", newline="\n") as f:
        f.write("\n".join(out) + "\n")
    print("code map written to", path)


def main():
    game = sys.argv[1]
    m = Mapper(game)
    m.seed_static()
    m.load_seeds(os.path.join(HERE, "seeds.txt"))
    m.run()
    m.fill_gaps()
    m.report(os.path.join("build", "map", "report.txt"), "--listing" in sys.argv)
    if "--export" in sys.argv:
        export_map(m, sys.argv[sys.argv.index("--export") + 1])


if __name__ == "__main__":
    main()
