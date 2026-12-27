# feather_cut.py <obj in> <texture with clean white feathers> <obj out> [zmin] [thin] [grow]
# Prototype: thin plates (feathers) above zmin are relaxed into a membrane over their attachment line.
# Vertex count, faces and UVs stay as they are.
import sys, numpy as np, cv2, trimesh, scipy.sparse as sp, scipy.sparse.linalg as spl
src, tex, dst = sys.argv[1:4]
zmin = float(sys.argv[4]) if len(sys.argv) > 4 else 3.9
thin = float(sys.argv[5]) if len(sys.argv) > 5 else 0.035
grow = int(sys.argv[6]) if len(sys.argv) > 6 else 2
v, vt, f, ft, lines = [], [], [], [], open(src).read().splitlines()
for l in lines:
    if l.startswith('v '): v.append([float(x) for x in l.split()[1:4]])
    elif l.startswith('vt '): vt.append([float(x) for x in l.split()[1:3]])
    elif l.startswith('f '):
        p = [q.split('/') for q in l.split()[1:]]
        f.append([int(q[0]) - 1 for q in p]); ft.append([int(q[1]) - 1 for q in p])
v, vt, f, ft = np.array(v), np.array(vt), np.array(f), np.array(ft)
n = len(v)
img = cv2.imread(tex).astype(np.float32); T = img.shape[0]
uv = vt[ft]
px = img[np.clip(((1 - uv[..., 1]) * (T - 1)).round().astype(int), 0, T - 1), np.clip((uv[..., 0] * (T - 1)).round().astype(int), 0, T - 1)]
white = (px.min(-1) > 150) & ((px.max(-1) - px.min(-1)) < 45)
cnt = np.zeros(n); hit = np.zeros(n)
np.add.at(cnt, f.ravel(), 1); np.add.at(hit, f.ravel(), white.ravel())
isw = hit / np.maximum(cnt, 1) > 0.5
m = trimesh.Trimesh(v, f, process=False)
zone = np.where(v[:, 2] > zmin)[0]
nr = m.vertex_normals[zone]
o = v[zone] - nr * 1e-3
loc, ri, _ = m.ray.intersects_location(o, -nr, multiple_hits=False)
th = np.full(len(zone), 9.0); th[ri] = np.linalg.norm(loc - o[ri], axis=1)
fe = np.zeros(n, bool); fe[zone] = (th < thin) | isw[zone]
print('thin', int((th < thin).sum()), 'white', int(isw[zone].sum()), 'zone', len(zone))
for _ in range(grow):
    ff = fe[f].any(1); g = np.zeros(n, bool); g[f[ff].ravel()] = True; fe = g & (v[:, 2] > zmin)
# membrane: Laplace equation on the marked vertices, the rest fixed
e = np.concatenate([f[:, [0, 1]], f[:, [1, 2]], f[:, [2, 0]]]); e = np.concatenate([e, e[:, ::-1]])
A = sp.coo_matrix((np.ones(len(e)), (e[:, 0], e[:, 1])), shape=(n, n)).tocsr(); A.data[:] = 1
L = sp.diags(np.asarray(A.sum(1)).ravel()) - A
I = np.where(fe)[0]; B = np.where(~fe)[0]
v2 = v.copy()
import os
M = (L @ L).tocsr() if os.environ.get('BIH') else L        # BIH=1: bending-free fill (follows the surface around it)
lu = spl.splu(M[I][:, I].tocsc())
v2[I] = lu.solve(-(M[I][:, B] @ v[B]))
print('feather vertices', len(I), 'of', n, 'moved up to', round(float(np.linalg.norm(v2 - v, axis=1).max()), 3))
it = iter(v2)
with open(dst, 'w') as o_:
    for l in lines:
        if l.startswith('v '): o_.write('v %.6f %.6f %.6f\n' % tuple(next(it)))
        else: o_.write(l + '\n')
np.save(dst + '.moved.npy', fe)
