"""Our own HD fire texture for the flames (no AI, no game art): a seamless turbulent fire pattern.

The braziers and torches draw a flame mesh that scrolls one small fire texture (POWERUPS bank, 32x32, key
8fef73ef4fce1efb-d5d13119b38aeef5-00001553). This draws a replacement: periodic fractal noise, domain-warped and
stretched upward into flame tongues, coloured with a fire ramp, its average colour matched to the original so the
game's lighting and blending look the same, only sharper and livelier.

The flame itself is a different texture: a soft 64x64 puff (key a895c6f2377f4c19-ee14939c0156bf04-00001993) that the
game stacks about ten times, additively, in a rising column. Ten round blobs add up to a flat yellow-white teardrop.
sprite() draws a replacement puff: a flame tongue (wide round base, pointed top, noisy licks, red edge, yellow core)
with less total light (--flame-energy, default 1.1 of the original), so the column keeps its shape and colour.

usage: python fire_tex.py <hdsrc dir> <out dir> [--size 512] [--flame-energy 1.1] [--preview]
"""
import argparse
import os
import numpy as np
from PIL import Image

KEYS = ['8fef73ef4fce1efb-d5d13119b38aeef5-00001553']
SPRITES = ['a895c6f2377f4c19-ee14939c0156bf04-00001993']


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


def sprite(n, seed=11):
    """One flame tongue on a clear background: (intensity 0..1, alpha 0..1)."""
    rng = np.random.default_rng(seed)
    yy, xx = np.mgrid[0:n, 0:n].astype(np.float32) / (n - 1)
    noise = periodic_noise(n, rng, 1.7, (1.0, 0.35))                  # tall streaks
    fine = periodic_noise(n, rng, 1.2, (1.0, 0.5))
    wx = periodic_noise(n, rng, 2.2) * 0.05
    h = 1.0 - yy                                                       # 0 at the bottom, 1 at the top
    cx = 0.5 + wx * h * 1.5                                            # the tip sways
    half = 0.56 * np.clip(1.0 - h, 0, 1) ** 0.6 * np.clip(h / 0.18, 0, 1) ** 0.5 + 0.02   # round base, pointed top
    d = np.abs(xx - cx) / np.maximum(half, 1e-3)
    body = np.clip(1.0 - d, 0, 1) * np.clip((0.97 - h) / 0.2, 0, 1) * np.clip((h - 0.03) / 0.12, 0, 1)
    env = np.clip(1.0 - np.abs(xx - cx) / np.maximum(half * 1.6 + 0.04, 1e-3), 0, 1) ** 0.7   # licks stay near the body
    edge = np.clip(np.minimum.reduce([xx, 1 - xx, yy, 1 - yy]) / 0.08, 0, 1)                  # nothing at the borders
    licks = np.clip(body + (0.28 * noise * (0.3 + h) + 0.08 * fine) * env, 0, 1) * env * edge
    al = np.clip(licks * 1.25, 0, 1) ** 1.2
    core = np.clip(1.0 - np.abs(xx - cx) / np.maximum(half * 0.55, 1e-3), 0, 1) * np.clip(1.0 - h * 1.3, 0, 1)
    v = np.clip(0.40 * licks + 0.62 * core ** 0.8, 0, 1)   # more orange body, the white core stays small
    return v, al


def ramp(v):
    stops = np.array([0.0, 0.25, 0.5, 0.75, 1.0])
    cols = np.array([[0.10, 0.01, 0.00], [0.55, 0.08, 0.01], [0.95, 0.38, 0.04], [1.00, 0.72, 0.20], [1.00, 0.95, 0.70]])
    return np.dstack([np.interp(v, stops, cols[:, c]) for c in range(3)])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('src'); ap.add_argument('out')
    ap.add_argument('--size', type=int, default=512)
    ap.add_argument('--flame-energy', type=float, default=1.1, help='flame puff light vs the original (sum of rgb*alpha)')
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
    for i, k in enumerate(SPRITES):
        src = np.asarray(Image.open(os.path.join(a.src, k + '.png')).convert('RGBA'), np.float32) / 255.0
        n = a.size // 2
        v, al = sprite(n, 11 + i)
        rgb = ramp(v)
        e_src = (src[..., :3] * src[..., 3:]).mean((0, 1))               # light the original adds, per channel
        e_new = (rgb * al[..., None]).mean((0, 1))
        rgb *= (a.flame_energy * e_src.sum() / max(e_new.sum(), 1e-4))   # same total, keep our colour ramp
        over = rgb.max()
        if over > 1.0:                                                   # keep within 0..1: move the excess to alpha
            rgb /= over; al = np.clip(al * over, 0, 1)
        al = al * 255.0 if a.preview else np.minimum(np.round(al * 128.0), 128.0)
        Image.fromarray(np.dstack((np.clip(rgb, 0, 1) * 255.0, al)).round().astype(np.uint8), 'RGBA').save(os.path.join(a.out, k + '.png'))
        print('wrote', k, 'energy', round(float(e_src.sum()), 4))


if __name__ == '__main__':
    main()
