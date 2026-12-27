"""Import an original character, render it, save the .blend.

    python -I tools/hdchar/blender_run.py tools/hdchar/bl_original.py <game> <CLS> <VARIANT> <out folder>
        [--pose SEQ:frame] [--views front,back,...] [--anims all|SEQ,SEQ] [--sheet SEQ,SEQ]
"""
import os
import sys

import bpy

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import bl_common as C  # noqa: E402
import bl_char as K  # noqa: E402
import gdl_anim as A  # noqa: E402

VIEWS = {"front": (0, 8), "back": (180, 8), "left": (90, 8), "right": (-90, 8), "front34": (35, 12),
         "rear34": (145, 12), "game": (0, 55)}


def run(args):
    game, cls, variant, out = args[:4]
    scene = C.reset_scene()
    ch = K.build(game, cls, variant)
    C.log("%s/%s: %d nodes, %d parts, %d sequences" % (cls, variant, len(ch.nodes), len(ch.parts),
                                                      len(ch.anim_tree.sequences) if ch.anim_tree else 0))
    for p in ch.parts:
        C.log("  part %-22s bone %-12s verts %d" % (p.name, p["gdl_node"], len(p.data.vertices)))
    pose = C.opt(args, "--pose")
    if pose:
        name, fr = pose.split(":")
        seq = ch.anim_tree.find_sequence(name)
        K.apply_pose(ch, A.sample(seq, ch.nodes, float(fr)))
    cam = C.studio(scene, res=(900, 1200))
    lo, hi = C.bounds(ch.parts)
    C.log("bounds", tuple(round(v, 3) for v in lo), tuple(round(v, 3) for v in hi))
    tag = "%s_%s%s" % (cls, variant, ("_" + pose.replace(":", "_")) if pose else "")
    for v in C.opt(args, "--views", "front,back,left,right,front34,rear34,game").split(","):
        az, el = VIEWS[v]
        C.aim(cam, lo, hi, az, el)
        C.render(scene, os.path.join(out, "%s_%s.png" % (tag, v)))
    sheet = C.opt(args, "--sheet")
    if sheet:
        for name in sheet.split(","):
            seq = ch.anim_tree.find_sequence(name)
            if seq is None:
                C.log("no sequence", name)
                continue
            n = max(1, seq.num_frames)
            for k in range(4):
                f = (n - 1) * k / 3.0
                K.apply_pose(ch, A.sample(seq, ch.nodes, f))
                lo2, hi2 = C.bounds(ch.parts)
                C.aim(cam, lo, hi, 35, 12, size=(hi - lo).length * 0.75)
                C.render(scene, os.path.join(out, "anim", "%s_%s_%d.png" % (tag, name, k)))
    anims = C.opt(args, "--anims")
    if anims and ch.anim_tree:
        names = [s.name for s in ch.anim_tree.sequences] if anims == "all" else anims.split(",")
        for name in names:
            seq = ch.anim_tree.find_sequence(name)
            if seq is not None and seq.num_frames > 0:
                K.make_action(ch, seq)
        C.log("actions:", len(bpy.data.actions))
    blend = os.path.join(out, "%s_%s_original.blend" % (cls, variant))
    bpy.ops.wm.save_as_mainfile(filepath=blend)
    return "saved " + blend


C.main(run)
