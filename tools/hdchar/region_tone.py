"""region_tone.py <lod0_apose.obj> <in.png> <out.png> hair "<expr in x,y,z>"
      texels of the region (hair, cape ...) whose colour is not the region's own (skin, cloth, white scraps) take the region's own
      colour and lightness; their fine detail stays.
   region_tone.py <obj> <in.png> <out.png> step "<expr>" <z of the step> <reach>
      a lightness/colour step at one height (two paintings met there) is spread softly over <reach> above and below."""
import sys, cv2, numpy as np
V, T, F = [], [], []
for l in open(sys.argv[1]):
    if l.startswith('v '): V.append([float(q) for q in l.split()[1:4]])
    elif l.startswith('vt '): T.append([float(q) for q in l.split()[1:3]])
    elif l.startswith('f '): F.append([[int(q) for q in p.split('/')[:2]] for p in l.split()[1:4]])
V, T, F = np.array(V), np.array(T), np.array(F) - 1; im = cv2.imread(sys.argv[2]); H, W = im.shape[:2]
P = V[F[:, :, 0]]; UV = T[F[:, :, 1]] * [W, -H] + [0, H]; x, y, z = P.mean(1).T
Nn = np.cross(P[:, 1] - P[:, 0], P[:, 2] - P[:, 0]); Nn /= np.linalg.norm(Nn, axis=1, keepdims=True) + 1e-12
def hand(side, h, down=9):                                      # ball of radius <h> around the end of the arm on that side (+1 / -1); down: only faces with normal z below it
    q = V[V[:, 0] * side > (V[:, 0] * side).max() - .06].mean(0); return (np.linalg.norm(np.stack([x, y, z], 1) - q, axis=1) < h) & (Nn[:, 2] < down)
s = eval(sys.argv[5])
if sys.argv[4] == 'copy': x = 2 * float(sys.argv[6]) - x; s0 = s; s1 = eval(sys.argv[7]); x = 2 * float(sys.argv[6]) - x; s = s0 | s1     # argv 6: mirror plane, 7: source region (same terms, a little larger), 8: weight in x,y,z of the texels
lab = cv2.cvtColor(im.astype(np.float32) / 255, cv2.COLOR_BGR2LAB)
pos = np.full((H, W, 3), np.nan, np.float32)
for t, p in zip(UV[s], P[s]):                                   # model position of every texel of the region
    a, b = np.floor(t.min(0)).astype(int), np.ceil(t.max(0)).astype(int) + 1; a = np.maximum(a, 0); b = np.minimum(b, [W, H])
    if (b <= a).any(): continue
    gx, gy = np.meshgrid(np.arange(a[0], b[0]) + .5, np.arange(a[1], b[1]) + .5); d = np.linalg.det(np.array([t[1] - t[0], t[2] - t[0]]))
    if abs(d) < 1e-9: continue
    u = ((gx - t[0, 0]) * (t[2, 1] - t[0, 1]) - (gy - t[0, 1]) * (t[2, 0] - t[0, 0])) / d; v = ((t[1, 0] - t[0, 0]) * (gy - t[0, 1]) - (t[1, 1] - t[0, 1]) * (gx - t[0, 0])) / d
    m = (u > -.3) & (v > -.3) & (u + v < 1.3); q = p[0] + u[..., None] * (p[1] - p[0]) + v[..., None] * (p[2] - p[0])
    pos[a[1]:b[1], a[0]:b[0]][m] = q[m]
mk = ~np.isnan(pos[..., 0]); L, A, B = lab[..., 0], lab[..., 1], lab[..., 2]; ch = np.hypot(A, B); w = np.zeros((H, W), np.float32)
if sys.argv[4] == 'hair':
    ref = np.median(lab[mk & (L < np.percentile(L[mk], 55))], axis=0); sd = lab[mk & (L < np.percentile(L[mk], 55))].std(0)[0]
    exp = np.hypot(ref[1], ref[2]) + .55 * np.maximum(L - ref[0], 0)          # the hair's highlights are a little more coloured
    hue = np.degrees(np.arctan2(B, A)); bad = (hue > 88) | (hue < 0) | (L > 34) | ((ch < 4) & (L > 25))
    if np.hypot(ref[1], ref[2]) < 5: bad |= ch > 9                              # black hair: any colour is a scrap
    w = cv2.GaussianBlur((cv2.dilate((bad & mk).astype(np.uint8), np.ones((9, 9)))).astype(np.float32), (0, 0), 3) * mk
    det = L - cv2.GaussianBlur(L, (0, 0), 12); nl = np.clip(ref[0] + 4 + .7 * det, 3, 32)
    good = mk & ~bad; X = np.arange(2, 34, 2.); R = np.array([[np.median(q[good & (abs(L - k) < 1.5)]) if (good & (abs(L - k) < 1.5)).sum() > 50 else np.nan for q in (A, B)] for k in X])
    ok = ~np.isnan(R[:, 0]); n = np.stack([nl] + [np.interp(nl, X[ok], R[ok, i]) for i in (0, 1)], -1)   # the region's own colour at that lightness
    lab = lab * (1 - w[..., None]) + n * w[..., None]; print('region', ref.round(1), 'recoloured', int((w > .5).sum()))
