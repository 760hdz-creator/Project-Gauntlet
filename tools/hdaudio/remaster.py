"""Restoration and mastering of one sound. Everything is float, 48 kHz, shape (samples, channels); no step moves the sound
in time, and looped sounds are processed as a circle so the loop point stays clean.

  clean()     codec noise down (the ADPCM step sizes say how loud it is), then a windowed-sinc resampler to 48 kHz
  hf_dsp()    the missing band above the source's limit, by rule: the top of the known band copied up (tonal sounds) or
              noise (hits, explosions), following the sound's own level, moment by moment
  hf_ai()     the same band from AP-BWE (MIT licence); only the band above the crossover is used
  master()    EQ, weight, attack, compressor and limiter of a preset, per kind of sound
"""
import functools
import json
import os
import sys

import numpy as np
import scipy.ndimage as ndi
import scipy.signal as sg
import soxr

import gaudio

SR = 48000
NOISY = {"weapon", "explosion", "footstep", "boss_attack", "ambience", "pickup"}        # hits and textures
VOICE = {"announcer", "character_voice", "boss_voice", "enemy_voice"}


def db(x):
    return 20 * np.log10(np.maximum(x, 1e-9))


def lin(d):
    return 10 ** (np.asarray(d, float) / 20)


# ------------------------------------------------------------------ restoration

def denoise(x, steps, strength=1.0, floor_db=-9.0):
    """Wiener gain against the codec's own rounding noise. x and steps: one channel at the source rate."""
    n, h = 256, 64
    var = (steps / 32768.0 / 4) ** 2 / 12
    w = sg.get_window("hann", n)
    f, t, X = sg.stft(x, window=w, nperseg=n, noverlap=n - h, boundary="even")
    p = np.abs(X) ** 2
    v = np.pad(var, n, mode="edge")
    v = ndi.uniform_filter1d(v, n)[n:-n][np.minimum((np.arange(X.shape[1]) * h), len(var) - 1)]
    noise = v * np.sum(w ** 2) / np.sum(w) ** 2 * strength
    ps = ndi.uniform_filter(p, (3, 3))
    g = np.maximum(1 - noise[None] / np.maximum(ps, 1e-20), lin(floor_db))
    g = ndi.uniform_filter(g, (3, 2))
    _, y = sg.istft(X * g, window=w, nperseg=n, noverlap=n - h, boundary=True)
    y = y[:len(x)]
    return np.pad(y, (0, len(x) - len(y)))


def clean(item, dn=1.0):
    """(restored at 48 kHz, plain resample at 48 kHz). The length is exactly samples * 48000 / rate, rounded."""
    n, rate = item["samples"], item["rate"]
    m = int(round(n * SR / rate))
    out, plain = [], []
    for d in item["data"]:
        x, st = gaudio.decode_blocks(d, steps=True)
        x = x / 32768.0
        y = denoise(x, st, dn) if dn > 0 else x
        for src, dst in ((y, out), (x, plain)):
            pad = min(4096, n)
            s = np.concatenate([src[-pad:], src, src[:pad]]) if item.get("loops") else np.pad(src, pad)
            r = soxr.resample(s, rate, SR, quality="VHQ")
            a = int(round(pad * SR / rate))
            dst.append(r[a:a + m])
    return np.stack(out, 1), np.stack(plain, 1)


@functools.lru_cache(None)
def _split(fc):
    """Linear-phase low pass; the high pass is 'input minus low', so the two always sum to the input."""
    taps = 511
    return sg.firwin(taps, fc, window=("kaiser", 8.0), fs=SR)


def lowpass(x, fc):
    h = _split(float(fc))
    return np.stack([sg.fftconvolve(np.pad(c, 255), h, mode="valid") for c in x.T], 1)


def crossover(rate):
    """Where the real sound ends and the made-up band begins."""
    return min(0.45 * rate, 18000.0)


def tonal(x, rate):
    """0 = noise, 1 = clear tones, from the spectral flatness of the upper part of the known band"""
    f, _, p = sg.spectrogram(x.mean(1), SR, nperseg=2048, noverlap=1024)
    b = p[(f > 0.2 * rate) & (f < 0.43 * rate)] + 1e-14
    e = b.sum(0)
    flat = np.exp(np.log(b).mean(0)) / b.mean(0)
    return float(np.clip(1 - (np.average(flat, weights=e) - 0.25) / 0.35, 0, 1))


