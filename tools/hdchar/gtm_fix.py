"""gtm_fix.py <models folder> [<cls>/<col> ...] [--from <folder>]: last step on the finished .gtm files, after bl_gtm.py. Needs numpy and cv2.

Shoulder pieces that belong to the torso (a wide collar, a fur) took much of the upper arm's weight: with the arm up they
tilted and grew into a saucer beside the head, on one side more than on the other. Their arm share goes to the chest here.
Hair sway: the colour search for hair also took skin and horns of the same colour (the back of the green Dwarf wobbled).
Rules are per character, in rest pose units of the file (x across, y up, z to the front), for every detail level.
Run it once per freshly built file; --from reads the files from another folder (the untouched ones)."""
import os, struct, sys
import cv2, numpy as np

ARMS = ('L_SHOULD', 'R_SHOULD', 'L_ELBO', 'R_ELBO', 'LEFTU#0', 'RIGHT#0', 'LEFTL#0', 'RIGHT#2')
VT = np.dtype([('p', '<f4', 3), ('n', '<f4', 3), ('uv', '<f4', 2), ('b', 'u1', 4), ('w', 'u1', 4)])


def sm(a, b, x):
    t = np.clip((x - a) / (b - a), 0, 1)
    return t * t * (3 - 2 * t)


class Lod:
    pass


def spread(L, f, it):
    """mask or field f over the surface, vertices at one place (texture seams) as one"""
    k = L.u.max() + 1
    g = np.zeros(k)
    np.maximum.at(g, L.u, f.astype(float))
    d = np.maximum(np.bincount(L.e.ravel(), minlength=k), 1)
    for _ in range(it):
        t = np.zeros(k)
        np.add.at(t, L.e[:, 0], g[L.e[:, 1]])
        np.add.at(t, L.e[:, 1], g[L.e[:, 0]])
        g = 0.5 * g + 0.5 * t / d
    return g[L.u]


def weights(L, nb):
    W = np.zeros((len(L.v), nb))
    for k in range(4):
        np.add.at(W, (np.arange(len(L.v)), L.v['b'][:, k]), L.v['w'][:, k] / 255.0)
    return W


def put(L, W):
    o = np.argsort(-W, 1)[:, :4]
    w = np.take_along_axis(W, o, 1)
    w = np.floor(w / w.sum(1, keepdims=True) * 255 + 0.5).astype(int)
    w[:, 0] += 255 - w.sum(1)
    L.v['b'], L.v['w'] = o.astype('u1'), w.astype('u1')


def hold(L, names, f, keep, to='CHEST_SE'):
    W = weights(L, len(names))
    a = [i for i, n in enumerate(names) if n in ARMS]
    t = W[:, a].sum(1) * f * (1 - keep)
    W[:, a] *= (1 - f * (1 - keep))[:, None]
    W[:, names.index(to)] += t
    put(L, W)


def wiz_yel(L, names, rest):
    x, y, z = np.abs(L.v['p'][:, 0]), L.v['p'][:, 1], L.v['p'][:, 2]
    line = 3.35 + (x - 0.25) * 1.7                            # the collar's sheet behind the shoulder
    f = np.maximum(sm(3.68, 3.86, y), sm(-0.14, -0.02, y - line) * sm(0.36, 0.44, -z) * sm(3.35, 3.55, y)) * (x < 1.0)
    hold(L, names, f, 0.08)


def val_blu(L, names, rest):
    h, s, b = L.hsv
    x, y = np.abs(L.v['p'][:, 0]), L.v['p'][:, 1]
    hold(L, names, spread(L, (s < 70) & (b > 60) & (y > 3.75) & (x > 0.12) & (x < 1.25), 4), 0.12)


def dwf_gre(L, names, rest):                                  # only the topknot
    h, s, b = L.hsv
    p = L.v['p']
    m = (np.abs(p[:, 0] - rest[names.index('HEAD')][0]) < 0.2) & (p[:, 2] < rest[names.index('HEAD')][2] - 0.1) & ((h < 9) | (h > 170)) & (s > 185)
    L.sway[:] = L.sway * np.minimum(1, 1.6 * spread(L, m, 2))


def no_sway(L, names, rest):
    L.sway[:] = 0


def minotaur(L, names, rest):                                 # the mane, not the horns
    p = L.v['p']
    top = p[:, 1].max()
    L.sway[:] = L.sway * (1 - sm(0.0, 0.08, p[:, 1] - (top - 0.92)) * sm(0.26, 0.34, np.abs(p[:, 0])))


def hye_gre(L, names, rest):                                  # the hat, not the fur on the shoulders
    p = L.v['p']
    top = p[:, 1].max()
    L.sway[:] = L.sway * sm(top - 0.95, top - 0.85, p[:, 1])


