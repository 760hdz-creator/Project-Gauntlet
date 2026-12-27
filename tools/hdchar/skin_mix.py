# skin_mix.py <round2 painting> <round3 painting> <out> <mask preview>: skin (face, neck, body) from round 3,
# everything else (hair, mask, armour) from round 2. Skin = skin-coloured, opened to drop hair highlights, feathered.
import cv2, numpy as np, sys
a = cv2.imread(sys.argv[1]); b = cv2.imread(sys.argv[2])
hsv = cv2.cvtColor(b, cv2.COLOR_BGR2HSV); h, s, v = hsv[..., 0], hsv[..., 1], hsv[..., 2]
m = ((h >= 6) & (h <= 22) & (s >= 80) & (s <= 215) & (v >= 135)).astype(np.uint8)
m = cv2.morphologyEx(m, cv2.MORPH_OPEN, np.ones((17, 17), np.uint8))
n, lab, st, _ = cv2.connectedComponentsWithStats(m)
keep = np.zeros_like(m)
for i in range(1, n):
    if st[i, cv2.CC_STAT_AREA] > 6000: keep[lab == i] = 1
keep = cv2.morphologyEx(keep, cv2.MORPH_CLOSE, np.ones((25, 25), np.uint8))   # lips, nostrils
keep = cv2.dilate(keep, np.ones((int(sys.argv[5]) if len(sys.argv) > 5 else 7,) * 2, np.uint8))
f = cv2.GaussianBlur(keep.astype(np.float32), (0, 0), 4)[..., None]
cv2.imwrite(sys.argv[3], (a * (1 - f) + b * f).astype(np.uint8))
cv2.imwrite(sys.argv[4], cv2.resize(np.hstack([b, (b * 0.35 + keep[..., None] * np.array([0, 160, 0])).astype(np.uint8)]), None, fx=0.5, fy=0.5))
print(sys.argv[3], "skin share %.1f %%" % (keep.mean() * 100))
