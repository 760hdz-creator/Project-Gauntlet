"""copy_top.py <obj> <source texture> <target texture> <out texture> <z>: copies the texels of every face that lies wholly
above height z from the source to the target texture (same model, same layout). Medusa: four colours, one model; the approved
yellow head goes onto the others. A face below z that shares texels with a copied one keeps the target's paint."""
import sys
import cv2, numpy as np
L = open(sys.argv[1]).read().splitlines()
v = np.array([[float(x) for x in l.split()[1:4]] for l in L if l.startswith("v ")])
vt = np.array([[float(x) for x in l.split()[1:3]] for l in L if l.startswith("vt ")])
f = [[q.split("/") for q in l.split()[1:]] for l in L if l.startswith("f ")]
s, t = cv2.imread(sys.argv[2]), cv2.imread(sys.argv[3]); T = t.shape[0]; assert s.shape == t.shape
up, lo = np.zeros((T, T), np.uint8), np.zeros((T, T), np.uint8); z = float(sys.argv[5])
for p in f:
    q = np.array([vt[int(a[1]) - 1] for a in p]); q = np.round(np.stack([q[:, 0] * T - .5, (1 - q[:, 1]) * T - .5], 1)).astype(np.int32)
    cv2.fillConvexPoly(up if min(v[int(a[0]) - 1][2] for a in p) > z else lo, q, 1)
m = (cv2.dilate(up, np.ones((5, 5), np.uint8)) > 0) & (lo == 0)
d = np.abs(s.astype(int) - t).sum(2) > 24
t[m] = s[m]; cv2.imwrite(sys.argv[4], t); print("COPY_TOP: %d texels, %d of them differed" % (m.sum(), (m & d).sum()))
