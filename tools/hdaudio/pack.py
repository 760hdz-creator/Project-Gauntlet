#!/usr/bin/env python3
"""Makes the whole HD library from the approved choices and puts it into one file for the game.

  pack.py prepare <game> <out>                inputs for audiosr_run.py in <out>/ai (magic, pickups, menu)
  pack.py render  <game> <out> [sounds|music] every sound -> <out>/hd/<id>.s16 + .json (measurements); a second run does the rest
  pack.py build   <game> <out> <pack file>    the file for the game (runtime/src/hdaudio.c reads it)

Choices (listening test of 2026-12-19): CHOICE per category, PICK for single sounds. A sound that fails a check falls back to
the faithful version, then to clean resampling, then to the game's own.
"""
import json
import os
import struct
import sys
from multiprocessing import Pool

import numpy as np
import scipy.signal as sg
import soundfile as sf

import gaudio
import remaster as rm
from poc import measure

SR = 48000
CHOICE = dict(magic="ai_master", pickup="ai_master", ui="ai_master", ambience="faithful")      # all others: cinematic
PICK = dict(hammer="remastered", suprshot="ai", piano="faithful")   # piano (Ghost Town): shrill with the made-up treble, a player said
BUS = dict(music=0, announcer=2)                                                                # all others: 1 = effects
# After the first play test (too loud and distorted; chests, magic and teleports worst): these sounds go down, and so does their
# AI band, which had made 5 to 16 kHz 6 to 11 dB stronger. TRIM_DB leaves room for peaks, so the limiter has little to do.
LEVEL = dict(magic=-3.0, pickup=-3.0, ui=-2.0, boss_attack=-1.5)
AI_BAND_DB = -5.0
STORE_DB = -8.0                                 # peaks of the finished sounds pass full scale; the game takes this back
ROOM_S, DUCK_MUSIC, DUCK_FX, TRIM_DB = 1.3, 3.0, 2.5, -6.0


def ident(it):
    return it["name"].replace(" ", "_") + "_" + it["hash"][:8]


def choice(it):
    return PICK.get(it["name"], CHOICE.get(it["category"], "cinematic"))


def ai_band(it, low, path):
    y = sf.read(path)[0]
    n = len(low)
    y = np.pad(y, (0, max(0, n - len(y))))[:n, None]
    m = min(n, SR)
    y = np.roll(y, int(np.argmax(sg.correlate(low[:m, 0], y[:m, 0])) - (m - 1)), 0)
    fc = rm.crossover(it["rate"])
    y = y * np.sqrt((rm.lowpass(low, fc) ** 2).sum() / max((rm.lowpass(y, fc) ** 2).sum(), 1e-12))
    return rm.limit_hf(y - rm.lowpass(y, fc), low, it["rate"])


