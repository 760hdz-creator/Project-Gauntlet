# nose_lift.py <obj in> <obj out> <cx> <z below nose> <z above nose> <half width> <lift>
# The mesh's nose sits lower than the painted one (Jester BLU: the grin was painted on the underside of the nose). The nose
# = what stands in front (-y) of the straight line from below to above it; that relief is moved up by <lift>. Only y of
# the face's front vertices changes; count, faces and UVs stay. Re-bake afterwards (same paintings).
import sys, numpy as np
from scipy.interpolate import LinearNDInterpolator
src, dst = sys.argv[1:3]; cx, zl, zh, hw, lift = map(float, sys.argv[3:8])
L = open(src).read().splitlines(); v = np.array([[float(q) for q in l.split()[1:4]] for l in L if l.startswith("v ")])
near = (np.abs(v[:, 0] - cx) < hw + .08) & (v[:, 2] > zl - .1) & (v[:, 2] < zh + lift + .12)
ymin = v[near, 1].min(); F = np.where(near & (v[:, 1] < ymin + 0.22))[0]
f = LinearNDInterpolator(v[F][:, [0, 2]], v[F, 1])
def relief(x, z):
    t = np.clip((z - zl) / (zh - zl), 0, 1); base = (1 - t) * f(x, np.full_like(z, zl)) + t * f(x, np.full_like(z, zh))
    n = np.nan_to_num(base - f(x, np.clip(z, zl, zh))); w = np.clip((hw - np.abs(x - cx)) / (0.35 * hw), 0, 1)
    return np.clip(n, 0, None) * w * ((z > zl) & (z < zh))
x, z = v[F, 0], v[F, 2]; a, b = relief(x, z), relief(x, z - lift)
print("front vertices %d, nose height before %.3f after %.3f, moved %d" % (len(F), a.max(), b.max(), (np.abs(a - b) > 1e-4).sum()))
v[F, 1] += a - b; it = iter(v)
open(dst, "w").write("\n".join("v %.6f %.6f %.6f" % tuple(next(it)) if l.startswith("v ") else l for l in L) + "\n")
