"""Materials file helper: which texture is at a point of a GT_PBRPICK shot.

Run the game with GT_FX=1 GT_PBR=1 GT_PBRPICK=1 GT_FXLIGHT=0 GT_FXAO=0 GT_FXBLOOM=0 GT_SHARPEN=0 and GT_SHOT, then
    python tools/pbr_pick.py <game log> <shot.bmp> x,y [x,y ...]
prints the content hash of the texture under each point (a line for pbr_materials.txt)."""
import re, sys
from PIL import Image

log, shot, pts = sys.argv[1], sys.argv[2], sys.argv[3:]
cols = {}
for line in open(log, errors="replace"):
    m = re.search(r"\[pbr\] pick ([0-9A-F]{16}) colour ([0-9A-F]{6}) (\d+x\d+)", line)
    if m:
        cols[tuple(int(m.group(2)[i:i + 2], 16) for i in (0, 2, 4))] = (m.group(1), m.group(3))
im = Image.open(shot).convert("RGB")
for p in pts:
    x, y = (int(v) for v in p.split(","))
    c = im.getpixel((x, y))
    hit = cols.get(c)
    if not hit:   # soft edges, fog: the nearest logged colour, if close
        d, k = min((sum((a - b) ** 2 for a, b in zip(k, c)), k) for k in cols)
        if d <= 3 * 20 ** 2:
            hit = cols[k]
    print("%5d,%-5d %02X%02X%02X  %s" % (x, y, c[0], c[1], c[2], "%s  # %s" % hit if hit else "no texture with this colour"))
