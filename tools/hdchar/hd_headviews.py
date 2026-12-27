"""HD head repaint: the head of the textured LOD0 seen from fixed cameras, and painted pictures of those views baked back.

    <3d-gen venv python> tools/hdchar/hd_headviews.py render <lod0_apose.obj> <texture.png> <out folder> --headz Z
                         [--res 1536] [--size 1.7] [--views front,l45,left,r45,right,back,l135,r135]
    <3d-gen venv python> tools/hdchar/hd_headviews.py bake <lod0_apose.obj> <texture in.png> <folder> <texture out.png> --headz Z
                         [--res / --size / --views as in render] [--power 6]

Why: the profile of a turnaround sheet is its own drawing; projected onto the shape its ear, eye and jaw never sit on
the shape's (two ears, two chins, seams: every projection fix was rejected). Here a picture is painted OVER a render of
the shape itself, so every feature is where the shape has it, and the bake is the exact inverse of the render.

render writes per view <folder>/<view>_color.png (texture as it is), <view>_clay.png (shape only, shaded), and
<view>_mask.png. bake reads <folder>/<view>_paint.png (same size and framing as the render; views without one are
skipped) and writes the texture: above --blendz (default --headz) the painted views (weight = how head-on a view sees the texel, to the
power --power, hidden texels and outline pixels not used), below it the old texture; soft change over --ramp units.
"""
import argparse
import os

import cv2
import numpy as np
from PIL import Image

from hd_texture import load_obj

VIEWS = {"front": (0, 0), "l45": (45, 0), "left": (90, 0), "l135": (135, 0), "back": (180, 0), "r135": (-135, 0),
         "right": (-90, 0), "r45": (-45, 0), "top": (0, 60), "low": (0, -35),
         "lowl": (60, -45), "lowb": (180, -45)}


def camera(az, el):
    az, el = np.radians(az), np.radians(el)
    d = np.array([np.sin(az) * np.cos(el), -np.cos(az) * np.cos(el), np.sin(el)])     # towards the camera
    right = np.array([np.cos(az), np.sin(az), 0.0])
    up = np.cross(d, right)
    return d, right, up


def vertex_normals(v, fv):
    fn = np.cross(v[fv[:, 1]] - v[fv[:, 0]], v[fv[:, 2]] - v[fv[:, 0]])
    vn = np.zeros_like(v)
    for k in range(3):
        np.add.at(vn, fv[:, k], fn)
    vn /= np.linalg.norm(vn, axis=1, keepdims=True) + 1e-12
    return vn


def bary(px, tri, xs, ys):
    p = np.stack([xs, ys], 1).astype(np.float64)
    v0, v1, v2 = tri[:, 0], tri[:, 1], tri[:, 2]
    den = (v1[:, 1] - v2[:, 1]) * (v0[:, 0] - v2[:, 0]) + (v2[:, 0] - v1[:, 0]) * (v0[:, 1] - v2[:, 1])
    den[np.abs(den) < 1e-9] = 1e-9
    b0 = ((v1[:, 1] - v2[:, 1]) * (p[:, 0] - v2[:, 0]) + (v2[:, 0] - v1[:, 0]) * (p[:, 1] - v2[:, 1])) / den
    b1 = ((v2[:, 1] - v0[:, 1]) * (p[:, 0] - v2[:, 0]) + (v0[:, 0] - v2[:, 0]) * (p[:, 1] - v2[:, 1])) / den
    bc = np.clip(np.stack([b0, b1, 1 - b0 - b1], 1), 0, 1)
    return bc / bc.sum(1, keepdims=True)


class Head:
    def __init__(self, obj, headz, size, res, centre=None):
        self.v, self.vt, self.fv, self.ft = load_obj(obj)
        self.vn = vertex_normals(self.v, self.fv)
        self.headz, self.size, self.res = headz, size, res
        top = self.v[:, 2].max()
        face = self.v[self.v[:, 2] > headz + 0.25 * (top - headz)]
        if not len(face):                                    # a short character (Dwarf) ends below headz
            face = self.v[self.v[:, 2] > top - 0.6]
        # the head's axis: middle of the skull's width; depth from the front half (the hair behind does not count)
        cx = 0.5 * (np.percentile(face[:, 0], 2) + np.percentile(face[:, 0], 98))
        cy = np.percentile(face[:, 1], 2) + 0.5 * (np.percentile(face[:, 0], 98) - np.percentile(face[:, 0], 2))
        self.c = np.array([cx, cy, top - size * 0.42])
        beside = os.path.join(os.path.dirname(os.path.abspath(obj)), 'view_centre.txt')
        if not centre and os.path.exists(beside):            # a long snout (Hyena): the profile must fit in the picture
            centre = open(beside).read().strip()
        if centre:                                           # wide hair (Medusa's snakes) throws the estimate off
            self.c = np.array([float(x) for x in centre.split(",")])
        zlo = self.c[2] - size * 0.75
        self.sub = np.where(self.v[self.fv][:, :, 2].max(1) > zlo)[0]

    def project(self, p, cam):
        d, right, up = cam
        R = self.res
        rel = p - self.c
        return R / 2 + (rel @ right) / self.size * R - 0.5, R / 2 - (rel @ up) / self.size * R - 0.5, rel @ d

    def raster(self, cam):
        """Per pixel: face index (-1 = none), barycentric weights, depth towards the camera."""
        R = self.res
        d = cam[0]
        f = self.fv[self.sub]
        p3 = self.v[f]
        fn = np.cross(p3[:, 1] - p3[:, 0], p3[:, 2] - p3[:, 0])
        keep = fn @ d > 0
        idx = self.sub[keep]
        u, w, dep = self.project(self.v, cam)
        pts = np.stack([u, w], 1)
        f = self.fv[idx]
        order = np.argsort(dep[f].mean(1))                   # far first
        fid = np.full((R, R), -1, np.int32)
        ip = np.round(pts * 16).astype(np.int32)
        for i in order:
            cv2.fillConvexPoly(fid, ip[f[i]], int(idx[i]), lineType=cv2.LINE_8, shift=4)
        ys, xs = np.where(fid >= 0)
        ff = fid[ys, xs]
        bc = bary(pts, pts[self.fv[ff]], xs, ys)
        depth = np.full((R, R), -1e9)
        depth[ys, xs] = np.einsum("nk,nk->n", bc, dep[self.fv[ff]])
        return fid, ys, xs, ff, bc, depth


