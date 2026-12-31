"""Download the HD texture pack, the HD movies, the HD audio and the HD characters into an installed game (what the launcher's "Download the
HD pack" button runs).

usage: python -I tools/gt_hdget.py --root <install dir> [--textures] [--movies] [--audio] [--models] [--items]
       python -I tools/gt_hdget.py --root <install dir> --zip <pack zip> --as textures|movies|models|items
  --textures -> <root>/textures (the folder the game's HD texture loader reads by default) and <root>/HUDs/Classic (the
                Classic bar of the texture pack: bar*.png)
  --movies   -> <root>/movies   (the folder the game's HD movie loader reads by default)
  --audio    -> <root>/hdaudio.pak (one file, not a zip: checked, then put next to the game, replacing an older one)
  --models   -> <root>/models/players/<class> (the HD characters: .gtm models and their .png pictures)
  --items    -> <root>/Items (the HD world items: .gtm models, .gta movements, .png pictures and items.txt)
  --zip      -> a pack zip the player already has (the launcher's "Zip..." buttons), unpacked the same way. --as says
                which pack the player picked it for: a zip of the other kind, or of neither, is refused before a file
                of it is written, so the packs cannot end up in each other's folder.
Each part is one zip in a shared Google Drive folder (FOLDER). A broken download goes on where it stopped. The zip is
checked against its size and SHA-256 below before a file of it is unpacked, and only the file kinds of its own
folder (and the attribution text) are taken out of it. The zip is deleted afterwards.
Progress lines start with "## ", a failure with "ERROR: ", success ends with "DONE: <part> <files>" per part (the
launcher shows them). A new pack upload needs its id, size and SHA-256 here.
"""
import argparse
import hashlib
import os
import re
import shutil
import sys
import time
import urllib.error
import urllib.request
import zipfile

if os.name == "nt":
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import bootstrap  # noqa: E402,F401  (its tls(): downloads work although Windows keeps expired certificates)

FOLDER = "https://drive.google.com/drive/folders/1q3f0pVic4VZOTImO_WFyXlvV0hsxBvI6"
PARTS = {
    "textures": ("1dXicUhQz2JrGVlwKLc6YnL70gyjTS6ll", "ProjectGauntlet-HD-Textures.zip", 2815956106,
                 "f9b73161547b482232bfc2f8d90c84160dd9ec14c8fa99c2441592e5d766530e", ".png"),
    "movies": ("1e6ukBTBzfJ_wTZJhGUMHcaGHAJVuqvyD", "ProjectGauntlet-HD-Movies.zip", 1781689780,
               "e9de7d719a65eb98638c0b54888f992d2addde7597bbd169c124accc6d4a7185", ".gtm"),
    "audio": ("1sJeRZAmqfaOQxJkfhDAuomAJ9nrw0uSa", "hdaudio.pak", 1974353926,
              "77a9f144125a87e6733fb2e4c15b87f0dbcec236daa168ab09083df9a987d7ba", ".pak"),
    # id "" = not uploaded yet: the download says so (a zip from the disk works)
    "models": ("1lt8A2TPgYF-hgjlIqEgF4tz22NwTXJOG", "ProjectGauntlet-HD-Characters.zip", 1499959431,
               "4e233e1d408212c26967abffdf3b07a8e1f549372c5f66fd9dc10f00dee565bc", ".gtm"),
    # made by tools/items/pack.py, which prints the size and the SHA-256
    "items": ("1k59ESJnzkSqkUFS5uDiC7JW5MjKQoP6I", "ProjectGauntlet-HD-World-Items.zip", 72256245,
              "221c9ce2a97d8b5157f269977ce6782409492091fadcfddfdd3f86df8445218e",
              (".gtm", ".gta", ".png", ".txt")),
}
FOLDERS = {"items": "Items"}      # the folder of a pack, in its zip and next to the game, where it is not the pack's key
URL = "https://drive.usercontent.google.com/download?id=%s&export=download&confirm=t"
TITLE = {"textures": "textures", "movies": "movies", "audio": "audio", "models": "characters", "items": "world items"}   # as the launcher calls them
BY_HAND = "Get %s in a browser from " + FOLDER + " and unpack it into the game's folder."


def step(msg):
    print("## " + msg, flush=True)


