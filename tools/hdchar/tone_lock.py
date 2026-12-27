"""Colour lock for a body painting: the painter drifts (yellow becomes bronze). The render's colours are put in 10 groups;
in each group the painting's mean colour is moved to the render's mean (soft edges), so light, folds and detail stay.
    tone_lock.py <render.png> <paint.png> [strength 0.85]        writes <paint.png>
    tone_lock.py --mirror <render.png> <paint.png> <mirrored.png> [max colour difference 38]
        mirrored picture -> <paint.png>; places where its colour does not fit the render (cloth over skin) keep the render
"""
import sys
import cv2
import numpy as np


def lab(a):
    return cv2.cvtColor(a.astype(np.float32) / 255, cv2.COLOR_BGR2LAB)


def main(a):
    if a[0] == "--mirror":
        c, m = cv2.imread(a[1]), cv2.imread(a[3])
        lim = float(a[4]) if len(a) > 4 else 38
        d = np.linalg.norm(cv2.GaussianBlur(lab(c), (0, 0), 9)[..., 1:] - cv2.GaussianBlur(lab(m), (0, 0), 9)[..., 1:], axis=2)
        bad = cv2.dilate((d > lim).astype(np.uint8), cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (15, 15)))
        bg = lambda q: np.abs(q.astype(int) - q[4, 4]).max(2) <= 10
        bm = cv2.morphologyEx(bg(m).astype(np.uint8), cv2.MORPH_OPEN, np.ones((5, 5), np.uint8))      # mirrored background never lands on the model
        bad |= cv2.dilate(bm, np.ones((9, 9), np.uint8))
        import os
        for q in filter(None, os.environ.get("EX", "").split("|")):      # areas to leave alone, 2048 px polygons x,y;x,y;...
            cv2.fillPoly(bad, [np.array([[int(z) for z in a.split(",")] for a in q.split(";")])], 1)
        w = cv2.GaussianBlur((1 - bad).astype(np.float32), (0, 0), 3)[..., None]
        cv2.imwrite(a[2], (m * w + c * (1 - w) + .5).astype(np.uint8))
        print("MIRROR kept the render on %.1f %%" % (100 * bad.mean()))
        return
    c, p = cv2.imread(a[0]), cv2.imread(a[1])
    k = float(a[2]) if len(a) > 2 else 0.85
    fg = np.abs(c.astype(int) - c[4, 4]).max(2) > 6
    C, P = lab(cv2.GaussianBlur(c, (0, 0), 3)), lab(p)
    s = C[fg]
    cv2.setRNGSeed(1)
    f = s * np.float32([0.5, 1, 1])
    _, _, cen = cv2.kmeans(f[:: max(1, len(f) // 60000)], 10, None, (3, 30, .5), 3, cv2.KMEANS_PP_CENTERS)
    g = np.argmin(((f[:, None] - cen[None]) ** 2).sum(2), 1)
    lb = np.full(fg.shape, -1)
    lb[fg] = g
    sh = np.zeros_like(P)
    for i in range(10):
        q = lb == i
        if q.sum() < 2000:
            continue
        # the median is safe against specks and torn places
        dv = np.median(C[q], 0) - np.median(P[q], 0)
        dv[0] = np.clip(dv[0], -12, 12)
        sh[q] = np.clip(dv, -30, 30)
        print("group", np.round(cen[i], 0), int(q.sum()), "shift", np.round(dv, 1))
    n = cv2.GaussianBlur(fg.astype(np.float32), (0, 0), 14)[..., None]
    sh = cv2.GaussianBlur(sh, (0, 0), 14) / np.maximum(n, .05)
    P = P + sh * k * fg[..., None]
    cv2.imwrite(a[1], np.clip(cv2.cvtColor(P.astype(np.float32), cv2.COLOR_LAB2BGR) * 255 + .5, 0, 255).astype(np.uint8))


main(sys.argv[1:])
