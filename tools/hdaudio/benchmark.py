#!/usr/bin/env python3
"""Which repair comes closest to the real sound? Clean 44.1 kHz pieces of the game's movies are damaged the way the
game's sounds are (12, 18 or 24 kHz, Xbox ADPCM), repaired by each method and compared with the clean piece.

  benchmark.py prepare <game> <work>                           cuts and damages the pieces
  benchmark.py score   <game> <work> <AP-BWE> <ap-bwe models>  repairs, scores, writes work/benchmark.csv
AudioSR runs in its own environment in between (audiosr_run.py writes work/*_audiosr.wav).

Scores (dB, lower is better): low = log-spectral distance under the crossover, high = the same from the crossover to
15 kHz, bias = level of that band against the truth (0 = right, + = too bright), env = how badly its level follows the
truth in time. They rank repairs of the same piece; they do not replace listening.
"""
import csv
import os
import subprocess
import sys

import numpy as np
import soundfile as sf
import soxr

import gaudio
import remaster as rm

PIECES = [  # movie or game sound (name with a '.'), start s, seconds, kind, rates. All reach 15 kHz or more.
    (".steve", 0, 5, "voice", (12000, 18000)), (".mike", 0, 1.7, "voice", (12000, 18000)),
    ("BELLOWS", 2, 8, "narrator+music", (12000, 24000)), ("GOODBOOK", 4, 8, "narrator+music", (12000, 24000)),
    ("TITLE2", 1, 8, "music", (24000,)), (".dream6c", 10, 8, "music", (24000,)), (".dream6c", 70, 8, "music", (24000,)),
    ("WAR_DWA", 1, 7, "effects", (12000, 18000)), ("movieJ3", 4, 8, "effects", (12000, 18000)), ("movieG4", 3, 8, "effects", (12000, 18000))]


def pieces(game):
    inv = {i["name"]: i for i in gaudio.inventory(game) if i["rate"] == 44100}
    for mv, t, sec, kind, rates in PIECES:
        if mv[0] == ".":
            x = gaudio.pcm(inv[mv[1:]])[int(t * 44100):int((t + sec) * 44100), 0] / 32768
            x = soxr.resample(x, 44100, 48000, quality="VHQ")
        else:
            f = os.path.join(game, "MOVIES", mv + ".wmv")
            raw = subprocess.run(["ffmpeg", "-v", "quiet", "-ss", str(t), "-t", str(sec), "-i", f, "-f", "f32le", "-ac", "1", "-ar", "48000", "-"],
                                 capture_output=True, check=True).stdout
            x = np.frombuffer(raw, np.float32).astype(float)
        for r in rates:
            yield "%s_%d_%dk" % (mv.strip("."), t, r // 1000), kind, r, x


def damage(x, rate):
    y = soxr.resample(x, 48000, rate, quality="VHQ")
    y = y[:len(y) // 64 * 64]
    d = gaudio.encode_blocks(np.clip(np.round(y * 32767), -32768, 32767))
    return dict(data=[d], rate=rate, samples=len(y), loops=False, channels=1)


def spec(x):
    import scipy.signal as sg
    f, _, X = sg.stft(x, 48000, nperseg=2048, noverlap=1536)
    return f, 20 * np.log10(np.abs(X) + 1e-6)


def score(ref, y, fc):
    n = min(len(ref), len(y))
    f, A = spec(ref[:n])
    _, B = spec(y[:n])
    live = A.max(0) > -70
    A, B = A[:, live], B[:, live]
    lo, hi = (f > 60) & (f < fc * .95), (f > fc) & (f < 15000)

    def lsd(b):
        return float(np.sqrt(((A[b] - B[b]) ** 2).mean(0)).mean())
    a, b = (10 * np.log10((10 ** (S[hi] / 10)).mean(0)) for S in (A, B))
    return lsd(lo), lsd(hi), float((b - a).mean()), float(np.std(b - a))


def main():
    mode, game, work = sys.argv[1:4]
    os.makedirs(work, exist_ok=True)
    net = rm.ApBwe(*sys.argv[4:6]) if mode == "score" else None
    import engine_ref
    eng = engine_ref.Engine(work)
    rows = []
    for name, kind, rate, x in pieces(game):
        it = damage(x, rate)
        low, plain = rm.clean(it)
        if mode == "prepare":
            f, A = spec(x)
            p = 10 * np.log10((10 ** (A / 10)).mean(1))
            print("%-16s %-12s" % (name, kind), " ".join("%dk:%.0f" % (b / 1000, p[(f > b) & (f < b + 1000)].mean()) for b in (1000, 4000, 6000, 8000, 10000, 12000, 14000, 16000)))
            sf.write(os.path.join(work, name + "_in.wav"), plain, 48000, "FLOAT")
            sf.write(os.path.join(work, name + "_ref.wav"), x, 48000, "FLOAT")
            continue
        fc = rm.crossover(rate)
        cat = {"effects": "weapon", "music": "music"}.get(kind, "announcer")
        cand = {"game today": eng.play(it["data"][0], rate, len(low))[:, None], "clean resample": plain, "denoised": low,
                "dsp": low + rm.hf_dsp(low, rate, cat), "ap-bwe": low + rm.hf_ai(low, rate, net)}
        p = os.path.join(work, name + "_audiosr.wav")
        if os.path.exists(p):
            y = sf.read(p, always_2d=True)[0]
            y = np.pad(y, ((0, max(0, len(low) - len(y))), (0, 0)))[:len(low)]
            lag = np.argmax(np.correlate(y[:48000, 0], low[2400:45600, 0], "valid")) - 2400
            y = np.roll(y, -lag, 0)
            y = y * np.sqrt((rm.lowpass(low, fc) ** 2).sum() / (rm.lowpass(y, fc) ** 2).sum())
            hi = y - rm.lowpass(y, fc)
            cand["audiosr"] = low + hi
            cand["audiosr limited"] = low + rm.limit_hf(hi, low, rate)
        for m, y in cand.items():
            rows.append(dict(piece=name, kind=kind, rate=rate, method=m, **dict(zip(("low", "high", "bias", "env"), score(x, y[:, 0], fc)))))
            if m in ("dsp", "ap-bwe", "audiosr"):
                sf.write(os.path.join(work, "%s_%s_out.wav" % (name, m)), y, 48000, "PCM_16")
    if rows:
        with open(os.path.join(work, "benchmark.csv"), "w", newline="") as f:
            w = csv.DictWriter(f, rows[0]); w.writeheader(); w.writerows(rows)
        import collections
        g = collections.defaultdict(list)
        for r in rows:
            g[(r["kind"], r["rate"], r["method"])].append([r[k] for k in ("low", "high", "bias", "env")])
        print("%-12s %6s %-16s %6s %6s %6s %6s" % ("kind", "rate", "method", "low", "high", "bias", "env"))
        for k, v in g.items():
            print("%-12s %6d %-16s" % k, " ".join("%6.2f" % a for a in np.mean(v, 0)))


if __name__ == "__main__":
    main()
