"""Clean art for the host-drawn HUD bar (GT_HDHUD dir) from one reference picture of the whole bar.

The reference (1608 x 251: four player panels, a centre section with a skull, lettering baked in) is the owner's
picture; it is not in the repo and neither is the output. This tool only prepares it for the runtime:
  - lettering removed (names, labels, numbers are live text), the stone under it filled in
  - background keyed out around the silhouette (thorn tips, skull top, outer edges)
  - panel interiors made taller so the bar fills the game's HUD footprint (576 x 103 logical units): the stone is
    stretched evenly, the ironwork gets rows added only where the rails are plain, so spikes and skull keep their shape
  - the health arc split off: bar.png has it dark, bar_arc.png has the lit arc (the runtime wipes it by health)
  - bar_iron.png: the ironwork alone, drawn over dimmed (empty) panels so the frame stays bright

usage: python hud_bar.py <reference image> <outdir> [--height 288] [--sheet review.png]
needs numpy, scipy, Pillow.
"""
import argparse
import numpy as np
from PIL import Image
from scipy import ndimage as ndi

REF_W, REF_H = 1608, 251
CONTENT_X0, CONTENT_X1 = 5, 1605          # columns outside are background
CONTENT_Y1 = 247                           # rows from here on are background (lower rail 233..239, stone to 246)
TOP_RAIL = 32                              # above it: only thorn tips and the skull top over the background
MID_Y0, MID_Y1 = 112, 205                  # panel interior rows that take the extra height
BANDS = ((131, 161), (174, 184))           # rows where the ironwork is plain vertical rails (rows are added here)
PANELS = ((2, 352), (352, 702), (902, 1252), (1252, 1602))   # ports 0..3; centre section 702..902
TEXT_ROWS = (78, 216)


def smooth_fill(img, hole, sigma):
    """Fill hole pixels from their valid neighbours (normalised convolution, widening until all are covered)."""
    out = img.copy()
    left = hole.copy()
    valid = ~hole
    s = sigma
    while left.any():
        w = ndi.gaussian_filter(valid.astype(float), s)
        acc = np.dstack([ndi.gaussian_filter(img[..., c] * valid, s) for c in range(3)])
        ok = left & (w > 0.08)
        out[ok] = acc[ok] / w[ok][:, None]
        left &= ~ok
        s *= 1.8
    return out


def rock_noise(shape, seed=7):
    """Fine diagonal grain, unit variance: stands in for the stone texture where lettering was."""
    rng = np.random.default_rng(seed)
    n = rng.standard_normal(shape)
    n = ndi.gaussian_filter(n, (0.9, 2.2))
    n = ndi.rotate(np.pad(n, 64, mode='reflect'), 24, reshape=False, mode='reflect')[64:-64, 64:-64]
    n += 0.6 * ndi.gaussian_filter(rng.standard_normal(shape), 3.0) * 3.0
    return n / n.std()


