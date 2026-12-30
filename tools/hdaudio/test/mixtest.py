#!/usr/bin/env python3
"""mixtest.py <game> <lib folder> <pack> <clang> <work>: checks the HD mixer without the game (see mixtest.c). No sound is played."""
import ctypes
import os
import subprocess
import sys
import time

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
import gaudio  # noqa: E402
import pack  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
REF = "95d8a0b"                                        # the last commit before HD audio
game, lib, pak, clang, work = sys.argv[1:6]
os.makedirs(work, exist_ok=True)
SRC = os.path.join(ROOT, "runtime", "src")
bad = 0


def ok(name, good, note=""):
    global bad
    bad += not good
    print("%-52s %s %s" % (name, "ok" if good else "FAILED", note), flush=True)


def build(name, dsound, extra):
    dll = os.path.join(work, "%s_%d.dll" % (name, os.getpid()))
    subprocess.check_call([clang, "-O2", "-shared", "-static", "-w", "-ffp-contract=off", "-I" + SRC, "-I" + os.path.join(ROOT, "recomp", "include"),
                           '-DDSOUND="%s"' % dsound.replace("\\", "/"), "-o", dll, os.path.join(HERE, "mixtest.c")] + extra + ["-lwinmm"])
    d = ctypes.CDLL(dll)
    d.t_pos.restype = ctypes.c_double
    d.t_init()
    return d


old_src = os.path.join(work, "dsound_old.c")
open(old_src, "wb").write(subprocess.check_output(["git", "-C", ROOT, "show", REF + ":runtime/src/dsound.c"]))
os.environ["GT_HDAUDIO"] = "0"
os.environ["GT_HDAPAK"] = pak
old = build("old", old_src, ["-DOLD"])
new = build("new", os.path.join(SRC, "dsound.c"), [os.path.join(SRC, "hdaudio.c"), os.path.join(SRC, "hdstatus.c"), os.path.join(SRC, "uilang.c")])
items = gaudio.inventory(game)
by = {}
for it in items:
    by.setdefault(it["name"], it)


made = {it["hash"] for it in items if os.path.exists(os.path.join(lib, "hd", pack.ident(it) + ".s16"))}
if len(made) < len(items): print("%d of %d sounds are in the library" % (len(made), len(items)))


