# fix_inpaint.py <head folder> <render folder> <view> <x0,y0,x1,y1> <max saturation> <min value> [polygon x,y;x,y;..|second polygon|..]
# Pale marks on a baked head (highlights / strays of another view): the pale pixels in the box (or the whole polygon) are
# filled from around them; writes head/fix/<view>_color.png + _paint.png for hip_apply.py --dir head/fix.
import cv2, numpy as np, sys
h, r, v, b, sm, vm = sys.argv[1:7]; x0, y0, x1, y1 = map(int, b.split(",")); c = cv2.imread("%s/%s/%s_color.png" % (h, r, v))
s = cv2.cvtColor(c, cv2.COLOR_BGR2HSV); m = np.zeros(c.shape[:2], np.uint8)
if len(sys.argv) > 7: cv2.fillPoly(m, [np.array([list(map(int, p.split(","))) for p in q.split(";")]) for q in sys.argv[7].split("|")], 255)
else: m[y0:y1, x0:x1] = ((s[y0:y1, x0:x1, 1] < int(sm)) & (s[y0:y1, x0:x1, 2] > int(vm))) * 255; m = cv2.dilate(cv2.morphologyEx(m, cv2.MORPH_OPEN, np.ones((3, 3))), np.ones((17, 17)))
p = cv2.inpaint(c, m, 11, cv2.INPAINT_TELEA); w = cv2.GaussianBlur(m, (0, 0), 3)[..., None] / 255.; p2 = cv2.GaussianBlur(p, (0, 0), 4); p = np.where(m[..., None] > 0, p2, p)
cv2.imwrite("%s/fix/%s_color.png" % (h, v), c); cv2.imwrite("%s/fix/%s_paint.png" % (h, v), p); print("FIX_INPAINT", v, int((m > 0).sum()))
