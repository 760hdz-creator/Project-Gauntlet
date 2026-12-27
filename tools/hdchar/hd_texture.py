"""HD step 2: base colour texture of LOD0 by projecting the painted reference views onto it.

    <3d-gen venv python> tools/hdchar/hd_texture.py <lod0_apose.obj> <views folder> <ref_original/frame.json> <out.png>
                         [--size 4096]

The views are orthographic with the frame of frame.json (bl_refviews.py), so a point of the model maps to a pixel
exactly; no fitting. Each texel takes colour from the views that see it head-on (angle weight, occlusion test).
Texels no view sees are filled from their neighbours. Also writes <out>_seen.png (white = seen by a view).
"""
import argparse
import json
import os

import cv2
import numpy as np
import trimesh
from PIL import Image

VIEW_AZ = {"front": 0.0, "left": 90.0, "back": 180.0, "right": -90.0}


def load_obj(path):
    v, vt, fv, ft = [], [], [], []
    for line in open(path):
        if line.startswith("v "):
            v.append([float(x) for x in line.split()[1:4]])
        elif line.startswith("vt "):
            vt.append([float(x) for x in line.split()[1:3]])
        elif line.startswith("f "):
            c = [p.split("/") for p in line.split()[1:4]]
            fv.append([int(p[0]) - 1 for p in c])
            ft.append([int(p[1]) - 1 for p in c])
    return np.array(v), np.array(vt), np.array(fv), np.array(ft)


