"""Big pictures of a character in game poses, each cropped to the figure: row 1 the original, row 2 the HD model.

    blender_run.py bl_poses.py <hd.blend> <game> <out.png> [--poses SEQ:frame[:azimuth],...] [--res 640x800] [--hdonly] [--lod 0]
"""
import os
import sys

import bpy
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_char as K  # noqa: E402
import gdl_anim as A  # noqa: E402
import bl_compare as B  # noqa: E402

POSES = "READY:0:0,READY:0:180,WALK1:3:30,RUN1:5:30,RUN1:5:180,ATTQUICK1:3:0,ATTPWRB:12:0,MAGICS:8:0,HITREACT:5:30,VICTORY:15:0"


def run(args):
    blend, game, out = args[:3]
    bpy.ops.wm.open_mainfile(filepath=blend)
    scene = bpy.context.scene
    ch = K.load(game, scene["gdl_cls"], scene["gdl_variant"])
    ch.armature = next(o for o in scene.objects if o.type == 'ARMATURE')
    ch.bone_names = [n.name for n in ch.nodes]
    ch.rest_world = [K.conv_matrix(m) for m in A.world_matrices(K.rest_pose(ch), ch.nodes)]
    ch.rest_local = [((ch.rest_world[n.parent] if n.parent >= 0 else K.Matrix.Identity(4)).inverted() @ m) for n, m in zip(ch.nodes, ch.rest_world)]
    lods = sorted((o for o in scene.objects if o.name.startswith("HD_") and "_LOD" in o.name), key=lambda o: o.name)
    lod = int(C.opt(args, "--lod", "0"))                   # the game draws level 1
    orig = bpy.data.collections["original"]
    for o in list(scene.objects):
        if o.type in ('LIGHT', 'CAMERA'):
            bpy.data.objects.remove(o)
    cam = C.studio(scene, res=tuple(int(v) for v in C.opt(args, "--res", "640x800").split("x")))
    ps, miss = [], []
    for row in (("hd",) if "--hdonly" in args else ("orig", "hd")):
        orig.hide_render = row != "orig"
        for o in lods:
            o.hide_render = row == "orig" or o is not lods[lod]
        for k, p in enumerate(C.opt(args, "--poses", POSES).split(",")):
            p = p.split(":")
            seq = ch.anim_tree.find_sequence(p[0])
            if seq is None:
                miss.append(p[0])
                continue
            K.apply_pose(ch, A.sample(seq, ch.nodes, float(p[1])))
            bpy.context.view_layer.update()
            e = lods[lod].evaluated_get(bpy.context.evaluated_depsgraph_get())
            v = np.empty(len(e.data.vertices) * 3, np.float32)
            e.data.vertices.foreach_get("co", v)
            v = np.c_[v.reshape(-1, 3), np.ones(len(v) // 3)] @ np.array(e.matrix_world).T
            lo, hi = B.Vector(v[:, :3].min(0)), B.Vector(v[:, :3].max(0))
            C.aim(cam, lo, hi, float(p[2]) if len(p) > 2 else 30, 8, center=(lo + hi) / 2, size=max(hi - lo) * 0.56)
            q = "%s_%s%02d.png" % (out[:-4], row, k)
            C.render(scene, q)
            ps.append(q)
    B.sheet(ps, out, len(ps) if "--hdonly" in args else len(ps) // 2)
    return "sheet %s, sequences: %s%s" % (out, " ".join("%s:%d" % (s.name, s.num_frames) for s in ch.anim_tree.sequences), " MISSING " + " ".join(miss) if miss else "")


if "bl_poses.py" in " ".join(sys.argv):
    C.main(run)
