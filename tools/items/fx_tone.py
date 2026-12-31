"""Colours of the simulated effects: raw renders (<work>/fx_<name>.npz of bl_fx.py) -> sheets.  python tools/items/fx_tone.py <work> <out dir> <name>..."""
import os
import sys

import numpy as np
from PIL import Image

FILE = {'fire': 'fire_burst'}
FLAME = np.array([(0, 0, 0), (.30, .02, 0), (.72, .10, .01), (.98, .32, .03), (1, .60, .10), (1, .84, .36), (1, .97, .78)])
AT = np.array([0, .10, .26, .46, .66, .84, 1])


def ramp(v, col, at):
    return np.stack([np.interp(v, at, col[:, k]) for k in range(3)], -1)


def soft(m, r):
    """m (h, w) blurred over about r pixels."""
    n = m.shape[0]; f = np.fft.rfftfreq(n), np.fft.fftfreq(n)
    return np.fft.irfft2(np.fft.rfft2(m) * np.exp(-2 * (np.pi * r) ** 2 * (f[1][:, None] ** 2 + f[0][None] ** 2)), s=m.shape).astype(np.float32)


def tone(name, raw):
    n, pic = raw.shape[0], raw.shape[1]
    yy, xx = np.mgrid[0:pic, 0:pic]
    edge = np.clip((1 - np.hypot(xx + .5 - pic / 2, yy + .5 - pic / 2) / (pic / 2)) / .2, 0, 1) ** .8
    out = np.zeros((8 * pic, 8 * pic, 4), np.float32)
    lum = raw[..., :3].max(-1)
    for i in range(n):
        c, a, L = raw[i, ..., :3].astype(np.float32), np.clip(raw[i, ..., 3], 0, 1).astype(np.float32), lum[i].astype(np.float32)
        f = np.clip((c[..., 0] - c[..., 2]) / np.maximum(c[..., 0], 1e-4) * 2.2 - .7, 0, 1) * np.clip(L / .05, 0, 1)      # flame, not smoke
        v = 1 - np.exp(-L * {'explosion': .60, 'fire': .50}[name])
        q = ramp(v, FLAME, AT) * f[..., None] + np.clip(c, 0, 1) ** .6 * (1 - f[..., None])
        a = a * (.35 + .65 * (1 - f)) * (1 if name == 'explosion' else .7)      # flames add light, smoke covers
        # the smoke is a noisy render, and sharpening makes the grain plain to see: smoke is blurred, flames stay crisp
        near = raw[max(0, i - 1):i + 2].astype(np.float32).mean(0); R = 2 + 5 * i / n; hot = f[..., None]
        dark = 1 - np.clip(soft(f, 1.2), 0, 1); w = soft(dark, R) + 1e-3      # only from where no flame is: no glow of theirs in the smoke
        qs = np.stack([np.clip(soft(near[..., j] * dark, R) / w, 0, 1) for j in range(3)], -1) ** .6; sa = np.clip(soft(np.clip(near[..., 3], 0, 1) * dark, R) / w, 0, 1)
        q = ramp(v, FLAME, AT) * hot + qs * (1 - hot); a = (np.clip(c[..., 0] * 0 + raw[i, ..., 3].astype(np.float32), 0, 1) * f * (.35 if name == 'explosion' else .85) + sa * (1 - f)) * (1 if name == 'explosion' else .7); q[..., :] *= (np.clip(a * 4, 0, 1)[..., None] * (1 - hot) + hot)
        t = i / (n - 1); fade = min(1, (1 - t) / (.45 if name == 'explosion' else .3)) ** 1.5
        e = (edge * fade)[..., None]
        out[i // 8 * pic:(i // 8 + 1) * pic, i % 8 * pic:(i % 8 + 1) * pic] = np.concatenate([np.clip(q, 0, 1), a[..., None]], -1) * e
        z = out[i // 8 * pic:(i // 8 + 1) * pic, i % 8 * pic:(i % 8 + 1) * pic]; z *= np.clip((z.max(-1, keepdims=True) - .012) / .05, 0, 1)      # no steps in the last faint rest
    return Image.fromarray((np.clip(out, 0, 1) * 255 + .5).astype(np.uint8), 'RGBA')


if __name__ == '__main__':
    for n in sys.argv[3:]:
        tone(n, np.load(os.path.join(sys.argv[1], 'fx_%s.npz' % n))['raw']).save(os.path.join(sys.argv[2], 'fx_%s.png' % FILE.get(n, n)), optimize=True)
