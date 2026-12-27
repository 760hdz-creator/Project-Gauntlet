"""HD step 4: material maps from the base colour: ORM (R ambient occlusion, G roughness, B metallic, the glTF
layout), the player-colour mask, and the base colour of the other player colours.

    python -I tools/hdchar/hd_maps.py <work folder> [--hue 48] [--variants blu:225,red:2,gre:120]

Material classes are found by colour only (the original has no material data):
    player colour (hue near --hue, saturated): dyed leather, roughness 0.50
    pale, unsaturated (cloth):                 roughness 0.85
    very dark (hair, shadow lines):            roughness 0.62
    the rest (skin):                           roughness 0.68
Metallic is 0 everywhere: the level-1 costume has no metal part in the original textures.
Player colours: the hue of the masked texels is rotated to the target hue (saturation and value are kept), the
way the original variants differ (measured on the game's own textures, see the audit).
"""
import argparse
import colorsys
import os

import numpy as np
from PIL import Image, ImageFilter


def rgb_to_hsv(a):
    r, g, b = a[..., 0], a[..., 1], a[..., 2]
    mx, mn = a.max(-1), a.min(-1)
    d = mx - mn
    h = np.zeros_like(mx)
    m = d > 1e-6
    rc = np.where(m, (mx - r) / np.where(m, d, 1), 0)
    gc = np.where(m, (mx - g) / np.where(m, d, 1), 0)
    bc = np.where(m, (mx - b) / np.where(m, d, 1), 0)
    h = np.where(mx == r, bc - gc, np.where(mx == g, 2.0 + rc - bc, 4.0 + gc - rc))
    h = (h / 6.0) % 1.0
    s = np.where(mx > 1e-6, d / np.where(mx > 1e-6, mx, 1), 0)
    return h * 360.0, s, mx


