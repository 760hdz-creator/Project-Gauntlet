# stalk_cut.py <obj from feather_cut> <obj out> [thin]: the moved vertices that are still a thin stalk (a feather
# that bridged head and shoulder) are pinched off: each stalk vertex goes to the middle of its nearest attachment
# ring, so the stalk becomes zero-area triangles. Vertex count, faces and UVs stay.
import sys, numpy as np, trimesh, scipy.sparse as sp
from scipy.sparse.csgraph import connected_components
from scipy.cluster.hierarchy import fcluster, linkage
src, dst = sys.argv[1:3]; thin = float(sys.argv[3]) if len(sys.argv) > 3 else 0.045
lines = open(src).read().splitlines()
v = np.array([[float(x) for x in l.split()[1:4]] for l in lines if l.startswith('v ')])
f = np.array([[int(q.split('/')[0]) - 1 for q in l.split()[1:]] for l in lines if l.startswith('f ')])
n = len(v); moved = np.load(src + '.moved.npy')
m = trimesh.Trimesh(v, f, process=False)
I = np.where(moved)[0]; nr = m.vertex_normals[I]; o = v[I] - nr * 1e-3
loc, ri, _ = m.ray.intersects_location(o, -nr, multiple_hits=False)
th = np.full(len(I), 9.0); th[ri] = np.linalg.norm(loc - o[ri], axis=1)
st = np.zeros(n, bool); st[I] = th < thin
e = np.concatenate([f[:, [0, 1]], f[:, [1, 2]], f[:, [2, 0]]])
for _ in range(1):                                   # one ring wider, inside the moved set
    g = st.copy(); k = st[e[:, 0]] | st[e[:, 1]]; g[e[k].ravel()] = True; st = g & moved
ee = e[st[e[:, 0]] & st[e[:, 1]]]
nc, lab = connected_components(sp.coo_matrix((np.ones(len(ee)), (ee[:, 0], ee[:, 1])), shape=(n, n)), directed=False)
v2 = v.copy(); done = 0
for c in np.unique(lab[st]):
    S = np.where((lab == c) & st)[0]
    if len(S) < 4: continue
    k = st[e[:, 0]] ^ st[e[:, 1]]; k &= (lab[e[:, 0]] == c) | (lab[e[:, 1]] == c)
    ring = np.unique(e[k].ravel()); ring = ring[~st[ring]]
    if len(ring) < 2: continue
    cl = fcluster(linkage(v[ring], 'single'), 0.12, 'distance') if len(ring) > 2 else np.ones(len(ring), int)
    cen = np.array([v[ring[cl == j]].mean(0) for j in np.unique(cl)])
    if len(cen) < 2: continue                         # one attachment only: a patch of the head, not a stalk
    d = np.linalg.norm(v[S][:, None] - cen[None], axis=2)
    v2[S] = cen[d.argmin(1)]; done += len(S)
print('stalk vertices pinched', done, 'of thin', int(st.sum()))
it = iter(v2)
with open(dst, 'w') as o_:
    for l in lines:
        if l.startswith('v '): o_.write('v %.6f %.6f %.6f\n' % tuple(next(it)))
        else: o_.write(l + '\n')