elif sys.argv[4] == 'cloth':                                    # cloth of one colour: texels of another hue (skin, hair) take the cloth's colour
    hue = np.degrees(np.arctan2(B, A)); h0 = np.median(hue[mk & (ch > 25)]); own = mk & (abs(hue - h0) < 10) & (ch > 20); X = np.arange(6, 92, 4.)
    R = np.array([[np.median(q[own & (abs(L - k) < 3)]) if (own & (abs(L - k) < 3)).sum() > 50 else np.nan for q in (A, B)] for k in X]); ok = ~np.isnan(R[:, 0])
    bad = mk & (abs(hue - h0) > 14) & (L > 5); w = cv2.GaussianBlur(cv2.dilate(bad.astype(np.uint8), np.ones((9, 9))).astype(np.float32), (0, 0), 3) * mk
    lo, hi = np.median(L[own]), np.median(L[bad]) if bad.any() else 0; nl = np.clip(lo + .9 * (L - hi), 8, 88); n = np.stack([nl] + [np.interp(nl, X[ok], R[ok, i]) for i in (0, 1)], -1)
    lab = lab * (1 - w[..., None]) + n * w[..., None]; print('cloth hue %.0f' % h0, 'recoloured', int((w > .5).sum()))
elif sys.argv[4] == 'grey':                                     # white or grey feathers: coloured texels lose their colour, dark ones are lifted
    good = mk & (ch < 8); ref = np.median(lab[good], axis=0); bad = mk & (ch > 14); w = cv2.GaussianBlur(cv2.dilate(bad.astype(np.uint8), np.ones((9, 9))).astype(np.float32), (0, 0), 3) * mk
    nl = np.clip(ref[0] + 1.1 * (L - cv2.GaussianBlur(L, (0, 0), 14)), 15, 92); n = np.stack([nl, L * 0 + ref[1], L * 0 + ref[2]], -1); lab = lab * (1 - w[..., None]) + n * w[..., None]; print('grey', ref.round(1), int((w > .5).sum()))
elif sys.argv[4] == 'spot':                                     # dark or coloured dots on light cloth in a small box
    ref = np.median(lab[mk], axis=0); bad = mk & ((L < ref[0] - 14) | (abs(A - ref[1]) + abs(B - ref[2]) > 16)); w = cv2.GaussianBlur(cv2.dilate(bad.astype(np.uint8), np.ones((9, 9))).astype(np.float32), (0, 0), 3) * mk
    lab = lab * (1 - w[..., None]) + ref * w[..., None]; print('spot', ref.round(1), int((w > .5).sum()))
elif sys.argv[4] == 'white':                                    # white scraps on coloured cloth or leather take its colour
    bad = mk & (ch < 14) & (L > 25); ref = np.median(lab[mk & (ch > 16)], axis=0); w = cv2.GaussianBlur(cv2.dilate(bad.astype(np.uint8), np.ones((9, 9))).astype(np.float32), (0, 0), 3) * mk
    n = np.stack([np.clip(ref[0] + .5 * (L - cv2.GaussianBlur(L, (0, 0), 12)), 3, 70), L * 0 + ref[1], L * 0 + ref[2]], -1); lab = lab * (1 - w[..., None]) + n * w[..., None]; print('white', ref.round(1), int((w > .5).sum()))
elif sys.argv[4] == 'skin':                                     # yellow, white or green scraps on bare skin take the skin's own colour
    hue = np.degrees(np.arctan2(B, A)); good = mk & (hue > 38) & (hue < 64) & (ch > 17) & (L > 25); r0 = np.median(lab[good], axis=0); hr = np.degrees(np.arctan2(r0[2], r0[1]))
    red = (hue < hr - 7) & (ch > 1.3 * np.hypot(r0[1], r0[2]) * (np.maximum(L, 1) / r0[0]) ** .6) & (L > 12); good &= ~red; bad = mk & red | mk & ((hue > (float(sys.argv[6]) if len(sys.argv) > 6 else 74)) | (hue < 8)) & (ch > 5) & (L > 6) | mk & (ch < 11) & (L > 9)
    if len(sys.argv) > 7: bad |= mk & (L < float(sys.argv[7]))                  # argv 6: highest hue of skin, argv 7: lowest lightness
    w = cv2.GaussianBlur(cv2.dilate(bad.astype(np.uint8), np.ones((9, 9))).astype(np.float32), (0, 0), 3) * mk
    ref = np.median(lab[good], axis=0); det = L - cv2.GaussianBlur(L, (0, 0), 12); nl = np.clip(ref[0] + det, 4, 80); k = nl / max(ref[0], 1)
    n = np.stack([nl, ref[1] * k ** .6, ref[2] * k ** .6], -1); lab = lab * (1 - w[..., None]) + n * w[..., None]; print('skin', ref.round(1), 'recoloured', int((w > .5).sum()))
