"""Brazier and torch fire from the campfire's flame (campfire_tex.py), after fire_tex.py: flame puff, coals, glow ball.

The puff is stacked about ten times with added light, so its picture is deep orange and only its core is bright; the coals
are darkened and the glow ball turned from yellow to orange with less light: together they burned out to one yellow blob.

usage: python brazier_tex.py <hdsrc dir> <out dir> [--flame 0.8] [--coal 0.55] [--glow 0.5]
"""
import argparse
import os
import numpy as np
from PIL import Image
from campfire_tex import frames
from fire_tex import KEYS, SPRITES, fire, ramp

GLOW = '8c616b112a367374-d5e16a8fb6f9a83-00001993'


def save(path, rgb, al):
    Image.fromarray(np.dstack((np.clip(rgb, 0, 1) * 255, np.round(np.clip(al, 0, 1) * 128))).round().astype(np.uint8), 'RGBA').save(path)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('src'); ap.add_argument('out')
    ap.add_argument('--flame', type=float, default=0.8, help='light of the puff against the original')
    ap.add_argument('--coal', type=float, default=0.55, help='brightness of the coals against the original')
    ap.add_argument('--glow', type=float, default=0.5, help='light of the glow ball against the original')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    rd = lambda k: np.asarray(Image.open(os.path.join(a.src, k + '.png')).convert('RGBA'), np.float32) / 255
    src = rd(SPRITES[0])
    heat, al = frames(256, 28)[0]
    n = 256; yy, xx = np.mgrid[0:n, 0:n] / (n - 1.0)
    al = al * np.clip((1 - yy) / .16, 0, 1) ** 1.2                                  # no hard lower edge
    rgb = np.dstack((heat ** .55, .62 * heat ** 1.35, .16 * heat ** 2.4))
    e = (src[..., :3] * src[..., 3:]).mean((0, 1)).sum() * a.flame / (rgb * al[..., None]).mean((0, 1)).sum()
    top = (rgb * e).max()
    save(os.path.join(a.out, SPRITES[0] + '.png'), rgb * e / max(top, 1), al * max(top, 1))
    src = rd(KEYS[0]); v = fire(512, 7); rgb = ramp(v ** 1.5)
    rgb *= a.coal * src[..., :3].mean() / rgb.mean()
    save(os.path.join(a.out, KEYS[0] + '.png'), rgb, np.full(v.shape, src[..., 3].mean()))
    src = np.asarray(Image.open(os.path.join(a.src, GLOW + '.png')).convert('RGBA').resize((256, 256), Image.BICUBIC), np.float32) / 255
    r = np.hypot(xx - .5, yy - .5) / .5
    light = np.clip(1 - r, 0, 1) ** 1.8
    e0 = (src[..., :3] * src[..., 3:]).mean((0, 1)).sum() * a.glow
    rgb = np.ones((n, n, 1)) * np.array([1.0, .50, .14])
    save(os.path.join(a.out, GLOW + '.png'), rgb, light * e0 / (rgb * light[..., None]).mean((0, 1)).sum())
    print('wrote 3')


if __name__ == '__main__':
    main()