def fit_rows(u, vv, fg, name):
    """The drawn outline is not the outline of the generated shape (the right profile is its own drawing,
    up to 8 % narrower: hair colour landed on the cheek, a second face line). Per picture row, map the shape's extent
    [lo, hi] onto the drawing's extent in that row, so outline meets outline. Extents are smoothed over the rows."""
    H = fg.shape[0]
    r = np.clip(np.round(vv).astype(int), 0, H - 1)
    mlo = np.full(H, np.inf)
    mhi = np.full(H, -np.inf)
    np.minimum.at(mlo, r, u)
    np.maximum.at(mhi, r, u)
    has = fg.any(1)
    ilo = np.where(has, fg.argmax(1), 0).astype(float)
    ihi = np.where(has, H - 1 - fg[:, ::-1].argmax(1), 0).astype(float)
    ok = has & np.isfinite(mlo) & (mhi - mlo > 4) & (ihi - ilo > 4)
    if ok.sum() < H // 8:
        return u
    rows = np.arange(H)
    k = max(5, H // 100) | 1
    out = []
    for arr in (mlo, mhi, ilo, ihi):
        full = np.interp(rows, rows[ok], arr[ok])
        pad = np.pad(full, k // 2, mode="edge")
        med = np.median(np.lib.stride_tricks.sliding_window_view(pad, k), 1)
        out.append(cv2.GaussianBlur(med[:, None].astype(np.float32), (0, 0), k / 2.0)[:, 0])
    mlo, mhi, ilo, ihi = out
    scale = (ihi - ilo) / np.maximum(mhi - mlo, 1.0)
    print("  %s: row fit, drawing / shape width %.3f (median), shift %.1f px (median)"
          % (name, float(np.median(scale[ok])), float(np.median(((ilo + ihi) - (mlo + mhi))[ok] / 2))), flush=True)
    return ilo[r] + (u - mlo[r]) * scale[r]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("obj")
    ap.add_argument("views")
    ap.add_argument("frame")
    ap.add_argument("out")
    ap.add_argument("--size", type=int, default=4096)
    ap.add_argument("--flat", default="", help="boxes x0,y0,z0,x1,y1,z1;... (frame units): one colour there, the "
                    "median of the box (grafted hands: the views show the old stump, not the fist)")
    ap.add_argument("--orig", default=None, help="folder of the original views: lifts painted shadows the original does not have")
    ap.add_argument("--cross", type=float, default=0.43, help="front-facing amount where the side views take over")
    ap.add_argument("--headon", type=float, default=0.7, help="front-facing amount above which front / back never give way")
    ap.add_argument("--nodisagree", action="store_true", help="front / back never give way to a side view")
    ap.add_argument("--nofit", action="store_true", help="no per-row outline fit of the views")
    ap.add_argument("--sidex", type=float, default=None, help="side views do not paint further than this from the "
                    "centre line (frame units): arms held out at 45 degrees are end-on in a side drawing")
    ap.add_argument("--headz", type=float, default=None, help="height (frame units) where the head starts")
    ap.add_argument("--headreg", type=float, default=None, help="height (frame units) where the head starts: above it "
                    "each side view is moved onto the front view's painting (shift, width, height: best match where "
                    "both see the surface) and takes its colour balance")
    ap.add_argument("--headreg-front", action="store_true", help="with --headreg: the front view is moved up / down on "
                    "the head as well (at most 1.5 %; Medusa: her drawn jaw line lay under the chin of the shape)")
    ap.add_argument("--regdebug", default=None, help="with --headreg: write <this>_<view>.png (the drawing's head with "
                    "the shape's relief edges, before | after the move) and stop after the registration")
    ap.add_argument("--texvis", type=float, default=0, help="visibility per texel: depth tolerance in frame units (0 = off; 0.04)")
    ap.add_argument("--guard", type=float, default=0, help="occlusion-edge guard in pixels of a 1000 px view (0 = off; 6)")
    ap.add_argument("--guard-depth", type=float, default=0.07, help="depth step (frame units) that counts as an edge")
    ap.add_argument("--fill-normal", type=float, default=0, help="unseen texels: neighbours with another facing count as "
                    "this much further away per unit of normal difference (0 = off; 0.3)")
    a = ap.parse_args()
    T = a.size
    fr = json.load(open(a.frame))
    centre, span = np.array(fr["centre"]), fr["span"]
    v, vt, fv, ft = load_obj(a.obj)
    mesh = trimesh.Trimesh(v, fv, process=False)
    vn = mesh.vertex_normals
    print("mesh %d verts %d faces, %d uv" % (len(v), len(fv), len(vt)), flush=True)

    views = {}
    for k in VIEW_AZ:
        p = os.path.join(a.views, k + ".png")
        if os.path.exists(p):
            views[k] = np.asarray(Image.open(p).convert("RGBA")).astype(np.float32) / 255.0
    W = {}
    F = {}
    for name in views:
        az = np.radians(VIEW_AZ[name])
        d = np.array([np.sin(az), -np.cos(az), 0.0])            # towards the camera
        facing = np.clip(vn @ d, 0, None) ** 3
        cand = np.where(facing > 0.02)[0]
        hit = mesh.ray.intersects_any(v[cand] + vn[cand] * 2e-3 + d * 2e-3, np.repeat(d[None], len(cand), 0))
        vis = np.zeros(len(v))
        vis[cand[~hit]] = 1
        W[name] = facing * vis
        F[name] = np.clip(vn @ d, 0, None) * vis
        print("  %s: %d vertices visible" % (name, int(vis.sum())), flush=True)
    if a.sidex is not None:
        # An arm held out sideways points at the side camera; the side drawing shows it foreshortened in front of the
        # body, so its straps, belt and beard land on the arm (dark patches on the blue and green Dwarf arms).
        near = 1.0 - np.clip((np.abs(v[:, 0] - centre[0]) - a.sidex) / 0.15, 0, 1)
        for name in ("left", "right"):
            if name in W:
                W[name] = W[name] * near
                F[name] = F[name] * near
    # A side view has its own drawing of the face, chest and back in profile; blended with the front / back view it
    # gives doubled features (a second eye and mouth on the cheek). So a side view paints only where neither the
    # front nor the back view sees the surface well.
    fb = np.zeros(len(v))
    for name in ("front", "back"):
        if name in F:
            fb = np.maximum(fb, F[name])
    # The crossover sits where the surface is about 60 degrees off the front / back view. It was at 80 degrees, and the
    # front view, seen at a grazing angle, smeared hair over the cheek (every right cheek of the first Valkyries and
    # Archers: a black patch and a second face line). Where a side view sees the surface, the front / back view stops
    # at the crossover as well; where none does (under an arm), it keeps painting.
    side = np.zeros(len(v))
    for name in ("left", "right"):
        if name in F:
            side = np.maximum(side, F[name])
    cross_at = a.cross
    if a.headreg is not None:
        # On the head the front view keeps the whole face (crossover at most 0.17, about 80 degrees off the front):
        # a profile paints its own mouth, eye and brow, and on the cheek they read as a second mouth (Medusa at 0.43)
        # or a second brow (Warrior at 0.30). The side views give the ear and the hair behind it.
        th_ = np.clip((v[:, 2] - a.headreg) / 0.25, 0, 1)
        cross_at = a.cross + th_ * (min(a.cross, 0.17) - a.cross)
    cross = np.clip((fb - cross_at) / 0.14, 0, 1)
    cross = cross * cross * (3 - 2 * cross)
    for name in ("left", "right"):
        if name in W:
            W[name] = W[name] * (1.0 - cross)
    owns = np.clip((side - 0.3) / 0.2, 0, 1)                  # a side view sees this surface well
    for name in ("front", "back"):
        if name in W:
            W[name] = W[name] * (1.0 - owns * (1.0 - cross))

    tri_id = np.full((T, T), -1, np.int32)
    px = vt * (T - 1)
    px[:, 1] = (T - 1) - px[:, 1]
    for i, f in enumerate(ft):
        cv2.fillConvexPoly(tri_id, np.round(px[f]).astype(np.int32), i)
    ys, xs = np.where(tri_id >= 0)
    fid = tri_id[ys, xs]
    tri = px[ft[fid]]
    p = np.stack([xs, ys], 1).astype(np.float64)
    v0, v1, v2 = tri[:, 0], tri[:, 1], tri[:, 2]
    den = (v1[:, 1] - v2[:, 1]) * (v0[:, 0] - v2[:, 0]) + (v2[:, 0] - v1[:, 0]) * (v0[:, 1] - v2[:, 1])
    den[np.abs(den) < 1e-9] = 1e-9
    b0 = ((v1[:, 1] - v2[:, 1]) * (p[:, 0] - v2[:, 0]) + (v2[:, 0] - v1[:, 0]) * (p[:, 1] - v2[:, 1])) / den
    b1 = ((v2[:, 1] - v0[:, 1]) * (p[:, 0] - v2[:, 0]) + (v0[:, 0] - v2[:, 0]) * (p[:, 1] - v2[:, 1])) / den
    bc = np.clip(np.stack([b0, b1, 1 - b0 - b1], 1), 0, 1)
    bc /= bc.sum(1, keepdims=True)
    fvv = fv[fid]
    pos = np.einsum("nk,nkd->nd", bc, v[fvv])

    per = {}
    acc = np.zeros((len(pos), 3))
    wsum = np.zeros(len(pos))
    for name, img in views.items():
        H = img.shape[0]
        op = os.path.join(a.orig, name + ".png") if a.orig else None
        if op and os.path.exists(op) and a.headz is not None:
            # Below the head: where the painter made the surface much darker than the original (a black line down
            # the spine, hard shadow under muscles), lift it back. Lighting belongs to the engine, not the texture.
            o = np.asarray(Image.open(op).convert("RGBA").resize((H, H), Image.BICUBIC)).astype(np.float32) / 255.0
            lo_ = cv2.GaussianBlur(o[:, :, :3].max(2), (0, 0), H / 120.0)
            lp_ = cv2.GaussianBlur(img[:, :, :3].max(2), (0, 0), H / 400.0)
            gain = np.clip(0.7 * lo_ / np.maximum(lp_, 0.02), 1.0, 3.0)
            row_head = H / 2 - (a.headz - 0.35 - centre[2]) / span * H
            fade = np.clip((np.arange(H) - row_head) / (H / 60.0), 0, 1)[:, None]
            gain = 1 + (gain - 1) * fade
            img = img.copy()
            img[:, :, :3] = np.clip(img[:, :, :3] * gain[:, :, None], 0, 1)
        az = np.radians(VIEW_AZ[name])
        right = np.array([np.cos(az), np.sin(az), 0.0])
        rel = pos - centre
        u = H / 2 + (rel @ right) / span * H - 0.5
        vv = H / 2 - rel[:, 2] / span * H - 0.5
        if name in ("left", "right") and not a.nofit:   # not front / back: tried, the arms spoil the row extents (blotchy body)
            u = fit_rows(u, vv, img[:, :, 3] > 0.5, name)
        hr_gain = None
        if (name in ("left", "right") or (name == "front" and a.headreg_front)) and a.headreg is not None:
            # (front too: Medusa's drawn jaw line lay under the chin of the shape and read as a second chin)
            # The profile is its own drawing. The outline fit above brings its outline onto the shape's, but inside the
            # outline its ear lies up to a third of an ear's width from the ear of the shape: paint ear and relief ear
            # side by side read as two ears (user, Warrior). So above the head height the drawing is moved onto the
            # shape: the shape is drawn in this view, shaded, at the place the drawing is sampled; where the shape has
            # relief edges (ear rim, strands, jaw, brow) the drawing has lines; a small shift, width and height change
            # that makes them agree best is searched. (Tried and dropped: matching the side drawing to the front
            # drawing in the band both see - it moved the Warrior's right profile 215 px and made the second ear.)
            Dn = 1400
            kq = Dn / H
            head_f = fv[v[fv][:, :, 2].min(1) > a.headreg]
            dcam_ = np.array([np.sin(az), -np.cos(az), 0.0])
            if len(head_f) > 200:
                relv = v - centre
                uv_ = H / 2 + (relv @ right) / span * H - 0.5
                vv_ = H / 2 - relv[:, 2] / span * H - 0.5
                if not a.nofit and name != "front":      # the same fit as the texels: the texels give every row's extent
                    uv_ = fit_rows(np.concatenate([uv_, H / 2 + (rel @ right) / span * H - 0.5]),
                                   np.concatenate([vv_, vv]), img[:, :, 3] > 0.5, name + " (vertices)")[:len(uv_)]
                p3 = v[head_f]
                fn_ = np.cross(p3[:, 1] - p3[:, 0], p3[:, 2] - p3[:, 0])
                fn_ /= np.linalg.norm(fn_, axis=1, keepdims=True) + 1e-12
                keep_ = fn_ @ dcam_ > 0.02
                head_f, fn_ = head_f[keep_], fn_[keep_]
                lw_ = dcam_ * 0.75 + right * 0.45 + np.array([0, 0, 0.5])
                lw_ /= np.linalg.norm(lw_)
                shade_ = np.clip(fn_ @ lw_, 0, 1) * 0.85 + 0.15
                can = np.zeros((Dn, Dn), np.float32)
                pts_ = np.stack([uv_ * kq, vv_ * kq], 1)
                for i_ in np.argsort((relv @ dcam_)[head_f].mean(1)):
                    cv2.fillConvexPoly(can, np.round(pts_[head_f[i_]]).astype(np.int32), float(shade_[i_]))
                have = can > 0
                lum = lambda im: im[:, :, :3] @ np.array([0.299, 0.587, 0.114], np.float32)
                def edges(im):
                    g = cv2.GaussianBlur(im.astype(np.float32), (0, 0), 2.0)
                    return np.hypot(cv2.Sobel(g, cv2.CV_32F, 1, 0), cv2.Sobel(g, cv2.CV_32F, 0, 1))
                core = cv2.erode(have.astype(np.uint8), np.ones((15, 15), np.uint8)) > 0     # not the outline itself
                Er = cv2.GaussianBlur(edges(can) * core, (0, 0), 3.0)
                small = cv2.resize(img[:, :, :3] * img[:, :, 3:4], (Dn, Dn), interpolation=cv2.INTER_AREA)
                Ed = cv2.GaussianBlur(edges(lum(small)), (0, 0), 3.0)
                py, px = np.where(core)
                if len(py) > 40000:
                    kk = len(py) // 40000
                    py, px = py[::kk], px[::kk]
                er = Er[py, px]
                er = (er - er.mean()) / (er.std() + 1e-9)
                u0g = float(np.median(px))
                v0g = float(np.median(py))
                vs_ = name == "front"        # the front view changes size as a whole (width and height), a profile its width
                def corr(sc, sh, dv):
                    x = np.clip(np.round(u0g + (px - u0g) * sc + sh).astype(int), 0, Dn - 1)
                    y = np.clip(np.round(v0g + (py - v0g) * (sc if vs_ else 1.0) + dv).astype(int), 0, Dn - 1)
                    q = Ed[y, x]
                    return float((er * (q - q.mean())).mean() / (q.std() + 1e-9))
                r0 = corr(1.0, 0.0, 0.0)
                best = (r0, 1.0, 0.0, 0.0)
                # front: moved up / down only, and only when asked (--headreg-front). Tried on the front view: its size
                # (0.90 - 1.20): the search ran to the end of the range both ways (Medusa 0.90, Warrior 1.20) and
                # spoiled both faces; a free shift: 53 px sideways on the Warrior, hair on his face.
                for sc in ((1.0,) if vs_ else np.linspace(0.92, 1.08, 9)):
                    for sh in ((0.0,) if vs_ else np.linspace(-0.03 * Dn, 0.03 * Dn, 29)):
                        for dv in (np.linspace(-0.015 * Dn, 0.015 * Dn, 15) if vs_ else np.linspace(-0.02 * Dn, 0.02 * Dn, 19)):
                            cc = corr(sc, sh, dv)
                            if cc > best[0]:
                                best = (cc, float(sc), float(sh), float(dv))
                # a weak agreement is no measure (Medusa's profiles: 0.15 - 0.17, and a patch of cheek on her snakes)
                take = best[0] > r0 + 0.02 and (best[0] >= 0.2 or vs_)
                print("  %s: head register: relief / line agreement %.3f -> %.3f, width x %.2f, shift %.1f px, down %.1f px "
                      "(of a %d px view)%s" % (name, r0, best[0], best[1], best[2] / kq, best[3] / kq, H, "" if take else ": not used"), flush=True)
                if a.regdebug:
                    ys_, xs_ = np.where(have)
                    y0_, y1_, x0_, x1_ = ys_.min(), ys_.max() + 1, xs_.min(), xs_.max() + 1
                    tiles = []
                    for (sc, sh, dv) in ((1.0, 0.0, 0.0), best[1:]):
                        yy, xx = np.mgrid[y0_:y1_, x0_:x1_]
                        mx_ = np.clip(np.round(u0g + (xx - u0g) * sc + sh).astype(int), 0, Dn - 1)
                        my_ = np.clip(np.round(v0g + (yy - v0g) * (sc if vs_ else 1.0) + dv).astype(int), 0, Dn - 1)
                        t_ = small[my_, mx_]                           # the drawing as the shape receives it
                        tiles += [t_, t_ * 0.5 + np.repeat(can[y0_:y1_, x0_:x1_, None], 3, 2) * 0.5]
                    tiles.insert(2, np.repeat(can[y0_:y1_, x0_:x1_, None], 3, 2))
                    Image.fromarray((np.clip(np.concatenate(tiles, 1), 0, 1) * 255).astype(np.uint8)).save("%s_%s.png" % (a.regdebug, name))
                if take:
                    th = np.clip((pos[:, 2] - a.headreg) / 0.25, 0, 1)
                    u0 = u0g / kq
                    u = u + th * ((u - u0) * (best[1] - 1.0) + best[2] / kq)
                    vv = vv + th * (((vv - v0g / kq) * (best[1] - 1.0) if vs_ else 0.0) + best[3] / kq)
            if "front" in views and name != "front":
                # colour balance: where both the front view and this view see the head, this view takes the front's mean colour
                Ff = np.einsum("nk,nk->n", bc, F["front"][fvv])
                Fs = np.einsum("nk,nk->n", bc, F[name][fvv])
                sel = np.where((pos[:, 2] > a.headreg + 0.1) & (Ff > 0.3) & (Fs > 0.3))[0]
                if len(sel) > 2000:
                    fimg = views["front"]
                    Hf = fimg.shape[0]
                    azf = np.radians(VIEW_AZ["front"])
                    uf = np.clip(np.round(Hf / 2 + (rel[sel] @ np.array([np.cos(azf), np.sin(azf), 0.0])) / span * Hf - 0.5).astype(int), 0, Hf - 1)
                    vf = np.clip(np.round(Hf / 2 - rel[sel, 2] / span * Hf - 0.5).astype(int), 0, Hf - 1)
                    x = np.clip(np.round(u[sel]).astype(int), 0, H - 1)
                    y = np.clip(np.round(vv[sel]).astype(int), 0, H - 1)
                    ok = (img[y, x, 3] > 0.8) & (fimg[vf, uf, 3] > 0.8)
                    if ok.sum() > 500:
                        g = fimg[vf[ok], uf[ok], :3].mean(0) / np.maximum(img[y[ok], x[ok], :3].mean(0), 0.02)
                        hr_gain = (np.clip((pos[:, 2] - a.headreg) / 0.25, 0, 1), np.clip(g, 0.9, 1.1))
                        print("  %s: head colour balance to the front view x %.2f %.2f %.2f" % ((name,) + tuple(hr_gain[1])), flush=True)
        mx = np.clip(u, 0, H - 1.001)
        my = np.clip(vv, 0, H - 1.001)
        x0, y0 = mx.astype(int), my.astype(int)
        fx, fy = (mx - x0)[:, None], (my - y0)[:, None]
        c = ((img[y0, x0] * (1 - fx) + img[y0, x0 + 1] * fx) * (1 - fy)
             + (img[y0 + 1, x0] * (1 - fx) + img[y0 + 1, x0 + 1] * fx) * fy)
        if a.regdebug and name == "right":
            return
        if hr_gain is not None:
            c = c.copy()
            c[:, :3] = np.clip(c[:, :3] * (1 + hr_gain[0][:, None] * (hr_gain[1][None] - 1)), 0, 1)
        if name in ("left", "right") and a.headz is not None:
            # on the head a side view gives colour only (blurred): its profile eye and mouth never line up with
            # the front view's and would show as a second face
            m = ((img[:, :, 3] > 0.8) & (img[:, :, :3].min(2) < 0.85)).astype(np.float32)   # body, not background
            soft = cv2.GaussianBlur(img * m[:, :, None], (0, 0), H / 90.0) / \
                np.maximum(cv2.GaussianBlur(m, (0, 0), H / 90.0), 1e-3)[:, :, None]
            c2 = ((soft[y0, x0] * (1 - fx) + soft[y0, x0 + 1] * fx) * (1 - fy)
                  + (soft[y0 + 1, x0] * (1 - fx) + soft[y0 + 1, x0 + 1] * fx) * fy)
            t = np.clip((pos[:, 2] - a.headz) / 0.15, 0, 1)[:, None]
            # only the front part of the head (face, temple, the place before the ear): there the profile's eye,
            # mouth and ear do not line up with the front view's. Behind it is hair, snakes, a hood: they keep
            # their sharp drawing whatever their colour (the blur took the scales off Medusa's side snakes)
            hd_ = pos[:, 2] > a.headz
            if hd_.any():
                ylo, yhi = float(pos[hd_, 1].min()), float(pos[hd_, 1].max())      # -y is the front
                t = t * np.clip(((ylo + yhi) / 2 + 0.12 * (yhi - ylo) - pos[:, 1]) / (0.08 * (yhi - ylo) + 1e-6), 0, 1)[:, None]
            t = t * np.clip((c2[:, :3].max(1) - 0.16) / 0.08, 0, 1)[:, None]     # hair keeps its sharp strands
            c = c * (1 - t) + c2 * t
        edge = max(3, round(H / 300))
        # The alpha is the original silhouette; where the painter drew the body narrower, white background is
        # left inside it. Grow the outside through near-white pixels and do not sample there.
        rawp = os.path.join(a.views, name + "_raw.png")          # as painted, before the colour correction
        raw = (np.asarray(Image.open(rawp).convert("RGB")).astype(np.float32) / 255.0 if os.path.exists(rawp)
               else img[:, :, :3])
        white = (raw.min(2) > 0.9).astype(np.uint8)
        outside = (img[:, :, 3] < 0.5).astype(np.uint8)
        k3 = cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (3, 3))
        for _ in range(max(40, H // 16)):
            grown = cv2.dilate(outside, k3) & (white | outside)
            if (grown == outside).all():
                break
            outside = grown
        solid = cv2.erode(((img[:, :, 3] > 0.8) & (outside == 0)).astype(np.uint8),
                          cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (2 * edge + 1,) * 2))
        inside = solid[np.clip(np.round(vv).astype(int), 0, H - 1), np.clip(np.round(u).astype(int), 0, H - 1)]
        if a.sidex is not None and name in ("left", "right"):
            # The side drawing shows the near arm in front of the hip. Body texels that fall inside (or just beside)
            # the arm's outline in this view would get arm skin (skin patches on the hips of the Sorceresses).
            ax = np.abs(pos[:, 0] - centre[0])
            arm = ax > a.sidex
            am = np.zeros((H, H), np.uint8)
            am[np.clip(np.round(vv[arm]).astype(int), 0, H - 1), np.clip(np.round(u[arm]).astype(int), 0, H - 1)] = 1
            kk = 2 * max(2, H // 35) + 1
            am = cv2.dilate(am, cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (kk, kk)))
            behind = am[np.clip(np.round(vv).astype(int), 0, H - 1), np.clip(np.round(u).astype(int), 0, H - 1)] > 0
            inside = inside * (1 - (behind & (ax <= a.sidex - 0.1)))
        w = np.einsum("nk,nk->n", bc, W[name][fvv]) * inside
        if a.texvis > 0:
            # Visibility per texel. The ray test above is per vertex, and a triangle with one visible corner paints
            # all its texels with a ramp of that view: saw-tooth patches of the occluder's colour along every
            # overlap (loincloth on thigh, hair on shoulder). A depth picture of the shape in this view (texels
            # splatted, nearest wins) says per texel whether something lies in front of it.
            dcam = np.array([np.sin(az), -np.cos(az), 0.0])
            z = (rel @ dcam).astype(np.float32)
            Dn = min(H, 2048)
            ix = np.clip(np.round(u * Dn / H).astype(int), 0, Dn - 1)
            iy = np.clip(np.round(vv * Dn / H).astype(int), 0, Dn - 1)
            zb = np.full(Dn * Dn, -1e9, np.float32)
            np.maximum.at(zb, iy * Dn + ix, z)
            zb = cv2.dilate(zb.reshape(Dn, Dn), np.ones((3, 3), np.uint8))
            tv = (z >= zb[iy, ix] - a.texvis)
            print("  %s: texel visibility, %.1f %% of its painted texels are behind something" % (
                name, 100.0 * ((~tv) & (w > 1e-4)).sum() / max(1, (w > 1e-4).sum())), flush=True)
            w = w * tv
        if a.guard > 0:
            # Occlusion edges. The drawing and the shape never agree to the pixel, so next to the outline of
            # something in front (a dreadlock on the chest, the loincloth's edge on the thigh, an arm before the hip)
            # a texel takes the colour of the other layer: skin-coloured rags along cloth edges, hair-coloured
            # outlines on skin. A depth picture of the shape in this view (texels splatted, nearest wins) finds these
            # edges; texels within `guard` pixels of one are not painted by this view. Another view, or the fill from
            # the same surface, gives their colour.
            dcam = np.array([np.sin(az), -np.cos(az), 0.0])
            z = (rel @ dcam).astype(np.float32)
            ix = np.clip(np.round(u).astype(int), 0, H - 1)
            iy = np.clip(np.round(vv).astype(int), 0, H - 1)
            zb = np.full(H * H, -1e9, np.float32)
            np.maximum.at(zb, iy * H + ix, z)
            zb = zb.reshape(H, H)
            hole = zb < -1e8
            zf = cv2.dilate(zb, np.ones((3, 3), np.uint8))          # pinholes between splats
            zb = np.where(hole, zf, zb)
            hole = zb < -1e8
            r = max(2, int(round(a.guard * H / 1000.0)))
            kk = cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (2 * r + 1, 2 * r + 1))
            zmax = cv2.dilate(zb, kk)
            r2 = max(1, r // 2)
            k2 = cv2.getStructuringElement(cv2.MORPH_ELLIPSE, (2 * r2 + 1, 2 * r2 + 1))
            zmin = cv2.erode(np.where(hole, 1e9, zb).astype(np.float32), k2)
            thr = a.guard_depth
            behind_edge = (zmax[iy, ix] - z) > thr                  # something clearly nearer within r pixels
            front_edge = ((z - zmin[iy, ix]) > thr) & (z > zb[iy, ix] - 0.02)   # the near layer's own rim
            g = ~(behind_edge | front_edge)
            print("  %s: occlusion guard %d px, %.1f %% of its painted texels dropped" % (
                name, r, 100.0 * ((~g) & (w > 1e-4)).sum() / max(1, (w > 1e-4).sum())), flush=True)
            w = w * g
        if name == "front":
            w *= 1.6

        per[name] = (c[:, :3], w, np.einsum("nk,nk->n", bc, F[name][fvv]) * inside)
    # Front / back against the side views: the drawings do not agree everywhere (a hair lock beside the face in the
    # front view that the shape and the profile do not have = a black patch on the cheek). Where a side view sees the
    # surface and its colour is far from the front / back colour, the front / back view gives way, unless it sees the
    # surface nearly head-on.
    for fbn in ("front", "back"):
        if fbn not in per or a.nodisagree:
            continue
        cf, wf, ff = per[fbn]
        keep = np.ones(len(wf))
        for sn in ("left", "right"):
            if sn not in per:
                continue
            cs, ws, fs = per[sn]
            diff = np.abs(cf - cs).max(1)
            t = np.clip((diff - 0.18) / 0.12, 0, 1) * np.clip((fs - 0.2) / 0.15, 0, 1) * np.clip((a.headon - ff) / 0.15, 0, 1)
            keep = np.minimum(keep, 1 - t)
            c_, w_, f_ = per[sn]
            per[sn] = (c_, np.maximum(w_, t * fs ** 3), f_)
        print("  %s: gives way to a side view on %.1f %% of its texels" % (fbn, 100.0 * ((keep < 0.5) & (wf > 1e-4)).sum() / max(1, (wf > 1e-4).sum())), flush=True)
        per[fbn] = (cf, wf * keep, ff)
    for name in per:
        acc += per[name][0] * per[name][1][:, None]
        wsum += per[name][1]
    seen = wsum > 1e-4
    col = np.zeros((len(pos), 3))
    col[seen] = acc[seen] / wsum[seen, None]
    # texels no view sees (tops of shoulders, under the arms, between the legs): the colour of the nearest seen
    # point ON THE MODEL (not in the texture, where the neighbour can be another body part), averaged over a few
    from scipy.spatial import cKDTree
    si = np.where(seen)[0]
    if len(si) > 400000:
        si = si[np.random.default_rng(0).choice(len(si), 400000, replace=False)]
    ui = np.where(~seen)[0]
    if len(ui) and len(si):
        if a.fill_normal > 0:
            # with the facing in the search a rim of cloth is filled from the cloth, not from the skin under it
            fnrm = mesh.face_normals[fid]
            q = np.hstack([pos, fnrm * a.fill_normal])
            d, nn = cKDTree(q[si]).query(q[ui], k=8)
        else:
            d, nn = cKDTree(pos[si]).query(pos[ui], k=8)
        wgt = 1.0 / (d + 1e-4)
        col[ui] = (col[si][nn] * wgt[..., None]).sum(1) / wgt.sum(1, keepdims=True)
    fm = np.zeros((T, T), np.float32)
    for box in filter(None, a.flat.split(";")):
        b = [float(x) for x in box.split(",")]
        lo_b, hi_b = np.minimum(b[:3], b[3:]), np.maximum(b[:3], b[3:])
        d = np.maximum(np.maximum(lo_b - pos, pos - hi_b), 0).max(1)          # distance outside the box
        t = np.clip(1 - d / 0.08, 0, 1)
        inb = (d == 0) & seen
        if inb.sum() > 100:
            med = np.median(col[inb], 0)
            col = col * (1 - t[:, None]) + med * t[:, None]
            fm[ys, xs] = np.maximum(fm[ys, xs], t)
            print("  flat box: %d texels, colour %s" % (int((t > 0).sum()), np.round(med, 3)), flush=True)
    if a.flat:
        Image.fromarray((fm * 255).astype(np.uint8), "L").save(a.out.replace(".png", "_flat.png"))
    if a.headz is not None:
        # hair: dark, on or hanging from the head. Its own mask (roughness, strand detail) and a deeper black.
        lum = col.max(1)
        hair = np.clip((0.26 - lum) / 0.08, 0, 1) * np.clip((pos[:, 2] - (a.headz - 0.42)) / 0.15, 0, 1)
        hm = np.zeros((T, T), np.float32)
        hm[ys, xs] = hair
        hm = cv2.GaussianBlur(hm, (0, 0), T / 700.0)
        Image.fromarray((hm * 255).astype(np.uint8), "L").save(a.out.replace(".png", "_hair.png"))
        col = col * (1 - 0.45 * hm[ys, xs])[:, None]
    tex = np.zeros((T, T, 3), np.float32)
    mask = np.zeros((T, T), np.uint8)
    tex[ys, xs] = col
    mask[ys, xs] = 255
    print("texels %d, seen %.1f %%" % (len(pos), 100.0 * seen.mean()), flush=True)
    tex8 = (np.clip(tex, 0, 1) * 255).astype(np.uint8)
    small = cv2.resize(tex8, (T // 4, T // 4), interpolation=cv2.INTER_AREA)
    msmall = cv2.resize(mask, (T // 4, T // 4), interpolation=cv2.INTER_AREA)
    # unseen texels (and the space between UV islands): nearest seen colour, found on a reduced copy
    valid = msmall > 200
    dist, lab = cv2.distanceTransformWithLabels((~valid).astype(np.uint8), cv2.DIST_L2, 3,
                                                labelType=cv2.DIST_LABEL_PIXEL)
    yy, xx = np.where(valid)
    lut = np.zeros((lab.max() + 1, 3), np.uint8)
    lut[lab[yy, xx]] = small[yy, xx]
    filled = cv2.resize(lut[lab], (T, T), interpolation=cv2.INTER_LINEAR)
    filled = cv2.GaussianBlur(filled, (0, 0), 3)
    m3 = (mask > 0)[:, :, None]
    out = np.where(m3, tex8, filled)
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    Image.fromarray(out, "RGB").save(a.out)
    cov = np.zeros((T, T), np.uint8)
    cov[ys, xs] = 90
    cov[ys[seen], xs[seen]] = 255
    Image.fromarray(cov, "L").resize((1024, 1024)).save(a.out.replace(".png", "_seen.png"))
    print("wrote", a.out, flush=True)


if __name__ == "__main__":
    main()
