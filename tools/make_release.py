"""Build the release folder and zip, and check it ships nothing it shouldn't.

Usage: python tools/make_release.py <game folder for the scan> [version]
  -> dist/HippoHop-<version>/ and dist/hippohop-<version>-windows-x64.zip

Checks (the release fails if any is found):
  * game bytes: 24-byte high-variety windows from every file of the player's game folder must not
    appear in any release file (known harmless matches are listed in ALLOWED);
  * personal paths: user names / build folders must not appear (ASCII or UTF-16).
"""
import glob
import os
import shutil
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FILES = [("out/hippohop.exe", "hippohop.exe"), ("out/libtcc.dll", "libtcc.dll"),
         ("release/README.txt", "README.txt"), ("release/TinyCC-NOTICE.txt", "TinyCC-NOTICE.txt"),
         ("out/_deps/tinycc-src/COPYING", "TinyCC-LGPL-2.1.txt"), ("LICENSE", "LICENSE.txt")]
# matches that are not game content: Windows API names, the standard DOS stub, font glyph-index
# runs, and the code map's sorted address lists that coincide with a jump table of addresses
ALLOWED = [b"waveOut", b"midiOut", b"This program cannot be run in DOS mode", b"\x0e\x1f\xba\x0e\x00\xb4\t\xcd!"]
def personal_strings():
    """this machine's user names and folders, found at run time (never written into the repo)"""
    out = {"C:\\Users", "C:/Users"}
    for v in ("USERNAME", "USER"):
        if os.environ.get(v):
            out.add(os.environ[v])
    home = os.path.expanduser("~")
    out.add(os.path.basename(home))
    for p in (home, os.path.dirname(ROOT)):        # the home folder and the folder holding the repo
        out.add(p); out.add(p.replace("\\", "/")); out.add(os.path.basename(p))
    return sorted(s for s in out if len(s) >= 4)


PERSONAL = personal_strings()


def windows(data, count=800):
    step = max(1, len(data) // count)
    for i in range(0, len(data) - 24, step):
        w = data[i:i + 24]
        if len(set(w)) >= 12:
            yield i, w


def allowed(w, blob, at):
    ctx = blob[max(0, at - 64):at + 88]
    if any(a in ctx for a in ALLOWED):
        return True
    if w.count(b"\x00") >= 10:          # UTF-16 runs of consecutive characters (font tables)
        return True
    # a run of ascending 16-bit values = an address list (code map labels)
    vals = [w[k] | (w[k + 1] << 8) for k in range(0, 24, 2)]
    if all(b > a for a, b in zip(vals, vals[1:])):
        return True
    return False


def main():
    game = sys.argv[1]
    version = sys.argv[2] if len(sys.argv) > 2 else "test"
    dist = os.path.join(ROOT, "dist", f"HippoHop-{version}")
    shutil.rmtree(dist, ignore_errors=True)
    os.makedirs(dist)
    for src, dst in FILES:
        shutil.copyfile(os.path.join(ROOT, src), os.path.join(dist, dst))
    blobs = {dst: open(os.path.join(dist, dst), "rb").read() for _, dst in FILES}

    bad = 0
    checked = 0
    for f in glob.glob(os.path.join(game, "*")):
        if os.path.isdir(f):
            continue
        data = open(f, "rb").read()
        for i, w in windows(data):
            checked += 1
            for name, blob in blobs.items():
                at = blob.find(w)
                if at >= 0 and not allowed(w, blob, at):
                    bad += 1
                    print(f"GAME BYTES: {os.path.basename(f)}+{i:X} in {name}+{at:X}")
    if checked < 1000:
        raise SystemExit("scan read too little data - wrong game folder?")
    for name, blob in blobs.items():
        for p in PERSONAL:
            for enc in (p.encode(), p.encode("utf-16le")):
                if enc in blob:
                    bad += 1
                    print(f"PERSONAL PATH {p!r} in {name}")
    print(f"scanned {checked} windows from the game files: {bad} problems")
    if bad:
        raise SystemExit(1)

    zpath = os.path.join(ROOT, "dist", f"hippohop-{version}-windows-x64.zip")
    with zipfile.ZipFile(zpath, "w", zipfile.ZIP_DEFLATED) as z:
        for _, dst in FILES:
            z.write(os.path.join(dist, dst), f"HippoHop/{dst}")
    print("release:", zpath, os.path.getsize(zpath) // 1024, "KB")


if __name__ == "__main__":
    main()
