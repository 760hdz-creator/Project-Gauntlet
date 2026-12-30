"""Take the French and German voices and texts out of the player's own European disc (what the launcher's "Add from a European disc" runs).

usage: python -I tools/gt_lang.py --root <install dir> --iso <image of Gauntlet: Dark Legacy (Europe) for the original Xbox>

The European disc is the American one plus AUDIO_F, AUDIO_G (47 sound banks each), MOVIES_F, MOVIES_G (5 movies each) and
the French and German texts (TEXT/fr_all.rom, ger_all.rom, WDATA/*_F.WAD, SHPDATA/SHOP_F.WAD ...). About 160 MB are written:
  <root>/lang/fr/AUDIO/*.vbk  <root>/lang/fr/MOVIES/*.wmv   French
  <root>/lang/de/AUDIO/*.vbk  <root>/lang/de/MOVIES/*.wmv   German
  <root>/lang/<fr|de>/TEXT, FONTS, STATIC, STRINGS.TXT   the texts, made from both discs (see "texts" below)
The game uses them with GT_LANG=fr or GT_LANG=de (runtime/src/fs.c, lang.c). English is on the American disc already, and the
game itself still comes from there. The port's own menus (Recomp Settings, item wheel, HD shop) stay English.
Progress lines start with "## ", a failure with "ERROR: ", success ends with "DONE: languages".
Nothing from the disc leaves the player's PC.
"""
import argparse
import os
import re
import shutil
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import extract_xiso  # noqa: E402

LANGS = {"F": "fr", "G": "de"}
BANKS, MOVIES = 47, 5
WRONG = ("This image has no French and German voices. Choose Gauntlet: Dark Legacy for the original Xbox, Europe (En,Fr,De), "
         "as an .iso file (unpack a .7z or .zip first).")


def fail(msg):
    print("ERROR: " + msg, flush=True)
    sys.exit(1)


def pick(path):
    if pick_text(path):
        return os.path.join("disc", path)
    m = re.fullmatch(r"(AUDIO|MOVIES)_([FG])[\\/]([A-Z0-9_]+\.(VBK|WMV))", path, re.I)
    return m and os.path.join(LANGS[m[2].upper()], m[1].upper(), m[3])


# ---- texts ----
# The American game reads three text files (ENGLISH, HINTS_E, SCROLL_E.ROM), and has the rest of its texts in Default.xbe,
# in WDATA/*.WAD (level names) and SHPDATA/SHOP.WAD. The European one has all of it in one file per language, with the same
# entry names. So: the three files are written again with the other language's lines in them, and everything else goes into
# STRINGS.TXT (American text, tab, translation), which the game looks up as it draws (runtime/src/lang.c).
# The European disc writes an accent as a mark after the letter: * umlaut, < acute, > grave, ^ circumflex; $ is the German
# sharp s, @ a c with cedilla. In the American game * is a button picture, so the marks get codes of their own here.
MARKS = {"*": "\x04", "<": "\x05", ">": "\x06", "^": "\x07"}
SHARP_S, CEDILLA = "\x0e", "\x0f"
ROMS = ("ENGLISH.ROM", "HINTS_E.ROM", "SCROLL_E.ROM")
# Its arguments come in another order on the European disc (rank before level), or there is one more.
REWORDED = {("fr", "NEWLEVEL"): ["%s %s est maintenant\nau niveau %d: %s!\n"], ("de", "NEWLEVEL"): ["%s %s ist jetzt\nein Ebene-%d %s!\n"]}
# What the European disc has no text for in this form, or a longer one than there is room for here.
# DONE: the game draws the button's picture at a fixed place, over the gap; the spaces at the end keep the gap there.
DONE = "Press     Button when done."
OWN = {"de": {DONE: "Dru*cke     wenn Du fertig bist ", "Cancel": "Abbruch", "Speed": "Tempo", "@127CD0": "Gesundh.", "@127CDC": "Gesundh.", "Gold: %d": "Gold: %d", "Kills: %d": "Geto*tet: %d", "Exp.: %d": "Erf.: %d"},
       "fr": {DONE: "Presse     une fois termine<     ", "Gold: %d": "Or: %d", "Kills: %d": "Tue<s: %d", "Exp.: %d": "Exp.: %d"}}
NOT_TEXT = ("CREDITS", "DEFAULTNAME", "SECRETCHARACTERS", "CHEATCODES", "MAGIC99")   # names and codes: as they are


