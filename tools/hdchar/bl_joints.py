"""Front and side picture of an HD model in its rest pose with the game's joints and bones drawn over it.
    blender_run.py bl_joints.py <hd.blend> <out.png> [--mesh LOD0]"""
import os
import sys
import bpy
import numpy as np
from mathutils import Vector
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_compare as B  # noqa: E402


def run(args):
    bpy.ops.wm.open_mainfile(filepath=args[0])
    sc = bpy.context.scene
    arm = next(o for o in sc.objects if o.type == 'ARMATURE')
    lods = sorted((o for o in sc.objects if o.name.startswith("HD_") and "_LOD" in o.name), key=lambda o: o.name)
    for o in list(sc.objects):
        if o.type in ('LIGHT', 'CAMERA'):
            bpy.data.objects.remove(o)
        elif o.type == 'MESH':
            o.hide_render = o is not lods[0]
    cam = C.studio(sc, res=(1100, 1300))
    cam.data.type = 'ORTHO'
    v = np.array([(lods[0].matrix_world @ x.co)[:] for x in lods[0].data.vertices])
    lo, hi = v.min(0), v.max(0)
    c = (lo + hi) / 2
    s = max(hi - lo) * 1.04
    ps = []
    for k, (d, ax) in enumerate((((0, -20, 0), 0), ((20, 0, 0), 1))):
        cam.location = Vector(c) + Vector(d)
        C.look_at(cam, Vector(c))
        cam.data.ortho_scale = s
        cam.data.clip_end = 100
        p = "%s_%d.png" % (args[1][:-4], k)
        C.render(sc, p)
        ps.append(p)
    B.sheet(ps, args[1], 2)
    np.savez(args[1][:-4] + ".npz", c=c, s=s, n=[b.name for b in arm.data.bones], j=np.array([(arm.matrix_world @ b.head_local)[:] for b in arm.data.bones]),
             pa=[b.parent.name if b.parent else "" for b in arm.data.bones])
    return "ok"


if "bl_joints.py" in " ".join(sys.argv):
    C.main(run)
