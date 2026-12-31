"""The clouds: poison gas of a barrel (fx_gas.png), the acid potion (fx_acid_burst.png), its shield (fx_acid_shield.png: a ring that
rolls round the hero) and the dust of broken generators (fx_dust.png), 64 pictures each in a sheet of 8 x 8.
A heap of puffs, with smaller puffs on them, is filled into a block of density, lit from above and looked through from the
front, 38 degrees down as in the game.   python tools/items/make_cloud.py <out dir> [gas] [acid] [shield] [dust] [--pic 256]

Colours are stored multiplied with the alpha (drawn with ONE / 1 - alpha).
"""
import math
import os
import sys
from concurrent.futures import ProcessPoolExecutor

import numpy as np
from PIL import Image

# wide / high: size of the heap (1 = half the picture); big: number of large puffs; grow, gone: pictures where it is full size and starts to go
KIND = {
    'gas': dict(file='fx_gas', seed=4, wide=.62, high=.17, big=17, r=.21, grow=22, gone=42, alpha=.94,
                ramp=[(.01, .10, .02), (.03, .27, .03), (.08, .48, .05), (.16, .66, .08), (.38, .86, .20)]),
    'acid': dict(file='fx_acid_burst', seed=11, wide=.60, high=.24, big=30, r=.19, grow=26, gone=40, alpha=.90,
                 ramp=[(.03, .13, .0), (.09, .33, .01), (.20, .56, .02), (.34, .74, .05), (.58, .92, .18)]),
    'shield': dict(file='fx_acid_shield', seed=23, ring=.62, wide=.62, high=.10, big=26, r=.125, grow=7, gone=54, alpha=.88,
                   ramp=[(.02, .12, .0), (.07, .34, .01), (.18, .60, .02), (.38, .84, .06), (.66, 1, .24)]),
    'dust': dict(file='fx_dust', seed=8, wide=.44, high=.34, big=15, r=.23, grow=30, gone=26, alpha=.80,
                 ramp=[(.07, .055, .045), (.17, .14, .115), (.31, .265, .22), (.47, .41, .345), (.63, .56, .48)]),
}
DEPTH = 96
MID = {'acid': -.06, 'shield': -.10, 'gas': -.06}
PITCH = math.radians(38)


def noise(seed, n=96):
    rng = np.random.default_rng(seed); out = np.zeros((n, n, n), np.float32)
    for s, w in ((7, 1), (3.5, .55), (1.7, .3)):
        w2 = np.fft.fftfreq(n) ** 2; low = np.exp(-2 * (math.pi * s) ** 2 * (w2[:, None, None] + w2[None, :, None] + w2[None, None, :]))
        q = np.fft.ifftn(np.fft.fftn(rng.standard_normal((n, n, n))) * low).real.astype(np.float32); out += w * q / q.std()
    return out / out.std()


def sample(n, axes):
    """The repeating block n at the crossings of three axes, straight lines in between."""
    for j, a in enumerate(axes):
        i = np.floor(a).astype(int); w = (a - i).astype(np.float32).reshape([-1 if q == j else 1 for q in range(3)])
        n = np.take(n, i % 96, j) * (1 - w) + np.take(n, (i + 1) % 96, j) * w
    return n


def puffs(k, i):
    """Centres (across, up the picture, towards the viewer) and radii in picture i."""
    rng = np.random.default_rng(k['seed'])
    g = 1 - (1 - min(1, (i + 2) / k['grow'])) ** 2.6; late = i / 63
    out = []
    for n in range(k['big']):
        a, d = n * 2.39996 + rng.uniform(-.2, .2), math.sqrt((n + .4) / k['big'])
        h = k['high'] * (1 - d * d) * rng.uniform(.6, 1.1); r = k['r'] * rng.uniform(.8, 1.2) * (1.12 - .4 * d)
        spin = .35 * late * (1 if n % 2 else -.6)
        if k.get('ring'):      # one lap in the whole time, every puff bobbing
            a, d = 2 * math.pi * (n + rng.uniform(-.3, .3)) / k['big'], rng.uniform(.93, 1.07); spin = 5.2 * late; h = k['high'] * (.6 + .6 * math.sin(n * 2.4 + 16 * late)); r = k['r'] * rng.uniform(.75, 1.2)
        x, y, z = k['wide'] * d * math.cos(a + spin) * g, k['wide'] * d * math.sin(a + spin) * g, (h + r * .5) * g + .07 * late
        r *= (.35 + .65 * g) * (1 + .10 * late)
        L = [(x, y, z, r)]
        for _ in range(9):      # the cauliflower: small puffs on the large one, slowly turning over
            u, v = rng.uniform(0, 2 * math.pi), rng.uniform(-.2, 1); u += 1.3 * late * rng.choice((-1, 1)); q = math.sqrt(1 - v * v); s = r * rng.uniform(.26, .58)
            L.append((x + r * .80 * q * math.cos(u), y + r * .80 * q * math.sin(u), z + r * .80 * v, s))
        for x, y, z, r in L:
            out.append((x, z * math.cos(PITCH) + y * math.sin(PITCH), z * math.sin(PITCH) - y * math.cos(PITCH), r))
    return out


