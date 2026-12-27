"""arm_reset.py <obj in> <obj out>: blue Valkyrie's left upper arm (a separate piece 0.06 too far out, steps at the shoulder and the
elbow) is put back on the mirror image of her right arm: place along the arm and angle round it stay, the radius comes from the good arm."""
import sys, numpy as np
from scipy.spatial import cKDTree
T = open(sys.argv[1]).read().splitlines(); V = np.array([[float(q) for q in l.split()[1:4]] for l in T if l.startswith('v ')])
F = np.array([[int(q.split('/')[0]) - 1 for q in l.split()[1:4]] for l in T if l.startswith('f ')])
CX, T0, TC, T1 = .056, -2.36, -2.21, -1.74; d = np.array([.66, 0, -.75]); d /= np.linalg.norm(d); e1 = np.array([0, 1., 0]); e2 = np.cross(d, e1)
M = np.c_[2 * CX - V[:, 0], V[:, 1:]]; tr = lambda q: q @ d
def ring(Q, w=.05):                                             # centre line: centre of the arm's outline at each place along it
    out = []
    g = np.arange(-2.5, -1.5, .02) ; c = np.array([.72, .08, 3.55])
    for t in g:
        p = c + d * (t - c @ d)
        for _ in range(12):
            m = (abs(tr(Q) - t) < w); r = Q[m] - p; r -= np.outer(r @ d, d); k = np.linalg.norm(r, axis=1) < .25
            if k.sum() < 12: break
            a = np.arctan2(r[k] @ e2, r[k] @ e1); b = np.floor((a + np.pi) / (np.pi / 6)).astype(int); q = np.array([r[k][b == i].mean(0) for i in range(12) if (b == i).any()])
            lo, hi = q.min(0), q.max(0); p = p + .7 * (lo + hi) / 2
        out.append(p - d * (p @ d - t))
    return g, np.array(out)
g, cM = ring(M); g, cL = ring(V)
def smooth(c): return np.stack([np.poly1d(np.polyfit(g, c[:, i], 3))(g) for i in range(3)], 1)
cM = smooth(cM); print('offset of the piece', [(round(float(t), 2), (cL[i] - cM[i]).round(3).tolist()) for i, t in enumerate(g) if i % 6 == 0])
C = lambda c, t: np.stack([np.interp(t, g, c[:, i]) for i in range(3)], 1)
def cyl(Q, c): t = tr(Q); r = Q - C(c, t); r = r - np.outer(r @ d, d); return t, np.arctan2(r @ e2, r @ e1), np.linalg.norm(r, axis=1)
u = np.random.default_rng(1).random((40, 2)); u[u.sum(1) > 1] = 1 - u[u.sum(1) > 1]; G = F[(abs(M[F].mean(1) - C(cM, np.clip(tr(M[F].mean(1)), -2.5, -1.5))).max(1) < .3)]
P = (M[G][:, None, 0] + u[None, :, :1] * (M[G][:, None, 1] - M[G][:, None, 0]) + u[None, :, 1:] * (M[G][:, None, 2] - M[G][:, None, 0])).reshape(-1, 3)
t, a, r = cyl(P, cM); k = (r < .235) & (t > -2.45) & (t < -1.6); t, a, r = t[k], a[k], r[k]; K = cKDTree(np.c_[t / .17, np.cos(a), np.sin(a)])
def R(t, a): dd, i = K.query(np.c_[t / .17, np.cos(a), np.sin(a)], k=12); return np.quantile(r[i], .35, axis=1)    # .35: the arm, not the feathers above it
tv = tr(V); piece = (tv > TC) & (tv < T1) & (V[:, 0] > .5); stub = (tv > T0) & (tv <= TC) & (V[:, 0] > .4)
cLs = cM + (cL - cM) * ((g > TC) & (g < T1))[:, None]; cLs = np.stack([np.convolve(np.pad(cLs[:, i], 2, 'edge'), np.ones(5) / 5, 'valid') for i in range(3)], 1)
N = V.copy()
for m, c in ((piece, cLs), (stub, cM)):
    i = np.where(m)[0]; t, a, rr = cyl(V[i], c); ra = R(t, a); ok = rr < ra * 1.22 + .02 if c is cM else rr < .30
    i, t, a, rr, ra = i[ok], t[ok], a[ok], rr[ok], ra[ok]; w = np.clip((T1 - t) / .06, 0, 1) * np.clip((t - T0) / .06, 0, 1); q = C(cM, t) + ra[:, None] * (np.cos(a)[:, None] * e1 + np.sin(a)[:, None] * e2)
    N[i] = V[i] * (1 - w[:, None]) + q * w[:, None]
# the shoulder's open rim (three vertices) is drawn onto the arm's rim: closes the gap in the armpit
for v, to in ((7736, [8718]), (7704, [7763, 7777]), (7770, [8718, 8145])): N[v] = N[to].mean(0)
print('moved', int((abs(N - V).max(1) > 1e-6).sum()), 'largest', np.linalg.norm(N - V, axis=1).max().round(3)); it = iter(N)
open(sys.argv[2], 'w').write('\n'.join('v %.6f %.6f %.6f' % tuple(next(it)) if l.startswith('v ') else l for l in T) + '\n')
