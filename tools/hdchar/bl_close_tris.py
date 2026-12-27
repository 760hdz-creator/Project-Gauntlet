"""Close single missing triangles (see-through dots) of the LOD0 mesh of a master.blend.
python blender_run.py bl_close_tris.py <master in> <master out> <z min> <z max>   (result: number of holes closed)
Only holes with exactly three edges; the new face takes the texture coordinates of the faces round it."""
import os
import sys

import bmesh
import bpy

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402


def run(args):
    src, dst, z0, z1 = args[0], args[1], float(args[2]), float(args[3])
    bpy.ops.wm.open_mainfile(filepath=src)
    ob = bpy.data.objects["LOD0"]
    bm = bmesh.new(); bm.from_mesh(ob.data); uv = bm.loops.layers.uv.active; n = 0; M = ob.matrix_world
    old = set(bm.faces)
    r = bmesh.ops.holes_fill(bm, edges=[e for e in bm.edges if e.is_boundary], sides=3)
    for f in r['faces']:
        z = (M @ f.calc_center_median()).z
        if len(f.verts) != 3 or not z0 < z < z1:
            bm.faces.remove(f); continue
        near = [g for e in f.edges for g in e.link_faces if g in old]
        f.smooth = True; f.material_index = near[0].material_index
        ref = [l[uv].uv.copy() for l in near[0].loops if l.vert in f.verts][0]
        for l in f.loops:
            l[uv].uv = min((k[uv].uv.copy() for k in l.vert.link_loops if k.face in old), key=lambda q: (q - ref).length)
        n += 1
    bm.to_mesh(ob.data); bm.free(); ob.data.update()
    bpy.ops.wm.save_as_mainfile(filepath=dst)
    return "closed %d holes in %s" % (n, ob.name)


C.main(run)
