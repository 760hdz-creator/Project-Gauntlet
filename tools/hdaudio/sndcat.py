"""Writes runtime/src/sndcat.h: which volume slider each of the game's bank sounds belongs to.

Usage: python tools/hdaudio/sndcat.py <game folder>

The table holds only the 64-bit hash of each sound's data (the same hash as hdaudio.c and pack.py) and a group number,
nothing of the sounds themselves. dsound.c looks a sound up when it starts, with HD audio on or off, and multiplies its
volume by that group's slider (RECOMP SETTINGS > AUDIO).
"""
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gaudio  # noqa: E402

# group numbers: the same order as SND_GROUPS in dsound.c
GROUP = dict(announcer=1, character_voice=2, enemy_voice=3, boss_voice=3, weapon=4, footstep=4, explosion=4,
             magic=5, boss_attack=5, ambience=6, ui=7, pickup=7, music=8)   # anything else: 0 (other effects)
NAMES = ["other effects", "announcer", "hero voices", "enemies and bosses", "weapons and hits", "magic", "ambience",
         "menus and pickups", "music in a level"]


def block_hash(d):
    import numpy as np
    w = np.frombuffer(d[:len(d) // 36 * 36], "<u4").reshape(-1, 9)
    h = np.full(len(w), 0x811C9DC5, np.uint32)
    for i in range(9):
        h = (h ^ w[:, i]) * np.uint32(0x01000193)
        h ^= h >> np.uint32(15)
    return h


def sound_hash(d):
    import numpy as np
    h = block_hash(d).astype(np.uint64)
    k = (np.arange(len(h), dtype=np.uint64) * np.uint64(2) + np.uint64(1)) * np.uint64(0x9E3779B97F4A7C15)
    return int((h * k).sum(dtype=np.uint64))


def main():
    game = sys.argv[1]
    out = os.path.join(os.path.dirname(__file__), "..", "..", "runtime", "src", "sndcat.h")
    tab, count, clash = {}, [0] * len(NAMES), 0
    for it in gaudio.inventory(game):
        if it["where"][0]["file"].lower().endswith(".ads"):
            continue                                   # streamed music: dsound.c knows it without a table
        g = GROUP.get(it["category"], 0)
        for d in it["data"]:
            if len(d) < 36:
                continue
            h = sound_hash(d)
            if h in tab and tab[h] != g:
                clash += 1
            tab[h] = g
    for g in tab.values():
        count[g] += 1
    with open(out, "w", newline="\n") as f:
        f.write("/* Made by tools/hdaudio/sndcat.py: the hash of each bank sound (as hdaudio.c) and its volume group. */\n")
        f.write("/* %s */\n" % ", ".join("%d %s: %d" % (i, n, c) for i, (n, c) in enumerate(zip(NAMES, count))))
        f.write("static const struct { uint64_t hash; uint8_t group; } kSndCat[%d] = {\n" % len(tab))
        for h in sorted(tab):
            f.write("    {0x%016xull, %d},\n" % (h, tab[h]))
        f.write("};\n")
    print(len(tab), "sounds,", clash, "with two groups;", ", ".join("%s %d" % (n, c) for n, c in zip(NAMES, count)))


if __name__ == "__main__":
    main()
