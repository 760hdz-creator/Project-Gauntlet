# foreign_paint.py <obj> <texture in> <texture out> hair|pants <x0,x1 z0,z1> [hairmask.npy]
# Paint that does not belong on a part (a limb's picture projected through onto the body behind it: a fist on the
# hip, a shield rim or a bracer in the hair) is replaced by the nearest paint (3D distance) that does belong.
#   hair : faces of hair vertices (hairmask.npy) in the box; foreign = grey or pure red
#   pants: all faces in the box;                              foreign = skin / yellow / grey on red cloth
import os
import sys
import cv2
import numpy as np
from scipy.spatial import cKDTree

obj, tin, tout, mode = sys.argv[1:5]
x0, x1 = [float(t) for t in sys.argv[5].split(",")]; z0, z1 = [float(t) for t in sys.argv[6].split(",")]
L = open(obj).read().splitlines()
v = np.array([[float(x) for x in l.split()[1:4]] for l in L if l.startswith("v ")])
vt = np.array([[float(x) for x in l.split()[1:3]] for l in L if l.startswith("vt ")])
fl = [l.split()[1:4] for l in L if l.startswith("f ")]
f = np.array([[int(q.split("/")[0]) - 1 for q in t] for t in fl]); ft = np.array([[int(q.split("/")[1]) - 1 for q in t] for t in fl])
img = cv2.imread(tin); T = img.shape[0]
inb = (v[:, 0] > x0) & (v[:, 0] < x1) & (v[:, 2] > z0) & (v[:, 2] < z1)
import os
if os.environ.get("FP_Y"):                                   # FP_Y=y0,y1: also a depth range
    y0, y1 = [float(t) for t in os.environ["FP_Y"].split(",")]
    inb &= (v[:, 1] > y0) & (v[:, 1] < y1)
if len(sys.argv) > 7:
    inb &= np.load(sys.argv[7]).astype(bool)
sel = np.where(inb[f].all(1))[0]
px = vt * (T - 1); px[:, 1] = (T - 1) - px[:, 1]
reg = np.zeros((T, T), np.uint8); pos = np.zeros((T, T, 3), np.float32)
for i in sel:
    q = px[ft[i]]; lo = np.maximum(np.floor(q.min(0)).astype(int) - 1, 0); hi = np.minimum(np.ceil(q.max(0)).astype(int) + 2, T)
    xs, ys = np.meshgrid(np.arange(lo[0], hi[0]), np.arange(lo[1], hi[1]))
    pts = np.c_[xs.ravel(), ys.ravel()].astype(np.float64)
    M = np.array([q[1] - q[0], q[2] - q[0]]).T
    if abs(np.linalg.det(M)) < 1e-9:
        continue
    bc = np.linalg.solve(M, (pts - q[0]).T).T; bc = np.c_[1 - bc.sum(1), bc]
    ok = (bc > -0.3).all(1)
    X = pts[ok, 0].astype(int); Y = pts[ok, 1].astype(int)
    reg[Y, X] = 1; pos[Y, X] = bc[ok] @ v[f[i]]
hsv = cv2.cvtColor(img, cv2.COLOR_BGR2HSV).astype(np.int32); h, s, val = hsv[..., 0], hsv[..., 1], hsv[..., 2]
grey = (s < 75) & (val > 90)
if mode == "hair":
    bad = grey | ((s < 75) & (val > 40)) | (((h < 7) | (h > 172)) & (s > 140))      # dark grey too (a shield rim in shade)
    good = (h >= 10) & (h <= 30) & (s > 90)
elif mode == "hairstrict":                                   # a small box that is all hair: everything that is not
    bad = ~((h >= 10) & (h <= 30) & (s > 120))               # clearly hair paint goes (muddy leftovers of a fill)
    good = (h >= 14) & (h <= 28) & (s > 170) & (val > 130)
else:                                                        # measured on Valkyrie RED: cloth = hue 3..8, sat > 180
    # (not grey: the silver bikini lies in the same box)
    bad = (s >= int(os.environ.get("FP_SAT", "105"))) & (((h >= 9) & (h <= 40)) | ((h >= 5) & (h < 9) & (s < 170)))
    good = (h >= 2) & (h <= 8) & (s >= 185)
bad = (cv2.dilate((bad & (reg > 0)).astype(np.uint8), np.ones((15, 15), np.uint8)) > 0) & (reg > 0)
# the fill comes from paint a little away from the foreign picture (its dark outline is not a source)
good = good & (reg > 0) & ~(cv2.dilate(bad.astype(np.uint8), np.ones((41, 41), np.uint8)) > 0)
gy, gx = np.where(good); by, bx = np.where(bad)
if not len(gy) or not len(by):
    print("nothing to do"); cv2.imwrite(tout, img); sys.exit()
st = max(1, len(gy) // 400000); gy, gx = gy[::st], gx[::st]
d, k = cKDTree(pos[gy, gx]).query(pos[by, bx], k=48)
wk = 1.0 / (d + 1e-3) ** 2
c = (img[gy, gx][k].astype(np.float32) * wk[:, :, None]).sum(1) / wk.sum(1)[:, None]
out = img.copy(); out[by, bx] = c
# soften the replaced area a little (it is a fill, not a painting)
blur = cv2.GaussianBlur(out, (0, 0), 2.0); m = cv2.GaussianBlur(bad.astype(np.float32), (0, 0), 1.5)[..., None] * (reg > 0)[..., None]
out = (out * (1 - m) + blur * m).astype(np.uint8)
cv2.imwrite(tout, out)
print("%s: region texels %d, foreign %d (%.1f %%)" % (mode, int(reg.sum()), len(by), 100.0 * len(by) / reg.sum()))