def do_render(a):
    H = Head(a.obj, a.headz, a.size, a.res, a.centre)
    tex = cv2.imread(a.texture, cv2.IMREAD_COLOR).astype(np.float32)
    T = tex.shape[0]
    os.makedirs(a.out, exist_ok=True)
    print("head centre %s, %d faces" % (np.round(H.c, 3), len(H.sub)), flush=True)
    for name in a.views.split(","):
        cam = camera(*VIEWS[name])
        fid, ys, xs, ff, bc, depth = H.raster(cam)
        uv = np.einsum("nk,nkd->nd", bc, H.vt[H.ft[ff]])
        n = np.einsum("nk,nkd->nd", bc, H.vn[H.fv[ff]])
        n /= np.linalg.norm(n, axis=1, keepdims=True) + 1e-12
        mx = np.zeros((a.res, a.res), np.float32)
        my = np.zeros((a.res, a.res), np.float32)
        mx[ys, xs] = uv[:, 0] * (T - 1)
        my[ys, xs] = (1 - uv[:, 1]) * (T - 1)
        col = cv2.remap(tex, mx, my, cv2.INTER_LINEAR)
        bg = np.array([200, 200, 200], np.float32)
        m = fid >= 0
        col[~m] = bg
        cv2.imwrite(os.path.join(a.out, name + "_color.png"), np.clip(col, 0, 255).astype(np.uint8))
        d, right, up = cam
        key = d * 0.75 + right * 0.45 + up * 0.5
        key /= np.linalg.norm(key)
        fill = d * 0.8 - right * 0.6
        sh = np.clip(n @ key, 0, 1) * 0.75 + np.clip(n @ fill, 0, 1) * 0.2 + 0.1
        clay = np.full((a.res, a.res), 200, np.float32)
        clay[ys, xs] = np.clip(sh, 0, 1) * 235
        cv2.imwrite(os.path.join(a.out, name + "_clay.png"), clay.astype(np.uint8))
        cv2.imwrite(os.path.join(a.out, name + "_mask.png"), (m * 255).astype(np.uint8))
        # texels per pixel: is the texture fine enough for this view?
        du = np.hypot(np.diff(mx, axis=1), np.diff(my, axis=1))[m[:, 1:] & m[:, :-1]]
        print("  %s: %d px, median %.2f texels per pixel" % (name, int(m.sum()), float(np.median(du))), flush=True)


def align(img, mask, name, row_lo, ref=None):
    """A painted picture never keeps the render's framing to the pixel. It is brought back onto the render it was
    painted over (ref: same camera, the texture before; the large forms agree: face against hair, ear, neck rings):
    shift, scale and slight shear on the blurred pictures, head rows only. Without ref: on the two silhouettes.
    (Silhouettes alone moved the left profile 18 px up - the painter gives the hair more volume on top - and its
    ear lobe landed on the hair behind it.)"""
    R = img.shape[0]
    n = 512
    k = n / R
    rows = np.clip((row_lo * k - np.arange(n)) / 12.0, 0, 1).astype(np.float32)[:, None]
    small = lambda x: cv2.resize(x.astype(np.float32), (n, n), interpolation=cv2.INTER_AREA)
    if ref is not None:
        lum = lambda x: cv2.GaussianBlur(small(x) @ np.array([0.114, 0.587, 0.299], np.float32), (0, 0), 4) / 255.0
        A, B = lum(ref), lum(img)
        msk = (rows[:, 0][:, None] * np.ones((1, n), np.float32) > 0.5).astype(np.uint8)
    else:
        cor = np.concatenate([img[:12, :12].reshape(-1, 3), img[:12, -12:].reshape(-1, 3)])
        fg = (np.abs(img - np.median(cor, 0)).max(2) > 28).astype(np.float32)
        fg = cv2.morphologyEx(fg, cv2.MORPH_OPEN, np.ones((5, 5), np.uint8))
        A = cv2.GaussianBlur(small(mask), (0, 0), 3) * rows
        B = cv2.GaussianBlur(small(fg), (0, 0), 3) * rows
        msk = None
    M = np.eye(2, 3, dtype=np.float32)
    try:
        _, M = cv2.findTransformECC(A, B, M, cv2.MOTION_AFFINE, (cv2.TERM_CRITERIA_EPS | cv2.TERM_CRITERIA_COUNT, 300, 1e-7), msk, 5)
    except cv2.error:
        print("  %s: fit to the render failed, picture used as it is" % name, flush=True)
        return img
    M[:, 2] /= k
    sx, sy = np.hypot(M[0, 0], M[1, 0]), np.hypot(M[0, 1], M[1, 1])
    print("  %s: fit to the %s: shift %.1f / %.1f px, scale %.3f / %.3f" % (name, "render" if ref is not None else "outline", M[0, 2], M[1, 2], sx, sy), flush=True)
    if max(abs(M[0, 2]), abs(M[1, 2])) > 0.05 * R * FIT_RANGE or abs(sx - 1) > 0.06 * FIT_RANGE or abs(sy - 1) > 0.06 * FIT_RANGE:
        print("  %s: fit out of range, picture used as it is" % name, flush=True)
        return img
    return cv2.warpAffine(img, M, (R, R), flags=cv2.INTER_CUBIC | cv2.WARP_INVERSE_MAP, borderMode=cv2.BORDER_REPLICATE)


