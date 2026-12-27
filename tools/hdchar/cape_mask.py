"""cape_mask.py <char folder> <z of the shoulder top> [hue lo,hi]: work/cape.npy, x, y, z and a value 0..1 per vertex of
work/lod0_apose.obj: cloth of the cape (by colour, connected on the mesh) which must hang from the back, not from the
arms (green Knight: the cape's middle was fitted to the forearms and a strand of it followed the hands).
bl_hd_finish.py moves the arm weights of these vertices to the torso."""
import sys, cv2, numpy as np
d, zs = sys.argv[1], float(sys.argv[2]); lo, hi = map(float, (sys.argv[3] if len(sys.argv) > 3 else '85,160').split(','))
WIDE = -1       # side (sign of x) on which the cape lies clear of the arm: dark cloth and the outer edge count too; on the other side it is joined to the arm
V, T, F = [], [], []
for l in open(d + '/work/lod0_apose.obj'):
    if l.startswith('v '): V.append([float(q) for q in l.split()[1:4]])
    elif l.startswith('vt '): T.append([float(q) for q in l.split()[1:3]])
    elif l.startswith('f '): F.append([[int(q) for q in p.split('/')[:2]] for p in l.split()[1:4]])
V, T, F = np.array(V), np.array(T), np.array(F) - 1; n = len(V)
im = cv2.GaussianBlur(cv2.imread(d + '/work/basecolor.png'), (0, 0), 3); H, W = im.shape[:2]
lab = cv2.cvtColor(im.astype(np.float32) / 255, cv2.COLOR_BGR2LAB); c = T[F[:, :, 1]].mean(1)     # one colour per face
q = lab[np.clip(((1 - c[:, 1]) * H).astype(int), 0, H - 1), np.clip((c[:, 0] * W).astype(int), 0, W - 1)]
hue = np.degrees(np.arctan2(q[:, 2], q[:, 1])); ok = (hue > lo) & (hue < hi) & (np.hypot(q[:, 1], q[:, 2]) > np.where(V[F[:, :, 0]].mean(1)[:, 0] * WIDE > 0, 4, 12))
f = F[:, :, 0]; a = np.bincount(f.ravel(), np.repeat(ok, 3), n) / np.maximum(np.bincount(f.ravel(), minlength=n), 1)
m = (a * np.clip((zs + .3 * (V[:, 1] > .02) * (V[:, 0] * WIDE > 0) - V[:, 2]) / .3, 0, 1)).astype(np.float32); e = np.concatenate([f[:, [0, 1]], f[:, [1, 2]], f[:, [2, 0]]])
dg = np.maximum(np.bincount(e.ravel(), minlength=n), 1)
for _ in range(6): m = .5 * m + .5 * (np.bincount(e[:, 0], m[e[:, 1]], n) + np.bincount(e[:, 1], m[e[:, 0]], n)) / dg
m[(np.abs(V[:, 0]) > .95) & ((V[:, 1] < -.12) | (V[:, 0] * WIDE < 0)) | (np.abs(V[:, 0]) > 1.2)] = 0; np.save(d + '/work/cape.npy', np.c_[V, m].astype(np.float32)); s = m > .5; print('cape', int(s.sum()), 'of', n, V[s].min(0).round(2), V[s].max(0).round(2))