def add_rows(img, total):
    """Insert rows inside BANDS (linear resize of each band) so MID_Y0..MID_Y1 grows by `total` rows."""
    spans = [b - a for a, b in BANDS]
    extra = [int(round(total * s / sum(spans))) for s in spans]
    extra[0] += total - sum(extra)
    parts, y = [], MID_Y0
    for (a, b), e in zip(BANDS, extra):
        parts.append(img[y:a])
        band = np.dstack([np.asarray(Image.fromarray(img[a:b, :, c].astype(np.float32), 'F')
                                     .resize((img.shape[1], b - a + e), Image.BICUBIC)) for c in range(img.shape[2])])
        parts.append(band)
        y = b
    parts.append(img[y:MID_Y1])
    return np.vstack(parts)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('ref'); ap.add_argument('out')
    ap.add_argument('--height', type=int, default=288, help='output height (1608 wide); 288 = 103 logical units')
    ap.add_argument('--sheet')
    a = ap.parse_args()

    ref = np.asarray(Image.open(a.ref).convert('RGB'), float)
    assert ref.shape[:2] == (REF_H, REF_W), ref.shape
    mx, mn = ref.max(2), ref.min(2)
    sat = (mx - mn) / np.maximum(mx, 1)
    yy, xx = np.mgrid[0:REF_H, 0:REF_W]

    # --- masks ---------------------------------------------------------------------------------------------------
    in_panel = np.zeros((REF_H, REF_W), bool)
    for x0, x1 in PANELS:
        in_panel[:, x0 + 34:x1 - 34] = True
    arc_core = (sat > 0.55) & (mx > 110) & (yy < 112)
    arc_zone = ndi.binary_dilation(ndi.binary_closing(arc_core, iterations=3), iterations=2)
    text = (mx > 135) & (ref[..., 0] > ref[..., 2] + 10) & (ref[..., 0] >= ref[..., 1] - 6)
    text &= in_panel & (yy >= TEXT_ROWS[0]) & (yy < TEXT_ROWS[1]) & ~arc_zone
    text_hole = ndi.binary_dilation(text, iterations=7)   # also takes the letters' dark rim
    cold = (sat < 0.24) & (mx > 100) & (ref[..., 2] >= ref[..., 0] - 2)     # ironwork is blue-grey, lettering is warm
    text_hole &= ~ndi.binary_opening(cold, iterations=1)                    # keep thorn tips that touch a digit
    iron_core = (sat < 0.24) & (mx > 92) & ~text_hole & ~arc_zone
    iron_core = ndi.binary_opening(iron_core, iterations=1) | (iron_core & (mx > 150))
    iron_a = np.clip(ndi.gaussian_filter(ndi.binary_dilation(iron_core, iterations=2).astype(float), 0.9) * 1.5 - 0.2, 0, 1)
    arc_a = np.clip(ndi.gaussian_filter(arc_zone.astype(float), 0.8) * 1.4 - 0.2, 0, 1) * (1 - iron_a * (~arc_core))

    # --- silhouette: background reachable from the top edge above the rail, plus the outer margins ----------------
    bg = (np.abs(ref - np.array([19., 18., 23.])).max(2) < 14) & (yy < TOP_RAIL + 2)
    lab, _ = ndi.label(bg)
    keep = np.unique(lab[0][lab[0] > 0])
    outside = np.isin(lab, keep)
    outside |= (xx < CONTENT_X0) | (xx >= CONTENT_X1) | (yy >= CONTENT_Y1)
    alpha = 1 - np.clip(ndi.gaussian_filter(outside.astype(float), 0.7) * 1.6 - 0.1, 0, 1)

    # --- lettering out -------------------------------------------------------------------------------------------
    noise = rock_noise((REF_H, REF_W))
    stone_ok = ~text_hole & ~ndi.binary_dilation(iron_core, iterations=3) & ~arc_zone & in_panel & (yy > 60) & (yy < 232)
    hp = ref - np.dstack([ndi.gaussian_filter(ref[..., c], 3.0) for c in range(3)])
    grain = float(hp[stone_ok].std())
    r1 = smooth_fill(ref, text_hole, 5.0)
    lum = r1.mean(2, keepdims=True)
    soft_hole = ndi.gaussian_filter(text_hole.astype(float), 2.0)[..., None]
    r1 = np.clip(r1 + soft_hole * noise[..., None] * grain * 1.3 * (0.5 + lum / 90.0), 0, 255)

    # --- stone alone (ironwork filled too): this layer is stretched evenly over the interior ------------------------
    iron_hole = ndi.binary_dilation(iron_core, iterations=4) & (yy >= MID_Y0 - 6) & (yy < MID_Y1 + 6)
    r0 = smooth_fill(r1, iron_hole, 4.0)

    add = a.height - CONTENT_Y1
    assert add >= 0
    mid_h = MID_Y1 - MID_Y0 + add
    stone_mid = np.dstack([np.asarray(Image.fromarray(r0[MID_Y0:MID_Y1, :, c].astype(np.float32), 'F')
                                      .resize((REF_W, mid_h), Image.BICUBIC)) for c in range(3)])
    iron_mid = add_rows(np.dstack((r1, iron_a)), add)
    ia = iron_mid[..., 3:4]
    mid = stone_mid * (1 - ia) + iron_mid[..., :3] * ia
    full = np.vstack((r1[:MID_Y0], mid, r1[MID_Y1:CONTENT_Y1]))
    ext = lambda m: np.vstack((m[:MID_Y0], add_rows(m[..., None], add)[..., 0], m[MID_Y1:CONTENT_Y1]))
    alpha_e, iron_e, arc_e = ext(alpha), ext(iron_a), ext(arc_a)

    def save(rgb, al, name):
        Image.fromarray(np.dstack((np.clip(rgb, 0, 255), np.clip(al, 0, 1) * 255)).astype(np.uint8), 'RGBA').save(f'{a.out}/{name}')

    base = full * (1 - 0.80 * arc_e[..., None])
    save(base, alpha_e, 'bar.png')
    save(full, arc_e * alpha_e, 'bar_arc.png')
    save(full, iron_e * alpha_e, 'bar_iron.png')

    for i, (x0, x1) in enumerate(PANELS):
        cols = np.where(arc_zone[:, x0:x1].any(0))[0]
        rows = np.where(arc_zone[:, x0:x1].any(1))[0]
        print(f'panel {i}: arc u {x0 + cols[0]}..{x0 + cols[-1] + 1}, v {rows[0]}..{rows[-1] + 1}')
    vis = np.where(alpha_e > 0.5)
    print(f'size {REF_W} x {a.height}; visible alpha bounds u {vis[1].min()}..{vis[1].max() + 1}, v {vis[0].min()}..{vis[0].max() + 1}')
    print(f'stone grain {grain:.2f}; rows added {add}')

    if a.sheet:
        lit = base * (1 - arc_e[..., None]) + full * arc_e[..., None]
        cy, cx = np.mgrid[0:a.height, 0:REF_W]
        chk = ((cx // 16 + cy // 16) % 2 * 50 + 90)[..., None] * np.ones(3)
        comp = lambda rgb, al: rgb * al[..., None] + chk * (1 - al[..., None])
        refp = np.vstack((ref, np.zeros((a.height - REF_H, REF_W, 3))))
        sheet = np.vstack((refp, comp(lit, alpha_e), comp(base, alpha_e), comp(full, iron_e * alpha_e)))
        Image.fromarray(np.clip(sheet, 0, 255).astype(np.uint8)).save(a.sheet)


if __name__ == '__main__':
    main()
