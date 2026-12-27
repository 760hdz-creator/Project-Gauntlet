"""region_merge.py <obj> <base.png> <new.png> <out.png> "<weight 0..1, expression in x,y,z (np arrays), ramp(v,a,b)>" ["<faces: x,y,z,Nn>"]
Takes the new texture only inside a body region (soft edge through ramp), the base everywhere else. Keeps a painting from
spilling on parts behind the painted one."""
import sys, cv2, numpy as np
V, T, F = [], [], []
for l in open(sys.argv[1]):
    if l.startswith('v '): V.append([float(q) for q in l.split()[1:4]])
    elif l.startswith('vt '): T.append([float(q) for q in l.split()[1:3]])
    elif l.startswith('f '): F.append([[int(q) for q in p.split('/')[:2]] for p in l.split()[1:4]])
V, T, F = np.array(V), np.array(T), np.array(F) - 1
a, b = cv2.imread(sys.argv[2]).astype(np.float32), cv2.imread(sys.argv[3]).astype(np.float32); H, W = a.shape[:2]
ramp = lambda v, p, q: np.clip((v - p) / (q - p), 0, 1)
P = V[F[:, :, 0]]; UV = T[F[:, :, 1]] * [W, -H] + [0, H]
Nn = np.cross(P[:, 1] - P[:, 0], P[:, 2] - P[:, 0]); Nn /= np.linalg.norm(Nn, axis=1, keepdims=True) + 1e-12
x, y, z = P.mean(1).T; f = np.ones(len(F), bool) if len(sys.argv) < 7 else eval(sys.argv[6])
wt = np.zeros((H, W), np.float32)
x, y, z = P.reshape(-1, 3).T; w3 = (np.ones(len(x)) * eval(sys.argv[5])).reshape(-1, 3); f &= w3.max(1) > 0
for t, p in zip(UV[f], P[f]):
    lo, hi = np.maximum(np.floor(t.min(0)).astype(int) - 2, 0), np.minimum(np.ceil(t.max(0)).astype(int) + 3, [W, H])
    d = np.linalg.det(np.array([t[1] - t[0], t[2] - t[0]]))
    if (hi <= lo).any() or abs(d) < 1e-9: continue
    gx, gy = np.meshgrid(np.arange(lo[0], hi[0]) + .5, np.arange(lo[1], hi[1]) + .5)
    u = ((gx - t[0, 0]) * (t[2, 1] - t[0, 1]) - (gy - t[0, 1]) * (t[2, 0] - t[0, 0])) / d; v = ((t[1, 0] - t[0, 0]) * (gy - t[0, 1]) - (t[1, 1] - t[0, 1]) * (gx - t[0, 0])) / d
    m = (u > -.3) & (v > -.3) & (u + v < 1.3); q = p[0] + u[..., None] * (p[1] - p[0]) + v[..., None] * (p[2] - p[0]); x, y, z = q[..., 0], q[..., 1], q[..., 2]
    k = np.ones(x.shape) * eval(sys.argv[5]); r = wt[lo[1]:hi[1], lo[0]:hi[0]]; r[m] = np.maximum(r[m], k[m])
cv2.imwrite(sys.argv[4], a * (1 - wt[..., None]) + b * wt[..., None]); print('merged texels', int((wt > .5).sum()))
