"""One pose of an HD character from all sides, the game's own model above it.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_turn.py <hd.blend> <game> <out.png> [--pose READY:0] [--az 0,45,..] [--el 20] [--z lo,hi] [--res 500x700]
"""
import math
import os
import sys

import bpy
from mathutils import Vector

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_char as K  # noqa: E402
import gdl_anim as A  # noqa: E402

VIEWS = [("front", 0, 8), ("back", 180, 8), ("left", 90, 8), ("right", -90, 8), ("front34", 35, 12),
         ("rear34", 145, 12), ("game", 20, 52)]
POSES = "READY:0,WALK1:3,RUN1:5,ATTQUICK1:3,ATTPWRB:12,ATT360:13,MAGICS:8,HITREACT:5,DEATH:60,VICTORY:15"


def sheet(paths, out, cols):
    import numpy as np
    imgs = [bpy.data.images.load(p) for p in paths]
    w, h = imgs[0].size
    rows = (len(imgs) + cols - 1) // cols
    big = np.zeros((rows * h, cols * w, 4), np.float32)
    big[..., 3] = 1
    for k, im in enumerate(imgs):
        a = np.empty(w * h * 4, np.float32)
        im.pixels.foreach_get(a)
        r, c = k // cols, k % cols
        big[(rows - 1 - r) * h:(rows - r) * h, c * w:(c + 1) * w] = a.reshape(h, w, 4)
        bpy.data.images.remove(im)
    o = bpy.data.images.new("sheet", cols * w, rows * h, alpha=False)
    o.pixels.foreach_set(big.reshape(-1))
    o.filepath_raw = out
    o.file_format = 'PNG'
    o.save()
    bpy.data.images.remove(o)
    for p in paths:
        os.remove(p)


def run(args):
    blend, game, out = args[:3]
    what = C.opt(args, "--set", "all")
    res = tuple(int(v) for v in C.opt(args, "--res", "600x800").split("x"))
    bpy.ops.wm.open_mainfile(filepath=blend)
    scene = bpy.context.scene
    cls, variant = scene["gdl_cls"], scene["gdl_variant"]
    ch = K.load(game, cls, variant)
    arm = next(o for o in scene.objects if o.type == 'ARMATURE')
    ch.armature = arm
    ch.bone_names = [n.name for n in ch.nodes]
    world = A.world_matrices(K.rest_pose(ch), ch.nodes)
    ch.rest_world = [K.conv_matrix(m) for m in world]
    ch.rest_local = [((ch.rest_world[n.parent] if n.parent >= 0 else K.Matrix.Identity(4)).inverted() @ m)
                     for n, m in zip(ch.nodes, ch.rest_world)]
    orig = bpy.data.collections["original"]
    lods = sorted((o for o in scene.objects if o.name.startswith("HD_") and "_LOD" in o.name), key=lambda o: o.name)
    hd = lods[0]
    for o in scene.objects:
        if o.type in ('LIGHT', 'CAMERA'):
            bpy.data.objects.remove(o)
    cam = C.studio(scene, res=res)
    scene.render.engine = 'BLENDER_EEVEE'

    def show(which):
        orig.hide_render = which != "orig"
        for o in lods:
            o.hide_render = True
        if which != "orig":
            which.hide_render = False

    def shot(tag, lo, hi, az, el, **kw):
        C.aim(cam, lo, hi, az, el, **kw)
        p = out + "_%s.png" % tag
        C.render(scene, p)
        return p

    lo, hi = C.bounds(list(orig.objects))
    z = [float(v) for v in C.opt(args, "--z", "%f,%f" % (lo.z, hi.z)).split(",")]
    name, fr = C.opt(args, "--pose", "READY:0").split(":")
    ps = []
    for row in ("orig", hd):
        show(row)
        K.apply_pose(ch, A.sample(ch.anim_tree.find_sequence(name), ch.nodes, float(fr)))
        root = arm.pose.bones[1].head
        c = Vector((root.x, root.y, (z[0] + z[1]) / 2))
        for az in C.opt(args, "--az", "0,60,120,180,240,300").split(","):
            ps.append(shot("t%s_%s" % (az, "o" if row == "orig" else "h"), lo, hi, float(az), float(C.opt(args, "--el", "20")), center=c, size=(z[1] - z[0]) * 0.6))
    sheet(ps, out, len(ps) // 2)
    return out


if "bl_turn.py" in " ".join(sys.argv):
    C.main(run)
