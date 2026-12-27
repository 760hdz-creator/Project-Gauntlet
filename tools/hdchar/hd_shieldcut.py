"""Cut the drawn shield out of a turnaround sheet's profile view: picture + outline for bl_hd_shield.py.

    python tools/hdchar/hd_shieldcut.py <sheet png> <x0,y0,x1,y1> <out png> [--hue-from 70,170 --hue-to 235]

The profile view of the sheet shows the shield flat-on. The box (sheet pixels) is drawn round it by hand; GrabCut
finds the shield inside it (the rim is a strong edge), the largest piece is kept, holes are closed. The picture is
written with alpha, cropped to the outline, 4 x enlarged (Lanczos). --hue-from / --hue-to: pixels with a hue in the
range get the new hue (blue Valkyrie: the green band of her shield -> blue).
Prints the shield's height as a share of the figure's height in the sheet (for the size on the model).
"""
import argparse

import cv2
import numpy as np
from PIL import Image


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("sheet")
    ap.add_argument("box")
    ap.add_argument("out")
    ap.add_argument("--hue-from", default="")
    ap.add_argument("--hue-to", type=float, default=235)
    ap.add_argument("--poly", default="", help="outline by hand: x,y;x,y;... in sheet pixels (GrabCut took the leg behind the shield)")
    ap.add_argument("--round", action="store_true", help="the shield is a disc: use the fitted circle as outline")
    a = ap.parse_args()
    img = np.asarray(Image.open(a.sheet).convert("RGB"))
    H, W = img.shape[:2]
    x0, y0, x1, y1 = [int(v) for v in a.box.split(",")]
    pad = 30
    X0, Y0, X1, Y1 = max(0, x0 - pad), max(0, y0 - pad), min(W, x1 + pad), min(H, y1 + pad)
    sub = np.ascontiguousarray(img[Y0:Y1, X0:X1, ::-1])
    mask = np.zeros(sub.shape[:2], np.uint8)
    bgd, fgd = np.zeros((1, 65)), np.zeros((1, 65))
    cv2.grabCut(sub, mask, (x0 - X0, y0 - Y0, x1 - x0, y1 - y0), bgd, fgd, 8, cv2.GC_INIT_WITH_RECT)
    m = ((mask == 1) | (mask == 3)).astype(np.uint8)
    n, lab, st, _ = cv2.connectedComponentsWithStats(m)
    if n > 1:
        m = (lab == 1 + int(np.argmax(st[1:, cv2.CC_STAT_AREA]))).astype(np.uint8)
    m = cv2.morphologyEx(m, cv2.MORPH_CLOSE, cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (15, 15)))
    cs, _ = cv2.findContours(m, cv2.RETR_EXTERNAL, cv2.CHAIN_APPROX_SIMPLE)
    c = max(cs, key=cv2.contourArea)
    m[:] = 0
    if a.poly:
        pts = np.array([[float(v) for v in q.split(",")] for q in a.poly.split(";")]) - [X0, Y0]
        cv2.fillPoly(m, [np.round(pts).astype(np.int32)], 1)
    elif a.round:
        (cx, cy), r = cv2.minEnclosingCircle(c)
        cv2.circle(m, (int(round(cx)), int(round(cy))), int(r), 1, -1)
    else:
        cv2.drawContours(m, [cv2.convexHull(c) if cv2.contourArea(c) / cv2.contourArea(cv2.convexHull(c)) > 0.93 else c], -1, 1, -1)
    ys, xs = np.where(m)
    bx0, bx1, by0, by1 = xs.min(), xs.max() + 1, ys.min(), ys.max() + 1
    rgb = sub[by0:by1, bx0:bx1, ::-1].copy()
    al = m[by0:by1, bx0:bx1] * 255
    if a.hue_from:
        h0, h1 = [float(v) for v in a.hue_from.split(",")]
        hsv = cv2.cvtColor(rgb, cv2.COLOR_RGB2HSV).astype(np.float32)
        hue = hsv[:, :, 0] * 2
        sel = (hue >= h0) & (hue <= h1) & (hsv[:, :, 1] > 50)
        hsv[:, :, 0][sel] = a.hue_to / 2
        rgb = cv2.cvtColor(hsv.astype(np.uint8), cv2.COLOR_HSV2RGB)
        print("  hue %s -> %.0f on %.1f %% of the shield" % (a.hue_from, a.hue_to, 100.0 * (sel & (al > 0)).sum() / max(1, (al > 0).sum())))
    out = Image.fromarray(np.dstack([rgb, al]), "RGBA")
    out = out.resize((out.width * 4, out.height * 4), Image.LANCZOS)
    out.save(a.out)
    # the figure's height: rows of the middle third of the sheet that are not background (corner colour)
    mid = img[:, W // 3:2 * W // 3].astype(int)
    fg = (np.abs(mid - img[2, 2].astype(int)).max(2) > 25).any(1)
    rows = np.where(fg)[0]
    fh = rows.max() - rows.min() + 1
    print("shield %d x %d px, figure %d px high: height share %.3f, width / height %.3f -> %s" % (
        bx1 - bx0, by1 - by0, fh, (by1 - by0) / fh, (bx1 - bx0) / (by1 - by0), a.out))


if __name__ == "__main__":
    main()