LETTERS = {"\u00e4": "a*", "\u00f6": "o*", "\u00fc": "u*", "\u00c4": "A*", "\u00d6": "O*", "\u00dc": "U*", "\u00e9": "e<", "\u00c9": "E<", "\u00e8": "e>",
           "\u00e0": "a>", "\u00f9": "u>", "\u00ea": "e^", "\u00e2": "a^", "\u00ee": "i^", "\u00f4": "o^", "\u00fb": "u^", "\u00e7": "@", "\u00df": "$"}


def encode(s, code):
    s = re.sub(r"\b[fg]r (?=Decoy)", "", re.sub("[" + "".join(LETTERS) + "]", lambda m: LETTERS[m[0]], s))   # a few texts of the disc have the letters themselves
    s = re.sub(r";([A-Z])", r"*\1", re.sub(r"([A-Za-z])([*<>^])", lambda m: m[1] + MARKS[m[2]], s))
    return s.replace("$", SHARP_S).replace("@", CEDILLA) if code == "de" else s.replace("@", CEDILLA)


def cstr(b, o, limit=None):
    e = b.index(b"\0", o)
    return b[o:e if limit is None else min(e, o + limit)].decode("latin-1")


def formats(lines):
    return re.findall(r"%[-+ 0-9.]*[a-zA-Z]", "\n".join(lines))


