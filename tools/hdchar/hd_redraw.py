"""Paint detailed reference views from the original model's views (bl_refviews.py) for the HD reconstruction.

    <gt-hd venv python> tools/hdchar/hd_redraw.py <views folder> <out folder> --prompt "..." [--strength 0.55] [--cn 0.6]
                        [--seed 1] [--size 1024] [--ref <portrait.png> --ref-scale 0.5]

SDXL img2img with the tile ControlNet (same models as tools/hdtex/redraw.py): the original view is the start image
and the layout lock, so pose, proportions, costume layout and colours stay; surface detail is painted new. That
new detail is NOT from the game: it is an interpretation and is listed as such in the character's notes.
--ref gives a reference picture (the new roster portrait) to IP-Adapter SDXL "plus vit-h": face, hair, gear and
palette follow the portrait, the tile ControlNet still keeps the layout of the original view. A magenta portrait
background is made white and the picture is padded to a square (the image encoder sees 224 x 224).
The silhouette is the original one with its facet corners rounded (blur + threshold).
"""
import argparse
import os

import numpy as np
import torch
from PIL import Image, ImageFilter

NEG = ('blurry, lowres, pixelated, mosaic, blocky, low poly, faceted, jpeg artifacts, cartoon outline, text, watermark, '
       'frame, extra limbs, deformed hands, harsh shadows, dark shadows, dramatic lighting, background scenery')
VIEW_WORDS = {'front': 'front view', 'back': 'back view, seen from behind', 'left': 'side view, profile',
              'right': 'side view, profile'}


def load():
    from diffusers import AutoencoderKL, ControlNetModel, StableDiffusionXLControlNetImg2ImgPipeline
    cn = ControlNetModel.from_pretrained('xinsir/controlnet-tile-sdxl-1.0', torch_dtype=torch.float16)
    vae = AutoencoderKL.from_pretrained('madebyollin/sdxl-vae-fp16-fix', torch_dtype=torch.float16)
    pipe = StableDiffusionXLControlNetImg2ImgPipeline.from_pretrained(
        'stabilityai/stable-diffusion-xl-base-1.0', controlnet=cn, vae=vae, torch_dtype=torch.float16, variant='fp16')
    pipe.set_progress_bar_config(disable=True)
    return pipe.to('cuda')


def load_ref(path, crop):
    im = Image.open(path).convert('RGB')
    px = np.asarray(im).astype(np.int16)
    key = (px[..., 0] > 170) & (px[..., 2] > 170) & (px[..., 1] < 110)   # magenta background of the portraits
    px[key] = 255
    im = Image.fromarray(px.astype(np.uint8), 'RGB')
    if crop:
        l, t, r, b = (float(v) for v in crop.split(','))
        im = im.crop((int(l * im.width), int(t * im.height), int(r * im.width), int(b * im.height)))
    side = max(im.size)
    sq = Image.new('RGB', (side, side), (255, 255, 255))
    sq.paste(im, ((side - im.width) // 2, (side - im.height) // 2))
    return sq


def smooth_alpha(a, radius):
    b = a.filter(ImageFilter.GaussianBlur(radius))
    b = b.point(lambda v: 255 if v > 118 else 0)
    return b.filter(ImageFilter.GaussianBlur(1.2))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('src')
    ap.add_argument('out')
    ap.add_argument('--prompt', required=True)
    ap.add_argument('--strength', type=float, default=0.55)
    ap.add_argument('--cn', type=float, default=0.6)
    ap.add_argument('--blur', type=float, default=3.0, help='blur of the start/control image (hides the texel grid)')
    ap.add_argument('--seed', type=int, default=1)
    ap.add_argument('--size', type=int, default=1024)
    ap.add_argument('--steps', type=int, default=30)
    ap.add_argument('--cfg', type=float, default=6.0)
    ap.add_argument('--views', default='front,left,back,right')
    ap.add_argument('--neg', default='', help='extra negative prompt (things the painter must not add)')
    ap.add_argument('--correct', type=float, default=0.0,
                    help='0..1: pull the large-scale colours back to the original view (keeps the palette, removes '
                         'costume pieces the painter invented)')
    ap.add_argument('--part', action='store_true', help='the views show one part (cloth, boot), not a whole figure')
    ap.add_argument('--ref', default='', help='reference picture (portrait) for IP-Adapter: look follows it')
    ap.add_argument('--ref-scale', type=float, default=0.5, help='0..1: how much the reference picture steers')
    ap.add_argument('--ref-crop', default='', help='l,t,r,b in 0..1: part of the reference picture to use')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    pipe = load()
    extra = {}
    if a.ref:
        pipe.load_ip_adapter('h94/IP-Adapter', subfolder='sdxl_models',
                             weight_name='ip-adapter-plus_sdxl_vit-h.safetensors',
                             image_encoder_folder='models/image_encoder')
        pipe.image_encoder.to('cuda', torch.float16)
        pipe.set_ip_adapter_scale(a.ref_scale)
        ref = load_ref(a.ref, a.ref_crop)
        ref.save(os.path.join(a.out, '_ref.png'))
        extra['ip_adapter_image'] = ref
    for view in a.views.split(','):
        src = Image.open(os.path.join(a.src, view + '.png')).convert('RGBA').resize((a.size, a.size), Image.LANCZOS)
        alpha = smooth_alpha(src.getchannel('A'), a.size / 170)
        bg = Image.new('RGBA', src.size, (255, 255, 255, 255))
        bg.alpha_composite(src)
        start = bg.convert('RGB').filter(ImageFilter.GaussianBlur(a.blur))
        g = torch.Generator('cuda').manual_seed(a.seed)
        prompt = '%s, %s, %splain white background, soft even studio lighting' % (
            a.prompt, VIEW_WORDS[view], '' if a.part else 'full body, standing, ')
        img = pipe(prompt=prompt, negative_prompt=NEG + (', ' + a.neg if a.neg else ''), image=start, control_image=start, strength=a.strength,
                   controlnet_conditioning_scale=a.cn, num_inference_steps=a.steps, guidance_scale=a.cfg,
                   generator=g, **extra).images[0]
        img.save(os.path.join(a.out, view + '_raw.png'))
        if a.correct > 0:
            sig = a.size / 48.0
            src_rgb = np.asarray(bg.convert('RGB').filter(ImageFilter.GaussianBlur(sig))).astype(np.float32)
            low = np.asarray(img.filter(ImageFilter.GaussianBlur(sig))).astype(np.float32)
            fixed = np.asarray(img).astype(np.float32) + a.correct * (src_rgb - low)
            img = Image.fromarray(np.clip(fixed, 0, 255).astype(np.uint8), 'RGB')
        out = img.convert('RGBA')
        out.putalpha(alpha)
        out.save(os.path.join(a.out, view + '.png'))
        print(view, 'done', flush=True)
    sheet = Image.new('RGB', (a.size * 2, a.size // 2 * 2), (90, 90, 100))
    half = a.size // 2
    for i, view in enumerate(a.views.split(',')):
        for row, d in enumerate((a.src, a.out)):
            im = Image.open(os.path.join(d, view + '.png')).convert('RGBA').resize((half, half), Image.LANCZOS)
            sheet.paste(im, (i * half, row * half), im)
    sheet.save(os.path.join(a.out, 'sheet.png'))


if __name__ == '__main__':
    main()
