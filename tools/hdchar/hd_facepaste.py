"""Put the face of one set of painted views into another set (same frame): a bald repaint loses the face.

    python tools/hdchar/hd_facepaste.py <views to change> <views with the good face> <frame.json> <out folder>
        [--front x0,x1,z0,z1] [--side y0,y1,z0,z1]

Front view: an ellipse (character units) is taken from the good views; left / right views: a box in front of the
head (the profile: brow, nose, mouth, chin). Soft edge, the good view's alpha is kept (the profile changes the
outline). Default boxes are the Warrior's face. Back view unchanged. frame.json is copied to <out>.
"""
import json
import os
import shutil
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFilter


def opt(name, default):
    return [float(x) for x in (sys.argv[sys.argv.index(name) + 1] if name in sys.argv else default).split(",")]


def main():
    dst, src, frame, out = sys.argv[1:5]
    fx = opt("--front", "-0.23,0.19,4.58,5.02")
    sd = opt("--side", "-0.62,-0.2,4.56,5.03")
    fr = json.load(open(frame))
    span, cen = fr["span"], np.array(fr["centre"])
    os.makedirs(out, exist_ok=True)
    shutil.copy(frame, os.path.join(out, "frame.json"))
    for view, az in (("front", 0), ("left", 90), ("back", 180), ("right", -90)):
        j = Image.open(os.path.join(dst, view + ".png")).convert("RGBA")
        g = Image.open(os.path.join(src, view + ".png")).convert("RGBA").resize(j.size)
        H = j.size[0]
        a = np.radians(az)
        right = np.array([np.cos(a), np.sin(a), 0])

        def px(p):
            rel = np.array(p) - cen
            return H / 2 + (rel @ right) / span * H, H / 2 - rel[2] / span * H
        m = Image.new("L", j.size, 0)
        d = ImageDraw.Draw(m)
        if view == "front":
            (u0, v0), (u1, v1) = px((fx[0], 0, fx[3])), px((fx[1], 0, fx[2]))
            d.ellipse([min(u0, u1), v0, max(u0, u1), v1], fill=255)
        elif view in ("left", "right"):
            (u0, v0), (u1, v1) = px((0, sd[0], sd[3])), px((0, sd[1], sd[2]))
            d.rectangle([min(u0, u1), v0, max(u0, u1), v1], fill=255)
        m = m.filter(ImageFilter.GaussianBlur(H / 150))
        ma = np.asarray(m, np.float32) / 255 * (np.asarray(g)[..., 3] / 255.0)
        ja, ga = np.asarray(j, np.float32), np.asarray(g, np.float32)
        o = ja.copy()
        o[..., :3] = ja[..., :3] * (1 - ma[..., None]) + ga[..., :3] * ma[..., None]
        o[..., 3] = np.maximum(ja[..., 3], ma * 255)
        Image.fromarray(o.astype(np.uint8), "RGBA").save(os.path.join(out, view + ".png"))
    print("views in", out)


main()
