# face_maps_smooth.py <obj> x0,x1 z0,z1 ymax <sigma texels> <map in> <map out> [<map in> <map out> ...]
# After groove_fill.py the AO and normal maps still carry the old grooves (grey smudges beside the nose in the lit
# model, Valkyrie RED). Inside the box (same meaning as in groove_fill.py) each map gives way to its own wide blur
# (see below: one value for the box). env FACEMAPS_MASK=<moved.npy>: these vertices in place of the box; a map whose name holds "normal" is normalised again. Layout from the obj.
import os
import sys
import cv2
import numpy as np
from hd_texture import load_obj

v, vt, fv, ft = load_obj(sys.argv[1])
x0, x1 = [float(t) for t in sys.argv[2].split(",")]
z0, z1 = [float(t) for t in sys.argv[3].split(",")]
ymax = float(sys.argv[4]); sg = float(sys.argv[5])
soft = lambda t: np.clip(t, 0, 1) ** 2 * (3 - 2 * np.clip(t, 0, 1))
mk_ = os.environ.get("FACEMAPS_MASK")                        # a per-vertex mask (plate_cut.py's .moved.npy) in place of the box
bv = np.load(mk_).astype(np.float64) if mk_ else soft((v[:, 0] - x0) / 0.03) * soft((x1 - v[:, 0]) / 0.03) * soft((v[:, 2] - z0) / 0.03) * soft((z1 - v[:, 2]) / 0.03) * (v[:, 1] < ymax)
sel = np.where(bv[fv].max(1) > 0)[0]
for k in range(6, len(sys.argv), 2):
    img = cv2.imread(sys.argv[k], cv2.IMREAD_UNCHANGED).astype(np.float32)
    T = img.shape[0]
    px = vt * (T - 1); px[:, 1] = (T - 1) - px[:, 1]
    m = np.zeros((T, T), np.float32)
    for i in sel:                                            # the box weight, per face (mean of its corners)
        cv2.fillConvexPoly(m, np.round(px[ft[i]]).astype(np.int32), float(bv[fv[i]].mean()))
    hard = (m > 0).astype(np.float32)
    s = sg * T / 4096.0
    a3 = img if img.ndim == 3 else img[:, :, None]
    # one value for the whole box, not a blur: the face lies in several patches of the layout, and a blur took dark
    # values across their borders (flat grey rectangles in the lit model). Normal map: flat (the shape's own
    # shading); other maps: the bright end of what the box holds (80th percentile).
    if "normal" in sys.argv[k].lower() and a3.shape[2] >= 3:
        mx_ = 65535.0 if img.max() > 255 else 255.0
        flat = np.array([mx_, mx_ * 0.5, mx_ * 0.5] + [mx_] * (a3.shape[2] - 3), np.float32)    # BGR: z, y, x
    else:
        flat = np.percentile(a3[hard > 0], 80, axis=0).astype(np.float32)
    blur = np.broadcast_to(flat, a3.shape)
    # the weight also covers the texels just outside each patch: a blurred weight was under 1 along every patch
    # border, and the old values stayed there as thin lines across the face
    w = cv2.dilate(m, np.ones((5, 5), np.uint8))[:, :, None]
    out = a3 * (1 - w) + blur * w
    if "normal" in sys.argv[k].lower() and out.shape[2] >= 3:
        mx = 65535.0 if img.max() > 255 else 255.0
        n = out[:, :, :3] / mx * 2 - 1
        n /= np.linalg.norm(n, axis=2, keepdims=True) + 1e-9
        out[:, :, :3] = (n * 0.5 + 0.5) * mx
    out = out if img.ndim == 3 else out[:, :, 0]
    cv2.imwrite(sys.argv[k + 1], np.clip(np.round(out), 0, 65535 if img.max() > 255 else 255).astype(np.uint16 if img.max() > 255 else np.uint8))
    print("%s: %d px, box texels %d" % (sys.argv[k + 1], T, int(hard.sum())))
