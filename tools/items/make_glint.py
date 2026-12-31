"""fx_glint.png of the item pack: 4 x 4 pictures of small star lights on treasure (additive, loops). python make_glint.py <out dir>"""
import sys
import numpy as np
from PIL import Image
N = 256
r = np.random.default_rng(5)
y, x = np.mgrid[0:N, 0:N] / N * 2 - 1
sheet = np.zeros((4 * N, 4 * N, 3))
for _ in range(7):
    a, d = r.uniform(0, 6.283), r.uniform(.1, .72)
    cx, cy, t0, big = d * np.cos(a), d * np.sin(a) * .45, r.uniform(0, 16), r.uniform(.6, 1)
    for k in range(16):
        g = max(0, np.cos(((k - t0 + 8) % 16 - 8) / 16 * 2 * np.pi)) ** 8 * big
        dx, dy = np.abs(x - cx) / g if g > .02 else x + 9, np.abs(y - cy) / max(g, .02)
        if g <= .02:
            continue
        v = np.exp(-dx / .09 - dy / .010) + np.exp(-dy / .13 - dx / .010) + .8 * np.exp(-(dx * dx + dy * dy) / .0012) + .15 * np.exp(-(dx * dx + dy * dy) / .012)
        sheet[k // 4 * N:k // 4 * N + N, k % 4 * N:k % 4 * N + N] += (v * g)[..., None] * (1, .93, .72)
Image.fromarray((np.clip(sheet, 0, 1) * 255).astype(np.uint8)).save(sys.argv[1] + '/fx_glint.png')
