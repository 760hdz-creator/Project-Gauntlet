#!/usr/bin/env python3
"""Reader for Gauntlet: Dark Legacy model banks (OBJECTS.PS2 + TEXTURES.PS2, MBOX version 0xF00B000D).

Standard library only, so it also runs inside Blender's Python. Reads the player's own game files; writes nothing
into the game folder.

    python -I tools/hdchar/gdl_model.py game/PLAYERS/WAR/YEL00            # summary
    python -I tools/hdchar/gdl_model.py game/PLAYERS/WAR/YEL00 --obj out  # one OBJ per object + PNG textures

Bank layout (little endian; see Gauntlet_HD/Documentation/CHARACTER_REMASTER_AUDIT.md for how each item was found):
    0x00  char[0x40]  source path of the bank
    0x40  u32  version 0xF00B000D
    0x44  u32  object count          0x48  u32  texture count
    0x54  u32  object table          0x58  u32  texture descriptor table (0x40 bytes each)
    0x5C  u32  object name table (24 bytes each: char[16] name, f32 radius, u32 object index; sorted by name)
  object (0x40 bytes):
    +0x04 f32 bounding radius   +0x0C u32 part count
    +0x10 part 0 (8 bytes)      +0x18 u32 offset of parts 1..n-1 (8 bytes each)   +0x1C u32 offset of the geometry
  part (8 bytes): u16 size of its packet in 16-byte units, u16 texture index, u16, s16
  geometry: one PS2 DMA packet per part, in part order. A packet is a list of triangle strips:
    u32 VIF code 0x6C (header, 4 words): vertex count, word, f32 winding (+1 / -1), f32
    u32 VIF code 0x69 / 0x6A / other: positions as 3 x s16 / 3 x s8 / 3 x s32, value / 128 = units
    u32 VIF code 0x6F: one u16 per vertex: 3 x 5 bits normal ((v - 15) / 15), bit 15 = "no triangle ends here"
    optional u32 VIF code with address 3: one u16 per vertex, 3 x 5 bits colour (v * 8)
    u32 VIF code 0x65 / 0x66 / 0x6D: texture coordinates as 2 x u16 / 2 x u8 / 4 x u16
    u32 VIF code 0x14 / 0x17 (run the PS2 vertex program; skipped)
"""
import os
import struct
import sys
import zlib

VERSION = 0xF00B000D


class Strip:
    __slots__ = ("pos", "nrm", "skip", "uv", "uv_kind", "col", "winding", "pos_kind", "hdr")


class Part:
    __slots__ = ("tex", "strips", "raw")


class Obj:
    __slots__ = ("index", "name", "radius", "parts", "raw")


class Tex:
    __slots__ = ("index", "fmt", "w", "h", "rgba", "raw")


class Bank:
    __slots__ = ("path", "source", "objects", "textures", "by_name")


def _u32(b, o):
    return struct.unpack_from("<I", b, o)[0]


def _cstr(b):
    return b.split(b"\0", 1)[0].decode("latin-1")


def _packet(b, p, end):
    """Triangle strips of the DMA packet at p (the game's sDrawGeom walk, XBE 0xA5F30)."""
    qwc = struct.unpack_from("<H", b, p)[0]
    total = qwc * 4 + 4
    d = lambda i: _u32(b, p + i * 4)
    strips = []
    i = 2
    while i < total and p + i * 4 + 4 <= end and d(i) != 0:
        s = Strip()
        n = d(i + 1)
        s.hdr = struct.unpack_from("<IIff", b, p + (i + 1) * 4)
        s.winding = s.hdr[2]
        i += 5
        cmd = b[p + i * 4 + 3]
        s.pos_kind = cmd
        o = p + (i + 1) * 4
        if cmd == 0x69:
            raw = struct.unpack_from("<%dh" % (3 * n), b, o)
            i += ((n * 48 + 0x4F) >> 5) + 1
        elif cmd == 0x6A:
            raw = struct.unpack_from("<%db" % (3 * n), b, o)
            i += ((n * 24 + 0x37) >> 5) + 1
        else:
            raw = struct.unpack_from("<%di" % (3 * n), b, o)
            i += 3 * n + 4
        s.pos = [(raw[k] / 128.0, raw[k + 1] / 128.0, raw[k + 2] / 128.0) for k in range(0, 3 * n, 3)]
        half = (n * 16 + 0x1F) >> 5
        raw = struct.unpack_from("<%dH" % n, b, p + (i + 1) * 4)
        s.nrm = [(((v & 31) - 15) / 15.0, ((v >> 5 & 31) - 15) / 15.0, ((v >> 10 & 31) - 15) / 15.0) for v in raw]
        s.skip = [v >> 15 for v in raw]
        i += half + 1
        s.col = None
        if d(i) & 0xFFF == 3:
            raw = struct.unpack_from("<%dH" % n, b, p + (i + 1) * 4)
            s.col = [((v & 31) << 3, (v >> 2) & 0xF8, (v >> 7) & 0xF8) for v in raw]
            i += half + 1
        cmd = b[p + i * 4 + 3]
        s.uv_kind = cmd
        o = p + (i + 1) * 4
        if cmd == 0x6D:
            raw = struct.unpack_from("<%dH" % (4 * n), b, o)
            s.uv = [raw[k:k + 4] for k in range(0, 4 * n, 4)]
            i += 2 * n + 1
        elif cmd == 0x66:
            raw = struct.unpack_from("<%dB" % (2 * n), b, o)
            s.uv = [raw[k:k + 2] for k in range(0, 2 * n, 2)]
            i += half + 1
        else:
            raw = struct.unpack_from("<%dH" % (2 * n), b, o)
            s.uv = [raw[k:k + 2] for k in range(0, 2 * n, 2)]
            i += n + 1
        i += 1
        strips.append(s)
    return strips, (qwc + 1) * 16