class Rom:
    """A text file: its sections (tag -> offset, count) and its entries (name -> lines, font, x scale, y scale)."""
    def __init__(self, b):
        self.b = b
        self.dir, n = struct.unpack_from("<2I", b)
        self.sec = {b[self.dir + 16 * i:self.dir + 16 * i + 4]: struct.unpack_from("<2I", b, self.dir + 16 * i + 4) for i in range(n)}
        at = {k[::-1].decode(): v for k, v in self.sec.items()}
        self.entries = {}
        for i in range(at["STRS"][1]):
            count, first, font, sx, sy = struct.unpack_from("<3I2f", b, at["STRS"][0] + 20 * i)
            name = cstr(b, at["DEFS"][0] + struct.unpack_from("<I", b, at["SDEF"][0] + 4 * i)[0])
            lines = [cstr(b, at["TEXT"][0] + struct.unpack_from("<I", b, at["TOFF"][0] + 4 * (first + k))[0]) for k in range(count)]
            self.entries[name] = (lines, font, sx, sy)

    def rebuilt(self, entries):
        """The same file with other lines: TEXT, TOFF and STRS are new, all else (fonts, lists, names) is copied."""
        text, toff, strs = b"", b"", b""
        for lines, font, sx, sy in entries:
            strs += struct.pack("<3I2f", len(lines), len(toff) // 4, font, sx, sy)
            for line in lines:
                toff += struct.pack("<I", len(text))
                text += line.encode("latin-1") + b"\0"
        new = {b"TXET": text, b"FFOT": toff, b"SRTS": strs}
        order = sorted(self.sec.items(), key=lambda kv: kv[1][0])     # stable: an empty section keeps its place
        start = order[0][1][0]
        out, where = bytearray(self.b[:start]), {}
        for i, (tag, (off, _)) in enumerate(order):
            end = order[i + 1][1][0] if i + 1 < len(order) else self.dir
            out += bytes(-len(out) % 4)
            where[tag] = len(out)
            out += new.get(tag, self.b[off:end])
        out += bytes(-len(out) % 4)
        struct.pack_into("<I", out, 0, len(out))
        table = bytearray(self.b[self.dir:])
        for i in range(len(self.sec)):
            struct.pack_into("<I", table, 16 * i + 4, where[bytes(table[16 * i:16 * i + 4])])
        return bytes(out + table)


def plain(s):
    return re.sub(r"\s+", " ", re.sub(r";([A-Z])", r"*\1", s)).strip().lower()


def squeezed(s):
    return re.sub(r"[^a-z0-9%]", "", s.lower())


def wrapped(words, n):
    """The words in exactly n lines of about the same length."""
    words, out = words.split(), []
    for left in range(n, 0, -1):
        want, line = sum(len(w) + 1 for w in words) / left, ""
        while words and (left == 1 or not line or len(line) + len(words[0]) / 2 < want):
            line = (line + " " + words.pop(0)).strip()
        out.append(line)
    return out


def xbe_strings(b):
    """Address -> text, for the texts in the program's data sections."""
    base, = struct.unpack_from("<I", b, 0x104)
    n, sec = struct.unpack_from("<2I", b, 0x11C)
    out = {}
    for i in range(n):
        _, va, _, raw, size, name = struct.unpack_from("<6I", b, sec - base + 56 * i)
        if cstr(b, name - base) in (".rdata", ".data"):
            for m in re.finditer(rb"(?<=\0)[\t\n\r\x20-\x7e]{2,}(?=\0)", b[raw:raw + size]):
                out[va + m.start()] = m[0].decode("latin-1")
    return out


def records(b, tag, name_at, limit):
    """The names in the records of one section of a .WAD file."""
    where, n = struct.unpack_from("<2I", b)
    sec = [struct.unpack_from("<4s3I", b, where + 16 * i) for i in range(n)]
    for t, off, count, _ in sec:
        if t == tag and count:
            size = (min([s[1] for s in sec if s[1] > off] + [where]) - off) // count
            return [cstr(b, off + size * k + name_at, limit) for k in range(count)]
    return []


def shop(b):
    return [cstr(b, o + 32, 32) for o in range(16, struct.unpack_from("<I", b)[0] - 79, 80)]


def strings_txt(us, eu, code, english, other, roms):
    """American text -> translation for everything that is not in the three text files. "@address": this one text only."""
    out, table, exact = {}, {}, {}
    menus = [k for k in english if k not in roms]
    for name in menus + [k for k in english if k in roms]:
        a, b = english[name][0], other[name][0]
        if name.startswith(NOT_TEXT):
            continue
        pairs = [("\n".join(a), "\n".join(b))] + (list(zip(a, b)) if len(a) == len(b) else [])
        for x, y in pairs:
            x, y = [re.sub(r"^(;[A-Z])+ ", "", t) for t in (x, y)]   # "(X) Select": the picture is drawn by itself
            if plain(x) and y.strip() and formats([x]) == formats([y]):
                table.setdefault(plain(x), y)
                exact.setdefault(x.strip(), y)
    found = xbe_strings(us("Default.xbe"))
    for text in found.values():
        t = exact.get(text.strip(), table.get(plain(text)))
        if t is not None and plain(t) != plain(text):
            out.setdefault(text, t.upper() if text.isupper() and "%" not in text else t)
    # The save and load windows draw line by line; each line is a text of its own, one after the other in the program.
    seq = sorted(found.items())
    keys = [squeezed(t) for _, t in seq]
    for name in menus:
        lines, new = [[t for t in "\n".join(e[name][0]).split("\n") if squeezed(t)] for e in (english, other)]
        whole = "".join(squeezed(t) for t in lines)
        if len(lines) < 2 or not new or name.startswith(NOT_TEXT):
            continue
        for i in range(len(seq)):
            n, got = 0, ""
            while i + n < len(seq) and len(got) < len(whole):
                got += keys[i + n]
                n += 1
            if got != whole or n < 2:
                continue
            t = new if len(new) == n else wrapped(" ".join(new), n)
            if [formats([x]) for x in t] == [formats([x]) for _, x in seq[i:i + n]]:
                out.update({"@%X" % va: x for (va, _), x in zip(seq[i:], t)})
    names = []
    letter = "F" if code == "fr" else "G"
    for wad in us("WDATA"):
        a, b = [records(x, b"LVEL", 20, size) for x, size in ((us("WDATA/" + wad), 16), (eu("WDATA/" + wad[:-4] + "_" + letter + ".WAD"), 64))]
        if len(a) == len(b):
            names += zip(a, b)
    names += zip(shop(us("SHPDATA/SHOP.WAD")), shop(eu("SHPDATA/SHOP_%s.WAD" % letter)))
    for x, y in names:
        if x and y:
            out.setdefault(x, y)
    out.update(OWN[code])
    esc = lambda t: t.replace("\\", "\\\\").replace("\n", "\\n").replace("\r", "\\r").replace("\t", "\\t")
    return "".join("%s\t%s\n" % (esc(k), esc(encode(v, code))) for k, v in out.items()).encode("latin-1")


def big_font(b):
    """The three pictures of the big font, as (offset, size): letters and glow (256 x 256, 4 bits), brown letters (8 bits, palette of 1 KB)."""
    n, = struct.unpack_from("<I", b, 0x48)
    o, = struct.unpack_from("<I", b, 0x58)
    big = [(b[o + 64 * i], struct.unpack_from("<I", b, o + 64 * i + 12)[0]) for i in range(n) if struct.unpack_from("<2H", b, o + 64 * i + 0x16) == (256, 256)]
    return [(at, 0x8000 if kind == 0x92 else 0x10400) for kind, at in big if kind in (0x92, 0x42)][:3] if [k for k, _ in big[:3]] == [0x92, 0x92, 0x42] else []


def glyphs(b, change=(), extra=()):
    """A font table with other character codes (change: old, new) or more of them (extra: new, drawn as)."""
    rows = [struct.unpack_from("<4I", b, i) for i in range(12, len(b) - 15, 16)]
    rows = [r for r in rows if r[0]]
    change, by = dict(change), {r[0]: r for r in rows}
    rows = [(change.get(r[0], r[0]),) + r[1:] for r in rows] + [(new,) + by[old][1:] for new, old in extra]
    return b[:12] + b"".join(struct.pack("<4I", *r) for r in rows) + b[-16:]


def texts(us, eu, new):
    english = Rom(eu("TEXT/eng_all.rom")).entries
    roms = {f: Rom(us("TEXT/" + f)) for f in ROMS}
    fonts = big_font(us("STATIC/OBJECTS.PS2")), big_font(eu("STATIC/OBJECTS.PS2"))
    if not fonts[0] or not fonts[1]:
        fail(WRONG)
    pictures, theirs = bytearray(us("STATIC/TEXTURES.PS2")), eu("STATIC/TEXTURES.PS2")
    for (a, size), (b, _) in zip(*fonts):
        pictures[a:a + size] = theirs[b:b + size]
    marks = [(ord(k), ord(v)) for k, v in MARKS.items()] + [(ord("$"), ord(SHARP_S)), (ord("@"), ord(CEDILLA))]
    by_text = {}
    for name, e in english.items():
        by_text.setdefault(tuple(e[0]), name)
    for code, rom in (("fr", "fr_all.rom"), ("de", "ger_all.rom")):
        other = Rom(eu("TEXT/" + rom)).entries
        single = {}
        for name, e in english.items():
            if len(e[0]) == len(other[name][0]):
                for x, y in zip(e[0], other[name][0]):
                    single.setdefault(x, y)
        files = {}
        for f, r in roms.items():
            entries = []
            for name, (lines, font, sx, sy) in r.entries.items():
                match = name if name in english and english[name][0] == lines else by_text.get(tuple(lines), name)
                if (code, name) in REWORDED:
                    t = REWORDED[code, name]
                elif match in other:
                    t, sx, sy = other[match][0], other[match][2], other[match][3]
                else:
                    t = [single.get(x, x) if x else x for x in lines]
                if formats(t) != formats(lines):       # the program would hand it the wrong values
                    print("## %s: %s stays English" % (code, name), flush=True)
                    t = lines
                t = [encode(x, code) for x in t]
                entries.append((t + [""] * (len(lines) - len(t)), font, sx, sy))
            files["TEXT/" + f] = r.rebuilt(entries)
        files["FONTS/FONT32.FNT"] = glyphs(eu("FONTS/FONT32.FNT"), change=marks)
        for f in ("FONTS/8HIFONTS.FNT", "FONTS/FONT8X8.FNT"):     # the small fonts have no accents: their own quotes and ^ stand in
            files[f] = glyphs(us(f), extra=[(ord(MARKS["*"]), 34), (ord(MARKS["<"]), 39), (ord(MARKS[">"]), 96), (ord(MARKS["^"]), 94),
                                            (ord(SHARP_S), ord("s")), (ord(CEDILLA), ord("c"))])
        files["STATIC/TEXTURES.PS2"] = bytes(pictures)
        files["STRINGS.TXT"] = strings_txt(us, eu, code, english, other, {k for r in roms.values() for k in r.entries})
        for f, b in files.items():
            os.makedirs(os.path.dirname(os.path.join(new, code, f)), exist_ok=True)
            with open(os.path.join(new, code, f), "wb") as h:
                h.write(b)


def folder(root):
    """Reads a file by its path below root (any case); for a folder: the names of its .WAD files."""
    def read(path):
        p = root
        for part in path.split("/"):
            p = os.path.join(p, next((x for x in os.listdir(p) if x.lower() == part.lower()), part))
        if os.path.isdir(p):
            return sorted(x for x in os.listdir(p) if x.lower().endswith(".wad"))
        with open(p, "rb") as h:
            return h.read()
    return read


def pick_text(path):
    return re.fullmatch(r"TEXT[\\/]\w+_all\.rom|(WDATA|SHPDATA)[\\/]\w+_[FG]\.WAD|FONTS[\\/]FONT32\.FNT|STATIC[\\/](OBJECTS|TEXTURES)\.PS2", path, re.I)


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
        print("## Copying the French and German files", flush=True)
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
        print("## Making the French and German texts", flush=True)
        try:
            texts(folder(os.path.join(os.path.abspath(a.root), "game")), folder(os.path.join(new, "disc")), new)
        except (FileNotFoundError, ValueError, IndexError, KeyError, struct.error):
            fail("The French and German texts could not be made from this image and the installed game.")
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
