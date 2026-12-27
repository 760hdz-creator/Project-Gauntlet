"""close_holes.py <obj in> <obj out> <faces.npz>: closes small holes of the surface (missing faces, loops of 3 to 8 sides, up to 0.6 units round).
The new faces go to the end of the obj; vertices and their order stay. faces.npz (pos, uv) is for bl_addfaces.py, which adds the same faces to master.blend.
A new face takes the texture places of the faces round it. When those lie in different layout patches it takes the paint of ONE neighbour, mirrored at the shared edge."""
import sys, numpy as np
from collections import Counter, defaultdict
src, dst, out = sys.argv[1:4]; L = open(src).read().splitlines()
V = np.array([[float(q) for q in l.split()[1:4]] for l in L if l.startswith('v ')]); T = np.array([[float(q) for q in l.split()[1:3]] for l in L if l.startswith('vt ')])
F = [[[int(q) - 1 if q else 0 for q in p.split('/')] for p in l.split()[1:]] for l in L if l.startswith('f ')]
K, inv = np.unique(V.round(4), axis=0, return_inverse=True); inv = inv.ravel(); C = Counter(); D = {}; at = defaultdict(list)
for i, f in enumerate(F):
    q = [inv[p[0]] for p in f]
    for k, (a, b) in enumerate(zip(q, q[1:] + q[:1])):
        at[a].append((i, k))
        if a != b: C[(min(a, b), max(a, b))] += 1; D[(a, b)] = (i, k)
nx = defaultdict(list)
for (a, b), n in C.items():
    if n == 1: (nx[b].append(a) if (a, b) in D else nx[a].append(b))
loops, seen = [], set()
for s in list(nx):
    if s in seen: continue
    p = [s]; q = s
    while len(nx.get(q, [])) == 1 and len(p) < 10:
        q = nx[q][0]
        if q in p: break
        p.append(q)
    if q == s and 3 <= len(p) <= 8 and sum(np.linalg.norm(K[a] - K[b]) for a, b in zip(p, p[1:] + p[:1])) < .6: loops.append(p); seen |= set(p)
pos, uvs, add, far = [], [], [], 0; nt = len(T); newT = []
for p in loops:
    for j in range(1, len(p) - 1):
        t = [p[0], p[j], p[j + 1]]; e = next((k for k in (1, 0, 2) if (t[(k + 1) % 3], t[k]) in D and C[(min(t[k], t[(k + 1) % 3]), max(t[k], t[(k + 1) % 3]))] == 1))
        a, b, c = t[e], t[(e + 1) % 3], t[(e + 2) % 3]; i, k = D[(b, a)]; f = F[i]; n = len(f)      # neighbour runs b -> a
        ub, ua, uo = T[f[k][1]], T[f[(k + 1) % n][1]], T[f[(k + 2) % n][1]]; o = f[(k + 2) % n][0]
        r = max(np.linalg.norm(ua - ub), np.linalg.norm(uo - ub), np.linalg.norm(uo - ua)) / max(np.linalg.norm(K[a] - K[b]), np.linalg.norm(V[o] - K[b]), np.linalg.norm(V[o] - K[a]))
        uc = min((T[F[g][h][1]] for g, h in at[c]), key=lambda q: np.linalg.norm(q - ua) + np.linalg.norm(q - ub))
        if max(np.linalg.norm(uc - ua), np.linalg.norm(uc - ub)) > 2.5 * r * max(np.linalg.norm(K[c] - K[a]), np.linalg.norm(K[c] - K[b])): uc = uo; far += 1
        vi = [f[(k + 1) % n][0], f[k][0], F[at[c][0][0]][at[c][0][1]][0]]; ns = [f[(k + 1) % n], f[k], F[at[c][0][0]][at[c][0][1]]]
        line = []
        for v, q, w in zip(vi, (ua, ub, uc), ns): newT.append(q); line.append('%d/%d%s' % (v + 1, nt + len(newT), '/%d' % (w[2] + 1) if len(w) > 2 else ''))
        add.append('f ' + ' '.join(line)); pos.append(V[vi]); uvs.append([ua, ub, uc])
last = max(i for i, l in enumerate(L) if l.startswith('vt ')); L[last + 1:last + 1] = ['vt %.6f %.6f' % tuple(q) for q in newT]
open(dst, 'w', newline='\n').write('\n'.join(L + add) + '\n'); np.savez(out, pos=np.array(pos).reshape(-1, 3, 3), uv=np.array(uvs).reshape(-1, 3, 2))
print('holes closed %d, faces %d (paint of one neighbour %d)' % (len(loops), len(add), far))