CSM1 = [(i & ~0x18) | ((i & 8) << 1) | ((i & 16) >> 1) for i in range(256)]
FORMATS = {0x42: (8, True), 0x30: (8, False), 0x22: (4, True), 0x10: (4, False)}


def _texture(d, data):
    """RGBA bytes (top row first) of a palettized texture, or None for the other formats."""
    fmt, off = d[0], _u32(d, 0xC)
    w, h = struct.unpack_from("<HH", d, 0x16)
    if fmt not in FORMATS or not w or not h:
        return fmt, w, h, None
    bits, wide = FORMATS[fmt]
    ncl = 256 if bits == 8 else 16
    io = off + ncl * (4 if wide else 2)
    nb = w * h if bits == 8 else w * h // 2
    if io + nb > len(data):
        return fmt, w, h, None
    pal = []
    for k in range(ncl):
        if wide:
            r, g, bl, a = data[off + k * 4: off + k * 4 + 4]
            a = min(a * 2, 255)
        else:
            v = struct.unpack_from("<H", data, off + k * 2)[0]
            r, g, bl, a = (v & 31) * 255 // 31, (v >> 5 & 31) * 255 // 31, (v >> 10 & 31) * 255 // 31, (v >> 15) * 255
        pal.append(bytes((r, g, bl, a)))
    if ncl == 256:
        pal = [pal[CSM1[k]] for k in range(256)]
    raw = data[io: io + nb]
    if bits == 8:
        px = b"".join(pal[v] for v in raw)
    else:
        px = b"".join(pal[v & 15] + pal[v >> 4] for v in raw)
    return fmt, w, h, px


def find(folder, name):
    for f in os.listdir(folder):
        if f.upper() == name:
            return os.path.join(folder, f)
    return None


def load_bank(folder, with_textures=True):
    ob = find(folder, "OBJECTS.PS2")
    b = open(ob, "rb").read()
    if _u32(b, 0x40) != VERSION:
        raise ValueError("%s: bank version %08X" % (ob, _u32(b, 0x40)))
    bank = Bank()
    bank.path, bank.source = folder, _cstr(b[:0x40])
    nobj, ntex = _u32(b, 0x44), _u32(b, 0x48)
    otab, ttab, ntab = _u32(b, 0x54), _u32(b, 0x58), _u32(b, 0x5C)
    names = {}
    for k in range(nobj):
        o = ntab + k * 24
        names[_u32(b, o + 20)] = _cstr(b[o: o + 16])
    bank.objects = []
    for k in range(nobj):
        e = otab + k * 0x40
        o = Obj()
        o.index, o.name, o.raw = k, names.get(k, "obj%d" % k), b[e: e + 0x40]
        o.radius = struct.unpack_from("<f", b, e + 4)[0]
        nparts, more, geom = _u32(b, e + 0xC), _u32(b, e + 0x18), _u32(b, e + 0x1C)
        recs = [b[e + 0x10: e + 0x18]] + [b[more + j * 8: more + j * 8 + 8] for j in range(nparts - 1)]
        o.parts = []
        p = geom
        for r in recs:
            part = Part()
            size, part.tex = struct.unpack_from("<HH", r, 0)
            part.raw = r
            if geom and size:
                part.strips, used = _packet(b, p, len(b))
                if used != size * 16:
                    raise ValueError("%s %s: packet %X is %d bytes, part says %d" % (ob, o.name, p, used, size * 16))
                p += used
            else:
                part.strips = []
            o.parts.append(part)
        bank.objects.append(o)
    bank.by_name = {o.name: o for o in bank.objects}
    bank.textures = []
    tx = find(folder, "TEXTURES.PS2")
    data = open(tx, "rb").read() if (tx and with_textures) else b""
    for k in range(ntex):
        d = b[ttab + k * 0x40: ttab + k * 0x40 + 0x40]
        t = Tex()
        t.index, t.raw = k, d
        t.fmt, t.w, t.h, t.rgba = _texture(d, data) if data else (d[0], *struct.unpack_from("<HH", d, 0x16), None)
        bank.textures.append(t)
    return bank