def arc_gre(L, names, rest):                                  # her brown curls were not found at all: they went with the arms
    h, s, b = L.hsv
    p = L.v['p']
    H = rest[names.index('HEAD')]
    c = np.array([0.0, H[1] + 0.25, H[2] + 0.1])
    brown = (h < 16) & (s > 60) & (b < 125)
    m = brown & (p[:, 1] > 2.75) & ((p[:, 2] < H[2] + 0.02) | (p[:, 1] > H[1] - 0.45) & (np.abs(p[:, 0]) > 0.16))
    arm = np.full(len(p), 9.0)
    for g in ('L', 'R'):                                      # not the shadows on her arms
        q = [rest[i] for i, n in enumerate(names) if n.startswith((g + '_SHOULD', g + '_ELBO', g + '_WRIST', g + '_HAND'))]
        q[0] = q[0] + 0.35 * (q[1] - q[0])
        for A, B in zip(q, q[1:]):
            t = np.clip((p - A) @ (B - A) / max(1e-6, (B - A) @ (B - A)), 0, 1)
            arm = np.minimum(arm, np.linalg.norm(p - A - t[:, None] * (B - A), axis=1))
    far = sm(0.17, 0.24, arm)
    m &= far > 0.5
    f = np.clip(1.5 * spread(L, m, 4), 0, 1)
    f = np.where(m, np.maximum(f, 0.9), f * (p[:, 1] > 2.6)) * far
    d = np.linalg.norm(p - c, axis=1)
    W = weights(L, len(names))
    T = np.zeros_like(W)
    hd = 1 - sm(0.45, 1.5, d)
    T[:, names.index('HEAD')] = hd
    T[:, names.index('CHEST_SE')] = 1 - hd
    put(L, W * (1 - f)[:, None] + T * f[:, None])
    behind = sm(0.0, 0.25, H[2] - p[:, 2])                    # what lies against neck and shoulders stays still
    L.sway[:] = np.clip(200 * f * sm(0.45, 1.5, d) * behind, 0, 255)


RULES = {'wiz/yel00': wiz_yel, 'val/blu00': val_blu, 'dwf/gre00': dwf_gre, 'dwf/blu00': no_sway, 'hye/gre': hye_gre, 'arc/gre00': arc_gre}
RULES.update({'min/' + c: minotaur for c in ('yel', 'blu', 'red', 'gre')})


def fix(src, dst, rule):
    d = bytearray(open(src, 'rb').read())
    assert d[:4] == b'GTM3'
    nb, nl, npic = struct.unpack_from('<III', d, 4)
    o, names, rest = 16, [], []
    for _ in range(nb):
        names.append(bytes(d[o:o + 16]).split(b'\0')[0].decode())
        rest.append(struct.unpack_from('<3f', d, o + 40))
        o += 56
    pics = [cv2.blur(cv2.imread(src[:-4] + '_%d.png' % i), (5, 5)) for i in range(npic)]
    out = []
    for k in range(nl):
        nv, ni, ns = struct.unpack_from('<III', d, o); o += 12
        sub = [struct.unpack_from('<5I', d, o + 20 * i) for i in range(ns)]; o += 20 * ns
        L = Lod()
        L.v = np.frombuffer(bytes(d[o:o + 40 * nv]), VT).copy(); ov = o; o += 40 * nv
        idx = np.frombuffer(bytes(d[o:o + 4 * ni]), '<u4').reshape(-1, 3).astype(int); o += 4 * ni
        L.sway = np.frombuffer(bytes(d[o:o + nv]), 'u1').astype(float); osw = o; o += nv
        c = np.zeros((nv, 3), 'u1')
        for fv, n, fi, m, pic in sub:
            im = pics[pic]; h, w = im.shape[:2]; uv = L.v['uv'][fv:fv + n]
            c[fv:fv + n] = im[np.clip((uv[:, 1] * h).astype(int), 0, h - 1), np.clip((uv[:, 0] * w).astype(int), 0, w - 1)]
        L.hsv = cv2.cvtColor(c[None], cv2.COLOR_BGR2HSV)[0].astype(int).T
        L.u = np.unique(np.round(L.v['p'], 4), axis=0, return_inverse=True)[1].ravel()
        L.e = L.u[np.concatenate([idx[:, [0, 1]], idx[:, [1, 2]], idx[:, [2, 0]]])]
        a = (int((L.sway > 5).sum()),)
        rule(L, names, np.array(rest))
        d[ov:ov + 40 * nv] = L.v.tobytes()
        d[osw:osw + nv] = np.clip(L.sway, 0, 255).astype('u1').tobytes()
        out.append('%d>%d' % (a[0], int((L.sway > 5).sum())))
    open(dst, 'wb').write(d)
    print(os.path.basename(os.path.dirname(dst)) + '/' + os.path.basename(dst), 'swaying vertices per level', ' '.join(out), 'tail', struct.unpack_from('<i4f', d, o))


if __name__ == '__main__':
    a = sys.argv[1:]
    src = a[a.index('--from') + 1] if '--from' in a else a[0]
    pick = [r for x in a[1:] for r in RULES if x.lower().removesuffix('00') == r.removesuffix('00')] or ([] if len(a) > 1 and '--from' not in a else list(RULES))
    print('gtm_fix:', ' '.join(pick) or 'no rule')
    for r in pick:
        fix('%s/%s.gtm' % (src, r), '%s/%s.gtm' % (a[0], r), RULES[r])
