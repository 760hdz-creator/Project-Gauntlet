#!/usr/bin/env python3
"""Materials list for the game's "Materials" effect (GT_PBR): which textures are metal, and how smooth they are.

    python tools/hdtex/materials.py embed out/hdsrc out/mat [--device cpu]
    python tools/hdtex/materials.py sort  out/hdsrc out/mat [--sheets]
    python tools/hdtex/materials.py write out/mat runtime/src/pbr_builtin.h [--fix out/mat/fix.txt]

The game cannot tell metal from stone by colour (gold trims are grey textures tinted by the level), so every
extracted texture (extract.py) is sorted by an image model: CLIP (openai/clip-vit-base-patch32, MIT licence) compares
the picture with a few sentences per material ("a texture of polished gold metal", "a texture of rough grey stone").
embed: the picture features of every texture -> <work>/embed.npz (the slow step, done once).
sort:  the best material per texture and how sure the model is -> <work>/sorted.tsv; --sheets also writes one
       contact sheet per material (<work>/sheet_<material>.png, most sure first) to look at.
write: the metal and smooth textures -> a C table the runtime compiles in, keyed by the pack key (the name of the
       texture's PNG). fix.txt lines "<key> <material>" overrule the model ("none" takes a texture out).
Small textures (under 32 texels), the 4-bit alpha textures (fonts, masks) and the MAPS / movie banks are left out.
"""
import argparse
import os
import sys

import numpy as np
from PIL import Image

MODEL = "openai/clip-vit-base-patch32"
# material: (metal, smoothness, sentences). metal < 0: not written to the table (the game's own guess is used).
MATERIALS = {
    "gold":    (1.0, 0.60, ["a texture of shiny gold metal", "golden ornament, polished gold surface", "brass or gold plating"]),
    "steel":   (1.0, 0.55, ["a texture of steel or iron metal plates", "a metal sword blade", "polished silver armour", "riveted iron surface"]),
    "rusty":   (0.8, 0.35, ["a texture of rusty iron metal", "old corroded bronze metal", "rusted chains"]),
    "coin":    (1.0, 0.60, ["a coin", "a round embossed metal medallion"]),
    "ice":     (0.0, 0.75, ["a texture of an ice wall", "icicles", "frozen blue ice surface"]),
    "gem":     (0.0, 0.80, ["a cut gemstone", "a pile of jewels", "a glass potion bottle"]),
    "marble":  (0.0, 0.55, ["a texture of polished marble floor", "glossy glazed tiles"]),
    "stone":   (-1, 0, ["a texture of rough grey stone wall", "stone bricks", "rock cliff surface", "cobblestone floor"]),
    "wood":    (-1, 0, ["a texture of wooden planks", "tree bark", "a wooden door"]),
    "cloth":   (-1, 0, ["a texture of cloth fabric", "a banner or tapestry", "leather"]),
    "skin":    (-1, 0, ["a texture of a creature's skin", "a face of a character", "fur or scales of a monster"]),
    "plants":  (-1, 0, ["a texture of grass", "leaves and vines", "moss"]),
    "ground":  (-1, 0, ["a texture of dirt ground", "sand", "mud", "snow"]),
    "liquid":  (-1, 0, ["a texture of water", "lava", "slime"]),
    "glow":    (-1, 0, ["a glowing light effect on black", "a soft blurry blob of light", "a magic orb", "a ring of light", "fire flames", "smoke or clouds", "magic sparkles", "sky"]),
    "bone":    (-1, 0, ["a texture of bones and skulls"]),
    "picture": (-1, 0, ["text lettering", "an icon or symbol", "a painted illustration", "a menu button"]),
}
SKIP_BANKS = ("MAPS", "SELECT", "STATIC", "CREDITS", "INVENTORY", "TITLE", "SONY", "GROUP1", "...")


def manifest(src):
    rows = []
    with open(os.path.join(src, "manifest.tsv"), encoding="utf-8") as f:
        next(f)
        for line in f:
            key, w, h, fmt, uses, banks = line.rstrip("\n").split("\t")
            rows.append((key, int(w), int(h), fmt, banks))
    return rows


def wanted(row):
    key, w, h, fmt, banks = row
    if fmt == "92" or min(w, h) < 32:
        return False
    tops = {b.split("/")[0].upper() for b in banks.split(",")}
    return not tops <= set(SKIP_BANKS)


def picture(src, key, size=224):
    """The texture on mid grey (see-through parts would otherwise be black or white noise), enlarged without blur."""
    im = Image.open(os.path.join(src, key + ".png")).convert("RGBA")
    bg = Image.new("RGBA", im.size, (96, 96, 96, 255))
    im = Image.alpha_composite(bg, im).convert("RGB")
    return im.resize((size, size), Image.NEAREST if max(im.size) < 64 else Image.BICUBIC)


def load_model(device):
    import torch
    from transformers import CLIPModel, CLIPProcessor
    return torch, CLIPModel.from_pretrained(MODEL).to(device).eval(), CLIPProcessor.from_pretrained(MODEL)


