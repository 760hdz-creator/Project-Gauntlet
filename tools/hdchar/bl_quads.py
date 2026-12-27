"""List the faces of the LOD0 object of a master.blend as vertex numbers of an obj of the same shape (the obj is
triangles, the object mostly quads): uv_unfold.py --quads needs it so that both triangles of a quad move together.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_quads.py <master.blend> <obj> <out.npy>

Writes an N x 4 array (a triangle has -1 in the last place). A vertex without a partner within 1e-4 stops the run.
"""
import os
import sys

import bpy
import numpy as np
from mathutils import kdtree

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402


def run(args):
    blend, objp, out = args[:3]
    v = [[float(x) for x in l.split()[1:4]] for l in open(objp) if l.startswith("v ")]
    bpy.ops.wm.open_mainfile(filepath=blend)
    ob = bpy.data.objects["LOD0"]
    me = ob.data
    kd = kdtree.KDTree(len(v))
    for i, p in enumerate(v):
        kd.insert(p, i)
    kd.balance()
    mw = ob.matrix_world
    vmap = []
    # Same count and same order (the obj was written from this object): take the numbers as they are. Matching by
    # place picks the wrong one of two vertices that share a place (Valkyrie RED), and uv_unfold.py then finds a
    # quad without its two triangles.
    same = len(v) == len(me.vertices) and all((mw @ mv.co - kd.data_co(mv.index)).length < 1e-4 for mv in me.vertices) if hasattr(kd, "data_co") else \
        len(v) == len(me.vertices) and all(max(abs(a - b) for a, b in zip(mw @ mv.co, v[mv.index])) < 1e-4 for mv in me.vertices)
    for mv in me.vertices:
        if same:
            vmap.append(mv.index)
            continue
        _, i, d = kd.find(mw @ mv.co)
        if d > 1e-4:
            raise RuntimeError("vertex %d has no partner in the obj (nearest %.5f)" % (mv.index, d))
        vmap.append(i)
    q = np.full((len(me.polygons), 4), -1, np.int64)
    for p in me.polygons:
        if len(p.vertices) > 4:
            raise RuntimeError("face %d has %d corners" % (p.index, len(p.vertices)))
        q[p.index, :len(p.vertices)] = [vmap[i] for i in p.vertices]
    np.save(out, q)
    return "LOD0: %d faces written to %s" % (len(q), os.path.basename(out))


C.main(run)
