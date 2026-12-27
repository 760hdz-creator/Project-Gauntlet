"""mirror_mend.py <obj in> <obj out> <centre x or 0 = measured> "<box expr in x,y,z of the broken side>" [tolerance .006]
A body that is mirror-symmetric except for one broken place: vertices in the box without a partner on the mirrored other side are
relaxed between their good neighbours and laid onto the mirrored surface. Vertex count, faces and layout stay (bl_setverts.py next)."""
import sys, numpy as np, scipy.sparse as sp
from scipy.spatial import cKDTree
from scipy.sparse.linalg import spsolve
src, dst, cx, box = sys.argv[1], sys.argv[2], float(sys.argv[3]), sys.argv[4]; tol = float(sys.argv[5]) if len(sys.argv) > 5 else .006
T = open(src).read().splitlines(); V = np.array([[float(q) for q in l.split()[1:4]] for l in T if l.startswith('v ')])
F = np.array([[int(q.split('/')[0]) - 1 for q in l.split()[1:4]] for l in T if l.startswith('f ')])
if cx == 0:
    best = min((np.median(cKDTree(np.c_[2 * c - V[:, 0], V[:, 1:]]).query(V[::7])[0]), c) for c in np.arange(-.1, .15, .001)); cx = best[1]; print('centre x %.3f, median distance %.4f' % (cx, best[0]))
G = F[:, ::-1]; M = np.c_[2 * cx - V[:, 0], V[:, 1:]]; x, y, z = V.T; B = eval(box)
def at(q, e): return eval(e, {'x': q[:, 0], 'y': q[:, 1], 'z': q[:, 2], 'np': np, 'abs': abs})
if len(sys.argv) > 6:                                           # box of the whole limb: the mirrored limb is laid exactly onto it first (rigid, best 65 % of the points)
    X = M.copy(); q = V[at(V, sys.argv[6])]
    for _ in range(60):
        k = cKDTree(X); dd, i = k.query(q); g = dd <= np.quantile(dd, .65); a, b = X[i[g]], q[g]; ca, cb = a.mean(0), b.mean(0)
        U_, _, Vt = np.linalg.svd((a - ca).T @ (b - cb)); D = np.diag([1, 1, np.sign(np.linalg.det(Vt.T @ U_.T))]); X = (X - ca) @ (Vt.T @ D @ U_.T).T + cb
    print('limb laid on: median distance %.4f' % np.median(cKDTree(X).query(q)[0])); M = X
u = np.random.default_rng(1).random((60, 2)); u[u.sum(1) > 1] = 1 - u[u.sum(1) > 1]; near = B[F].any(1) | (lambda q: eval(box, {'x': q[:, 0], 'y': q[:, 1], 'z': q[:, 2], 'np': np}))(M[G].mean(1))
t = M[G[near]]; P = (t[:, None, 0] + u[None, :, :1] * (t[:, None, 1] - t[:, None, 0]) + u[None, :, 1:] * (t[:, None, 2] - t[:, None, 0])).reshape(-1, 3); K = cKDTree(P)
d = K.query(V)[0]; m = B & (d > tol); n = len(V)
E = np.vstack([F[:, [0, 1]], F[:, [1, 2]], F[:, [2, 0]]]); A = sp.coo_matrix((np.ones(len(E) * 2), (np.r_[E[:, 0], E[:, 1]], np.r_[E[:, 1], E[:, 0]])), (n, n)).tocsr(); A.data[:] = 1
for _ in range(3): m |= (A @ m.astype(float) > 0) & B
W = sp.diags(1 / np.maximum(np.asarray(A.sum(1)).ravel(), 1)) @ A; I = np.where(m)[0]; print('unpaired', len(I), 'worst', d[m].max().round(3), V[m].min(0).round(2), V[m].max(0).round(2))
N = V.copy(); L = (sp.identity(n) - W).tocsr(); N[I] = spsolve(L[I][:, I].tocsc(), -(L[I][:, np.where(~m)[0]] @ V[~m]))
for k in range(60): N[I] = P[K.query(N[I])[1]]; N[I] = .4 * N[I] + .6 * (W @ N)[I]
for k in range(3): N[I] = .5 * N[I] + .5 * P[K.query(N[I])[1]]
print('largest move', np.linalg.norm(N - V, axis=1).max().round(3), 'left from the mirror', K.query(N[I])[0].max().round(4)); it = iter(N)
open(dst, 'w').write('\n'.join('v %.6f %.6f %.6f' % tuple(next(it)) if l.startswith('v ') else l for l in T) + '\n')