def embed(a):
    rows = [r for r in manifest(a.src) if wanted(r)]
    torch, model, proc = load_model(a.device)
    out = []
    for i in range(0, len(rows), 64):
        ims = [picture(a.src, r[0]) for r in rows[i:i + 64]]
        with torch.no_grad():
            f = model.get_image_features(**proc(images=ims, return_tensors="pt").to(a.device))
        if not isinstance(f, torch.Tensor):
            f = f.pooler_output
        out.append(torch.nn.functional.normalize(f, dim=-1).cpu().numpy().astype(np.float16))
        if i % 1280 == 0:
            print("%d / %d" % (i, len(rows)), flush=True)
    os.makedirs(a.work, exist_ok=True)
    np.savez(os.path.join(a.work, "embed.npz"), keys=np.array([r[0] for r in rows]), feat=np.concatenate(out))
    print("%d textures -> %s" % (len(rows), os.path.join(a.work, "embed.npz")))


def sort(a):
    d = np.load(os.path.join(a.work, "embed.npz"))
    keys, feat = d["keys"], d["feat"].astype(np.float32)
    torch, model, proc = load_model("cpu")
    names = list(MATERIALS)
    cols = []
    for n in names:
        with torch.no_grad():
            t = model.get_text_features(**proc(text=MATERIALS[n][2], return_tensors="pt", padding=True))
        if not isinstance(t, torch.Tensor):
            t = t.pooler_output
        t = torch.nn.functional.normalize(t, dim=-1).numpy()
        cols.append((feat @ t.T).max(axis=1))      # the best sentence of the material
    s = np.stack(cols, axis=1) * 100.0
    p = np.exp(s - s.max(axis=1, keepdims=True))
    p /= p.sum(axis=1, keepdims=True)
    best = p.argmax(axis=1)
    info = {r[0]: r for r in manifest(a.src)}
    with open(os.path.join(a.work, "sorted.tsv"), "w", encoding="utf-8") as f:
        f.write("key\tmaterial\tsure\tsecond\tw\th\tbanks\n")
        for i, k in enumerate(keys):
            o = np.argsort(-p[i])
            r = info[str(k)]
            f.write("%s\t%s\t%.3f\t%s\t%d\t%d\t%s\n" % (k, names[o[0]], p[i, o[0]], names[o[1]], r[1], r[2], r[4]))
    for j, n in enumerate(names):
        idx = np.where(best == j)[0]
        print("%-8s %5d   sure > 0.6: %5d" % (n, len(idx), int((p[idx, j] > 0.6).sum())))
        if a.sheets and len(idx):
            idx = idx[np.argsort(-p[idx, j])]
            pick = list(idx[:120]) + list(idx[np.linspace(120, len(idx) - 1, 80).astype(int)] if len(idx) > 200 else idx[120:200])
            sheet = Image.new("RGB", (20 * 98, ((len(pick) + 19) // 20) * 98), (20, 20, 20))
            for q, i in enumerate(pick):
                sheet.paste(picture(a.src, str(keys[i]), 96), (q % 20 * 98, q // 20 * 98))
            sheet.save(os.path.join(a.work, "sheet_%s.png" % n))


def fnv(s):
    h = 0xCBF29CE484222325
    for c in s.encode():
        h = ((h ^ c) * 0x100000001B3) & 0xFFFFFFFFFFFFFFFF
    return h


def write(a):
    rows = {}
    with open(os.path.join(a.work, "sorted.tsv"), encoding="utf-8") as f:
        next(f)
        for line in f:
            k, m, sure = line.split("\t")[:3]
            if MATERIALS[m][0] >= 0 and float(sure) >= a.sure:
                rows[k] = m
    if a.fix and os.path.exists(a.fix):
        for line in open(a.fix, encoding="utf-8"):
            p = line.split("#")[0].split()
            if len(p) == 2:
                rows.pop(p[0], None)
                if p[1] != "none":
                    if MATERIALS[p[1]][0] < 0:
                        sys.exit("fix: %s is not a material of the table" % p[1])
                    rows[p[0]] = p[1]
    with open(a.out, "w", encoding="utf-8", newline="\n") as f:
        f.write("/* Made by tools/hdtex/materials.py: do not edit. Textures that are metal or smooth, by pack key\n"
                " * (FNV-1a 64 of the key text \"<tex0>-<clut>-<bits>\"). { key hash, metal, smoothness }. */\n")
        for k in sorted(rows, key=fnv):
            mt = MATERIALS[rows[k]]
            f.write("{ 0x%016Xull, %.2ff, %.2ff },   /* %s */\n" % (fnv(k), mt[0], mt[1], rows[k]))
    print("%d textures -> %s" % (len(rows), a.out))


def main():
    ap = argparse.ArgumentParser()
    sp = ap.add_subparsers(dest="cmd", required=True)
    p = sp.add_parser("embed"); p.add_argument("src"); p.add_argument("work"); p.add_argument("--device", default="cuda")
    p = sp.add_parser("sort"); p.add_argument("src"); p.add_argument("work"); p.add_argument("--sheets", action="store_true")
    p = sp.add_parser("write"); p.add_argument("work"); p.add_argument("out"); p.add_argument("--fix"); p.add_argument("--sure", type=float, default=0.6)
    a = ap.parse_args()
    {"embed": embed, "sort": sort, "write": write}[a.cmd](a)


if __name__ == "__main__":
    main()
