"""Bench of the blood marks' floor work, no game needed: cuts the real code out of gpu_d3d11.c and runs it over a made-up level.

usage: python -I tools/gorebench/run.py [git revision] [-- cell pools spots frames spread]
With a revision the code of that commit is measured. The hash at the end ("fits") is equal when every mark got the same triangles.
"""
import glob, os, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
SRC = "runtime/src/gpu_d3d11.c"
args = sys.argv[1:]
rest = args[args.index("--") + 1:] if "--" in args else []
rev = args[0] if args and args[0] != "--" else None
if rev:
    text = subprocess.run(["git", "show", f"{rev}:{SRC}"], cwd=ROOT, capture_output=True, check=True).stdout.decode("utf-8")
else:
    text = open(os.path.join(ROOT, SRC), encoding="utf-8").read()
a = text.index("#define STAIN_MAX 128")
b = text.index("/* once per frame: the clock, and the drops")
out = os.path.join(ROOT, "out", "gorebench")
os.makedirs(out, exist_ok=True)
# types the bench does not have: only the drawing state, not used by the floor work
cut = "\n".join(l for l in text[a:b].splitlines() if not l.startswith(("static ID3D11", "static int geom_push")))
open(os.path.join(out, "gore_cut.h"), "w", encoding="utf-8").write(cut)
cc = sorted(glob.glob(os.path.join(ROOT, "toolchain", "llvm-mingw-*", "bin", "clang.exe")))[-1]
exe = os.path.join(out, "bench_" + (rev or "work") + ".exe")
subprocess.run([cc, "-O2", "-fno-tree-slp-vectorize", "-w", "-fno-strict-aliasing", "-fwrapv", "-ffp-contract=off", "-fno-math-errno",
                "-I", out, os.path.join(HERE, "bench.c"), "-o", exe], check=True)
sys.exit(subprocess.run([exe] + rest).returncode)
