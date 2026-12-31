"""Cuts the Gothic V2 HUD art out of the painted pictures (HUDs/Gothic V2). Needs numpy, Pillow, scipy.

usage: python tools/make_hud_v2.py panel <painting.png> <V1 panel.png> <out panel.png>
       python tools/make_hud_v2.py potions <2x2 painting.png> <out dir>
       python tools/make_hud_v2.py icons <key left, coins right.png> <out dir>
       python tools/make_hud_v2.py fx <4x4 sheet.png> <out.png>

panel    The painting was made over V1's panel (1440 pixels wide at 48,227 of 1536 x 1024) on flat green. The holes of
         the two orbs are laid exactly over V1's circles, the green becomes see-through, V1's glass goes into the holes.
         The result is PAD units bigger than the panel on every side (thorns stick out): invui.c GOTH_PAD.
potions  fire, lightning, light, acid: 256 x 256 each, cut out of flat magenta.
fx       16 pictures of a flame etc. on black: 512 x 512, black stays black (the game adds it to the picture).
"""
import os
import sys

import numpy as np
from PIL import Image
from scipy import ndimage as ndi, optimize as op

W, H, PAD = 430, 170, 8                       # panel units
HOLES = ((66, 70, 52), (140, 112, 27))        # orb centres and radii, as in make_gothic_hud.py
K = 1440 / W                                  # pixels of the painting per unit
rd = lambda p: np.asarray(Image.open(p).convert("RGB")).astype(np.float32) / 255


def key(rgb, sign):
    """Alpha from the distance to the flat colour; the edge's colour from the nearest solid pixel (no coloured rim)."""
    r, g, b = rgb[..., 0], rgb[..., 1], rgb[..., 2]
    spill = g - np.maximum(r, b) if sign > 0 else np.minimum(r, b) - g
    a = 1 - np.clip((spill - 0.10) / 0.62, 0, 1)
    solid = ndi.binary_erosion(a > 0.99, iterations=1)
    i = ndi.distance_transform_edt(~solid, return_distances=False, return_indices=True)
    out = np.where(a[..., None] > 0.995, rgb, rgb[i[0], i[1]])
    s = np.clip(out[..., 1] - np.maximum(out[..., 0], out[..., 2]) if sign > 0 else np.minimum(out[..., 0], out[..., 2]) - out[..., 1], 0, 1)
    if sign > 0:
        out[..., 1] -= s                      # green light on the metal, and its olive tint where the metal is grey
        grey = np.clip(1 - (out[..., 0] - out[..., 2]) / 0.25, 0, 1)
        out[..., 1] -= 0.8 * grey * np.clip(out[..., 1] - (out[..., 0] + out[..., 2]) / 2, 0, 1)
    return out, a


def save(rgb, a, p):
    Image.fromarray((np.dstack([rgb, a]).clip(0, 1) * 255 + 0.5).astype(np.uint8), "RGBA").save(p, optimize=True)
    print(p, a.shape[::-1], os.path.getsize(p))


