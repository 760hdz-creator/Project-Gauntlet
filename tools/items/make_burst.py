"""The two potion bursts that are drawn, not simulated: lightning and light.   python tools/items/make_burst.py <out dir>
Sheets of 8 x 8 pictures, colours multiplied with the alpha like those of bl_fx.py. The ground is seen from 38 degrees above."""
import math
import os
import random
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

P, S, N = 256, 2, 64
W = P * S
G = math.sin(math.radians(38))      # a circle on the ground is this flat
UP = math.cos(math.radians(38))
yy, xx = np.mgrid[0:W, 0:W]
X, Y = (xx + .5) / W * 2 - 1, (yy + .5) / W * 2 - 1      # -1..1, the middle of the ground is (0, .08)
CY = .08


def at(a, r, h=0.0):
    return ((r * math.cos(a) + 1) * W / 2, (CY + r * math.sin(a) * G - h * UP + 1) * W / 2)


def blur(a, r):
    return np.asarray(Image.fromarray((np.clip(a, 0, 1) * 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(r * S)), np.float32) / 255


def path(rng, a, b, rough, n=5):
    p = [a, b]
    for k in range(n):
        q = [p[0]]
        for u, v in zip(p, p[1:]):
            L = math.dist(u, v); q += [((u[0] + v[0]) / 2 + rng.gauss(0, rough) * L, (u[1] + v[1]) / 2 + rng.gauss(0, rough) * L), v]
        p = q
    return p


def bolt(d, rng, p, w, depth=0):
    for i, (u, v) in enumerate(zip(p, p[1:])):
        k = 1 - .75 * i / len(p)
        d.line([u, v], fill=255, width=max(1, int(w * k * S + .5)))
    if depth < 2:
        for _ in range(3 - depth):
            i = rng.randrange(len(p) // 5, len(p) - 2); u = p[i]; e = p[-1]
            a = math.atan2(e[1] - u[1], e[0] - u[0]) + rng.choice((-1, 1)) * rng.uniform(.4, .9); L = math.dist(u, e) * rng.uniform(.35, .7)
            bolt(d, rng, path(rng, u, (u[0] + L * math.cos(a), u[1] + L * math.sin(a) * .8), .13, 4), w * .55, depth + 1)


def ring(r, w, flat=G, cy=CY):
    q = np.hypot(X, (Y - cy) / flat)
    return np.exp(-((q - r) / w) ** 2)


def lightning(i):
    t = i / (N - 1)
    rng = random.Random(100 + i // 2)      # a new set of bolts every other picture
    env = min(1, t / .06) * max(0, 1 - max(0, t - .62) / .34)
    core = Image.new('L', (W, W)); d = ImageDraw.Draw(core)
    reach = .30 + .62 * min(1, t / .22) ** .7
    if env > 0:
        n = 9 if t < .7 else 5
        for k in range(n):      # over the ground
            a = 2 * math.pi * (k + rng.uniform(-.3, .3)) / n
            bolt(d, rng, path(rng, at(a, .05, .10), at(a, reach * rng.uniform(.8, 1)), .12), 3.2)
        for k in range(3):      # out of the sky, in the first half
            if t < .5 and rng.random() < .75:
                a = rng.uniform(0, 7); r = rng.uniform(.1, .55); q = at(a, r)
                bolt(d, rng, path(rng, (q[0] + rng.uniform(-.12, .12) * W, 0), q, .07), 4.0)
    c = np.asarray(core, np.float32) / 255
    g1, g2, g3 = blur(c, 1.2), blur(c, 5) * 2.2, blur(c, 16) * 2.4
    shock = ring(.10 + .9 * min(1, t / .45), .05) * max(0, 1 - t / .5)
    ball = np.exp(-(np.hypot(X, Y - CY + .10) / (.17 + .03 * rng.random())) ** 2) * (.9 if t < .7 else .9 * (1 - (t - .7) / .3))
    flash = np.exp(-(np.hypot(X, (Y - CY) / G) / .65) ** 2) * (.55 * max(0, 1 - t / .12) + .16 * rng.random() * env)
    rgb = np.zeros((W, W, 3), np.float32)
    for k, (a, b, e, s, q, f) in enumerate(((.95, .22, .10, .25, .55, .30), (.98, .50, .22, .55, .75, .45), (1, 1.0, .75, 1, 1, .9))):
        rgb[..., k] = (g1 * a + g2 * b * .8 + g3 * e * .7) * env + shock * s * .8 + ball * q + flash * f
    return rgb, np.zeros((W, W), np.float32)


def light(i):
    t = i / (N - 1)
    rng = random.Random(7)
    ang = np.arctan2((Y - CY) / G, X); q = np.hypot(X, (Y - CY) / G)
    rays = np.zeros_like(X)
    for k in range(26):      # beams that lean outwards from the ground, turning slowly
        a = 2 * math.pi * (k + rng.uniform(-.35, .35)) / 26 + t * .7; w = rng.uniform(.02, .055); L = rng.uniform(.65, 1.0) * min(1, .25 + t / .25); s0 = rng.uniform(.5, 1)
        dx, dy = math.cos(a), math.sin(a) * G - .42 * UP; m = math.hypot(dx, dy); dx, dy = dx / m, dy / m
        u, v = X * dx + (Y - CY) * dy, -X * dy + (Y - CY) * dx
        rays += s0 * np.exp(-(v / (w * (.25 + np.clip(u, 0, 1) * 1.3))) ** 2) * np.clip(u / .06, 0, 1) * np.clip((L - u) / (.45 * L), 0, 1)
    e = max(0, 1 - max(0, t - .45) / .5)
    r1 = .06 + .92 * (1 - (1 - min(1, t / .62)) ** 2)
    rg = ring(r1, .035) * 1.0 + ring(r1 * .93, .10) * .45 + ring(r1 * .62, .018) * .5
    rg = rg * (.75 + .25 * np.sin(ang * 24 + t * 9)) * max(0, 1 - max(0, t - .5) / .4)
    floor = np.exp(-(q / (.75 * r1 + .1)) ** 2) * .28 * e
    col = np.exp(-(X / (.085 + .02 * math.sin(t * 40))) ** 2) * np.clip((CY + .03 - Y) / .05, 0, 1) * np.clip((Y + 1) / .55, 0, 1) * .95 * min(1, t / .08) * e      # the pillar in the middle
    core = np.exp(-(np.hypot(X, Y - CY + .06) / .16) ** 2) * e
    sp = Image.new('L', (W, W)); d = ImageDraw.Draw(sp)
    for k in range(70):      # sparks that rise
        a, r, h0, v, b = rng.uniform(0, 6.3), rng.uniform(.08, .85), rng.uniform(0, .1), rng.uniform(.3, .9), rng.uniform(0, .35)
        u = (t - b) / .55
        if 0 < u < 1:
            x, y = at(a + u * .5, r * min(1, .3 + t * 1.6), h0 + v * u); z = 3.4 * S * math.sin(math.pi * u) * (.6 + .4 * math.sin(k + t * 60))
            if z > .5:
                d.polygon([(x, y - z), (x + z * .22, y - z * .22), (x + z, y), (x + z * .22, y + z * .22), (x, y + z), (x - z * .22, y + z * .22), (x - z, y), (x - z * .22, y - z * .22)], fill=255)
    s = np.asarray(sp, np.float32) / 255; s = s + blur(s, 3) * 1.6
    rgb = np.zeros((W, W, 3), np.float32)
    for k, (a, b, f, c, g, m) in enumerate(((.95, 1, 1, 1, 1, 1), (.80, .86, .78, .93, .92, .9), (.42, .45, .30, .70, .70, .55))):
        rgb[..., k] = rays * a * .55 * e + rg * b + floor * f + col * c + core * g + s * m
    return rgb, np.zeros((W, W), np.float32)


def sheet(fn, path_):
    out = Image.new('RGBA', (8 * P, 8 * P))
    r = np.hypot(X, Y); edge = np.clip((1 - r) / .16, 0, 1)
    for i in range(N):
        rgb, a = fn(i)
        rgb = 1 - np.exp(-1.35 * rgb * edge[..., None])
        a = np.maximum(a, rgb.max(-1) * .35)      # covers a little, so that it also shows on a bright floor
        if i == N - 1:
            rgb *= 0; a *= 0
        im = Image.fromarray((np.dstack([rgb, a]) * 255 + .5).astype(np.uint8), 'RGBA')
        ch = [c.resize((P, P), Image.LANCZOS) for c in im.split()]
        out.paste(Image.merge('RGBA', ch), (i % 8 * P, i // 8 * P))
    out.save(path_, optimize=True)


if __name__ == '__main__':
    for n in sys.argv[2:] or ('lightning', 'light'):
        sheet({'lightning': lightning, 'light': light}[n], os.path.join(sys.argv[1], 'fx_%s_burst.png' % n))
