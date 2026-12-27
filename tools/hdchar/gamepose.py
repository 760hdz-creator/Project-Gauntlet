"""gamepose.py <model.gtm> <out.jpg> <dump.bin> [...] [--az 0,90,180,270] [--zoom zlo,zhi] [--lod 1]: the .gtm the game reads, skinned with bone
matrices dumped from the running game (GT_HDMDUMP, hdmesh.c), drawn from several sides. One row per dump. Needs numpy and cv2."""
import struct, sys, cv2, numpy as np


def load(path, lod=1):
    d = open(path, 'rb').read(); _, nb, nl, npic = struct.unpack_from('<4sIII', d); o = 16
    names, rest = [], []
    for _ in range(nb):
        names.append(d[o:o + 16].split(b'\0')[0].decode()); rest.append(struct.unpack_from('<3f', d, o + 40)); o += 56
    for k in range(nl):
        nv, ni, ns = struct.unpack_from('<III', d, o); o += 12
        sub = [struct.unpack_from('<5I', d, o + 20 * i) for i in range(ns)]; o += 20 * ns
        v = np.frombuffer(d, np.dtype([('p', '<f4', 3), ('n', '<f4', 3), ('uv', '<f4', 2), ('b', 'u1', 4), ('w', 'u1', 4)]), nv, o); o += nv * 40
        idx = np.frombuffer(d, '<u4', ni, o).reshape(-1, 3); o += 4 * ni
        sway = np.frombuffer(d, 'u1', nv, o) if d[:4] == b'GTM3' else np.zeros(nv, 'u1'); o += nv if d[:4] == b'GTM3' else 0
        if k == min(lod, nl - 1): out = v, idx, sub, sway
    pics = [cv2.imread(path[:-4] + '_%d.png' % i) for i in range(npic)]
    return names, np.array(rest, 'f4'), out, pics


def dump(path):
    d = open(path, 'rb').read(); nb = struct.unpack_from('<i', d)[0]; o = len(d) - nb * 76
    M = np.stack([np.frombuffer(d, '<f4', 12, o + b * 76 + 28).reshape(3, 4) for b in range(nb)])
    Ri = np.linalg.inv(M[0][:, :3])                              # bone 0 = the root on the floor: the figure's own space
    return np.concatenate([Ri @ M[:, :, :3], (Ri @ (M[:, :, 3] - M[0][:, 3]).T).T[:, :, None]], 2)


def skin(v, rest, M):
    p = np.zeros((len(v), 3), 'f8')
    for k in range(4):
        b, w = v['b'][:, k], v['w'][:, k] / 255.0
        p += w[:, None] * (np.einsum('nij,nj->ni', M[b][:, :, :3], v['p'] - rest[b]) + M[b][:, :, 3])
    return p


def colours(v, idx, sub, pics):
    c = np.zeros((len(v), 3), 'f4')
    for fv, nv, fi, ni, pic in sub:
        im = pics[pic]; h, w = im.shape[:2]; uv = v['uv'][fv:fv + nv]
        c[fv:fv + nv] = cv2.blur(im, (5, 5))[np.clip((uv[:, 1] * h).astype(int), 0, h - 1), np.clip((uv[:, 0] * w).astype(int), 0, w - 1)]
    return c


def draw(p, idx, col, az, zlo, zhi, S=460):
    a = np.radians(az); q = np.c_[p[:, 0] * np.cos(a) + p[:, 2] * np.sin(a), p[:, 1], -p[:, 0] * np.sin(a) + p[:, 2] * np.cos(a)]
    k = S / (zhi - zlo); mid = np.median(q[:, 0]); s = np.c_[(q[:, 0] - mid) * k + S / 2, (zhi - q[:, 1]) * k]
    t = q[idx]; n = np.cross(t[:, 1] - t[:, 0], t[:, 2] - t[:, 0]); n /= np.linalg.norm(n, axis=1)[:, None] + 1e-9
    sh = 0.45 + 0.55 * np.abs(n[:, 2]); c = col[idx].mean(1) * sh[:, None]; o = np.argsort(t[:, :, 2].mean(1))
    im = np.full((S, S, 3), 110, 'u1'); P = np.round(s[idx] * 16).astype(np.int32)
    for i in o: cv2.fillConvexPoly(im, P[i], c[i].tolist(), cv2.LINE_8, 4)
    return im


if __name__ == '__main__':
    a = sys.argv[1:]; opt = lambda k, d: a[a.index(k) + 1] if k in a else d
    az = [float(x) for x in opt('--az', '0,90,180,270').split(',')]; zlo, zhi = [float(x) for x in opt('--zoom', '-0.2,5.6').split(',')]
    n, rest, (v, idx, sub, sw), pics = load(a[0], int(opt('--lod', '1'))); col = colours(v, idx, sub, pics)
    if '--sway' in a: col = np.c_[sw * 0, sw, 90 + 0 * sw].astype('f4')
    rows = []
    for f in [x for x in a[2:] if x.endswith('.bin') or x == 'rest']:
        p = v['p'].astype('f8') if f == 'rest' else skin(v, rest, dump(f)); rows.append(np.hstack([draw(p, idx, col, z, zlo, zhi) for z in az]))
    cv2.imwrite(a[1], np.vstack(rows))
