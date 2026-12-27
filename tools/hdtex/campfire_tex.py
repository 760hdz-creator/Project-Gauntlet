"""Our own HD campfire flame (no AI, no game art): the loop for the camps' fire (32x32 in the game, levels A F G I J).

The game's frames are a few loose pixels, so an upscale of them is a squiggle. This draws a full flame instead: three
tongues on one base, noise that rises by one full period over the loop (so the loop has no jump), red edge, orange
body, yellow core. Level F2 holds the whole loop (28 frames), the others every second or third frame with their own palettes: each source picture
is matched to the F2 frame it looks like and gets that moment of our loop.

usage: python campfire_tex.py <hdsrc dir> <out dir> [--size 256] [--sheet <png>]
"""
import argparse
import glob
import os
import numpy as np
from PIL import Image
from fire_tex import periodic_noise, ramp

LOOP = """627916167bfe75c1 5b66d68910f26838 80cb7faff799d996 74d1f148ccda42c6 f1f89f0cd6b48a46 b477640edbf79a61 245c5ccaae2997b7
15ebf51098128d18 79b43f1840631440 7566e142e288b9de 5ffcfe538a253beb 5d4a91a5313bea4 331b70355e5e2c29 f5719a168bb8ce55
e8184ead2f1840ac 3f26daf15840fd58 863704b1b08af211 8220a1de9999914f dffc8c5fb0f2c524 192695874015b271 85edfcf956a08197
2ac57c1a80271865 500dff5554a2d3e9 851b6a8b87c0f629 d7de8fbbb232a703 3dbd08a2196e01de 41a381fc4d9c6292 f4d1787c1dbe2ac7""".split()


def sample(img, y, x):
    n = img.shape[0]
    y, x = y % n, x % n
    y0, x0 = np.floor(y).astype(int), np.floor(x).astype(int)
    fy, fx = y - y0, x - x0
    y1, x1 = (y0 + 1) % n, (x0 + 1) % n
    y0 %= n; x0 %= n
    return img[y0, x0] * (1 - fx) * (1 - fy) + img[y0, x1] * fx * (1 - fy) + img[y1, x0] * (1 - fx) * fy + img[y1, x1] * fx * fy


def frames(n, count, seed=5):
    rng = np.random.default_rng(seed)
    big, mid, fine = periodic_noise(n, rng, 2.6, (1, .6)), periodic_noise(n, rng, 1.9, (1, .45)), periodic_noise(n, rng, 1.5, (1, .4))
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float64)
    h, x = 1 - yy / (n - 1), xx / (n - 1)
    out = []
    for t in range(count):
        p = t / count; w = 2 * np.pi * p
        up = yy + p * n                                                      # the noise rises one period per loop
        bend = 0.075 * sample(big, up * 1.0, xx * .5) * h ** 0.8 + 0.02 * sample(mid, yy * 2 + 2 * p * n, xx) * h
        f = np.zeros((n, n))
        for cx, wd, top, ph in ((.50, .25, .93, 0.0), (.34, .17, .66, 2.1), (.67, .17, .72, 4.0)):
            tp = top * (1 + .10 * np.sin(w + ph))
            u = np.clip(h / tp, 0, 1)
            c = cx + bend + (0.5 - cx) * u * .55 + .025 * np.sin(w + ph + 4 * h) * u
            half = wd * (1 - u) ** .75 * (0.72 + .5 * np.sin(np.pi * np.clip(u * 1.25 + .12, 0, 1)))
            f = np.maximum(f, np.clip(1 - np.abs(x - c) / np.maximum(half, 1e-3), 0, 1) * (u < 1))
        lick = .5 + .5 * np.tanh(sample(mid, up, xx) * .9 + .45 * sample(fine, yy * 2 + 2 * p * n, xx * 2))
        v = np.clip(f * 1.15 - (0.34 + .75 * h) * (1 - lick) * (1 - .35 * f), 0, 1)       # the noise eats into the edge, more at the top
        edge = np.clip(np.minimum(np.minimum(x, 1 - x) / .06, (1 - h) / .04), 0, 1)
        v *= edge
        al = np.clip(v * 2.6, 0, 1) ** 1.1
        heat = np.clip(.20 + v ** 1.3 * (.78 - .38 * h) * (.62 + .5 * lick), 0, .93)
        out.append((heat, al))
    return out


def look(path):
    a = np.asarray(Image.open(path).convert('RGBA'), np.float32) / 255
    return a[..., 3] * a[..., :3].max(2)                                     # what is seen: the palettes differ a little per level


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('src'); ap.add_argument('out')
    ap.add_argument('--size', type=int, default=256)
    ap.add_argument('--sheet')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    ref = np.stack([look(sorted(glob.glob(os.path.join(a.src, h + '-*.png')))[0]) for h in LOOP])
    rows = [r.rstrip('\n').split('\t') for r in open(os.path.join(a.src, 'manifest.tsv'))]
    fr, tiles, used = frames(a.size, len(LOOP)), [], [0] * len(LOOP)
    pics = []
    for heat, al in fr:
        rgb = np.clip(ramp(heat), 0, 1) * 255
        pics.append(Image.fromarray(np.dstack((rgb, np.round(al * 128))).round().astype(np.uint8), 'RGBA'))   # pack scale: 0x80 = solid
        tiles.append((rgb * al[..., None] + np.array([38, 34, 24]) * (1 - al[..., None])).astype(np.uint8))
    for r in rows:
        if len(r) < 6 or r[1:3] != ['32', '32'] or 'LEVELS/' not in r[5]:
            continue
        g = look(os.path.join(a.src, r[0] + '.png'))
        d = np.sqrt(((ref - g) ** 2).mean((1, 2)))
        k = int(d.argmin())
        if r[0].split('-')[0] not in LOOP and d[k] > 0.05:
            continue
        pics[k].save(os.path.join(a.out, r[0] + '.png'))
        used[k] += 1
        if r[0].split('-')[0] not in LOOP:
            print('also', r[0], 'frame', k, 'difference %.3f' % d[k], r[5])
    print('pictures per frame', used)
    if a.sheet:
        Image.fromarray(np.vstack([np.hstack(tiles[i:i + 7]) for i in range(0, 28, 7)])).resize((a.size * 7 // 2, a.size * 2)).save(a.sheet)


if __name__ == '__main__':
    main()
