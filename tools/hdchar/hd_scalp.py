"""Paint the body's scalp under a rigid hair part in the hair's colour, so a gap in the hair does not show skin.

    python tools/hdchar/hd_scalp.py <body lod0_apose.obj> <hair lod0_apose.obj> <body basecolor.png> <out.png>
        [--near 0.09] [--face-y -0.12] [--face-z 5.05] [--colour 0.105,0.092,0.088] [--min-z 4.7] [--work 2048]

A body texel is scalp if it lies within --near of the hair's surface and is not face: above --face-z or behind
--face-y (Blender axes of bl_char.py, the face looks to -y). Soft edge over the last third of --near.
"""
import argparse
import os
import sys

import numpy as np
from PIL import Image, ImageFilter
from scipy.spatial import cKDTree

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from hd_partid import load_obj, raster_positions  # noqa: E402


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("body")
    ap.add_argument("hair")
    ap.add_argument("base")
    ap.add_argument("out")
    ap.add_argument("--near", type=float, default=0.09)
    ap.add_argument("--face-y", type=float, default=-0.12)
    ap.add_argument("--face-z", type=float, default=5.05)
    ap.add_argument("--colour", default="0.105,0.092,0.088")
    ap.add_argument("--min-z", type=float, default=4.7)      # the skull only: not the neck and the back
    ap.add_argument("--work", type=int, default=2048)
    a = ap.parse_args()
    hv, _, hf = load_obj(a.hair)
    tri = hv[hf[:, :, 0]]
    pts = np.concatenate([hv, tri.mean(1), (tri[:, 0] + tri[:, 1]) / 2, (tri[:, 1] + tri[:, 2]) / 2, (tri[:, 0] + tri[:, 2]) / 2])
    lo = pts.min(0) - a.near
    v, vt, f = load_obj(a.body)
    keep = (v[f[:, :, 0]][:, :, 2] > lo[2]).any(1)             # only triangles at the height of the hair
    pos, cov = raster_positions(v, vt, f[keep], a.work)
    d, _ = cKDTree(pts).query(pos[cov])
    p = pos[cov]
    m = np.clip((a.near - d) / (a.near / 3), 0, 1) * ((p[:, 2] > a.face_z) | (p[:, 1] > a.face_y)) * (p[:, 2] > a.min_z)
    mask = np.zeros(cov.shape, np.float32)
    mask[cov] = m
    base = Image.open(a.base).convert("RGB")
    mk = Image.fromarray((mask * 255).astype(np.uint8)).resize(base.size, Image.BILINEAR).filter(ImageFilter.MaxFilter(5))
    mk = np.asarray(mk.filter(ImageFilter.GaussianBlur(3))).astype(np.float32)[..., None] / 255
    col = (np.array([float(x) for x in a.colour.split(",")]) * 255)[None, None, :]      # stored (sRGB) value
    out = np.asarray(base).astype(np.float32) * (1 - mk) + col * mk
    Image.fromarray(out.astype(np.uint8)).save(a.out)
    print("scalp texels %.2f %%" % (100 * (mk > 0.5).mean()))


if __name__ == "__main__":
    main()
