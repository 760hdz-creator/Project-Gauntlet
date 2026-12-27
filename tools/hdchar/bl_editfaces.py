"""Does the changes of slit.py to LOD0 of a master.blend. blender_run.py bl_editfaces.py <in.blend> <slit.npz> <out.blend>  (vertices stay)"""
import os, sys
import bpy, bmesh, numpy as np
from mathutils import kdtree
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
def run(args):
    bpy.ops.wm.open_mainfile(filepath=args[0]); ob = bpy.data.objects["LOD0"]; me = ob.data; d = np.load(args[1]); mw = ob.matrix_world; nv = len(me.vertices); kd = kdtree.KDTree(nv)
    for v in me.vertices: kd.insert(mw @ v.co, v.index)
    kd.balance(); bm = bmesh.new(); bm.from_mesh(me); bm.verts.ensure_lookup_table(); uv = bm.loops.layers.uv.active; n = 0; nf = len(bm.faces)
    if len(d["cut"]):
        # the blend may have quads where the obj has triangles: a face goes when all its corners are corners of cut faces and it lies beside the centre of one
        kf = kdtree.KDTree(len(d["cut"])); U = {kd.find(p.tolist())[1] for p in d["cv"]}
        for k, p in enumerate(d["cut"]): kf.insert(p.tolist(), k)
        kf.balance(); same = {}
        for v in me.vertices: same.setdefault(tuple(round(q, 4) for q in v.co), []).append(v.index)
        U = {k for i in U for k in same[tuple(round(q, 4) for q in me.vertices[i].co)]}; dead = []
        for f in bm.faces:
            if all(v.index in U for v in f.verts):
                q = [mw @ v.co for v in f.verts]; m = sum(q[1:], q[0].copy()) / len(q)
                if kf.find(m)[2] < .03: dead.append(f)
        bmesh.ops.delete(bm, geom=dead, context="FACES_ONLY")
    cut = nf - len(bm.faces); bm.verts.ensure_lookup_table()
    for P, U in zip(d["pos"], d["uv"]):
        q = [kd.find(p.tolist()) for p in P]; assert max(k[2] for k in q) < 1e-4; vs = [bm.verts[k[1]] for k in q]
        f = bm.faces.get(vs)
        if f is None: f = bm.faces.new(vs)
        f.smooth = True; f.material_index = next((g.material_index for g in vs[0].link_faces if g != f), 0); n += 1
        for v, u in zip(vs, U): next(l for l in f.loops if l.vert == v)[uv].uv = u.tolist()
    bm.to_mesh(me); bm.free(); me.update(); assert len(me.vertices) == nv; bpy.ops.wm.save_as_mainfile(filepath=args[2]); return "faces added %d, cut %d, vertices %d" % (n, cut, nv)
C.main(run)
