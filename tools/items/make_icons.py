"""The pictures of the item wheel and the shop, drawn from the world items' own models, so that they match.
python tools/items/make_icons.py <Items dir> [icon names]     reads <model>.gtm and <model>_0.png, writes icon_<NAME>.png (160 x 160)"""
import math
import os
import struct
import sys

import numpy as np
from PIL import Image

#        icon of the game: models, turn, tilt (degrees)
ICONS = {
    'LEVITATE': ('wing_a wing_b', 0, 8), 'XRAY_GLASSES': ('xray_glasses', 20, 12), 'INVISIBILTY': ('crystal_blue', 20, 10), 'HOURGLASS': ('hourglass', 20, 12),
    'CHAR_FIRE': ('medal_breath_fire', 14, 6), 'CHAR_ACID': ('medal_breath_acid', 14, 6), 'CHAR_LIGHTNING': ('medal_breath_lightning', 14, 6), 'CHAR_ARC': ('medal_breath_lightning', 14, 6),
    'PHEONIX': ('phoenix', 25, 62), 'GROWTH': ('potion_grow', 20, 12), 'SHRINK': ('potion_shrink', 20, 12), 'SCROLL': ('scroll', 20, 15), 'EXTRA_SPEED': ('boot_wings', 25, 12),
    'HANDOFDEATH': ('hand_death', 0, 60), 'HEALTHVAMPIRE': ('heart_amulet', 14, 6), 'FIRE_SHIELD': ('shield_fire', 18, 8), 'LITNSHIELD': ('shield_light', 18, 8), 'REFLECTIV_SHIELD': ('shield_mirror', 18, 8),
    'FIRE_AMULET': ('medal_fire', 14, 6), 'ELECT_AMULET': ('medal_lightning', 14, 6), 'LIGHT_AMULET': ('medal_light', 14, 6), 'ACID_AMULET': ('medal_acid', 14, 6),
    'GASMASK': ('gas_mask', 20, 8), 'HALO': ('halo', 15, 28), 'INVULN': ('invul_silver', 18, 8), 'SUPER_INVULN': ('invul_gold', 18, 8), 'HAMMER': ('hammer', 20, 10), 'SUPER_SHOT': ('crossbow', 20, 62),
    '3WAY': ('arrows_three', 0, 78), '5WAY': ('arrows_five', 0, 78), 'REFLECTIVE_SHOT': ('arrow_reflect', 12, 8), 'RAPID_FIRE': ('rapid_fire', 15, 8),
    'DRUMSTIK': ('food_chicken', 20, 30), 'POTION': ('potion_lightning', 20, 12), 'KEY': ('key', 20, 10), 'CHERRY': ('food_cherry', 20, 12), 'TURBO_BOOST': ('turbo_red', 0, 80),
}
S = 640


def load(d, name):
    b = open(os.path.join(d, name + '.gtm'), 'rb').read(); nb = struct.unpack_from('<I', b, 4)[0]; o = 16 + nb * struct.calcsize('<16s24s3fi')
    nv, ni, ns = struct.unpack_from('<3I', b, o); o += 12 + 20 * ns
    v = np.frombuffer(b, np.uint8, nv * 40, o).reshape(nv, 40); f = v[:, :32].copy().view('<f4').reshape(nv, 8); bone = v[:, 32]
    idx = np.frombuffer(b, '<u4', ni, o + nv * 40).reshape(-1, 3); p, n = f[:, :3].copy(), f[:, 3:6].copy()
    g = os.path.join(d, name + '.gta')
    if os.path.exists(g):      # pieces that move: the first picture
        a = open(g, 'rb').read(); m = np.frombuffer(a, '<f4', nb * 12, 12).reshape(nb, 3, 4)[bone]
        p = np.einsum('nij,nj->ni', m[:, :, :3], p) + m[:, :, 3]; n = np.einsum('nij,nj->ni', m[:, :, :3], n)
    return p, n, f[:, 6:8], idx, np.asarray(Image.open(os.path.join(d, name + '_0.png')).convert('RGB'), np.float32) / 255


