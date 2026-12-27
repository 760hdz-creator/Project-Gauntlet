"""patch_even.py <lod0_apose.obj> <in.png> <out.png> "<expr in x,y,z>" [rings 6] [limits 12,22] [weight of lightness .6]
Ragged patches on cloth, where paintings from several views met: every texel is compared with the middle colour of the
surface around it (faces joined by edges, so a layer below or above does not count). What differs more than the limits
takes that colour; folds and stitches below the limits stay."""
import sys, cv2, numpy as np
a = sys.argv; V, T, F = [], [], []
for l in open(a[1]):
    if l.startswith('v '): V.append([float(q) for q in l.split()[1:4]])
    elif l.startswith('vt '): T.append([float(q) for q in l.split()[1:3]])
    elif l.startswith('f '): F.append([[int(q) for q in p.split('/')[:2]] for p in l.split()[1:4]])
V, T, F = np.array(V), np.array(T), np.array(F) - 1; im = cv2.imread(a[2]); H, W = im.shape[:2]
R = int(a[5]) if len(a) > 5 else 6; lo, hi = map(float, (a[6] if len(a) > 6 else '12,22').split(',')); kl = float(a[7]) if len(a) > 7 else .6
x, y, z = V[F[:, :, 0]].mean(1).T; s = np.where(eval(a[4]))[0]; f = F[s, :, 0]; uv = T[F[s, :, 1]] * [W, -H] + [0, H]
lab = cv2.cvtColor(im.astype(np.float32) / 255, cv2.COLOR_BGR2LAB); fid = np.full((H, W), -1, np.int32)
for i, t in enumerate(uv): cv2.fillConvexPoly(fid, np.round(t).astype(np.int32), i)
m = fid >= 0; n = len(s); cnt = np.maximum(np.bincount(fid[m], minlength=n), 1)
b = np.array([[0, 0], [1, 0], [0, 1], [.34, .33], [.5, .2], [.2, .5], [.2, .2]]); b = np.c_[b, 1 - b.sum(1)][3:]          # four samples inside a face
p = np.einsum('kj,njd->nkd', b, uv); c = lab[np.clip(p[..., 1].astype(int), 0, H - 1), np.clip(p[..., 0].astype(int), 0, W - 1)]
from collections import defaultdict
E = defaultdict(list)
for i, t in enumerate(f):
    for j in range(3): E[tuple(sorted((t[j], t[j - 1])))].append(i)
nb = [[] for _ in range(n)]
for q in E.values():
    for i in q: nb[i] += [j for j in q if j != i]
med = np.zeros((n, 3), np.float32)
for i in range(n):
    seen = {i}; ring = [i]
    for _ in range(R): ring = [j for k in ring for j in nb[k] if j not in seen and not seen.add(j)]
    med[i] = np.median(c[list(seen)].reshape(-1, 3), axis=0)
for _ in range(4): med = np.array([.5 * med[i] + .5 * (med[nb[i]].mean(0) if nb[i] else med[i]) for i in range(n)], np.float32)
M = cv2.GaussianBlur(np.where(m[..., None], med[np.maximum(fid, 0)], 0), (0, 0), 3) / np.maximum(cv2.GaussianBlur(m.astype(np.float32), (0, 0), 3), 1e-3)[..., None]
d = cv2.GaussianBlur(lab, (0, 0), 1.5) - M; d = np.sqrt((kl * d[..., 0]) ** 2 + d[..., 1] ** 2 + d[..., 2] ** 2)
w = np.clip((d - lo) / (hi - lo), 0, 1) * m; w = cv2.GaussianBlur(cv2.dilate(w.astype(np.float32), np.ones((7, 7))), (0, 0), 2)[..., None] * cv2.dilate(m.astype(np.uint8), np.ones((5, 5)))[..., None]
o = np.clip(cv2.cvtColor((lab * (1 - w) + M * w).astype(np.float32), cv2.COLOR_LAB2BGR) * 255, 0, 255).astype(np.uint8); o[w[..., 0] == 0] = im[w[..., 0] == 0]
cv2.imwrite(a[3], o); print('faces', n, 'evened share %.3f' % (w[m] > .5).mean())
