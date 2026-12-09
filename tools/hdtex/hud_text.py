"""HUD lettering and light effects for the HD pack, drawn in code (no game art is used as a picture source).

usage: python hud_text.py <hdsrc> <hdpack> --font <ttf> [--digit-font <ttf>] [--name-font <ttf>] [--scale 8] [--write] [--sheet out.png] [--backup dir]

The game's HUD digits and labels are tiny strips (128x16, 64x8, 32x8) that every enlarger turns to mush. This tool
reads only the LAYOUT of each original (the cell each glyph sits in, the rows it covers, its flat colour) and draws
new glyphs from a font into the same cells at <scale> times the size, so the game's texture coordinates still fit.
Sparkles and the round glow are drawn as plain star flares in the original's average colour.

Without --write it only makes the before/after sheet. Replaced files are first copied to --backup (default
<hdpack>_bak_hud). Output alpha is in pack scale (0x80 = opaque), like upscale.py.

Font: any TTF/OTF. The pack built here used Almendra Bold for labels and New Rocker for digits (both SIL Open
Font License). Old-style figures (Almendra) sit at uneven heights: use a font with lining figures for digits.
"""
import argparse
import os
import shutil

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

# texture key -> (kind, text, cell pitch in source texels or None)
#   digits: ten cells of <pitch> texels from x = 0; label: one word in the bounding box of the original;
#   grid: font atlas, rows of characters on a fixed cell grid; flare: sparkle, text = variant; glow: round glow
JOBS = {
    "85a83305f4019e3b-5b3b4b602f23f800-000011d3": ("digits", "0123456789", 8),
    "9d54f076767078ef-bc7fb1d37661e12f-000011d3": ("digits", "0123456789", 11),
    "af163401b52356f4-5b3b4b602f23f800-000011d3": ("digits", "0123456789", 8),
    "35abbc3954675ecd-5cdc3dcad84eb507-00000d94": ("label", "HEALTH", None),
    "72221263f253b696-a68ce69fb42d09f7-00000d54": ("label", "GOLD", None),
    "b182499b16f9a46a-a68ce69fb42d09f7-00000d54": ("label", "LEVEL", None),
    # sparkles (alpha carries the shape) and the round glow (opaque, drawn additively by the game)
    "37c4ceb357819b19-a07e8048e1144d5-00001114": ("flare", 0, None),
    "4c050ca3bfe9fa0e-a07e8048e1144d5-00001114": ("flare", 1, None),
    "8a754f48de7d1258-a07e8048e1144d5-00001114": ("flare", 2, None),
    "aaa1d85d13847c11-a07e8048e1144d5-00001114": ("flare", 3, None),
    "733d1c80fe6c47f8-da3e91658dbdbb79-00001114": ("glow", None, None),
    # name entry / HUD name font: 5 cells of 25 texels per row, rows of 25; @ = the END box, < > = arrows
    "33405851ee5d9d45-ff4db8e5b4a1449d-000021d3": ("grid", ["ABCDE", "FGHIJ", "KLMNO", "PQRST", "UVWXY", "Z_@<>", "01234",
                                                            "56789", "'.?!,", ":;-/"], 25),
}


def layout(src):
    """Rows covered, bounding box and average colour of the original's visible texels."""
    a = np.asarray(src.convert("RGBA"))
    vis = a[..., 3] > 40
    ys, xs = np.where(vis)
    col = tuple(int(v) for v in a[vis][:, :3].mean(0))
    return (int(xs.min()), int(ys.min()), int(xs.max()) + 1, int(ys.max()) + 1), col


