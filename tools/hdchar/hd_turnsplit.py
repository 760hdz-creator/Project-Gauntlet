"""Split a turnaround sheet (front, left side, back in one row, plain background) into square RGBA views
for hd_shape.py. Background = the pale grey area connected to the picture border (cv2); the figures are found as the widest
foreground column groups; all views get the same scale and the same foot line.

    python tools/hdchar/hd_turnsplit.py <sheet.png> <out folder> [--names front,left,back] [--size 1024]
                                        [--frame <ref_original/frame.json>]

--frame: place every view in the orthographic frame of bl_refviews.py instead (figure height = the frame's
lo.z..hi.z, feet on lo.z, centred), so hd_texture.py can project the views onto a shape that bl_hd_prepare.py
aligned to the same frame. Also writes right.png = mirrored left.png when there is no right view.
"""
import argparse
import os

import cv2
import numpy as np
from PIL import Image


def cut(rgb):
    """RGBA picture: alpha 0 on the pale, colourless background that touches the border."""
    bgr = cv2.cvtColor(np.asarray(rgb), cv2.COLOR_RGB2BGR)
    hsv = cv2.cvtColor(bgr, cv2.COLOR_BGR2HSV)
    cand = ((hsv[..., 1] < 36) & (hsv[..., 2] > 150)).astype(np.uint8)
    n, lab = cv2.connectedComponents(cand, connectivity=4)
    edge = np.unique(np.concatenate([lab[0], lab[-1], lab[:, 0], lab[:, -1]]))
    bg = np.isin(lab, edge[edge > 0]).astype(np.uint8)
    bg = cv2.dilate(bg, np.ones((3, 3), np.uint8))               # take the pale fringe too
    alpha = cv2.GaussianBlur((1 - bg) * 255, (0, 0), 0.8)
    return Image.fromarray(np.dstack([np.asarray(rgb), alpha]).astype(np.uint8), "RGBA")

ap = argparse.ArgumentParser()
ap.add_argument("sheet")
ap.add_argument("out")
ap.add_argument("--names", default="front,left,back")
ap.add_argument("--size", type=int, default=1024)
ap.add_argument("--frame")
a = ap.parse_args()
names = a.names.split(",")
im = cut(Image.open(a.sheet).convert("RGB"))
arr = np.asarray(im)
fg = arr[..., 3] > 128
cols = fg.sum(0) > 2
runs, start = [], None
for x, c in enumerate(list(cols) + [False]):
    if c and start is None:
        start = x
    elif not c and start is not None:
        runs.append((start, x))
        start = None
runs = sorted(sorted(runs, key=lambda r: r[0] - r[1])[:len(names)])
assert len(runs) == len(names), runs
rows = np.where(fg.any(1))[0]
top, bot = rows[0], rows[-1] + 1
h = bot - top
w = max(r[1] - r[0] for r in runs)
scale = a.size * 0.90 / max(h, w)
y_top = None
if a.frame:
    import json
    fr = json.load(open(a.frame))
    a.size = fr["size"]
    scale = (fr["hi"][2] - fr["lo"][2]) / fr["span"] * a.size / h
    y_top = a.size / 2 - (fr["hi"][2] - fr["centre"][2]) / fr["span"] * a.size
os.makedirs(a.out, exist_ok=True)
for n, (x0, x1) in zip(names, runs):
    crop = im.crop((x0, top, x1, bot))
    crop = crop.resize((max(1, round(crop.width * scale)), round(h * scale)), Image.LANCZOS)
    canvas = Image.new("RGBA", (a.size, a.size), (0, 0, 0, 0))
    canvas.paste(crop, ((a.size - crop.width) // 2, (a.size - crop.height) // 2 if y_top is None else round(y_top)))
    canvas.save(os.path.join(a.out, n + ".png"))
    if n == "left" and "right" not in names:
        canvas.transpose(Image.FLIP_LEFT_RIGHT).save(os.path.join(a.out, "right.png"))
    print(n, (x0, x1), crop.size)
