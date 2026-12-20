#!/usr/bin/env python3
"""Takes every sound out of the player's own game files (read only) and writes a list of them.

  extract.py <game folder> <out folder> [--list-only]

Output: src/<category>/<name>_<hash>.wav (lossless, at the sound's own rate), manifest.json, manifest.csv. The same sound in
several banks is written once. A second run writes only what is missing. Movies are listed, not extracted.
"""
import collections
import csv
import glob
import json
import os
import sys
import wave

import gaudio


def write_wav(path, a, rate):
    tmp = path + ".tmp"
    with wave.open(tmp, "wb") as w:
        w.setnchannels(a.shape[1]); w.setsampwidth(2); w.setframerate(rate)
        w.writeframes(a.astype("<i2").tobytes())
    os.replace(tmp, path)


def main():
    args = [a for a in sys.argv[1:] if not a.startswith("--")]
    if len(args) != 2:
        sys.exit(__doc__)
    game, out = args
    rows = []
    for it in gaudio.inventory(game):
        rel = "src/%s/%s_%s.wav" % (it["category"], it["name"].replace(" ", "_"), it["hash"][:8])
        dst = os.path.join(out, rel)
        if "--list-only" not in sys.argv and not os.path.exists(dst):
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            write_wav(dst, gaudio.pcm(it), it["rate"])
        loops = it["loops"]
        rows.append(dict(
            id=it["name"] + "_" + it["hash"][:8], name=it["name"], category=it["category"],
            symbols=sorted({u["symbol"] for u in it["uses"]}), codec=it["codec"], rate=it["rate"], channels=it["channels"],
            samples=it["samples"], seconds=round(it["samples"] / it["rate"], 4), loops=loops,
            loop_start=0 if loops else None, loop_end=it["samples"] if loops else None,
            volume=max([u["volume"] for u in it["uses"]], default=None), hash=it["hash"], where=it["where"], source=rel,
            replacement="hd/%s/%s_%s.wav" % (it["category"], it["name"].replace(" ", "_"), it["hash"][:8]), status="original"))
    for f in sorted(glob.glob(os.path.join(game, "MOVIES", "*.wmv"))):
        rows.append(dict(id="movie_" + os.path.basename(f)[:-4], name=os.path.basename(f)[:-4], category="cinematic", symbols=[],
                         codec="WMA (in WMV)", where=[dict(file="MOVIES/" + os.path.basename(f), offset=0,
                                                           bytes=os.path.getsize(f))], status="listed only"))
    os.makedirs(out, exist_ok=True)
    with open(os.path.join(out, "manifest.json"), "w") as f:
        json.dump(rows, f, indent=1)
    keys = [k for k in rows[0] if k != "where"] + ["copies", "file", "offset"]
    with open(os.path.join(out, "manifest.csv"), "w", newline="") as f:
        w = csv.DictWriter(f, keys)
        w.writeheader()
        for r in rows:
            w.writerow({**{k: r.get(k) for k in keys}, "symbols": " ".join(r["symbols"]), "copies": len(r["where"]),
                        "file": r["where"][0]["file"], "offset": r["where"][0]["offset"]})
    n = collections.Counter(r["category"] for r in rows)
    sec = collections.Counter()
    for r in rows:
        sec[r["category"]] += r.get("seconds", 0)
    for c, k in n.most_common():
        print("%-16s %5d sounds %8.1f s" % (c, k, sec[c]))
    print("%d entries, %d copies in the files" % (len(rows), sum(len(r["where"]) for r in rows)))


if __name__ == "__main__":
    main()
