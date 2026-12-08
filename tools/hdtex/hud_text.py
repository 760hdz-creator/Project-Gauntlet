"""HUD lettering and light effects for the HD pack, drawn in code (no game art is used as a picture source).

usage: python hud_text.py <hdsrc> <hdpack> --font <ttf> [--scale 8] [--write] [--sheet out.png] [--backup dir]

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
#   digits: ten cells of <pitch> texels from x = 0; label: one word in the bounding box of the original
JOBS = {
    "85a83305f4019e3b-5b3b4b602f23f800-000011d3": ("digits", "0123456789", 8),
    "9d54f076767078ef-bc7fb1d37661e12f-000011d3": ("digits", "0123456789", 11),
    "af163401b52356f4-5b3b4b602f23f800-000011d3": ("digits", "0123456789", 8),
    "35abbc3954675ecd-5cdc3dcad84eb507-00000d94": ("label", "HEALTH", None),
    "72221263f253b696-a68ce69fb42d09f7-00000d54": ("label", "GOLD", None),
    "b182499b16f9a46a-a68ce69fb42d09f7-00000d54": ("label", "LEVEL", None),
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
        k = 8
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
