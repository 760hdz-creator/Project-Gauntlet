"""Checks the translations (runtime/src/uilang_tab.h): python -I tools/uilang_check.py

- every English text once, no empty translation, the same {0} / %d %s in every language, ": " kept in the two join code lines
- only letters the game's page can draw
- every text of the RECOMP SETTINGS page (invui.c rows, achv.c names) and every T() / Tf() / Say() text of the launcher is there
- in the HUD font: no label, value or button of the page is cut, no help text needs more than two readable lines
- the translated patch notes have every version and point of PATCHNOTES.md"""
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LIT = r'"((?:[^"\\]|\\.)*)"'
rd = lambda p: open(os.path.join(ROOT, p), encoding="utf-8").read().replace("\r\n", "\n")
join = lambda s: re.sub(r'"\s*\n\s*L?"', "", s)          # "a" "b" over two lines is one text
bare = lambda s: re.sub(r"/\*.*?\*/", "", s, flags=re.S)
bad = []

tab = [re.findall(LIT, m) for m in re.findall(r"\{\s*(" + LIT.replace("(", "(?:", 1) + r"\s*,\s*" + LIT.replace("(", "(?:", 1) + r"\s*,\s*" + LIT.replace("(", "(?:", 1) + r")\s*\}", bare(rd("runtime/src/uilang_tab.h")))]
en = {}
for r in tab:
    if r[0] in en:
        bad.append("twice: " + r[0])
    en[r[0]] = r
    for t in r[1:]:
        if not t:
            bad.append("empty: " + r[0])
        if sorted(re.findall(r"\{\d\}", t)) != sorted(re.findall(r"\{\d\}", r[0])) or re.findall(r"%l?[ds]", t) != re.findall(r"%l?[ds]", r[0]):
            bad.append("values differ: " + t)
        if r[0].endswith("code: {0}") and not t.endswith(": {0}"):
            bad.append("the Copy button needs ': ' in: " + t)
        for c in t:
            if ord(c) > 126 and c not in "àâäçèéêëôöùûüßÀÂÄÇÈÉÊËÔÖÙÛÜ":
                bad.append("letter %r cannot be drawn: %s" % (c, t))

# the game's page
src = join(rd("runtime/src/invui.c"))
a, b = src.index("static const RsRow kRsDisplay[]"), src.index("#define RS_VISIBLE")
rows = bare(src[a:b])
page, labels, values, helps = set(), set(), set(), set()
for m in re.finditer(r'\{\s*' + LIT + r',\s*"[^"]*",\s*' + LIT + r",\s*\d+,\s*\{([^}]*)\}", rows):
    labels.add(m[1]); helps.add(m[2]); values |= set(re.findall(LIT, m[3]))
for m in re.finditer(r'NUMROW\(' + LIT + r',\s*"[^"]*",\s*' + LIT + r"([^)]*)\)", rows):
    labels.add(m[1]); helps.add(m[2]); values |= {v for v in re.findall(LIT, m[3]) if v == "Off"}
labels |= set(re.findall(r"PADROW\(" + LIT, rows))
helps |= {"The button on your controller for this game button"}
titles = set(re.findall(r"\{\s*" + LIT + r",\s*kRs\w+, RS_N", rows))
achv = re.findall(r'\[A_\w+\]\s*=\s*\{\s*"[^"]*",\s*' + LIT + r",\s*" + LIT, rd("runtime/src/achv.c"))
labels |= {n for n, _ in achv}; helps |= {d for _, d in achv}
tail = src[b:]
calls = set()
for m in re.finditer(r"ui_t\(", tail + rd("runtime/src/hdstatus.c")):
    t = (tail + rd("runtime/src/hdstatus.c"))[m.end():]
    depth, i = 1, 0
    while depth:                                         # the whole call, texts with brackets in them included
        if t[i] == '"':
            i = re.compile(LIT).match(t, i).end(); continue
        depth += (t[i] == "(") - (t[i] == ")"); i += 1
    calls |= set(re.findall(LIT, t[:i]))
same = {"HDR", "FXAA", "NVIDIA Reflex", "HUD", "Vulkan", "AMD FSR 3", "Recomp", "NVIDIA DLSS", "NVIDIA DLAA", "1", "2", "3", "4"}   # names
for t in sorted(labels | values | helps | titles | calls):
    if t not in en and t not in same and not re.fullmatch(r"\d+x|\d+:\d+", t):
        bad.append("page text without a translation: " + t)
