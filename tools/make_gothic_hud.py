"""Draws the art of the Gothic HUD (our own, made by this script; nothing copied).

usage: python -I tools/make_gothic_hud.py [out_dir]        (default assets/HUDs/Gothic V1)

Files (RGBA, straight alpha):
  panel.png   1720 x 680  one player's panel as it sits in a LEFT corner (the game mirrors it for the right side):
                          silver rings of the two orbs, spikes, winged skull, the two plates, glass shine. The orbs'
                          insides are see-through: the game draws the liquid under this picture.
  potion.png  128 x 128   blue bottle
  key.png     128 x 128   golden key
  coin.png    128 x 128   gold coin
The layout numbers (panel units, 430 x 170, 4 pixels each) are the ones invui.c uses (GOTH_* there).
"""
import math, os, sys
import numpy as np
from PIL import Image, ImageDraw, ImageFilter
from scipy import ndimage as ndi

S = 4            # pixels per panel unit
SS = 2           # supersampling while drawing
W, H = 430, 170
C1, R1 = (66, 70), 52      # health orb: centre, inner radius (the glass)
C2, R2 = (140, 112), 27    # turbo orb
TOP = [(150, 22), (406, 22), (424, 40), (424, 76), (406, 94), (150, 94), (136, 58)]      # name / gold / XP plate
INV = [(172, 100), (336, 100), (350, 114), (350, 130), (336, 144), (172, 144)]           # potion / key plate
SKULL = (74, 150)
rng = np.random.default_rng(7)


def canvas(w, h):
    return Image.new('L', (w * S * SS, h * S * SS), 0)


def P(pts):
    return [(x * S * SS, y * S * SS) for x, y in pts]


def ring(d, c, r0, r1):
    k = S * SS
    d.ellipse([(c[0] - r1) * k, (c[1] - r1) * k, (c[0] + r1) * k, (c[1] + r1) * k], fill=255)
    d.ellipse([(c[0] - r0) * k, (c[1] - r0) * k, (c[0] + r0) * k, (c[1] + r0) * k], fill=0)


def disc(d, c, r, v=255):
    k = S * SS
    d.ellipse([(c[0] - r) * k, (c[1] - r) * k, (c[0] + r) * k, (c[1] + r) * k], fill=v)


def spikes(d, c, r, n, length, half, skip=()):
    for i in range(n):
        if i in skip:
            continue
        a = 2 * math.pi * i / n - math.pi / 2
        ca, sa = math.cos(a), math.sin(a)
        tip = (c[0] + ca * (r + length), c[1] + sa * (r + length))
        b0 = (c[0] + ca * (r - 1) - sa * half, c[1] + sa * (r - 1) + ca * half)
        b1 = (c[0] + ca * (r - 1) + sa * half, c[1] + sa * (r - 1) - ca * half)
        d.polygon(P([tip, b0, b1]), fill=255)


def outline(d, pts, w):
    k = S * SS
    q = P(pts)
    d.line(q + [q[0]], fill=255, width=int(w * k), joint='curve')
    for x, y in q:
        d.ellipse([x - w * k / 2, y - w * k / 2, x + w * k / 2, y + w * k / 2], fill=255)


def feather(d, root, ang, length, width):
    ca, sa = math.cos(ang), math.sin(ang)
    tip = (root[0] + ca * length, root[1] + sa * length)
    mid = (root[0] + ca * length * 0.45, root[1] + sa * length * 0.45)
    a = (mid[0] - sa * width, mid[1] + ca * width)
    b = (mid[0] + sa * width, mid[1] - ca * width)
    d.polygon(P([root, a, tip, b]), fill=255)