def panel(src, v1, dst):
    rgb = rd(src)
    g = rgb[..., 1] - np.maximum(rgb[..., 0], rgb[..., 2]) > 0.35
    lab, _ = ndi.label(g)
    want, have = [], []
    for u, v, r in HOLES:
        x0, y0 = 48 + u * K, 227 + v * K
        e = lab == lab[int(y0), int(x0)]
        y, x = np.nonzero(e & ~ndi.binary_erosion(e))
        f = op.least_squares(lambda p: np.hypot(x - p[0], y - p[1]) - p[2], [x0, y0, r * K], loss="soft_l1").x
        print("hole", f.round(1), "wanted", np.round([x0, y0, r * K], 1), "out of round", np.abs(np.hypot(x - f[0], y - f[1]) - f[2]).max().round(1))
        want.append((u, v, r)); have.append(f)
    s = have[0][2] / HOLES[0][2]              # pixels per unit so that the big hole has its exact size
    S = 4                                     # pixels per unit in the result
    yy, xx = np.mgrid[:(H + 2 * PAD) * S, :(W + 2 * PAD) * S].astype(np.float32)
    u, v = (xx + 0.5) / S - PAD, (yy + 0.5) / S - PAD
    px, py = have[0][0] + (u - HOLES[0][0]) * s, have[0][1] + (v - HOLES[0][1]) * s
    # the small hole is a little off after that: shift its surroundings, fading out over 30 units
    d2 = np.hypot(u - HOLES[1][0], v - HOLES[1][1]); w = np.clip((62 - d2) / 30, 0, 1); w = w * w * (3 - 2 * w)
    d1 = np.hypot(u - HOLES[0][0], v - HOLES[0][1]); w *= np.clip((d1 - 53) / 12, 0, 1)
    ex, ey = have[1][0] - (have[0][0] + (HOLES[1][0] - HOLES[0][0]) * s), have[1][1] - (have[0][1] + (HOLES[1][1] - HOLES[0][1]) * s)
    print("small hole off by", round(float(ex), 1), round(float(ey), 1), "pixels")
    px += w * ex; py += w * ey
    col, a = key(rgb, 1)
    pre = np.dstack([col * a[..., None], a])
    o = np.dstack([ndi.map_coordinates(pre[..., c], [py - 0.5, px - 0.5], order=3, mode="nearest") for c in range(4)]).clip(0, 1)
    # the dark insides of the plates: a little see-through, as V1
    lum = o[..., :3].max(-1)
    inside = ndi.binary_opening(lum < 0.24, iterations=9) & (o[..., 3] > 0.98)
    o *= (1 - 0.10 * ndi.gaussian_filter(inside.astype(np.float32), 3))[..., None]
    # V1's glass under the iron, inside the holes only
    g1 = np.asarray(Image.open(v1).convert("RGBA")).astype(np.float32) / 255
    gl = np.zeros_like(o); gl[PAD * S:PAD * S + H * S, PAD * S:PAD * S + W * S] = np.dstack([g1[..., :3] * g1[..., 3:], g1[..., 3]])
    hole = np.zeros(o.shape[:2], bool)
    for x, y, r in HOLES:
        hole |= np.hypot(u - x, v - y) < r
    gl[~hole] = 0
    o += gl * (1 - o[..., 3:])
    al = o[..., 3]
    save(o[..., :3] / np.maximum(al, 1e-4)[..., None], al, dst)


def cut(col, a, y, x, h, w, dst):
    """The biggest thing in this part of the painting, 256 x 256, centred."""
    c, q = col[y:y + h, x:x + w], a[y:y + h, x:x + w]
    lab, n = ndi.label(q > 0.5)
    q = np.where(ndi.binary_dilation(lab == 1 + np.argmax(ndi.sum(q, lab, range(1, n + 1))), iterations=3), q, 0)
    ys, xs = np.nonzero(q > 0.5)
    r = max(ys.max() - ys.min(), xs.max() - xs.min()) / 2 * 1.03
    cy, cx = (ys.max() + ys.min()) / 2, (xs.max() + xs.min()) / 2
    pre = Image.fromarray((np.dstack([c * q[..., None], q]).clip(0, 1) * 255 + 0.5).astype(np.uint8), "RGBA")
    o = np.asarray(pre.transform((256, 256), Image.EXTENT, (cx - r, cy - r, cx + r, cy + r), Image.BICUBIC)).astype(np.float32) / 255
    save(o[..., :3] / np.maximum(o[..., 3:], 1e-4), o[..., 3], dst)


def potions(src, out):
    col, a = key(rd(src), -1)
    h, w = a.shape
    for i, n in enumerate(("fire", "lightning", "light", "acid")):
        cut(col, a, i // 2 * h // 2, i % 2 * w // 2, h // 2, w // 2, os.path.join(out, "potion_%s.png" % n))


def icons(src, out):
    col, a = key(rd(src), -1)
    h, w = a.shape
    for i, n in enumerate(("key", "coin")):
        cut(col, a, 0, i * w // 2, h, w // 2, os.path.join(out, n + ".png"))


def fx(src, dst):
    im = rd(src); h, w = im.shape[:2]
    out = np.zeros((512, 512, 3), np.float32)
    f = np.minimum(np.arange(128), np.arange(128)[::-1]) / 10.0
    edge = np.minimum.outer(f.clip(0, 1), f.clip(0, 1))[..., None]            # every cell fades to black at its edge
    for i in range(16):
        y, x = i // 4, i % 4
        c = Image.fromarray((im[y * h // 4:(y + 1) * h // 4, x * w // 4:(x + 1) * w // 4] * 255).astype(np.uint8)).resize((128, 128), Image.LANCZOS)
        c = np.asarray(c).astype(np.float32) / 255
        out[y * 128:y * 128 + 128, x * 128:x * 128 + 128] = np.clip((c - 0.03) / 0.97, 0, 1) * edge
    Image.fromarray((out * 255 + 0.5).astype(np.uint8)).save(dst, optimize=True); print(dst, os.path.getsize(dst))


{"panel": panel, "potions": potions, "icons": icons, "fx": fx}[sys.argv[1]](*sys.argv[2:])
