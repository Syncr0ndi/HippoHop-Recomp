"""Parser for 16-bit Windows NE ("New Executable") modules.

parse(path) -> Module with segments, relocations (chains expanded), entry table, names and
imports. Nothing here is game-specific; the game files are only read, never stored.

Relocation sources (`Reloc.src`):
  LOBYTE 0, SELECTOR 2, FARPTR 3, OFFSET 5
Relocation targets (`Reloc.kind`):
  "internal" (seg, off)        - a far/near reference to this module's own segment
  "ordinal"  (module, ordinal) - an imported function by ordinal
  "name"     (module, name)    - an imported function by name
  "osfixup"  (fixtype,)        - floating point fixups (WIN87EM style), patched by the loader
"""
import struct
from dataclasses import dataclass, field

SRC_NAMES = {0: "LOBYTE", 2: "SELECTOR", 3: "FARPTR", 5: "OFFSET", 11: "FAR48", 13: "OFFSET32"}
SRC_SIZE = {0: 1, 2: 2, 3: 4, 5: 2, 11: 6, 13: 4}


@dataclass
class Reloc:
    seg: int            # 1-based segment the fixup lives in
    off: int            # offset of the patched bytes inside that segment
    src: int            # source type (see SRC_NAMES)
    kind: str           # internal / ordinal / name / osfixup
    target: tuple
    additive: bool


@dataclass
class Segment:
    num: int
    file_off: int
    file_len: int
    flags: int
    minalloc: int
    data: bytearray = None          # file bytes, zero-padded to minalloc
    relocs: list = field(default_factory=list)

    @property
    def is_data(self):
        return bool(self.flags & 1)


@dataclass
class Entry:
    ordinal: int
    seg: int
    off: int
    flags: int
    movable: bool
    name: str = None


@dataclass
class Module:
    path: str
    name: str
    description: str
    flags: int
    entry_cs: int
    entry_ip: int
    ss: int
    sp: int
    autodata: int
    heap: int
    stack: int
    expver: int
    modules: list
    segments: list
    entries: dict           # ordinal -> Entry
    names: dict             # name -> ordinal

    @property
    def is_dll(self):
        return bool(self.flags & 0x8000)


def _pstr(d, p):
    n = d[p]
    return d[p + 1:p + 1 + n].decode("latin-1"), p + 1 + n


def parse(path):
    d = open(path, "rb").read()
    if d[:2] != b"MZ":
        raise ValueError(f"{path}: not an MZ file")
    ne = struct.unpack_from("<I", d, 0x3C)[0]
    if d[ne:ne + 2] != b"NE":
        raise ValueError(f"{path}: not an NE module")
    H = lambda o: struct.unpack_from("<H", d, ne + o)[0]
    flags = H(0x0C)
    autodata = H(0x0E)
    heap, stack = H(0x10), H(0x12)
    ip, cs = H(0x14), H(0x16)
    sp, ss = H(0x18), H(0x1A)
    nseg, nmod = H(0x1C), H(0x1E)
    nrlen = H(0x20)
    segtab, rsrctab, restab, modtab, imptab = (ne + H(x) for x in (0x22, 0x24, 0x26, 0x28, 0x2A))
    nrtab = struct.unpack_from("<I", d, ne + 0x2C)[0]
    enttab, entlen = ne + H(0x04), H(0x06)
    align = H(0x32) or 9
    expver = H(0x3E)

    modules = []
    for i in range(nmod):
        o = struct.unpack_from("<H", d, modtab + 2 * i)[0]
        modules.append(_pstr(d, imptab + o)[0])

    def impname(o):
        return _pstr(d, imptab + o)[0]

    # names
    names = {}
    p = restab
    modname, p = _pstr(d, p); p += 2
    while d[p]:
        n, p = _pstr(d, p); names[n] = struct.unpack_from("<H", d, p)[0]; p += 2
    desc = ""
    p = nrtab
    if nrlen:
        desc, p = _pstr(d, p); p += 2
        while p < nrtab + nrlen and d[p]:
            n, p = _pstr(d, p); names[n] = struct.unpack_from("<H", d, p)[0]; p += 2

    # entry table
    entries, ordn, p = {}, 1, enttab
    while p < enttab + entlen:
        cnt = d[p]
        if cnt == 0:
            break
        typ = d[p + 1]; p += 2
        if typ == 0:
            ordn += cnt; continue
        for _ in range(cnt):
            if typ == 0xFF:
                fl = d[p]; sg = d[p + 3]; of = struct.unpack_from("<H", d, p + 4)[0]; p += 6
                entries[ordn] = Entry(ordn, sg, of, fl, True)
            else:
                fl = d[p]; of = struct.unpack_from("<H", d, p + 1)[0]; p += 3
                entries[ordn] = Entry(ordn, typ, of, fl, False)
            ordn += 1
    for n, o in names.items():
        if o in entries:
            entries[o].name = n

    segments = []
    for i in range(nseg):
        so, sl, fl, ma = struct.unpack_from("<HHHH", d, segtab + 8 * i)
        foff = so << align
        flen = sl if sl or not so else 0x10000
        size = max(flen, ma if ma else (0x10000 if so == 0 and sl == 0 else 0))
        seg = Segment(i + 1, foff, flen, fl, ma)
        data = bytearray(size)
        if so:
            data[:flen] = d[foff:foff + flen]
        seg.data = data
        if fl & 0x100 and so:
            q = foff + flen
            nrel = struct.unpack_from("<H", d, q)[0]; q += 2
            for k in range(nrel):
                src, rf, off, a, b = struct.unpack_from("<BBHHH", d, q + 8 * k)
                kind = rf & 3
                if kind == 0:
                    segn = a & 0xFF
                    if segn == 0xFF:
                        e = entries[b]; tgt = (e.seg, e.off)
                    else:
                        tgt = (segn, b)
                    kname = "internal"
                elif kind == 1:
                    kname, tgt = "ordinal", (modules[a - 1], b)
                elif kind == 2:
                    kname, tgt = "name", (modules[a - 1], impname(b))
                else:
                    kname, tgt = "osfixup", (a,)
                additive = bool(rf & 4)
                # expand the chain: each non-additive fixup site holds the offset of the next site
                o2, seen = off, set()
                while True:
                    seg.relocs.append(Reloc(i + 1, o2, src, kname, tgt, additive))
                    if additive or kname == "osfixup":
                        break
                    if src == 0:  # LOBYTE: no chaining
                        break
                    nxt = struct.unpack_from("<H", data, o2)[0]
                    if nxt == 0xFFFF or nxt in seen or nxt >= len(data):
                        break
                    seen.add(o2); o2 = nxt
        segments.append(seg)

    return Module(path, modname, desc, flags, cs, ip, ss, sp, autodata, heap, stack, expver,
                  modules, segments, entries, names)
