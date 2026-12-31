"""Packs assets/Items into dist/ProjectGauntlet-HD-World-Items.zip: python -I tools/items/pack.py

The same files always give the same zip (fixed times and order). The launcher downloads this pack on its own, so a change
here never makes anybody download the textures again. For a new version:
1. count assets/Items/version.txt and kItemsVersion in installer/setup.cpp up,
2. run this script and put the size and SHA-256 it prints, and the Google Drive id of the upload, into PARTS of tools/gt_hdget.py.
version.txt is the last file of the zip: an unpacking that breaks off does not look complete."""
import hashlib
import os
import re
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
SRC = os.path.join(ROOT, "assets", "Items")
OUT = os.path.join(ROOT, "dist", "ProjectGauntlet-HD-World-Items.zip")
KINDS = (".gtm", ".gta", ".png", ".txt")

version = open(os.path.join(SRC, "version.txt")).read().strip()
launcher = re.search(r"kItemsVersion = (\d+);", open(os.path.join(ROOT, "installer", "setup.cpp"), encoding="utf-8").read())[1]
if version != launcher:
    sys.exit("version.txt says %s, kItemsVersion in setup.cpp says %s" % (version, launcher))
names = sorted(os.listdir(SRC), key=lambda n: (n == "version.txt", n))
wrong = [n for n in names if not n.endswith(KINDS)]
if wrong:
    sys.exit("does not belong in the pack: " + ", ".join(wrong))
os.makedirs(os.path.dirname(OUT), exist_ok=True)
with zipfile.ZipFile(OUT, "w") as z:
    for n in names:
        data = open(os.path.join(SRC, n), "rb").read()
        if re.search(rb"[A-Za-z]:[\\/]+Users[\\/]|/home/|/Users/", data):
            sys.exit(n + " holds a path of this computer")
        i = zipfile.ZipInfo("Items/" + n, (2026, 1, 1, 0, 0, 0))
        i.external_attr = 0o644 << 16
        i.compress_type = zipfile.ZIP_DEFLATED
        z.writestr(i, data, compresslevel=9)
data = open(OUT, "rb").read()
print("version %s, %d files\n%d,\n%s" % (version, len(names), len(data), hashlib.sha256(data).hexdigest()))
