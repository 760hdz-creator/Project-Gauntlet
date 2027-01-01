"""The letters of the game's big sheet (STATIC picture 41, HD version), with French and German accents added. Used by maps.py."""
import numpy as np, cv2
from PIL import Image
ROWS = [((0, 140), 'abcdefghijklm', 122), ((140, 285), 'nopqrstuvwx', 257), ((285, 422), 'yzABCDEFGHI', 394), ((422, 560), 'JKLMNOPQR', 532), ((560, 692), 'STUVWXYZ', 665)]
G = {}

def _stroke(kind, big):
    h = 30 if big else 25
    if kind in 'ag':                                # acute, grave: one pen stroke
        k = np.zeros((h, int(h * 1.25)), np.uint8); H, W = k.shape
        cv2.fillPoly(k, [np.array([[0, H - 1], [int(W * .55), int(H * .12)], [W - 1, 0], [int(W * .82), int(H * .42)], [int(W * .14), H - 1]])], 1)
        return k if kind == 'a' else k[:, ::-1].copy()
    if kind == 'c':                                 # circumflex: a thick left stroke, a thin right one
        W = int(h * 1.7); k = np.zeros((h, W), np.uint8)
        cv2.fillPoly(k, [np.array([[0, h - 1], [int(W * .42), 0], [int(W * .60), 0], [W - 1, h - 1], [int(W * .80), h - 1], [int(W * .50), int(h * .42)], [int(W * .20), h - 1]])], 1)
        return k
    r = 9 if big else 8; W = int(r * 5.4); k = np.zeros((2 * r + 3, W), np.uint8)   # two dots, pen diamonds like the i's
    for x in (r + 1, W - r - 2): cv2.fillPoly(k, [np.array([[x - r, r + 3], [x - 2, 0], [x + r, r - 1], [x + 2, 2 * r + 2]])], 1)
    return k

def load(sheet):
    m = (np.asarray(Image.open(sheet).getchannel('A')) > 12).astype(np.uint8)
    for (y0, y1), s, base in ROWS:
        n, l, st, _ = cv2.connectedComponentsWithStats(m[y0:y1, 6:1018]); c = sorted((i for i in range(1, n) if st[i, 4] > 250), key=lambda i: st[i, 0]); got = []
        for i in c:
            x, w = st[i, 0], st[i, 2]
            if got and x + w / 2 < got[-1][1] + 2: got[-1][0].append(i); got[-1][1] = max(got[-1][1], x + w); continue   # a dot over its letter
            got.append([[i], x + w])
        for ch, (ids, _e) in zip(s, got):
            g = cv2.morphologyEx(np.isin(l, ids).astype(np.uint8), cv2.MORPH_CLOSE, np.ones((5, 5)))
            xs, ys = np.where(g.any(0))[0], np.where(g.any(1))[0]; G[ch] = (g[ys[0]:ys[-1] + 1, xs[0]:xs[-1] + 1], int(ys[0] + y0 - base))
    k = np.zeros((16, 38), np.uint8); cv2.fillPoly(k, [np.array([[0, 15], [7, 3], [37, 0], [30, 12]])], 1); G['-'] = (k, -44)
    for ch, b, k in (('é', 'e', 'a'), ('è', 'e', 'g'), ('ê', 'e', 'c'), ('ô', 'o', 'c'), ('ä', 'a', 'd'), ('ö', 'o', 'd'), ('ü', 'u', 'd'),
                     ('É', 'E', 'a'), ('È', 'E', 'g'), ('Ê', 'E', 'c'), ('Â', 'A', 'c'), ('Ä', 'A', 'd'), ('Ö', 'O', 'd'), ('Ü', 'U', 'd')):
        g, t = G[b]; a = _stroke(k, ch.isupper()); up = a.shape[0] + 7; w = max(g.shape[1], a.shape[1]); q = np.zeros((g.shape[0] + up, w), np.uint8)
        q[up:, :g.shape[1]] = g; x = max(0, min(w - a.shape[1], int(g.shape[1] * (.56 if k == 'a' else .44 if k == 'g' else .50) - a.shape[1] / 2))); q[:a.shape[0], x:x + a.shape[1]] |= a; G[ch] = (q, t - up)

def adv(a, b, gap):
    """from one letter to the next: the long feet of Z and J reach under or over their neighbour"""
    if a == ' ': return 34
    return G[a][0].shape[1] + gap - (20 if a == 'Z' and b and b != ' ' else 0) - (14 if b == 'J' and a != ' ' else 0)

def width(s, gap): return sum(adv(c, n, gap) for c, n in zip(s, s[1:] + ' ')) - gap

def word(s, scale, gap, rng):
    """mask 0..1 (with a worn ink edge) and the row of its base line"""
    SS = 4; w = width(s, gap) + gap; L = [c for c in s if c != ' ']; top = min(G[c][1] for c in L); bot = max(G[c][1] + G[c][0].shape[0] for c in L)
    k = np.zeros((bot - top + 8, w + 8), np.float32); x = 4
    for c, nx in zip(s, s[1:] + ' '):
        if c == ' ': x += 34; continue
        q, t = G[c]; v = k[t - top + 4:t - top + 4 + q.shape[0], x:x + q.shape[1]]; np.maximum(v, q, out=v); x += adv(c, nx, gap)
    k = cv2.resize(k, None, fx=scale * SS, fy=scale * SS, interpolation=cv2.INTER_CUBIC); k = cv2.GaussianBlur(k, (0, 0), 1.1 * scale * SS)
    n = cv2.GaussianBlur(rng.normal(size=k.shape).astype(np.float32), (0, 0), 6 * SS / 2); n /= n.std()
    k = np.clip((k - .5 + .07 * n) * 3 + .5, 0, 1); return cv2.resize(k, None, fx=1 / SS, fy=1 / SS, interpolation=cv2.INTER_AREA), int(round((-top + 4) * scale))
