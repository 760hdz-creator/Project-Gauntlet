"""hip_apply.py <character folder> <texture in> <texture out> [--views left,right] [--size 2.0] [--res 1024]
Puts repainted side views of the arm-less body back on the texture ("limb copies": a fist / bracer painted on the
hip behind the hanging arm, removed in a painting of the render).
Folder <character>/hip: armless.obj (armless_obj.py), centre.txt (name x,y,z), <view>_color.png (hd_headviews.py
render of armless.obj) and <view>_paint.png (the same picture repainted, pixel for pixel on the render).
Only what the painting CHANGED goes onto the texture: texels the view sees (not hidden, facing > 0.2) whose pixel
differs between painting and render (soft edge); everything else keeps its paint untouched (no resampling blur)."""
import os, sys
import cv2, numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from hd_headviews import Head, camera, VIEWS

def opt(name, default):
    return type(default)(sys.argv[sys.argv.index(name) + 1]) if name in sys.argv else default
d, tin, tout = sys.argv[1:4]
views, size, res = opt("--views", "left,right").split(","), opt("--size", 2.0), opt("--res", 1024)
graze = opt("--graze", 0.2)   # facing limit; -1 also paints loose bits seen edge-on or from behind (Dwarf cape)
smooth = "--smooth" in sys.argv   # angle from the smoothed normals: no chips along triangles on cloth (Wizard GRE hood)
hip = os.path.join(d, opt("--dir", "hip")); centre = open(os.path.join(hip, "centre.txt")).read().split()[-1]
H = Head(os.path.join(hip, "armless.obj"), 4.4, size, res, centre)
img = cv2.imread(tin); T = img.shape[0]; out = img.astype(np.float32)
v, vt, fv, ft = H.v, H.vt, H.fv, H.ft
px = vt * (T - 1); px[:, 1] = (T - 1) - px[:, 1]
fn = np.cross(v[fv[:, 1]] - v[fv[:, 0]], v[fv[:, 2]] - v[fv[:, 0]]); fn /= np.linalg.norm(fn, axis=1, keepdims=True) + 1e-12
total = 0
for name in views:
    pp = os.path.join(hip, name + "_paint.png")
    if not os.path.exists(pp):
        print(name, "no painting"); continue
    paint = cv2.imread(pp).astype(np.float32); ren = cv2.imread(os.path.join(hip, name + "_color.png")).astype(np.float32)
    if paint.shape != ren.shape:
        paint = cv2.resize(paint, (ren.shape[1], ren.shape[0]), interpolation=cv2.INTER_AREA)
    cam = camera(*VIEWS[name]); fid, ys, xs, ff, bc, depth = H.raster(cam)
    body = fid >= 0
    # a painting sometimes tidies a ragged edge away (background painted over loose cape triangles): background must
    # never come onto the model, so such pixels take the nearest painted colour instead
    gone = body & (np.abs(paint - ren[0, 0]).max(2) < 14)
    gone &= np.abs(paint - ren).max(2) > 3             # light grey cloth that was there before is no background (Hyena BLU hat)
    if gone.any():
        from scipy import ndimage
        gone = cv2.dilate(gone.astype(np.uint8), np.ones((3, 3), np.uint8)) > 0
        iy, ix = ndimage.distance_transform_edt(gone | ~body, return_distances=False, return_indices=True)
        paint[gone] = paint[iy[gone], ix[gone]]
    diff = np.abs(cv2.GaussianBlur(paint, (0, 0), 1.5) - cv2.GaussianBlur(ren, (0, 0), 1.5)).max(2)
    ch = ((diff > opt("--thr", 22.0)) & body).astype(np.uint8)
    ch = cv2.morphologyEx(ch, cv2.MORPH_OPEN, np.ones((5, 5), np.uint8))
    ch = cv2.dilate(ch, np.ones((21, 21), np.uint8)); ch = cv2.morphologyEx(ch, cv2.MORPH_CLOSE, np.ones((41, 41), np.uint8))
    # not at the body's outline (a painting never keeps the outline to the pixel: background would come onto the rim)
    inner = cv2.erode(body.astype(np.uint8), np.ones((7, 7), np.uint8))
    alpha_img = cv2.GaussianBlur((ch * inner).astype(np.float32), (0, 0), 5.0)
    cv2.imwrite(os.path.join(hip, name + "_changed.png"), (alpha_img * 255).astype(np.uint8))
    faces = np.unique(ff[alpha_img[ys, xs] > 0.02])
    acc = np.zeros((T, T, 3), np.float32); wa = np.zeros((T, T), np.float32)
    for i in faces:
        q = px[ft[i]]; lo = np.maximum(np.floor(q.min(0)).astype(int) - 1, 0); hi = np.minimum(np.ceil(q.max(0)).astype(int) + 2, T)
        M = np.array([q[1] - q[0], q[2] - q[0]]).T
        if abs(np.linalg.det(M)) < 1e-9:
            continue
        gx, gy = np.meshgrid(np.arange(lo[0], hi[0]), np.arange(lo[1], hi[1]))
        pts = np.c_[gx.ravel(), gy.ravel()].astype(np.float64)
        b = np.linalg.solve(M, (pts - q[0]).T).T; b = np.c_[1 - b.sum(1), b]
        ok = (b > -0.02).all(1)
        if not ok.any():
            continue
        P = b[ok] @ v[fv[i]]; u, w, dep = H.project(P, cam)
        ui = np.clip(np.round(u).astype(int), 0, res - 1); wi = np.clip(np.round(w).astype(int), 0, res - 1)
        vis = (dep > depth[wi, ui] - 0.04) & (u >= 0) & (u < res - 1) & (w >= 0) & (w < res - 1)
        face = np.clip(b[ok], 0, 1) @ (H.vn[fv[i]] @ cam[0]) if smooth else float(fn[i] @ cam[0]); a = alpha_img[wi, ui] * vis * np.clip((face - graze) / 0.25, 0, 1)
        col = cv2.remap(paint, u.astype(np.float32)[None], w.astype(np.float32)[None], cv2.INTER_LINEAR)[0]
        X = pts[ok, 0].astype(int); Y = pts[ok, 1].astype(int)
        better = a > wa[Y, X]
        acc[Y[better], X[better]] = col[better]; wa[Y[better], X[better]] = a[better]
    out = out * (1 - wa[..., None]) + acc * wa[..., None]; n = int((wa > 0.5).sum()); total += n
    print("%s: %d pixels changed in the painting, %d texels repainted" % (name, int((alpha_img > 0.5).sum()), n))
cv2.imwrite(tout, np.clip(out, 0, 255).astype(np.uint8))
print("HIP_APPLY", os.path.basename(d.rstrip("/\\")), total)