def hf_target(x, rate, n=512, h=128):
    """Level of the missing band, per STFT frame: the known band's top, carried on with its own slope (9 to 20 dB/octave)"""
    fc = crossover(rate)
    f = np.fft.rfftfreq(n, 1 / SR)
    X = sg.stft(x.mean(1), SR, nperseg=n, noverlap=n - h, boundary="even")[2]
    a = np.abs(X)
    lo, hi = (f >= fc * 0.40) & (f < fc * 0.62), (f >= fc * 0.72) & (f < fc * 0.97)
    ref = np.sqrt((a[hi] ** 2).mean(0))
    w = ref ** 2 + 1e-12
    slope = np.average(db(np.sqrt((a[lo] ** 2).mean(0))) - db(ref), weights=w) / np.log2(0.845 / 0.51)
    slope = float(np.clip(slope, 9, 20))
    g = np.where(f > 0, (np.maximum(f, 1) / (0.845 * fc)) ** (-slope / 6.02), 0)
    g = g * np.where(f > 15000, np.maximum(f, 1) / 15000, 1) ** -4.0      # soft end above 15 kHz
    return f, ref, g, slope


def hf_dsp(x, rate, category, seed=1, level_db=-1.0):
    if rate > 30000:
        return np.zeros_like(x)
    n, h = 512, 128
    fc = crossover(rate)
    f, ref, g, _ = hf_target(x, rate)
    band = np.flatnonzero((f >= fc * 0.55) & (f < fc * 0.97))
    above = np.flatnonzero(f >= fc * 0.9)
    ton = 0.0 if category in ("explosion", "footstep") else tonal(x, rate)
    if category in NOISY:
        ton *= 0.5
    rng = np.random.default_rng(seed)
    noise = rng.standard_normal(len(x) + n)         # one noise for both channels: the stereo picture stays as it is
    N = sg.stft(noise[:len(x)], SR, nperseg=n, noverlap=n - h, boundary="even")[2]
    N = N / np.sqrt((np.abs(N[above]) ** 2).mean())
    out = []
    for c in x.T:
        X = sg.stft(c, SR, nperseg=n, noverlap=n - h, boundary="even")[2]
        level = np.sqrt((np.abs(X[(f >= fc * 0.72) & (f < fc * 0.97)]) ** 2).mean(0))
        env = np.sqrt(np.maximum(ndi.uniform_filter(np.abs(X) ** 2, (9, 1)), 0)) + 1e-9
        flat = X / env                              # the known band with its level taken out
        src = band[(np.arange(len(above)) % len(band))]
        hop = np.exp(2j * np.pi * np.outer((above - src) * h / n, np.arange(X.shape[1])))   # keeps copied partials in phase
        C = flat[src] * hop
        Y = np.zeros_like(X)
        mix = np.sqrt(ton) * C + np.sqrt(1 - ton) * N[above][:, :X.shape[1]]
        Y[above] = mix * g[above, None] * level[None]
        y = sg.istft(Y, SR, nperseg=n, noverlap=n - h, boundary=True)[1][:len(c)]
        out.append(np.pad(y, (0, len(c) - len(y))))
    y = np.stack(out, 1) * lin(level_db)
    return y - lowpass(y, fc)


