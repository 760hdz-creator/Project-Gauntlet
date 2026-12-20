#!/usr/bin/env python3
"""Listening test: 24 sounds and one battle scene in every version, with measurements.

  poc.py prepare <game> <out>                          out/work/*_in.wav for audiosr_run.py (effects only)
  poc.py render  <game> <out> <AP-BWE> <ap-bwe models> out/<sound>/<version>.wav, out/samples.tsv, out/quality.csv

Versions: original = the game's own mixer code; clean = better resampler only (A2); faithful / remastered / cinematic = the
presets on the rule-based high band (remastered is the test plan's B); ai = AI high band, no mastering (C); ai_master = AI high
band with the remastered chain (D). AI = AP-BWE for voices and music, AudioSR for effects.
"""
import csv
import os
import sys
from concurrent.futures import ThreadPoolExecutor

import numpy as np
import scipy.signal as sg
import soundfile as sf

import engine_ref
import gaudio
import remaster as rm

SR = 48000
SAMPLES = [  # record, title, seconds of music (start, length)
    ("ses000", "Announcer: needs food"), ("ses001", "Announcer: badly"), ("rune018", "Announcer: bravery"),
    ("att2000", "Announcer: life force"), ("war1", "Announcer: hero name"), ("s9007", "Sumner: Lich defeated"),
    ("warvict", "Warrior: victory"), ("valvict", "Valkyrie: victory"), ("golmroar", "Golem: roar"),
    ("lichroar", "Boss: Lich roar"), ("sk1taun2", "Boss: Skorne taunt"),
    ("batt1", "Music: battlefield", (20, 20)), ("castle1", "Music: castle", (12, 20)), ("dream6c", "Music: dream realm", (10, 20)),
    ("potion1", "Magic: potion blast"), ("hammer", "Magic: thunder hammer"), ("brthfire", "Magic: fire breath"),
    ("axhit1", "Hit: stone"), ("axhit3", "Hit: metal"), ("suprshot", "Super shot"),
    ("suicide", "Barrel explosion"), ("gold", "Pick up gold"), ("firesml1", "Loop: fire"), ("selsel", "Menu: select")]
VERSIONS = ["original", "clean", "faithful", "remastered", "cinematic", "ai", "ai_master"]


def cut(it, span):
    if not span:
        return it
    a, n = int(span[0] * it["rate"] / 64), int(span[1] * it["rate"] / 64)
    return dict(it, data=[d[a * 36:(a + n) * 36] for d in it["data"]], samples=n * 64)


def stereo(x):
    return np.repeat(x, 2, 1) if x.shape[1] == 1 else x


def with_room(x, send, seconds, loops):
    if loops and send > -60:
        k = int(np.ceil(seconds * SR / len(x))) + 1
        return rm.add_room(np.tile(x, (k + 1, 1)), send, seconds)[k * len(x):(k + 1) * len(x)]
    return rm.add_room(x, send, seconds)


ROOM = {"faithful": .5, "remastered": .8, "cinematic": 1.3}


def versions(it, eng, net, asr):
    """{version: stereo signal at 48 kHz} and the parts the checks need"""
    low, plain = rm.clean(it)
    n, cat, loops = len(low), it["category"], bool(it.get("loops"))
    hf = rm.hf_dsp(low, it["rate"], cat)
    ai = np.zeros_like(low)
    if it["rate"] <= 24000:
        if asr is not None:
            y = np.pad(asr, (0, max(0, n - len(asr))))[:n, None]
            m = min(n, SR)
            lag = int(np.argmax(sg.correlate(y[:m, 0], low[:m, 0])) - (m - 1))
            y = np.roll(y, -lag, 0)
            fc = rm.crossover(it["rate"])
            y = y * np.sqrt((rm.lowpass(low, fc) ** 2).sum() / max((rm.lowpass(y, fc) ** 2).sum(), 1e-12))
            ai = rm.limit_hf(y - rm.lowpass(y, fc), low, it["rate"])
        else:
            ai = rm.hf_ai(low, it["rate"], net)
    out = {"original": stereo(np.stack([eng.play(d, it["rate"], n, loops) for d in it["data"]], 1).astype(float)), "clean": stereo(plain)}
    for p in rm.PRESETS:
        x, send = rm.master(low, hf, cat, p, loops)
        out[p] = with_room(x, send, ROOM[p], loops)
    out["ai"] = stereo(low + ai)
    x, send = rm.master(low, ai, cat, "remastered", loops)
    out["ai_master"] = with_room(x, send, ROOM["remastered"], loops)
    return out, n


