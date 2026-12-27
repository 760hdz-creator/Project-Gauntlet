"""feather_tips.py <work/lod0_apose.obj> <in.png> <out.png>  (Falconess)
Skirt feathers and tail that carry skin/boot colour become feather grey. The thigh's surface is the innermost
surface around the leg's axis; what lies outside it (1.62 < z < 2.45) is a feather, and so is everything far behind the body (tail). Only the colour and
the lightness change, the painted detail stays."""
import sys, cv2, numpy as np
V, T, F = [], [], []
for l in open(sys.argv[1]):
    if l.startswith('v '): V.append([float(q) for q in l.split()[1:4]])
    elif l.startswith('vt '): T.append([float(q) for q in l.split()[1:3]])
    elif l.startswith('f '): F.append([[int(q) for q in p.split('/')[:2]] for p in l.split()[1:4]])
V, T, F = np.array(V), np.array(T), np.array(F) - 1
im = cv2.imread(sys.argv[2]); H, W = im.shape[:2]
P = V[F[:, :, 0]].mean(1); UV = T[F[:, :, 1]] * [W, -H] + [0, H]; U = UV.mean(1).astype(int)
lab = cv2.cvtColor(im.astype(np.float32) / 255, cv2.COLOR_BGR2LAB)
c = lab[np.clip(U[:, 1], 0, H - 1), np.clip(U[:, 0], 0, W - 1)]; skin = np.hypot(c[:, 1], c[:, 2]) > 18
out = np.zeros(len(P), bool)
for s in (-1, 1):
    E = []
    for z in np.arange(1.55, 2.26, .05):
        q = P[(abs(P[:, 2] - z) < .04) & skin & (P[:, 0] * s > .02) & (P[:, 0] * s < .8) & (P[:, 1] < .45)][:, :2].astype(np.float32)
        if len(q) < 25: continue
        k = q
        for _ in range(8):                                  # drop feather points outside, fit again
            (cx, cy), _, _ = e = cv2.fitEllipse(k); a = np.radians(e[2]); d = q - [cx, cy]
            r = np.hypot((d @ [np.cos(a), np.sin(a)]) / (e[1][0] / 2), (d @ [-np.sin(a), np.cos(a)]) / (e[1][1] / 2))
            n = q[r < 1.05]
            if len(n) < 15: break
            k = n
        x0, x1 = np.percentile(k[:, 0], [1, 99]); y0, y1 = np.percentile(k[:, 1], [1, 99])
        E.append((z, (x0 + x1) / 2, (y0 + y1) / 2, (x1 - x0) / 2, (y1 - y0) / 2))
    E = np.array(E); fit = [np.polyfit(E[:, 0], E[:, i], 2) for i in range(1, 5)]
    print('leg %+d' % s, ' | '.join('z%.2f c %.2f %.2f r %.2f %.2f' % ((z,) + tuple(np.polyval(f, z) for f in fit)) for z in (1.7, 1.95, 2.2)))
    # the leg's own surface: the innermost points per direction (10 degrees) and height (0.05), feathers lie outside it
    Z = np.arange(1.6, 2.51, .05); R = np.full((len(Z), 36), np.nan)
    side = np.nonzero((P[:, 0] * s >= -.05) & (abs(P[:, 0]) < .85) & (P[:, 2] > 1.5) & (P[:, 2] < 2.55))[0]
    zc = np.clip(P[side, 2], 1.6, 2.2); d = P[side, :2] - np.stack([np.polyval(fit[0], zc), np.polyval(fit[1], zc)], 1)
    rr = np.hypot(d[:, 0], d[:, 1]); an = ((np.degrees(np.arctan2(d[:, 1], d[:, 0])) + 360) // 10).astype(int) % 36
    for i, z in enumerate(Z):
        for k in range(36):
            q = rr[(abs(P[side, 2] - z) < .045) & (an == k) & (rr > .1)]
            if len(q): R[i, k] = np.percentile(q, 10)
    G = R.copy()
    for i in range(len(Z)):
        for k in range(36): G[i, k] = np.nanmedian(R[max(i - 1, 0):i + 2][:, [(k - 1) % 36, k, (k + 1) % 36]])
    i = np.clip(((P[side, 2] - 1.6) / .05).round().astype(int), 0, len(Z) - 1)
    ok = (P[side, 2] > 1.62) & (P[side, 2] < 2.45) & (rr > G[i, an] + .035) & ((d[:, 0] * s > 0) | (d[:, 1] > .1))
    out[side[ok]] = True
out |= (P[:, 1] > .62) & (P[:, 2] < 3) & (abs(P[:, 0]) < .8)
mk = np.zeros((H, W), np.uint8)
for t in UV[out]: cv2.fillConvexPoly(mk, np.round(t * 8).astype(np.int32), 255, cv2.LINE_8, 3)
mk = cv2.dilate(mk, np.ones((3, 3), np.uint8)) > 0
ch = np.hypot(lab[..., 1], lab[..., 2]); g = mk & (ch < 8)
ref = np.median(lab[g], axis=0); hi = np.median(lab[mk & (ch > 25)], axis=0)
w = np.clip((ch - 9) / 9, 0, 1) * mk
new = lab.copy(); new[..., 0] = np.clip(lab[..., 0] * ref[0] / max(hi[0], 1), 4, 60); new[..., 1:] = ref[1:]
lab = lab * (1 - w[..., None]) + new * w[..., None]
o = np.clip(cv2.cvtColor(lab.astype(np.float32), cv2.COLOR_LAB2BGR) * 255, 0, 255).astype(np.uint8); o[w == 0] = im[w == 0]
cv2.imwrite(sys.argv[3], o); print('feather faces', out.sum(), 'recoloured texels', int((w > .5).sum()), 'grey', ref.round(1))