def glyphs(text, font, box_w, box_h, squeeze=1.0):
    """Alpha masks for the characters of text, all scaled by ONE factor so the set fits box_w x box_h per glyph
    (aspect kept, at most <squeeze> narrower). Masks share a baseline: each is box-high, bottom = baseline."""
    asc = font.getbbox(text)   # the rows this text really covers: it fills the box height
    top, bot = asc[1], asc[3]
    raw = []
    for ch in text:
        l, _, r, _ = font.getbbox(ch)
        im = Image.new("L", (r - l + 8, bot - top), 0)
        ImageDraw.Draw(im).text((4 - l, -top), ch, font=font, fill=255)
        bb = im.getbbox()
        raw.append(im.crop((bb[0], 0, bb[2], im.height)))
    k = box_h / (bot - top)
    wmax = max(g.width for g in raw) * k
    kx = 1.0
    if wmax < 0.85 * box_w:   # narrow face in a wide cell: widen it (thin strokes vanish at HUD size)
        kx = min(0.85 * box_w / wmax, 1.5)
    if wmax > box_w:   # too wide for the cell: narrow a little, then shrink everything
        kx = max(box_w / wmax, squeeze)
        if wmax * kx > box_w:
            k *= box_w / (wmax * kx)
    return [g.resize((max(1, round(g.width * k * kx)), max(1, round(g.height * k))), Image.LANCZOS) for g in raw]