def down(img):
    return img.resize((img.size[0] // SS, img.size[1] // SS), Image.LANCZOS)


def metal(mask, base=(0.74, 0.76, 0.80), bevel=2.2, wear=0.16):
    """mask: float 0..1 at final size -> RGBA float, lit from the top left, darker in the creases, worn."""
    h = ndi.gaussian_filter(mask, bevel * S / 2)
    gy, gx = np.gradient(h)
    nz = 0.22
    ln = np.sqrt(gx * gx + gy * gy + nz * nz)
    nx, ny, nzz = -gx / ln, -gy / ln, nz / ln
    L = np.array([-0.50, -0.72, 0.48]); L /= np.linalg.norm(L)
    diff = np.clip(nx * L[0] + ny * L[1] + nzz * L[2], 0, 1)
    hv = np.array([-0.30, -0.45, 0.84]); hv /= np.linalg.norm(hv)
    spec = np.clip(nx * hv[0] + ny * hv[1] + nzz * hv[2], 0, 1) ** 26
    shade = 0.20 + 0.78 * diff
    noise = ndi.gaussian_filter(rng.standard_normal(mask.shape), 1.6 * S / 2)
    noise = noise / (np.abs(noise).max() + 1e-6)
    grime = ndi.gaussian_filter(rng.standard_normal(mask.shape), 7 * S / 2)
    grime = grime / (np.abs(grime).max() + 1e-6)
    shade = shade * (1 - wear + wear * noise) * (0.90 + 0.12 * grime)
    crease = np.clip((h - 0.35) / 0.45, 0, 1) * 0.55 + 0.45
    out = np.zeros(mask.shape + (4,))
    for i in range(3):
        out[..., i] = np.clip(base[i] * shade * crease + spec * 0.85, 0, 1)
    out[..., 3] = mask
    return out


def over(dst, src):
    a = src[..., 3:4]
    dst[..., :3] = src[..., :3] * a + dst[..., :3] * (1 - a)
    dst[..., 3:4] = a + dst[..., 3:4] * (1 - a)
    return dst


def over_straight(dst, src):
    """both straight alpha"""
    sa, da = src[..., 3:4], dst[..., 3:4]
    oa = sa + da * (1 - sa)
    rgb = (src[..., :3] * sa + dst[..., :3] * da * (1 - sa)) / np.maximum(oa, 1e-6)
    return np.concatenate([rgb, oa], -1)


def arr(img):
    return np.asarray(down(img), dtype=np.float64) / 255.0


def save(a, path):
    Image.fromarray((np.clip(a, 0, 1) * 255 + 0.5).astype(np.uint8), 'RGBA').save(path)
    print('wrote', path, a.shape[1], 'x', a.shape[0])


def panel(path):
    yy, xx = np.mgrid[0:H * S, 0:W * S].astype(np.float64)
    ux, uy = (xx + 0.5) / S, (yy + 0.5) / S
    # the dark insides of the plates
    m = canvas(W, H); d = ImageDraw.Draw(m)
    d.polygon(P(TOP), fill=255); d.polygon(P(INV), fill=255)
    fill = arr(m)
    back = np.zeros((H * S, W * S, 4))
    g = 0.045 + 0.035 * (1 - uy / H)
    back[..., 0], back[..., 1], back[..., 2] = g * 0.95, g, g * 1.25
    back[..., 3] = fill * 0.80
    # iron: plate borders, rings, spikes, a bar joining the plates
    m = canvas(W, H); d = ImageDraw.Draw(m)
    outline(d, TOP, 3.4); outline(d, INV, 3.2)
    d.line(P([(178, 53), (416, 53)]), fill=255, width=int(1.3 * S * SS))           # row divider
    spikes(d, C1, R1 + 8, 16, 9, 3.2, skip=(3, 4, 5, 6))
    spikes(d, C2, R2 + 6, 10, 6, 2.4, skip=(0, 1, 2, 8, 9))
    d.polygon(P([(424, 50), (438, 58), (424, 66)]), fill=255)                      # the plate's point
    d.polygon(P([(350, 116), (360, 122), (350, 128)]), fill=255)
    ring(d, C1, R1, R1 + 9)
    ring(d, C2, R2, R2 + 7)
    iron = arr(m)
    # winged skull (silver, a little brighter)
    m = canvas(W, H); d = ImageDraw.Draw(m)
    for side in (-1, 1):
        root = (SKULL[0] + side * 7, SKULL[1] + 1)
        for i, (a, ln, wd) in enumerate([(-34, 38, 4.4), (-20, 35, 4.4), (-7, 30, 4.2), (6, 24, 3.8), (20, 18, 3.4), (34, 13, 2.8)]):
            ang = math.radians(a)
            feather(d, root, ang if side > 0 else math.pi - ang, ln, wd)
    k = S * SS
    d.ellipse([(SKULL[0] - 12) * k, (SKULL[1] - 15) * k, (SKULL[0] + 12) * k, (SKULL[1] + 7) * k], fill=255)     # cranium
    d.rounded_rectangle([(SKULL[0] - 7.5) * k, (SKULL[1] + 1) * k, (SKULL[0] + 7.5) * k, (SKULL[1] + 14) * k], radius=3 * k, fill=255)   # jaw
    skull = arr(m)
    # drop shadow under everything
    allm = np.clip(fill + iron + skull, 0, 1)
    sh = ndi.shift(ndi.gaussian_filter(allm, 3.2 * S), (3.0 * S, 2.0 * S), order=1)
    out = np.zeros((H * S, W * S, 4))
    out[..., 3] = np.clip(sh * 0.62, 0, 1)
    # the orbs stay clear of the shadow and the plates
    for c, r in ((C1, R1), (C2, R2)):
        dist = np.hypot(ux - c[0], uy - c[1])
        hole = np.clip((r + 0.6 - dist) * S / 1.5, 0, 1)
        out[..., 3] *= 1 - hole
        back[..., 3] *= 1 - hole
    out = over_straight(out, back)
    out = over_straight(out, metal(iron, (0.70, 0.72, 0.77), 2.0, 0.20))
    # thin gold lines inside the rings
    m = canvas(W, H); d = ImageDraw.Draw(m)
    ring(d, C1, R1 + 0.2, R1 + 1.9); ring(d, C2, R2 + 0.2, R2 + 1.6)
    out = over_straight(out, metal(arr(m), (0.95, 0.74, 0.30), 0.8, 0.10))
    sk = metal(skull, (0.86, 0.87, 0.90), 2.6, 0.10)
    # feather lines, eye sockets, nose, teeth
    m = canvas(W, H); d = ImageDraw.Draw(m)
    for side in (-1, 1):
        d.ellipse([(SKULL[0] + side * 5.2 - 3.6) * k, (SKULL[1] - 6.5) * k, (SKULL[0] + side * 5.2 + 3.6) * k, (SKULL[1] + 1.2) * k], fill=255)
        root = (SKULL[0] + side * 7, SKULL[1] + 1)
        for a, ln in ((-27, 36), (-13.5, 32), (-0.5, 27), (13, 21), (27, 15)):
            ang = math.radians(a); ang = ang if side > 0 else math.pi - ang
            d.line(P([root, (root[0] + math.cos(ang) * ln, root[1] + math.sin(ang) * ln)]), fill=200, width=int(0.9 * k))
    d.polygon(P([(SKULL[0], SKULL[1] + 0.5), (SKULL[0] - 1.8, SKULL[1] + 4.6), (SKULL[0] + 1.8, SKULL[1] + 4.6)]), fill=255)
    for i in range(-2, 3):
        d.line(P([(SKULL[0] + i * 2.6, SKULL[1] + 8.4), (SKULL[0] + i * 2.6, SKULL[1] + 13.4)]), fill=255, width=int(0.8 * k))
    d.line(P([(SKULL[0] - 7, SKULL[1] + 8.2), (SKULL[0] + 7, SKULL[1] + 8.2)]), fill=255, width=int(0.8 * k))
    dark = arr(m) * skull
    for i in range(3):
        sk[..., i] *= 1 - 0.93 * dark
    out = over_straight(out, sk)
    # glass: darker toward the rim, a soft shine at the top left, a thin bright rim at the bottom right
    for c, r in ((C1, R1), (C2, R2)):
        dx, dy = (ux - c[0]) / r, (uy - c[1]) / r
        dist = np.hypot(dx, dy)
        inside = np.clip((1.0 - dist) * r * S / 1.5, 0, 1)
        rim = np.clip((dist - 0.62) / 0.38, 0, 1) ** 2.2 * 0.62
        g = np.zeros((H * S, W * S, 4)); g[..., 3] = rim * inside
        out = over_straight(out, g)
        shine = np.exp(-(((dx + 0.30) / 0.34) ** 2 + ((dy + 0.50) / 0.17) ** 2)) * 0.72
        shine += np.exp(-(((dx + 0.52) / 0.10) ** 2 + ((dy + 0.10) / 0.30) ** 2)) * 0.16
        back_l = np.exp(-(((dist - 0.86) / 0.05) ** 2)) * np.clip((dx + dy) * 0.9, 0, 1) * 0.34
        g = np.ones((H * S, W * S, 4)); g[..., 3] = np.clip(shine + back_l, 0, 1) * inside
        out = over_straight(out, g)
    save(out, path)


def icon_potion(path):
    n = 128; k = SS
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    m = Image.new('L', (n * k, n * k), 0); d = ImageDraw.Draw(m)
    d.ellipse([26 * k, 44 * k, 102 * k, 120 * k], fill=255)
    d.rectangle([52 * k, 22 * k, 76 * k, 52 * k], fill=255)
    d.rounded_rectangle([46 * k, 18 * k, 82 * k, 28 * k], radius=4 * k, fill=255)
    body = np.asarray(m.resize((n, n), Image.LANCZOS), dtype=np.float64) / 255
    glass = metal(body, (0.55, 0.80, 0.98), 5.0, 0.03)
    glass[..., 3] = body * 0.55
    out = np.zeros((n, n, 4))
    sh = ndi.gaussian_filter(body, 4) * 0.5; out[..., 3] = sh
    # the liquid: a blue disc inside the body, level at y 58
    dist = np.hypot(xx - 64, yy - 82)
    liq = np.clip(33.5 - dist, 0, 1) * np.clip((yy - 58), 0, 1)
    z = np.sqrt(np.clip(1 - (dist / 34) ** 2, 0, 1))
    lq = np.zeros((n, n, 4))
    lq[..., 0], lq[..., 1], lq[..., 2] = 0.10 + 0.12 * z, 0.38 + 0.38 * z, 0.80 + 0.20 * z
    lq[..., 3] = liq
    out = over_straight(out, lq)
    out = over_straight(out, glass)
    shine = np.exp(-(((xx - 48) / 7) ** 2 + ((yy - 74) / 15) ** 2)) * 0.75 * body
    g = np.ones((n, n, 4)); g[..., 3] = shine
    out = over_straight(out, g)
    m = Image.new('L', (n * k, n * k), 0); d = ImageDraw.Draw(m)
    d.rounded_rectangle([54 * k, 8 * k, 74 * k, 22 * k], radius=3 * k, fill=255)
    cork = np.asarray(m.resize((n, n), Image.LANCZOS), dtype=np.float64) / 255
    out = over_straight(out, metal(cork, (0.62, 0.42, 0.24), 2.0, 0.25))
    save(out, path)


def icon_key(path):
    n = 128; k = SS
    m = Image.new('L', (n * k, n * k), 0); d = ImageDraw.Draw(m)
    d.ellipse([12 * k, 12 * k, 62 * k, 62 * k], fill=255)
    d.ellipse([26 * k, 26 * k, 48 * k, 48 * k], fill=0)
    d.line([(52 * k, 52 * k), (108 * k, 108 * k)], fill=255, width=11 * k)
    d.polygon([(88 * k, 96 * k), (100 * k, 84 * k), (110 * k, 94 * k), (98 * k, 106 * k)], fill=255)
    d.polygon([(74 * k, 82 * k), (84 * k, 72 * k), (92 * k, 80 * k), (82 * k, 90 * k)], fill=255)
    d.ellipse([101 * k, 101 * k, 115 * k, 115 * k], fill=255)
    a = np.asarray(m.resize((n, n), Image.LANCZOS), dtype=np.float64) / 255
    out = np.zeros((n, n, 4)); out[..., 3] = ndi.shift(ndi.gaussian_filter(a, 3.5), (3, 2)) * 0.6
    out = over_straight(out, metal(a, (1.00, 0.78, 0.28), 3.2, 0.12))
    save(out, path)


def icon_coin(path):
    n = 128; k = SS
    m = Image.new('L', (n * k, n * k), 0); d = ImageDraw.Draw(m)
    d.ellipse([14 * k, 14 * k, 114 * k, 114 * k], fill=255)
    a = np.asarray(m.resize((n, n), Image.LANCZOS), dtype=np.float64) / 255
    m = Image.new('L', (n * k, n * k), 0); d = ImageDraw.Draw(m)
    d.ellipse([14 * k, 14 * k, 114 * k, 114 * k], fill=150)
    d.ellipse([26 * k, 26 * k, 102 * k, 102 * k], fill=90)
    d.polygon([(64 * k, 36 * k), (74 * k, 64 * k), (64 * k, 92 * k), (54 * k, 64 * k)], fill=255)
    d.polygon([(36 * k, 64 * k), (64 * k, 56 * k), (92 * k, 64 * k), (64 * k, 72 * k)], fill=255)
    relief = np.asarray(m.resize((n, n), Image.LANCZOS), dtype=np.float64) / 255
    out = np.zeros((n, n, 4)); out[..., 3] = ndi.shift(ndi.gaussian_filter(a, 3.5), (3, 2)) * 0.6
    c = metal(relief, (1.00, 0.80, 0.26), 2.6, 0.10); c[..., :3] = np.clip(c[..., :3] * 1.9 + 0.08, 0, 1); c[..., 3] = a
    out = over_straight(out, c)
    save(out, path)


if __name__ == '__main__':
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    out_dir = sys.argv[1] if len(sys.argv) > 1 else os.path.join(root, 'assets', 'HUDs', 'Gothic V1')
    os.makedirs(out_dir, exist_ok=True)
    panel(os.path.join(out_dir, 'panel.png'))
    icon_potion(os.path.join(out_dir, 'potion.png'))
    icon_key(os.path.join(out_dir, 'key.png'))
    icon_coin(os.path.join(out_dir, 'coin.png'))
