"""hand_scale.py <old obj> <new obj> <factor> [--wrist 0.17] [--ramp 0.07]: makes both hands of a figure smaller or larger.

The hand is everything beyond the wrist, measured from the finger end along the lower arm (figure units). It is scaled
around the wrist point; over the ramp behind the wrist the factor goes back to 1, so the arm and the sleeve keep their
place. Vertex order, faces and texture layout stay as they are: hand the two files to bl_setverts.py to change master.blend.
Wizard BLU, 2026-12-24: hands 0.39 x 0.30 against 0.34 x 0.26 on the other Wizards -> factor 0.84.
"""
import argparse

import numpy as np

p = argparse.ArgumentParser()
p.add_argument("old"); p.add_argument("new"); p.add_argument("factor", type=float)
p.add_argument("--wrist", type=float, default=0.17); p.add_argument("--ramp", type=float, default=0.07)
a = p.parse_args()
L = open(a.old).read().splitlines()
ix = [i for i, l in enumerate(L) if l.startswith("v ")]
v = np.array([[float(x) for x in L[i].split()[1:4]] for i in ix])
n = v.copy()
for s in (-1, 1):
    x = v[:, 0] * s
    tip = v[x > x.max() - 0.05].mean(0)
    r = np.linalg.norm(v - tip, axis=1)
    ax = v[(r > .5) & (r < .8) & (x > x.max() - .75) & (v[:, 2] > tip[2] + .2)].mean(0) - tip
    ax /= np.linalg.norm(ax)
    t = (v - tip) @ ax
    off = np.linalg.norm(np.cross(v - tip, ax), axis=1)
    near = off < 0.4
    q = v[near & (t < a.wrist)]
    c = q.mean(0); c = c + ax * (a.wrist - (c - tip) @ ax)          # the wrist point: on the middle line of the hand
    w = np.where(near, np.clip((a.wrist + a.ramp - t) / a.ramp, 0, 1), 0)
    k = 1 + (a.factor - 1) * w[:, None]
    n = np.where(w[:, None] > 0, c + (v - c) * k, n)
    print("side %+d: %d vertices moved, largest move %.3f" % (s, (w > 0).sum(), np.linalg.norm(n - v, axis=1)[w > 0].max()))
for i, q in zip(ix, n):
    L[i] = "v %.6f %.6f %.6f" % tuple(q)
open(a.new, "w").write("\n".join(L) + "\n")
