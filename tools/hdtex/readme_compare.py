"""Side-by-side pictures for the README: original on the left, HD pack on the right, yellow boxes with descriptions.

usage: python readme_compare.py <spec.json>          run from the repository root

The spec is a list of jobs:
  {"kind": "game", "old": a.bmp, "new": b.bmp, "out": x.jpg, "title": "...", "box": [x, y], "text": "..."}
      two game frames (1920x1080 engine shots), the HUD cut off at the bottom; the 480x270 area at "box"
      (in 1920x1080 pixels) is marked and shown enlarged below. "box_old" when the old frame sits elsewhere.
  {"kind": "tex", "out": x.jpg, "items": [[file name, "description"], ...]}
      texture files from out/hdsrc (original) and the layers out/hdpack_fx, out/hdpack_gen, out/hdpack (new)
  {"kind": "movie", "wmv": a.wmv, "gtm": b.gtm, "frame": n, "out": x.jpg, "title": "...", "box": [x, y], "text": "..."}
      one movie picture; the 400x300 area at "box" (in 1280x960 pixels) is marked and enlarged below
"""
import json
import os
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from movie_compare import gtm_frame, wmv_frame   # noqa: E402

YELLOW, BG, WHITE = (255, 215, 0), (18, 18, 22), (235, 235, 235)
W, GAP, TOP = 960, 10, 56
HUD_Y = 800                    # the HUD starts below this line in a 1920x1080 frame


def font(size, bold=True):
    return ImageFont.truetype('C:/Windows/Fonts/segoeui%s.ttf' % ('b' if bold else ''), size)


def tag(d, x, y, text, size=26, right=None):
    """Yellow text on black. The tag stays left of `right`."""
    f = font(size)
    w = d.textlength(text, font=f) + 18
    if right is not None:
        x = min(x, right - w)
    d.rectangle((x, y, x + w, y + size + 14), fill=(0, 0, 0))
    d.text((x + 9, y + 2), text, font=f, fill=YELLOW)


def sheet(height, left, right):
    s = Image.new('RGB', (2 * W + 3 * GAP, height), BG)
    d = ImageDraw.Draw(s)
    d.text((GAP + 4, 10), left, font=font(30), fill=WHITE)
    d.text((W + 2 * GAP + 4, 10), right, font=font(30), fill=YELLOW)
    return s, d


def pair(a, b, job, bw, bh, left, right):
    """Two pictures of the same size, the marked area of each enlarged below it."""
    vh = round(a.height * W / a.width)
    zh = round(bh * W / bw)
    s, d = sheet(TOP + vh + GAP + zh + GAP, left, right)
    k = W / a.width
    for im, ox, box, name in ((a, GAP, job.get('box_old', job['box']), 'original'), (b, W + 2 * GAP, job['box'], 'HD')):
        x, y = box
        s.paste(im.resize((W, vh), Image.LANCZOS), (ox, TOP))
        zy = TOP + vh + GAP
        s.paste(im.crop((x, y, x + bw, y + bh)).resize((W, zh), Image.LANCZOS), (ox, zy))
        d.rectangle((ox + x * k, TOP + y * k, ox + (x + bw) * k, TOP + (y + bh) * k), outline=YELLOW, width=4)
        d.rectangle((ox, zy, ox + W - 1, zy + zh - 1), outline=YELLOW, width=4)
        tag(d, ox + 12, zy + 12, 'Zoomed: ' + name if name == 'original' else job['text'])
    s.save(job['out'], quality=88)


def game(job):
    a, b = (Image.open(job[k]).convert('RGB').crop((0, 0, 1920, HUD_Y)) for k in ('old', 'new'))
    pair(a, b, job, 480, 270, job['title'] + ': original textures', job['title'] + ': HD pack')


def movie(job):
    a = wmv_frame(os.environ['FFMPEG_BIN'], job['wmv'], job['frame']).resize((1280, 960), Image.BICUBIC)
    pair(a, gtm_frame(job['gtm'], job['frame']), job, 400, 300, job['title'] + ': original (320 x 240)',
         job['title'] + ': HD (1280 x 960)')


def texture(path, opaque):
    a = np.asarray(Image.open(path).convert('RGBA'), np.float32)
    al = np.clip(a[..., 3:] / opaque, 0, 1)
    return Image.fromarray((a[..., :3] * al + 40 * (1 - al)).astype('uint8'))


def tex(job):
    h, cols = 470, 2                           # picture size, texture pairs next to each other
    n = job['items']
    rows = -(-len(n) // cols)
    cw = 2 * h + GAP                           # one pair: original | HD
    s = Image.new('RGB', (cols * cw + (cols + 1) * GAP * 2, TOP + rows * (h + 50 + GAP)), BG)
    d = ImageDraw.Draw(s)
    for c in range(cols):
        x = GAP * 2 + c * (cw + GAP * 2)
        d.text((x + 4, 10), 'Original', font=font(30), fill=WHITE)
        d.text((x + h + GAP + 4, 10), 'HD pack', font=font(30), fill=YELLOW)
    for i, (name, text) in enumerate(n):
        x, y = GAP * 2 + i % cols * (cw + GAP * 2), TOP + i // cols * (h + 50 + GAP)
        new = next(p for p in ('out/%s/%s' % (l, name) for l in ('hdpack_fx', 'hdpack_gen', 'hdpack')) if os.path.exists(p))
        s.paste(texture('out/hdsrc/' + name, 255.0).resize((h, h), Image.NEAREST), (x, y))
        s.paste(texture(new, 128.0).resize((h, h), Image.LANCZOS), (x + h + GAP, y))
        d.rectangle((x + h + GAP, y, x + 2 * h + GAP - 1, y + h - 1), outline=YELLOW, width=4)
        tag(d, x + h + GAP, y + h + 2, text, 24, right=x + cw)
    s.save(job['out'], quality=88)


if __name__ == '__main__':
    for job in json.load(open(sys.argv[1], encoding='utf-8')):
        {'game': game, 'tex': tex, 'movie': movie}[job['kind']](job)
        print(job['out'], Image.open(job['out']).size, os.path.getsize(job['out']) // 1024, 'KB')
