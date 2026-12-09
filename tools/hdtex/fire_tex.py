"""Our own HD fire texture for the flames (no AI, no game art): a seamless turbulent fire pattern.

The braziers and torches draw a flame mesh that scrolls one small fire texture (POWERUPS bank, 32x32, key
8fef73ef4fce1efb-d5d13119b38aeef5-00001553). This draws a replacement: periodic fractal noise, domain-warped and
stretched upward into flame tongues, coloured with a fire ramp, its average colour matched to the original so the
game's lighting and blending look the same, only sharper and livelier.

usage: python fire_tex.py <hdsrc dir> <out dir> [--size 512] [--preview]
"""
import argparse
import os
import numpy as np
from PIL import Image

KEYS = ['8fef73ef4fce1efb-d5d13119b38aeef5-00001553']


def periodic_noise(n, rng, beta, stretch=(1.0, 1.0)):
    """Seamless noise: white noise filtered in frequency space (1/f^beta), so it wraps on both axes."""
    f = np.fft.fftfreq(n)
    fy, fx = np.meshgrid(f * stretch[0], f * stretch[1], indexing='ij')
    r = np.sqrt(fx * fx + fy * fy)
    r[0, 0] = 1.0
    spec = np.fft.fft2(rng.standard_normal((n, n))) / r ** beta
    spec[0, 0] = 0
    x = np.real(np.fft.ifft2(spec))
    return (x - x.mean()) / x.std()


def warp(img, dx, dy):
    n = img.shape[0]
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float32)
    y = (yy + dy) % n; x = (xx + dx) % n
    y0, x0 = np.floor(y).astype(int), np.floor(x).astype(int)
    fy, fx = y - y0, x - x0
    y1, x1 = (y0 + 1) % n, (x0 + 1) % n
    return (img[y0, x0] * (1 - fx) * (1 - fy) + img[y0, x1] * fx * (1 - fy) + img[y1, x0] * (1 - fx) * fy + img[y1, x1] * fx * fy)


def fire(n, seed=7):
    rng = np.random.default_rng(seed)
    base = periodic_noise(n, rng, 2.0, (1.0, 0.4))          # tall shapes: tongues going up
    detail = periodic_noise(n, rng, 1.4, (1.0, 0.5))
    wx, wy = periodic_noise(n, rng, 2.0) * n * 0.035, periodic_noise(n, rng, 2.0) * n * 0.06
    t = warp(base + 0.2 * detail, wx, wy)
    ridged = 1.0 - np.abs(np.tanh(t * 0.9))                   # bright licks along the folds
    v = np.clip(0.55 * ridged + 0.45 * (0.5 + 0.25 * t), 0, 1)
    return v ** 1.4


def ramp(v):
    stops = np.array([0.0, 0.25, 0.5, 0.75, 1.0])
    cols = np.array([[0.10, 0.01, 0.00], [0.55, 0.08, 0.01], [0.95, 0.38, 0.04], [1.00, 0.72, 0.20], [1.00, 0.95, 0.70]])
    return np.dstack([np.interp(v, stops, cols[:, c]) for c in range(3)])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('src'); ap.add_argument('out')
    ap.add_argument('--size', type=int, default=512)
    ap.add_argument('--preview', action='store_true', help='0..255 alpha (viewing), else pack scale (0x80 = 1.0)')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    for i, k in enumerate(KEYS):
        src = np.asarray(Image.open(os.path.join(a.src, k + '.png')).convert('RGBA'), np.float32) / 255.0
        v = fire(a.size, 7 + i)
        rgb = ramp(v)
        rgb *= (src[..., :3].mean((0, 1)) / np.maximum(rgb.mean((0, 1)), 1e-4))[None, None, :]   # same average colour
        al = src[..., 3].min() + (src[..., 3].max() - src[..., 3].min()) * v
        al *= src[..., 3].mean() / al.mean()
        al = al * 255.0 if a.preview else np.minimum(np.round(al * 128.0), 128.0)
        Image.fromarray(np.dstack((np.clip(rgb, 0, 1) * 255.0, al)).round().astype(np.uint8), 'RGBA').save(os.path.join(a.out, k + '.png'))
        print('wrote', k)


if __name__ == '__main__':
    main()
