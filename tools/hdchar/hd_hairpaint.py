"""Rule-made hair texture for a rigid hair part: strands that run from the crown down, from the 3D position of each
texel (no projection: the part's UV islands are small and a projected picture breaks up on them).

    python tools/hdchar/hd_hairpaint.py <lod0_apose.obj> <out basecolor.png> [--size 2048]
        [--colour 0.075,0.064,0.060] [--seed 7] [--locks 34]

Also writes basecolor_hair.png beside it (white = hair) for hd_maps.py (tighter highlight, stronger strand relief).
--locks N paints N dreadlocks around the head in place of fine strands: round ropes with dark gaps and a twist
(for a portrait with locks; the hair shape stays the same).
The strand pattern is OURS (invented), the colour is the dark neutral of the original hair texture.
"""
import argparse
import os
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from hd_partid import load_obj, raster_positions  # noqa: E402


def noise1(x, rng_table):
    i = np.floor(x).astype(np.int64)
    t = x - i
    t = t * t * (3 - 2 * t)
    n = len(rng_table)
    return rng_table[i % n] * (1 - t) + rng_table[(i + 1) % n] * t


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("obj")
    ap.add_argument("out")
    ap.add_argument("--size", type=int, default=2048)
    ap.add_argument("--colour", default="0.105,0.092,0.088")
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--locks", type=int, default=0, help="number of dreadlocks around the head, 0 = fine strands")
    a = ap.parse_args()
    v, vt, f = load_obj(a.obj)
    pos, cov = raster_positions(v, vt, f, a.size)
    rng = np.random.default_rng(a.seed)
    tabs = [rng.random(4096).astype(np.float32) for _ in range(5)]
    lo, hi = v.min(0), v.max(0)
    crown = np.array([(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2 + 0.1 * (hi[1] - lo[1]), hi[2]])
    d = pos - crown
    # strands leave the crown: the angle around the vertical axis names the strand, the way down warps it a little
    ang = np.arctan2(d[..., 1], d[..., 0])
    down = np.sqrt((d ** 2).sum(-1))
    radius = 0.45
    u = ang * radius + 0.035 * np.sin(down * 5.0 + ang * 3.0) + 0.012 * noise1(down * 9.0 + 50, tabs[4])
    s = 0.50 * noise1(u * 55 + 300, tabs[0]) + 0.30 * noise1(u * 130 + 700, tabs[1]) + 0.20 * noise1(u * 310 + 900, tabs[2])
    clump = noise1(u * 14 + 100, tabs[3])                       # locks of hair: wide darker and lighter bands
    bright = 0.45 + 1.25 * s ** 1.6 + 0.35 * (clump - 0.5)
    if a.locks:
        wob = 0.05 * np.sin(down * 4.0 + ang * 2.0) + 0.03 * (noise1(down * 6.0 + 20, tabs[4]) - 0.5)
        q = (ang + wob) / (2 * np.pi) * a.locks                 # lock number + place across the lock
        idx = np.floor(q).astype(np.int64)
        t = q - idx
        ph = tabs[3][idx % 4096] * 6.283
        rope = np.clip(np.sin(np.pi * t) * 1.5 - 0.25, 0, 1) ** 0.8                         # round rope, dark gap between two locks
        twist = 0.5 + 0.5 * np.sin(down * 30.0 + (t - 0.5) * 4.0 + ph)
        fibre = noise1(q * 9 + down * 3 + 300, tabs[0])
        bright = (0.04 + 2.3 * rope * (0.35 + 0.65 * twist)) * (0.8 + 0.4 * fibre) * (0.85 + 0.3 * tabs[1][idx % 4096])
    col = np.array([float(x) for x in a.colour.split(",")], np.float32)
    img = np.clip(col[None, None, :] * bright[..., None], 0, 1)
    img[~cov] = col * 0.8
    Image.fromarray((img * 255).astype(np.uint8)).save(a.out)       # --colour is the stored (sRGB) value
    Image.fromarray(np.full((a.size, a.size), 255, np.uint8)).save(os.path.join(os.path.dirname(a.out), "basecolor_hair.png"))
    print("wrote", a.out, "covered %.1f %%" % (100 * cov.mean()))


if __name__ == "__main__":
    main()