def paint(mask, col, s):
    """Flat colour with a soft top light and a thin dark rim inside the glyph: reads on any panel tint."""
    m = np.asarray(mask, np.float32) / 255.0
    h, w = m.shape
    shade = np.linspace(1.12, 0.86, h, dtype=np.float32)[:, None]
    rgb = np.clip(np.array(col, np.float32)[None, None, :] * shade[..., None], 0, 255)
    inner = np.asarray(mask.filter(ImageFilter.MinFilter(2 * max(1, s // 6) + 1)), np.float32) / 255.0
    rim = np.clip(m - inner, 0, 1)[..., None]
    rgb = rgb * (1 - 0.45 * rim)
    return np.dstack((rgb, m[..., None] * 255.0)).astype(np.uint8)


def draw_text(src, kind, text, pitch, font_path, digit_font_path, s):
    w, h = src.size
    (x0, y0, x1, y1), col = layout(src)
    out = np.zeros((h * s, w * s, 4), np.uint8)
    out[..., :3] = col   # colour under transparent texels = text colour (no dark fringe when filtered)
    font = ImageFont.truetype(digit_font_path if kind == "digits" else font_path, 256)
    rows = (y1 - y0) * s
    if kind == "digits":
        cw = pitch * s
        for i, g in enumerate(glyphs(text, font, cw - s, rows, squeeze=0.8)):   # one source texel of air between cells
            px = i * cw + (cw - s - g.width) // 2
            py = y0 * s + rows - g.height
            out[py:py + g.height, px:px + g.width] = paint(g, col, s)
    else:
        n = len(text)
        gap = s   # one source texel between letters
        cw = ((x1 - x0) * s - gap * (n - 1)) / n
        for i, g in enumerate(glyphs(text, font, int(cw), rows, squeeze=0.7)):
            px = x0 * s + round(i * (cw + gap) + (cw - g.width) / 2)
            py = y0 * s + rows - g.height
            out[py:py + g.height, px:px + g.width] = paint(g, col, s)
    return Image.fromarray(out, "RGBA")


def moments(wgt):
    """Centre and RMS radius of a weight map, in texels."""
    h, w = wgt.shape
    yy, xx = np.mgrid[0:h, 0:w] + 0.5
    tot = wgt.sum() + 1e-9
    cx, cy = (wgt * xx).sum() / tot, (wgt * yy).sum() / tot
    return cx, cy, float(np.sqrt((wgt * ((xx - cx) ** 2 + (yy - cy) ** 2)).sum() / tot))


def draw_flare(src, variant, s):
    """Star flare: a soft core and eight tapering rays. Centre, size, peak and colour come from the original;
    <variant> turns the star a little, so the game's sparkle frames still differ from each other."""
    a = np.asarray(src, np.float64)
    al = a[..., 3] / 255
    cx, cy, rad = moments(al)
    col = a[al > 0.1][:, :3].mean(0)
    h, w = al.shape
    yy, xx = (np.mgrid[0:h * s, 0:w * s] + 0.5) / s
    dx, dy = xx - cx, yy - cy
    r = np.hypot(dx, dy)
    ang = np.arctan2(dy, dx) + variant * 0.21
    v = np.exp(-(r / (0.30 * rad)) ** 2)
    for n, (length, width) in enumerate(((1.9, 0.050), (1.25, 0.040))):   # four long rays, four short ones between
        d = np.abs(np.sin(2 * (ang + n * np.pi / 4)))                      # 0 on the ray axes
        v = np.maximum(v, np.exp(-(d / width) ** 2 * (0.25 + r / rad)) * np.clip(1 - r / (length * rad), 0, 1) ** 1.5)
    edge = np.clip(np.minimum.reduce([xx, yy, w - xx, h - yy]) / 1.0, 0, 1)   # fades out before the texture border
    out = np.zeros((h * s, w * s, 4))
    out[..., :3] = col
    out[..., 3] = np.clip(v * al.max() * edge, 0, 1) * 255
    return Image.fromarray(out.astype(np.uint8), "RGBA")


def draw_glow(src, s):
    """Round glow in colour (the texture is opaque): a smooth falloff with the original's centre, size and peak."""
    a = np.asarray(src, np.float64)
    lum = a[..., :3].sum(2)
    cx, cy, rad = moments(lum)
    peak = a[..., :3].reshape(-1, 3)[np.argsort(lum.ravel())[-4:]].mean(0)
    h, w = lum.shape
    yy, xx = (np.mgrid[0:h * s, 0:w * s] + 0.5) / s
    v = np.exp(-((xx - cx) ** 2 + (yy - cy) ** 2) / rad ** 2)
    v *= np.clip(np.minimum.reduce([xx, yy, w - xx, h - yy]) / 1.5, 0, 1)
    out = np.dstack((v[..., None] * peak[None, None, :], np.full(v.shape, 255.0)))
    return Image.fromarray(out.astype(np.uint8), "RGBA")


def runs(b):
    out, start = [], None
    for i, v in enumerate(list(b) + [False]):
        if v and start is None:
            start = i
        if not v and start is not None:
            out.append((start, i))
            start = None
    return out


def draw_grid(src, rows, pitch, font_path, digit_font_path, s, cap=23):
    """Font atlas on a fixed grid. Every glyph is drawn at ONE scale (capital height = <cap> texels) on the row's
    baseline and centred where the original glyph is centred, so the game's spacing still fits. Nothing is drawn
    outside a glyph's own cell: no fringe from a neighbour shows at the cell edges."""
    w, h = src.size
    vis = np.asarray(src.getchannel("A")) > 80
    out = np.zeros((h * s, w * s, 4), np.uint8)
    out[..., :3] = 255
    font = ImageFont.truetype(font_path, 256)
    _, top, _, bot = font.getbbox("H")
    k = cap * s / (bot - top)
    font = ImageFont.truetype(font_path, max(8, round(256 * k)))
    dfont = ImageFont.truetype(digit_font_path, 256)
    _, top, _, bot = dfont.getbbox("0")
    dfont = ImageFont.truetype(digit_font_path, max(8, round(256 * cap * s / (bot - top))))
    cell = pitch * s
    for j, text in enumerate(rows):
        spans = runs(vis[j * pitch:(j + 1) * pitch].any(0))
        centres = [(a + b) / 2 * s for a, b in spans] if len(spans) == len(text) else                   [(i + 0.5) * cell for i in range(len(text))]
        base = j * cell + cap * s
        for i, ch in enumerate(text):
            g = Image.new("L", (cell, cell), 0)
            d = ImageDraw.Draw(g)
            if ch == "@":      # END key: a box with the word stepping down
                t = max(2, s // 2)
                d.rectangle((s, s, cell - 2 * s, cell - 2 * s), outline=255, width=t)
                small = ImageFont.truetype(font_path, round(8.5 * s))
                for n, c in enumerate("END"):
                    d.text(((3.6 + 5.2 * n) * s, (2.6 + 3.9 * n) * s), c, font=small, fill=255)
            elif ch in "<>":   # arrows
                m, y = cell / 2, cap * s / 2 + s
                pts = [(1.0, 0), (9.5, -7.5), (9.5, -2.6), (25.0, -2.6), (25.0, 2.6), (9.5, 2.6), (9.5, 7.5)]
                if ch == ">":
                    pts = [(pitch - x, yy) for x, yy in pts]
                d.polygon([(x * s, y + yy * s) for x, yy in pts], fill=255)
            else:
                f = dfont if ch.isdigit() else font
                l, _, r, _ = f.getbbox(ch)
                big = Image.new("L", (r - l + 8, cell * 3), 0)
                ImageDraw.Draw(big).text((4 - l, cell + cap * s), ch, font=f, fill=255, anchor="ls")
                bb = big.getbbox()
                if bb is None:
                    continue
                # the cell is rows cell..2*cell of <big>; a glyph that sticks out (underscore, comma) is moved in
                shift = max(0, cell - bb[1]) if bb[1] < cell else min(0, 2 * cell - bb[3])
                big = big.crop((0, cell - shift, big.width, 2 * cell - shift))
                big = big.crop((bb[0], 0, bb[2], cell))
                if big.width > cell - s:   # too wide for the cell: narrow it
                    big = big.resize((cell - s, cell), Image.LANCZOS)
                g.paste(big, (int(np.clip(centres[i] - i * cell - big.width / 2, 0, cell - big.width)), 0))
            x0 = int(np.clip(round(centres[i] - cell / 2), 0, w * s - cell)) if ch in "@<>" else i * cell
            y0 = j * cell
            hh = min(cell, h * s - y0)
            out[y0:y0 + hh, x0:x0 + cell] = np.maximum(out[y0:y0 + hh, x0:x0 + cell], paint(g, (255, 255, 255), s)[:hh])
    return Image.fromarray(out, "RGBA")


def to_pack(im):
    a = np.asarray(im).copy()
    a[..., 3] = np.minimum(np.round(a[..., 3] / 255.0 * 128), 128)
    return Image.fromarray(a, "RGBA")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("hdsrc")
    ap.add_argument("hdpack")
    ap.add_argument("--font", required=True, help="labels")
    ap.add_argument("--digit-font", help="digits (needs lining figures; default: --font)")
    ap.add_argument("--name-font", help="name font atlas (capitals, digits; default: --font)")
    ap.add_argument("--scale", type=int, default=8)
    ap.add_argument("--write", action="store_true")
    ap.add_argument("--sheet")
    ap.add_argument("--backup")
    a = ap.parse_args()
    backup = a.backup or a.hdpack.rstrip("/\\") + "_bak_hud"
    pairs = []
    for key, (kind, text, pitch) in JOBS.items():
        p = os.path.join(a.hdsrc, key + ".png")
        if not os.path.exists(p):
            print("missing source", key)
            continue
        src = Image.open(p).convert("RGBA")
        src.putalpha(src.getchannel("A").point(lambda v: min(255, v * 2)))   # pack alpha -> 0..255
        if kind == "flare":
            new = draw_flare(src, text, a.scale)
        elif kind == "glow":
            new = draw_glow(src, a.scale)
        elif kind == "grid":
            new = draw_grid(src, text, pitch, a.name_font or a.font, a.digit_font or a.name_font or a.font, a.scale)
        else:
            new = draw_text(src, kind, text, pitch, a.font, a.digit_font or a.font, a.scale)
        pairs.append((src, new))
        if a.write:
            dst = os.path.join(a.hdpack, key + ".png")
            os.makedirs(backup, exist_ok=True)
            if os.path.exists(dst) and not os.path.exists(os.path.join(backup, key + ".png")):
                shutil.copy2(dst, os.path.join(backup, key + ".png"))
            to_pack(new).save(dst + ".tmp", "PNG")
            os.replace(dst + ".tmp", dst)
    if a.sheet:
        k = 4
        wmax = max(s.width for s, _ in pairs) * k
        sheet = Image.new("RGB", (wmax, sum(s.height * k * 2 + 8 for s, _ in pairs)), (40, 20, 60))
        y = 0
        for s, n in pairs:
            for im in (s.resize((s.width * k, s.height * k), Image.NEAREST), n.resize((s.width * k, s.height * k), Image.LANCZOS)):
                bg = Image.new("RGBA", im.size, (40, 20, 60, 255))
                bg.alpha_composite(im)
                sheet.paste(bg.convert("RGB"), (0, y))
                y += im.height
            y += 8
        sheet.save(a.sheet)
    print(len(pairs), "textures", "written" if a.write else "(preview only)")


if __name__ == "__main__":
    main()
