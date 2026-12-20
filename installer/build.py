"""Build dist/ProjectGauntlet-Setup-<VERSION>.exe and the portable zip with llvm-mingw (no Visual Studio, no Windows SDK).

1. python -I tools/package.py -> dist/payload.zip (stages from git ls-files: `git add` new tracked files first)
2. windres (llvm-mingw) setup.rc -> setup.res (COFF): icon, background art, payload, manifest
3. clang++ setup.cpp setup.res, static (no libc++ / libunwind / winpthread DLLs), GUI subsystem, wWinMain

usage: python -I installer/build.py [--skip-package] [--toolchain <llvm-mingw dir>]
"""
import argparse
import os
import subprocess
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))
import bootstrap  # noqa: E402

LIBS = ["user32", "gdi32", "comctl32", "comdlg32", "shell32", "ole32", "uuid", "winhttp", "windowscodecs", "gdiplus",
        "msimg32", "advapi32", "uxtheme"]


def run(cmd, cwd):
    print("+ " + " ".join(cmd), flush=True)
    subprocess.run(cmd, cwd=cwd, check=True)


VERSION_RC = """1 VERSIONINFO
FILEVERSION {c}
PRODUCTVERSION {c}
FILEFLAGSMASK 0x3fL
FILEFLAGS 0x0L
FILEOS 0x40004L
FILETYPE 0x1L
FILESUBTYPE 0x0L
BEGIN
  BLOCK "StringFileInfo"
  BEGIN
    BLOCK "040904b0"
    BEGIN
      VALUE "CompanyName", "8gram Labs"
      VALUE "FileDescription", "Project Gauntlet setup and launcher"
      VALUE "FileVersion", "{v}"
      VALUE "InternalName", "ProjectGauntlet"
      VALUE "LegalCopyright", "8gram Labs. Open source: gitlab.com/octagram-labs-group/Project-Gauntlet"
      VALUE "OriginalFilename", "ProjectGauntlet.exe"
      VALUE "ProductName", "Project Gauntlet"
      VALUE "ProductVersion", "{v}"
    END
  END
  BLOCK "VarFileInfo"
  BEGIN
    VALUE "Translation", 0x409, 1200
  END
END
"""

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--skip-package", action="store_true", help="reuse dist/payload.zip")
    ap.add_argument("--toolchain")
    a = ap.parse_args()
    if not a.toolchain:
        bootstrap.main()
    bin_dir = os.path.join(a.toolchain or bootstrap.llvm_mingw_dir(), "bin")
    with open(os.path.join(ROOT, "VERSION")) as f:
        ver = f.read().strip()
    dist = os.path.join(ROOT, "dist")
    os.makedirs(dist, exist_ok=True)
    if not a.skip_package:
        run([sys.executable, "-I", os.path.join(ROOT, "tools", "package.py")], ROOT)
    if not os.path.exists(os.path.join(dist, "payload.zip")):
        sys.exit("dist/payload.zip is missing")
    res = os.path.join(HERE, "setup.res")
    # Version details (Explorer > Properties > Details). A program without them, with a large packed resource, is what
    # antivirus guessing rules (Microsoft "Wacatac.B!ml" on 0.2.19) take for a dropper.
    nums = ([int(x) for x in ver.split(".") if x.isdigit()] + [0, 0, 0, 0])[:4]
    with open(os.path.join(HERE, "version.rc"), "w", encoding="ascii", newline="\n") as f:
        f.write(VERSION_RC.format(c=",".join(map(str, nums)), v=ver))
    run([os.path.join(bin_dir, "x86_64-w64-mingw32-windres.exe"), "-O", "coff", "-i", "setup.rc", "-o", res], HERE)
    exe = os.path.join(dist, f"ProjectGauntlet-Setup-{ver}.exe")
    run([os.path.join(bin_dir, "x86_64-w64-mingw32-clang++.exe"), "-O2", "-std=c++20", "-static", "-municode",
         "-mwindows", "-DUNICODE", "-D_UNICODE", "-D_WIN32_WINNT=0x0A00", f'-DGT_SETUP_VERSION="{ver}"', "-Wall", "-Wno-missing-braces",
         "setup.cpp", res, "-o", exe, "-s"] + ["-l" + lib for lib in LIBS], HERE)
    os.remove(res)
    os.remove(os.path.join(HERE, "version.rc"))
    # the portable zip (RecompLauncher): the same program and recomplauncher.json
    zname = os.path.join(dist, f"ProjectGauntlet-{ver}-Windows-x64.zip")
    with zipfile.ZipFile(zname, "w", zipfile.ZIP_DEFLATED) as z:
        z.write(exe, "ProjectGauntlet.exe")
        z.write(os.path.join(ROOT, "recomplauncher.json"), "recomplauncher.json")
    print(f"Built {zname} ({os.path.getsize(zname) / 1e6:.1f} MB)")
    print(f"Built {exe} ({os.path.getsize(exe) / 1e6:.1f} MB)")


if __name__ == "__main__":
    main()