def draw(d, models, turn, tilt, back=False):
    parts = [load(d, m) for m in models.split()]; a, t = math.radians(turn + (180 if back else 0)), math.radians(tilt)
    R = np.array([[1, 0, 0], [0, math.cos(t), -math.sin(t)], [0, math.sin(t), math.cos(t)]]) @ np.array([[math.cos(a), 0, math.sin(a)], [0, 1, 0], [-math.sin(a), 0, math.cos(a)]])
    V = [p @ R.T for p, *_ in parts]; q = np.concatenate(V); lo, hi = q.min(0), q.max(0); k = S * .90 / max(hi[0] - lo[0], hi[1] - lo[1]); c = (lo + hi) / 2
    img, z = np.zeros((S, S, 4), np.float32), np.full((S, S), -1e9, np.float32); L = np.array([-.45, .65, .62]); L /= np.linalg.norm(L)
    for (p, n, uv, idx, tex), v in zip(parts, V):
        x, y, w = (v[:, 0] - c[0]) * k + S / 2, S / 2 - (v[:, 1] - c[1]) * k, v[:, 2]; nn = n @ R.T; th, tw = tex.shape[:2]
        for i in idx:
            X, Y = x[i], y[i]; x0, x1, y0, y1 = max(0, int(X.min())), min(S, int(X.max()) + 2), max(0, int(Y.min())), min(S, int(Y.max()) + 2); D = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0])
            if abs(D) < 1e-6 or x0 >= x1 or y0 >= y1:
                continue
            gx, gy = np.meshgrid(np.arange(x0, x1) + .5, np.arange(y0, y1) + .5); b1 = ((gx - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (gy - Y[0])) / D; b2 = ((X[1] - X[0]) * (gy - Y[0]) - (gx - X[0]) * (Y[1] - Y[0])) / D; b0 = 1 - b1 - b2
            zz = b0 * w[i[0]] + b1 * w[i[1]] + b2 * w[i[2]]; ok = (b0 >= -1e-4) & (b1 >= -1e-4) & (b2 >= -1e-4) & (zz > z[y0:y1, x0:x1])
            if not ok.any():
                continue
            B = np.stack([b0[ok], b1[ok], b2[ok]], -1); t2 = B @ uv[i]; N = B @ nn[i]; N /= np.linalg.norm(N, axis=1, keepdims=True) + 1e-6; N *= np.where(N[:, 2:] < 0, -1, 1)
            u, s = np.clip((t2[:, 0] % 1) * tw, 0, tw - 1).astype(int), np.clip((t2[:, 1] % 1) * th, 0, th - 1).astype(int)
            lit = .62 + .62 * np.clip(N @ L, 0, 1); z[y0:y1, x0:x1][ok] = zz[ok]; img[y0:y1, x0:x1][ok] = np.concatenate([tex[s, u] * lit[:, None], np.ones((len(u), 1))], 1)
    img = img.reshape(160, 4, 160, 4, 4).mean((1, 3)); al = img[..., 3:]; rgb = np.where(al > 0, img[..., :3] / np.maximum(al, 1e-4), 0)
    lum = (rgb.max(-1) * al[..., 0])[al[..., 0] > .5]; rgb = np.clip(rgb * np.clip(.86 / max(np.percentile(lum, 96), .05), .7, 2.2), 0, 1) ** .88      # small pictures must read well
    return Image.fromarray((np.concatenate([rgb, al], -1) * 255 + .5).astype(np.uint8), 'RGBA')


def one(a):
    d, n = a; m, t, i = ICONS[n]
    if not all(os.path.exists(os.path.join(d, q + '_0.png')) for q in m.split()):
        return n + ': no model'
    draw(d, m, t, i).save(os.path.join(d, 'icon_%s.png' % n), optimize=True)


if __name__ == '__main__':
    from concurrent.futures import ProcessPoolExecutor
    with ProcessPoolExecutor(6) as ex:
        print([r for r in ex.map(one, [(sys.argv[1], n) for n in sys.argv[2:] or ICONS]) if r])
