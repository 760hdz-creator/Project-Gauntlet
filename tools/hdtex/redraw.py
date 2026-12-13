"""Generative redraw of textures the 4x model handles badly (posterized faces, low-colour art) for the HD pack.

    python tools/hdtex/redraw.py out/hdsrc out/hdpack --only names.txt [--strength 0.45] [--cn 0.9] [--blur 0] [--correct 1] [--prompt "..."]
                                 [--preview] [--force]

SDXL img2img with the tile ControlNet: the source texture (Lanczos-enlarged) is both the start image and the control
image, so the layout stays and only detail is redrawn. Models (Hugging Face cache):
    stabilityai/stable-diffusion-xl-base-1.0 (CreativeML Open RAIL++-M), xinsir/controlnet-tile-sdxl-1.0 (Apache-2.0),
    madebyollin/sdxl-vae-fp16-fix (MIT).
The work size is about 1024 px on the long side (multiples of 64); the result is reduced to 4x the source, corrected so
that its box-filtered average equals the source texels (same rule as upscale.py), and gets the alpha of upscale.py's
rule (Lanczos here, no model). Output alpha is in pack scale (0x80 = opaque) unless --preview.
"""
import argparse
import os
import sys
import time

import numpy as np
import torch
import torch.nn.functional as F
from PIL import Image, ImageFilter

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from upscale import fill_transparent, tiles   # noqa: E402

PROMPT = 'highly detailed hand-painted fantasy game texture, fine brushwork, sharp focus, intricate detail'
NEG = 'blurry, lowres, pixelated, jpeg artifacts, cartoon outline, line art, text, watermark, frame, border'


def load():
    from diffusers import AutoencoderKL, ControlNetModel, StableDiffusionXLControlNetImg2ImgPipeline
    cn = ControlNetModel.from_pretrained('xinsir/controlnet-tile-sdxl-1.0', torch_dtype=torch.float16)
    vae = AutoencoderKL.from_pretrained('madebyollin/sdxl-vae-fp16-fix', torch_dtype=torch.float16)
    pipe = StableDiffusionXLControlNetImg2ImgPipeline.from_pretrained(
        'stabilityai/stable-diffusion-xl-base-1.0', controlnet=cn, vae=vae, torch_dtype=torch.float16, variant='fp16')
    pipe.set_progress_bar_config(disable=True)
    return pipe.to('cuda')


def work_size(w, h, long_side=1024):
    k = long_side / max(w, h)
    return max(64, int(round(w * k / 64)) * 64), max(64, int(round(h * k / 64)) * 64)


def correct(o, src, wrap_y, wrap_x, amount=1.0, s=4):
    """Low-frequency correction: the box-filtered result must equal the source texels."""
    h, w = src.shape[:2]
    d = src - o.reshape(h, s, w, s, 3).mean((1, 3))
    d = np.pad(d, ((4, 4), (0, 0), (0, 0)), 'wrap' if wrap_y else 'edge')
    d = np.pad(d, ((0, 0), (4, 4), (0, 0)), 'wrap' if wrap_x else 'edge')
    du = F.interpolate(torch.from_numpy(d).permute(2, 0, 1)[None], scale_factor=s, mode='bicubic', align_corners=False)
    return np.clip(o + amount * du[0].permute(1, 2, 0).numpy()[4 * s:-4 * s, 4 * s:-4 * s], 0, 1)


