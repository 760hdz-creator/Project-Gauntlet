"""Move vertices of the LOD0 object of a master.blend: an edited copy of lod0_apose.obj (same vertex order) gives
the new places. Used after feather_cut.py / stalk_cut.py (a part of the shape taken away without a new retopology:
vertex count, faces, UVs, weights.npy and hairmask.npy stay valid).

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_setverts.py <master.blend> <old obj> <new obj> <out blend>

Every mesh vertex is matched to the old obj by place (the obj export may order vertices its own way); a vertex
without a match within 1e-4 stops the run.
"""
import os
import sys

import bpy
import numpy as np
from mathutils import kdtree

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402


def obj_v(path):
    return np.array([[float(x) for x in l.split()[1:4]] for l in open(path) if l.startswith("v ")])


def run(args):
    blend, old, new, out = args[:4]
    bpy.ops.wm.open_mainfile(filepath=blend)
    ob = bpy.data.objects["LOD0"]
    o, n = obj_v(old), obj_v(new)
    if o.shape != n.shape:
        raise RuntimeError("the two obj files differ in vertex count: %d / %d" % (len(o), len(n)))
    kd = kdtree.KDTree(len(o))
    for i, p in enumerate(o):
        kd.insert(p, i)
    kd.balance()
    mw = ob.matrix_world
    inv = mw.inverted()
    worst, moved = 0.0, 0
    for v in ob.data.vertices:
        w = mw @ v.co
        _, i, d = kd.find(w)
        worst = max(worst, d)
        if d > 1e-4:
            raise RuntimeError("vertex %d has no partner in the old obj (nearest %.5f)" % (v.index, d))
        dlt = n[i] - o[i]
        if abs(dlt).max() > 1e-7:
            v.co = inv @ (w + type(w)(dlt))
            moved += 1
    ob.data.update()
    bpy.ops.wm.save_as_mainfile(filepath=out)
    return "LOD0: %d vertices, %d moved, worst match %.6f; saved %s" % (len(ob.data.vertices), moved, worst, os.path.basename(out))


C.main(run)