def picture(job):
    name, i, pic = job
    k = KIND[name]; e = 2 / pic
    f = np.full((DEPTH, pic, pic), -1, np.float32)      # how deep inside a puff
    ax = (np.arange(pic, dtype=np.float32) + .5) * e - 1; ez = 2 / DEPTH; az = (np.arange(DEPTH, dtype=np.float32) + .5) * ez - 1
    mid = MID.get(name, -.16)      # the heap sits a little under the middle of the picture
    for x, up, z, r in puffs(k, i):
        up += mid; R = r + .20
        x0, x1 = np.searchsorted(ax, (x - R, x + R)); y0, y1 = np.searchsorted(ax, (-up - R, -up + R)); z0, z1 = np.searchsorted(az, (-z - R, -z + R))
        d = np.sqrt((az[z0:z1, None, None] + z) ** 2 + (ax[None, y0:y1, None] + up) ** 2 + (ax[None, None, x0:x1] - x) ** 2)
        s = f[z0:z1, y0:y1, x0:x1]; np.maximum(s, r - d, out=s)
    n = noise(k['seed'] + 100); t = i * .22
    q = sample(n, (np.arange(DEPTH) * ez * 30, np.arange(pic) * e * 30 + t, np.arange(pic) * e * 30))
    q2 = sample(n, (np.arange(DEPTH) * ez * 85 + 7, np.arange(pic) * e * 85 + 2.2 * t, np.arange(pic) * e * 85 + 31))      # fine wisps
    go = max(0, (i - k['gone']) / (63 - k['gone']))
    f += q * (.036 + .04 * go) + q2 * (.030 + .02 * go) - .02 - .13 * go ** 1.3
    d = np.clip(f / (.13 + .08 * go), 0, 1) * np.clip(1 + .45 * q2, .25, 2) * (1 - go) ** .7
    dark = np.zeros_like(d); row = np.zeros((DEPTH, pic), np.float32)      # light from above, the left and the viewer
    for y in range(pic):
        row = row * .35 + np.roll(row, 1, 1) * .40 + np.roll(row, 1, 0) * .25; row[0] = 0
        dark[:, y] = row; row = row * .992 + d[:, y] * e
    light = np.exp(-dark * 7.5) * .78 + .22 * np.exp(-dark * 1.6)
    a = 1 - np.exp(-d * ez * 17); T = np.cumprod(1 - a, 0); T = np.concatenate([np.ones_like(T[:1]), T[:-1]])
    A = (T * a).sum(0); L = (T * a * light).sum(0) / np.maximum(A, 1e-4)
    C = np.array(k['ramp']); v = np.clip((L - .10) / .86, 0, 1) ** 1.15
    c = np.stack([np.interp(v, np.linspace(0, 1, 5), C[:, j]) for j in range(3)], -1)
    edge = np.clip((1 - np.maximum(abs(ax)[None], abs(ax)[:, None])) / .06, 0, 1)
    A = A * edge * k['alpha'] * min(1, (63 - i) / 6)
    return (np.clip(np.concatenate([c * A[..., None], A[..., None]], -1), 0, 1) * 255 + .5).astype(np.uint8)


def main(a):
    pic = int(a[a.index('--pic') + 1]) if '--pic' in a else 256
    with ProcessPoolExecutor(8) as ex:
        for name in [n for n in a[1:] if n in KIND] or list(KIND):
            out = np.zeros((8 * pic, 8 * pic, 4), np.uint8)
            for i, p in enumerate(ex.map(picture, [(name, i, pic) for i in range(64)])):
                out[i // 8 * pic:(i // 8 + 1) * pic, i % 8 * pic:(i % 8 + 1) * pic] = p
            Image.fromarray(out, 'RGBA').save(os.path.join(a[0], KIND[name]['file'] + '.png'), optimize=True)


if __name__ == '__main__':
    main(sys.argv[1:])
