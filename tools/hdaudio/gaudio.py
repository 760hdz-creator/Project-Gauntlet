"""The game's audio files: sound banks (*.vbk), music (*.ads), the sound table (AUDATPS2.ROM), and what each sound is.

Formats (worked out from the files; checked in extract.py):
  bank    'KNBV', u32be header size, 4 bytes, u32be sounds, u16be 0, u16be records. From 0x14 one command per sound:
          record words (bit 15 = last, bits 13-14 both set = loops, low 13 bits = record number), then u16 volume
          (0..127), u16, u16. Then 'VAGp' records: u32be bytes at +12, u32be rate at +16, name at +32, data at +48.
  data    Xbox ADPCM (IMA), mono: 36-byte blocks = s16 start value, u8 step index, u8 0, 64 4-bit samples.
  music   (big endian) 'dhSS', u32 0x18, u32 codec 0x21 (Xbox ADPCM), u32 rate, u32 channels, u32 interleave 36, loop start and end
          (always -1), 'dbSS', u32 bytes; data at 0x28, one 36-byte block per channel in turn.
  table   AUDATPS2.ROM: u32, u32 banks, u32 sounds; banks at 0x24AC (44 bytes: name, name, size, sounds, first sound);
          sounds at 0x2EFC (28 bytes: name S_..., u16 command, u16 bank, f32 seconds, -1 = until stopped).
"""
import glob
import os
import re
import struct

import numpy as np

STEP = np.array([
    7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
    130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060,
    1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484,
    7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767],
    dtype=np.int64)
INDEX = np.array([-1, -1, -1, -1, 2, 4, 6, 8] * 2, dtype=np.int64)


def text(b):
    return b.split(b"\0")[0].decode("latin1")


