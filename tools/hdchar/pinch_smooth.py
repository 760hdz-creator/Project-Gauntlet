# pinch_smooth.py <obj before stalk_cut> <obj after stalk_cut> <obj out> [rings] [zmax]
# The places where stalk_cut pinched a stalk off stay as lumps (the stalk's foot on the chest, the jaw). The
# surface around every pinch point is relaxed into a membrane; each pinched cluster stays ONE point (so its
# triangles stay zero-area) and moves with the membrane. Vertex count, faces and UVs stay.
import sys, numpy as np, scipy.sparse as sp, scipy.sparse.linalg as spl
a, b, dst = sys.argv[1:4]; rings = int(sys.argv[4]) if len(sys.argv) > 4 else 3
zmax = float(sys.argv[5]) if len(sys.argv) > 5 else 1e9      # pinch points above this height stay as they are (Valkyrie: the jaw)
lines = open(b).read().splitlines()
rd = lambda p: np.array([[float(x) for x in l.split()[1:4]] for l in open(p) if l.startswith('v ')])
va, v = rd(a), rd(b)
f = np.array([[int(q.split('/')[0]) - 1 for q in l.split()[1:]] for l in lines if l.startswith('f ')])
n = len(v)
pin = np.abs(va - v).max(1) > 1e-7
rep = np.arange(n)
key = {}
for i in np.where(pin)[0]:
    rep[i] = key.setdefault(tuple(np.round(v[i], 5)), i)
e = np.concatenate([f[:, [0, 1]], f[:, [1, 2]], f[:, [2, 0]]])
free = pin.copy()
for _ in range(rings):
    k = free[e[:, 0]] | free[e[:, 1]]; free[e[k].ravel()] = True
E = rep[e]; E = E[E[:, 0] != E[:, 1]]
E = E[~(pin[E[:, 0]] & pin[E[:, 1]])]                 # no link between two pinch points (the two ends of a stalk)
E = np.unique(np.concatenate([E, E[:, ::-1]]), axis=0)
A = sp.coo_matrix((np.ones(len(E)), (E[:, 0], E[:, 1])), shape=(n, n)).tocsr()
L = sp.diags(np.asarray(A.sum(1)).ravel()) - A
isrep = rep == np.arange(n)
I = np.where(free & isrep)[0]; B = np.where(~free & isrep)[0]
v2 = v.copy()
v2[I] = spl.splu(L[I][:, I].tocsc()).solve(-(L[I][:, B] @ v[B]))
v2 = v2[rep]
v2[v[:, 2] > zmax] = v[v[:, 2] > zmax]
print('pinch points', len(key), 'relaxed vertices', len(I), 'moved up to %.3f' % np.linalg.norm(v2 - v, axis=1).max())
it = iter(v2)
with open(dst, 'w') as o:
    for l in lines:
        o.write(('v %.6f %.6f %.6f' % tuple(next(it)) if l.startswith('v ') else l) + '\n')
