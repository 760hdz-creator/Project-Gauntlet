"""cloth_merge.py <char folder> <texture in> <texture out> <view=dir> ... --size S --res 2048 --where "<expr in x,y,z,l,a,b>"
Lays several paintings of the same cloth (each <dir>/<view>_paint.png from body.sh stage) on the texture together: each
texel takes the views which see it, the one that looks at it straightest most. Texels no view reaches are filled from
the painted cloth round them ALONG THE SURFACE (faces joined by edges), so no scraps of older paint stay between layers.
--keep: how far (Lab) old paint may differ from that filling and still stay.
--green: green cloth, take only green paint.
--where: which faces (a, b, l = colour of the old texture there, to keep hands and boots out)."""
import os, sys, cv2, numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from hd_headviews import Head, camera, VIEWS
A = sys.argv[1:]; opt = lambda n, d: type(d)(A[A.index(n) + 1]) if n in A else d
d, tin, tout = A[:3]; size, res, where = opt('--size', 2.9), opt('--res', 2048), opt('--where', 'z>0')
KEEP = opt('--keep', 14.)
jobs = [q.split('=') for q in A[3:] if '=' in q and q.split('=')[0] in VIEWS]
img = cv2.imread(tin); T = img.shape[0]; lab0 = cv2.cvtColor(img.astype(np.float32) / 255, cv2.COLOR_BGR2LAB)
H = None; acc = np.zeros((T, T, 3), np.float32); wa = np.zeros((T, T), np.float32)
for name, dr in jobs:
    hip = os.path.join(d, dr); H = Head(os.path.join(hip, 'armless.obj'), 4.4, size, res, open(os.path.join(hip, 'centre.txt')).read().split()[-1])
    v, vt, fv, ft = H.v, H.vt, H.fv, H.ft; px = vt * (T - 1); px[:, 1] = (T - 1) - px[:, 1]; x, y, z = v[fv].mean(1).T
    c = px[ft].mean(1).astype(int).clip(0, T - 1); l, a, b = lab0[c[:, 1], c[:, 0]].T; sel = eval(where)
    paint = cv2.imread(os.path.join(hip, name + '_paint.png')).astype(np.float32); cam = camera(*VIEWS[name]); fid, ys, xs, ff, bc, depth = H.raster(cam)
    body = fid >= 0; inner = cv2.GaussianBlur(cv2.erode(body.astype(np.uint8), np.ones((9, 9), np.uint8)).astype(np.float32), (0, 0), 2)
    for i in np.where(sel)[0]:
        q = px[ft[i]]; lo = np.maximum(np.floor(q.min(0)).astype(int) - 1, 0); hi = np.minimum(np.ceil(q.max(0)).astype(int) + 2, T); M = np.array([q[1] - q[0], q[2] - q[0]]).T
        if abs(np.linalg.det(M)) < 1e-9: continue
        gx, gy = np.meshgrid(np.arange(lo[0], hi[0]), np.arange(lo[1], hi[1])); p = np.c_[gx.ravel(), gy.ravel()].astype(np.float64)
        k = np.linalg.solve(M, (p - q[0]).T).T; k = np.c_[1 - k.sum(1), k]; ok = (k > -.02).all(1)
        if not ok.any(): continue
        face = np.clip(k[ok], 0, 1) @ (H.vn[fv[i]] @ cam[0])
        if face.max() < .15: continue
        u, w, dep = H.project(k[ok] @ v[fv[i]], cam); ui = np.clip(np.round(u).astype(int), 0, res - 1); wi = np.clip(np.round(w).astype(int), 0, res - 1)
        g = (dep > depth[wi, ui] - .015) * inner[wi, ui] * np.clip((face - .15) / .85, 0, 1) ** 3
        col = cv2.remap(paint, u.astype(np.float32)[None], w.astype(np.float32)[None], cv2.INTER_LINEAR)[0]; X, Y = p[ok].astype(int).T
        if '--green' in A: g = g * (cv2.cvtColor(col[None] / 255, cv2.COLOR_BGR2LAB)[0][:, 1] < -6)      # a boot painted a little past the hem never comes onto the cloth
        acc[Y, X] += col * g[:, None]; wa[Y, X] += g
fid = np.full((T, T), -1, np.int32); s = np.where(sel)[0]
for n, i in enumerate(s): cv2.fillConvexPoly(fid, np.round(px[ft[i]]).astype(np.int32), n)
m = fid >= 0; new = acc / np.maximum(wa, 1e-6)[..., None]; good = m & (wa > .02)
n = len(s); cnt = np.bincount(fid[good], minlength=n); fc = np.stack([np.bincount(fid[good], new[..., j][good], n) for j in range(3)], 1) / np.maximum(cnt, 1)[:, None]
have = cnt > .5 * np.maximum(np.bincount(fid[m], minlength=n), 1); f = fv[s]; E = {}
for i, t in enumerate(f):
    for j in range(3): E.setdefault(tuple(sorted((t[j], t[j - 1]))), []).append(i)
pr = np.array([(q[0], q[1]) for q in E.values() if len(q) == 2]); val = np.where(have[:, None], fc, 0); W = have.astype(float)
for it in range(400):                                          # painted faces are fixed, the others take their neighbours' mean
    num = np.zeros((n, 3)); den = np.zeros(n)
    for p0, p1 in ((0, 1), (1, 0)): np.add.at(num, pr[:, p0], val[pr[:, p1]] * W[pr[:, p1], None]); np.add.at(den, pr[:, p0], W[pr[:, p1]])
    t = ~have & (den > 0); val[t] = num[t] / den[t, None]; W[t] = 1
old = cv2.GaussianBlur(img, (0, 0), 1).astype(np.float32); c = px[ft[s]].mean(1).astype(int).clip(0, T - 1); val[W == 0] = old[c[W == 0, 1], c[W == 0, 0]]
fill = np.where(m[..., None], val[np.maximum(fid, 0)], 0).astype(np.float32); mb = cv2.GaussianBlur(m.astype(np.float32), (0, 0), 4)
fill = cv2.GaussianBlur(fill, (0, 0), 4) / np.maximum(mb, 1e-3)[..., None]
lab = lambda q: cv2.cvtColor(np.clip(q, 0, 255).astype(np.float32) / 255, cv2.COLOR_BGR2LAB)
dl = np.abs(lab(cv2.GaussianBlur(img, (0, 0), 3)) - lab(fill)) @ np.float32([.6, 1, 1])      # old paint that already fits the cloth round it stays (cloth behind a fist)
keep = cv2.GaussianBlur(np.clip((KEEP + 6 - dl) / 6, 0, 1).astype(np.float32), (0, 0), 2)[..., None]; fill = img * keep + fill * (1 - keep)
k = np.clip(wa / .02, 0, 1); k = np.where(m, k, 0)[..., None]; o = new * k + fill * (1 - k); mm = cv2.dilate(m.astype(np.uint8), np.ones((5, 5), np.uint8)) > 0
out = np.where(mm[..., None], o, img); cv2.imwrite(tout, np.clip(out, 0, 255).astype(np.uint8)); print('cloth faces', n, 'painted %.3f' % have.mean(), 'never reached', int((W == 0).sum()))
