"""Pixel-block logo for the README: docs/images/logo.svg (our own artwork, no game graphics).

Usage: python tools/make_logo.py
"""
import os

FONT = {
    "H": ["10001", "10001", "10001", "11111", "10001", "10001", "10001"],
    "I": ["11111", "00100", "00100", "00100", "00100", "00100", "11111"],
    "P": ["11110", "10001", "10001", "11110", "10000", "10000", "10000"],
    "O": ["01110", "10001", "10001", "10001", "10001", "10001", "01110"],
    "R": ["11110", "10001", "10001", "11110", "10100", "10010", "10001"],
    "E": ["11111", "10000", "10000", "11110", "10000", "10000", "11111"],
    "C": ["01110", "10001", "10000", "10000", "10000", "10001", "01110"],
    "M": ["10001", "11011", "10101", "10101", "10001", "10001", "10001"],
    " ": ["00000"] * 7,
}

W, H = 840, 270


def cells(text, x0, y0, size, gap=1):
    """(x, y) of every lit cell, plus a set of (col, row) for neighbour tests"""
    out = []
    grid = set()
    col0 = 0
    for ch in text:
        g = FONT[ch]
        for r, row in enumerate(g):
            for c, bit in enumerate(row):
                if bit == "1":
                    out.append((x0 + (col0 + c) * size, y0 + r * size, col0 + c, r))
                    grid.add((col0 + c, r))
        col0 += len(g[0]) + gap
    return out, grid, col0 - gap


def text_width(text, size, gap=1):
    return (sum(len(FONT[ch][0]) for ch in text) + gap * (len(text) - 1)) * size


def rects(cs, dx, dy, w, h):
    return "".join(f'<rect x="{x + dx}" y="{y + dy}" width="{w}" height="{h}"/>' for x, y, *_ in cs)


def word(svg, text, y0, size, fill, outline, shadow, highlight=True):
    x0 = (W - text_width(text, size)) // 2
    cs, grid, _ = cells(text, x0, y0, size)
    pad = max(2, size // 5)
    svg.append(f'<g fill="{shadow}">{rects(cs, pad * 2 - pad, pad * 2 - pad, size + pad * 2, size + pad * 2)}</g>')
    svg.append(f'<g fill="{outline}">{rects(cs, -pad, -pad, size + pad * 2, size + pad * 2)}</g>')
    svg.append(f'<g fill="{fill}">{rects(cs, 0, 0, size, size)}</g>')
    if highlight:
        top = [c for c in cs if (c[2], c[3] - 1) not in grid]
        svg.append(f'<g fill="#ffffff" fill-opacity="0.55">{rects(top, 0, 0, size, max(2, size // 4))}</g>')


def leaf(svg, x, y, s, flip=False):
    """a small pixel leaf (our own shape)"""
    pat = ["00110", "01111", "11111", "11110", "01100", "10000"]
    out = []
    for r, row in enumerate(pat):
        for c, bit in enumerate(row):
            if bit == "1":
                cc = 4 - c if flip else c
                out.append(f'<rect x="{x + cc * s}" y="{y + r * s}" width="{s}" height="{s}"/>')
    svg.append(f'<g fill="#3fae4a">{"".join(out)}</g>')


def main():
    svg = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}" role="img" aria-label="Hippo Hop Recomp">',
           "<title>Hippo Hop Recomp</title>",
           "<defs>",
           '<linearGradient id="water" gradientUnits="userSpaceOnUse" x1="0" y1="40" x2="0" y2="140">'
           '<stop offset="0" stop-color="#b8f6ff"/><stop offset="0.45" stop-color="#3ec4f0"/><stop offset="1" stop-color="#1c6fc4"/></linearGradient>',
           '<linearGradient id="jungle" gradientUnits="userSpaceOnUse" x1="262" y1="0" x2="578" y2="0">'
           '<stop offset="0" stop-color="#d9ff6e"/><stop offset="1" stop-color="#46c35a"/></linearGradient>',
           "</defs>"]
    word(svg, "HIPPO HOP", 40, 13, "url(#water)", "#0b2233", "#0b2233")
    word(svg, "RECOMP", 172, 9, "url(#jungle)", "#10301a", "#10301a", highlight=False)
    # ripples under the title
    for x, w in ((180, 64), (600, 54), (395, 40)):
        svg.append(f'<g fill="#3ec4f0" fill-opacity="0.7"><rect x="{x}" y="248" width="{w}" height="4"/>'
                   f'<rect x="{x + 8}" y="256" width="{w - 16}" height="4"/></g>')
    leaf(svg, 22, 74, 7)
    leaf(svg, 782, 64, 7, flip=True)
    leaf(svg, 228, 178, 5, flip=True)
    leaf(svg, 588, 182, 5)
    svg.append("</svg>")
    path = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "docs", "images", "logo.svg")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(svg) + "\n")
    print("written", path)


if __name__ == "__main__":
    main()