def seam_blend(o, axis, n, p):
    """o: generated picture (4x) with p source texels of wrap padding on both ends of axis around n texels.
    Returns the middle n texels with the wrap seam cross-faded, so the texture still repeats without a line: each edge
    is mixed with the padding that the model drew next to the opposite edge (the same texels, seen from outside)."""
    x = np.moveaxis(o, axis, 0)
    P, N = p * 4, n * 4
    c = x[P:P + N].copy()
    k = max(P // 2, 1)
    wgt = (0.5 * (1.0 - np.arange(k) / k)).reshape((k,) + (1,) * (c.ndim - 1))
    lead, tail = x[P + N:P + N + k], x[P - k:P][::-1]          # drawn after the end / before the start
    c[:k] = c[:k] * (1 - wgt) + lead * wgt
    c[N - k:] = c[N - k:] * (1 - wgt[::-1]) + tail[::-1] * wgt[::-1]
    return np.moveaxis(c, 0, axis)


def redraw(pipe, src, a, prompt):
    im = np.asarray(Image.open(src).convert('RGBA'), np.float32) / 255.0
    rgb, al = fill_transparent(im[..., :3], im[..., 3]), im[..., 3]
    h, w = rgb.shape[:2]
    wy, wx = tiles(im, 0), tiles(im, 1)
    S = a.scale                                                 # output size: S times the source
    py, px = (h // 4 if wy and a.seamless and S == 4 else 0), (w // 4 if wx and a.seamless and S == 4 else 0)
    big = np.pad(rgb, ((py, py), (px, px), (0, 0)), 'wrap')     # repeating textures: drawn with their neighbours
    H, W = big.shape[:2]
    ww, wh = work_size(W * 4 if a.base else W, H * 4 if a.base else H, a.long)
    bp = os.path.join(a.base, os.path.basename(src)) if a.base else ''
    if bp and os.path.exists(bp):   # start from the 4x model's result: its detail is kept and built on
        b4 = np.asarray(Image.open(bp).convert('RGB').resize((w * 4, h * 4), Image.LANCZOS), np.float32) / 255.0
        b4 = np.pad(b4, ((py * 4, py * 4), (px * 4, px * 4), (0, 0)), 'wrap')
        start = Image.fromarray((b4 * 255).astype(np.uint8)).resize((ww, wh), Image.LANCZOS)
    else:
        start = Image.fromarray((big * 255).astype(np.uint8)).resize((ww, wh), Image.LANCZOS)
    if a.blur > 0:   # hides the source's pixel stairs and colour bands from the model
        start = start.filter(ImageFilter.GaussianBlur(a.blur))
    g = torch.Generator('cuda').manual_seed(a.seed)
    out = pipe(prompt=prompt, negative_prompt=NEG, image=start, control_image=start, strength=a.strength,
               controlnet_conditioning_scale=a.cn, num_inference_steps=a.steps, guidance_scale=a.cfg, generator=g).images[0]
    o = np.asarray(out.resize((W * S, H * S), Image.LANCZOS), np.float32) / 255.0
    if py: o = seam_blend(o, 0, h, py)
    if px: o = seam_blend(o, 1, w, px)
    o = correct(o, rgb, wy, wx, a.correct, S)
    oa = np.asarray(Image.fromarray((al * 255).astype(np.uint8)).resize((w * S, h * S), Image.LANCZOS), np.float32) / 255.0
    if bp and os.path.exists(bp):   # cutouts: the 4x layer's alpha is sharper than a resize of the small one
        b = np.asarray(Image.open(bp).convert('RGBA').resize((w * S, h * S), Image.LANCZOS), np.float32)
        o = np.where(oa[..., None] < 0.1, b[..., :3] / 255.0, o)   # no redrawn colour where the source had nothing
        oa = np.minimum(b[..., 3] / 128.0, 1.0)
    return o, oa


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('src')
    ap.add_argument('out')
    ap.add_argument('--only', required=True, help='text file, one texture per line: name, or name<TAB>prompt')
    ap.add_argument('--prompt', default=PROMPT)
    ap.add_argument('--strength', type=float, default=0.45, help='how much is redrawn (0 = nothing, 1 = everything)')
    ap.add_argument('--cn', type=float, default=0.9, help='tile ControlNet weight (layout lock)')
    ap.add_argument('--blur', type=float, default=0.0, help='blur of the start/control image, in work pixels')
    ap.add_argument('--correct', type=float, default=1.0, help='colour correction to the source texels, 0 = off')
    ap.add_argument('--base', default='', help='folder of 4x results (upscale.py) to start from instead of the source')
    ap.add_argument('--long', type=int, default=1024, help='work size, long side')
    ap.add_argument('--scale', type=int, default=4, help='output size as a multiple of the source (8 with --long 2048: large paintings; not seamless)')
    ap.add_argument('--seamless', type=int, default=1, help='1: textures that repeat are drawn with wrap padding and stay seamless')
    ap.add_argument('--steps', type=int, default=24)
    ap.add_argument('--cfg', type=float, default=5.0)
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--preview', action='store_true', help='write normal 0..255 alpha (for viewing, not for the game)')
    ap.add_argument('--force', action='store_true', help='overwrite files that exist in the output folder')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    names, prompts = [], {}
    for l in open(a.only, encoding='utf-8'):   # 'name' or 'name<TAB>prompt for this texture'
        n, _, pr = l.strip().partition('	')
        if n:
            n = n if n.endswith('.png') else n + '.png'
            names.append(n)
            prompts[n] = pr.strip()
    pipe = load()
    t0 = time.time()
    done = 0
    for n in names:
        dst = os.path.join(a.out, n)
        if os.path.exists(dst) and not a.force:
            continue
        o, oa = redraw(pipe, os.path.join(a.src, n), a, prompts[n] or a.prompt)
        al = oa * 255.0 if a.preview else np.minimum(np.round(oa * 128.0), 128.0)
        Image.fromarray(np.dstack((np.round(o * 255.0), al)).astype(np.uint8), 'RGBA').save(dst + '.tmp', 'PNG')
        os.replace(dst + '.tmp', dst)
        done += 1
        if done % 20 == 0:
            print('%d / %d  %.1f s each' % (done, len(names), (time.time() - t0) / done), flush=True)
    print('done: %d written, %.0f s' % (done, time.time() - t0))


if __name__ == '__main__':
    sys.exit(main())
