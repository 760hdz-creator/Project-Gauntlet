"""blend_z.py <lod0_apose.obj> <texture for below> <texture for above> <z> <out>: joins two versions of one body texture by
height (a painting of the upper body must not touch the lower cloth that was painted from its own, closer view)."""
import sys
import numpy as np, cv2
obj, lo, hi, z, out = sys.argv[1:6]; z = float(z)
V, VT, F = [], [], []
for ln in open(obj):
    t = ln.split()
    if not t: continue
    if t[0] == "v": V.append([float(x) for x in t[1:4]])
    elif t[0] == "vt": VT.append([float(x) for x in t[1:3]])
    elif t[0] == "f": F.append([[int(k) - 1 for k in c.split("/")[:2]] for c in t[1:]])
V, VT = np.array(V), np.array(VT); a = cv2.imread(lo, -1); b = cv2.imread(hi, -1); H, W = a.shape[:2]
m = np.zeros((H, W), np.uint8)
for f in F:
    if V[[c[0] for c in f], 2].mean() > z:
        q = VT[[c[1] for c in f]]; cv2.fillPoly(m, [np.stack([q[:, 0] * W, (1 - q[:, 1]) * H], 1).round().astype(np.int32)], 1)
m = cv2.dilate(m, np.ones((3, 3), np.uint8)) > 0
cv2.imwrite(out, np.where(m[..., None], b, a)); print("BLEND_Z above %.1f %%" % (100 * m.mean()))