def hsv_to_rgb(h, s, v):
    h = (h % 360.0) / 60.0
    i = np.floor(h).astype(int) % 6
    f = h - np.floor(h)
    p, q, t = v * (1 - s), v * (1 - s * f), v * (1 - s * (1 - f))
    r = np.choose(i, [v, q, p, p, t, v])
    g = np.choose(i, [t, v, v, q, p, p])
    b = np.choose(i, [p, p, t, v, v, q])
    return np.stack([r, g, b], -1)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("work")
    ap.add_argument("--hue", type=float, default=52.0)
    ap.add_argument("--width", type=float, default=26.0)
    ap.add_argument("--variants", default="")
    ap.add_argument("--name", default="yel")
    ap.add_argument("--preset", default="body", help="body | weapon (wood + worn metal)")
    ap.add_argument("--detail", type=float, default=2.0, help="strength of the painted-detail normal overlay, 0 = off")
    a = ap.parse_args()
    base = Image.open(os.path.join(a.work, "basecolor.png")).convert("RGB")
    rgb = np.asarray(base).astype(np.float32) / 255.0
    h, s, v = rgb_to_hsv(rgb)
    dh = np.abs((h - a.hue + 180) % 360 - 180)
    mask = np.clip((a.width - dh) / 8.0, 0, 1) * np.clip((s - 0.38) / 0.2, 0, 1) * np.clip((v - 0.22) / 0.15, 0, 1)
    mimg = Image.fromarray((mask * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(1.5))
    mimg.save(os.path.join(a.work, "tintmask.png"))
    mask = np.asarray(mimg).astype(np.float32) / 255.0
    cloth = np.clip((0.30 - s) / 0.15, 0, 1) * np.clip((v - 0.55) / 0.2, 0, 1)
    dark = np.clip((0.16 - v) / 0.08, 0, 1)
    rough = 0.68 * np.ones_like(v)
    rough = rough * (1 - cloth) + 0.85 * cloth
    rough = rough * (1 - dark) + 0.62 * dark
    rough = rough * (1 - mask) + 0.50 * mask
    hair = np.zeros_like(v)
    hp = os.path.join(a.work, "basecolor_hair.png")
    if os.path.exists(hp):
        hair = np.asarray(Image.open(hp).convert("L").resize(base.size, Image.BILINEAR)).astype(np.float32) / 255.0
        rough = rough * (1 - hair) + 0.46 * hair          # hair: a tighter highlight, broken up by the strands
    metal = np.zeros_like(v)
    if a.preset == "weapon":
        # wood (brown / red-brown, saturated) against metal (everything else)
        wood = np.clip((s - 0.35) / 0.15, 0, 1) * (np.abs((h - 20 + 180) % 360 - 180) < 28)
        wood = np.asarray(Image.fromarray((wood * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(2))).astype(np.float32) / 255
        rough = 0.72 * wood + (0.38 + 0.25 * (1 - v)) * (1 - wood)      # worn metal: darker pits are rougher
        metal = 1.0 - wood
        mask = np.zeros_like(v)
    ao_p = os.path.join(a.work, "ao.png")
    if os.path.exists(ao_p):
        ao = Image.open(ao_p).convert("L").resize(base.size, Image.BICUBIC).filter(ImageFilter.GaussianBlur(base.size[0] / 700))
        ao = np.asarray(ao).astype(np.float32) / 255.0
        ao = np.clip(0.35 + 0.65 * ao, 0, 1)
    else:
        ao = np.ones_like(v)
    # fine surface detail for the normal map, from the painted detail of the base colour (hair strands, cloth
    # weave, skin): luminance high-pass as a height field, added to the baked normal map
    n_p = os.path.join(a.work, "normal.png")
    if os.path.exists(n_p) and a.detail > 0:
        lum = np.asarray(base.convert("L").filter(ImageFilter.GaussianBlur(0.8))).astype(np.float32) / 255.0
        low = np.asarray(base.convert("L").filter(ImageFilter.GaussianBlur(base.size[0] / 256))).astype(np.float32) / 255.0
        hgt = lum - low
        strength = a.detail * (1.0 + 1.5 * dark + 5.0 * hair) * base.size[0] / 1024.0
        dx = (np.roll(hgt, -1, 1) - np.roll(hgt, 1, 1)) * strength
        dy = (np.roll(hgt, 1, 0) - np.roll(hgt, -1, 0)) * strength
        nb = np.asarray(Image.open(n_p).convert("RGB").resize(base.size, Image.BICUBIC)).astype(np.float32) / 127.5 - 1.0
        nx, ny, nz = nb[..., 0] - dx, nb[..., 1] - dy, nb[..., 2]
        ln = np.sqrt(nx * nx + ny * ny + nz * nz) + 1e-6
        out_n = np.stack([nx / ln, ny / ln, nz / ln], -1)
        Image.fromarray(((out_n * 0.5 + 0.5) * 255).astype(np.uint8), "RGB").save(os.path.join(a.work, "normal_detail.png"))
    orm = np.stack([ao, rough, metal], -1)
    Image.fromarray((orm * 255).astype(np.uint8), "RGB").save(os.path.join(a.work, "orm.png"))
    print("player-colour texels %.1f %%, cloth %.1f %%, dark %.1f %%" % (100 * mask.mean(), 100 * cloth.mean(), 100 * dark.mean()))
    fp, ar = os.path.join(a.work, "basecolor_flat.png"), os.path.join(a.work, "ao.png")
    if os.path.exists(fp) and os.path.exists(ar):
        # flat-coloured parts (grafted hands) get their form back from the cavities: creases between the fingers
        fl = np.asarray(Image.open(fp).convert("L").resize(base.size, Image.BILINEAR)).astype(np.float32) / 255.0
        a0 = np.asarray(Image.open(ar).convert("L").resize(base.size, Image.BICUBIC)).astype(np.float32) / 255.0
        cav = np.clip(0.45 + 0.75 * a0, 0, 1.08)
        shaded = np.clip(rgb * (1 + (cav - 1) * fl)[..., None], 0, 1)
        base = Image.fromarray((shaded * 255).astype(np.uint8), "RGB")
    base.save(os.path.join(a.work, "basecolor_%s.png" % a.name))
    if a.preset == "body":
        # The game's picture (bl_gtm.py takes basecolor_game.png when it is there). The game lights a model per
        # vertex and has no normal map: folds and creases must be in the colour. Cavities from the ambient occlusion
        # bake and the slope of the baked normals darken it, local contrast brings the painted folds out (more on
        # cloth: the player colour and the pale cloth), a fine sharpen restores what the projection softened.
        g = np.asarray(base).astype(np.float32) / 255.0
        cav = np.ones_like(v)
        if os.path.exists(ao_p):
            # the bake is black outside the UV islands: a plain blur pulls that black over every island edge
            raw = Image.open(ao_p).convert("L").resize(base.size, Image.BICUBIC)
            am = np.asarray(raw).astype(np.float32) / 255.0
            if os.path.exists(os.path.join(a.work, "lod0_apose.obj")):
                import sys
                sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
                import ao_clean                             # black speckle where two faces share a spot
                a1 = np.asarray(Image.open(ao_p).convert("L")).astype(np.float32) / 255.0
                a1, sb = ao_clean.clean(a1, ao_clean.used(a.work, a1.shape[0]))
                print("shading speckle removed: %d texels" % sb.sum())
                am = np.asarray(Image.fromarray((np.clip(a1, 0, 1) * 255).astype(np.uint8)).resize(base.size, Image.BICUBIC)).astype(np.float32) / 255.0
            ok = (am > 0.03).astype(np.float32)
            sig = base.size[0] / 500.0
            num = np.asarray(Image.fromarray((am * ok * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(sig))).astype(np.float32)
            den = np.asarray(Image.fromarray((ok * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(sig))).astype(np.float32)
            a2 = np.where(den > 8, num / np.maximum(den, 1), 1.0)
            for wide in (6, 30):                            # the padding around the islands takes the nearest island's value
                n2 = np.asarray(Image.fromarray((am * ok * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(sig * wide))).astype(np.float32)
                d2 = np.asarray(Image.fromarray((ok * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(sig * wide))).astype(np.float32)
                a2 = np.where((den <= 8) & (d2 > 2) & (a2 == 1.0), n2 / np.maximum(d2, 1), a2)
            a2 = 0.45 + 0.55 * a2
            cav = a2 / max(1e-3, float(a2[den > 128].mean()))
        if os.path.exists(n_p):
            nz = np.asarray(Image.open(n_p).convert("RGB").resize(base.size, Image.BICUBIC)).astype(np.float32)[..., 2] / 127.5 - 1.0
            cav = cav * (0.86 + 0.14 * np.clip((nz - 0.55) / 0.45, 0, 1) / 0.9)
        g = g * np.clip(cav, 0.5, 1.15)[..., None]
        gi = Image.fromarray((np.clip(g, 0, 1) * 255).astype(np.uint8), "RGB")
        big = np.asarray(gi.filter(ImageFilter.GaussianBlur(base.size[0] / 300.0))).astype(np.float32) / 255.0
        fine = np.asarray(gi.filter(ImageFilter.GaussianBlur(1.6))).astype(np.float32) / 255.0
        op = os.path.join(a.work, "lod0_apose.obj")
        if os.environ.get("HDMAPS_ISLANDS") and os.path.exists(op):
            # A small patch of the layout that lies alone in empty space (uv_unfold.py moved it there) was blurred
            # together with the empty texels around it, and the local contrast made it paler than the skin it
            # belongs to (Valkyrie RED: a pale rectangle on the cheek). The two blurs count used texels only.
            import cv2
            T_ = base.size[0]
            vt_ = np.array([[float(x) for x in l.split()[1:3]] for l in open(op) if l.startswith("vt ")])
            ft_ = np.array([[int(q.split("/")[1]) - 1 for q in l.split()[1:4]] for l in open(op) if l.startswith("f ")])
            px_ = vt_ * (T_ - 1); px_[:, 1] = (T_ - 1) - px_[:, 1]
            um = np.zeros((T_, T_), np.float32)
            for f_ in ft_:
                cv2.fillConvexPoly(um, np.round(px_[f_]).astype(np.int32), 1.0)
            for nm_, sg_ in (("big", T_ / 300.0), ("fine", 1.6)):
                num_ = cv2.GaussianBlur(g * um[..., None], (0, 0), sg_)
                den_ = cv2.GaussianBlur(um, (0, 0), sg_)[..., None]
                bl_ = np.where(den_ > 0.02, num_ / np.maximum(den_, 1e-4), g)
                if nm_ == "big":
                    big = np.where(um[..., None] > 0, bl_, big)
                else:
                    fine = np.where(um[..., None] > 0, bl_, fine)
        clothm = np.clip(mask + cloth, 0, 1)[..., None]
        g0_ = g.copy()
        g = g + (0.35 + 0.45 * clothm) * (g - big) + 0.5 * (g - fine)
        fb_ = os.environ.get("HDMAPS_FACEBOX")               # x0,x1,z0,z1,ymax (model units, as groove_fill.py)
        if fb_ and os.path.exists(op):
            # A face that the layout cuts into many small patches (Valkyrie RED): local contrast works per patch,
            # each patch against its own mean, and the patches end up in slightly different tones (faint
            # rectangles on the cheeks, a line down the chin). In the box the picture keeps colour times cavity.
            import cv2
            x0_, x1_, z0_, z1_, ym_ = [float(t) for t in fb_.split(",")]
            T_ = base.size[0]
            vv_ = np.array([[float(x) for x in l.split()[1:4]] for l in open(op) if l.startswith("v ")])
            fl_ = [l.split()[1:4] for l in open(op) if l.startswith("f ")]
            fv_ = np.array([[int(q.split("/")[0]) - 1 for q in f] for f in fl_])
            ft2_ = np.array([[int(q.split("/")[1]) - 1 for q in f] for f in fl_])
            vt2_ = np.array([[float(x) for x in l.split()[1:3]] for l in open(op) if l.startswith("vt ")])
            p2_ = vt2_ * (T_ - 1); p2_[:, 1] = (T_ - 1) - p2_[:, 1]
            sf_ = lambda t: np.clip(t, 0, 1) ** 2 * (3 - 2 * np.clip(t, 0, 1))
            bw_ = (sf_((vv_[:, 0] - x0_) / 0.03) * sf_((x1_ - vv_[:, 0]) / 0.03) * sf_((vv_[:, 2] - z0_) / 0.03)
                   * sf_((z1_ - vv_[:, 2]) / 0.03) * (vv_[:, 1] < ym_))
            fm_ = np.zeros((T_, T_), np.float32)
            for i_ in np.where(bw_[fv_].max(1) > 0)[0]:
                cv2.fillConvexPoly(fm_, np.round(p2_[ft2_[i_]]).astype(np.int32), float(bw_[fv_[i_]].mean()))
            fm_ = cv2.dilate(fm_, np.ones((5, 5), np.uint8))[..., None]
            g = g * (1 - fm_) + g0_ * fm_
        Image.fromarray((np.clip(g, 0, 1) * 255).astype(np.uint8), "RGB").save(os.path.join(a.work, "basecolor_game.png"))
    for item in filter(None, a.variants.split(",")):
        name, spec = item.split(":")
        th, ts, tv = (float(x) for x in (spec.split("/") + ["1", "1"])[:3])
        h2 = np.where(mask > 0, th + (h - a.hue), h)
        out = hsv_to_rgb(h2, np.clip(s * ts, 0, 1), np.clip(v * tv, 0, 1))
        out = rgb * (1 - mask[..., None]) + out * mask[..., None]
        Image.fromarray((np.clip(out, 0, 1) * 255).astype(np.uint8), "RGB").save(os.path.join(a.work, "basecolor_%s.png" % name))
        print("wrote basecolor_%s.png" % name)


if __name__ == "__main__":
    main()
