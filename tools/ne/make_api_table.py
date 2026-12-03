"""Build tools/ne/win16_api.txt (module ordinal name argbytes args) from Wine .spec files.

Usage: python tools/ne/make_api_table.py <spec dir>
The ordinal numbers, names and argument types of the Windows 3.1 API are interface facts; the
spec files come from the Wine project (https://gitlab.winehq.org/wine/wine, dlls/*16/*.spec).
Only the modules the game imports are kept.
"""
import os
import re
import sys

MODS = {"krnl386.exe16": "KERNEL", "user.exe16": "USER", "gdi.exe16": "GDI",
        "mmsystem.dll16": "MMSYSTEM", "shell.dll16": "SHELL", "toolhelp.dll16": "TOOLHELP",
        "win87em.dll16": "WIN87EM"}
SIZE = {"word": 2, "s_word": 2, "long": 4, "ptr": 4, "str": 4, "segptr": 4, "segstr": 4}


def main():
    src = sys.argv[1]
    out = []
    for fn, mod in MODS.items():
        for line in open(os.path.join(src, fn + ".spec"), encoding="utf-8"):
            line = line.split("#")[0].strip()
            m = re.match(r"^(\d+)\s+(pascal|stub|variable|equate|cdecl|varargs)?\s*(.*)$", line)
            if not m or not m.group(2):
                continue
            ordn, conv, rest = int(m.group(1)), m.group(2), m.group(3)
            rest = re.sub(r"^(-\S+\s+)+", "", rest)
            if conv in ("stub", "variable", "equate"):
                name = rest.split()[0] if rest else f"ORD_{ordn}"
                out.append((mod, ordn, name, -1, conv)); continue
            mm = re.match(r"(\w+)\s*\(([^)]*)\)", rest)
            if not mm:
                continue
            name, args = mm.group(1), mm.group(2).split()
            nb = sum(SIZE.get(a, 0) for a in args)
            if conv in ("cdecl", "varargs"):
                nb = -2          # caller pops the arguments
            name = name.lstrip("_") if name in ("_wsprintf",) else name
            out.append((mod, ordn, name, nb, " ".join(args) or "-"))
    dst = os.path.join(os.path.dirname(__file__), "win16_api.txt")
    with open(dst, "w", encoding="utf-8", newline="\n") as f:
        f.write("# module ordinal name argbytes(-1 = not a function, -2 = cdecl: caller pops) args\n")
        f.write("# Source: Wine project .spec files (ordinals, names, argument types only).\n")
        for r in out:
            f.write(f"{r[0]} {r[1]} {r[2]} {r[3]} {r[4]}\n")
    print(dst, len(out))


if __name__ == "__main__":
    main()
