"""mesh_mend.py <obj in> <obj out> "<box expr in x,y,z>" <roughness> <rings>
Torn or spiked places of the surface inside the box are replaced by the smoothest surface that fits the skin around them (biharmonic).
A place counts as torn when a vertex is more than <roughness> away from its smoothed position; <rings> = how far the patch reaches round it.
Vertex count, faces and texture layout stay. Write the result into master.blend with bl_setverts.py."""
import sys, numpy as np, scipy.sparse as sp
from scipy.sparse.linalg import spsolve
from scipy.sparse.csgraph import connected_components
src, dst, box, rough, rings = sys.argv[1], sys.argv[2], sys.argv[3], float(sys.argv[4]), int(sys.argv[5])
T = open(src).read().splitlines(); V = np.array([[float(q) for q in l.split()[1:4]] for l in T if l.startswith('v ')])
F = [[int(q.split('/')[0]) - 1 for q in l.split()[1:]] for l in T if l.startswith('f ')]
K, inv = np.unique(V.round(5), axis=0, return_inverse=True); inv = inv.ravel(); n = len(K)
E = np.array(sorted({(min(inv[a], inv[b]), max(inv[a], inv[b])) for q in F for a, b in zip(q, q[1:] + q[:1]) if inv[a] != inv[b]}))
A = sp.coo_matrix((np.ones(len(E) * 2), (np.r_[E[:, 0], E[:, 1]], np.r_[E[:, 1], E[:, 0]])), (n, n)).tocsr(); deg = np.asarray(A.sum(1)).ravel()
W = sp.diags(1 / np.maximum(deg, 1)) @ A; x, y, z = K.T; B = eval(box); S = K.copy()
for _ in range(8): S = .5 * S + .5 * (W @ S)
d = np.linalg.norm(S - K, axis=1); bad = B & (d > rough); m = bad.copy()
for _ in range(rings): m |= np.asarray(A @ m.astype(float)).ravel() > 0
m &= B; nc, lab = connected_components(A[m][:, m]); idx = np.where(m)[0]
for c in range(nc):
    q = idx[lab == c]; print('patch', len(q), 'centre', K[q].mean(0).round(2), 'size', np.ptp(K[q], axis=0).round(2), 'worst', d[q].max().round(3))
L = sp.identity(n) - W; Q = (L.T @ L).tocsr(); N = K.copy(); fix = ~m
if m.any(): N[m] = spsolve(Q[m][:, m].tocsc(), -(Q[m][:, fix] @ K[fix]))
print('moved', int(m.sum()), 'largest', np.linalg.norm(N - K, axis=1).max().round(3)); R = V + (N - K)[inv]; it = iter(R)
open(dst, 'w').write('\n'.join('v %.6f %.6f %.6f' % tuple(next(it)) if l.startswith('v ') else l for l in T) + '\n')
