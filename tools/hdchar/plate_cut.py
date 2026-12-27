# plate_cut.py <obj in> <obj out> x0,y0,z0 x1,y1,z1 <radius> [t0,t1 = 0,1] [grow 1]
# A shield (or another plate) that the generated shape carries fused to a limb is taken away: every vertex further
# than <radius> from the axis P0 -> P1 (between the shares t0 and t1 of its length) is relaxed into a membrane over
# the line where the plate met the limb (Laplace equation, the rest of the model fixed). Vertex count, faces and
# UVs stay. Writes <obj out>.moved.npy (per vertex) for feather_base.py / face_maps_smooth.py.
# Valkyrie RED: a whole round shield on the left forearm under the separately built one ("2 shields").
import os
import sys
import numpy as np
import scipy.sparse as sp
import scipy.sparse.linalg as spl

src, dst = sys.argv[1:3]
lines = open(src).read().splitlines()
v = np.array([[float(x) for x in l.split()[1:4]] for l in lines if l.startswith("v ")])
f = np.array([[int(q.split("/")[0]) - 1 for q in l.split()[1:4]] for l in lines if l.startswith("f ")])
n = len(v)
if sys.argv[3] == "auto":
    # plate_cut.py <in> <out> auto [margin 0.03] [grow 2] [reach 0.85]: the left forearm is measured on the RIGHT
    # one (no shield there): its axis (main direction of the vertices further than <reach> from the middle plane)
    # and its radius along the axis; mirrored, everything of the left arm outside that radius + margin is plate.
    from scipy.spatial import cKDTree
    margin = float(sys.argv[4]) if len(sys.argv) > 4 else 0.03
    grow = int(sys.argv[5]) if len(sys.argv) > 5 else 2
    far = float(sys.argv[6]) if len(sys.argv) > 6 else 0.85
    tr = cKDTree(v); sub = v[::7]
    cs = np.arange(v[:, 0].mean() - 0.3, v[:, 0].mean() + 0.3, 0.005)
    cx = float(cs[int(np.argmin([np.median(tr.query(sub * [-1, 1, 1] + [2 * c, 0, 0])[0]) for c in cs]))])
    wf = os.environ.get("PLATE_WEIGHTS")                     # work/weights.npy: the right forearm + hand by weight
    if wf:                                                   # (columns 20, 21; a dress or hair cannot get in)
        W_ = np.load(wf); R = v[(W_[:, 20] + W_[:, 21]) > 0.5] * [-1, 1, 1] + [2 * cx, 0, 0]; far = 0.5
    else:
        R = v[v[:, 0] < cx - far] * [-1, 1, 1] + [2 * cx, 0, 0]     # the right arm, mirrored to the left
    m0 = R.mean(0); ax = np.linalg.svd(R - m0, full_matrices=False)[2][0]
    if ax[0] < 0:
        ax = -ax
    pr = (R - m0) @ ax
    p0 = m0 + ax * pr.min(); p1 = m0 + ax * pr.max(); ln = float(np.linalg.norm(p1 - p0))
    tR = (R - p0) @ ax / ln; rR = np.linalg.norm((R - p0) - np.outer(tR * ln, ax), axis=1)
    edges = np.linspace(0, 1, 13); prof = np.array([rR[(tR >= a) & (tR <= b)].max() if ((tR >= a) & (tR <= b)).any() else 0.0 for a, b in zip(edges[:-1], edges[1:])])
    prof[prof == 0] = np.median(prof[prof > 0])
    prof = np.maximum(prof, np.r_[prof[1:], prof[-1]]); prof = np.maximum(prof, np.r_[prof[0], prof[:-1]])
    t = (v - p0) @ ax / ln
    r = np.linalg.norm((v - p0) - np.outer(t * ln, ax), axis=1)
    t0, t1 = 0.0, 1.0
    lim = prof[np.clip((t * 12).astype(int), 0, 11)] + margin
    mk = (t > t0) & (t < t1) & (r > lim) & (r < 0.75 * ln) & (v[:, 0] > cx + far - 0.1)
    limb = (t > t0) & (t < t1) & (r <= lim) & (v[:, 0] > cx + far - 0.1)
    # above the elbow (a tall shield reaches the shoulder): what lies further than 0.06 from the mirrored right side
    up = (t > -0.5) & (t <= t0) & (v[:, 0] > cx + 0.45) & (r < 0.9)
    dm = cKDTree(v[v[:, 0] < cx] * [-1, 1, 1] + [2 * cx, 0, 0]).query(v)[0]
    mk |= up & (dm > 0.06)
    t0 = -0.5
    print("AXIS %.3f,%.3f,%.3f %.3f,%.3f,%.3f len %.3f cx %.3f radius %.2f..%.2f" % (*p0, *p1, ln, cx, prof.min(), prof.max()))
else:
    p0 = np.array([float(t) for t in sys.argv[3].split(",")]); p1 = np.array([float(t) for t in sys.argv[4].split(",")])
    rad = float(sys.argv[5])
    t0, t1 = [float(t) for t in sys.argv[6].split(",")] if len(sys.argv) > 6 else (0.0, 1.0)
    grow = int(sys.argv[7]) if len(sys.argv) > 7 else 1
    ax = p1 - p0; ln = np.linalg.norm(ax); ax /= ln
    t = (v - p0) @ ax / ln
    r = np.linalg.norm((v - p0) - np.outer(t * ln, ax), axis=1)
    mk = (t > t0) & (t < t1) & (r > rad)
    limb = (t > t0) & (t < t1) & (r <= rad)
# only what hangs together with the limb's own surface near the axis (not the hip or the hair that lies in reach)
e = np.concatenate([f[:, [0, 1]], f[:, [1, 2]], f[:, [2, 0]]]); e = np.concatenate([e, e[:, ::-1]])
A = sp.coo_matrix((np.ones(len(e)), (e[:, 0], e[:, 1])), shape=(n, n)).tocsr(); A.data[:] = 1
keep = limb.copy()
for _ in range(400):                                         # flood from the limb through marked vertices
    nx = ((A @ keep.astype(np.float64)) > 0) & mk & ~keep
    if not nx.any():
        break
    keep |= nx
mk &= keep
for _ in range(grow):
    mk = mk | (((A @ mk.astype(np.float64)) > 0) & (t > max(t0, 0.0)) & (t < t1))
L = sp.diags(np.asarray(A.sum(1)).ravel()) - A
M = (L @ L).tocsr() if os.environ.get("BIH") else L
I = np.where(mk)[0]; B = np.where(~mk)[0]
v2 = v.copy()
v2[I] = spl.splu(M[I][:, I].tocsc()).solve(-(M[I][:, B] @ v[B]))
# the cut leaves a ragged crust where the plate stood on the limb: a few rounds of smoothing on it and its rim
sm = mk.copy()
for _ in range(3):
    sm = sm | (((A @ sm.astype(np.float64)) > 0) & (t > max(t0, 0.0)) & (t < t1))
J = np.where(sm)[0]; deg = np.asarray(A.sum(1)).ravel()
for _ in range(12):
    v2[J] = 0.5 * v2[J] + 0.5 * (A[J] @ v2) / deg[J, None]
mk = sm
print("plate vertices %d of %d, moved up to %.3f" % (len(I), n, float(np.linalg.norm(v2 - v, axis=1).max())))
it = iter(v2)
with open(dst, "w") as o:
    for l in lines:
        o.write(("v %.6f %.6f %.6f" % tuple(next(it)) if l.startswith("v ") else l) + "\n")
np.save(dst + ".moved.npy", mk)
