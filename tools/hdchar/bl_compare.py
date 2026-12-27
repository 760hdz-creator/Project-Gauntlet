"""Comparison pictures of an HD character against the original, same camera and lights.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_compare.py <hd.blend> <game> <out folder>
        [--set views|poses|face|wire|lods|all] [--poses SEQ:frame,...] [--res 600x800]

Row 1 = original, row 2 = HD. Sheets: views.png (front, back, left, right, front 3/4, rear 3/4, gameplay camera),
poses.png (animation frames), face.png, wire.png, lods.png.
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
    os.makedirs(out, exist_ok=True)

    def show(which):
        orig.hide_render = which != "orig"
        for o in lods:
            o.hide_render = True
        if which != "orig":
            which.hide_render = False

    def shot(tag, lo, hi, az, el, **kw):
        C.aim(cam, lo, hi, az, el, **kw)
        p = os.path.join(out, "_%s.png" % tag)
        C.render(scene, p)
        return p

    orig.hide_render = False
    lo, hi = C.bounds(list(orig.objects))
    C.log("original bounds", tuple(round(v, 2) for v in lo), tuple(round(v, 2) for v in hi))
    if what in ("views", "all"):
        ps = []
        for row in ("orig", hd):
            show(row)
            for name, az, el in VIEWS:
                ps.append(shot("%s_%s" % (name, "o" if row == "orig" else "h"), lo, hi, az, el))
        sheet(ps, os.path.join(out, "views.png"), len(VIEWS))
    if what in ("face", "all"):
        ps = []
        head = ch.rest_world[ch.bone_names.index("HEAD")].translation if "HEAD" in ch.bone_names else Vector((0, 0, hi.z))
        c = head + Vector((0, 0, 0.25))
        for row in ("orig", hd):
            show(row)
            for az in (0, 40, 90):
                ps.append(shot("face%d_%s" % (az, "o" if row == "orig" else "h"), lo, hi, az, 5, center=c, size=0.75))
        sheet(ps, os.path.join(out, "face.png"), 3)
    if what in ("poses", "all"):
        ps = []
        poses = [p.split(":") for p in C.opt(args, "--poses", POSES).split(",")]
        size = (hi - lo).length * 0.62
        for row in ("orig", hd):
            show(row)
            for name, fr in poses:
                seq = ch.anim_tree.find_sequence(name)
                if seq is None:
                    continue
                K.apply_pose(ch, A.sample(seq, ch.nodes, float(fr)))
                ps.append(shot("pose_%s_%s_%s" % (name, fr, "o" if row == "orig" else "h"), lo, hi, float(C.opt(args, "--az", "30")), float(C.opt(args, "--el", "14")),
                               center=(lo + hi) / 2, size=size))
        for pb in arm.pose.bones:
            pb.matrix_basis.identity()
        sheet(ps, os.path.join(out, "poses.png"), len(ps) // 2)
    if what in ("lods", "wire", "all"):
        ps = []
        for o in lods:
            show(o)
            ps.append(shot("lod_%s" % o.name, lo, hi, 25, 10))
        wires = C.wire_overlay(lods, thickness=0.004)
        for o, wv in zip(lods, wires):
            show(o)
            for x in wires:
                x.hide_render = x is not wv
            ps.append(shot("wire_%s" % o.name, lo, hi, 25, 10))
        for x in wires:
            bpy.data.objects.remove(x)
        sheet(ps, os.path.join(out, "lods.png"), len(lods))
    return "sheets in " + out


if "bl_compare.py" in " ".join(sys.argv):
    C.main(run)
