"""hair_specks.py <character folder> [--out <png>] [--sat 70] [--val 120]
White / silver specks in the hair (bits of background or highlight the texture bake left on curl tips): texels of
the hair's faces (work/hairmask.npy, per LOD0 vertex) that are grey and bright take the colour of the nearest hair
texel that is not. Only those texels change. Writes <out> (default work/basecolor_nospeck.png) and prints the count;
check picture work/hair_specks.jpg (specks in red on the texture)."""
import os, sys
import cv2, numpy as np
from scipy import ndimage

def opt(name, default):
    return type(default)(sys.argv[sys.argv.index(name) + 1]) if name in sys.argv else default
d = sys.argv[1]; w = os.path.join(d, "work")
out, sat, val = opt("--out", os.path.join(w, "basecolor_nospeck.png")), opt("--sat", 70), opt("--val", 120)
vt = []; ft = []; fv = []; vz = []
for l in open(os.path.join(w, "lod0_apose.obj")):
    if l.startswith("v "): vz.append(float(l.split()[3]))
    elif l.startswith("vt "): vt.append([float(x) for x in l.split()[1:3]])
    elif l.startswith("f "):
        p = [q.split("/") for q in l.split()[1:4]]; fv.append([int(q[0]) - 1 for q in p]); ft.append([int(q[1]) - 1 for q in p])
vt = np.array(vt); ft = np.array(ft); fv = np.array(fv)
hair = np.load(os.path.join(w, "hairmask.npy")).astype(bool)
img = cv2.imread(os.path.join(w, "basecolor.png")); T = img.shape[0]
px = vt * (T - 1); px[:, 1] = (T - 1) - px[:, 1]
m = np.zeros((T, T), np.uint8)
vz = np.array(vz)
# a face with one hair vertex counts, and the crown (top 0.35 of the model) whatever the mask says
for i in np.where(hair[fv].any(1) | (vz[fv] > vz.max() - 0.35).all(1))[0]:
    cv2.fillConvexPoly(m, np.round(px[ft[i]]).astype(np.int32), 1)
hsv = cv2.cvtColor(img, cv2.COLOR_BGR2HSV)
speck = (m > 0) & (hsv[..., 1] < sat) & (hsv[..., 2] > val)
speck = cv2.dilate(speck.astype(np.uint8), np.ones((5, 5), np.uint8)).astype(bool) & (m > 0)
good = (m > 0) & ~speck
iy, ix = ndimage.distance_transform_edt(~good, return_distances=False, return_indices=True)
res = img.copy(); res[speck] = img[iy[speck], ix[speck]]
cv2.imwrite(out, res)
chk = img.copy(); chk[speck] = (0, 0, 255); cv2.imwrite(os.path.join(w, "hair_specks.jpg"), cv2.resize(chk, (1024, 1024), interpolation=cv2.INTER_AREA))
print("HAIR_SPECKS %s: hair %d texels, specks %d (%.2f %%)" % (os.path.basename(d.rstrip("/\\")), int(m.sum()), int(speck.sum()), 100.0 * speck.sum() / max(1, m.sum())))
