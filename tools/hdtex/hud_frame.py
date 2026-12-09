"""HUD panel frame, panel background and top strips for the HD pack, drawn in code (our own design).

usage: python hud_frame.py <hdsrc> <hdpack> [--scale 8] [--write] [--sheet out.png] [--backup dir]

The player panel of the HUD is four small textures: a metal frame (128x64), a stone background the game tints per
player (128x64), a meter rail (128x16) and a crest strip for empty panels (128x16). This tool draws new ones as
plain geometry: forged iron bands with a bevel, rivets and spearhead pendants, and a flagstone slab. Nothing is
traced from the game's pictures. From the originals it reads only the average metal colour and the slow light
falloff of the background (so the tinted panel keeps its brightness), and the shapes below keep to the same
footprint (which texels are covered), so the panel tint, the name and the numbers show through the same openings.

All coordinates are in source texels (x right, y down). Without --write it only makes the before/after sheet.
Replaced files are first copied to --backup (default <hdpack>_bak_hud). Output alpha is in pack scale
(0x80 = opaque), like upscale.py.
"""
import argparse
import os
import shutil

import numpy as np
from PIL import Image, ImageDraw
from scipy import ndimage as ndi

FRAME = "78697c5f8ccc7a3e-86e78f917b0439c5-000019d4"
BACK = "52bb92bea5702198-4785145ecd8638d6-000019d4"
RAIL = "78ecd9f56a7be34b-78825bfb0c3cbabe-000011d3"
CREST = "b84221780801e18c-f9c95eaacb9a3112-000011d3"
SS = 2   # supersampling of the drawing


def mirror(poly, w):
    return [(w - x, y) for x, y in poly]


class Art:
    """Layers of one texture: dark backing, metal shapes, rivets. Coordinates in source texels."""

    def __init__(self, w, h, s):
        self.w, self.h, self.k = w, h, s * SS
        size = (w * self.k, h * self.k)
        self.metal = Image.new("L", size, 0)
        self.dark = Image.new("L", size, 0)
        self.rivets = []

    def _pts(self, poly):
        return [(x * self.k, y * self.k) for x, y in poly]

    def poly(self, pts, both=True, layer="metal"):
        d = ImageDraw.Draw(getattr(self, layer))
        d.polygon(self._pts(pts), fill=255)
        if both:
            d.polygon(self._pts(mirror(pts, self.w)), fill=255)

    def box(self, x0, y0, x1, y1, both=True, layer="metal"):
        self.poly([(x0, y0), (x1, y0), (x1, y1), (x0, y1)], both, layer)

    def rivet(self, x, y, r, both=True):
        self.rivets.append((x, y, r))
        if both:
            self.rivets.append((self.w - x, y, r))


def shade(mask, k, col, rng, bevel=1.3):
    """Mask (0..1) -> RGB: rounded bevel lit from the top left, hammered surface, dark rim."""
    inside = mask > 0.5
    d = ndi.distance_transform_edt(inside)
    hgt = np.sin(np.clip(d / (bevel * k), 0, 1) * np.pi / 2)
    hgt = ndi.gaussian_filter(hgt, 0.08 * k)
    bumps = ndi.gaussian_filter(rng.standard_normal(mask.shape), 0.35 * k)
    hgt = hgt + 0.035 * bumps / (bumps.std() + 1e-6)
    gy, gx = np.gradient(hgt * 1.1 * k)
    n = np.dstack((-gx, -gy, np.ones_like(gx)))
    n /= np.linalg.norm(n, axis=2, keepdims=True)
    light = np.array([-0.45, -0.70, 0.55])
    light /= np.linalg.norm(light)
    half = light + np.array([0, 0, 1.0])
    half /= np.linalg.norm(half)
    diff = np.clip(n @ light, 0, 1)
    spec = np.clip(n @ half, 0, 1) ** 40
    tone = ndi.gaussian_filter(rng.standard_normal(mask.shape), 1.6 * k)
    tone = 1 + 0.10 * tone / (tone.std() + 1e-6)
    rgb = np.array(col, np.float64)[None, None, :] * (0.30 + 1.25 * diff)[..., None] * tone[..., None]
    rgb += spec[..., None] * np.array([150, 160, 150.0])
    rim = np.clip(d / (0.22 * k), 0, 1)   # dark outline just inside the edge
    return rgb * (0.25 + 0.75 * rim)[..., None]


