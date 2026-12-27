"""piece_mask.py <character folder> <BONE> <view> "x,y x,y ..." [--deep 0.18] [--size 2.0] [--res 1024]
Marks a solid accessory (quiver, pouch) of the fused HD shell so bl_hd_finish.py binds it to ONE bone
(work/piece_<BONE>.npy = mask of LOD0 vertices; without it the piece bends with every bone near it).
The piece is outlined as a polygon in pixels of the arm-less hip render <character>/hip/<view>_color.png
(hip_render_all.sh): every vertex inside the outline that lies at most --deep behind the surface seen there.
Check picture: work/piece_<BONE>.jpg (marked vertices in red on the render)."""
import os, sys
import cv2, numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from hd_headviews import Head, camera, VIEWS

def opt(name, default):
    return type(default)(sys.argv[sys.argv.index(name) + 1]) if name in sys.argv else default
d, bone, view, poly = sys.argv[1:5]
deep, size, res = opt("--deep", 0.18), opt("--size", 2.0), opt("--res", 1024)
hip = os.path.join(d, "hip"); centre = open(os.path.join(hip, "centre.txt")).read().split()[-1]
H = Head(os.path.join(hip, "armless.obj"), 4.4, size, res, centre)
cam = camera(*VIEWS[view]); fid, ys, xs, ff, bc, depth = H.raster(cam)
front = np.full((res, res), -1e9, np.float32); front[fid >= 0] = depth[fid >= 0]
pm = np.zeros((res, res), np.uint8)
cv2.fillPoly(pm, [np.array([[float(c) for c in p.split(",")] for p in poly.split()], np.float32).round().astype(np.int32)], 1)
u, w, dep = H.project(H.v, cam)
ui = np.clip(np.round(u).astype(int), 0, res - 1); wi = np.clip(np.round(w).astype(int), 0, res - 1)
inside = (u >= 0) & (u < res) & (w >= 0) & (w < res)
used = np.zeros(len(H.v), bool); used[H.fv.reshape(-1)] = True      # not the arm that hangs in front (its faces are gone)
m = inside & used & (pm[wi, ui] > 0) & (dep > front[wi, ui] - deep) & (dep < front[wi, ui] + 0.03)
np.save(os.path.join(d, "work", "piece_%s.npy" % bone), m)
img = cv2.imread(os.path.join(hip, view + "_color.png"))
for x, y in zip(ui[m], wi[m]):
    cv2.circle(img, (int(x), int(y)), 1, (0, 0, 255), -1)
cv2.imwrite(os.path.join(d, "work", "piece_%s.jpg" % bone), img)
W = np.load(os.path.join(d, "work", "weights.npy"))
top = np.bincount(W[m].argmax(1), minlength=W.shape[1]); o = np.argsort(-top)[:4]
print("PIECE %s %s: %d vertices; weight columns now %s" % (os.path.basename(d.rstrip("/\\")), bone, int(m.sum()), [(int(b), int(top[b])) for b in o if top[b]]))
