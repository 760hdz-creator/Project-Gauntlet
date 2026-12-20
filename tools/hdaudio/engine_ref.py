"""The game's own mixer code, compiled from runtime/src/dsound.c into a small DLL, so a comparison plays exactly what the
game plays (ADPCM decoder, linear interpolation to 48 kHz). Self test: engine_ref.py <game folder>"""
import ctypes
import os
import subprocess
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))


def build(dll):
    src = open(os.path.join(ROOT, "runtime", "src", "dsound.c"), encoding="utf-8").read()

    def cut(a, b):
        i = src.index(a)
        return src[i:src.index(b, i)]
    code = """#include <stdint.h>
#include <string.h>
#include <math.h>
static uint8_t *g_mem;
#define RD8(a) (g_mem[(uint32_t)(a)])
static uint16_t RD16(uint32_t a) { uint16_t v; memcpy(&v, g_mem + a, 2); return v; }
static uint32_t RD32(uint32_t a) { uint32_t v; memcpy(&v, g_mem + a, 4); return v; }
#define OUT_RATE 48000
#define WAVE_FORMAT_PCM_ 1
#define WAVE_FORMAT_XBOX_ADPCM 0x69
""" + cut("typedef struct {\n    uint16_t tag", "static CRITICAL_SECTION") + cut("static uint32_t fmt_frames", "static uint32_t frames_to_bytes") \
        + cut("static const int ima_index", "/* ------------------------------------------------------------------ mixer */") + """
static float g_vol_gain[3] = {1, 1, 1}, g_music_duck = 1;
static int voice_is_music(const Voice *v) { (void)v; return 0; }
""" + cut("static void mix_voice(", "static void mix_stream(") + """
__declspec(dllexport) void decode(uint8_t *d, int blocks, int16_t *out) { g_mem = d; for (int i = 0; i < blocks; i++) adpcm_decode_block(36u * i, 1, out + 64 * i); }
__declspec(dllexport) void play(uint8_t *d, uint32_t bytes, uint32_t rate, int loop, float *out, int n) {
    static Voice v; memset(&v, 0, sizeof v); g_mem = d - 16; v.data = 16; v.bytes = bytes; v.fmt.tag = 0x69; v.fmt.channels = 1; v.fmt.rate = rate;
    v.adpcm_block = -1; v.playing = 1; v.looping = loop; memset(out, 0, sizeof(float) * 2 * n); mix_voice(&v, out, n); }
"""
    c = dll[:-4] + ".c"
    open(c, "w").write(code)
    sys.path.insert(0, os.path.join(ROOT, "tools"))
    import bootstrap
    cands = [os.environ.get("GT_CLANG", "")]
    try:
        cands.append(os.path.join(bootstrap.llvm_mingw_dir(), "bin", "clang.exe"))
    except Exception:
        pass
    cc = next(x for x in cands if x and os.path.exists(x))
    subprocess.check_call([cc, "-O2", "-shared", "-static", "-w", "-ffp-contract=off", "-o", dll, c])


class Engine:
    def __init__(self, work):
        os.makedirs(work, exist_ok=True)
        dll = os.path.join(work, "engine_ref.dll")
        if not os.path.exists(dll):
            build(dll)
        self.d = ctypes.PyDLL(dll)      # keeps the GIL: the code has global state, so only one thread may be in it

    def decode(self, data):
        n = len(data) // 36
        out = np.empty(n * 64, np.int16)
        buf = np.frombuffer(data, np.uint8).copy()
        self.d.decode(buf.ctypes.data_as(ctypes.c_void_p), n, out.ctypes.data_as(ctypes.c_void_p))
        return out

    def play(self, data, rate, frames, loop=False):
        """What the game puts out for this sound at 48 kHz (full volume, mono)."""
        buf = np.frombuffer(data, np.uint8).copy()
        out = np.empty(frames * 2, np.float32)
        self.d.play(buf.ctypes.data_as(ctypes.c_void_p), len(data), rate, int(loop), out.ctypes.data_as(ctypes.c_void_p), frames)
        return out[::2].copy()


if __name__ == "__main__":
    import gaudio
    e = Engine(sys.argv[2])
    bad = n = 0
    for it in gaudio.inventory(sys.argv[1]):
        for d in it["data"]:
            n += 1
            bad += not np.array_equal(e.decode(d), gaudio.decode_blocks(d))
    print("%d channels decoded by both, %d differ" % (n, bad))