class ApBwe:
    """AP-BWE (Lu et al., MIT licence for code and weights). root: the cloned repository, models: <12k|16k|24k|8k>/g.safetensors"""
    def __init__(self, root, models):
        sys.path.insert(0, root)
        import torch
        self.torch, self.models, self.nets = torch, models, {}
        self.dev = "cuda" if torch.cuda.is_available() else "cpu"

    def net(self, k):
        if k not in self.nets:
            from env import AttrDict
            from models.model import APNet_BWE_Model
            from safetensors.torch import load_file
            h = AttrDict(json.load(open(os.path.join(self.models, "%dk" % k, "config.json"))))
            m = APNet_BWE_Model(h).to(self.dev).eval()
            sd = load_file(os.path.join(self.models, "%dk" % k, "g.safetensors"))
            m.load_state_dict({a.replace("generator.", "", 1): b for a, b in sd.items()})
            self.nets[k] = (m, h)
        return self.nets[k]

    # source rate -> model. The models were trained on input that still had a little real sound at their cutoff; a 12 kHz
    # sound has none there, but plenty at 4 kHz. So each rate uses the next lower model (scores in benchmark.py).
    USE = {8000: 8, 12000: 8, 18000: 16, 24000: 16}

    def __call__(self, x, rate):
        """x: 48 kHz (samples, channels), empty above rate / 2 -> full band, same length"""
        torch = self.torch
        import torchaudio.functional as aF
        k = self.USE[rate]
        m, h = self.net(k)
        outs = []
        win = torch.hann_window(h.win_size, device=self.dev)
        for c in x.T:
            peak = max(float(np.abs(c).max()), 1e-6)
            c = c / peak * 0.7                                     # the model was trained at speech level
            # The model only works with the gentle filter it was trained with (torchaudio's default resampler, down and
            # up again): a sharp cut at the limit makes its band 15 dB worse (benchmark.py).
            t = torch.tensor(c[None], dtype=torch.float32, device=self.dev)
            t = aF.resample(aF.resample(t, SR, k * 1000), k * 1000, SR)[0, :len(c)]
            c = np.pad(t.cpu().numpy(), (0, len(c) - len(t)))
            pad = 4800
            s = torch.tensor(np.pad(c, pad, mode="reflect") if len(c) > pad else np.pad(c, pad), dtype=torch.float32, device=self.dev)
            res = []
            size, over = SR * 10, 4800
            with torch.no_grad():
                for a in range(0, len(s), size):                   # 10 s pieces with 0.1 s of context
                    lo, hi = max(0, a - over), min(len(s), a + size + over)
                    q = s[lo:hi]
                    X = torch.stft(q[None], h.n_fft, h.hop_size, h.win_size, win, center=True, pad_mode="reflect", return_complex=True)
                    amp, pha = torch.log(X.abs() + 1e-4), torch.angle(X)
                    a2, p2, _ = m(amp, pha)
                    y = torch.istft(torch.polar(torch.exp(a2), p2), h.n_fft, h.hop_size, h.win_size, win, center=True, length=len(q))
                    res.append(y[0, a - lo:a - lo + min(size, len(s) - a)].cpu().numpy())
            outs.append(np.concatenate(res)[pad:pad + len(c)] / 0.7 * peak)
        return np.stack(outs, 1)


def limit_hf(hf, x, rate, over_db=6.0):
    """A made-up band may not be more than over_db louder than the sound's own slope says, at any moment."""
    f, ref, g, _ = hf_target(x, rate)
    n, h = 512, 128
    top = f >= crossover(rate)
    want = np.sqrt(((g[top, None] * ref[None]) ** 2).mean(0)) * lin(over_db)
    Y = sg.stft(hf.mean(1), SR, nperseg=n, noverlap=n - h, boundary="even")[2]
    have = np.sqrt((np.abs(Y[top]) ** 2).mean(0)) + 1e-12
    gain = ndi.uniform_filter1d(np.minimum(1, want / have), 3)
    t = np.arange(len(hf)) / h
    return hf * np.interp(t, np.arange(len(gain)), gain)[:, None]


def hf_ai(x, rate, net, crossover_hz=None):
    if rate not in (8000, 12000, 18000, 24000):
        return np.zeros_like(x)
    fc = crossover_hz or (7600.0 if rate == 18000 else crossover(rate))
    y = net(x, rate)
    hi = y - lowpass(y, fc)
    if rate == 18000:                    # 7.6 to 8.1 kHz exists in the source: take the made-up band only above that
        hi = hi - lowpass(hi, crossover(rate))
    return limit_hf(hi, x, rate)


# ------------------------------------------------------------------ mastering

def shelf(f0, gain, high=False, q=0.707):
    a = 10 ** (gain / 40); w = 2 * np.pi * f0 / SR; c, al = np.cos(w), np.sin(w) / (2 * q); r = 2 * np.sqrt(a) * al
    s = -1 if high else 1
    b = [a * ((a + 1) - s * (a - 1) * c + r), s * 2 * a * ((a - 1) - s * (a + 1) * c), a * ((a + 1) - s * (a - 1) * c - r)]
    d = [(a + 1) + s * (a - 1) * c + r, -s * 2 * ((a - 1) + s * (a + 1) * c), (a + 1) + s * (a - 1) * c - r]
    return np.array(b + d) / d[0]


def peak(f0, gain, q=0.9):
    a = 10 ** (gain / 40); w = 2 * np.pi * f0 / SR; c, al = np.cos(w), np.sin(w) / (2 * q)
    b = [1 + al * a, -2 * c, 1 - al * a]; d = [1 + al / a, -2 * c, 1 - al / a]
    return np.array(b + d) / d[0]


