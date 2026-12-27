"""HD step 1b: enlarge the painted views 4x with a super-resolution model before they are projected.

    <gt-hd venv python> tools/hdchar/hd_upviews.py <views folder> <out folder> --model <file.safetensors|.pth> [--size 4096]

The turnaround sheet gives about 800 pixels of drawing per figure; the texture is 4096. Projected as they are, the
views give a soft texture (each drawn pixel covers some 4 x 4 texels). The model (the one of tools/hdtex/upscale.py)
adds the missing sharpness: edges of straps, hair strands, cloth folds. The alpha (outline) is enlarged with Lanczos.
The result is brought back to the average colour of the source (no colour drift). <name>_raw.png files are enlarged
with Lanczos only (hd_texture.py reads them for the white background test).
"""
import argparse
import os

import numpy as np
import torch
from PIL import Image
from spandrel import ModelLoader


def run_model(model, rgb, tile=512, pad=32):
    h, w = rgb.shape[:2]
    s = model.scale
    out = np.zeros((h * s, w * s, 3), np.float32)
    for y in range(0, h, tile):
        for x in range(0, w, tile):
            y0, x0, y1, x1 = max(0, y - pad), max(0, x - pad), min(h, y + tile + pad), min(w, x + tile + pad)
            t = torch.from_numpy(rgb[y0:y1, x0:x1]).permute(2, 0, 1)[None].float().cuda()
            with torch.no_grad():
                o = model(t)[0].clamp(0, 1).permute(1, 2, 0).float().cpu().numpy()
            ye, xe = min(h, y + tile), min(w, x + tile)
            out[y * s:ye * s, x * s:xe * s] = o[(y - y0) * s:(ye - y0) * s, (x - x0) * s:(xe - x0) * s]
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("views")
    ap.add_argument("out")
    ap.add_argument("--model", required=True)
    ap.add_argument("--size", type=int, default=4096)
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    model = ModelLoader().load_from_file(a.model).cuda().eval()
    for f in sorted(os.listdir(a.views)):
        if not f.lower().endswith(".png"):
            continue
        img = Image.open(os.path.join(a.views, f)).convert("RGBA")
        if f.endswith("_raw.png"):
            img.resize((a.size, a.size), Image.LANCZOS).save(os.path.join(a.out, f))
            continue
        src = np.asarray(img).astype(np.float32) / 255.0
        up = run_model(model, np.ascontiguousarray(src[:, :, :3]))
        big = Image.fromarray((up * 255 + 0.5).astype(np.uint8), "RGB").resize((a.size, a.size), Image.LANCZOS)
        up = np.asarray(big).astype(np.float32) / 255.0
        # back to the source's average colour: difference of the two at source scale, enlarged smoothly
        low = np.asarray(big.resize(img.size, Image.BOX)).astype(np.float32) / 255.0
        d = Image.fromarray(((src[:, :, :3] - low) * 127.5 + 127.5).clip(0, 255).astype(np.uint8), "RGB")
        d = np.asarray(d.resize((a.size, a.size), Image.BICUBIC)).astype(np.float32) / 127.5 - 1.0
        up = np.clip(up + d, 0, 1)
        al = np.asarray(img.getchannel("A").resize((a.size, a.size), Image.LANCZOS))
        Image.fromarray(np.dstack([(up * 255 + 0.5).astype(np.uint8), al]), "RGBA").save(os.path.join(a.out, f))
        print("  %s: %s -> %d" % (f, img.size, a.size), flush=True)


if __name__ == "__main__":
    main()
