"""HD shape from the painted reference views with Hunyuan3D-2mv (local model, see ATTRIBUTION in the audit).

    <3d-gen venv python> tools/hdchar/hd_shape.py <views folder> <out.glb> [--seed 1234] [--res 512] [--faces 400000]

Views: front.png (needed), left / back / right.png, RGBA. "left" = the character faces screen left.
Writes <out>.glb (cleaned, reduced to --faces) and <out>_raw.glb.
"""
import argparse
import os
import sys
import time

ROOT = os.environ.get("GT_3DGEN", os.path.expanduser(r"~\Projects\3d-gen"))
sys.path.insert(0, os.path.join(ROOT, "Hunyuan3D-2"))

import torch  # noqa: E402
from PIL import Image  # noqa: E402

from hy3dgen.shapegen import (  # noqa: E402
    DegenerateFaceRemover, FaceReducer, FloaterRemover, Hunyuan3DDiTFlowMatchingPipeline,
)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("views")
    ap.add_argument("out")
    ap.add_argument("--seed", type=int, default=1234)
    ap.add_argument("--res", type=int, default=512)
    ap.add_argument("--faces", type=int, default=400000)
    ap.add_argument("--steps", type=int, default=50)
    a = ap.parse_args()
    views = {}
    for k in ("front", "left", "back", "right"):
        p = os.path.join(a.views, k + ".png")
        if os.path.exists(p):
            views[k] = Image.open(p).convert("RGBA")
    t0 = time.time()
    pipe = Hunyuan3DDiTFlowMatchingPipeline.from_pretrained(
        "tencent/Hunyuan3D-2mv", subfolder="hunyuan3d-dit-v2-mv", variant="fp16")
    print("model loaded in %.0f s" % (time.time() - t0), flush=True)
    t0 = time.time()
    mesh = pipe(image=views, num_inference_steps=a.steps, octree_resolution=a.res, num_chunks=20000,
                generator=torch.manual_seed(a.seed), output_type="trimesh")[0]
    print("shape in %.0f s: %d verts, %d faces" % (time.time() - t0, len(mesh.vertices), len(mesh.faces)), flush=True)
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    mesh.export(a.out.replace(".glb", "_raw.glb"))
    mesh = FloaterRemover()(mesh)
    mesh = DegenerateFaceRemover()(mesh)
    mesh = FaceReducer()(mesh, max_facenum=a.faces)
    mesh.export(a.out)
    print("cleaned: %d verts, %d faces -> %s" % (len(mesh.vertices), len(mesh.faces), a.out), flush=True)


if __name__ == "__main__":
    main()
