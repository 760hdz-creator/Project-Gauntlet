"""Take faces away from the LOD0 object of a master.blend and add new cloth pieces with their own places in the texture.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_addcloth.py <master.blend> <add.npz> <out blend>

add.npz: v [n,3], uv [n,2], f [m,4] (new vertices, their places in the texture, quads) and kill [k,3] (places of the
vertices of the faces to remove: a face goes when all its corners are among them). Made by out/skirt_fix.py.
"""
import os
import sys

import bpy
import bmesh
import numpy as np
from mathutils import Vector, kdtree

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402


def run(args):
    blend, npz, out = args[:3]
    d = np.load(npz)
    bpy.ops.wm.open_mainfile(filepath=blend)
    ob = bpy.data.objects["LOD0"]
    me = ob.data
    mw, inv = ob.matrix_world, ob.matrix_world.inverted()
    kd = kdtree.KDTree(len(d["kill"]))
    for i, p in enumerate(d["kill"]):
        kd.insert(p, i)
    kd.balance()
    bm = bmesh.new()
    bm.from_mesh(me)
    hit = {v for v in bm.verts if kd.find(mw @ v.co)[2] < 1e-5} if len(d["kill"]) else set()
    dead = [f for f in bm.faces if all(v in hit for v in f.verts)]
    mat = dead[0].material_index if dead else 0
    bmesh.ops.delete(bm, geom=dead, context='FACES')
    loose = [v for v in bm.verts if not v.link_faces]
    bmesh.ops.delete(bm, geom=loose, context='VERTS')
    lay = bm.loops.layers.uv.active
    at = {}                                                 # patches of one piece share the points at the same place
    nv = [at.setdefault(k, None) or at.__setitem__(k, bm.verts.new(inv @ Vector(p))) or at[k]
          for p in d["v"] for k in [tuple(round(float(x), 6) for x in p)]]
    for q in d["f"]:
        f = bm.faces.new([nv[i] for i in q])
        f.smooth = True
        f.material_index = mat
        for l, i in zip(f.loops, q):
            l[lay].uv = d["uv"][i]
    bm.to_mesh(me)
    bm.free()
    me.update()
    bpy.ops.wm.save_as_mainfile(filepath=out)
    return "LOD0: %d faces and %d vertices removed, %d vertices and %d faces added; now %d vertices" % (
        len(dead), len(loose), len(nv), len(d["f"]), len(me.vertices))


C.main(run)
