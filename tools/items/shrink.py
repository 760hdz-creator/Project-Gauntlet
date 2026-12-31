"""Makes the pictures of the world items small (256 colours): python tools/items/shrink.py <folder>"""
import glob
import os
import sys

from PIL import Image

old = new = 0
for f in glob.glob(os.path.join(sys.argv[1], '*_0.png')):
    m = Image.open(f)
    if m.mode == 'P' or m.size[0] < 512:
        continue
    old += os.path.getsize(f)
    m.convert('RGB').quantize(256, dither=Image.Dither.FLOYDSTEINBERG).save(f, 'PNG', optimize=True)
    new += os.path.getsize(f)
print('%.1f MB -> %.1f MB' % (old / 2 ** 20, new / 2 ** 20))
