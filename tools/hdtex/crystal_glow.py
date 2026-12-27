"""The rays around the crystals (one picture, seven palettes). The upscaler made thin needles of the original's blurred rays, brighter
than the original too: a sharp, restless star around every crystal, worst in orange and red (a player's report). Here the original's
shape is enlarged smoothly, the rays run into each other, and the light is the original's (the warm palette 20 percent less).

usage: python crystal_glow.py <hdsrc dir> <out dir> [--soft 5.0] [--warm 0.8]
"""
import argparse
import glob
import os
import cv2
import numpy as np

KEY = '7977d59c91b12f29'
WARM = 'fea7d0888e5bf5ed'
ap = argparse.ArgumentParser()
ap.add_argument('src'); ap.add_argument('out')
ap.add_argument('--soft', type=float, default=5.0, help='blur across the rays, pixels of the 128 wide picture')
ap.add_argument('--warm', type=float, default=0.8)
a = ap.parse_args()
os.makedirs(a.out, exist_ok=True)
for f in sorted(glob.glob(os.path.join(a.src, KEY + '-*.png'))):
    i = cv2.imread(f, -1).astype(np.float32)
    al = np.concatenate([i[..., 3]] * 3, 1)                               # the picture repeats sideways
    al = cv2.resize(al, (384, 128), interpolation=cv2.INTER_CUBIC)
    al = cv2.GaussianBlur(al, (0, 0), sigmaX=a.soft, sigmaY=1.5)[:, 128:256] / 255
    if WARM in f:
        al *= a.warm
    rgb = np.median(i[i[..., 3] > 8][:, :3], axis=0)                      # one flat colour, the shape is all in alpha
    o = np.dstack([np.full((128, 128), c, np.float32) for c in rgb] + [np.clip(al, 0, 1) * 128])
    cv2.imwrite(os.path.join(a.out, os.path.basename(f)), o.round().astype(np.uint8))
    print(os.path.basename(f), 'alpha max', int(o[..., 3].max()))
