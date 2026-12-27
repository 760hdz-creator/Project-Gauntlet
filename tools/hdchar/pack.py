"""Build the HD characters pack: one zip with models/players/<class>/<colour>.gtm and its pictures.

usage: python -I tools/hdchar/pack.py <models folder> <out folder>
Every model is checked as the game's loader reads it (runtime hdmesh.c): a damaged one, one without its pictures or a
file that belongs to no model stops the build. Picture metadata (dates, text) is taken out, the pixels stay as they are.
Zip entries carry a fixed date and no owner. Prints the size and SHA-256 that tools/gt_hdget.py needs.
"""
import hashlib
import os
import re
import struct
import sys
import zipfile

NAME = "ProjectGauntlet-HD-Characters.zip"
DROP = (b"eXIf", b"tEXt", b"iTXt", b"zTXt", b"tIME")
HERE = os.path.dirname(os.path.abspath(__file__))
README = """Project Gauntlet HD characters

Put the "models" folder next to the game's exe (the folder you installed Project Gauntlet to), or pick this zip in the
launcher under RECOMP SETTINGS > HD CONTENT > HD characters. It needs a game version with HD characters.

You need your own copy of Gauntlet Dark Legacy. See ATTRIBUTION.md for the tools that were used.
"""


def pictures(d, name):
    """The number of pictures of a .gtm, after a walk through the whole file."""
    magic, nb, nl, nt = struct.unpack_from("<4s3I", d)
    if magic not in (b"GTM2", b"GTM3") or not (1 <= nb <= 64 and 1 <= nl <= 3 and 1 <= nt <= 8):
        raise SystemExit("not a model file: " + name)
    at = 16 + nb * 56
    for _ in range(nl):
        nv, ni, ns = struct.unpack_from("<3I", d, at)
        at += 12 + ns * 20 + nv * 40 + ni * 4 + (nv if magic == b"GTM3" else 0)
    if at > len(d):
        raise SystemExit("cut off: " + name)
    return nt


def clean_png(d, name):
    if d[:8] != b"\x89PNG\r\n\x1a\n" or d[-8:-4] != b"IEND":
        raise SystemExit("not a whole PNG: " + name)
    out, i = [d[:8]], 8
    while i < len(d):
        n, kind = struct.unpack_from(">I4s", d, i)
        if kind not in DROP:
            out.append(d[i:i + n + 12])
        i += n + 12
    return b"".join(out)


def main():
    src, out = sys.argv[1:3]
    os.makedirs(out, exist_ok=True)
    root = os.path.join(src, "players")
    files, models = {}, 0
    for cls in sorted(os.listdir(root)):
        d = os.path.join(root, cls)
        have = set(os.listdir(d))
        for f in sorted(have):
            if not re.fullmatch(r"[a-z0-9]+(\.gtm|_\d(_[no])?\.png)", f):
                raise SystemExit("unknown file %s/%s" % (cls, f))
            data = open(os.path.join(d, f), "rb").read()
            key = "models/players/%s/%s" % (cls, f)
            if f.endswith(".gtm"):
                models += 1
                for k in range(pictures(data, key)):
                    if "%s_%d.png" % (f[:-4], k) not in have:
                        raise SystemExit("%s has no picture %d" % (key, k))
            else:
                if f.split("_")[0] + ".gtm" not in have:
                    raise SystemExit("no model for " + key)
                data = clean_png(data, key)
            files[key] = data
    path = os.path.join(out, NAME)
    with zipfile.ZipFile(path, "w") as z:
        files = {"README.txt": README.encode(), "ATTRIBUTION.md": open(os.path.join(HERE, "ATTRIBUTION.md"), "rb").read(), **files}
        for key, data in files.items():
            zi = zipfile.ZipInfo(key, (2026, 1, 1, 0, 0, 0))
            zi.compress_type = zipfile.ZIP_STORED if key.endswith(".png") else zipfile.ZIP_DEFLATED
            z.writestr(zi, data)
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while b := f.read(1 << 24):
            h.update(b)
    print("%d models, %d files\n%s %d bytes\nsha256 %s" % (models, len(files), path, os.path.getsize(path), h.hexdigest()))


main()