def register(img, ren, conf, name, a):
    """A painted view is its own picture: its eye or jaw line lies a few pixels from the same feature in the views
    baked before it, and the blend of both reads as a blur or a doubled line. ren = the texture baked so far, seen
    from this camera (conf = how well it is covered there). The picture is moved onto it, softly: optical flow where
    ren is covered, smoothed wide (features move together, no strand-by-strand pulling), limited in length."""
    R = img.shape[0]
    cov = np.clip(conf / a.full, 0, 1).astype(np.float32)
    if (cov > 0.5).mean() < 0.02:
        return img
    mix = ren * cov[:, :, None] + img * (1 - cov[:, :, None])            # uncovered: the picture itself = no motion
    g0 = cv2.cvtColor(np.clip(mix, 0, 255).astype(np.uint8), cv2.COLOR_BGR2GRAY)
    g1 = cv2.cvtColor(np.clip(img, 0, 255).astype(np.uint8), cv2.COLOR_BGR2GRAY)
    dis = cv2.DISOpticalFlow_create(cv2.DISOPTICAL_FLOW_PRESET_MEDIUM)
    dis.setFinestScale(1)
    flow = dis.calc(g0, g1, None)                                        # mix(x) ~ img(x + flow)
    sg = a.flow_sigma * R / 1000.0
    wgt = cv2.GaussianBlur(cov, (0, 0), sg)
    flow = cv2.GaussianBlur(flow * cov[:, :, None], (0, 0), sg) / np.maximum(wgt, 1e-3)[:, :, None]
    flow *= np.clip(wgt / 0.05, 0, 1)[:, :, None]
    lim = a.flow_max * R / 1000.0
    mag = np.hypot(flow[:, :, 0], flow[:, :, 1])
    flow *= np.minimum(1.0, lim / np.maximum(mag, 1e-6))[:, :, None]
    sel = cov > 0.5
    print("  %s: moved onto the views before it: median %.1f px, largest %.1f px (covered part)"
          % (name, float(np.median(mag[sel])), float(min(mag[sel].max(), lim))), flush=True)
    gx, gy = np.meshgrid(np.arange(R, dtype=np.float32), np.arange(R, dtype=np.float32))
    out = cv2.remap(img, gx + flow[:, :, 0], gy + flow[:, :, 1], cv2.INTER_CUBIC, borderMode=cv2.BORDER_REPLICATE)
    if a.regdebug:
        cv2.imwrite(a.regdebug + "_" + name + ".jpg", np.hstack([np.clip(mix, 0, 255), img, out]).astype(np.uint8))
    return out


FIT_RANGE = 1.0      # --fit-range: how far a painting may be moved and scaled onto its render (1 = 5 % shift, 6 % scale)


