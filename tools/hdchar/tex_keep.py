"""tex_keep.py <base texture> <first paint texture> <later paint texture> <out> [threshold 6] [feather 2]
Stepwise repaint of a body: texels the FIRST paint changed (against the base) keep the first paint; everything else
takes the later paint. Used so a clean front painting is not overwritten by an angled view's slightly different copy."""
import sys
import cv2, numpy as np
b, a, l, o = sys.argv[1:5]; th = float(sys.argv[5]) if len(sys.argv) > 5 else 6.0; fe = float(sys.argv[6]) if len(sys.argv) > 6 else 2.0
B, A, L = (cv2.imread(p).astype(np.float32) for p in (b, a, l))
m = (np.abs(A - B).max(2) > th).astype(np.uint8)
m = cv2.morphologyEx(m, cv2.MORPH_CLOSE, np.ones((5, 5), np.uint8))
f = cv2.GaussianBlur(m.astype(np.float32), (0, 0), fe)[..., None] if fe > 0 else m[..., None].astype(np.float32)
cv2.imwrite(o, (A * f + L * (1 - f)).astype(np.uint8))
print("TEX_KEEP first paint keeps %d texels; later paint adds %d" % (int(m.sum()), int(((np.abs(L - B).max(2) > th) & (m == 0)).sum())))
