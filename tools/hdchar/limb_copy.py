"""limb_copy.py <character folder> <gtm file> <texture in> <texture out> [--tol 18] [--mask out.png]
Removes "limb copies": the picture of a fist or bracer that the texture painting projected THROUGH the hanging arm
onto the body behind it (a fist on the hip: seen in the game as soon as the arm moves away).
Marked are only (1) the body straight behind the HAND, seen from the side, and (2) body behind the hand or forearm
(side and the two 45 degree views of that side) that has the arm's colour there.
The marked spot is not blurred over: like a clone stamp, each band of it takes the real paint that lies a fixed step
away on the body (the step whose paint fits the spot's edge best), so skin grain and cloth pattern stay sharp.
(A first version filled the whole flank with averaged paint: smudged, "looks kinda bad".)
Arm bones by name from the .gtm (bone order = columns of work/weights.npy)."""
import os, re, struct, sys
import cv2, numpy as np
from scipy.spatial import cKDTree

def opt(name, default):
    return type(default)(sys.argv[sys.argv.index(name) + 1]) if name in sys.argv else default
d, gtm, tin, tout = sys.argv[1:5]
TOL, GAP, RAD, BAND = opt("--tol", 18.0), opt("--gap", 0.15), opt("--rad", 0.05), opt("--band", 0.3)
name = os.path.basename(d.rstrip("/\\"))
b = open(gtm, "rb").read(); nb = struct.unpack_from("<I", b, 4)[0]
bones = [b[16 + i * 56:32 + i * 56].split(b"\0")[0].decode() for i in range(nb)]
HAND = [i for i, x in enumerate(bones) if re.match(r"^(L_WRIST|R_WRIST|LEFTHAND|RIGHTHAN|RHEND)$", x)]
FORE = [i for i, x in enumerate(bones) if re.match(r"^(L_ELBO|R_ELBO|LEFTL#0|RIGHT#2)$", x)]
UPPER = [i for i, x in enumerate(bones) if re.match(r"^(L_SHOULD|R_SHOULD|LEFTU#0|RIGHT#0)$", x)]
L = open(os.path.join(d, "work", "lod0_apose.obj")).read().splitlines()
v = np.array([[float(x) for x in l.split()[1:4]] for l in L if l.startswith("v ")])
vt = np.array([[float(x) for x in l.split()[1:3]] for l in L if l.startswith("vt ")])
fl = [l.split()[1:4] for l in L if l.startswith("f ")]
f = np.array([[int(q.split("/")[0]) - 1 for q in t] for t in fl]); ft = np.array([[int(q.split("/")[1]) - 1 for q in t] for t in fl])
W = np.load(os.path.join(d, "work", "weights.npy"))
armv = W[:, HAND + FORE + UPPER].sum(1); lowv = W[:, HAND + FORE].sum(1); handv = W[:, HAND].sum(1)
img = cv2.imread(tin); T = img.shape[0]
flow = lowv[f].min(1) > 0.5                                   # a face of the forearm or hand
fhand = handv[f].min(1) > 0.5
fbody = armv[f].max(1) < 0.3                                  # a face of the body (the shoulder in between is left alone)
z0, z1 = v[lowv > 0.5][:, 2].min() - 0.8, v[lowv > 0.5][:, 2].max() + 0.8
fbody &= (v[f][:, :, 2].max(1) > z0) & (v[f][:, :, 2].min(1) < z1)
px = vt * (T - 1); px[:, 1] = (T - 1) - px[:, 1]
reg = np.zeros((T, T), np.uint8); pos = np.zeros((T, T, 3), np.float32)        # 1 = body, 2 = forearm, 3 = hand
nrm = np.zeros((T, T, 3), np.float32)
fn = np.cross(v[f[:, 1]] - v[f[:, 0]], v[f[:, 2]] - v[f[:, 0]]); fn /= np.linalg.norm(fn, axis=1, keepdims=True) + 1e-12
for i in np.where(flow | fbody)[0]:
    q = px[ft[i]]; lo = np.maximum(np.floor(q.min(0)).astype(int) - 1, 0); hi = np.minimum(np.ceil(q.max(0)).astype(int) + 2, T)
    M = np.array([q[1] - q[0], q[2] - q[0]]).T
    if abs(np.linalg.det(M)) < 1e-9:
        continue
    xs, ys = np.meshgrid(np.arange(lo[0], hi[0]), np.arange(lo[1], hi[1]))
    pts = np.c_[xs.ravel(), ys.ravel()].astype(np.float64)
    bc = np.linalg.solve(M, (pts - q[0]).T).T; bc = np.c_[1 - bc.sum(1), bc]
    ok = (bc > -0.25).all(1)
    X = pts[ok, 0].astype(int); Y = pts[ok, 1].astype(int)
    reg[Y, X] = 1 if fbody[i] else (3 if fhand[i] else 2); pos[Y, X] = bc[ok] @ v[f[i]]; nrm[Y, X] = fn[i]