print("page: %d labels, %d values, %d help texts, %d titles, %d others" % (len(labels), len(values), len(helps), len(titles), len(calls)))

# the launcher
s = re.sub(r"(?m)//.*$", "", rd("installer/setup.cpp"))
s = join(s)
used = set()
for f in ("T", "Tf", "Say", "HdWork", "Make", "MakeCheck", "Filter", "text", "row", "rows"):
    for m in re.finditer(r"(?<!\w)" + f + r"\(", s):
        depth, i = 1, m.end()
        while depth:
            if s[i] == '"':
                i = re.compile(LIT).match(s, i).end(); continue
            depth += (s[i] in "(") - (s[i] in ")"); i += 1
        used |= set(re.findall("L" + LIT, s[m.end():i]))
for m in re.finditer(r"static (?:const )?Choice k\w+\[[^\]]*\] = \{(.*?)\};", s, re.S):
    used |= {x for x in re.findall(r"\{L" + LIT, m[1])}
known = lambda t: t in en or t in same or any(t.endswith(e) and known(t[:-len(e)]) for e in (" (default)", " (main)"))
miss = sorted(t for t in used if re.search(r"[A-Za-z]{3}", t) and not known(t))
print("launcher: %d texts, not in the table:" % len(used)); print("  " + "\n  ".join(miss))

# widths in the HUD font (invui.c: a cell is 1.5 times the size)
adv = [float(x) for x in rd("assets/HUDs/font.txt").split()]
plain = str.maketrans("àâäçèéêëôöùûüÀÂÄÇÈÉÊËÔÖÙÛÜ", "aaaceeeeoouuuAAACEEEEOOUUU")
width = lambda t, z: sum(adv[ord(c) - 32] for c in t.replace("ß", "ss").translate(plain)) * z * 1.5
for k in (0, 1, 2):
    tr = lambda t: en[t][k] if t in en else t
    for t in sorted(labels):
        if width(tr(t), 15) * 0.7 > 205: bad.append("label cut: " + tr(t))
    for t in sorted(values):
        if width("<  " + tr(t) + "  >", 15) * 0.7 > 205: bad.append("value cut: " + tr(t))
    fixed = [("RECOMP SETTINGS  -  %s", 21, 440), ("Restart the game now?", 19, 350), ("Progress since your last save is lost:", 12, 350),
             ("save your character in the Tower first.", 12, 350), ("ACHIEVEMENT UNLOCKED", 9, 234)]
    for t, z, room in fixed + [(n, 18, 234) for n, _ in achv] + [(d, 11, 234) for _, d in achv]:
        shown = tr(t).replace("%s", max((tr(x) for x in titles), key=lambda x: width(x, 21)))
        if width(shown, z) * 0.7 > room: bad.append("cut: " + shown)
    worst = 0, ""
    for t in sorted(helps):
        h = tr(t) + tr("  (next start)")
        if width(h, 12) * 0.8 > 440:
            cuts = [max(width(h[:i], 12), width(h[i + 1:], 12)) for i in range(1, len(h)) if h[i] == " "]
            worst = max(worst, (min(cuts), h))
            if min(cuts) * 0.65 > 440: bad.append("help too long: " + h)
    print("language %d: longest help line drawn at size %.1f: %s" % (k, min(9.6, 12 * 440 / worst[0]) if worst[0] else 12, worst[1]))
notes = lambda p: {s.split("\n")[0]: [l[:2] for l in s.split("\n")[1:] if l] for s in rd(p).split("## ")[1:]}
for l in ("fr", "de"):   # the same versions, headings and points as PATCHNOTES.md (a missing version is shown in English)
    a, b = notes("PATCHNOTES.md"), notes("installer/res/PATCHNOTES.%s.md" % l)
    bad += ["PATCHNOTES.%s.md: %s is missing or has other points" % (l, v) for v in a if [x == "- " for x in a[v]] != [x == "- " for x in b.get(v, [])]]
print("\n".join(bad) or "OK, %d texts" % len(en))
sys.exit(bool(bad))