def do_bake(a):
    global FIT_RANGE
    FIT_RANGE = a.fit_range
    H = Head(a.obj, a.headz, a.size, a.res, a.centre)
    tex = cv2.imread(a.texture, cv2.IMREAD_COLOR).astype(np.float32)
    T = tex.shape[0]
    R = a.res
    # texels of the head: position and normal
    tri_id = np.full((T, T), -1, np.int32)
    px = H.vt * (T - 1)
    px[:, 1] = (T - 1) - px[:, 1]
    bz = a.headz if a.blendz is None else a.blendz
    zmin = bz - 0.05
    for i in np.where(H.v[H.fv][:, :, 2].max(1) > zmin)[0]:
        cv2.fillConvexPoly(tri_id, np.round(px[H.ft[i]]).astype(np.int32), int(i))
    ys, xs = np.where(tri_id >= 0)
    ff = tri_id[ys, xs]
    bc = bary(px, px[H.ft[ff]], xs, ys)
    pos = np.einsum("nk,nkd->nd", bc, H.v[H.fv[ff]])
    nrm = np.einsum("nk,nkd->nd", bc, H.vn[H.fv[ff]])
    nrm /= np.linalg.norm(nrm, axis=1, keepdims=True) + 1e-12
    acc = np.zeros((len(pos), 3))
    wsum = np.zeros(len(pos))
    best = np.zeros(len(pos))                                # how head-on the best earlier view sees a texel
    best_rear = np.zeros(len(pos))                           # the same, rear and top views only
    zone = None                                              # --strip: the first view's own strip, per texel
    refc = np.zeros((len(pos), 3)); refw = np.zeros(len(pos))   # --tone: first colour a view gave each texel
    used = []
    idxmap = np.full((T, T), -1, np.int32)                   # texel -> row of pos
    idxmap[ys, xs] = np.arange(len(pos))
    why = None
    for name in a.views.split(","):
        p = os.path.join(a.folder, name + "_paint.png")
        if not os.path.exists(p):
            continue
        img = cv2.imread(p, cv2.IMREAD_COLOR).astype(np.float32)
        if img.shape[0] != R:
            img = cv2.resize(img, (R, R), interpolation=cv2.INTER_LANCZOS4)
        cam = camera(*VIEWS[name])
        fid, rys, rxs, rff, rbc, depth = H.raster(cam)
        if not a.noalign:
            rp = os.path.join(a.folder, name + "_color.png")
            ref = cv2.imread(rp, cv2.IMREAD_COLOR) if os.path.exists(rp) and not a.outline_fit else None
            if ref is not None and ref.shape[0] != R:
                ref = cv2.resize(ref, (R, R), interpolation=cv2.INTER_AREA)
            img = align(img, fid >= 0, name, R / 2 - (a.headz - 0.12 - H.c[2]) / H.size * R, ref)
        if used and a.tone_local:
            # Every painting has its own light and skin tone; one gain per picture (--tone) leaves a step where a
            # profile takes over from a three-quarter view (Valkyrie RED: a pale patch on the jaw). Here the picture
            # is scaled place by place: the paint baked so far, seen from this camera, against the picture, both
            # blurred wide; outside the covered part the nearest covered ratio is carried on.
            ruv = np.einsum("nk,nkd->nd", rbc, H.vt[H.ft[rff]])
            ti = idxmap[np.clip(np.round((1 - ruv[:, 1]) * (T - 1)).astype(int), 0, T - 1),
                        np.clip(np.round(ruv[:, 0] * (T - 1)).astype(int), 0, T - 1)]
            ok = ti >= 0
            ren = np.zeros((R, R, 3), np.float32)
            cm = np.zeros((R, R), np.float32)
            ren[rys[ok], rxs[ok]] = (acc[ti[ok]] / np.maximum(wsum[ti[ok]], 1e-9)[:, None]).astype(np.float32)
            cm[rys[ok], rxs[ok]] = (wsum[ti[ok]] >= a.full)
            cm = cv2.erode(cm, np.ones((5, 5), np.uint8))
            # only places where both show the same thing: hair in one and skin in the other (the pictures never agree
            # to the pixel) pulled the skin beside the hair towards grey-brown
            rt = np.log(np.maximum(ren, 8.0) / np.maximum(img, 8.0))
            cm = cm * ((np.abs(rt).max(2) < 0.3) & ((rt.max(2) - rt.min(2)) < 0.15))
            gain = np.ones((R, R, 3), np.float32)
            got_ = np.zeros((R, R), bool)
            for mul in (1, 2, 4, 8):
                sg = a.tone_local * mul * R / 1000.0
                den = cv2.GaussianBlur(cm, (0, 0), sg)
                g_ = cv2.GaussianBlur(ren * cm[:, :, None], (0, 0), sg) / np.maximum(cv2.GaussianBlur(np.maximum(img, 8.0) * cm[:, :, None], (0, 0), sg), 1e-6)
                take = ~got_ & (den > 0.05)
                gain[take] = g_[take]
                got_ |= take
            gain = cv2.GaussianBlur(np.clip(gain, 0.78, 1.28), (0, 0), a.tone_local * 0.5 * R / 1000.0)
            img = np.clip(img * gain, 0, 255)
            print("  %s: local tone, gain %.2f to %.2f (covered share %.2f)" % (name, float(np.percentile(gain, 2)), float(np.percentile(gain, 98)), float(cm.mean())), flush=True)
        if used and a.reg:
            ruv = np.einsum("nk,nkd->nd", rbc, H.vt[H.ft[rff]])
            ti = idxmap[np.clip(np.round((1 - ruv[:, 1]) * (T - 1)).astype(int), 0, T - 1),
                        np.clip(np.round(ruv[:, 0] * (T - 1)).astype(int), 0, T - 1)]
            ok = ti >= 0
            ren = np.zeros((R, R, 3), np.float32)
            conf = np.zeros((R, R), np.float32)
            ren[rys[ok], rxs[ok]] = (acc[ti[ok]] / np.maximum(wsum[ti[ok]], 1e-9)[:, None]).astype(np.float32)
            conf[rys[ok], rxs[ok]] = wsum[ti[ok]]
            img = register(img, ren, conf, name, a)
        # not the outline and not next to a depth step: a painted outline is never exactly the shape's
        dfin = np.where(fid >= 0, depth, depth[fid >= 0].min() - 1.0).astype(np.float32)
        step = (cv2.dilate(dfin, np.ones((3, 3))) - cv2.erode(dfin, np.ones((3, 3)))) > a.edge_depth
        safe = cv2.distanceTransform(((fid >= 0) & ~step).astype(np.uint8), cv2.DIST_L2, 3)
        safe = np.clip((safe - 1.0) / (a.guard * R / 1000.0), 0, 1)
        # A painter draws thin parts (feathers, loose locks) narrower than the shape has them: the shape's pixels
        # there show the picture's plain background, and that grey landed on the texture (Valkyrie: grey feather
        # tips, a grey patch under the chin). Background = the picture's border colour, low chroma, connected to
        # the border; those pixels do not paint.
        if a.bg_cut > 0:
            edge = np.concatenate([img[:6].reshape(-1, 3), img[-6:].reshape(-1, 3), img[:, :6].reshape(-1, 3), img[:, -6:].reshape(-1, 3)])
            bgc = np.median(edge, axis=0)
            near = (np.abs(img - bgc).max(2) < a.bg_cut) & ((img.max(2) - img.min(2)) < 14)
            nl, lab = cv2.connectedComponents(near.astype(np.uint8), connectivity=4)
            touch = np.unique(np.concatenate([lab[0], lab[-1], lab[:, 0], lab[:, -1]]))
            bgm = near if a.bg_all else np.isin(lab, touch[touch > 0])   # --bg-all: also enclosed gaps (between feathers and neck)
            bgm = cv2.dilate(bgm.astype(np.uint8), np.ones((5, 5), np.uint8)) > 0
            safe = safe * (~bgm)
        u, w, dep = H.project(pos, cam)
        ui = np.clip(np.round(u).astype(int), 0, R - 1)
        wi = np.clip(np.round(w).astype(int), 0, R - 1)
        inside = (u >= 0) & (u <= R - 1) & (w >= 0) & (w <= R - 1)
        vis = inside & (dep > depth[wi, ui] - a.tol)
        facing = np.clip(nrm @ cam[0], 0, 1)
        # under the chin no camera looks at the surface: at a grazing angle the neck rings' yellow landed on the skin
        # Views from above or below fill what the level views cannot see (crown, under the chin). That surface
        # often lies at an angle to them too, and the level views' power left it unpainted (Medusa: a torn patch
        # of old paint under the chin, facing 0.4-0.6). They get a lower power; blocking by earlier views stays.
        pw = a.el_power if VIEWS[name][1] != 0 else a.power
        wt = facing ** pw * vis * safe[wi, ui] * np.clip((facing - a.floor) / 0.1, 0, 1)
        # Views are their own paintings: the shape's face is flatter than a painter draws it, so a profile sets its
        # eye and mouth further back than the front view does, and both on one cheek read as a blur or a second
        # feature. So where a view before this one (front first) looks at the surface nearly head-on, this one does
        # not paint. (Tried: earlier views keep ALL they paint well - the front view's grazing smears came back.)
        # Rear views give way much sooner: their painter draws the hair fuller than the shape has it, and on the neck
        # under the ear (which faces backwards) that hair read as a dark streak from the ear lobe down the jaw.
        lo_, hi_ = (a.rear_lo, a.rear_hi) if abs(VIEWS[name][0]) > 100 or VIEWS[name][1] != 0 else (a.own_lo, a.own_hi)   # also from above: the crown only
        blk = np.clip((best - lo_) / (hi_ - lo_), 0, 1)
        # --prior-face: its own value among the level views of the face (front, three-quarter, profiles). When
        # their paintings agree to the pixel (clean-up rounds painted over one bake), hard ownership only leaves
        # tone steps; 0 lets them blend softly by facing.
        rear_ = abs(VIEWS[name][0]) > 100 or VIEWS[name][1] != 0
        pr_ = a.prior if (rear_ or a.prior_face is None) else a.prior_face
        wt = wt * (1.0 - pr_ * blk * blk * (3 - 2 * blk))
        if not rear_ and a.prior_face is not None:           # the rear views still keep what they see head-on
            bk = np.clip((best_rear - lo_) / (hi_ - lo_), 0, 1)
            wt = wt * (1.0 - a.prior * bk * bk * (3 - 2 * bk))
        # --strip: the middle strip of the first view (the front) is its own - eyes, nose, mouth, the parting, the
        # pendant - and outside it that view does not paint. Two paintings never agree on where an eye sits, so any
        # blend of two views on the face shows a second eye or mouth from some side (Valkyrie); and a front painting
        # draws cheeks and ears wider than the shape, which put a second ear on the side of the head.
        # --boost centre,half,fade,gain: a soft form of --strip for blended views (--prior-face 0): in the upright
        # middle strip the first view's weight is multiplied, nobody is shut out. A three-quarter painting draws
        # its own nostril wing a little beside the front one's; blended evenly it stayed as a faint ring.
        if a.boost and not used:
            bc_, bh_, bf_, bg_ = [float(x) for x in a.boost.split(",")]
            bz_ = 1.0 - np.clip((np.abs(u - bc_ * R) - bh_ * R) / max(bf_ * R, 1e-6), 0, 1)
            wt = wt * (1.0 + (bg_ - 1.0) * bz_ * bz_ * (3 - 2 * bz_))
        if a.strip:
            if zone is None:
                sc, sh, sb = [float(x) * R for x in a.strip.split(",")]
                zz = 1.0 - np.clip((np.abs(u - sc) - sh) / max(sb, 1e-6), 0, 1)
                # --strip-power: inside the strip the first view paints everything it SEES, also surface turned away
                # from it (a crease beside the nose, facing 0.57: with the level power its weight was next to
                # nothing, the zone stayed open there and the three-quarter painting showed through as a tan streak
                # under the eye - Valkyrie RED).
                if a.strip_power:
                    wt = np.maximum(wt, facing ** a.strip_power * vis * safe[wi, ui] * np.clip((facing - a.strip_floor) / 0.1, 0, 1))
                zone = zz * zz * (3 - 2 * zz) * np.clip(wt / 0.003, 0, 1)     # only where the first view itself paints
                # --strip-soft: with a high --strip-floor the first view's weight fades to nothing over the floor
                # ramp, but the zone above was already full at a weight of 0.003: the others stayed shut out of
                # texels the first view hardly painted, and those were filled from neighbours (dark patch under
                # the cheek, Archer BLU: flat face, jaw flank at facing 0.5). The zone now fades with that ramp.
                if a.strip_soft and a.strip_power:
                    zone = zone * np.clip((facing - a.strip_floor) / a.strip_soft, 0, 1)
                wt = wt * zone
                # --strip-hard zlo,zhi,half: in this box of the strip nobody else paints at all, also where the
                # first view cannot (the side walls of the nose). A three-quarter painting sets the nose's shadow
                # higher than the shape has it, and that put a dark wedge beside the nostril (Valkyrie BLU). Those
                # texels are then filled from their neighbours (--fill3d).
                if a.strip_hard:
                    zl, zh, hw = [float(x) for x in a.strip_hard.split(",")]
                    band = np.clip((pos[:, 2] - zl) / 0.01, 0, 1) * np.clip((zh - pos[:, 2]) / 0.01, 0, 1)
                    band = band * np.clip((hw * R - np.abs(u - sc)) / (0.01 * R), 0, 1)
                    zone = np.maximum(zone, band * vis)                       # vis: not the back of the head
            else:
                wt = wt * (1.0 - zone)
        # --fill-views: these views only paint what the views before them left (nearly) unpainted. Knight GRE: the
        # three-quarter paintings put a second edge and ghost rivets on the leather guard, but the cloak needs them.
        if a.fill_views and name in a.fill_views.split(","):
            wt = wt * np.clip(1.0 - wsum / a.fill_below, 0, 1)
        # --why u,v[,r]: which rule leaves the texels around this pixel of the FIRST view without paint
        if a.why:
            wv, _, wq = a.why.rpartition(":")                # [view:]u,v[,r]; default = the first view
            if why is None and wv in ("", name):
                q = [float(x) for x in wq.split(",")]
                why = np.where((facing > 0.2) & (np.abs(dep - depth[wi, ui]) < 0.15) & (np.hypot(u - q[0], w - q[1]) < (q[2] if len(q) > 2 else 6)))[0]
            md = lambda x: float(np.median(x[why])) if why is not None and len(why) else -1.0
            print("  why %s: %d texels; facing %.2f, seen %.2f, guard %.2f, earlier-view block %.2f, strip zone %.2f, weight %.5f"
                  % (name, 0 if why is None else len(why), md(facing), md(vis.astype(float)), md(safe[wi, ui]), md(blk), md(zone) if zone is not None else -1, md(wt)), flush=True)
        if a.why and why is not None and len(why):
            print("      shares: hidden %.2f, guard under 0.5 %.2f, facing under floor %.2f, weight under full %.2f; depth behind the picture: median %.3f, largest %.3f"
                  % ((~vis[why]).mean(), (safe[wi, ui][why] < 0.5).mean(), (facing[why] < a.floor + 0.1).mean(), (wt[why] < a.full).mean(),
                     float(np.median((depth[wi, ui] - dep)[why])), float((depth[wi, ui] - dep)[why].max())), flush=True)
        # with a strip the first view blocks the others only where it paints itself: outside the strip it left the
        # front of the cheeks to nobody (it looks head-on there, so the three-quarter views gave way) - filled patches
        own = zone if (a.strip and not used) else 1.0
        best = np.maximum(best, facing * vis * (safe[wi, ui] > 0.5) * own)
        if rear_:
            best_rear = np.maximum(best_rear, facing * vis * (safe[wi, ui] > 0.5))
        pad = (-len(u)) % 4096                               # remap takes maps under 32768 wide: fold into rows
        mu = np.pad(u.astype(np.float32), (0, pad)).reshape(-1, 4096)
        mw = np.pad(w.astype(np.float32), (0, pad)).reshape(-1, 4096)
        c = cv2.remap(img, mu, mw, cv2.INTER_CUBIC, borderMode=cv2.BORDER_REPLICATE).reshape(-1, 3)[:len(u)]
        # --tone: every painting has its own light; where a later view takes over from an earlier one the skin showed
        # a step. A later view is scaled (one gain per channel) to the earlier paint on the texels both see well.
        if a.tone:
            sees = vis & (facing > 0.5) & (safe[wi, ui] > 0.5)
            ov = sees & (refw > 0)
            if ov.sum() > 2000:
                g = np.clip(np.median(refc[ov] / np.maximum(c[ov], 8.0), axis=0), 0.8, 1.25)
                c = np.clip(c * g, 0, 255)
                print("  %s: tone gain %.3f %.3f %.3f" % (name, g[0], g[1], g[2]), flush=True)
            new_ = sees & (refw == 0)
            refc[new_] = c[new_]; refw[new_] = 1
        if a.owners:                                         # --owners: which view gives each texel most of its paint
            if not used:
                own_w = np.zeros(len(pos)); own_c = np.zeros((len(pos), 3))
            pal = {"front": (255, 255, 255), "l45": (0, 200, 0), "r45": (0, 0, 230), "left": (0, 230, 230), "right": (230, 0, 230),
                   "back": (90, 90, 90), "l135": (150, 80, 0), "r135": (0, 80, 150), "top": (230, 160, 0), "low": (60, 0, 60)}
            tk = wt > own_w
            own_c[tk] = pal[name]; own_w[tk] = wt[tk]
        acc += c * wt[:, None]
        wsum += wt
        used.append(name)
        print("  %s: paints %d texels" % (name, int((wt > 0.01).sum())), flush=True)
    old = tex[ys, xs]
    new = acc / np.maximum(wsum, 1e-9)[:, None]
    t = np.clip((pos[:, 2] - bz) / a.ramp, 0, 1)
    t = t * t * (3 - 2 * t)
    cov = np.clip(wsum / a.full, 0, 1)
    # Texels no view paints (behind the ear lobe, between strands) kept the old paint: its black cracks beside the
    # ear came back as a streak on the jaw. They take the new paint of their neighbours in the texture instead
    # (close ones first; none within reach = the old paint stays).
    y0, y1, x0, x1 = ys.min(), ys.max() + 1, xs.min(), xs.max() + 1
    cimg = np.zeros((y1 - y0, x1 - x0, 3), np.float32)
    wimg = np.zeros((y1 - y0, x1 - x0), np.float32)
    cimg[ys - y0, xs - x0] = new * cov[:, None]
    wimg[ys - y0, xs - x0] = cov
    fill = np.zeros_like(new)
    got = np.zeros(len(pos))
    for sg in (1.5, 3.0, 6.0, 12.0):
        num = cv2.GaussianBlur(cimg, (0, 0), sg)[ys - y0, xs - x0]
        den = cv2.GaussianBlur(wimg, (0, 0), sg)[ys - y0, xs - x0]
        take = (got == 0) & (den > 0.15)
        fill[take] = num[take] / den[take][:, None]
        got[take] = 1
    base = np.where(got[:, None] > 0, fill, old)
    # --fill3d: texels still without paint (under the jaw, behind the ear, in folds) take the paint of the nearest
    # painted places on the SURFACE, not the old texture: after a shape edit the old paint there is wrong
    # (Valkyrie without feathers: flat patches of the feather fill on the jaw and neck).
    if a.fill3d:
        from scipy.spatial import cKDTree
        src = np.where(cov > 0.95)[0][::6]
        # ALL texels that are not fully painted, not only those the fill in the texture left out: that fill takes
        # its colour from whatever lies beside the texel in the TEXTURE, which may be another part of the body
        # (Valkyrie: skin-coloured scraps in the hair behind the right ear, dark scraps on the jaw).
        need = np.where((cov < 0.95) & (t > 0))[0]
        if len(src) > 100 and len(need):
            d, nn = cKDTree(pos[src]).query(pos[need], k=12)
            wgt = 1.0 / (d + 1e-3) ** 2
            base[need] = (new[src][nn] * wgt[..., None]).sum(1) / wgt.sum(1)[:, None]
            print("filled from the surface: %d texels" % len(need), flush=True)
    k = t[:, None]
    out = tex.copy()
    out[ys, xs] = old * (1 - k) + (new * cov[:, None] + base * (1 - cov[:, None])) * k
    print("unpainted head texels filled from neighbours: %.1f %%" % (100.0 * ((cov < 0.5) & (got > 0) & (t > 0.5)).mean()), flush=True)
    # texels of the head no view saw well keep the old paint; report how many
    hz = pos[:, 2] > bz + a.ramp
    print("views %s; head texels %d, painted fully %.1f %%, not at all %.1f %%"
          % (",".join(used), int(hz.sum()), 100.0 * (wsum[hz] >= a.full).mean(), 100.0 * (wsum[hz] < 1e-4).mean()), flush=True)
    # island borders: spread the new paint over the gutter so mip levels and filtering do not pull old colour in
    m = np.zeros((T, T), np.uint8)
    m[ys, xs] = 1
    used_tex = np.zeros((T, T), np.uint8)                    # texels of any face: never gutter
    for f in H.ft:
        cv2.fillConvexPoly(used_tex, np.round(px[f]).astype(np.int32), 1)
    grow = (cv2.dilate(m, np.ones((9, 9), np.uint8)) > 0) & (used_tex == 0)
    if grow.any() and not a.keep_gutter:
        src = out.copy()
        src[m == 0] = 0
        num = cv2.blur(src, (9, 9))
        den = cv2.blur(m.astype(np.float32), (9, 9))
        g = grow & (den > 0)
        out[g] = num[g] / den[g][:, None]
    if a.owners:
        o_ = np.zeros_like(tex)
        o_[ys, xs] = np.where((wsum >= a.full)[:, None], own_c, (0, 0, 0)) * 0.6 + out[ys, xs] * 0.4
        cv2.imwrite(a.owners, np.clip(o_, 0, 255).astype(np.uint8))
    cv2.imwrite(a.out, np.clip(out, 0, 255).astype(np.uint8))
    print("wrote", a.out, flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("mode", choices=("render", "bake"))
    ap.add_argument("obj")
    ap.add_argument("texture")
    ap.add_argument("folder")
    ap.add_argument("out", nargs="?")
    ap.add_argument("--headz", type=float, required=True, help="height (frame units) where the head starts")
    ap.add_argument("--res", type=int, default=1536)
    ap.add_argument("--el-power", type=float, default=4.0, help="bake: facing power of the views from above or below")
    ap.add_argument("--centre", default=None, help="x,y,z of the view centre (frame units); same value in render and bake")
    ap.add_argument("--size", type=float, default=1.7, help="edge of the square view in frame units")
    ap.add_argument("--views", default="front,l45,r45,left,right,l135,r135,back,top", help="bake: in this order (later views are moved onto earlier ones)")
    ap.add_argument("--power", type=float, default=14.0)
    ap.add_argument("--fill-views", default=None, help="bake: views (list them last in --views) that only paint what earlier views left unpainted")
    ap.add_argument("--fill-below", type=float, default=0.01, help="bake: weight of the earlier paint at which --fill-views stop painting")
    ap.add_argument("--tol", type=float, default=0.02, help="depth tolerance of the hidden-surface test (frame units)")
    ap.add_argument("--edge-depth", type=float, default=0.05, help="depth step between neighbouring pixels that counts as an outline")
    ap.add_argument("--guard", type=float, default=10.0, help="pixels (of a 1000 px view) next to an outline that are not used")
    ap.add_argument("--full", type=float, default=0.004, help="summed view weight from which the new paint fully replaces the old")
    ap.add_argument("--keep-gutter", action="store_true")
    ap.add_argument("--prior", type=float, default=1.0, help="0 = all views blend; 1 = a view does not paint where an earlier one looks head-on")
    ap.add_argument("--own-lo", type=float, default=0.78, help="facing (cosine) of an earlier view from which it starts to keep a texel")
    ap.add_argument("--own-hi", type=float, default=0.93, help="facing from which it keeps the texel alone")
    ap.add_argument("--rear-lo", type=float, default=0.35, help="the same two values against a view from behind")
    ap.add_argument("--rear-hi", type=float, default=0.60)
    ap.add_argument("--ramp", type=float, default=0.25, help="height over which the old texture gives way above --blendz")
    ap.add_argument("--floor", type=float, default=0.35, help="facing under which a view does not paint a texel at all")
    ap.add_argument("--blendz", type=float, default=None, help="bake: height from which the painted views replace the old "
                    "texture (default --headz; --headz itself must stay the render's value: it sets the framing)")
    ap.add_argument("--bg-cut", type=float, default=22.0, help="bake: a picture's pixels this close to its border colour (and "
                    "connected to the border) are background and do not paint; 0 = off")
    ap.add_argument("--bg-all", action="store_true", help="bake: background-coloured pixels count everywhere, not only when connected "
                    "to the border (only for heads that have no grey of their own)")
    ap.add_argument("--strip", default=None, help="bake: centre,half-width,fade as fractions of the picture width (e.g. 0.5,0.13,0.05): "
                    "the first view paints only this upright strip and the other views do not paint in it")
    ap.add_argument("--tone-local", type=float, default=None, help="bake: later views are scaled place by place to the paint baked before them; blur in pixels of a 1000 px view (30)")
    ap.add_argument("--owners", default=None, help="bake: also write this texture: each texel tinted by the view that paints it most (front white, l45 green, r45 red, left yellow, right pink, top blue, black = filled)")
    ap.add_argument("--strip-floor", type=float, default=0.15, help="bake: with --strip-power, facing under which the first view does not paint in its strip")
    ap.add_argument("--prior-face", type=float, default=None, help="bake: --prior among front, three-quarter and profile views (default = --prior)")
    ap.add_argument("--boost", default=None, help="bake: centre,half-width,fade,gain: the first view's weight times gain in this upright strip (soft --strip)")
    ap.add_argument("--strip-soft", type=float, default=None, help="bake: facing range above --strip-floor over which the first view's strip opens to the other views (0.2)")
    ap.add_argument("--strip-power", type=float, default=None, help="bake: facing power of the first view inside its strip (2: it paints all it sees there)")
    ap.add_argument("--tone", action="store_true", help="bake: later views are scaled to the tone of the earlier ones")
    ap.add_argument("--strip-hard", default=None, help="bake: zlo,zhi,half-width (model height; fraction of the picture width from the strip centre): in this box no other view paints at all (the nose)")
    ap.add_argument("--fit-range", type=float, default=1.0, help="bake: widen the allowed fit of a painting to its render (a painter that zooms in: 2.5; Valkyrie BLU profiles came 7-10 % too large)")
    ap.add_argument("--why", default=None, help="bake: u,v[,radius] pixel of the first view: print per view what each rule does to the texels there")
    ap.add_argument("--fill3d", action="store_true", help="bake: unpainted head texels take the nearest painted surface colour")
    ap.add_argument("--noalign", action="store_true", help="painted pictures are used as they are (no fit)")
    ap.add_argument("--outline-fit", action="store_true", help="fit the pictures on the silhouettes, not on <view>_color.png")
    ap.add_argument("--reg", action="store_true", help="a picture is moved onto the views baked before it (optical flow; tried on the Warrior: it ran to its limit, off by default)")
    ap.add_argument("--flow-sigma", type=float, default=18.0, help="smoothing of that motion, pixels of a 1000 px view")
    ap.add_argument("--flow-max", type=float, default=25.0, help="longest motion, pixels of a 1000 px view")
    ap.add_argument("--regdebug", default=None, help="write <this>_<view>.jpg: baked so far | picture | picture moved")
    a = ap.parse_args()
    if a.mode == "render":
        a.out = a.folder
        do_render(a)
    else:
        do_bake(a)


if __name__ == "__main__":
    main()
