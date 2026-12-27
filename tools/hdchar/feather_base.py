# feather_base.py <obj after the cut> <moved.npy> <texture in> <texture out>: the texels of the faces that the
# feather cut moved lose their feather paint: every such face gets the colour of the nearest untouched,
# non-white place on the surface (3D distance). Seen places are painted over by the head views afterwards.
import sys, numpy as np, cv2
from scipy.spatial import cKDTree
obj, mv, tin, tout = sys.argv[1:5]
moved = np.load(mv); v, vt, f, ft = [], [], [], []
for l in open(obj):
    if l.startswith('v '): v.append([float(x) for x in l.split()[1:4]])
    elif l.startswith('vt '): vt.append([float(x) for x in l.split()[1:3]])
    elif l.startswith('f '):
        p = [q.split('/') for q in l.split()[1:]]
        f.append([int(q[0]) - 1 for q in p]); ft.append([int(q[1]) - 1 for q in p])
v, vt, f, ft = np.array(v), np.array(vt), np.array(f), np.array(ft)
img = cv2.imread(tin); T = img.shape[0]
soft = cv2.GaussianBlur(img, (0, 0), 6)
sel = moved[f].any(1); allm = moved[f].all(1)
px = lambda uv, im: im[np.clip(((1 - uv[:, 1]) * (T - 1)).round().astype(int), 0, T - 1), np.clip((uv[:, 0] * (T - 1)).round().astype(int), 0, T - 1)]
cf = np.where(~sel)[0]                                   # untouched faces: colour at the middle of each
cc = px(vt[ft[cf]].mean(1), soft).astype(np.int16); cp = v[f[cf]].mean(1)
ok = ~((cc.min(1) > 125) & ((cc.max(1) - cc.min(1)) < 75))
tree = cKDTree(cp[ok]); cols = cc[ok]
sf = np.where(sel)[0]
_, nn = tree.query(v[f[sf]].mean(1), k=8)
fc = np.median(cols[nn], axis=1).astype(np.uint8)
fill = img.copy(); am = np.zeros((T, T), np.uint8); sm = np.zeros((T, T), np.uint8)
P = np.stack([vt[ft[sf]][..., 0] * (T - 1), (1 - vt[ft[sf]][..., 1]) * (T - 1)], -1).round().astype(np.int32)
for i in np.argsort(allm[sf]):                           # the fully moved faces last
    c = tuple(int(x) for x in fc[i])
    cv2.fillPoly(fill, [P[i]], c); cv2.polylines(fill, [P[i]], True, c, 5)
    cv2.fillPoly(sm, [P[i]], 255); cv2.polylines(sm, [P[i]], True, 255, 5)
    if allm[sf[i]]: cv2.fillPoly(am, [P[i]], 255); cv2.polylines(am, [P[i]], True, 255, 5)
a = img.astype(np.int16)
white = (a.min(2) > 125) & ((a.max(2) - a.min(2)) < 75)
white = cv2.dilate(white.astype(np.uint8), np.ones((9, 9), np.uint8)) > 0
take = (am > 0) | ((sm > 0) & white)
out = img.copy(); out[take] = cv2.GaussianBlur(fill, (0, 0), 2)[take]
cv2.imwrite(tout, out)
print('faces', len(sf), 'fully moved', int(allm.sum()), 'texels replaced', int(take.sum()))