def attack_shift(b, r):
    """Time in ms by which the level's rises moved (cross-correlation of the rising level, 0.25 ms steps)"""
    k = 12

    def rise(x):
        e = np.abs(x).max(1)
        e = np.sqrt((e[:len(e) // k * k].reshape(-1, k) ** 2).mean(1))
        return np.maximum(np.diff(np.sqrt(np.convolve(e, np.ones(8) / 8, "same"))), 0)
    c = sg.correlate(rise(b), rise(r))
    m, w = len(c) // 2, 80
    return float(np.argmax(c[max(0, m - w):m + w + 1]) - min(m, w)) * k / 48


def bandwidth(x):
    f, p = sg.welch(x.mean(1), SR, nperseg=2048)
    c = 10 * np.log10(p + 1e-16)
    return float(f[np.flatnonzero(c > c.max() - 60).max()])


def measure(x, n, ref, same_eq=None):
    """x against the original (its likeness: against the original with the preset's own EQ), over the sound itself (n samples; what follows is the room's tail)"""
    b, r = x[:n], ref[:n]
    d = np.abs(np.diff(b, axis=0)).max(1)
    m = min(n, 5 * SR)
    band = sg.butter(2, [60, 3000], "band", fs=SR, output="sos")
    lp = [sg.sosfilt(band, v[:m].mean(1)) for v in (b, r)]
    c = sg.correlate(lp[0], lp[1])
    if same_eq is not None:
        e = sg.sosfilt(band, same_eq[:m].mean(1))
        eq_like = float(sg.correlate(lp[0], e)[m - 1 - 96:m + 96].max() / np.sqrt((lp[0] ** 2).sum() * (e ** 2).sum() + 1e-12))
    mid = m - 1
    w = 480
    lag = int(np.argmax(c[mid - w:mid + w + 1]) - w) if m > w else 0
    both = np.sqrt((b[:, 0] ** 2).sum() * (b[:, 1] ** 2).sum()) + 1e-12
    return dict(samples=len(x), seconds=round(n / SR, 4), peak_db=round(float(rm.db(np.abs(x).max())), 2), true_peak_db=round(float(rm.db(rm.true_peak(x).max())), 2),
                rms_db=round(float(rm.db(np.sqrt((b ** 2).mean()))), 2), loudness=round(rm.loudness(x), 2), bandwidth_hz=round(bandwidth(b)),
                dc=round(float(b.mean()), 6), clipped=int((np.abs(x) >= .99997).sum()), stereo_corr=round(float((b[:, 0] * b[:, 1]).sum() / both), 3),
                loop_jump=round(float(np.abs(b[0] - b[-1]).max() / (np.percentile(d, 99) + 1e-9)), 2), shift_ms=round(lag / 48, 2),
                onset_ms=round(attack_shift(b[:5 * SR], r[:5 * SR]), 2),
                crest_db=round(float(rm.db(np.abs(b).max()) - rm.db(np.sqrt((b ** 2).mean()))), 2),
                likeness=round(float(c[mid + lag] / np.sqrt((lp[0] ** 2).sum() * (lp[1] ** 2).sum() + 1e-12)), 3),
                likeness_eq=round(eq_like, 3) if same_eq is not None else "")


def flags(m, o, loops, v):
    f = []
    if v == "original":
        return f
    if abs(m["shift_ms"]) > 1: f.append("moved in time")
    if abs(m["onset_ms"]) > 1: f.append("attack moved")
    if m["true_peak_db"] > 7: f.append("peaks need more than 8 dB of limiting")
    if abs(m["dc"]) > .002 + abs(o["dc"]): f.append("DC")
    if loops and m["loop_jump"] > max(2, 1.5 * o["loop_jump"]): f.append("loop jump")
    if (m["likeness_eq"] or m["likeness"]) < .85: f.append("unlike the original, 60 Hz to 3 kHz")
    if m["crest_db"] - o["crest_db"] > 6: f.append("much spikier")
    if o["stereo_corr"] < .999 and abs(m["stereo_corr"] - o["stereo_corr"]) > .15: f.append("stereo picture")
    return f


def scene(inv, eng):
    """Four heroes in one fight, 18 s. The same events for every version; levels = the bank's volume / 127 * 0.4 (the
    game's exact volume curve is not traced; the music's -6 dB per side is measured). The presets add what the game's mixer would do: buses, ducking, limiter."""
    rng = np.random.default_rng(3)
    ev = [(2.0, "war1", 0), (2.7, "ses000", 0), (9.0, "rune018", 0)]
    ev += [(5.2, "potion1", -.3), (11.6, "hammer", .4), (7.6, "suicide", .5), (13.2, "suicide", -.5), (3.8, "golmroar", -.4), (10.6, "golmroar", .3)]
    ev += [(t + float(rng.uniform(-.05, .05)), str(rng.choice(["axhit1", "axhit3", "genchit1", "genchit2", "genatk1", "plyrswd", "plyraxe", "suprshot"])),
            float(rng.uniform(-.8, .8))) for t in np.arange(.6, 15, .22)]
    ev += [(t, "firesml1", .6) for t in np.arange(0, 15, 2.8747)]
    total = 18 * SR
    music = cut(inv["batt1"], (20, 18))
    parts = {n: inv[n] for n in {e[1] for e in ev}}
    out = {}
    for v in ("original", "faithful", "remastered", "cinematic"):
        bus = {k: np.zeros((total, 2)) for k in ("voice", "fx", "music")}
        send = {k: np.zeros((total, 2)) for k in bus}

        def sound(it):
            if v == "original":
                n = int(round(it["samples"] * SR / it["rate"]))
                return np.stack([eng.play(d, it["rate"], n) for d in it["data"]], 1).astype(float), -99
            low, _ = rm.clean(dict(it, loops=False))
            return rm.master(low, rm.hf_dsp(low, it["rate"], it["category"]), it["category"], v)
        made = {n: sound(it) for n, it in parts.items()}
        m, _ = sound(music)
        bus["music"][:len(m)] += m[:total] * 0.5
        for t, n, pan in ev:
            x, s = made[n]
            a = int(t * SR)
            x = x[:total - a]
            vol = max([u["volume"] for u in parts[n]["uses"]], default=100) / 127 * .4
            y = np.repeat(x, 2, 1) * vol * np.array([min(1, 1 - pan), min(1, 1 + pan)])
            k = "voice" if parts[n]["category"] == "announcer" else "fx"
            bus[k][a:a + len(y)] += y
            if s > -60:
                send[k][a:a + len(y)] += y * rm.lin(s)
        if v != "original":
            h = rm.room(ROOM[v])
            for k in ("voice", "fx"):
                bus[k] += np.stack([sg.fftconvolve(send[k][:, c], h[:, c])[:total] for c in range(2)], 1)
            duck_m, duck_f = {"faithful": (0, 0), "remastered": (2, 1.5), "cinematic": (3, 2.5)}[v]
            if duck_m:
                k = 48
                e = np.sqrt((bus["voice"] ** 2).mean(1)[:total // k * k].reshape(-1, k).mean(1))
                on = np.convolve((e > .01).astype(float), np.ones(80), "full")[:len(e)] > 0      # 80 ms hold
                g = np.interp(np.arange(total), np.arange(len(e)) * k, rm.follow(on.astype(float), .012, .25, k / SR))[:, None]
                bus["music"] *= rm.lin(-duck_m * g)
                bus["fx"] *= rm.lin(-duck_f * g)
            y = sum(bus.values()) * rm.lin(-6)
            x = rm.limit(y)
            loud = np.abs(y).max(1) > .05
            r = rm.db(np.abs(x).max(1)[loud]) - rm.db(np.abs(y).max(1)[loud])
            print("battle scene, %-11s the limiter takes %.1f dB at most, %.1f%% of the time more than 1 dB" % (v, -r.min(), 100 * (r < -1).mean()))
        else:
            x = np.clip(sum(bus.values()), -1, 1)
        out[v] = x
    return out


def main():
    mode, game, out = sys.argv[1:4]
    work = os.path.join(out, "work")
    os.makedirs(work, exist_ok=True)
    inv = {}
    for it in gaudio.inventory(game):
        inv.setdefault(it["name"], it)
    eng = engine_ref.Engine(os.path.join(os.path.dirname(out), "work"))
    if mode == "prepare":
        for s in SAMPLES:
            it = inv[s[0]]
            if it["category"] not in rm.VOICE | {"music"} and it["rate"] <= 24000:
                sf.write(os.path.join(work, s[0] + "_in.wav"), rm.clean(it)[1], SR, "FLOAT")
        return
    net = rm.ApBwe(*sys.argv[4:6])
    net.net(8), net.net(16)

    def one(s):
        it = cut(inv[s[0]], s[2] if len(s) > 2 else None)
        p = os.path.join(work, s[0] + "_audiosr.wav")
        asr = sf.read(p)[0] if os.path.exists(p) else None
        v, n = versions(it, eng, net, asr)
        return s[0], s[1], it, v, n, "AudioSR" if asr is not None else "AP-BWE"
    with ThreadPoolExecutor(6) as ex:
        done = list(ex.map(one, SAMPLES))
    done.append(("scene", "Battle: four heroes", dict(category="scene", rate=0, loops=False), scene(inv, eng), 18 * SR, "-"))
    rows, idx = [], []
    for name, title, it, vs, n, ai in done:
        os.makedirs(os.path.join(out, name), exist_ok=True)
        total = max(map(len, vs.values()))
        base = measure(vs["original"], n, vs["original"])
        # one gain for all versions of a sound, so that none clips in the player, level-matched or not
        match = {v: base["loudness"] - rm.loudness(x) for v, x in vs.items()}
        room_ = rm.lin(-1) / max(rm.true_peak(x).max() * max(1, rm.lin(match[v])) for v, x in vs.items())
        for v in VERSIONS:
            if v not in vs:
                continue
            x = vs[v]
            pre = {"ai_master": "remastered"}.get(v, v)
            same = rm.eq(vs["original"], rm.PRESETS[pre][rm.GROUP[it["category"]]]["eq"]) if pre in rm.PRESETS and name != "scene" else None
            m = measure(x, n, vs["original"], same)
            fl = flags(m, base, bool(it.get("loops")), v)
            if name == "scene":
                fl = ["peak over -1 dBTP"] if v != "original" and m["true_peak_db"] > -.9 else []
            rows.append(dict(sound=name, category=it["category"], source_rate=it["rate"], version=v, **m, flags="; ".join(fl)))
            y = np.pad(x, ((0, total - len(x)), (0, 0))) * room_
            sf.write(os.path.join(out, name, v + ".wav"), y, SR, "PCM_16")
            idx.append([name, title, it["category"], str(it["rate"]), "1" if it.get("loops") else "0", v, "%.2f" % (base["loudness"] - m["loudness"]), ai, "; ".join(fl) or "-"])
    with open(os.path.join(out, "samples.tsv"), "w", encoding="utf-8", newline="\n") as f:
        f.writelines("\t".join(r) + "\n" for r in idx)
    with open(os.path.join(out, "quality.csv"), "w", newline="") as f:
        w = csv.DictWriter(f, rows[0]); w.writeheader(); w.writerows(rows)
    print("%d sounds, %d versions, flagged:" % (len(done), len(rows)))
    for r in rows:
        if r["flags"]:
            print("  %-10s %-11s %s" % (r["sound"], r["version"], r["flags"]), {k: r[k] for k in ("shift_ms", "onset_ms", "loop_jump", "likeness", "likeness_eq", "crest_db", "true_peak_db")})
    # what a preset does to the balance: level per band against the original, same loudness
    edges = [(40, 120), (120, 400), (400, 2000), (2000, 5000), (6000, 14000)]
    print("%-10s %-11s %s" % ("dB change", "", " ".join("%10s" % ("%g-%gk" % (a / 1000, b / 1000)) for a, b in edges)))
    for name, _, _, vs, n, _ in done:
        def bands(x):
            f, p = sg.welch(x[:n].mean(1), SR, nperseg=4096)
            return np.array([10 * np.log10(p[(f >= a) & (f < b)].sum() + 1e-14) for a, b in edges])
        o = bands(vs["original"]) - rm.loudness(vs["original"])
        for v in ("faithful", "remastered", "cinematic"):
            print("%-10s %-11s %s" % (name, v, " ".join("%+10.1f" % z for z in bands(vs[v]) - rm.loudness(vs[v]) - o)))
    for v in VERSIONS:
        q = [r for r in rows if r["version"] == v]
        print("%-11s loudness %+.1f against the original, bandwidth %5.0f Hz, likeness %.3f" % (
            v, np.mean([r["loudness"] for r in q]) - np.mean([r["loudness"] for r in rows if r["version"] == "original" and r["sound"] in {a["sound"] for a in q}]),
            np.mean([r["bandwidth_hz"] for r in q]), np.mean([r["likeness"] for r in q])))


if __name__ == "__main__":
    main()
