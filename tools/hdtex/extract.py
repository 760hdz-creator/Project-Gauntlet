#!/usr/bin/env python3
"""Extract every palettized texture of the player's own game files as PNG, named with the key the HD texture
loader (runtime/src/hdtex.c) looks up: <tex0>-<clut>-<bits>.png (hex, no zero padding).

    python -I tools/hdtex/extract.py game out/hdsrc [--verify out/texraw]

Source: each folder with OBJECTS.PS2 + TEXTURES.PS2 (MBOX bank, version 0xF00B000D). OBJECTS.PS2: u32 at 0x48 =
texture count, u32 at 0x58 = offset of the 0x40-byte texture descriptors (byte 0 = format, u32 +0xC = offset in
TEXTURES.PS2, u16 +0x16 / +0x18 = width / height). TEXTURES.PS2 at that offset: the CLUT, then the indices, linear.

    format 0x42: 8-bit indices, 256 x 32-bit CLUT      0x30: 8-bit indices, 256 x 16-bit CLUT
    format 0x22: 4-bit indices,  16 x 32-bit CLUT      0x10: 4-bit indices,  16 x 16-bit CLUT
    256-entry CLUTs are in PS2 CSM1 order (index bits 3 and 4 swapped). 4-bit: low nibble first.
    32-bit CLUT = PS2 RGBA, alpha 0x80 opaque. 16-bit = RGBA5551, each 5-bit value v becomes v * 255 / 31.
Format 0x92 is 4-bit alpha without a CLUT (fonts, lightmap atlases, masks); the game draws it as P8 with a fixed
white alpha ramp. Other formats (0x00, 0x02, 0x82: not palettized) are counted and skipped: the loader replaces P8 only.

Output PNGs are straight RGBA (alpha 0..255). manifest.tsv lists key, size, format and the banks using it.
--verify: every GT_TEXRAW=1 dump of the running game (out/texraw) must have its key in the output.
"""
import argparse
import glob
import os
import struct
import sys
from collections import Counter

import numpy as np
import xxhash
from PIL import Image


def off8(x, y):
    c, r = y >> 2, y & 3
    xs = x ^ ((((r >> 1) ^ c) & 1) * 4)
    return c * 64 + (xs & 1) * 4 + ((xs >> 1) & 3) * 16 + ((x >> 3) & 1) * 2 + (r & 1) * 8 + ((r >> 1) & 1)


def off4(x, y):
    c, r = y >> 2, y & 3
    xs = x ^ ((((r >> 1) ^ c) & 1) * 4)
    return c * 128 + (xs & 1) * 8 + ((xs >> 1) & 3) * 32 + ((x >> 3) & 3) * 2 + (r & 1) * 16 + ((r >> 1) & 1)


O8 = np.array([off8(x, y) for y in range(16) for x in range(16)])
O4 = np.array([off4(x, y) for y in range(16) for x in range(32)])
CSM1 = np.array([(i & ~0x18) | ((i & 8) << 1) | ((i & 16) >> 1) for i in range(256)])


