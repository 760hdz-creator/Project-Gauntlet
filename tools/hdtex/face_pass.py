#!/usr/bin/env python3
"""Second pass over the faces of large paintings (character select figures) after redraw.py.

    python tools/hdtex/face_pass.py <in folder> <out folder> --only faces.txt [--strength 0.6] [--cn 0.45] [--start <folder>] [--sheet s.png]

A face is some 200 px of a 1024 x 2048 figure, too small for the model to draw well in one go. Here a square around
the face is cut out, enlarged to 1024 x 1024, redrawn with a prompt for that face (SDXL img2img + tile ControlNet, the
models of redraw.py), reduced again and laid back with a soft round edge. The soft colour of the old square is kept
(the tone_back.py rule), alpha is not touched.
faces.txt, tab separated: <texture name> <centre x> <centre y> <square size> <prompt>   (pixels of the input picture)
"""
import argparse
import os
import sys

import numpy as np
import torch
from PIL import Image, ImageDraw, ImageFilter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from redraw import load, NEG   # noqa: E402

NEG_FACE = NEG + ', ugly, deformed face, asymmetric eyes, extra eyes, crossed eyes, bad teeth'


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('src'); ap.add_argument('out'); ap.add_argument('--only', required=True)
    ap.add_argument('--strength', type=float, default=0.6); ap.add_argument('--cn', type=float, default=0.45)
    ap.add_argument('--cfg', type=float, default=6.5); ap.add_argument('--steps', type=int, default=30)
    ap.add_argument('--start', default='', help='folder whose picture of the same name (any size) is the start of the redraw instead of the input (e.g. the 4x pack: the first shapes)')
    ap.add_argument('--tone', type=float, default=0.85, help='how much of the old soft colour is kept (lower: the new skin and hair colour stays)')
    ap.add_argument('--neg', default='', help='more words for the negative prompt')
    ap.add_argument('--seed', type=int, default=1); ap.add_argument('--sheet', default='', help='before / after picture of the squares')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    rows = [l.rstrip('\n').split('\t') for l in open(a.only, encoding='utf-8') if l.strip() and not l.startswith('#')]
    pipe = load()
    pairs = []
    for k, cx, cy, sz, prompt in rows:
        cx, cy, sz = int(cx), int(cy), int(sz)
        im = Image.open(os.path.join(a.src, k + '.png')).convert('RGBA')
        box = (cx - sz // 2, cy - sz // 2, cx + sz // 2, cy + sz // 2)
        old = im.convert('RGB').crop(box)
        first = Image.open(os.path.join(a.start, k + '.png')).convert('RGB').resize(im.size, Image.LANCZOS).crop(box) if a.start else old
        start = first.resize((1024, 1024), Image.LANCZOS)
        g = torch.Generator('cuda').manual_seed(a.seed)
        new = pipe(prompt=prompt, negative_prompt=NEG_FACE + (', ' + a.neg if a.neg else ''), image=start, control_image=start, strength=a.strength,
                   controlnet_conditioning_scale=a.cn, num_inference_steps=a.steps, guidance_scale=a.cfg,
                   generator=g).images[0].resize((sz, sz), Image.LANCZOS)
        lo = lambda p: np.asarray(p.filter(ImageFilter.GaussianBlur(sz / 16)), np.float32)
        n = np.clip(np.asarray(new, np.float32) + a.tone * (lo(old) - lo(new)), 0, 255)
        new = Image.fromarray(n.astype(np.uint8))
        mask = Image.new('L', (sz, sz), 0)
        r = int(sz * 0.40)
        ImageDraw.Draw(mask).ellipse((sz // 2 - r, sz // 2 - r, sz // 2 + r, sz // 2 + r), fill=255)
        mask = mask.filter(ImageFilter.GaussianBlur(sz / 14))
        rgb = im.convert('RGB')
        rgb.paste(Image.composite(new, old, mask), box[:2])
        o = rgb.convert('RGBA')
        o.putalpha(im.split()[3])
        o.save(os.path.join(a.out, k + '.png'))
        pairs.append((old, rgb.crop(box)))
        print(k, 'done', flush=True)
    if a.sheet:
        s = Image.new('RGB', (len(pairs) * 260, 520))
        for i, (b, c) in enumerate(pairs):
            s.paste(b.resize((256, 256), Image.LANCZOS), (i * 260, 0)); s.paste(c.resize((256, 256), Image.LANCZOS), (i * 260, 260))
        s.save(a.sheet)


if __name__ == '__main__':
    main()
