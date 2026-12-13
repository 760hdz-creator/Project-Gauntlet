#!/usr/bin/env python3
"""Colours back after a strong redraw (redraw.py --correct 0 makes pictures paler).

    python tools/hdtex/tone_back.py <redraw folder> <4x pack folder> <out folder> --only names.txt [--blur 20] [--amount 0.85]

For every texture of names.txt (first column): result = redraw + amount * (blur(pack picture, enlarged to the redraw's
size) - blur(redraw)). Only the soft colour and brightness of the pack picture come back; the redrawn detail stays and
the dither grain of the source does not return (the blur is far wider than a texel). Alpha is kept.
"""
import argparse
import os

import numpy as np
from PIL import Image, ImageFilter

ap = argparse.ArgumentParser()
ap.add_argument('src'); ap.add_argument('pack'); ap.add_argument('out'); ap.add_argument('--only', required=True)
ap.add_argument('--blur', type=float, default=20); ap.add_argument('--amount', type=float, default=0.85)
a = ap.parse_args()
os.makedirs(a.out, exist_ok=True)
n = 0
for line in open(a.only, encoding='utf-8'):
    k = line.split('\t')[0].strip()
    if not k:
        continue
    r = Image.open(os.path.join(a.src, k + '.png')).convert('RGBA')
    p = Image.open(os.path.join(a.pack, k + '.png')).convert('RGB').resize(r.size, Image.LANCZOS)
    lo = lambda im: np.asarray(im.filter(ImageFilter.GaussianBlur(a.blur)), np.float32)
    o = np.asarray(r, np.float32).copy()
    o[..., :3] = np.clip(o[..., :3] + a.amount * (lo(p) - lo(r.convert('RGB'))), 0, 255)
    Image.fromarray(o.astype(np.uint8), 'RGBA').save(os.path.join(a.out, k + '.png'))
    n += 1
print('%d written' % n)
