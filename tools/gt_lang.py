"""Take the French and German voices out of the player's own European disc (what the launcher's "Add from a European disc" runs).

usage: python -I tools/gt_lang.py --root <install dir> --iso <image of Gauntlet: Dark Legacy (Europe) for the original Xbox>

The European disc is the American one plus AUDIO_F, AUDIO_G (47 sound banks each) and MOVIES_F, MOVIES_G (5 movies each).
Only those are copied, about 155 MB:
  <root>/lang/fr/AUDIO/*.vbk  <root>/lang/fr/MOVIES/*.wmv   French
  <root>/lang/de/AUDIO/*.vbk  <root>/lang/de/MOVIES/*.wmv   German
The game plays them with GT_LANG=fr or GT_LANG=de (runtime/src/fs.c). English is on the American disc already, and the
game itself still comes from there. The texts on the screen stay English.
Progress lines start with "## ", a failure with "ERROR: ", success ends with "DONE: languages".
Nothing from the disc leaves the player's PC.
"""
import argparse
import os
import re
import shutil
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import extract_xiso  # noqa: E402

LANGS = {"F": "fr", "G": "de"}
BANKS, MOVIES = 47, 5
WRONG = ("This image has no French and German sound. Choose Gauntlet: Dark Legacy for the original Xbox, Europe (En,Fr,De), "
         "as an .iso file (unpack a .7z or .zip first).")


def fail(msg):
    print("ERROR: " + msg, flush=True)
    sys.exit(1)


def pick(path):
    m = re.fullmatch(r"(AUDIO|MOVIES)_([FG])[\\/]([A-Z0-9_]+\.(VBK|WMV))", path, re.I)
    return m and os.path.join(LANGS[m[2].upper()], m[1].upper(), m[3])


def check(folder, ext, magic, want):
    files = [f for f in os.listdir(folder) if f.lower().endswith(ext)] if os.path.isdir(folder) else []
    if len(files) != want:
        fail(WRONG)
    for f in files:
        with open(os.path.join(folder, f), "rb") as h:
            if h.read(len(magic)) != magic:
                fail("%s is damaged in this image." % f)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", required=True)
    ap.add_argument("--iso", required=True)
    a = ap.parse_args()
    lang = os.path.join(os.path.abspath(a.root), "lang")
    new = lang + ".new"
    shutil.rmtree(new, ignore_errors=True)
    try:
        print("## Copying the French and German sound", flush=True)
        with open(a.iso, "rb") as f:
            try:
                base = extract_xiso.find_partition(f)
            except SystemExit:
                fail(WRONG)
            f.seek(base + 32 * extract_xiso.SECTOR + 20)
            sector, size = extract_xiso.struct.unpack("<II", f.read(8))
            os.makedirs(new)
            extract_xiso.read_dir(f, base, sector, size, new, pick=pick)
        for code in LANGS.values():
            check(os.path.join(new, code, "AUDIO"), ".vbk", b"KNBV", BANKS)
            check(os.path.join(new, code, "MOVIES"), ".wmv", bytes.fromhex("3026b2758e66cf11"), MOVIES)
        for code in LANGS.values():   # only our two folders are replaced, and only by a complete copy
            old = os.path.join(lang, code)
            if os.path.isdir(old):
                shutil.rmtree(old)
            os.makedirs(lang, exist_ok=True)
            os.replace(os.path.join(new, code), old)
    except OSError as e:
        fail(f"{e.strerror or e}: {e.filename or a.iso}")
    finally:
        shutil.rmtree(new, ignore_errors=True)
    print("DONE: languages", flush=True)


if __name__ == "__main__":
    main()