class Run:
    """The same calls to one or both mixers"""
    def __init__(self, ds):
        self.ds, self.at, self.rings = ds, 0x2000000, []

    def put(self, data):
        a, self.at = self.at, self.at + (len(data) + 4095) // 4096 * 4096
        for d in self.ds: d.t_write(a, data, len(data))
        return a

    def voice(self, data, rate):
        a = self.put(data)
        return [d.t_voice(a, len(data), rate) for d in self.ds][0]

    def all(self, f, *a):
        for d in self.ds: getattr(d, f)(*a)

    def tune(self, it, start=0, vol=0):
        """two rings of 224 blocks, filled in pieces of 56 blocks as they play, as the game does"""
        v = []
        for c in range(2):
            i = self.voice(bytes(224 * 36), it["rate"])
            self.all("t_volume", i, vol, *((0, -10000) if c == 0 else (-10000, 0)))
            v.append(dict(voice=i, at=self.at - 8192, data=it["data"][c % len(it["data"])], src=start, written=0, played=0, last=0))
        self.rings += v
        self.fill()
        for r in v: self.all("t_play", r["voice"], 1)
        return [r["voice"] for r in v]

    def fill(self):
        for r in self.rings:
            p = max(0, int(self.ds[0].t_pos(r["voice"]) // 64))
            r["played"] += (p - r["last"]) % 224
            r["last"] = p
            while r["written"] + 56 <= r["played"] + 224:
                d = r["data"]
                part = d[r["src"] * 36:(r["src"] + 56) * 36]
                r["src"] += 56
                if len(part) < 56 * 36:                 # the tune starts again
                    r["src"] = 56 - len(part) // 36
                    part += d[:r["src"] * 36]
                self.all("t_write", r["at"] + r["written"] % 224 * 36, part, len(part))
                r["written"] += 56

    def mix(self, n):
        self.fill()
        out = []
        for d in self.ds:
            b = np.zeros((n, 2), np.int16)
            d.t_mix(b.ctypes.data_as(ctypes.c_void_p), n)
            out.append(b)
        return out


def scene(run, seconds, seed=1):
    rng = np.random.default_rng(seed)
    names = ["ses000", "war1", "potion1", "hammer", "axhit1", "axhit3", "suicide", "genchit1", "suprshot", "golmroar", "gold", "selsel"]
    v = [run.voice(by[n]["data"][0], by[n]["rate"]) for n in names]
    f = run.voice(by["firesml1"]["data"][0], by["firesml1"]["rate"])
    run.tune(by["batt1"])
    run.all("t_volume", f, -1200, 0, -600); run.all("t_play", f, 1)
    outs, pos = [[] for _ in run.ds], []
    for k in range(int(seconds * 50)):
        if rng.random() < .25:
            i = int(rng.integers(len(v)))
            run.all("t_volume", v[i], -int(rng.integers(0, 1500)), -int(rng.integers(0, 1500)), -int(rng.integers(0, 1500)))
            run.all("t_freq", v[i], 0 if rng.random() < .7 else int(by[names[i]]["rate"] * rng.uniform(.8, 1.2)))
            run.all("t_play", v[i], 0)
        for o, b in zip(outs, run.mix(960)): o.append(b)
        pos.append([[d.t_pos(i) for i in range(len(v) + 3)] for d in run.ds])
    return [np.concatenate(o) for o in outs], np.array(pos)


# 1. off = the old mixer, to the sample
outs, pos = scene(Run([old, new]), 20)
ok("HD off: output identical to the old mixer", np.array_equal(outs[0], outs[1]), "%d samples, peak %d" % (outs[0].size, np.abs(outs[0].astype(int)).max()))
ok("HD off: positions identical", np.array_equal(pos[:, 0], pos[:, 1]))

# 2. on: the pack opens, positions stay
new.t_settings(b"GT_HDAUDIO=all")
ok("pack opens", bool(new.t_on()))
for _ in range(100):                                    # wait for the bank sounds
    time.sleep(.1)
    r = Run([new]); r.at = 0x8000000
    i = r.voice(by["axhit1"]["data"][0], by["axhit1"]["rate"]); new.t_play(i, 0)
    if new.t_snd(i) >= 0: break
ok("bank sounds load", new.t_snd(i) >= 0)
new.t_settings(b"GT_HDAROOM=0"); new.t_settings(b"GT_HDADUCK=0")
r = Run([new])
for _ in range(150): r.mix(960)


def hd(it):
    import json
    j = json.load(open(os.path.join(lib, "hd", pack.ident(it) + ".json")))
    return np.fromfile(os.path.join(lib, "hd", pack.ident(it) + ".s16"), "<i2").reshape(-1, j["channels"]) / 32768.0


def delay_and_error(y, x, d):
    y = y[d:d + len(x)]; x = x[:len(y)]
    g = (x * y).sum() / (x * x).sum()
    return g, 10 * np.log10(((y - g * x) ** 2).sum() / (y ** 2).sum() + 1e-20)


new.t_silence()
for _ in range(60): r.mix(960)

# 3. single sounds come out as the files in the library, 96 samples late (the limiter)
r = Run([new]); r.at = 0x9000000
worst, lost = -200, []
for n in ["ses000", "potion1", "axhit3", "gold", "valvict", "sk1taun2", "barelgs", "wfall_lp"]:
    it = by[n]
    if it["hash"] not in made: continue
    x = hd(it)[:, 0]
    i = r.voice(it["data"][0], it["rate"]); new.t_volume(i, -900, 0, 0); new.t_play(i, 0)
    if new.t_snd(i) < 0: lost.append(n); continue
    y = np.concatenate([r.mix(960)[0] for _ in range(len(x) // 960 + 3)])[:, 0] / 32768.0
    e = delay_and_error(y, x, 96)[1]; worst = max(worst, e)
    if e > -45: print('  ', n, '%.1f dB' % e, 'peak %.2f' % np.abs(x).max(), 'rate', it['rate'], 'loops', it.get('loops'), 'level %.3f' % y.std())
ok("single sounds: found", not lost, " ".join(lost))
ok("single sounds: same as the library", worst < -45, "difference %.1f dB" % worst)

# every sound of every bank is found by its data
miss = []
one = r.voice(bytes(64), 12000); a = 0xC000000
for it in items:
    if pack.stream(it) or it["hash"] not in made: continue
    d = it["data"][0]; new.t_write(a, d, len(d)); new.t_data(one, a, len(d)); new.t_play(one, 0)
    if new.t_snd(one) < 0: miss.append(it["name"])
new.t_silence(); r.mix(960)
ok("all bank sounds found", not miss, "%d of %d missing %s" % (len(miss), sum(not pack.stream(i) for i in items), miss[:5]))

# 4. tunes: known from the rings, follow the tune, through its end
for n, start in (("batt1", 0), ("castle1", 3528), ("dream6c", 3528), ("tower", 0)):
    if n not in by or not pack.stream(by[n]) or by[n]["hash"] not in made: continue
    it = by[n]; blocks = len(it["data"][0]) // 36; start = min(start, blocks - 4000) // 56 * 56
    r = Run([new]); r.at = 0xA000000
    v = r.tune(it, start, -900); k = 0; y = []
    while k < 400:
        y.append(r.mix(960)[0]); k += 1
        if k < 60: time.sleep(.02)
    tid = [new.t_tune(i) for i in v]
    y = np.concatenate(y)[96000:192000] / 32768.0; x = hd(it); s = int(round((start * 64) * 48000 / it["rate"])) + 96000 - 96
    e = [delay_and_error(y[:, c], x[s:s + 96000, c % x.shape[1]], 0)[1] for c in range(2)]
    ok("tune %s: known and same as the library" % n, min(tid) >= 0 and max(e) < -40, "tune %s, difference %.1f dB" % (tid, max(e)))
    new.t_silence(); r.rings = []
    for _ in range(5): r.mix(960)

it = min((i for i in items if pack.stream(i) and i["hash"] in made and i["samples"] / i["rate"] > 12), key=lambda i: i["samples"])
r = Run([new]); r.at = 0xB000000; new.t_settings(b"GT_HDALOG=1"); v = r.tune(it); seen = []
for k in range(int(it["samples"] / it["rate"] * 50) + 250):
    r.mix(960); seen.append(min(new.t_tune(i) for i in v))
    if k < 60: time.sleep(.02)
ok("tune %s: still followed after its end" % it["name"], seen[-1] >= 0 and np.mean(np.array(seen[60:]) >= 0) > .97, "%.1f%% of the time HD" % (100 * np.mean(np.array(seen[60:]) >= 0)))
new.t_silence(); new.t_settings(b"GT_HDALOG=")

# echo: as in the listening test; ducking: the right side carries music only while the announcer speaks on the left
import remaster as rm  # noqa: E402
new.t_settings(b"GT_HDAROOM=")
for _ in range(100): r.mix(960)
r = Run([new]); r.at = 0xD000000
it = by["ses000"]; x = hd(it); x = np.repeat(x, 2, 1); want = rm.add_room(x, -17, pack.ROOM_S)
i = r.voice(it["data"][0], it["rate"]); new.t_volume(i, -900, 0, 0); new.t_play(i, 0)
y = np.concatenate([r.mix(960)[0] for _ in range(len(want) // 960 + 2)]) / 32768.0
e = [delay_and_error(y[:, c], want[:, c], 96)[1] for c in range(2)]
ok("echo: same as in the listening test", max(e) < -45, "difference %.1f dB" % max(e))
new.t_silence(); new.t_settings(b"GT_HDAROOM=0"); new.t_settings(b"GT_HDADUCK=")
for _ in range(100): r.mix(960)
t = by["batt1"]; x = hd(t)[:, 1]; r.at = 0xE000000; v = r.tune(t, 0, -900); y = []
for k in range(300):
    if k == 150: new.t_volume(i, -900, 0, -10000); new.t_play(i, 0)
    y.append(r.mix(960)[0])
    if k < 60: time.sleep(.02)
y = np.concatenate(y)[:, 1] / 32768.0
g = [20 * np.log10(delay_and_error(y[a:a + 24000], x[a - 96:a + 23904], 0)[0]) for a in (110000, 170000)]
ok("music steps back under the announcer", abs(g[1] - g[0] + pack.DUCK_MUSIC) < .3, "%.1f dB" % (g[1] - g[0]))
new.t_silence()
new.t_settings(b"GT_HDANIGHT=1"); v = r.tune(by["castle1"]); y = np.concatenate([r.mix(960)[0] for _ in range(200)])
ok("night mode: nothing above -1 dB", np.abs(y.astype(int)).max() <= .8925 * 32768, "peak %.3f" % (np.abs(y.astype(int)).max() / 32768))
new.t_settings(b"GT_HDANIGHT="); new.t_silence()

# 5. a fight with everything on: positions as without HD, limiter holds, time per 20 ms
new.t_settings(b"GT_HDAROOM="); new.t_settings(b"GT_HDADUCK=")
old2 = build("old2", old_src, ["-DOLD"])
new2 = build("new2", os.path.join(SRC, "dsound.c"), [os.path.join(SRC, "hdaudio.c"), os.path.join(SRC, "hdstatus.c"), os.path.join(SRC, "uilang.c")])
new2.t_settings(b"GT_HDAUDIO=all"); time.sleep(2)
outs, pos = scene(Run([old2, new2]), 40, 5)
ok("HD on: positions identical to the old mixer", np.array_equal(pos[:, 0], pos[:, 1]))
pk = np.abs(outs[1].astype(int)).max() / 32768
ok("HD on: nothing above -1 dB", pk <= .8925, "peak %.3f (old mixer %.3f)" % (pk, np.abs(outs[0].astype(int)).max() / 32768))
import soundfile as sf  # noqa: E402
L = [rm.loudness(o / 32768.0) for o in outs]
R = [10 * np.log10(((o / 32768.0) ** 2).mean()) for o in outs]
print("loudness of the fight: old %.1f, HD %.1f; average level %.1f / %.1f dB" % (*L, *R))
for o, n in zip(outs, ("fight_original", "fight_hd")): sf.write(os.path.join(work, n + ".wav"), o, 48000)
r = Run([new2]); t = time.perf_counter()
b = np.zeros((960, 2), np.int16); p = b.ctypes.data_as(ctypes.c_void_p); worst = 0
for i in range(13): new2.t_play(i, 1)
for _ in range(1500):
    q = time.perf_counter(); new2.t_mix(p, 960); worst = max(worst, time.perf_counter() - q)
t = (time.perf_counter() - t) / 1500 * 1000
ok("speed: 20 ms of sound with 16 voices", t < 4, "%.2f ms on average, %.2f ms at most" % (t, worst * 1000))
# 6. damaged or missing packs: the game's own sound, no crash
raw = open(pak, "rb").read(60 << 20)                  # all tables and a part of the sounds
for name, data in (("missing", None), ("empty", b""), ("cut off in the tables", raw[:40000]), ("not a pack", os.urandom(5000)), ("sounds missing at the end", raw), ("huge counts", raw[:8] + b"\xff" * 72 + raw[80:]),
                   ("sound outside the file", raw[:80] + b"\xff" * 80 + raw[160:])):
    f = os.path.join(work, "bad_%d.pak" % os.getpid())
    if data is None: f += ".none"
    else: open(f, "wb").write(data)
    os.environ["GT_HDAPAK"], os.environ["GT_HDAUDIO"] = f, "all"        # the new copy opens it at once
    d = build("bad%d" % (abs(hash(name)) % 1000), os.path.join(SRC, "dsound.c"), [os.path.join(SRC, "hdaudio.c"), os.path.join(SRC, "hdstatus.c"), os.path.join(SRC, "uilang.c")])
    o = build("ref%d" % (abs(hash(name)) % 1000), old_src, ["-DOLD"])
    outs, _ = scene(Run([o, d]), 3)
    df = np.flatnonzero((outs[0] != outs[1]).any(1))
    ok("pack %s" % name, d.t_on() == (name == "sounds missing at the end") and (d.t_on() or not len(df)), "" if not len(df) else "on %d, %d samples differ from %d on, by %d" % (d.t_on(), len(df), df[0], np.abs(outs[0].astype(int) - outs[1]).max()))
print("%d problems" % bad)
os._exit(bad != 0)
