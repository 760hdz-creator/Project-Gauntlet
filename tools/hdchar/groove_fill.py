# groove_fill.py <obj in> <obj out> x0,x1 z0,z1 ymax [rounds 20] [limit 0.02]
# A generated face can have a narrow groove beside the nose bridge (Valkyrie RED): from the side its wall shows as
# a hard line through the eye, and the views paint its two walls from different pictures (a streak under the eye).
# Vertices in the box (x and z range, in front of ymax) that lie BELOW the mean of their neighbours (along the
# outward normal) are lifted towards it, a little per round, never more than `limit` in all. Bumps stay (the nose
# is not flattened). Vertex count, faces and UVs stay.
import sys
import numpy as np

src, dst = sys.argv[1:3]
x0, x1 = [float(t) for t in sys.argv[3].split(",")]
z0, z1 = [float(t) for t in sys.argv[4].split(",")]
ymax = float(sys.argv[5])
rounds = int(sys.argv[6]) if len(sys.argv) > 6 else 20
limit = float(sys.argv[7]) if len(sys.argv) > 7 else 0.02
lines = open(src).read().splitlines()
v = np.array([[float(x) for x in l.split()[1:4]] for l in lines if l.startswith("v ")])
f = np.array([[int(q.split("/")[0]) - 1 for q in l.split()[1:4]] for l in lines if l.startswith("f ")])
e = np.unique(np.sort(np.concatenate([f[:, [0, 1]], f[:, [1, 2]], f[:, [2, 0]]]), axis=1), axis=0)
e = np.concatenate([e, e[:, ::-1]])
deg = np.bincount(e[:, 0], minlength=len(v)).astype(float)
soft = lambda t: np.clip(t, 0, 1) ** 2 * (3 - 2 * np.clip(t, 0, 1))
box = (soft((v[:, 0] - x0) / 0.02) * soft((x1 - v[:, 0]) / 0.02) * soft((v[:, 2] - z0) / 0.02) * soft((z1 - v[:, 2]) / 0.02)
       * (v[:, 1] < ymax))
v0 = v.copy()
moved = np.zeros(len(v))
for _ in range(rounds):
    fn = np.cross(v[f[:, 1]] - v[f[:, 0]], v[f[:, 2]] - v[f[:, 0]])
    vn = np.zeros_like(v)
    for k in range(3):
        np.add.at(vn, f[:, k], fn)
    vn /= np.linalg.norm(vn, axis=1, keepdims=True) + 1e-12
    avg = np.zeros_like(v)
    np.add.at(avg, e[:, 0], v[e[:, 1]])
    avg /= np.maximum(deg, 1)[:, None]
    h = np.einsum("nd,nd->n", avg - v, vn)                   # > 0: the vertex lies under its neighbours
    step = np.minimum(np.clip(h, 0, None) * 0.6 * box, limit - moved)
    v += vn * step[:, None]
    moved += step
print("vertices in the box %d, lifted %d (over 0.002: %d), most %.4f" % (int((box > 0).sum()), int((moved > 1e-5).sum()), int((moved > 0.002).sum()), moved.max()))
it = iter(v)
with open(dst, "w") as o:
    for l in lines:
        o.write(("v %.6f %.6f %.6f" % tuple(next(it)) if l.startswith("v ") else l) + "\n")
