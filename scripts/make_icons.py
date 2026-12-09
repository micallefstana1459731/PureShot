"""Regenerates assets/pureshot.ico and assets/pureshot-paused.ico from the logo geometry.

The shapes mirror assets/logo.svg (120x120 design grid). Each size is rendered with 8x
supersampling; sizes <= 24 px use the simplified mark (no crop corners) from logo-small.svg.

Usage: python scripts/make_icons.py   (requires Pillow)
"""
from pathlib import Path

from PIL import Image, ImageDraw

SIZES = [16, 20, 24, 32, 40, 48, 64, 128, 256]
SS = 8  # supersampling factor
GRID = 120.0

PALETTES = {
    "pureshot.ico": {"fill": (0x14, 0xB8, 0xA6), "border": (0x0F, 0x76, 0x6E)},
    "pureshot-paused.ico": {"fill": (0x94, 0xA3, 0xB8), "border": (0x64, 0x74, 0x8B)},
}
WHITE = (255, 255, 255, 255)


def cubic(p0, p1, p2, p3, steps=48):
    pts = []
    for i in range(1, steps + 1):
        t = i / steps
        u = 1 - t
        pts.append((
            u**3 * p0[0] + 3 * u * u * t * p1[0] + 3 * u * t * t * p2[0] + t**3 * p3[0],
            u**3 * p0[1] + 3 * u * u * t * p1[1] + 3 * u * t * t * p2[1] + t**3 * p3[1],
        ))
    return pts


def shield():
    # M60 6 L104 22 V58 C104 86 85 106 60 116 C35 106 16 86 16 58 V22 Z
    pts = [(60, 6), (104, 22), (104, 58)]
    pts += cubic((104, 58), (104, 86), (85, 106), (60, 116))
    pts += cubic((60, 116), (35, 106), (16, 86), (16, 58))
    pts += [(16, 22)]
    return pts


def quad(p0, c, p1, steps=24):
    return [((1 - t) ** 2 * p0[0] + 2 * (1 - t) * t * c[0] + t * t * p1[0],
             (1 - t) ** 2 * p0[1] + 2 * (1 - t) * t * c[1] + t * t * p1[1])
            for t in (i / steps for i in range(1, steps + 1))]


def sparkle(reach):
    # Four-point star centred at (60, 58); `reach` is the tip distance.
    cx, cy, k = 60.0, 58.0, 2.0
    top, right, bottom, left = (cx, cy - reach), (cx + reach, cy), (cx, cy + reach), (cx - reach, cy)
    pts = [top]
    pts += quad(top, (cx + k, cy - k), right)
    pts += quad(right, (cx + k, cy + k), bottom)
    pts += quad(bottom, (cx - k, cy + k), left)
    pts += quad(left, (cx - k, cy - k), top)
    return pts


def render(size, palette):
    px = size * SS
    s = px / GRID
    img = Image.new("RGBA", (px, px), (0, 0, 0, 0))
    d = ImageDraw.Draw(img)
    small = size <= 24
    border_w = (6 if size <= 16 else 5 if small else 4) * s

    poly = [(x * s, y * s) for x, y in shield()]
    d.polygon(poly, fill=palette["fill"] + (255,))
    d.line(poly + [poly[0], poly[1]], fill=palette["border"] + (255,), width=round(border_w), joint="curve")

    if not small:
        w = 6 * s
        r = w / 2
        corners = [
            [(36, 46), (36, 36), (46, 36)],
            [(74, 36), (84, 36), (84, 46)],
            [(36, 70), (36, 80), (46, 80)],
            [(84, 70), (84, 80), (74, 80)],
        ]
        for c in corners:
            pts = [(x * s, y * s) for x, y in c]
            d.line(pts, fill=WHITE, width=round(w), joint="curve")
            for x, y in (pts[0], pts[-1]):
                d.ellipse([x - r, y - r, x + r, y + r], fill=WHITE)

    reach = 14 if not small else (18 if size > 16 else 20)
    d.polygon([(x * s, y * s) for x, y in sparkle(reach)], fill=WHITE)
    return img.resize((size, size), Image.LANCZOS)


def main():
    out_dir = Path(__file__).resolve().parent.parent / "assets"
    for name, palette in PALETTES.items():
        images = [render(sz, palette) for sz in SIZES]
        largest = images[-1]
        largest.save(out_dir / name, format="ICO", sizes=[(sz, sz) for sz in SIZES],
                     append_images=images[:-1])
        print("wrote", out_dir / name)
    render(256, PALETTES["pureshot.ico"]).save(out_dir / "logo-256.png")
    print("wrote", out_dir / "logo-256.png")


if __name__ == "__main__":
    main()
