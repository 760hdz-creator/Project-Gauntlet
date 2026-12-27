#!/usr/bin/env python3
"""Run a Blender script headless and wait for it.

    python -I tools/hdchar/blender_run.py <script.py> [script arguments]

The Microsoft Store Blender is started through blender-launcher.exe, which returns before Blender is done and
gives no console output. So every script of this folder ends through bl_common.finish(), which writes a result
file ("OK" or "FAIL" + the log); this wrapper waits for that file, prints it and returns 0 / 1.
Set GT_BLENDER to another blender executable to override.
"""
import os
import subprocess
import sys
import tempfile
import time

LAUNCHER = os.environ.get("GT_BLENDER") or os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\WindowsApps\blender-launcher.exe")


def run(script, args, timeout=3600):
    fd, done = tempfile.mkstemp(prefix="gt_blender_", suffix=".txt")
    os.close(fd)
    os.remove(done)
    cmd = [LAUNCHER, "-b", "--factory-startup", "--python-exit-code", "1", "--python", os.path.abspath(script),
           "--", *args, "--done", done]
    p = subprocess.Popen(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    t0 = time.time()
    while not os.path.exists(done):
        if time.time() - t0 > timeout:
            print("FAIL: no result after %d s" % timeout)
            return 1
        if p.poll() is not None and time.time() - t0 > 60 and not _blender_alive():
            print("FAIL: Blender ended without a result file")
            return 1
        time.sleep(0.5)
    time.sleep(0.3)
    text = open(done, encoding="utf-8", errors="replace").read()
    os.remove(done)
    print(text)
    return 0 if text.startswith("OK") else 1


def _blender_alive():
    try:
        out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq blender.exe", "/FO", "CSV", "/NH"],
                             capture_output=True, text=True).stdout
        return "blender.exe" in out.lower()
    except OSError:
        return True


if __name__ == "__main__":
    sys.exit(run(sys.argv[1], sys.argv[2:]))
