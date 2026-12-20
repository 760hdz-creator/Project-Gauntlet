#!/usr/bin/env python3
"""Runs AudioSR (own environment) over every <work>/*_in.wav -> *_audiosr.wav.  audiosr_run.py <work> <pytorch_model.bin>"""
import glob
import os
import sys
import time

import numpy as np
import soundfile as sf
import torch
from audiosr import build_model, super_resolution

work, ckpt = sys.argv[1:3]
t = time.time()
model = build_model(ckpt_path=ckpt, model_name="basic", device="cuda")
print("loaded in %.0f s" % (time.time() - t), flush=True)
for f in sorted(glob.glob(os.path.join(work, "*_in.wav"))):
    out = f[:-7] + "_audiosr.wav"
    if os.path.exists(out):
        continue
    t = time.time()
    x, sr = sf.read(f)                      # the model wants whole blocks of 5.12 s; pack.py cuts the silence off again
    block = int(5.12 * sr)
    sf.write(f + ".tmp.wav", np.pad(x, (0, -len(x) % block)), sr, "FLOAT")
    y = super_resolution(model, f + ".tmp.wav", seed=42, guidance_scale=3.5, ddim_steps=50)
    os.remove(f + ".tmp.wav")
    y = np.asarray(y).reshape(-1)
    sf.write(out, y, 48000, "FLOAT")
    print(os.path.basename(out), "%.1f s audio in %.1f s, peak VRAM %.1f GB" % (len(y) / 48000, time.time() - t, torch.cuda.max_memory_allocated() / 2**30), flush=True)