def triangles(strip):
    """Vertex index triples of a strip, front face counter-clockwise."""
    out = []
    flip = strip.winding < 0
    for k in range(2, len(strip.pos)):
        if not strip.skip[k]:
            a, b_, c = k - 2, k - 1, k
            if (k & 1) ^ flip:
                a, b_ = b_, a
            if strip.pos[a] != strip.pos[b_] and strip.pos[b_] != strip.pos[c] and strip.pos[a] != strip.pos[c]:
                out.append((a, b_, c))
    return out


def uv_of(strip, tex=None):
    """Texture coordinates 0..1 (v down, as stored). See the audit for the scale rule."""
    s = 128.0 if strip.uv_kind == 0x66 else 256.0
    return [(u[0] / s, u[1] / s) for u in strip.uv]


def write_png(path, w, h, rgba):
    def chunk(t, d):
        c = struct.pack(">I", len(d)) + t + d
        return c + struct.pack(">I", zlib.crc32(t + d) & 0xFFFFFFFF)
    rows = b"".join(b"\0" + rgba[y * w * 4:(y + 1) * w * 4] for y in range(h))
    with open(path, "wb") as f:
        f.write(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0)) +
                chunk(b"IDAT", zlib.compress(rows, 9)) + chunk(b"IEND", b""))


def stats(bank):
    rows = []
    for o in bank.objects:
        nv = sum(len(s.pos) for p in o.parts for s in p.strips)
        nt = sum(len(triangles(s)) for p in o.parts for s in p.strips)
        rows.append((o.index, o.name, len(o.parts), sum(len(p.strips) for p in o.parts), nv, nt, o.radius,
                     sorted({p.tex for p in o.parts})))
    return rows


def main():
    folder = sys.argv[1]
    bank = load_bank(folder)
    print("%s  (%s)  %d objects, %d textures" % (folder, bank.source, len(bank.objects), len(bank.textures)))
    tv = tt = 0
    for i, name, np_, ns, nv, nt, rad, tex in stats(bank):
        print("  %2d %-16s parts %d strips %3d verts %4d tris %4d radius %.3f tex %s" % (i, name, np_, ns, nv, nt, rad, tex))
        tv, tt = tv + nv, tt + nt
    print("  total verts %d tris %d" % (tv, tt))
    for t in bank.textures:
        print("  tex %2d fmt %02X %dx%d %s" % (t.index, t.fmt, t.w, t.h, "ok" if t.rgba else "not decoded"))
    kinds = {}
    for o in bank.objects:
        for p in o.parts:
            for s in p.strips:
                k = (s.pos_kind, s.uv_kind, s.col is not None, s.winding, s.hdr[1], s.hdr[3])
                kinds[k] = kinds.get(k, 0) + 1
    for k, n in sorted(kinds.items()):
        print("  strips pos %02X uv %02X col %s winding %+.0f word %08X f %.3f: %d" % (*k, n))
    if "--obj" in sys.argv:
        out = sys.argv[sys.argv.index("--obj") + 1]
        os.makedirs(out, exist_ok=True)
        for t in bank.textures:
            if t.rgba:
                write_png(os.path.join(out, "tex%02d.png" % t.index), t.w, t.h, t.rgba)
        with open(os.path.join(out, "bank.mtl"), "w") as f:
            for t in bank.textures:
                f.write("newmtl tex%02d\nmap_Kd tex%02d.png\n" % (t.index, t.index))
        for o in bank.objects:
            with open(os.path.join(out, o.name + ".obj"), "w") as f:
                f.write("mtllib bank.mtl\n")
                base = 1
                for p in o.parts:
                    f.write("usemtl tex%02d\n" % p.tex)
                    for s in p.strips:
                        for v in s.pos:
                            f.write("v %.5f %.5f %.5f\n" % v)
                        for u, v in uv_of(s):
                            f.write("vt %.5f %.5f\n" % (u, 1 - v))
                        for a, b_, c in triangles(s):
                            f.write("f %d/%d %d/%d %d/%d\n" % (a + base, a + base, b_ + base, b_ + base, c + base, c + base))
                        base += len(s.pos)


if __name__ == "__main__":
    main()
