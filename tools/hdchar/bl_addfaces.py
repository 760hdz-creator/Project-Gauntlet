"""Adds the faces of close_holes.py to LOD0 of a master.blend. blender_run.py bl_addfaces.py <in.blend> <faces.npz> <out.blend>  (vertices stay)"""
import os, sys
import bpy, bmesh, numpy as np
from mathutils import kdtree
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
def run(args):
    bpy.ops.wm.open_mainfile(filepath=args[0]); ob = bpy.data.objects["LOD0"]; me = ob.data; d = np.load(args[1]); mw = ob.matrix_world; nv = len(me.vertices); kd = kdtree.KDTree(nv)
    for v in me.vertices: kd.insert(mw @ v.co, v.index)
    kd.balance(); bm = bmesh.new(); bm.from_mesh(me); bm.verts.ensure_lookup_table(); uv = bm.loops.layers.uv.active; n = 0
    for P, U in zip(d["pos"], d["uv"]):
        q = [kd.find(p.tolist()) for p in P]; assert max(k[2] for k in q) < 1e-4; vs = [bm.verts[k[1]] for k in q]
        f = bm.faces.get(vs)                                     # the obj may lack a face the blend has
        if f is None: f = bm.faces.new(vs)
        f.smooth = True; f.material_index = next((g.material_index for g in vs[0].link_faces if g != f), 0); n += 1
        for v, u in zip(vs, U): next(l for l in f.loops if l.vert == v)[uv].uv = u.tolist()
    bm.to_mesh(me); bm.free(); me.update(); assert len(me.vertices) == nv; bpy.ops.wm.save_as_mainfile(filepath=args[2]); return "faces added %d, vertices %d" % (n, nv)
C.main(run)
