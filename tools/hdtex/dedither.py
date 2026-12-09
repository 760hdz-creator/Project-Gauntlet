#!/usr/bin/env python3
"""Redo the dithered paintings of the HD pack (the character figures of the selection screen and the like).

    python tools/hdtex/dedither.py out/hdsrc out/hdpack --model RealESRGAN_x4plus.pth [--bank SELECT] [--only names.txt]
                                   [--sigma 0.8] [--threshold 0.035] [--min 64] [--list] [--preview]

Those textures are 256-colour pictures whose shading is a pixel dither of two palette colours. A 4x model enlarges
the dither itself into a worm pattern (grainy skin and cloth). Here the dither is averaged away first (Gaussian blur,
--sigma texels: the dither is one texel wide, so a small blur removes it and keeps the drawing), then the model
enlarges the smooth picture and brings the edges back. The result is corrected to the smoothed source, not to the
dithered texels, so the grain cannot return. Alpha gets the same treatment.

Which textures: --only names.txt, or every 8-bit texture of --bank (manifest.tsv) of --min texels and up whose
dither measure reaches --threshold. The measure is the share of visible texels that stand out from their four
neighbours by more than those neighbours differ among themselves; SELECT figures score 0.037 to 0.085, the stone
slabs, skies and frames of that bank 0.03 and less. --list prints the measure and writes nothing.

A general model for photographs and paintings (RealESRGAN_x4plus) suits these better than a texture model.
Overwrites the files in the output folder. Output alpha is in the pack's scale (0x80 = opaque) unless --preview.
"""
import argparse
import os
import sys
import time

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from upscale import Upscaler, fill_transparent, save, tiles   # noqa: E402


def measure(im):
    """Share of visible texels that are single-texel outliers among their four neighbours."""
    lum, a = im[..., :3].mean(2), im[..., 3]
    p = np.pad(lum, 1, 'edge')
    nb = [p[:-2, 1:-1], p[2:, 1:-1], p[1:-1, :-2], p[1:-1, 2:]]
    d = np.abs(lum - sum(nb) / 4)
    spread = np.maximum.reduce(nb) - np.minimum.reduce(nb)
    vis = a > 0.5
    return float(((d > 0.04) & (spread < d) & vis).sum()) / max(1, int(vis.sum()))


def blur(img, sigma):
    """Gaussian blur of a float HxWxC image, edges repeated."""
    r = max(1, int(np.ceil(sigma * 3)))
    k = np.exp(-np.arange(-r, r + 1) ** 2 / (2.0 * sigma * sigma)).astype(np.float32)
    k /= k.sum()
    p = np.pad(img, ((r, r), (0, 0), (0, 0)), 'edge')
    img = sum(k[i] * p[i:i + img.shape[0]] for i in range(2 * r + 1))
    p = np.pad(img, ((0, 0), (r, r), (0, 0)), 'edge')
    return np.ascontiguousarray(sum(k[i] * p[:, i:i + img.shape[1]] for i in range(2 * r + 1)), np.float32)


def process(up, src, sigma):
    im = np.asarray(Image.open(src).convert('RGBA'), np.float32) / 255.0
    a = im[..., 3]
    rgb = blur(fill_transparent(im[..., :3], a), sigma)
    wy, wx = tiles(im, 0), tiles(im, 1)
    o = up.up(rgb, wy, wx, 1.0)
    if a.min() >= 0.999:
        oa = np.ones(o.shape[:2], np.float32)
    else:
        oa = up.up(np.repeat(blur(a[..., None], sigma), 3, 2), wy, wx, 1.0).mean(2)
        if a.max() <= 0.001:
            oa[:] = 0
    return o, oa


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('src')
    ap.add_argument('out')
    ap.add_argument('--model')
    ap.add_argument('--bank', default='SELECT')
    ap.add_argument('--only', help='text file of names (with or without .png), one per line')
    ap.add_argument('--sigma', type=float, default=0.8)
    ap.add_argument('--threshold', type=float, default=0.035)
    ap.add_argument('--min', type=int, default=64, help='skip textures smaller than this on either side')
    ap.add_argument('--list', action='store_true')
    ap.add_argument('--preview', action='store_true', help='write normal 0..255 alpha (for viewing, not for the game)')
    ap.add_argument('--half', action='store_true')
    a = ap.parse_args()
    if a.only:
        names = [l.strip() for l in open(a.only) if l.strip()]
        names = [n if n.endswith('.png') else n + '.png' for n in names]
    else:
        names = []
        rows = [l.split('\t') for l in open(os.path.join(a.src, 'manifest.tsv'), encoding='utf-8').read().splitlines()[1:]]
        for r in rows:   # key, w, h, format, uses, banks
            banks = [b.split('/') for b in r[5].split(',')]
            if r[3] in ('42', '30') and min(int(r[1]), int(r[2])) >= a.min and any(a.bank in b for b in banks):
                im = np.asarray(Image.open(os.path.join(a.src, r[0] + '.png')).convert('RGBA'), np.float32) / 255.0
                m = measure(im)
                if a.list:
                    print('%s\t%sx%s\t%.3f%s' % (r[0], r[1], r[2], m, '' if m >= a.threshold else '\tskip'))
                if m >= a.threshold:
                    names.append(r[0] + '.png')
    print('%d textures' % len(names), flush=True)
    if a.list or not names:
        return
    if not a.model:
        sys.exit('--model is needed')
    os.makedirs(a.out, exist_ok=True)
    up = Upscaler(a.model, a.half)
    t0 = time.time()
    for n in names:
        o, oa = process(up, os.path.join(a.src, n), a.sigma)
        save(o, oa, os.path.join(a.out, n), a.preview)
    print('done: %d written, %.0f s' % (len(names), time.time() - t0))


if __name__ == '__main__':
    main()
