"""same_head.py <src folder> <out folder> <list>  - give the colour variants of a select figure the head of one of them.

The colour variants of a figure are separate paintings, moved a few texels against each other, and the redraw
gave each its own face (the red Falconess lost her falcon helmet, three Hyenas got a bear's head). This pastes an
ellipse around the head of the good variant into the others, with a soft edge, at each variant's own offset.

List lines (tab separated, # = comment):  good key, cx, cy, rx, ry (pixels in the pack picture), then the other keys.
The offset of each variant is measured on the original textures (--orig, default out/hdsrc) around the head.
"""
import sys, os, argparse
import numpy as np
from PIL import Image, ImageDraw, ImageFilter

def lum(im):
    a = np.asarray(im.convert('RGBA')).astype(np.float32)
    return (a[..., 0] * 0.3 + a[..., 1] * 0.59 + a[..., 2] * 0.11) * (a[..., 3] / 255.0)

def offset(orig, good, other, box, reach=5):
    """texels (dx, dy) by which `other` is moved against `good`, from the best match of the head box"""
    g, o = lum(Image.open(os.path.join(orig, good + '.png'))), lum(Image.open(os.path.join(orig, other + '.png')))
    x0, y0, x1, y1 = box
    ref = g[y0:y1, x0:x1]
    best = (1e30, 0, 0)
    for dy in range(-reach, reach + 1):
        for dx in range(-reach, reach + 1):
            ya, yb, xa, xb = y0 + dy, y1 + dy, x0 + dx, x1 + dx
            if ya < 0 or xa < 0 or yb > o.shape[0] or xb > o.shape[1]: continue
            e = float(np.mean((o[ya:yb, xa:xb] - ref) ** 2))
            if e < best[0]: best = (e, dx, dy)
    return best[1], best[2]

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('src'); ap.add_argument('out'); ap.add_argument('list')
    ap.add_argument('--orig', default='out/hdsrc'); ap.add_argument('--edge', type=float, default=28)
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    for line in open(a.list, encoding='utf-8'):
        f = line.rstrip('\n').split('\t')
        if len(f) < 6 or f[0].startswith('#'): continue
        good, cx, cy, rx, ry, others = f[0], int(f[1]), int(f[2]), int(f[3]), int(f[4]), f[5:]
        G = Image.open(os.path.join(a.src, good + '.png')).convert('RGBA')
        ow = Image.open(os.path.join(a.orig, good + '.png')).size[0]
        s = G.size[0] // ow                                        # pack pixels per texel
        box = ((cx - rx) // s, (cy - ry) // s, (cx + rx) // s + 1, (cy + ry) // s + 1)
        for k in others:
            dx, dy = offset(a.orig, good, k, box)
            O = Image.open(os.path.join(a.src, k + '.png')).convert('RGBA')
            m = Image.new('L', O.size, 0)
            ImageDraw.Draw(m).ellipse((cx - rx + dx * s, cy - ry + dy * s, cx + rx + dx * s, cy + ry + dy * s), fill=255)
            m = m.filter(ImageFilter.GaussianBlur(a.edge))
            moved = Image.new('RGBA', O.size, (0, 0, 0, 0)); moved.paste(G, (dx * s, dy * s))
            res = Image.composite(moved, O, m)
            res.save(os.path.join(a.out, k + '.png'))
            print(f'{k}: head of {good[:8]} at offset {dx},{dy} texels')

if __name__ == '__main__':
    main()
