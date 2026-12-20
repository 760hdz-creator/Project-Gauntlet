"""Soft smoke sprite for the HD pack: python smoke_tex.py <source dir> <pack dir> [--backup <dir>]

The upscaler turned the soft puff of the Cliff's lava falls (levelB3, 32x32, one flat colour, the shape is in the
alpha) into hard horizontal streaks; a dozen of them on top of each other showed as a scratched column. This one is the
original alpha enlarged 4x smoothly, with the same mean opacity. Output alpha is in pack scale (0x80 = opaque).
"""
import argparse, shutil
from pathlib import Path
import numpy as np
from PIL import Image
from scipy import ndimage as ndi

KEYS = ["3117b0105535e2cf-b3c613280c7b201-00001553"]

def soft(src):
    o = np.asarray(Image.open(src).convert("RGBA")).astype(float)
    a = o[..., 3]
    rgb = o[..., :3][a > 0].mean(0)
    b = ndi.zoom(np.pad(a, 4), 4, order=3, grid_mode=True, mode="grid-constant")[16:-16, 16:-16]
    b = np.clip(ndi.gaussian_filter(b, 2.5), 0, 255)
    b *= a.mean() / b.mean()
    return Image.fromarray(np.dstack([np.full(b.shape, c) for c in rgb] + [b / 2]).round().astype(np.uint8))

if __name__ == "__main__":
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("src", type=Path); ap.add_argument("pack", type=Path); ap.add_argument("--backup", type=Path)
    a = ap.parse_args()
    for k in KEYS:
        dst = a.pack / (k + ".png")
        if a.backup and dst.exists() and not (a.backup / dst.name).exists():
            a.backup.mkdir(parents=True, exist_ok=True); shutil.copy2(dst, a.backup / dst.name)
        soft(a.src / (k + ".png")).save(dst)
        print("wrote", dst)
