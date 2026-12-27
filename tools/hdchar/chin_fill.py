# chin_fill.py <head folder> <render folder with low_color.png> : merge/low_paint.png = that render with the band under the chin
# (texels no front view paints; r_own/low_color.png shows them tinted) filled column by column from the chin tone to the neck tone.
import cv2, numpy as np, sys
h, rf = sys.argv[1], sys.argv[2]
r = cv2.imread(rf + '/low_color.png').astype(np.float32); o = cv2.imread(h + '/r_own/low_color.png')
hsv = cv2.cvtColor(o, cv2.COLOR_BGR2HSV)
m = (hsv[..., 1] > 110).astype(np.uint8)
box = np.zeros_like(m); box[440:550, 395:665] = 1
m = cv2.morphologyEx(m * box, cv2.MORPH_OPEN, np.ones((5, 5), np.uint8))
n, lab, st, _ = cv2.connectedComponentsWithStats(m)
m = (lab == 1 + np.argmax(st[1:, cv2.CC_STAT_AREA])).astype(np.uint8)
m = cv2.dilate(cv2.morphologyEx(m, cv2.MORPH_CLOSE, np.ones((21, 21), np.uint8)), np.ones((13, 13), np.uint8))
rh = cv2.cvtColor(r.astype(np.uint8), cv2.COLOR_BGR2HSV)
skin = (rh[..., 0] >= 3) & (rh[..., 0] <= 26) & (rh[..., 1] >= 60) & (rh[..., 2] >= 70)
out = r.copy(); m0 = m.copy(); ok = []
for x in range(r.shape[1]):
    ys = np.nonzero(m[:, x])[0]
    if not len(ys): continue
    a, b = ys[0] - 4, ys[-1] + 4
    if not (skin[a - 3:a + 1, x].mean() > 0.7 and skin[b:b + 4, x].mean() > 0.7):
        m[:, x] = 0; continue
    ca, cb = r[a - 3:a + 1, x].mean(0), r[b:b + 4, x].mean(0)
    t = ((np.arange(a, b + 1) - a) / float(b - a))[:, None]
    t = t * t * (3 - 2 * t)
    out[a:b + 1, x] = ca * (1 - t) + cb * t; ok.append(x)
ok = np.array(ok)
for x in range(r.shape[1]):
    ys = np.nonzero(m0[:, x])[0]
    if len(ys) and not m[:, x].any():
        out[ys, x] = out[ys, ok[np.argmin(np.abs(ok - x))]]
m = m0
bl = cv2.GaussianBlur(out, (0, 0), 5)
f = cv2.GaussianBlur(cv2.dilate(m, np.ones((9, 9), np.uint8)).astype(np.float32), (0, 0), 2.5)[..., None]
out = out * (1 - f) + bl * f
cv2.imwrite(h + '/merge/low_paint.png', out.astype(np.uint8))
cv2.imwrite(h + '/low_fill_check.jpg', np.hstack([x[380:620, 360:700] for x in (r, cv2.cvtColor(m * 255, cv2.COLOR_GRAY2BGR).astype(np.float32), out)]).astype(np.uint8))
print('mask px', int(m.sum()))