def tex_hash(idx, w, h, psmt4):
    """hdtex.c tex_hash: XXH3 over the 256-byte PS2 GS blocks in raster block order (small textures: linear)."""
    bw = 32 if psmt4 else 16
    if w < bw or h < 16:
        return xxhash.xxh3_64(idx.tobytes()).intdigest()
    blocks = idx.reshape(h // 16, 16, w // bw, bw).transpose(0, 2, 1, 3).reshape(-1, 16 * bw)
    if psmt4:
        nib = np.zeros((blocks.shape[0], 512), np.uint8)
        nib[:, O4] = blocks & 15
        out = nib[:, 0::2] | (nib[:, 1::2] << 4)
    else:
        out = np.empty_like(blocks)
        out[:, O8] = blocks
    return xxhash.xxh3_64(np.ascontiguousarray(out).tobytes()).intdigest()


def clut_hash(argb, n):
    """hdtex.c: XXH3 of n PS2 RGBA words rebuilt from the runtime A8R8G8B8 palette."""
    a = argb[:n].astype(np.uint32)
    al = a >> 24
    gs = (a >> 16 & 255) | (a & 0xFF00) | (a & 255) << 16 | np.where(al == 255, 0x80, (al + 1) // 2).astype(np.uint32) << 24
    return xxhash.xxh3_64(gs.astype('<u4').tobytes()).intdigest()


def log2i(v):
    n = 0
    while (1 << n) < v:
        n += 1
    return n


def key_of(idx, w, h, argb, psmt4):
    bits = (0x14 if psmt4 else 0x13) | log2i(w) << 6 | log2i(h) << 10
    return tex_hash(idx, w, h, psmt4), clut_hash(argb, 16 if psmt4 else 256), bits


def name_of(k):
    return "%x-%x-%08x" % k


def palette_argb(raw, n, wide):
    """The palette as the game gives it to D3D (A8R8G8B8)."""
    if wide:
        p = np.frombuffer(raw, '<u4', n).astype(np.uint32)
        r, g, b, a = p & 255, p >> 8 & 255, p >> 16 & 255, p >> 24
        a = np.minimum(a * 2, 255)
    else:
        p = np.frombuffer(raw, '<u2', n).astype(np.uint32)
        r, g, b, a = p & 31, p >> 5 & 31, p >> 10 & 31, p >> 15
        r, g, b = r * 255 // 31, g * 255 // 31, b * 255 // 31   # the game's 5 -> 8 bit rule (checked on runtime dumps)
        a = a * 255
    argb = a << 24 | r << 16 | g << 8 | b
    return argb[CSM1] if n == 256 else argb


ALPHA4 = np.zeros(256, np.uint32)   # format 0x92 palette (32 entries used)
ALPHA4[:16] = [0x00FFFFFF] + [(i * 16 - 1) << 24 | 0xFFFFFF for i in range(1, 16)]


FORMATS = {0x42: (8, True), 0x30: (8, False), 0x22: (4, True), 0x10: (4, False)}


def banks(root):
    seen = set()
    for ob in sorted(glob.glob(os.path.join(root, '**', '*'), recursive=True)):
        if os.path.basename(ob).upper() != 'OBJECTS.PS2' or ob.lower() in seen:
            continue
        seen.add(ob.lower())
        d = os.path.dirname(ob)
        tx = [os.path.join(d, f) for f in os.listdir(d) if f.upper() == 'TEXTURES.PS2']
        if tx:
            yield ob, tx[0]


def textures(ob, tx, skipped):
    b = open(ob, 'rb').read()
    if len(b) < 0x60 or struct.unpack_from('<I', b, 0x40)[0] != 0xF00B000D:
        skipped['bank version'] += 1
        return
    n, t = struct.unpack_from('<I', b, 0x48)[0], struct.unpack_from('<I', b, 0x58)[0]
    data = open(tx, 'rb').read()
    for i in range(n):
        d = b[t + i * 0x40: t + i * 0x40 + 0x40]
        if len(d) < 0x40:
            break
        fmt, off = d[0], struct.unpack_from('<I', d, 0xC)[0]
        w, h = struct.unpack_from('<HH', d, 0x16)
        if fmt == 0x92 and w and h and not (w & (w - 1) or h & (h - 1)) and off + w * h // 2 <= len(data):
            # 4-bit alpha without a CLUT (fonts, lightmap atlases, masks). The game gives D3D a fixed 32-entry
            # palette: white, alpha 0, 0x0F, 0x1F .. 0xEF, then 16 empty entries (checked on runtime dumps).
            raw = np.frombuffer(data, np.uint8, w * h // 2, off)
            yield i, fmt, w, h, np.stack((raw & 15, raw >> 4), 1).reshape(-1), ALPHA4, False
            continue
        if fmt not in FORMATS or not w or not h or w & (w - 1) or h & (h - 1):
            skipped['format 0x%02X' % fmt] += 1
            continue
        bits, wide = FORMATS[fmt]
        ncl = 256 if bits == 8 else 16
        io = off + ncl * (4 if wide else 2)
        nb = w * h if bits == 8 else w * h // 2
        if io + nb > len(data):
            skipped['out of file'] += 1
            continue
        raw = np.frombuffer(data, np.uint8, nb, io)
        idx = raw if bits == 8 else np.stack((raw & 15, raw >> 4), 1).reshape(-1)
        yield i, fmt, w, h, idx, palette_argb(data[off:io], ncl, wide), bits == 4


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('game')
    ap.add_argument('out')
    ap.add_argument('--verify', help='folder of GT_TEXRAW dumps: check that every dump has its key in the output')
    ap.add_argument('--no-png', action='store_true')
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    keys, skipped, fmts = {}, Counter(), Counter()
    total = 0
    for ob, tx in banks(a.game):
        bank = os.path.relpath(os.path.dirname(ob), a.game).replace('\\', '/')
        for i, fmt, w, h, idx, argb, p4 in textures(ob, tx, skipped):
            total += 1
            k = key_of(idx, w, h, argb, p4)
            if fmt == 0x92:   # the loader hashes the 32 palette entries the game passes, as PSMT8
                k = (k[0], clut_hash(argb, 32), k[2])
            e = keys.get(k)
            if e:
                e[3].append(bank)
                continue
            keys[k] = [w, h, fmt, [bank]]
            fmts[fmt] += 1
            if not a.no_png:
                px = argb[idx.astype(np.intp)].reshape(h, w)
                rgba = np.dstack((px >> 16 & 255, px >> 8 & 255, px & 255, px >> 24)).astype(np.uint8)
                Image.fromarray(rgba, 'RGBA').save(os.path.join(a.out, name_of(k) + '.png'))
    with open(os.path.join(a.out, 'manifest.tsv'), 'w', encoding='utf-8') as f:
        f.write('key\tw\th\tformat\tuses\tbanks\n')
        for k, (w, h, fmt, bk) in sorted(keys.items()):
            ub = sorted(set(bk))
            f.write('%s\t%d\t%d\t%02X\t%d\t%s\n' % (name_of(k), w, h, fmt, len(bk), ','.join(ub[:12]) + (',...' if len(ub) > 12 else '')))
    print('%d descriptors, %d unique textures %s' % (total, len(keys), {('%02X' % k): v for k, v in fmts.items()}))
    print('skipped:', dict(skipped))
    if a.verify:
        hit = miss = 0
        missed = Counter()
        for r in sorted(glob.glob(os.path.join(a.verify, '*.bin'))):
            d = open(r, 'rb').read()
            w, h, pl = struct.unpack_from('<3I', d)
            idx = np.frombuffer(d, np.uint8, w * h, 12)
            pal = np.zeros(256, np.uint32)
            pal[:min(pl, 256)] = np.frombuffer(d, '<u4', min(pl, 256), 12 + w * h)
            mx = int(idx.max())
            # the loader's four tries (hdtex_find)
            t8 = tex_hash(idx, w, h, False)
            t4 = tex_hash(idx, w, h, True) if mx < 16 else None
            c8 = clut_hash(pal, min(pl, 256))
            c4 = clut_hash(pal, 16)
            sb = log2i(w) << 6 | log2i(h) << 10
            tries = [(t8, c8, 0x13 | sb), (t4, c4, 0x14 | sb), (t4, c8, 0x14 | sb), (t8, c4, 0x13 | sb)]
            if any(t[0] is not None and t in keys for t in tries):
                hit += 1
            else:
                miss += 1
                missed[(w, h, pl)] += 1
        print('verify: %d of %d runtime textures have their key in the output, %d not' % (hit, hit + miss, miss))
        if missed:
            print('  missed (w, h, pal_len):', missed.most_common(12))


if __name__ == '__main__':
    sys.exit(main())
