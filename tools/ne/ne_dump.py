"""Summarise the game's NE modules: segments, entries, fixups and imported APIs.

Usage: python tools/ne/ne_dump.py <game folder> [out file]
Writes a text report (default build/ne/report.txt). The report quotes no game bytes.
"""
import collections
import os
import sys

sys.path.insert(0, os.path.dirname(__file__))
from neformat import parse, SRC_NAMES  # noqa: E402

MODULE_FILES = ["T&PHIPPC.EXE", "JUNGU02.DLL", "JUNGA02.DLL", "JUNGS02.DLL", "JUNGR02.DLL"]


def load_api():
    api = {}
    for line in open(os.path.join(os.path.dirname(__file__), "win16_api.txt"), encoding="utf-8"):
        if line.startswith("#"):
            continue
        p = line.split(None, 4)
        api[(p[0], int(p[1]))] = (p[2], int(p[3]), p[4].strip())
    return api


def main():
    game = sys.argv[1]
    dst = sys.argv[2] if len(sys.argv) > 2 else os.path.join("build", "ne", "report.txt")
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    api = load_api()
    mods = {}
    for fn in MODULE_FILES:
        m = parse(os.path.join(game, fn))
        mods[m.name] = m
    out = []
    w = out.append
    used = collections.defaultdict(collections.Counter)  # (module, ordinal/name) -> count by user
    for m in mods.values():
        w(f"== {m.name}  ({os.path.basename(m.path)})  {'DLL' if m.is_dll else 'EXE'}  flags={m.flags:04x} "
          f"expver={m.expver:04x}")
        w(f"   desc: {m.description}")
        w(f"   entry {m.entry_cs}:{m.entry_ip:04x}  stack {m.ss}:{m.sp:04x} size {m.stack:04x}  heap {m.heap:04x}  "
          f"autodata seg {m.autodata}")
        w(f"   imports: {', '.join(m.modules)}")
        for s in m.segments:
            kinds = collections.Counter((SRC_NAMES.get(r.src, r.src), r.kind) for r in s.relocs)
            w(f"   seg{s.num} {'DATA' if s.is_data else 'CODE'} len={s.file_len:5x} alloc={s.minalloc:5x} "
              f"flags={s.flags:04x} relocs={len(s.relocs)}  " +
              ", ".join(f"{a}/{b}:{n}" for (a, b), n in sorted(kinds.items())))
            for r in s.relocs:
                if r.kind in ("ordinal", "name"):
                    used[(r.target[0], r.target[1])][m.name] += 1
                if r.kind == "osfixup":
                    used[("OSFIXUP", r.target[0])][m.name] += 1
        w("   exports:")
        for o, e in sorted(m.entries.items()):
            w(f"     @{o:<3} {e.name or '-':40s} seg{e.seg}:{e.off:04x} {'movable' if e.movable else 'fixed'} "
              f"flags={e.flags:02x}")
        w("")
    w("== Imports used (target: users)")
    for (mod, o), c in sorted(used.items(), key=lambda x: (x[0][0], str(x[0][1]))):
        nm = ""
        if (mod, o) in api:
            nm, nb, args = api[(mod, o)]
            nm = f"{nm}({args}) argbytes={nb}"
        elif mod in mods and isinstance(o, int) and o in mods[mod].entries:
            nm = mods[mod].entries[o].name or ""
        w(f"   {mod:9s} {str(o):>5}  {nm:60s} " + " ".join(f"{k}x{v}" for k, v in c.items()))
    w("")
    by_mod = collections.Counter(k[0] for k in used)
    w("== Count of distinct imports per module: " + ", ".join(f"{k} {v}" for k, v in sorted(by_mod.items())))
    open(dst, "w", encoding="utf-8", newline="\n").write("\n".join(out) + "\n")
    print(dst)


if __name__ == "__main__":
    main()