lab = cv2.cvtColor(cv2.GaussianBlur(img, (0, 0), 2.0), cv2.COLOR_BGR2LAB).astype(np.float32)
ay, ax = np.where(reg >= 2); st = max(1, len(ay) // 250000); ay, ax = ay[::st], ax[::st]
A, Ac, Ah = pos[ay, ax].astype(np.float64), lab[ay, ax], reg[ay, ax] == 3
S = 3                                                         # the test runs on every third texel
by, bx = np.where(reg[::S, ::S] == 1); by, bx = by * S, bx * S
B, Bc, Bn = pos[by, bx].astype(np.float64), lab[by, bx], nrm[by, bx].astype(np.float64)
cx = float(np.median(v[armv < 0.3][:, 0]))
hit = np.zeros(len(B), bool)
for sgn in (1.0, -1.0):                                       # the arm of this side
    onside = (A[:, 0] - cx) * sgn > 0
    if onside.sum() < 50:
        continue
    As, Acs, Ahs = A[onside], Ac[onside], Ah[onside]
    for ang in (0.0, 45.0, -45.0):
        a = np.radians(ang); dr = np.array([sgn * np.cos(a), np.sin(a), 0.0]); side = np.array([-dr[1], dr[0], 0.0])
        dist, idx = cKDTree(np.c_[As @ side, As[:, 2]]).query(np.c_[B @ side, B[:, 2]], k=24, distance_upper_bound=RAD)
        val = np.isfinite(dist); idx = np.where(val, idx, 0)
        ahead = (As @ dr)[idx] - (B @ dr)[:, None]
        # the arm point lies in front of the body point, which faces that way (not through the body from its far side)
        front = val & (ahead > GAP) & (ahead < 1.6) & ((Bn @ dr) > 0.3)[:, None]
        dc = np.linalg.norm(Acs[idx] - Bc[:, None, :], axis=2)
        hit |= np.where(front, dc, 1e9).min(1) < TOL
        if ang == 0.0:
            hit |= (front & Ahs[idx]).sum(1) >= 4             # straight behind the hand: whatever its colour
bad = np.zeros((T, T), np.uint8); bad[by[hit], bx[hit]] = 1
bad = cv2.dilate(bad, np.ones((S + 2, S + 2), np.uint8))
bad = cv2.morphologyEx(bad, cv2.MORPH_OPEN, np.ones((9, 9), np.uint8))          # no lone specks
bad = (cv2.dilate(bad, np.ones((13, 13), np.uint8)) > 0) & (reg == 1)
if "--mask" in sys.argv:
    cv2.imwrite(opt("--mask", ""), bad.astype(np.uint8) * 255)
good = (reg == 1) & ~(cv2.dilate(bad.astype(np.uint8), np.ones((9, 9), np.uint8)) > 0)
ring = (reg == 1) & (cv2.dilate(bad.astype(np.uint8), np.ones((41, 41), np.uint8)) > 0) & good
gy, gx = np.where(good); yy, xx = np.where(bad)
if len(yy) < 50 or not len(gy):
    cv2.imwrite(tout, img); print(name, "no copies"); sys.exit()
Gp = pos[gy, gx]; Gc = img[gy, gx].astype(np.float32); tree = cKDTree(Gp)
Pb = pos[yy, xx]; ry, rx = np.where(ring); Pr = pos[ry, rx]; Cr = img[ry, rx].astype(np.float32)
out = img.copy(); rng = np.random.default_rng(1); steps = []
cand = np.array([[0.0, dy, dz] for dy in np.arange(-0.72, 0.73, 0.06) for dz in np.arange(-0.36, 0.37, 0.06)])
for sgn in (1.0, -1.0):
    sb = (Pb[:, 0] - cx) * sgn > 0
    if not sb.any():
        continue
    for zb in np.arange(Pb[sb][:, 2].min(), Pb[sb][:, 2].max() + 1e-6, BAND):
        m = sb & (Pb[:, 2] >= zb) & (Pb[:, 2] < zb + BAND)
        if m.sum() < 20:
            continue
        P = Pb[m]; mr = ((Pr[:, 0] - cx) * sgn > 0) & (Pr[:, 2] >= zb - 0.05) & (Pr[:, 2] < zb + BAND + 0.05)
        Ps = P[rng.choice(len(P), min(300, len(P)), replace=False)]
        Rs_i = rng.choice(np.where(mr)[0], min(300, int(mr.sum())), replace=False) if mr.sum() else np.zeros(0, int)
        best = None
        for t in cand:
            if np.hypot(t[1], t[2]) < 0.1:
                continue
            dd, _ = tree.query(Ps + t)                        # the step must land on clean body paint
            if np.percentile(dd, 95) > 0.07:
                continue
            if len(Rs_i):
                dr_, ir = tree.query(Pr[Rs_i] + t)
                fit = float(np.abs(Gc[ir] - Cr[Rs_i]).mean()) + 40.0 * float(np.percentile(dr_, 90))
            else:
                fit = 0.0
            fit += 6.0 * np.hypot(t[1], t[2])                 # a short step rather than a long one
            if best is None or fit < best[0]:
                best = (fit, t)
        if best is None:                                      # no step fits: the nearest clean paint, texel by texel
            _, k = tree.query(P); col = Gc[k]; steps.append("near")
        else:
            t = best[1]; _, k = tree.query(P + t); col = Gc[k]
            if len(Rs_i):                                     # the copied paint takes the tone of the spot's edge
                _, ir = tree.query(Pr[Rs_i] + t); col = col + np.clip((Cr[Rs_i] - Gc[ir]).mean(0), -25, 25)
            steps.append("%.2f,%.2f" % (t[1], t[2]))
        out[yy[m], xx[m]] = np.clip(col, 0, 255)
# only the spot's edge is softened
e = cv2.GaussianBlur(bad.astype(np.float32), (0, 0), 3.0); e = (4 * e * (1 - e))[..., None] * (reg == 1)[..., None]
w = (reg == 1).astype(np.float32)
sm = cv2.GaussianBlur(out.astype(np.float32) * w[..., None], (0, 0), 1.5) / (cv2.GaussianBlur(w, (0, 0), 1.5)[..., None] + 1e-4)
out = (out * (1 - e) + sm * e).astype(np.uint8)
cv2.imwrite(tout, out)
print("%s: body texels %d, copies %d (%.1f %%), steps %s" % (name, int((reg == 1).sum()), len(yy), 100.0 * len(yy) / (reg == 1).sum(), " ".join(steps)))
