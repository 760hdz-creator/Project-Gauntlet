#!/usr/bin/env python3
"""Upscale the game's movies (game/MOVIES/*.wmv, 320x240) 4x with a super-resolution model, into a folder the game
loads (GT_HDMOVIES=<folder>, default "movies" next to the exe).

    python tools/hdtex/movies.py game/MOVIES out/hdmovies --model <file.safetensors|.pth> [--only NAME,NAME] [--half]

Needs ffmpeg (on PATH, or --ffmpeg <ffmpeg.exe>) and what upscale.py needs: torch (CUDA), spandrel, numpy, Pillow.
Resumable: movies already in the output are skipped.

Output: one <name>.gtm per movie (lower-case name), no sound: a header, a table and one JPEG per picture of the
original, in the same order. The game still decodes the original movie for its sound and timing, and the runtime
(runtime/src/hdmovie.c) shows picture N of the .gtm in place of picture N of the original.

.gtm layout, little endian: "GTMV", u32 version (1), u32 width, u32 height, u32 count, then count pairs
(u32 file offset, u32 size), then the JPEG files (baseline, 4:2:0).
"""
import argparse
import io
import os
import shutil
import struct
import subprocess
import sys
import time

import numpy as np
from PIL import Image

PAD = 16


def find_ffmpeg(arg):
    if arg:
        return arg
    exe = shutil.which('ffmpeg')
    if not exe:
        sys.exit('ffmpeg not found: put it on PATH or pass --ffmpeg <path to ffmpeg.exe>')
    return exe


def probe(ffmpeg, src):
    """Width and height of the video stream, from the ffmpeg banner (no ffprobe needed)."""
    import re
    out = subprocess.run([ffmpeg, '-hide_banner', '-i', src], capture_output=True, text=True, errors='replace').stderr
    for line in out.splitlines():
        if 'Video:' in line:
            m = re.search(r'\b(\d{2,5})x(\d{2,5})\b', line)
            if m:
                return int(m.group(1)), int(m.group(2))
    sys.exit('no video stream in ' + src)


def convert(up, ffmpeg, src, dst, quality):
    w, h = probe(ffmpeg, src)
    s = up.scale
    # One picture out per picture in, whatever the time stamps say. full_chroma_int: the half-size colour planes are
    # interpolated; the default repeats each colour sample, and the model turns that into stairs on red edges.
    dec = subprocess.Popen([ffmpeg, '-v', 'error', '-i', src, '-map', '0:v:0', '-fps_mode', 'passthrough',
                            '-vf', 'scale=flags=bicubic+full_chroma_int+full_chroma_inp+accurate_rnd,format=rgb24',
                            '-f', 'rawvideo', '-pix_fmt', 'rgb24', '-'], stdout=subprocess.PIPE)
    jpgs = []
    size = w * h * 3
    while True:
        buf = dec.stdout.read(size)
        if len(buf) < size:
            break
        img = np.frombuffer(buf, np.uint8).reshape(h, w, 3).astype(np.float32) / 255.0
        img = np.pad(img, ((PAD, PAD), (PAD, PAD), (0, 0)), 'edge')          # no border artefacts
        o = up.run(img)[PAD * s:-PAD * s, PAD * s:-PAD * s]
        mem = io.BytesIO()
        Image.fromarray(np.round(o * 255.0).astype(np.uint8), 'RGB').save(mem, 'JPEG', quality=quality, subsampling=2)
        jpgs.append(mem.getvalue())
    if dec.wait() or not jpgs:
        sys.exit('ffmpeg failed on ' + src)
    tmp = dst + '.tmp'
    with open(tmp, 'wb') as f:
        f.write(b'GTMV' + struct.pack('<4I', 1, w * s, h * s, len(jpgs)))
        off = 20 + 8 * len(jpgs)
        for j in jpgs:
            f.write(struct.pack('<2I', off, len(j)))
            off += len(j)
        for j in jpgs:
            f.write(j)
    os.replace(tmp, dst)
    return len(jpgs)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('src', help='folder with the .wmv files (game/MOVIES)')
    ap.add_argument('out')
    ap.add_argument('--model', required=True)
    ap.add_argument('--ffmpeg')
    ap.add_argument('--only', help='comma-separated movie names, without .wmv')
    ap.add_argument('--half', action='store_true')
    ap.add_argument('--quality', type=int, default=88, help='JPEG quality, 1 to 95')
    a = ap.parse_args()
    ffmpeg = find_ffmpeg(a.ffmpeg)
    os.makedirs(a.out, exist_ok=True)
    names = sorted(f for f in os.listdir(a.src) if f.lower().endswith('.wmv'))
    if a.only:
        want = {n.strip().lower() for n in a.only.split(',')}
        names = [f for f in names if f[:-4].lower() in want]
    todo = [f for f in names if not os.path.exists(os.path.join(a.out, f[:-4].lower() + '.gtm'))]
    print('%d movies, %d to do' % (len(names), len(todo)), flush=True)
    if not todo:
        return
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    from upscale import Upscaler
    up = Upscaler(a.model, a.half)
    t0 = time.time()
    total = 0
    for i, f in enumerate(todo):
        n = convert(up, ffmpeg, os.path.join(a.src, f), os.path.join(a.out, f[:-4].lower() + '.gtm'), a.quality)
        total += n
        print('%d/%d %s: %d pictures, %.2f s each so far' % (i + 1, len(todo), f, n, (time.time() - t0) / total),
              flush=True)


if __name__ == '__main__':
    main()
