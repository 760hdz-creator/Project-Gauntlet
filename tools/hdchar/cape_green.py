"""cape_green.py <lod0_apose.obj> <in.png> <out.png> <y min> <z min> <z max> <|x| max> : green Knight's cape.
Cloth texels behind y min whose colour is grey, yellow or olive take the cape's own green for their lightness; the folds
(lightness) stay. Skin and leather (a > 12) are left alone."""
import sys, cv2, numpy as np
V, T, F = [], [], []
for l in open(sys.argv[1]):
    if l.startswith('v '): V.append([float(q) for q in l.split()[1:4]])
    elif l.startswith('vt '): T.append([float(q) for q in l.split()[1:3]])
    elif l.startswith('f '): F.append([[int(q) for q in p.split('/')[:2]] for p in l.split()[1:4]])
V, T, F = np.array(V), np.array(T), np.array(F) - 1; y0, z0, z1, x1 = map(float, sys.argv[4:8])
im = cv2.imread(sys.argv[2]); H, W = im.shape[:2]; P = V[F[:, :, 0]].mean(1); UV = T[F[:, :, 1]] * [W, -H] + [0, H]
s = (P[:, 1] > y0) & (P[:, 2] > z0) & (P[:, 2] < z1) & (abs(P[:, 0]) < x1); mk = np.zeros((H, W), np.uint8)
for t in UV[s]: cv2.fillConvexPoly(mk, np.round(t * 8).astype(np.int32), 255, cv2.LINE_8, 3)
mk = mk > 0; lab = cv2.cvtColor(im.astype(np.float32) / 255, cv2.COLOR_BGR2LAB); L, a, b = lab[..., 0], lab[..., 1], lab[..., 2]
ch = np.hypot(a, b); hue = np.degrees(np.arctan2(b, a)); good = mk & (abs(hue - 130) < 7) & (ch > .8 * L) & (L > 3)
x = np.arange(4, 72, 4.); R = np.array([[np.median(q[good & (abs(L - k) < 3)]) if (good & (abs(L - k) < 3)).sum() > 200 else np.nan for q in (a, b)] for k in x])
ok = ~np.isnan(R[:, 0]); ga, gb = (np.interp(L, np.r_[0, x[ok]], np.r_[0, R[ok, i]]) for i in (0, 1)); gc = np.hypot(ga, gb)
w = np.maximum(np.clip((abs(hue - 130) - 8) / 8, 0, 1), np.clip((.85 - ch / np.maximum(gc, 1)) / .2, 0, 1)) * mk * (a < 12)
w = cv2.GaussianBlur(w.astype(np.float32), (0, 0), 1.5) * mk
lab[..., 1] += (ga - a) * w; lab[..., 2] += (gb - b) * w
o = np.clip(cv2.cvtColor(lab, cv2.COLOR_LAB2BGR) * 255, 0, 255).astype(np.uint8); o[w == 0] = im[w == 0]
cv2.imwrite(sys.argv[3], o); print('cape texels', mk.sum(), 'recoloured', int((w > .5).sum()))