elif sys.argv[4] == 'tint':                                     # the whole region in one colour, argv 6: L,a,b; fine shading stays
    ref = [float(q) for q in sys.argv[6].split(',')]; nl = np.clip(ref[0] + .5 * (L - cv2.GaussianBlur(L, (0, 0), 14)), 4, 80); k = nl / ref[0]; w = mk.astype(np.float32); lab[mk] = np.stack([nl, ref[1] * k ** .6, ref[2] * k ** .6], -1)[mk]; print('tint', int(mk.sum()))
elif sys.argv[4] == 'soft':                                     # specks on skin: median over the neighbourhood on the model. argv 6: radius, 7: weight in x,y,z
    from scipy.spatial import cKDTree
    D = pos[mk]; c = lab[mk]; r = float(sys.argv[6]); q = D[::23]; K = cKDTree(q); x, y, z = D.T; ww = np.clip(eval(sys.argv[7]), 0, 1)
    if len(sys.argv) > 8: l, a, b = c.T; bd = np.zeros((H, W), np.uint8); bd[mk] = eval(sys.argv[8]); ww = ww * cv2.GaussianBlur(cv2.dilate(bd, np.ones((7, 7))).astype(np.float32), (0, 0), 2)[mk]; ww[ww < .02] = 0     # argv 8: only texels whose l,a,b answer this
    g = np.where(ww > 0)[0]; n = np.zeros((len(q), 3)); h = c[::23]
    for i, j in enumerate(K.query_ball_point(q, r)): n[i] = np.percentile(h[j], 60, axis=0)
    dd, i = K.query(D[g], k=8); W_ = 1 / (dd + r * .1); n = (n[i] * W_[..., None]).sum(1) / W_.sum(1)[:, None]; c[g] = c[g] * (1 - ww[g, None]) + n * ww[g, None]; lab[mk] = c; w[mk] = ww; print('soft', len(g))
elif sys.argv[4] == 'copy':                                     # the paint of the other side, mirrored
    from scipy.spatial import cKDTree
    cx = float(sys.argv[6]); q = pos.copy(); side = np.sign(P[s0].mean((0, 1))[0] - cx); src = mk & ((pos[..., 0] - cx) * side < 0); dst = mk & ~src; x, y, z = [pos[dst][:, i] for i in range(3)]; ww = np.clip(eval(sys.argv[8]), 0, 1)
    M = pos[src].copy(); M[:, 0] = 2 * cx - M[:, 0]; D = pos[dst]
    for _ in range(25):                                         # limb laid on limb first
        dd, i = cKDTree(M[::7]).query(D[::97]); g = dd < np.quantile(dd, .7); a, b = M[::7][i[g]], D[::97][g]; ca, cb = a.mean(0), b.mean(0); U_, _, Vt = np.linalg.svd((a - ca).T @ (b - cb)); R_ = Vt.T @ np.diag([1, 1, np.sign(np.linalg.det(Vt.T @ U_.T))]) @ U_.T; M = (M - ca) @ R_.T + cb
    dd, i = cKDTree(M).query(D, k=4); n = lab[src][i].mean(1); print('mirrored', len(D), 'distance %.4f' % np.median(dd)); lab[dst] = lab[dst] * (1 - ww[:, None]) + n * ww[:, None]; w[dst] = ww
else:
    z0, r = map(float, sys.argv[6:8]); X = pos[mk]; an = np.arctan2(X[:, 1], X[:, 0] - np.where(X[:, 0] > .08, .45, -.3)) + 10 * (X[:, 0] > .08)
    k = np.round(an / .04).astype(int); c = lab[mk]; dz = X[:, 2] - z0; keys = np.arange(k.min() - 9, k.max() + 10); g = []
    for i in range(3):                                          # step at each angle, smoothed a little along the angle
        S = [np.bincount(k[m] - keys[0], weights=c[m, i], minlength=len(keys)) for m in ((dz > .006) & (dz < .05), (dz < -.006) & (dz > -.05))]
        N = [np.bincount(k[m] - keys[0], minlength=len(keys)).astype(float) for m in ((dz > .006) & (dz < .05), (dz < -.006) & (dz > -.05))]
        G = np.exp(-.5 * (np.arange(-4, 5) / 1.5) ** 2); S, N = [[np.convolve(q, G, 'same') for q in t] for t in (S, N)]
        D = np.where((N[0] > 20) & (N[1] > 20), S[0] / np.maximum(N[0], 1) - S[1] / np.maximum(N[1], 1), 0); g.append(np.interp(an / .04, keys, D))
    g = np.array(g).T; f = np.clip(1 - abs(dz) / r, 0, 1) ** 1.5 * .5; lab[mk] = c + np.where(dz[:, None] > 0, -g, g) * f[:, None]; w[mk] = f > 0
    print('mean step', np.abs(g[abs(dz) < .05]).mean(0).round(1))
o = np.clip(cv2.cvtColor(lab.astype(np.float32), cv2.COLOR_LAB2BGR) * 255, 0, 255).astype(np.uint8); o[w == 0] = im[w == 0]; cv2.imwrite(sys.argv[3], o)
