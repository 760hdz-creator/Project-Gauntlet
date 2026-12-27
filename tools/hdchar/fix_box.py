# fix_box.py <head folder> <render folder> <view:x0,y0,x1,y1> ... : prepares head/fix for hip_apply.py --dir head/fix. The
# painting = the baked render, with the finished painting (head/merge/<view>_paint.png) only inside the box (soft edge):
# puts a clean painted place back where the bake left chips (a shell under another shell, triangles seen on edge).
import cv2, numpy as np, os, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from hd_headviews import Head
h, r = sys.argv[1:3]; hz, sz = map(float, open(h + "/headz.txt").read().split()[:2])
for a in sys.argv[3:]:
    v, b = a.split(":"); x0, y0, x1, y1 = map(int, b.split(","))
    c = cv2.imread("%s/%s/%s_color.png" % (h, r, v)); p = cv2.imread("%s/merge/%s_paint.png" % (h, v))
    w = np.zeros(c.shape[:2], np.float32); w[y0:y1, x0:x1] = 1; w = cv2.GaussianBlur(w, (0, 0), 12)[..., None]
    cv2.imwrite("%s/fix/%s_color.png" % (h, v), c); cv2.imwrite("%s/fix/%s_paint.png" % (h, v), (c * (1 - w) + p * w).astype(np.uint8))
c = Head(h + "/head_uv.obj", hz, sz, 512, None).c
open(h + "/fix/centre.txt", "w").write("head %.6f,%.6f,%.6f\n" % tuple(c)); print("FIX_BOX", len(sys.argv) - 3)
