"""Paint another level tier onto the SAME HD body: only what the tier's original textures change.

    <3d-gen venv python> tools/hdchar/hd_tierpaint.py <lod0_apose.obj> <parts base.npz> <parts tier.npz>
        <body basecolor.png> <out basecolor.png> [--skip TUNIC_FU,DUMMY] [--lo 0.10] [--hi 0.22] [--work 2048]

Why: a pipeline run per tier makes a new face and new muscles each time (identity drift, audit section 6). The
tiers of one colour share the body (Warrior YEL00 / 10 / 20: the same geometry in 10 to 12 of 16 parts), the
difference is paint: collar, bracer, leg wraps. So the body mesh, weights, normal map and face stay, and the base
colour changes only where the tier's original texture differs from the base tier's.
Rule: for every body texel, its 3D position in the A pose -> the nearest original triangle of the base tier and of
the new tier (bl_partdump.py --apose) -> the two original colours. Where they differ by more than --lo .. --hi the
tier's colour replaces the body's, shaded by the body's own fine detail (brightness / blurred brightness).
The tier colour is the original 32 px texture, smoothly enlarged: soft, but original. Parts whose GEOMETRY changes
in the tier (bracer bulk, shoulder pads) keep the base body's shape: not handled here.
"""
import argparse

import cv2
import numpy as np

from hd_partid import load_obj, raster_positions, tri_dist


def sample(d, pts, skip):
    keep = ~np.isin(d["nodes"][d["node"]], skip)
    tris, uvs, mats = d["tris"][keep], d["uvs"][keep], d["mats"][keep]
    best = np.empty(len(pts), np.int64)
    for s in range(0, len(pts), 20000):
        best[s:s + 20000] = tri_dist(pts[s:s + 20000], tris).argmin(1)
    t = tris[best]
    # barycentric coordinates of the point's projection, clamped into the triangle
    v0, v1, v2 = t[:, 1] - t[:, 0], t[:, 2] - t[:, 0], pts - t[:, 0]
    d00, d01, d11 = (v0 * v0).sum(1), (v0 * v1).sum(1), (v1 * v1).sum(1)
    d20, d21 = (v2 * v0).sum(1), (v2 * v1).sum(1)
    den = np.maximum(d00 * d11 - d01 * d01, 1e-12)
    b = np.clip((d11 * d20 - d01 * d21) / den, 0, 1)
    c = np.clip((d00 * d21 - d01 * d20) / den, 0, 1)
    a = np.clip(1 - b - c, 0, 1)
    w = np.stack([a, b, c], 1)
    w /= w.sum(1, keepdims=True)
    uv = (uvs[best] * w[..., None]).sum(1)
    col = np.zeros((len(pts), 3), np.float32)
    for m in np.unique(mats[best]):
        if m < 0:
            continue
        img = d["img%d" % m][..., :3]
        h, wd = img.shape[:2]
        sel = mats[best] == m
        x = (uv[sel, 0] % 1.0) * wd - 0.5
        y = (uv[sel, 1] % 1.0) * h - 0.5
        x0, y0 = np.floor(x).astype(int), np.floor(y).astype(int)
        fx, fy = (x - x0)[:, None], (y - y0)[:, None]
        g = lambda yy, xx: img[yy % h, xx % wd]
        col[sel] = (g(y0, x0) * (1 - fx) * (1 - fy) + g(y0, x0 + 1) * fx * (1 - fy) +
                    g(y0 + 1, x0) * (1 - fx) * fy + g(y0 + 1, x0 + 1) * fx * fy)
    return col


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("obj")
    ap.add_argument("base")
    ap.add_argument("tier")
    ap.add_argument("basecolor")
    ap.add_argument("out")
    ap.add_argument("--skip", default="TUNIC_FU,DUMMY")
    ap.add_argument("--lo", type=float, default=0.10)
    ap.add_argument("--hi", type=float, default=0.22)
    ap.add_argument("--work", type=int, default=2048)
    a = ap.parse_args()
    W = a.work
    v, vt, f = load_obj(a.obj)
    pos, cov = raster_positions(v, vt, f, W)
    pts = pos[cov].astype(np.float64)
    skip = a.skip.split(",")
    c0 = sample(np.load(a.base), pts, skip)
    c1 = sample(np.load(a.tier), pts, skip)
    diff = np.abs(c1 - c0).max(1)
    t = np.clip((diff - a.lo) / (a.hi - a.lo), 0, 1)
    mask = np.zeros((W, W), np.float32)
    mask[cov] = t * t * (3 - 2 * t)
    tier = np.zeros((W, W, 3), np.float32)
    tier[cov] = c1
    hd = cv2.imread(a.basecolor)[..., ::-1].astype(np.float32) / 255
    S = hd.shape[0]
    mask = cv2.resize(mask, (S, S), interpolation=cv2.INTER_LINEAR)
    tier = cv2.resize(tier, (S, S), interpolation=cv2.INTER_LINEAR)
    lum = hd @ np.array([0.3, 0.59, 0.11], np.float32)
    detail = np.clip(lum / np.maximum(cv2.GaussianBlur(lum, (0, 0), S / 80), 0.02), 0.75, 1.3)
    out = hd * (1 - mask[..., None]) + mask[..., None] * np.clip(tier * detail[..., None], 0, 1)
    cv2.imwrite(a.out, (np.clip(out, 0, 1) * 255).astype(np.uint8)[..., ::-1])
    print("texels %d, changed by the tier: %.1f %%" % (len(pts), 100 * (t > 0.5).mean()))


if __name__ == "__main__":
    main()