def check(x, plain, loops, bands):
    """Reasons against x (dry, before the room), compared with the cleanly resampled original"""
    if not np.isfinite(x).all() or x.shape != plain.shape:
        return ["broken"], {}
    two = [np.repeat(v, 2, 1) if v.shape[1] == 1 else v for v in (x, plain)]
    m = measure(two[0], len(x), two[1], rm.eq(two[1], bands))
    o = measure(two[1], len(x), two[1])
    f = []
    if abs(m["shift_ms"]) > 1 or abs(m["onset_ms"]) > 1: f.append("moved in time")
    if m["true_peak_db"] > -STORE_DB - .2: f.append("too high peaks")
    if len(x) > SR / 2 and abs(m["dc"]) > .002 + abs(o["dc"]): f.append("DC")
    if loops and m["loop_jump"] > max(2, 1.5 * o["loop_jump"]): f.append("loop jump")
    if m["likeness_eq"] < .85: f.append("unlike the original")
    if m["crest_db"] - o["crest_db"] > 6: f.append("much spikier")
    if o["stereo_corr"] < .999 and abs(m["stereo_corr"] - o["stereo_corr"]) > .15: f.append("stereo picture")
    if abs(m["loudness"] - o["loudness"]) > 2: f.append("loudness")
    # noise or a pre-echo in silence: quiet 10 ms pieces after a quiet piece, above 60 Hz (the DC filter rings under 15 Hz)
    k = 480
    if len(x) > 3 * k:
        hear = sg.sosfilt(sg.butter(4, 60, "high", fs=SR, output="sos"), x, axis=0)
        e = [rm.db(np.sqrt((v[:len(v) // k * k].reshape(-1, k * v.shape[1]) ** 2).mean(1))) for v in (hear, plain)]
        quiet = e[1] < -70
        quiet[1:] &= quiet[:-1].copy()
        if quiet.any() and e[0][quiet].max() > -52: f.append("noise in silence")
    return f, m


def render(job):
    it, out = job
    base = os.path.join(out, "hd", ident(it))
    loops = bool(it.get("loops"))
    low, plain = rm.clean(it)
    g = rm.GROUP[it["category"]]
    ai_path = os.path.join(out, "ai", ident(it) + "_audiosr.wav")
    want, log = choice(it), []
    for v in dict.fromkeys([want, "remastered" if want.startswith("ai") else want, "faithful", "clean"]):
        if v == "clean":
            x, send, bands = plain, -99, []
        else:
            if v.startswith("ai"):
                if it["rate"] > 24000 or not os.path.exists(ai_path):
                    log.append("%s: no AI band" % v)
                    continue
                hf = ai_band(it, low, ai_path) * rm.lin(AI_BAND_DB)
            else:
                hf = rm.hf_dsp(low, it["rate"], it["category"])
            if v == "ai":
                x, send, bands = low + hf, -99, []
            else:
                preset = "remastered" if v == "ai_master" else v
                x, send = rm.master(low, hf, it["category"], preset, loops)
                bands = rm.PRESETS[preset][g]["eq"]
        if v != "clean":                        # only the peaks are too high for the file: take those down, keep the version
            x = rm.limit(x, -STORE_DB - .5)
        bad, m = check(x, plain, loops, bands)
        if v == "clean":                        # the reference itself: only its peaks can be wrong
            bad = [b for b in bad if b in ("broken", "too high peaks")]
        if not bad:
            break
        log.append("%s: %s" % (v, ", ".join(bad)))
    else:
        v = "original"
    if v != "original":
        x = x * rm.lin(LEVEL.get(it["category"], 0))
        pcm = np.clip(np.rint(x * rm.lin(STORE_DB) * 32767), -32768, 32767).astype("<i2")
        with open(base + ".s16", "wb") as f:
            f.write(pcm.tobytes())
    r = dict(id=ident(it), category=it["category"], want=want, version=v, send=float(send), frames=len(x), channels=x.shape[1], notes=log, measured=m)
    with open(base + ".json", "w") as f:
        json.dump(r, f)
    return r


def block_hash(data):
    """32-bit hash of every 36-byte block (the same in hdaudio.c)"""
    w = np.frombuffer(data[:len(data) // 36 * 36], "<u4").reshape(-1, 9)
    h = np.full(len(w), 0x811C9DC5, np.uint32)
    for i in range(9):
        h = (h ^ w[:, i]) * np.uint32(0x01000193)
        h ^= h >> np.uint32(15)
    return h


def sound_hash(data):
    h = block_hash(data).astype(np.uint64)
    k = (np.arange(len(h), dtype=np.uint64) * np.uint64(2) + np.uint64(1)) * np.uint64(0x9E3779B97F4A7C15)
    return int((h * k).sum(dtype=np.uint64))


def build(items, out, dst):
    sounds, tunes, hashes, pcm = [], [], [], []
    pos = [0]

    def data(r):
        p = os.path.join(out, "hd", r["id"] + ".s16")
        a = pos[0]
        pcm.append(p)
        pos[0] += os.path.getsize(p)
        return a
    done = []
    for it in items:
        p = os.path.join(out, "hd", ident(it) + ".json")
        if not os.path.exists(p):
            sys.exit("not rendered yet: " + ident(it))
        r = json.load(open(p))
        if r["version"] != "original":
            done.append((it, r))
    for it, r in done:                          # first all sounds (the game keeps them in memory), then the tunes
        if not stream(it):
            d = it["data"][0]
            sounds.append((sound_hash(d), len(d), it["rate"], r["frames"], BUS.get(it["category"], 1), r["send"], data(r)))
    sound_bytes = pos[0]
    for it, r in done:
        if stream(it):
            h = np.stack([block_hash(d) for d in it["data"]], 1)
            tunes.append((len(h), it["rate"], h.shape[1], r["frames"], r["send"], sum(map(np.size, hashes)), data(r)))
            hashes.append(h)
    # anchors: in every 16 blocks one whose hash exists only once in all tunes
    allh = np.concatenate([h.ravel() for h in hashes]) if hashes else np.zeros(0, np.uint32)
    order = np.argsort(allh, kind="stable")
    s = allh[order]
    once = np.ones(len(s), bool)
    once[1:] &= s[1:] != s[:-1]
    once[:-1] &= s[1:] != s[:-1]
    unique = np.zeros(len(s), bool)
    unique[order] = once
    anchors, a = [], 0
    for t, h in enumerate(hashes):
        u = unique[a:a + h.size].reshape(h.shape)
        a += h.size
        for c in range(h.shape[1]):
            b = np.flatnonzero(u[:, c])
            b = b[np.unique(b // 16, return_index=True)[1]]
            anchors.append(np.stack([h[b, c], np.full(len(b), t * 2 + c, np.uint32), b.astype(np.uint32)], 1))
    anchors = np.concatenate(anchors) if anchors else np.zeros((0, 3), np.uint32)
    anchors = anchors[np.argsort(anchors[:, 0], kind="stable")].astype("<u4")
    sounds.sort()
    if len({x[0] for x in sounds}) != len(sounds):
        sys.exit("two sounds share a hash")
    ir = rm.room(ROOM_S).astype("<f4")
    head = struct.pack("<8s6I4f2Q", b"GTHDAU01", len(sounds), len(tunes), len(anchors), len(allh), len(ir), 0,
                       rm.lin(-STORE_DB), DUCK_MUSIC, DUCK_FX, TRIM_DB, sound_bytes, 0)
    tab = b"".join(struct.pack("<Q4IfIQ", h, n, rate, fr, bus, rm.lin(send) if send > -60 else 0, 0, o) for h, n, rate, fr, bus, send, o in sounds)
    tab += b"".join(struct.pack("<4IfIQ", b, rate, ch, fr, rm.lin(send) if send > -60 else 0, hp, o) for b, rate, ch, fr, send, hp, o in tunes)
    body = tab + anchors.tobytes() + allh.astype("<u4").tobytes() + ir.tobytes()
    start = (len(head) + len(body) + 4095) // 4096 * 4096
    head = head[:-8] + struct.pack("<Q", start)
    with open(dst + ".tmp", "wb") as f:
        f.write(head + body)
        f.write(bytes(start - f.tell()))
        for p in pcm:
            with open(p, "rb") as g:
                f.write(g.read())
        total = f.tell()
    os.replace(dst + ".tmp", dst)
    print("%d sounds (%.0f MB), %d tunes, %d anchors, %.2f GB -> %s" % (len(sounds), sound_bytes / 1e6, len(tunes), len(anchors), total / 1e9, dst))


def stream(it):
    return it["where"][0]["file"].lower().endswith(".ads")


def main():
    mode, game, out = sys.argv[1:4]
    items = [it for it in gaudio.inventory(game)]
    if mode == "prepare":
        os.makedirs(os.path.join(out, "ai"), exist_ok=True)
        n = 0
        for it in items:
            p = os.path.join(out, "ai", ident(it) + "_in.wav")
            if choice(it).startswith("ai") and it["rate"] <= 24000 and not os.path.exists(p):
                sf.write(p, rm.clean(it)[1], SR, "FLOAT")
                n += 1
        print(n, "inputs written")
    elif mode == "render":
        os.makedirs(os.path.join(out, "hd"), exist_ok=True)
        kind = sys.argv[4] if len(sys.argv) > 4 else ""
        todo = [it for it in items if not os.path.exists(os.path.join(out, "hd", ident(it) + ".json")) and kind in ("", "music" if stream(it) else "sounds")
                and not (choice(it).startswith("ai") and it["rate"] <= 24000 and not os.path.exists(os.path.join(out, "ai", ident(it) + "_audiosr.wav")))]
        todo.sort(key=lambda it: -it["samples"])
        print(len(todo), "to render", flush=True)
        with Pool(4 if kind == "music" else 8) as p:
            for i, r in enumerate(p.imap_unordered(render, [(it, out) for it in todo])):
                if r["notes"] or i % 100 == 99:
                    print(i + 1, r["id"], r["category"], "->", r["version"], "|", "; ".join(r["notes"]), flush=True)
    else:
        build(items, out, sys.argv[4])


if __name__ == "__main__":
    main()
