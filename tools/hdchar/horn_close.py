"""Repair a collapsed horn by moving vertices only (same count, faces, UVs): horn cap and mirrored good horn cap are both unfolded to a
disc (Tutte embedding, no folds possible), every vertex takes the place of the good horn at the same disc point.
    python horn_close.py <in.obj> <out.obj> [phi start 25]        Knight_RED_P: good horn at x < 0, torn one at x > 0"""
import sys
from collections import Counter, defaultdict
import numpy as np
import scipy.sparse as sp
import scipy.sparse.linalg as sl
PV = np.array([0.42, 5.62]); A0 = float(sys.argv[3]) if len(sys.argv) > 3 else 25.
L = open(sys.argv[1]).read().splitlines()
iv = [i for i, l in enumerate(L) if l.startswith('v ')]
V = np.array([[float(x) for x in L[i].split()[1:4]] for i in iv])
key = {}; W = np.array([key.setdefault(tuple(np.round(p, 5)), len(key)) for p in V]); P = np.zeros((len(key), 3)); P[W] = V
T = []
for l in L:
    if l.startswith('f '):
        g = [W[int(t.split('/')[0]) - 1] for t in l.split()[1:]]
        T += [(g[0], g[k], g[k + 1]) for k in range(1, len(g) - 1)]
T = np.array([t for t in T if len(set(t)) == 3])
def par(p, s):
    x = p[:, 0] * s - PV[0]; z = p[:, 2] - PV[1]
    return np.degrees(np.arctan2(x, -z)), np.hypot(x, z)
def cap(s):
    phi, r = par(P, s); ok = (P[:, 0] * s > 0.42) & (P[:, 2] > 4.65) & (r > .2) & (r < .85) & (phi > A0)
    t = T[ok[T].all(1)]; tip = np.where(ok)[0][np.argmax(phi[ok])]
    seen = {tip}; grow = True                       # the component with the tip
    while grow:
        k = np.isin(t, list(seen)).any(1); n = set(t[k].ravel()); grow = len(n) > len(seen); seen |= n
    t = t[np.isin(t, list(seen)).all(1)]; e = Counter()
    for a, b, c in t:
        for u, w in ((a, b), (b, c), (c, a)): e[(min(u, w), max(u, w))] += 1
    nxt = defaultdict(list)
    for (a, b), n in e.items():
        if n == 1: nxt[a].append(b); nxt[b].append(a)
    print('side', s, 'verts', len(seen), 'faces', len(t), 'euler', len(seen) - len(e) + len(t), 'boundary', len(nxt), 'max edge use', max(e.values()), 'bad', sum(len(q) != 2 for q in nxt.values()))
    st = min(nxt); loop = [st]; pr = None; cu = st
    while True:
        c = [q for q in nxt[cu] if q != pr]
        if not c or c[0] == st: break
        pr, cu = cu, c[0]; loop.append(cu)
        if len(loop) > 500: break
    ids = np.array(sorted(seen)); ix = {v: i for i, v in enumerate(ids)}; lp = np.array([ix[v] for v in loop]); Q = P[ids] * [s, 1, 1]
    # boundary angle = angle round the section
    c = Q[lp].mean(0); ph = np.radians(par(c[None], 1)[0][0]); er = np.array([np.sin(ph), 0, -np.cos(ph)]); an = np.unwrap(np.arctan2((Q[lp] - c)[:, 1], (Q[lp] - c) @ er))
    if an[-1] < an[0]: lp, an = lp[::-1], an[::-1]
    an = np.maximum.accumulate(an + np.arange(len(an)) * 1e-4); an = an[0] + (an - an[0]) * min(1, 6.1 / max(an[-1] - an[0], 1e-6))
    n = len(ids); A = sp.lil_matrix((n, n)); inner = np.ones(n, bool); inner[lp] = False
    for (a, b) in e:
        i, j = ix[a], ix[b]; w = 1 / max(np.linalg.norm(Q[i] - Q[j]), .01); A[i, j] += w; A[j, i] += w
    U = np.zeros((n, 2)); U[lp] = np.c_[np.cos(an), np.sin(an)]
    D = sp.diags(np.asarray(A.sum(1)).ravel()) - A.tocsr(); I = np.where(inner)[0]; B = np.where(~inner)[0]
    U[I] = sl.spsolve(D[I][:, I].tocsc(), -(D[I][:, B] @ U[B])); 
    d0 = lambda v: (lambda o: (o.__setitem__(B, v), o.__setitem__(I, sl.spsolve(D[I][:, I].tocsc(), -(D[I][:, B] @ v))), o)[-1])(np.zeros((n, 3)))
    return ids, Q, np.array([[ix[v] for v in q] for q in t]), U, lp, d0
ids, Q, t1, U1, lp1, ext = cap(1); g, G, t2, U2, lp2, _ = cap(-1)
phi = par(Q, 1)[0]; tip = np.argmax(phi); X = U1 - U1[tip]; th = np.arctan2(X[:, 1], X[:, 0])          # angle round the horn, seen from the tip
b = np.random.default_rng(1).dirichlet([1, 1, 1], (len(t2), 150)); D = np.einsum('tkc,tcx->tkx', b, G[t2]).reshape(-1, 3); dp, dr = par(D, 1)
top, dtop = phi.max(), dp.max(); new = Q.copy(); nb = [np.unique(t1[(t1 == i).any(1)]) for i in range(len(Q))]
q = phi * np.where(phi > 60, dtop / top, 1); q = np.where(phi > top - 1, dtop, np.minimum(q, dtop - 1))
w = np.clip((phi - 48) / 10, 0, 1); g = np.where(th < 0, -1, 1) * np.radians(38 + np.degrees(abs(th)) * 104 / 180)     # the collapsed part is a sheet
th = th * (1 - w) + g * w                                                                  # (angles only 0 and 180): opened to a four-sided ring
for i in range(len(Q)):
    s = abs(dp - q[i]) < 4; e, y = dr[s], D[s, 1]; rc, yc = (e.min() + e.max()) / 2, (y.min() + y.max()) / 2
    k = np.argmin(abs(np.angle(np.exp(1j * (np.arctan2(y - yc, e - rc) - th[i]))))); f = .35 if i == tip else 1; R0 = rc + (e[k] - rc) * f; Y0 = yc + (y[k] - yc) * f; a = np.radians(q[i])
    new[i] = [PV[0] + R0 * np.sin(a), Y0, PV[1] - R0 * np.cos(a)]
    if '-v' in sys.argv: print('%.0f %.0f th %.0f' % (phi[i], q[i], np.degrees(th[i])), np.round(np.hypot(*X[i]), 4))
fade = np.clip(1 - (phi - A0) / 25, 0, 1)[:, None]
new += ext((Q - new)[np.sort(lp1)]) * fade     # joins the base ring without a step
P2 = P.copy(); P2[ids] = new; V2 = P2[W]; ch = np.linalg.norm(V2 - V, axis=1); print('moved', (ch > 1e-6).sum(), 'max %.3f' % ch.max())
for i, p in zip(iv, V2): L[i] = 'v %.6f %.6f %.6f' % tuple(p)
open(sys.argv[2], 'w').write('\n'.join(L) + '\n')
