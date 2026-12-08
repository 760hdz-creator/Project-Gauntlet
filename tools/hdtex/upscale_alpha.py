"""4x upscale of the 4-bit alpha textures (format 0x92: fonts, name labels, masks) for the HD pack.

    python tools/hdtex/upscale_alpha.py out/hdsrc out/hdpack [--banks STATIC,SELECT] [--preview] [--gain 3.5] [--blur 1.6]

These textures are white with an alpha shape, so no AI model is used (models mangle small lettering): the alpha is
resized with Lanczos, and textures with hard edges (glyphs) get their edge ramp tightened again so the result stays
crisp. Soft textures (glows, dissolve masks) are only resized. Lightmap atlases (LEVELS banks) are left out: their
charts are packed edge to edge and a wider filter would bleed between them.
Output alpha is in GS scale (0x80 = opaque) like the rest of the pack; --preview writes normal alpha instead.
"""
import argparse
import os
import sys

import numpy as np
from PIL import Image

TOP = 239 / 255.0   # the game's alpha ramp ends at 0xEF


def gauss(x, sigma):
    """Separable Gaussian blur of a float image, edges repeated."""
    r = max(1, int(sigma * 3 + 0.5))
    k = np.exp(-0.5 * (np.arange(-r, r + 1) / sigma) ** 2).astype(np.float32)
    k /= k.sum()
    for ax in (0, 1):
        pad = [(0, 0), (0, 0)]
        pad[ax] = (r, r)
        x = np.apply_along_axis(lambda v: np.convolve(v, k, 'valid'), ax, np.pad(x, pad, mode='edge'))
    return x.astype(np.float32)


def upscale(a, gain, blur=1.6, scale=4):
    """a: float alpha (h, w) in 0..1. Returns (h*scale, w*scale)."""
    pad = 4
    p = np.pad(a, pad, mode='constant')
    im = Image.fromarray(p.astype(np.float32), 'F')
    big = np.asarray(im.resize((p.shape[1] * scale, p.shape[0] * scale), Image.LANCZOS), np.float32)
    big = big[pad * scale:-pad * scale, pad * scale:-pad * scale]
    shaped = a[a > 0]
    hard = shaped.size and (shaped >= 0.8 * TOP).mean() > 0.6   # mostly solid: lettering, not a glow
    if hard:
        # a small blur first rounds the pixel stairs of the source, then the ramp is tightened around its middle
        big = gauss(big, blur)
        big = (big / TOP - 0.5) * gain + 0.5
        big = np.clip(big, 0, 1)
        big = big * big * (3 - 2 * big) * TOP                    # smooth the ends of the ramp
    return np.clip(big, 0, TOP), bool(hard)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('src')
    ap.add_argument('out')
    ap.add_argument('--banks', default='STATIC,SELECT', help='bank name prefixes to take (comma separated)')
    ap.add_argument('--gain', type=float, default=3.5)
    ap.add_argument('--blur', type=float, default=1.6, help='blur radius in output pixels before the edge is tightened')
    ap.add_argument('--preview', action='store_true')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    pre = tuple(b.upper() for b in a.banks.split(','))
    n = nh = 0
    for line in open(os.path.join(a.src, 'manifest.tsv'), encoding='utf-8').read().splitlines()[1:]:
        key, w, h, fmt, uses, banks = line.split('\t')
        if fmt != '92' or not any(b.upper().startswith(pre) for b in banks.split(',')):
            continue
        al = np.asarray(Image.open(os.path.join(a.src, key + '.png')).convert('RGBA'), np.float32)[..., 3] / 255.0
        big, hard = upscale(al, a.gain, a.blur)
        out = np.full(big.shape + (4,), 255, np.uint8)
        out[..., 3] = np.round(big * 255) if a.preview else np.minimum(np.round(big * 128), 128)
        tmp = os.path.join(a.out, key + '.tmp')
        Image.fromarray(out, 'RGBA').save(tmp, 'PNG')
        os.replace(tmp, os.path.join(a.out, key + '.png'))
        n += 1
        nh += hard
    print('done: %d alpha textures written (%d with hard edges)' % (n, nh))


if __name__ == '__main__':
    sys.exit(main())
