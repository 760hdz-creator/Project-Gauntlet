"""ao_clean.py: takes the black speckle out of an ambient occlusion bake.

Where a cloth has two faces on (nearly) the same spot, the bake rays start on the wrong side of the other face for
some texels and not for their neighbours: the map turns into black and white blocks there, and the blur in hd_maps.py
makes dark smudges of them on the cloth (capes, coat tails). A real crease gets dark over several texels, speckle jumps
within one. Where such jumps are dense, the dark texels take the mean of the bright ones around them.

    clean(ao 0..1, used mask) -> ao, changed mask;   python -I ao_clean.py <work folder>... : prints the share changed
"""
import os
import sys

import cv2
import numpy as np


def used(work, n):
    """texels that the model's layout covers"""
    T, F = [], []
    for l in open(os.path.join(work, "lod0_apose.obj")):
        if l.startswith("vt "):
            T.append([float(q) for q in l.split()[1:3]])
        elif l.startswith("f "):
            F.append([int(q.split("/")[1]) - 1 for q in l.split()[1:4]])
    p = np.array(T) * (n - 1)
    p[:, 1] = (n - 1) - p[:, 1]
    m = np.zeros((n, n), np.uint8)
    for f in F:
        cv2.fillConvexPoly(m, np.round(p[f]).astype(np.int32), 1)
    return m


def clean(ao, um):
    a, u = ao.astype(np.float32), um.astype(np.float32)
    j = np.zeros_like(a)
    for ax in (0, 1):
        d = (abs(np.diff(a, axis=ax)) > 0.4) & (np.minimum(*(np.take(u, r, ax) for r in (range(1, a.shape[ax]), range(a.shape[ax] - 1)))) > 0)
        j += np.pad(d, [(0, 1), (0, 0)] if ax == 0 else [(0, 0), (0, 1)])
    box = lambda t, k: cv2.blur(t, (k, k))
    dens = box(j * u, 13) / np.maximum(box(u, 13), 1e-3)
    zone = cv2.dilate((dens > 0.07).astype(np.uint8), np.ones((21, 21), np.uint8)) > 0
    top = cv2.dilate(a * u, np.ones((9, 9), np.uint8))
    lit = u * (a >= top - 0.25) * (a > 0.45)                # the texels whose rays started on the right side
    n = box(lit, 41)
    ref = np.where(n > 0.04, box(a * lit, 41) / np.maximum(n, 1e-3), 0)
    bad = zone & (um > 0) & (a < ref - 0.28)
    good = u * (~bad)
    out, left = a.copy(), bad.copy()
    for k in (9, 17, 33, 65):
        d = box(good, k)
        ok = left & (d > 0.08)
        out[ok] = (box(a * good, k) / np.maximum(d, 1e-3))[ok]
        left &= ~ok
    return out, bad


if __name__ == "__main__":
    for w in sys.argv[1:]:
        a = cv2.imread(os.path.join(w, "ao.png"), 0) / 255.0
        m = used(w, a.shape[0])
        o, b = clean(a, m)
        print("%-16s speckle %.2f %% of the used texels" % (os.path.basename(os.path.dirname(w.rstrip("/"))), 100 * b.sum() / m.sum()), flush=True)
