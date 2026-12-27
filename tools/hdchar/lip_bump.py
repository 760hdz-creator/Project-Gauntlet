# lip_bump.py <obj in> <obj out> <cx> <z> [amp 0.03] [sigma z 0.03] [half width 0.13] [ymax -0.1]
# A flat mouth area (the lips are only painted; from the side they do not stand out) gets a soft ridge: vertices of
# the face front (y < ymax; the face looks along -y) move forward by amp * gauss(z) * cos-falloff(x). Vertex count,
# faces and UVs stay. Valkyrie RED: cx 0.075, z 4.14.
import sys
import numpy as np
src, dst = sys.argv[1:3]
cx, z0 = float(sys.argv[3]), float(sys.argv[4])
amp, sz, hw, ymax = [float(sys.argv[i]) if len(sys.argv) > i else d for i, d in ((5, 0.03), (6, 0.03), (7, 0.13), (8, -0.1))]
L = open(src).read().splitlines()
v = np.array([[float(x) for x in l.split()[1:4]] for l in L if l.startswith("v ")])
wx = np.clip(1 - np.abs(v[:, 0] - cx) / hw, 0, 1); wx = wx * wx * (3 - 2 * wx)
d = amp * np.exp(-0.5 * ((v[:, 2] - z0) / sz) ** 2) * wx * (v[:, 1] < ymax) * (np.abs(v[:, 2] - z0) < 3 * sz)
v[:, 1] -= d
print("moved %d vertices, most %.3f" % (int((d > 0.001).sum()), float(d.max())))
it = iter(v)
with open(dst, "w") as o:
    for l in L:
        o.write(("v %.6f %.6f %.6f" % tuple(next(it)) if l.startswith("v ") else l) + "\n")
