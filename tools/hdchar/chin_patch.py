# chin_patch.py <render.png> <paint in> <paint out> x0,y0,x1,y1 [box] : a painter's slimmer chin leaves cloak colour on the
# model's chin (Archer BLU). Inside the box, blue or grey-violet blotches of the last bake's render that skin encloses are
# inpainted from the skin around them and only those pixels (feathered) replace the painting. Lips and background stay.
import cv2, numpy as np, sys
r = cv2.imread(sys.argv[1]); p = cv2.imread(sys.argv[2]); x0, y0, x1, y1 = [int(v) for v in sys.argv[4].split(",")]
h = cv2.cvtColor(r, cv2.COLOR_BGR2HSV); H, S, V = h[..., 0].astype(int), h[..., 1].astype(int), h[..., 2].astype(int)
bg = (np.abs(r.astype(int) - r[2, 2].astype(int)).max(2) < 14)
skin = ((H >= 3) & (H <= 28) & (S >= 50) & (V >= 90) & ~bg).astype(np.uint8)
skin = cv2.morphologyEx(skin, cv2.MORPH_OPEN, np.ones((3, 3), np.uint8))
closed = cv2.morphologyEx(skin, cv2.MORPH_CLOSE, cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (71, 71)))
cool = ((H >= 95) & (H <= 165)) | ((S < 95) & ~bg & (V < 215)) | ((H > 28) & (H < 95))          # cloak blue, or the grey-violet haze round it
bad = ((closed > 0) & cool & ~bg).astype(np.uint8)
box = np.zeros_like(bad); box[y0:y1, x0:x1] = 1
bad = cv2.dilate(bad * box, np.ones((9, 9), np.uint8)) * (~bg).astype(np.uint8)
fix = cv2.inpaint(r, bad * 255, 7, cv2.INPAINT_TELEA)
w = np.clip(cv2.GaussianBlur(cv2.dilate(bad, np.ones((5, 5), np.uint8)).astype(np.float32), (0, 0), 2.5) * 1.6, 0, 1)[..., None]
if len(sys.argv) > 5 and sys.argv[5] == "box":                       # the whole box comes from the (patched) render:
    bw = np.zeros(bad.shape, np.float32); bw[y0 + 12:y1 - 12, x0 + 12:x1 - 12] = 1   # the painter also moved mouth and jaw
    w = np.maximum(w, cv2.GaussianBlur(bw, (0, 0), 8)[..., None] * (~bg)[..., None])
out = p * (1 - w) + fix * w
cv2.imwrite(sys.argv[3], out.astype(np.uint8)); print("chin patch: %d px inpainted" % int(bad.sum()))