def decode_blocks(data, steps=False):
    """Mono Xbox ADPCM -> s16, 64 samples per 36-byte block (every block starts fresh, so all blocks run side by side).
    steps=True also returns the codec's step size at each sample: its rounding error is about step / 4 / sqrt(12)."""
    n = len(data) // 36
    raw = np.frombuffer(data[:n * 36], np.uint8).reshape(n, 36)
    pred = raw[:, :2].copy().view("<i2").astype(np.int64).ravel()
    idx = np.minimum(raw[:, 2].astype(np.int64), 88)
    out = np.empty((n, 64), np.int16)
    st = np.empty((n, 64), np.int32)
    for k in range(64):
        nib = (raw[:, 4 + k // 2] >> (4 * (k & 1))).astype(np.int64) & 15
        step = STEP[idx]
        st[:, k] = step
        diff = (step >> 3) + ((nib & 1) > 0) * (step >> 2) + ((nib & 2) > 0) * (step >> 1) + ((nib & 4) > 0) * step
        pred = np.clip(np.where(nib & 8, pred - diff, pred + diff), -32768, 32767)
        idx = np.clip(idx + INDEX[nib], 0, 88)
        out[:, k] = pred
    return (out.ravel(), st.ravel()) if steps else out.ravel()


def encode_blocks(x):
    """s16 mono -> Xbox ADPCM. Only for tests: it makes a damaged copy of clean sound, to measure what a repair brings."""
    x = np.asarray(x, np.int64)
    n = -(-len(x) // 64)
    x = np.pad(x, (0, n * 64 - len(x))).reshape(n, 64)
    out = np.zeros((n, 36), np.uint8)
    pred = x[:, 0].copy()
    # first step size: from the block's mean change
    idx = np.searchsorted(STEP, np.abs(np.diff(x, axis=1)).mean(1) * 1.3).clip(0, 88)
    out[:, :2] = pred.astype("<i2").view(np.uint8).reshape(n, 2)
    out[:, 2] = idx
    for k in range(64):
        step = STEP[idx]
        d = x[:, k] - pred
        mag = np.minimum(np.abs(d) * 4 // step, 7)
        nib = mag | np.where(d < 0, 8, 0)
        diff = (step >> 3) + ((mag & 1) > 0) * (step >> 2) + ((mag & 2) > 0) * (step >> 1) + ((mag & 4) > 0) * step
        pred = np.clip(np.where(d < 0, pred - diff, pred + diff), -32768, 32767)
        idx = np.clip(idx + INDEX[nib], 0, 88)
        out[:, 4 + k // 2] |= (nib << (4 * (k & 1))).astype(np.uint8)
    return out.tobytes()


def bank(path):
    """(records, commands): records = [{name, rate, offset, data}], commands = [{parts: [(record, loops)], volume}]."""
    d = open(path, "rb").read()
    if d[:4] != b"KNBV":
        raise ValueError(path + ": not a sound bank")
    recs = []
    o = first = d.find(b"VAGp")
    while 0 <= o < len(d):
        size, rate = struct.unpack(">II", d[o + 12:o + 20])
        if o + 48 + size > len(d):
            raise ValueError("%s: record at %X is cut" % (path, o))
        recs.append(dict(name=text(d[o + 32:o + 48]), rate=rate, offset=o + 48, data=d[o + 48:o + 48 + size]))
        o = d.find(b"VAGp", o + 48 + size)
    q = struct.unpack(">%dH" % ((first - 0x14) // 2), d[0x14:first - (first & 1)])
    count, k, cmds = struct.unpack(">I", d[12:16])[0], 0, []
    while k < len(q) and len(cmds) < count:
        parts = []
        while k < len(q):
            a = q[k]
            k += 1
            parts.append((a & 0x1FFF, (a >> 13 & 3) == 3))
            if a & 0x8000:
                break
        cmds.append(dict(parts=parts, volume=q[k]))
        k += 3
    return recs, cmds


def sound_table(path):
    """{bank name in lower case: [(symbol, command number, seconds)]}"""
    d = open(path, "rb").read()
    nb, ns = struct.unpack("<II", d[4:12])
    out = {}
    for i in range(nb):
        o = 0x24AC + i * 0x2C
        count, first = struct.unpack("<HH", d[o + 36:o + 40])
        rows = []
        for j in range(first, first + count):
            p = 0x2EFC + j * 28
            cmd, _, sec = struct.unpack("<HHf", d[p + 16:p + 24])
            rows.append((text(d[p:p + 16]), cmd, sec))
        out[text(d[o:o + 20]).lower()] = rows
    return out


def ads(path):
    """Music file -> (rate, channels, [mono ADPCM per channel])"""
    d = open(path, "rb").read()
    if d[:4] != b"dhSS" or d[32:36] != b"dbSS":
        raise ValueError(path + ": not a music file")
    codec, rate, ch, inter = struct.unpack(">4I", d[8:24])
    size = min(struct.unpack(">I", d[36:40])[0], len(d) - 0x28)
    if codec != 0x21 or inter != 36:
        raise ValueError("%s: codec %X interleave %d" % (path, codec, inter))
    n = size // (36 * ch)
    a = np.frombuffer(d[0x28:0x28 + n * 36 * ch], np.uint8).reshape(n, ch, 36)
    return rate, ch, [a[:, c].tobytes() for c in range(ch)]


# ---- what a sound is: by its bank, its S_ name and its file name; first match wins ----
HERO = "war val wiz arc dwf kni sor jes".split()
BOSS = "dragon chimera djinn drider yeti pboss lich wraith skorne1 skorne2 garm".split()
V = r"(WAR|VAL|WIZ|ARC|DWF|KNI|SOR|JES)"


def classify(banks, symbols, name, loops):
    b, s = set(banks), " ".join(x[2:] if x.startswith("S_") else x for x in symbols)

    def has(p):
        return re.search(p, s) is not None
    if has(r"\b(SELECTMUS|TALLYSFX|SHOP_|MAP_|DREAMSL|ORGAN|SDRUMS|BARPIANO|PKUP(BRONZE|SILVER|GOLD)\d)"):
        return "music"          # jingles, shop and map tunes, tunes placed in levels
    if has(r"\bMAPDOT"):
        return "ui"
    if has(r"VOX|\bTAUNT|SKORNTAUNT") or b & {"voice1", "voice2", "wiztower", "promote"} or b <= {"select"} or \
            re.match(r"map0|a5l0", name) or has(r"[A-S]\dNAME|SECRETCHAR|WAITING|ENTERING"):
        if has(r"RUNEHIT|RUNEFALL|SHRDS127|SHRD8\b"):
            return "magic"
        return "announcer"
    if re.match(r"(red|yel|blu|gre|war|min|val|fal|wiz|jac|arc|tig)[12][ac]?$", name) or re.match(r"a5n|a6_2", name):
        return "announcer"      # "Red Warrior", "Blue Wizard"
    if has(V + r"(PAIN|DIE|EAT|POISON|STEAL|OBSTRUCT|VICTORY)|SUICIDE_YELL|PLAYERDIES|DEATHDIE|DEATHLAUGH"):
        return "character_voice"
    if b <= {"secret"}:
        return "character_voice"
    if has(r"CLOWNLAF|BARKER|FORTUNE|FREAK|SKELBEG|COFFINVOX|ORGANIST"):
        return "character_voice"
    if b & set(BOSS) and len(b) <= 2 and has(r"PAIN|ROAR|TAUNT|DEATH|DETH|DTH|LAUGH|AWAKE|READY|ENT\b|TNT"):
        return "boss_voice"
    if has(r"STEP|STOMP"):
        return "footstep"
    if has(r"EXPLO|SUICIDE_BOMB|BARREL_GAS|LOBBER_BOMB|FLYERBALL|DYNAMIT|ROCKFALL|QUAKE|METEOR"):
        return "explosion"
    if has(r"POTION|AMULET|BREATH|SHIELD|HAMMER|XRAY|HALO|SHRINK|GROW|LEVITATE|HORNS|MASK|GAUNTLET|TURB|PHOENIX|"
           r"TURC_|FIREBALL|LIGHTN|FFIELD|FIREARC|PLASMA|SKYLANCE|BFG|DEMONSKULL|ROCKSHOWER|DOPPEL|TRANSPORT|TUNNEL|"
           r"EXITFLAME|ENTRANCE|LEGW|VORTEX|DEATHS(UCK|HATTER)|GENA?T?TCK|SPIT|BEAM|WHIRL|BREEZE|FBALL|THUNDER"):
        return "magic"
    if has(r"PICKUP|CHEST|TICKY|EATSFX|GOLD\b"):
        return "pickup"
    if has(r"MENU|SELSFX|VOLMOVE|VOLSET|OPTEXIT|SECRETCLOCK|\bNO\b|WARN|STNDGLASS|HOURGLASS"):
        return "ui"
    if b <= set(BOSS) and not has(r"ELV|ICE|FIREHOLE|ROCKBREAK|BOSSKEY|WATERFAL|(SKE|GRUNT|DEMON|MAG)\d?(HIT|BITE|DIE)"):
        return "boss_attack"
    if has(r"PAIN|HIT|DIE|KILL|BITE|ROAR|BORN|DEATH|STRIKE") and has(
            r"GENA|MAG|GRG|GOLA|TROLL|DEMON|DEM\d|GRUN|GRN|SKE|ZOM|RAT|SPID|SCORP|SNAK|WOLF|BLOB|KNIGHT|TRENT|POJO"):
        return "enemy_voice"
    if has(r"HIT|THROW|COMBO|SWING|AXE|ARROW|PLYRDMG|RICOCHET|SUPERSHOT|WEAPON|ATK|BLOCK|SWIPE|TAGGED|MULTIBLADE|"
           r"DOUBLEBOW|SPINKICK|AERIAL|CHARGE|BOMBER|CANNONBALL|BIGFOOT|PINBALL|BLADES|GEN(DAM|KILL)|POJO|DRGPHIT"):
        return "weapon"
    if loops or has(r"ELV|GATE|BRID|BARREL|TRAP|SPIKE|WALL|ROCK|LIMB|LEAF|ICE|FIREHOLE|SPLASH|VULT|LOG|SERPENT|TENT|"
                    r"BUZZSAW|WATERFAL|METL|MINECAR|BED|FALLAWAY|GALLERY|LION|SWINGBLADE|SCATHEAD|THNDER|BOSSKEY|FIRELIFT|PLANE"):
        return "ambience"
    return "unknown"


def inventory(game):
    """Every sound of the game, one entry per different content."""
    folder = os.path.join(game, "AUDIO")
    table = sound_table(os.path.join(folder, "AUDATPS2.ROM"))
    import hashlib
    items = {}
    for path in sorted(glob.glob(os.path.join(folder, "*.vbk"))):
        bname = os.path.basename(path)[:-4]
        recs, cmds = bank(path)
        uses = {}
        for sym, c, sec in table.get(bname.lower(), []):
            for part, (r, loop) in enumerate(cmds[c]["parts"]):
                uses.setdefault(r, []).append(dict(symbol=sym, part=part, loops=loop, volume=cmds[c]["volume"], seconds=sec))
        for i, r in enumerate(recs):
            h = hashlib.sha1(r["data"] + struct.pack("<I", r["rate"])).hexdigest()
            it = items.setdefault(h, dict(hash=h, name=r["name"], codec="Xbox ADPCM", rate=r["rate"], channels=1,
                                          samples=len(r["data"]) // 36 * 64, where=[], data=[r["data"]], uses=[]))
            it["where"].append(dict(file="AUDIO/" + os.path.basename(path), offset=r["offset"], bytes=len(r["data"]), record=i))
            it["uses"] += [dict(u, bank=bname.lower()) for u in uses.get(i, [])]
    for path in sorted(glob.glob(os.path.join(game, "STREAMS", "*.ads")), key=str.lower):
        rate, ch, data = ads(path)
        h = hashlib.sha1(b"".join(data) + struct.pack("<II", rate, ch)).hexdigest()
        it = items.setdefault(h, dict(hash=h, name=os.path.basename(path)[:-4].lower(), codec="Xbox ADPCM", rate=rate,
                                      channels=ch, samples=len(data[0]) // 36 * 64, where=[], data=data, uses=[]))
        it["where"].append(dict(file="STREAMS/" + os.path.basename(path), offset=0x28, bytes=sum(map(len, data)), record=0))
    for it in items.values():
        if it["where"][0]["file"].startswith("STREAMS"):
            it["category"], it["loops"] = "music", None     # the files hold no loop points (both fields are -1)
        else:
            it["loops"] = any(u["loops"] for u in it["uses"])
            it["category"] = classify({u["bank"] for u in it["uses"]} or {os.path.basename(w["file"])[:-4].lower() for w in it["where"]},
                                      sorted({u["symbol"] for u in it["uses"]}), it["name"], it["loops"])
    return list(items.values())


def pcm(item):
    """s16 array, shape (samples, channels)"""
    return np.stack([decode_blocks(d) for d in item["data"]], 1)
