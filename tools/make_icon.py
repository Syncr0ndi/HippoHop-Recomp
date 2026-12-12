"""The exe's own icon (our artwork, not the game's): a pixel hippo peeking out of the water.

Usage: python tools/make_icon.py   -> res/hippohop.ico (16-256 px) and build/icon_preview.png
"""
import os
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
N = 32

BODY, LIGHT, SHADE, OUTLINE = (138, 127, 214), (184, 176, 240), (104, 92, 186), (43, 31, 79)
WHITE, BLACK, NOSE, PINK = (255, 255, 255), (20, 14, 40), (60, 44, 110), (240, 150, 190)
WATER, WATER_D, FOAM = (62, 196, 240), (28, 111, 196), (184, 246, 255)


def inside(x, y, cx, cy, rx, ry):
    return ((x - cx) / rx) ** 2 + ((y - cy) / ry) ** 2 <= 1.0


def hippo(x, y):
    """the hippo's shape: head, snout, ears"""
    return (inside(x, y, 15.5, 13, 10.5, 8.5) or inside(x, y, 15.5, 21, 13.5, 7.5)
            or inside(x, y, 7.5, 5.5, 3.2, 3.2) or inside(x, y, 23.5, 5.5, 3.2, 3.2))


def main():
    px = [[None] * N for _ in range(N)]
    for y in range(N):
        for x in range(N):
            cx, cy = x + 0.5, y + 0.5
            if hippo(cx, cy):
                c = BODY
                if cy < 12 and inside(cx, cy, 13, 9, 6, 4):
                    c = LIGHT                         # shine on the forehead
                if inside(cx, cy, 15.5, 24, 12, 4) and cy > 24:
                    c = SHADE                         # under the snout
                if inside(cx, cy, 7.5, 5.5, 1.6, 1.6) or inside(cx, cy, 23.5, 5.5, 1.6, 1.6):
                    c = PINK                          # inner ears
                px[y][x] = c
    for (ex, ey) in ((10.5, 12), (20.5, 12)):        # eyes
        for y in range(N):
            for x in range(N):
                if inside(x + 0.5, y + 0.5, ex, ey, 2.4, 2.6):
                    px[y][x] = WHITE
                if inside(x + 0.5, y + 0.5, ex + 0.6, ey + 0.4, 1.1, 1.3):
                    px[y][x] = BLACK
    for (nx, ny) in ((10.5, 19.5), (20.5, 19.5)):    # nostrils
        for y in range(N):
            for x in range(N):
                if inside(x + 0.5, y + 0.5, nx, ny, 1.8, 1.3):
                    px[y][x] = NOSE
    # outline: shape pixels next to the outside
    out = [row[:] for row in px]
    for y in range(N):
        for x in range(N):
            if px[y][x] is None:
                continue
            for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1)):
                xx, yy = x + dx, y + dy
                if not (0 <= xx < N and 0 <= yy < N) or px[yy][xx] is None:
                    out[y][x] = OUTLINE
                    break
    # water across the bottom, with foam where it meets the hippo
    for y in range(25, N):
        for x in range(N):
            wave = 25 + (1 if (x // 3) % 2 else 0)
            if y >= wave:
                out[y][x] = WATER if y < 29 else WATER_D
                if y == wave:
                    out[y][x] = FOAM
    img = Image.new("RGBA", (N, N), (0, 0, 0, 0))
    for y in range(N):
        for x in range(N):
            if out[y][x] is not None:
                img.putpixel((x, y), out[y][x] + (255,))
    os.makedirs(os.path.join(ROOT, "res"), exist_ok=True)
    big = img.resize((256, 256), Image.NEAREST)
    sizes = [(16, 16), (24, 24), (32, 32), (48, 48), (64, 64), (128, 128), (256, 256)]
    frames = [img.resize(s, Image.NEAREST if s[0] % 32 == 0 else Image.LANCZOS) for s in sizes]
    frames[-1].save(os.path.join(ROOT, "res", "hippohop.ico"), format="ICO", sizes=sizes, append_images=frames[:-1])
    os.makedirs(os.path.join(ROOT, "build"), exist_ok=True)
    big.save(os.path.join(ROOT, "build", "icon_preview.png"))
    print("written res/hippohop.ico")


if __name__ == "__main__":
    main()
