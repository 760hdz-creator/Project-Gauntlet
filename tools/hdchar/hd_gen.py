"""Reference picture from a text prompt alone (SDXL), for a part the original gives no detail for (a hand: the
original is a box). White background is turned into alpha. The result is interpretation, not original art.

    <gt-hd venv python> tools/hdchar/hd_gen.py <out folder> --prompt "..." [--neg "..."] [--seeds 1,2,3,4] [--size 1024]

Writes seed_<n>.png (RGBA) and sheet.png. Pick one and copy it to front.png for hd_shape.py.
"""
import argparse
import os

import numpy as np
import torch
from PIL import Image, ImageFilter


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out")
    ap.add_argument("--prompt", required=True)
    ap.add_argument("--neg", default="")
    ap.add_argument("--seeds", default="1,2,3,4")
    ap.add_argument("--size", type=int, default=1024)
    ap.add_argument("--steps", type=int, default=30)
    ap.add_argument("--cfg", type=float, default=7.0)
    a = ap.parse_args()
    from diffusers import AutoencoderKL, StableDiffusionXLPipeline
    vae = AutoencoderKL.from_pretrained('madebyollin/sdxl-vae-fp16-fix', torch_dtype=torch.float16)
    pipe = StableDiffusionXLPipeline.from_pretrained('stabilityai/stable-diffusion-xl-base-1.0', vae=vae,
                                                     torch_dtype=torch.float16, variant='fp16').to('cuda')
    os.makedirs(a.out, exist_ok=True)
    seeds = [int(s) for s in a.seeds.split(",")]
    sheet = Image.new("RGB", (512 * len(seeds), 512), (90, 90, 100))
    for k, seed in enumerate(seeds):
        im = pipe(prompt=a.prompt, negative_prompt=a.neg, width=a.size, height=a.size, num_inference_steps=a.steps,
                  guidance_scale=a.cfg, generator=torch.manual_seed(seed)).images[0]
        rgb = np.asarray(im).astype(np.float32) / 255.0
        # background = near-white region connected to the border
        import cv2
        white = (rgb.min(2) > 0.86).astype(np.uint8)
        n, lab = cv2.connectedComponents(white)
        border = np.unique(np.concatenate([lab[0], lab[-1], lab[:, 0], lab[:, -1]]))
        bg = np.isin(lab, border[border > 0])
        alpha = Image.fromarray(((~bg) * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(1.2))
        out = im.convert("RGBA")
        out.putalpha(alpha)
        out.save(os.path.join(a.out, "seed_%d.png" % seed))
        t = out.resize((512, 512))
        sheet.paste(t, (512 * k, 0), t)
        print("done", seed, "object %.0f %%" % (100 * (~bg).mean()), flush=True)
    sheet.save(os.path.join(a.out, "sheet.png"))


if __name__ == "__main__":
    main()
