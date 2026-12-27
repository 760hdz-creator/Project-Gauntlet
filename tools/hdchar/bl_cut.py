"""Cut a piece off the LOD0 mesh of a master.blend (a floating strand) and close the openings.
python blender_run.py bl_cut.py <master in> <master out> "<faces to remove, expression in x,y,z of the face centre (np arrays)>"   (result: faces removed)
Loose bits left behind with fewer than 60 faces inside 0.3 of the cut go too."""
import os
import sys

import bmesh
import bpy
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402


def run(args):
    src, dst, expr = args[:3]
    bpy.ops.wm.open_mainfile(filepath=src)
    ob = bpy.data.objects["LOD0"]
    bm = bmesh.new(); bm.from_mesh(ob.data); uv = bm.loops.layers.uv.active; M = ob.matrix_world
    c = np.array([(M @ f.calc_center_median())[:] for f in bm.faces])
    x, y, z = c.T
    cut = eval(expr)
    gone = [f for f, k in zip(bm.faces, cut) if k]
    if not gone:
        return "nothing to cut"
    pts = c[cut]
    was = {e for e in bm.edges if e.is_boundary}
    bmesh.ops.delete(bm, geom=gone, context='FACES')
    seen, loose = set(), []
    for f in bm.faces:
        if f in seen:
            continue
        isl, st = [], [f]; seen.add(f)
        while st:
            g = st.pop(); isl.append(g)
            for e in g.edges:
                for h in e.link_faces:
                    if h not in seen:
                        seen.add(h); st.append(h)
        if len(isl) < 60 and np.linalg.norm(pts - np.array((M @ isl[0].calc_center_median())[:]), axis=1).min() < 0.3:
            loose += isl
    bmesh.ops.delete(bm, geom=loose, context='FACES')
    old = set(bm.faces)
    r = bmesh.ops.holes_fill(bm, edges=[e for e in bm.edges if e.is_boundary and e not in was], sides=60)
    new = bmesh.ops.triangulate(bm, faces=r['faces'])['faces'] if r['faces'] else []
    for f in new:
        near = [g for v in f.verts for g in v.link_faces if g in old]
        f.smooth = True
        if near:
            f.material_index = near[0].material_index
        spot = near[0].loops[0][uv].uv.copy() if near else None
        for l in f.loops:                                   # one spot of the hair beside the hole: a stretched patch showed other islands
            l[uv].uv = spot if spot is not None else (0, 0)
    bm.to_mesh(ob.data); bm.free(); ob.data.update()
    bpy.ops.wm.save_as_mainfile(filepath=dst)
    return "cut %d faces, %d loose, %d faces closed" % (len(gone), len(loose), len(new))


if "bl_cut.py" in " ".join(sys.argv):
    C.main(run)