def eq(x, bands):
    sos = [shelf(f, g, k == "hs") if k in ("ls", "hs") else peak(f, g) for k, f, g in bands if g]
    return sg.sosfilt(np.array(sos), x, axis=0) if sos else x


def follow(level, attack, release, step):
    """Attack / release follower on a control signal sampled every `step` seconds"""
    a, r = np.exp(-step / attack), np.exp(-step / release)
    out = np.empty_like(level)
    s = level[0]
    for i, v in enumerate(level):
        s = v + (a if v > s else r) * (s - v)
        out[i] = s
    return out


def compress(x, ratio, attack, release, target_gr):
    """Feed-forward compressor; the threshold is set so the loud parts come down by about target_gr dB"""
    if target_gr <= 0 or ratio <= 1:
        return x
    k = 24
    p = np.max(np.abs(x), axis=1)
    p = np.pad(p, (0, -len(p) % k)).reshape(-1, k)
    lv = db(np.sqrt((p ** 2).mean(1)))
    act = lv[lv > lv.max() - 30]
    th = np.percentile(act, 95) - target_gr / (1 - 1 / ratio)
    over = np.maximum(lv - th, 0) * (1 - 1 / ratio)
    gr = follow(over, attack, release, k / SR)
    g = lin(-np.interp(np.arange(len(x)), np.arange(len(gr)) * k + k / 2, gr))
    return x * g[:, None]


def punch(x, amount):
    """More attack: the part of the level that rises faster than a slow follower gets up to `amount` dB"""
    if not amount:
        return x
    k = 24
    p = np.max(np.abs(x), axis=1)
    p = np.pad(p, (0, -len(p) % k)).reshape(-1, k).max(1) + 1e-5
    fast, slow = follow(p, 0.001, 0.030, k / SR), follow(p, 0.020, 0.030, k / SR)
    g = np.clip(db(fast) - db(slow), 0, 12) / 12 * amount
    g = np.minimum(ndi.uniform_filter1d(g, 5), amount)
    return x * lin(np.interp(np.arange(len(x)), np.arange(len(g)) * k + k / 2, g))[:, None]


def weight(x, amount_db, lo=38, hi=85):
    """Adds an octave below the 76 to 170 Hz band (hits, spells): the band is halved in frequency, follows its level"""
    if amount_db <= -60:
        return x
    m = x.mean(1)
    b = sg.sosfiltfilt(sg.butter(3, [2 * lo, 2 * hi], "band", fs=SR, output="sos"), np.pad(m, 4800))
    z = sg.hilbert(b)
    sub = np.abs(z) * np.cos(np.unwrap(np.angle(z)) / 2)
    sub = sg.sosfiltfilt(sg.butter(3, [lo * 0.8, hi], "band", fs=SR, output="sos"), sub)[4800:-4800]
    return x + lin(amount_db) * sub[:, None]


def true_peak(x):
    return np.max(np.abs(sg.resample_poly(x, 4, 1, axis=0)).reshape(len(x), 4, -1), axis=(1, 2)) if len(x) else np.zeros(0)