def render(art, col, seed, dark_col=(6, 9, 7)):
    """Compose backing, metal and rivets; returns RGBA (alpha 0..255) at <scale> times the source size."""
    rng = np.random.default_rng(seed)
    k = art.k
    metal = np.asarray(art.metal, np.float64) / 255
    dark = np.asarray(art.dark, np.float64) / 255
    rgb = shade(metal, k, col, rng)
    out = np.zeros(metal.shape + (3,))
    out[:] = dark_col
    out = out * (1 - metal[..., None]) + rgb * metal[..., None]
    alpha = np.maximum(metal, dark)
    yy, xx = np.mgrid[0:metal.shape[0], 0:metal.shape[1]]
    for x, y, r in art.rivets:   # domes: own bevel, a little brighter, with a contact shadow
        cx, cy, rr = x * k, y * k, r * k
        dist = np.hypot(xx - cx, yy - cy)
        m = np.clip(rr - dist + 0.5, 0, 1)
        shadow = np.clip(1 - (np.hypot(xx - cx - 0.12 * k, yy - cy - 0.16 * k) - rr) / (0.5 * k), 0, 1) * alpha
        out *= (1 - 0.55 * shadow * (1 - m))[..., None]
        z = np.sqrt(np.clip(1 - (dist / rr) ** 2, 0, 1))
        nx, ny = (xx - cx) / rr, (yy - cy) / rr
        diff = np.clip(-0.45 * nx - 0.70 * ny + 0.55 * z, 0, 1) / 0.994
        dome = np.array(col, np.float64)[None, None, :] * (0.40 + 1.35 * diff)[..., None]
        dome += (np.clip(diff, 0, 1) ** 24)[..., None] * 120
        out = out * (1 - m[..., None]) + dome * m[..., None]
        alpha = np.maximum(alpha, m)
    rgba = np.dstack((np.clip(out, 0, 255), alpha * 255)).astype(np.uint8)
    im = Image.fromarray(rgba, "RGBA")
    return im.resize((im.width // SS, im.height // SS), Image.BOX)


def spear(a, cx, y0, y1, hw):
    """Pendant: short neck, then a spearhead pointing down."""
    a.box(cx - 0.45 * hw, y0, cx + 0.45 * hw, y0 + 1.4, both=False)
    ym = y0 + 1.2 + 0.30 * (y1 - y0)
    a.poly([(cx - hw, ym), (cx, y0 + 1.0), (cx + hw, ym), (cx, y1)], both=False)


def frame(s, col):
    a = Art(128, 64, s)
    # side posts and bottom rail. The posts keep their full width up to the top: in game the strip sits above the
    # frame, not in front of it, and a thin upper part reads as a stalk
    a.poly([(0, 0), (5.6, 0), (5.6, 56.0), (8.5, 58.4), (43.0, 58.4), (46.2, 61.2), (43.0, 64), (0, 64)])
    a.rivet(2.9, 10.0, 0.95)
    # corner plate with a notch, so the corner reads as a forged joint
    a.poly([(0, 52.5), (7.6, 52.5), (9.6, 54.5), (9.6, 64), (0, 64)])
    a.rivet(4.8, 59.0, 1.9)
    for y in (22.0, 34.0, 46.0):
        a.rivet(2.9, y, 0.95)
    for x in (18.0, 31.0):
        a.rivet(x, 61.2, 0.95)
    # top brace over a dark slot (the meter rail sits in front of it)
    a.box(31.0, 0, 97.0, 2.4, both=False, layer="dark")
    a.poly([(28.8, 0), (32.2, 0), (32.2, 2.0), (64.0, 2.0), (64.0, 4.6), (31.0, 4.6), (28.8, 2.6)])
    spear(a, 42.0, 4.2, 11.8, 2.3)   # short and well apart: the level text sits between them
    spear(a, 86.0, 4.2, 11.8, 2.3)
    a.rivet(36.0, 3.3, 0.75)
    a.rivet(52.0, 3.3, 0.75)
    return render(a, col, 38)


def rail(s, col):
    a = Art(128, 16, s)
    a.box(0, 10.6, 128, 16, both=False, layer="dark")
    a.box(32.0, 11.2, 96.0, 16, both=False, layer="dark")
    a.box(2.6, 7.9, 64.0, 10.9)                                           # rail
    a.poly([(2.4, 10.9), (2.4, 3.4), (4.9, 0.6), (7.4, 3.4), (7.4, 10.9)])  # end posts with a pyramid cap
    a.poly([(0, 16), (0, 12.2), (2.0, 10.6), (9.0, 10.6), (11.0, 12.6), (11.0, 16)])   # feet
    a.box(24.2, 10.6, 31.6, 16)                                           # brackets beside the meter slot
    for i in range(5):                                                    # studs on the rail
        x = 19.0 + 9.0 * i
        a.poly([(x - 1.3, 8.0), (x, 6.4), (x + 1.3, 8.0)])
    a.poly([(61.2, 8.4), (64.0, 5.4), (66.8, 8.4), (64.0, 11.4)], both=False)   # centre boss
    a.rivet(64.0, 8.4, 1.0, both=False)
    a.rivet(4.9, 5.6, 0.9)
    return render(a, col, 60, dark_col=(7, 16, 8))


def crest(s, col):
    a = Art(128, 16, s)
    a.poly([(1.0, 16), (1.0, 11.4), (2.4, 10.2), (64.0, 10.2), (64.0, 16)], layer="dark")
    a.box(0, 12.8, 64.0, 15.4)                                            # base rail
    a.poly([(0, 16), (0, 11.6), (1.8, 9.8), (16.4, 9.8), (18.6, 12.8), (18.6, 16)])   # end blocks
    a.rivet(6.0, 12.9, 1.0)
    a.rivet(12.6, 12.9, 1.0)
    for i in range(6):                                                    # cresting: spikes of two heights
        x = 22.5 + 5.5 * i
        top = 8.4 if i % 2 else 9.8
        a.poly([(x - 1.9, 13.0), (x, top), (x + 1.9, 13.0)])
    for cx in (56.0, 72.0):                                               # two finials
        a.box(cx - 0.9, 9.0, cx + 0.9, 13.0, both=False)
        a.poly([(cx - 2.3, 9.4), (cx, 5.9), (cx + 2.3, 9.4), (cx, 11.0)], both=False)
    a.poly([(61.6, 13.0), (64.0, 9.2), (66.4, 13.0)], both=False)
    return render(a, col, 64)


def stone(src, s, seed=35):
    """Flagstone slab: irregular slabs, chiselled seams, grain, a few chips. Keeps the original's light falloff."""
    rng = np.random.default_rng(seed)
    w, h = src.width * s, src.height * s
    o = np.asarray(src.convert("RGB"), np.float64)
    lum = o.mean(2)
    tint = o.reshape(-1, 3).mean(0)
    tint = tint / tint.mean()
    env = np.asarray(Image.fromarray(ndi.gaussian_filter(lum, 9).astype(np.float32)).resize((w, h), Image.BICUBIC))
    env = env * (lum.mean() / env.mean())
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float64)

    def fbm(base, octaves=5):
        t = np.zeros((h, w))
        for i in range(octaves):
            g = ndi.gaussian_filter(rng.standard_normal((h, w)), base * s / 2 ** i)
            t += g / (g.std() + 1e-9) / 2 ** i
        return t / t.std()

    wx, wy = xx + 0.9 * s * fbm(6, 3), yy + 0.9 * s * fbm(6, 3)   # warped coordinates: seams are not ruler lines
    nx, ny = 6, 3
    pts = np.array([((i + 0.5 + rng.uniform(-0.38, 0.38)) * w / nx, (j + 0.5 + rng.uniform(-0.38, 0.38)) * h / ny)
                    for j in range(ny) for i in range(nx)])
    d = np.stack([np.hypot(wx - px, (wy - py) * 1.5) for px, py in pts])   # flatter slabs
    order = np.argsort(d, axis=0)[:2]
    f1 = np.take_along_axis(d, order[:1], 0)[0]
    f2 = np.take_along_axis(d, order[1:2], 0)[0]
    cell = order[0]
    edge = f2 - f1
    seam = np.clip(edge / (0.55 * s), 0, 1)                       # 0 in the joint
    hgt = np.clip(edge / (1.6 * s), 0, 1) ** 0.6 + 0.10 * fbm(1.2)
    gy, gx = np.gradient(ndi.gaussian_filter(hgt, 0.12 * s) * 1.4 * s)
    relief = np.clip(1 + 0.55 * (-0.5 * gx - 0.8 * gy), 0.35, 1.7)
    slab = (1 + rng.uniform(-0.16, 0.16, len(pts)))[cell]
    grain = 1 + 0.10 * fbm(0.5, 4) + 0.07 * fbm(4, 3)
    cracks = np.ones((h, w))
    canvas = Image.new("L", (w, h), 0)
    dr = ImageDraw.Draw(canvas)
    for _ in range(7):                                            # hairline cracks: short random walks
        x, y = rng.uniform(0.1, 0.9) * w, rng.uniform(0.15, 0.95) * h
        ang = rng.uniform(0, 2 * np.pi)
        path = [(x, y)]
        for _ in range(int(rng.integers(5, 11))):
            ang += rng.normal(0, 0.55)
            x, y = x + np.cos(ang) * 2.2 * s, y + np.sin(ang) * 2.2 * s
            path.append((x, y))
        dr.line(path, fill=255, width=max(1, s // 5))
    cracks -= 0.45 * ndi.gaussian_filter(np.asarray(canvas, np.float64) / 255, 0.10 * s)
    v = env * slab * grain * relief * (0.30 + 0.70 * seam) * cracks
    v *= lum.mean() / v.mean()
    rgb = np.clip(v[..., None] * tint[None, None, :], 0, 255)
    return Image.fromarray(np.dstack((rgb, np.full((h, w), 255.0))).astype(np.uint8), "RGBA")


def metal_colour(src):
    a = np.asarray(src.convert("RGBA"), np.float64)
    lit = (a[..., 3] > 100) & (a[..., :3].sum(2) > 150)
    return tuple(a[lit][:, :3].mean(0) * 1.05)


def to_pack(im):
    a = np.asarray(im).copy()
    a[..., 3] = np.minimum(np.round(a[..., 3] / 255.0 * 128), 128)
    return Image.fromarray(a, "RGBA")


def load(hdsrc, key):
    src = Image.open(os.path.join(hdsrc, key + ".png")).convert("RGBA")
    src.putalpha(src.getchannel("A").point(lambda v: min(255, v * 2)))   # pack alpha -> 0..255
    return src


def coverage(src, new):
    """Share of the original's covered texels that the new texture covers, and the other way round."""
    o = np.asarray(src.getchannel("A")) > 100
    n = np.asarray(new.getchannel("A").resize(src.size, Image.BOX)) > 100
    return (o & n).sum() / max(1, o.sum()), (o & n).sum() / max(1, n.sum())


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("hdsrc")
    ap.add_argument("hdpack")
    ap.add_argument("--scale", type=int, default=8)
    ap.add_argument("--write", action="store_true")
    ap.add_argument("--sheet")
    ap.add_argument("--backup")
    a = ap.parse_args()
    backup = a.backup or a.hdpack.rstrip("/\\") + "_bak_hud"
    s = a.scale
    src = {k: load(a.hdsrc, k) for k in (FRAME, BACK, RAIL, CREST)}
    col = metal_colour(src[FRAME])
    new = {FRAME: frame(s, col), BACK: stone(src[BACK], s), RAIL: rail(s, col), CREST: crest(s, col)}
    for k in (FRAME, RAIL, CREST):
        print(k[:8], "covers %.0f%% of the original, %.0f%% of it lies on the original" %
              tuple(100 * v for v in coverage(src[k], new[k])))
    if a.write:
        os.makedirs(backup, exist_ok=True)
        for k, im in new.items():
            dst = os.path.join(a.hdpack, k + ".png")
            if os.path.exists(dst) and not os.path.exists(os.path.join(backup, k + ".png")):
                shutil.copy2(dst, os.path.join(backup, k + ".png"))
            to_pack(im).save(dst + ".tmp", "PNG")
            os.replace(dst + ".tmp", dst)
    if a.sheet:
        z = 6

        def panel(d, big):
            """Mock panel: tinted background, frame in front, strip above (placement by eye, not the game's)."""
            f = lambda im: im.resize((im.width * z // (s if big else 1), im.height * z // (s if big else 1)),
                                     Image.LANCZOS if big else Image.NEAREST)
            bg = np.asarray(f(d[BACK]).convert("RGB"), np.float64) * np.array([0.75, 1.15, 0.45])
            p = Image.new("RGBA", (128 * z, 76 * z), (70, 60, 40, 255))
            p.paste(Image.fromarray(np.clip(bg, 0, 255).astype(np.uint8)), (0, 12 * z))
            p.alpha_composite(f(d[FRAME]), (0, 12 * z))
            return p, f(d[RAIL]), f(d[CREST])

        sheet = Image.new("RGBA", (128 * z * 2 + 24, (76 + 20 + 20) * z + 40), (40, 20, 60, 255))
        for i, (d, big) in enumerate(((src, False), (new, True))):
            p, r, c = panel(d, big)
            x = 8 + i * (128 * z + 8)
            sheet.alpha_composite(p, (x, 8))
            sheet.alpha_composite(r, (x, 16 + 76 * z))
            sheet.alpha_composite(c, (x, 24 + 96 * z))
        sheet.convert("RGB").save(a.sheet)
    print("4 textures", "written" if a.write else "(preview only)")


if __name__ == "__main__":
    main()
