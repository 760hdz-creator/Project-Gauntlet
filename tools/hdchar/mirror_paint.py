# mirror_paint.py <obj> <texture in> <texture out> x0,y0,z0 x1,y1,z1 <radius> [fade 0.06] [cx]
# The paint inside a capsule (axis P0 -> P1, radius) is replaced by the paint of the model's other side: every texel
# there takes the colour of the nearest surface point of the mirrored model (mirror plane x = cx; without cx the
# plane is found from the model's own symmetry). Soft border (fade). For paint that a removed part left behind
# (plate_cut.py: the shield's picture on the wrist, the hip and the hair of Valkyrie RED).
import sys
import cv2
import numpy as np
from scipy.spatial import cKDTree

obj, tin, tout = sys.argv[1:4]
p0 = np.array([float(t) for t in sys.argv[4].split(",")]); p1 = np.array([float(t) for t in sys.argv[5].split(",")])
rad = float(sys.argv[6]); fade = float(sys.argv[7]) if len(sys.argv) > 7 else 0.06
L = open(obj).read().splitlines()
v = np.array([[float(x) for x in l.split()[1:4]] for l in L if l.startswith("v ")])
vt = np.array([[float(x) for x in l.split()[1:3]] for l in L if l.startswith("vt ")])
fl = [l.split()[1:4] for l in L if l.startswith("f ")]
f = np.array([[int(q.split("/")[0]) - 1 for q in t] for t in fl]); ft = np.array([[int(q.split("/")[1]) - 1 for q in t] for t in fl])
img = cv2.imread(tin).astype(np.float32); T = img.shape[0]
if len(sys.argv) > 8:
    cx = float(sys.argv[8])
else:                                                        # the plane with the smallest mirror residual
    tr = cKDTree(v); sub = v[::7]
    res = lambda c: float(np.median(tr.query(sub * [-1, 1, 1] + [2 * c, 0, 0])[0]))
    cs = np.arange(v[:, 0].mean() - 0.3, v[:, 0].mean() + 0.3, 0.005)
    cx = float(cs[int(np.argmin([res(c) for c in cs]))])
    print("mirror plane x = %.3f, residual %.4f" % (cx, res(cx)))


def cap(p):
    ax = p1 - p0; ln = np.linalg.norm(ax); ax = ax / ln
    t = np.clip((p - p0) @ ax, 0, ln)
    return np.linalg.norm(p - p0 - np.outer(t, ax), axis=1)


d = cap(v)
wv = np.clip((rad - d) / fade, 0, 1); wv = wv * wv * (3 - 2 * wv)
# the source: a dense cloud of points with their colours on the faces that the mirrored capsule can reach
vm = v * [-1, 1, 1] + [2 * cx, 0, 0]
src = np.where((cap(vm)[f] < rad + 0.25).any(1))[0]
ar = 0.5 * np.linalg.norm(np.cross(v[f[src, 1]] - v[f[src, 0]], v[f[src, 2]] - v[f[src, 0]]), axis=1)
rng = np.random.default_rng(1)
N = 3000000
pick = rng.choice(len(src), N, p=ar / ar.sum())
b = rng.random((N, 2)); sw = b.sum(1) > 1; b[sw] = 1 - b[sw]; b = np.c_[1 - b.sum(1), b]
P = (v[f[src[pick]]] * b[:, :, None]).sum(1)
U = (vt[ft[src[pick]]] * b[:, :, None]).sum(1)
col = img[np.clip(np.round((1 - U[:, 1]) * (T - 1)).astype(int), 0, T - 1), np.clip(np.round(U[:, 0] * (T - 1)).astype(int), 0, T - 1)]
tree = cKDTree(P * [-1, 1, 1] + [2 * cx, 0, 0])              # the cloud, mirrored to this side
out = img.copy(); acc = np.zeros((T, T), np.float32); n_tex = 0
px = vt * (T - 1); px[:, 1] = (T - 1) - px[:, 1]
for i in np.where(wv[f].max(1) > 0)[0]:
    q = px[ft[i]]; lo = np.floor(q.min(0)).astype(int) - 1; hi = np.ceil(q.max(0)).astype(int) + 2
    lo = np.maximum(lo, 0); hi = np.minimum(hi, T)
    xs, ys = np.meshgrid(np.arange(lo[0], hi[0]), np.arange(lo[1], hi[1]))
    pts = np.c_[xs.ravel(), ys.ravel()].astype(np.float64)
    M = np.array([q[1] - q[0], q[2] - q[0]]).T
    if abs(np.linalg.det(M)) < 1e-9:
        continue
    bc = np.linalg.solve(M, (pts - q[0]).T).T; bc = np.c_[1 - bc.sum(1), bc]
    ok = (bc > -0.35).all(1)                                 # a little over the edge: no unpainted seam texels
    if not ok.any():
        continue
    inside = (bc[ok] > -1e-6).all(1)
    p3 = bc[ok] @ v[f[i]]; w = np.clip(bc[ok] @ wv[f[i]], 0, 1)
    dd, k = tree.query(p3, k=4)
    wk = 1.0 / (dd + 1e-4); c = (col[k] * wk[:, :, None]).sum(1) / wk.sum(1)[:, None]
    X = pts[ok, 0].astype(int); Y = pts[ok, 1].astype(int)
    new = acc[Y, X] < np.where(inside, 2.0, 1.0)             # inside a face beats the over-the-edge fill
    X, Y, c, w, ins = X[new], Y[new], c[new], w[new], inside[new]
    out[Y, X] = img[Y, X] * (1 - w[:, None]) + c * w[:, None]
    acc[Y, X] = np.where(ins, 2.0, 1.0); n_tex += int(ins.sum())
cv2.imwrite(tout, np.clip(out, 0, 255).astype(np.uint8))
print("texels repainted from the other side: %d" % n_tex)
