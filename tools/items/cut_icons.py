"""The shop's icons for strength, armour, magic, health, pumpkin and egg, cut from the painted sheet (3 x 2 on magenta).
python tools/items/cut_icons.py tools/items/src/stat_icons.png <Items dir>     writes icon_<NAME>.png (160 x 160)"""
import os
import sys

import numpy as np
from PIL import Image

NAMES = ('STRENGTH', 'ARMOR', 'MAGIC', 'HEALTH', 'MIKEY', 'POJOEGG')
a = np.asarray(Image.open(sys.argv[1]).convert('RGB'), np.float32) / 255
H, W, _ = a.shape


def near(m, n):      # the mask, n pixels wider
    for _ in range(n):
        q = m.copy(); q[1:] |= m[:-1]; q[:-1] |= m[1:]; q[:, 1:] |= m[:, :-1]; q[:, :-1] |= m[:, 1:]; m = q
    return m


for i, n in enumerate(NAMES):
    c = a[i // 3 * H // 2:(i // 3 + 1) * H // 2, i % 3 * W // 3:(i % 3 + 1) * W // 3]
    pure = (c[..., 0] > .8) & (c[..., 2] > .8) & (c[..., 1] < .2)
    rim = near(pure, 3)      # only here the paint is mixed with the background
    t = np.clip((np.minimum(c[..., 0], c[..., 2]) - c[..., 1]) / .95, 0, 1); t = np.where(pure, 1, np.where(rim, t, 0)); al = 1 - t
    g = c[..., 1:2] / np.maximum(al[..., None], .15)
    rgb = np.where(rim[..., None], np.clip(np.stack([(c[..., 0] - t) / np.maximum(al, .15), g[..., 0], (c[..., 2] - t) / np.maximum(al, .15)], -1), 0, 1), c)
    pink = rim & (np.minimum(rgb[..., 0], rgb[..., 2]) > rgb[..., 1] * 1.15); rgb[pink, 2] = rgb[pink, 1]
    ys, xs = np.where(al > .5); y0, y1, x0, x1 = ys.min(), ys.max() + 1, xs.min(), xs.max() + 1; s = int(max(y1 - y0, x1 - x0) / .92)
    q = np.zeros((s, s, 4), np.float32); oy, ox = (s - y1 + y0) // 2, (s - x1 + x0) // 2
    q[oy:oy + y1 - y0, ox:ox + x1 - x0] = np.concatenate([rgb * al[..., None], al[..., None]], -1)[y0:y1, x0:x1]
    im = np.stack([np.asarray(Image.fromarray(q[..., k]).resize((160, 160), Image.LANCZOS)) for k in range(4)], -1)
    A = np.clip(im[..., 3:], 0, 1); r = np.where(A > .004, im[..., :3] / np.maximum(A, .004), 0)
    Image.fromarray((np.clip(np.concatenate([r, A], -1), 0, 1) * 255 + .5).astype(np.uint8), 'RGBA').save(os.path.join(sys.argv[2], 'icon_%s.png' % n), optimize=True)
