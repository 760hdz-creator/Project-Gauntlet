"""Green Dwarf (2026-12-24, user: bald with a ponytail, like the original model): the topknot is folded flat onto a smooth
bald dome and the two cloth tails at the back are drawn together to one ponytail. Vertex count, faces and UV order stay.
    bald_dome.py <obj in> <obj out>
"""
import sys
import numpy as np
import scipy.sparse as sp
from scipy.sparse.linalg import spsolve
src, dst = sys.argv[1:3]
L = open(src).read().splitlines()
V = np.array([[float(q) for q in l.split()[1:4]] for l in L if l.startswith("v ")])
F = [[int(q.split("/")[0]) - 1 for q in l.split()[1:]] for l in L if l.startswith("f ")]
E = np.array(sorted({(min(a, b), max(a, b)) for q in F for a, b in zip(q, q[1:] + q[:1])}))
n = len(V); CX, CY = -.035, .0
A = sp.coo_matrix((np.ones(len(E) * 2), (np.r_[E[:, 0], E[:, 1]], np.r_[E[:, 1], E[:, 0]])), (n, n)).tocsr()
zc = np.interp(V[:, 1], [-.2, .25], [3.05, 3.09])
top = V[:, 2] > zc
rim = ~top & (np.asarray(A @ top.astype(float)).ravel() > 0)
th = np.arctan2(V[:, 1] - CY, V[:, 0] - CX)
# rim outline (radius and height by angle), smooth
an = np.linspace(-np.pi, np.pi, 73); R, Z = [], []
for a in an:
    w = np.exp(-(np.angle(np.exp(1j * (th[rim] - a))) / .12) ** 2) + 1e-9
    R.append((w * np.hypot(V[rim, 0] - CX, V[rim, 1] - CY)).sum() / w.sum()); Z.append((w * V[rim, 2]).sum() / w.sum())
print("rim verts", rim.sum(), "radius", np.min(R).round(3), np.max(R).round(3), "z", np.min(Z).round(3), np.max(Z).round(3))
# flat map of the patch on the unit disc: every vertex in the middle of its neighbours
I = np.where(top)[0]; k = -np.ones(n, int); k[I] = np.arange(len(I))
D = sp.diags(np.asarray(A[I].sum(1)).ravel()); Lp = (D - A[I][:, I]).tocsc(); B = A[I][:, np.where(rim)[0]]
uv = np.stack([spsolve(Lp, B @ f(th[rim])) for f in (np.cos, np.sin)], 1)
r = np.hypot(uv[:, 0], uv[:, 1]); a = np.arctan2(uv[:, 1], uv[:, 0])
o = np.argsort(r); eq = np.empty(len(r)); eq[o] = np.sqrt((np.arange(len(r)) + .5) / len(r))
r2 = .75 * eq + .25 * r; print("patch verts", len(I))
Ri, Zi = np.interp(a, an, R), np.interp(a, an, Z); H = float(sys.argv[3]) if len(sys.argv) > 3 else .21
N = V.copy(); m = Zi * r2 ** 2 + np.mean(Z) * (1 - r2 ** 2)
N[I] = np.stack([CX + r2 * Ri * np.cos(a), CY + r2 * Ri * np.sin(a), m + H * (1 - r2 ** 2.6)], 1)
# the seam and the headband's bulge: a few soft smoothing steps (not on the tails, face, ears)
deg = np.asarray(A.sum(1)).ravel()
wt = np.clip((N[:, 2] - 2.93) / .08, 0, 1) * (N[:, 1] < .37) * (np.abs(N[:, 0] - CX) < .5) * .6
for _ in range(10):
    N += wt[:, None] * ((A @ N) / deg[:, None] - N)
# the tails: vertices behind the neck, narrow; found by growing from the lowest tail points inside a box
thr = np.interp(V[:, 2], [1.75, 1.85, 2.07, 2.23, 2.31, 2.39, 2.47, 2.55, 2.79, 2.87, 2.95, 3.05], [.47, .455, .46, .44, .425, .40, .37, .34, .335, .325, .29, .27])
tail = (V[:, 1] > thr) & (V[:, 2] < 3.1) & (V[:, 2] > 1.7) & (np.abs(V[:, 0] - CX) < .27)
print("tail verts", tail.sum(), V[tail].min(0).round(2), V[tail].max(0).round(2))
np.save(dst + ".tail.npy", tail); np.save(dst + ".top.npy", top)
z = V[tail, 2]; zt, zb = V[tail, 2].max(), V[tail, 2].min()
t = (zt - z) / (zt - zb)                                                  # 0 root, 1 tip
w = np.interp(t, [0, .08, .17, .27, .45, .7, .9, 1], [.75, .62, .42, .5, .72, .62, .38, .16])     # width: root, tie, bulge, point
dx = (V[tail, 0] - CX) * w; N[tail, 0] = CX + np.sign(dx) * (np.abs(dx) - .016 * np.clip(t * 8, 0, 1))      # the halves meet in the middle
it = iter(N)
open(dst, "w").write("\n".join("v %.6f %.6f %.6f" % tuple(next(it)) if l.startswith("v ") else l for l in L) + "\n")
