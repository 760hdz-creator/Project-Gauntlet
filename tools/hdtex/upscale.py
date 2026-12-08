#!/usr/bin/env python3
"""Upscale the textures of tools/hdtex/extract.py 4x with a super-resolution model, into an HD pack folder the
game loads (GT_HDTEX=<folder>, same file names).

    python tools/hdtex/upscale.py out/hdsrc out/hdpack --model <file.safetensors|.pth> [--only names.txt] [--preview]

Needs torch (CUDA), spandrel, numpy, Pillow. Resumable: files already in the output are skipped.

Per texture:
  - colour under transparent texels is filled from the nearest visible texels (no dark or key-colour fringe);
  - each axis is padded by wrapping when the texture tiles on it (the seam is as smooth as its inside), else by
    repeating the edge, so tiles stay seamless and non-tiling images get no bleed from the opposite edge;
  - the model output is corrected so that it averages back to the original texels (no colour or brightness drift);
  - alpha is upscaled by the same model as a grey image; fully opaque textures stay opaque.
Output alpha is in the pack's PS2 scale (0x80 = opaque, as the loader expects) unless --preview (0..255).
"""
import argparse
import os
import sys
import time

import numpy as np
import torch
import torch.nn.functional as F
from PIL import Image
from spandrel import ModelLoader

PAD = 16


def fill_transparent(rgb, a):
    """Push visible colour into transparent texels (repeated 3x3 dilation), so the model sees no colour edge there."""
    vis = (a > 0.02).astype(np.float32)
    if vis.all() or not vis.any():
        return rgb
    col = rgb * vis[..., None]
    w = vis.copy()
    for _ in range(max(rgb.shape[0], rgb.shape[1])):
        if w.min() > 0:
            break
        cs = np.zeros_like(col)
        ws = np.zeros_like(w)
        for dy in (-1, 0, 1):
            for dx in (-1, 0, 1):
                cs += np.roll(np.roll(col, dy, 0), dx, 1)
                ws += np.roll(np.roll(w, dy, 0), dx, 1)
        new = (w == 0) & (ws > 0)
        col[new] = cs[new] / ws[new][:, None]
        w[new] = 1
    return col


def tiles(img, axis):
    """True when the wrap seam on this axis is about as smooth as the neighbouring rows / columns."""
    x = np.moveaxis(img, axis, 0)
    if x.shape[0] < 8:
        return True
    seam = np.abs(x[0] - x[-1]).mean()
    inner = 0.5 * (np.abs(x[0] - x[1]).mean() + np.abs(x[-1] - x[-2]).mean())
    return seam <= inner * 2.0 + 0.012


def pad(img, wrap_y, wrap_x):
    img = np.pad(img, ((PAD, PAD), (0, 0), (0, 0)), 'wrap' if wrap_y else 'edge')
    return np.pad(img, ((0, 0), (PAD, PAD), (0, 0)), 'wrap' if wrap_x else 'edge')


class Upscaler:
    def __init__(self, path, half=False):
        self.m = ModelLoader().load_from_file(path)
        self.scale = self.m.scale
        self.m.cuda().eval()
        self.half = half and self.m.supports_half
        if self.half:
            self.m.half()

    @torch.inference_mode()
    def run(self, img):
        """img: float32 HxWx3 0..1 -> float32 (H*s)x(W*s)x3."""
        t = torch.from_numpy(np.ascontiguousarray(img)).permute(2, 0, 1)[None].cuda()
        t = t.half() if self.half else t.float()
        o = self.m(t).float().clamp(0, 1)
        return o[0].permute(1, 2, 0).cpu().numpy()

    def up(self, img, wrap_y, wrap_x, strength):
        s = self.scale
        o = self.run(pad(img, wrap_y, wrap_x))[PAD * s:-PAD * s, PAD * s:-PAD * s]
        if strength > 0:
            # low-frequency correction: the box-filtered result must equal the source texels
            h, w = img.shape[:2]
            d = img - o.reshape(h, s, w, s, 3).mean((1, 3))
            dt = torch.from_numpy(pad(d, wrap_y, wrap_x)).permute(2, 0, 1)[None]
            du = F.interpolate(dt, scale_factor=s, mode='bicubic', align_corners=False)[0].permute(1, 2, 0).numpy()
            o = np.clip(o + strength * du[PAD * s:-PAD * s, PAD * s:-PAD * s], 0, 1)
        return o


def process(up, src, strength):
    im = np.asarray(Image.open(src).convert('RGBA'), np.float32) / 255.0
    rgb, a = im[..., :3], im[..., 3]
    opaque = a.min() >= 0.999
    rgb = fill_transparent(rgb, a)
    wy, wx = tiles(im, 0), tiles(im, 1)
    o = up.up(rgb, wy, wx, strength)
    if opaque:
        oa = np.ones(o.shape[:2], np.float32)
    else:
        oa = up.up(np.repeat(a[..., None], 3, 2), wy, wx, 1.0).mean(2)
        if a.max() <= 0.001:
            oa[:] = 0
    return o, oa


def save(o, oa, dst, preview):
    al = oa * 255.0 if preview else np.minimum(np.round(oa * 128.0), 128.0)   # pack alpha: 0x80 = opaque
    out = np.dstack((np.round(o * 255.0), al)).astype(np.uint8)
    tmp = dst + '.tmp'
    Image.fromarray(out, 'RGBA').save(tmp, 'PNG', compress_level=6)
    os.replace(tmp, dst)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('src')
    ap.add_argument('out')
    ap.add_argument('--model', required=True)
    ap.add_argument('--only', help='text file of names (with or without .png), one per line')
    ap.add_argument('--strength', type=float, default=1.0, help='low-frequency colour correction, 0 = off')
    ap.add_argument('--preview', action='store_true', help='write normal 0..255 alpha (for viewing, not for the game)')
    ap.add_argument('--half', action='store_true')
    ap.add_argument('--min', type=int, default=0, help='skip textures smaller than this on both sides')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    if a.only:
        names = [l.strip() for l in open(a.only) if l.strip()]
        names = [n if n.endswith('.png') else n + '.png' for n in names]
    else:
        names = sorted(f for f in os.listdir(a.src) if f.endswith('.png'))
    up = Upscaler(a.model, a.half)
    t0 = time.time()
    done = skip = 0
    for i, n in enumerate(names):
        dst = os.path.join(a.out, n)
        if os.path.exists(dst):
            skip += 1
            continue
        src = os.path.join(a.src, n)
        if a.min:
            with Image.open(src) as im:
                if max(im.size) < a.min:
                    skip += 1
                    continue
        o, oa = process(up, src, a.strength)
        save(o, oa, dst, a.preview)
        done += 1
        if done % 200 == 0:
            el = time.time() - t0
            left = (len(names) - i - 1) * el / done
            print('%d / %d  %.2f s each, about %.0f min left' % (i + 1, len(names), el / done, left / 60), flush=True)
    print('done: %d written, %d skipped, %.0f s' % (done, skip, time.time() - t0))


if __name__ == '__main__':
    sys.exit(main())