def limit(x, ceiling_db=-1.0, look=96, release=0.1):
    """Look-ahead limiter on the 4x oversampled peak; no change when nothing is too loud"""
    c = lin(ceiling_db)
    p = np.maximum(true_peak(x), np.abs(x).max(1))
    need = np.minimum(1, c / np.maximum(p, 1e-9))
    if need.min() >= 1:
        return x
    g = ndi.minimum_filter1d(need, 2 * look + 1)
    k = 24
    gd = g[: len(g) // k * k].reshape(-1, k).min(1) if len(g) >= k else g[:1]
    rel = 1 - follow(1 - gd, 1e-6, release, k / SR)
    g = np.minimum(g, np.interp(np.arange(len(g)), np.arange(len(rel)) * k + k / 2, rel))
    g = ndi.uniform_filter1d(g, look)
    y = x * g[:, None]
    over = np.maximum(true_peak(y), np.abs(y).max(1)).max()
    return y * min(1, c / over)


# preset -> kind of sound -> settings. eq: (type, Hz, dB); comp: ratio, attack s, release s, dB taken off loud parts;
# punch: dB on attacks; sub: level of the octave below (dB, -99 = off); hf: dB on the made-up band; room: reverb send dB
GROUP = dict(announcer="announcer", character_voice="voice", boss_voice="boss", enemy_voice="enemy", music="music", weapon="weapon",
             footstep="weapon", explosion="explosion", boss_attack="magic", magic="magic", ambience="ambience", ui="ui", pickup="ui")


def P(eq=(), comp=(1, .02, .1, 0), punch=0, sub=-99, hf=0.0, room=-99):
    return dict(eq=list(eq), comp=comp, punch=punch, sub=sub, hf=hf, room=room)


PRESETS = {
    "faithful": dict(
        announcer=P([("pk", 150, .5), ("pk", 3000, 1)], (2.5, .015, .11, 1.5), hf=-2),
        voice=P([("pk", 3000, 1)], (2, .015, .11, 1), hf=-2),
        boss=P([("pk", 120, .5), ("pk", 2500, .5)], (2, .015, .11, 1), hf=-3),
        enemy=P([("pk", 2500, .5)], hf=-3),
        music=P([("hs", 8000, .5)], (1.3, .04, .25, .7), hf=-3),
        weapon=P([("ls", 120, .5)], (2, .025, .09, 1.2), punch=1, hf=-2),
        explosion=P([("ls", 100, 1)], (2, .025, .12, 1), punch=1, hf=-3),
        magic=P([("pk", 4000, .5)], (1.8, .02, .14, 1), hf=-2),
        ambience=P([], hf=-3),
        ui=P([("pk", 4000, .5)], hf=-3)),
    "remastered": dict(
        announcer=P([("ls", 120, 1.8), ("pk", 155, 2.6), ("pk", 3000, 1.9), ("hs", 9000, 1)], (2, .02, .12, 3), punch=1, room=-24),
        voice=P([("ls", 160, 1), ("pk", 400, -1), ("pk", 3000, 1.5)], (2.2, .015, .11, 2.5), punch=1, room=-24),
        boss=P([("ls", 120, 2.5), ("pk", 350, -1), ("pk", 2500, 1.5)], (2.5, .015, .12, 3), sub=-14, room=-20),
        enemy=P([("ls", 150, 1), ("pk", 2500, 1)], (2, .02, .09, 2), punch=1, hf=-1, room=-24),
        music=P([("ls", 90, 1.2), ("pk", 300, -1), ("hs", 8000, 1.5)], (1.3, .04, .25, 1.5), hf=0),
        weapon=P([("ls", 110, 2), ("pk", 400, -1), ("pk", 3500, 1.5)], (2, .025, .09, 2.5), punch=2, sub=-12, hf=-2.5, room=-22),
        explosion=P([("ls", 90, 2.5), ("pk", 350, -1)], (2, .025, .14, 3), punch=2, sub=-8, hf=-1, room=-20),
        magic=P([("ls", 160, 1.5), ("pk", 350, -1), ("pk", 5000, 1.5)], (1.8, .02, .14, 2), punch=1.5, sub=-12, room=-18),
        ambience=P([("pk", 300, -1), ("hs", 6000, 1)], (1.2, .06, .35, .7), hf=-1, room=-20),
        ui=P([("ls", 150, .8), ("pk", 4500, 1)], (1.5, .015, .1, 1), hf=-1)),
    "cinematic": dict(
        announcer=P([("ls", 120, 3.5), ("pk", 155, 3.8), ("pk", 3000, 3), ("hs", 9000, 1.5)], (2.3, .02, .12, 4), room=-17),
        voice=P([("ls", 150, 1.8), ("pk", 400, -1.5), ("pk", 3000, 2)], (2.5, .015, .12, 3.5), punch=1.5, room=-18),
        boss=P([("ls", 110, 4), ("pk", 350, -1.5), ("pk", 2500, 2)], (3, .015, .14, 4), sub=-8, room=-14),
        enemy=P([("ls", 140, 2), ("pk", 2500, 1.5)], (2.2, .02, .1, 3), punch=1.5, sub=-14, room=-18),
        music=P([("ls", 80, 2.2), ("pk", 300, -1.5), ("hs", 9000, 2)], (1.4, .04, .25, 2.5), hf=1, room=-24),
        weapon=P([("ls", 90, 3.5), ("pk", 400, -1.5), ("pk", 3500, 2)], (2.2, .025, .1, 3.5), punch=3, sub=-6, hf=-2, room=-16),
        explosion=P([("ls", 80, 4), ("pk", 350, -1.5)], (2.2, .025, .18, 4), punch=2, sub=-6, room=-14),
        magic=P([("ls", 120, 2.5), ("pk", 350, -1.5), ("pk", 5000, 2)], (2, .02, .16, 3), punch=2, sub=-7, hf=1, room=-13),
        ambience=P([("ls", 100, 1), ("pk", 300, -1.5), ("hs", 6000, 1.5)], (1.2, .06, .35, 1), room=-14),
        ui=P([("ls", 140, 1.5), ("pk", 4500, 1.5)], (1.6, .015, .1, 2), room=-22)),
}


# The first values (from the review with a second AI model) changed the sound by only 1 to 2 dB, hard to hear: the two
# bigger presets use them stronger, with the low shelves reaching a bit higher. Not the announcer: its values are set by
# the result (body at 155 Hz, little more than +2 dB at 2 to 5 kHz, where a 12 kHz source turns harsh).
for _name, _k, _f in (("remastered", 1.7, 1.25), ("cinematic", 1.9, 1.35)):
    for _g, _s in PRESETS[_name].items():
        if _g == "announcer":
            continue
        _s["eq"] = [(t, f * _f if t == "ls" else f, round(g * (_k if g > 0 else 1.2), 2)) for t, f, g in _s["eq"]]


@functools.lru_cache(None)
def room(seconds):
    """A dungeon-like room made by rule: decaying noise, darker with time, 18 ms before the first reflections"""
    rng = np.random.default_rng(7)
    n = int(SR * seconds)
    t = np.arange(n) / SR
    out = []
    for _ in range(2):
        x = rng.standard_normal(n)
        lo = sg.sosfilt(sg.butter(2, 1800, fs=SR, output="sos"), x)
        hi = sg.sosfilt(sg.butter(2, [1800, 6500], "band", fs=SR, output="sos"), x)
        out.append(lo * 10 ** (-3 * t / seconds) * 1.6 + hi * 10 ** (-3 * t / (seconds * .55)))
    h = sg.sosfilt(sg.butter(2, 180, "high", fs=SR, output="sos"), np.stack(out, 1), axis=0)
    h *= np.minimum(1, t / .012)[:, None]
    return np.pad(h / np.sqrt((h ** 2).sum(0)).mean(), ((int(.018 * SR), 0), (0, 0)))


def add_room(x, send_db, seconds):
    """Returns stereo; the tail rings on past the end of x (cut by the caller when the length must stay)"""
    st = np.repeat(x, 2, 1) if x.shape[1] == 1 else x
    if send_db <= -60:
        return st
    h = room(seconds)
    wet = np.stack([sg.fftconvolve(st[:, c], h[:, c]) for c in range(2)], 1)
    out = np.zeros_like(wet)
    out[:len(st)] = st
    return out + wet * lin(send_db)


@functools.lru_cache(None)
def _kweight():
    import pyloudnorm
    return [(f.b, f.a) for f in pyloudnorm.Meter(SR)._filters.values()]


def loudness(x):
    """Loudest 400 ms, K-weighted (LUFS scale): works for sounds far shorter than a programme"""
    y = x
    for b, a in _kweight():
        y = sg.lfilter(b, a, y, axis=0)
    n = int(.4 * SR)
    c = np.cumsum(np.pad((y ** 2).sum(1), (n, n)))
    return float(-0.691 + 10 * np.log10((c[n:] - c[:-n]).max() / n + 1e-12))


def master(low, hf, category, preset, loops=False):
    """low: restored sound at 48 kHz, hf: made-up band -> finished sound (dry, same length and channels) and its room send"""
    s = PRESETS[preset][GROUP[category]]
    x = low + hf * lin(s["hf"])
    n = len(x)
    if loops:                                           # a circle: run in and out over the neighbours
        k = int(np.ceil(0.5 * SR / n))
        x = np.tile(x, (2 * k + 1, 1))
    if n > 64:                                          # some sources carry a DC offset; zero phase, so the lows stay put
        x = sg.sosfiltfilt(sg.butter(1, 15, "high", fs=SR, output="sos"), x, axis=0, padlen=min(n - 1, 4800))
    x = weight(x, s["sub"])
    x = eq(x, s["eq"])
    x = punch(x, s["punch"])
    x = compress(x, *s["comp"])
    if loops:
        x = x[k * n:(k + 1) * n]
    # As loud as before: the game's own balance between sounds stays. Peaks may pass 0 dB here; the last limiter of the
    # mix (or the player of the listening test) deals with them.
    return x * lin(np.clip(loudness(low) - loudness(x), -9, 9)), s["room"]