def fail(msg):
    print("ERROR: " + msg, flush=True)
    sys.exit(1)


def gb(n):
    return "%.1f GB" % (n / 1e9) if n >= 1e9 else "%.0f MB" % (n / 1e6)


def download(part, file_id, name, size, path):
    """Into path, from where an earlier try stopped. Up to 5 tries when the connection breaks."""
    last = 0.0
    for attempt in range(5):
        have = os.path.getsize(path) if os.path.exists(path) else 0
        if have > size:
            os.remove(path)
            have = 0
        if have == size:
            return
        req = urllib.request.Request(URL % file_id, headers={"User-Agent": "Mozilla/5.0", "Range": "bytes=%d-" % have})
        try:
            with urllib.request.urlopen(req, timeout=60) as r:
                kind = r.headers.get("Content-Type", "")
                if "text/html" in kind:      # Google's page instead of the file: the day's download limit, or the file is gone
                    fail("Google Drive does not give out %s right now (too many downloads today, or it was moved). " % name +
                         BY_HAND % name)
                if have and r.status != 206:
                    have = 0                 # no partial answer: from the start
                with open(path, "ab" if have else "wb") as f:
                    while True:
                        b = r.read(1 << 20)
                        if not b:
                            break
                        f.write(b)
                        have += len(b)
                        if time.time() - last > 1:
                            last = time.time()
                            step("%s: downloaded %d%% (%s of %s)" % (part, have * 100 // size, gb(have), gb(size)))
        except (urllib.error.URLError, OSError) as e:
            if attempt == 4:
                fail("The download of %s broke off (%s). Press the button again to go on. " % (name, e) + BY_HAND % name)
            time.sleep(3)
    if os.path.getsize(path) != size:
        fail("The download of %s is not complete. Press the button again to go on." % name)


def sha256(part, path, size):
    h = hashlib.sha256()
    done, last = 0, 0.0
    with open(path, "rb") as f:
        while True:
            b = f.read(1 << 24)
            if not b:
                break
            h.update(b)
            done += len(b)
            if time.time() - last > 1:
                last = time.time()
                step("%s: checking %d%%" % (part, done * 100 // size))
    return h.hexdigest()


HUD_FILES = ("bar.png", "bar_arc.png", "bar_iron.png", "font.png", "font.txt")   # the texture pack's hud/ folder


MODEL_FILE = re.compile(r"models/players/([a-z]{3})/([a-z0-9]{1,12}(?:\.gtm|_\d(?:_[no])?\.png))")   # as the game asks for them


def zip_kind(path):
    """What a pack zip holds: the number of textures/*.png, of movies/*.gtm and of character models in it."""
    n = {"textures": 0, "movies": 0, "models": 0, "items": 0}
    with zipfile.ZipFile(path) as z:
        for m in z.namelist():
            low = m.lower()
            n["textures"] += low.startswith("textures/") and low.endswith(".png")
            n["movies"] += low.startswith("movies/") and low.endswith(".gtm")
            n["models"] += bool(MODEL_FILE.fullmatch(m)) and m.endswith(".gtm")
            n["items"] += low.startswith("items/") and low.endswith(".gtm")
    return n


def unpack(part, path, root, ext):
    folder = FOLDERS.get(part, part)
    out = os.path.join(root, folder)
    os.makedirs(out, exist_ok=True)
    n = 0
    last = 0.0
    with zipfile.ZipFile(path) as z:
        names = z.namelist()
        for i, m in enumerate(names):
            base = m.rsplit("/", 1)[-1]
            keep = m == folder + "/" + base and base.lower().endswith(ext) and base not in ("", ".", "..") and "\\" not in base and ":" not in base
            if m == "ATTRIBUTION.md":
                keep, base = True, "ATTRIBUTION.md"
            if part == "textures" and m == "hud/" + base and base in HUD_FILES:      # the Classic bar: <root>/HUDs/Classic
                if not base.startswith("bar"):      # the lettering comes with the game (HUDs)
                    continue
                os.makedirs(os.path.join(root, "HUDs", "Classic"), exist_ok=True)
                tmp = os.path.join(root, "HUDs", "Classic", base + ".part")
                with z.open(m) as s, open(tmp, "wb") as d:
                    shutil.copyfileobj(s, d, 1 << 20)
                os.replace(tmp, os.path.join(root, "HUDs", "Classic", base))
                continue
            into = out
            if part == "models" and (k := MODEL_FILE.fullmatch(m)):      # <root>/models/players/<class>
                keep, into = True, os.path.join(out, "players", k[1])
                os.makedirs(into, exist_ok=True)
            if not keep:
                continue
            tmp = os.path.join(into, base + ".part")
            with z.open(m) as s, open(tmp, "wb") as d:
                shutil.copyfileobj(s, d, 1 << 20)
            os.replace(tmp, os.path.join(into, base))
            n += base.lower().endswith(ext)
            if time.time() - last > 1:
                last = time.time()
                step("%s: unpacked %d%%" % (part, (i + 1) * 100 // len(names)))
    return n


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", required=True)
    ap.add_argument("--textures", action="store_true")
    ap.add_argument("--movies", action="store_true")
    ap.add_argument("--audio", action="store_true")
    ap.add_argument("--models", action="store_true")
    ap.add_argument("--items", action="store_true")
    ap.add_argument("--zip")
    ap.add_argument("--as", dest="kind", choices=("textures", "movies", "models", "items"))
    a = ap.parse_args()
    root = os.path.abspath(a.root)
    if a.zip:
        if not a.kind:
            fail("--zip needs --as textures, movies, models or items.")
        name = os.path.basename(a.zip)
        try:
            have = zip_kind(a.zip)
        except (OSError, zipfile.BadZipFile):
            fail("%s is not a zip file that can be read." % name)
        if not have[a.kind]:
            for other, n in have.items():
                if n:
                    fail("%s holds the HD %s, not the HD %s. Pick it in the HD %s row." % (name, TITLE[other], TITLE[a.kind], TITLE[other]))
            fail("%s is not a Project Gauntlet HD %s pack (no %s folder with %s files in it)."
                 % (name, TITLE[a.kind], FOLDERS.get(a.kind, a.kind), ".gtm" if a.kind == "items" else PARTS[a.kind][4]))
        with zipfile.ZipFile(a.zip) as z:
            need = sum(i.file_size for i in z.infolist()) + (1 << 28)
        if shutil.disk_usage(root).free < need:
            fail("Not enough room on the disk for the HD %s: %s free, %s needed."
                 % (TITLE[a.kind], gb(shutil.disk_usage(root).free), gb(need)))
        step("%s: unpacking %s" % (a.kind, name))
        n = unpack(a.kind, a.zip, root, PARTS[a.kind][4])
        print("DONE: %s %d" % (a.kind, n), flush=True)
        return
    want = [p for p in ("textures", "movies", "audio", "models", "items") if getattr(a, p)]
    if not want:
        fail("Nothing chosen (--textures, --movies, --audio, --models, --items).")
    work = os.path.join(root, "build", "hdget")
    os.makedirs(work, exist_ok=True)
    for part in want:
        file_id, name, size, digest, ext = PARTS[part]
        if not file_id:
            fail("The HD %s are not on the download page yet." % TITLE[part] + (" The other packs you chose are in place." if len(want) > 1 else ""))
        path = os.path.join(work, name)
        have = os.path.getsize(path) if os.path.exists(path) else 0
        free = shutil.disk_usage(root).free
        need = (size - have) + (0 if part == "audio" else size) + (1 << 28)   # the rest of the zip, its files unpacked, a little room
        if free < need:
            fail("Not enough room on the disk for the HD %s: %s free, %s needed." % (TITLE[part], gb(free), gb(need)))
        step("%s: starting the download (%s)" % (part, gb(size)))
        download(part, file_id, name, size, path)
        if sha256(part, path, size) != digest:
            os.remove(path)
            fail("%s is not the file this version of the game expects (damaged, or a newer upload). It was deleted; "
                 "try again, or update the game." % name)
        if part == "audio":                              # one file: it goes next to the game as it is
            os.replace(path, os.path.join(root, name))
            print("DONE: audio 1", flush=True)
            continue
        n = unpack(part, path, root, ext)
        os.remove(path)
        print("DONE: %s %d" % (part, n), flush=True)
    try:
        os.rmdir(work)
    except OSError:
        pass


if __name__ == "__main__":
    main()
