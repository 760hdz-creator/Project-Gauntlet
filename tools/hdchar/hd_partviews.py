"""Views of ONE rigid part (cloth, boot) cut out of painted views of the whole figure.

    <gt-hd venv python> tools/hdchar/hd_partviews.py <painted views of the figure> <mask folder> <out folder>
                        [--views front,left,back,right] [--size 1024] [--fill 0.9]

Why: a part repainted alone stays what it is in the original, a box (Warrior tunic and boot, 2026-12-19: no change
at all). Painted on the figure, the painter knows it is a kilt or a boot. So the part is painted in context
(hd_redraw.py on views of the figure) and cut out afterwards.
<mask folder> = bl_refviews.py --nodes <NODE> --fullframe: the part alone in the frame of the whole figure; its
alpha is the cut, its frame.json gives the part's bounds. Both folders must have the same frame.
Writes <view>.png (RGBA, the part fills the picture), sheet.png and frame.json (the part's own frame: hd_shape.py,
bl_hd_prepare.py and hd_texture.py take it as they take a figure's).
"""
import argparse
import json
import os

import numpy as np
from PIL import Image, ImageFilter

VIEW_AZ = {"front": 0.0, "left": 90.0, "back": 180.0, "right": -90.0}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("painted")
    ap.add_argument("mask")
    ap.add_argument("out")
    ap.add_argument("--views", default="front,left,back,right")
    ap.add_argument("--size", type=int, default=1024)
    ap.add_argument("--fill", type=float, default=0.9)
    a = ap.parse_args()
    fr = json.load(open(os.path.join(a.mask, "frame.json")))
    span, centre = fr["span"], np.array(fr["centre"])
    lo, hi = np.array(fr["part_lo"]), np.array(fr["part_hi"])
    pc = (lo + hi) / 2
    span2 = float((hi - lo).max()) / a.fill
    os.makedirs(a.out, exist_ok=True)
    views = a.views.split(",")
    sheet = Image.new("RGB", (512 * len(views), 512), (90, 90, 100))
    for k, view in enumerate(views):
        img = Image.open(os.path.join(a.painted, view + ".png")).convert("RGB")
        H = img.size[0]
        m = Image.open(os.path.join(a.mask, view + ".png")).convert("RGBA").getchannel("A").resize((H, H), Image.LANCZOS)
        az = np.radians(VIEW_AZ[view])
        right = np.array([np.cos(az), np.sin(az), 0.0])
        rel = pc - centre
        u = H / 2 + (rel @ right) / span * H
        v = H / 2 - rel[2] / span * H
        half = span2 / span * H / 2
        box = (u - half, v - half, u + half, v + half)
        c = img.crop(tuple(int(round(x)) for x in box)).resize((a.size, a.size), Image.LANCZOS)
        al = m.crop(tuple(int(round(x)) for x in box)).resize((a.size, a.size), Image.LANCZOS)
        al = al.filter(ImageFilter.GaussianBlur(a.size / 170)).point(lambda x: 255 if x > 118 else 0)
        al = al.filter(ImageFilter.GaussianBlur(1.2))
        out = Image.new("RGBA", c.size, (255, 255, 255, 255))
        out.paste(c, (0, 0), al)
        out.putalpha(al)
        out.save(os.path.join(a.out, view + ".png"))
        t = out.resize((512, 512), Image.LANCZOS)
        sheet.paste(t, (512 * k, 0), t)
        print(view, "crop %.0f px of %d" % (2 * half, H), flush=True)
    sheet.save(os.path.join(a.out, "sheet.png"))
    with open(os.path.join(a.out, "frame.json"), "w") as f:
        json.dump({"cls": fr.get("cls"), "variant": fr.get("variant"), "size": a.size, "span": span2,
                   "centre": list(pc), "lo": list(lo), "hi": list(hi), "apose": fr.get("apose"),
                   "nodes": fr.get("nodes")}, f, indent=1)


if __name__ == "__main__":
    main()
